// SPDX-License-Identifier: GPL-3.0-or-later
// Diagnostic companion to guest/camera/CameraZoom.m; build as an MRC arm64e dylib.
// Names below are interface-discovery targets, not claims about mode semantics.
// Encodings come only from public Objective-C runtime APIs. No Apple method body
// is inspected or copied, and no zoom/capture business behavior is replaced.
#import <Foundation/Foundation.h>
#import <objc/message.h>
#import <objc/runtime.h>
#include <dispatch/dispatch.h>
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static const char cameraModeLogPath[] = "/tmp/idroid-camera-mode-interfaces.txt";
static const char cameraModeSetterEncoding[] = "v24@0:8q16";
static const char cameraModeGetterEncoding[] = "q16@0:8";

typedef void (*CameraModeSetter)(id, SEL, NSInteger);
typedef NSInteger (*CameraModeGetter)(id, SEL);
_Static_assert(sizeof(NSInteger) == 8, "The probe requires a signed 64-bit mode ABI");
_Static_assert(sizeof(void *) == 8, "The probe requires a 64-bit Objective-C ABI");

static pthread_mutex_t cameraModeLogLock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t cameraModeHookLock = PTHREAD_MUTEX_INITIALIZER;
static CameraModeSetter originalCameraModeSetter;
static BOOL cameraModeHookInstalled;
static unsigned long long nextCameraModeCall;
static _Thread_local BOOL samplingCameraMode;

static const char *cameraModeClassName(Class cls) {
  const char *name = cls ? class_getName(cls) : NULL;
  return name ? name : "(absent)";
}

static void cameraModeLog(const char *format, ...) __attribute__((format(printf, 1, 2)));
static void cameraModeLog(const char *format, ...) {
  int savedErrno = errno;
  pthread_mutex_lock(&cameraModeLogLock);
  FILE *out = fopen(cameraModeLogPath, "a");
  if (!out) {
    static BOOL reportedOpenFailure;
    if (!reportedOpenFailure) {
      fprintf(stderr, "camera-mode-probe log_open_failed path=%s errno=%d\n",
              cameraModeLogPath, errno);
      reportedOpenFailure = YES;
    }
    out = stderr;
  }
  struct timespec now = {0, 0};
  clock_gettime(CLOCK_MONOTONIC, &now);
  fprintf(out, "camera-mode-probe pid=%ld monotonic=%lld.%09ld ",
          (long)getpid(), (long long)now.tv_sec, now.tv_nsec);
  va_list args;
  va_start(args, format);
  vfprintf(out, format, args);
  va_end(args);
  fputc('\n', out);
  if (out == stderr) fflush(out);
  else fclose(out);  // Flush each record, including a setter entry before a crash.
  pthread_mutex_unlock(&cameraModeLogLock);
  errno = savedErrno;
}

static BOOL cameraModeRelevantSelector(const char *name) {
  // Include the capitalization used in setters such as setCaptureMode:.
  return name && (strstr(name, "captureMode") || strstr(name, "CaptureMode") ||
                  strstr(name, "captureEngine") || strstr(name, "CaptureEngine") ||
                  strstr(name, "setMode") || strstr(name, "SetMode"));
}

static unsigned int cameraModeDumpMethods(Class cls, Class methodOwner,
                                          const char *kind, const char *phase) {
  unsigned int count = 0, matches = 0;
  Method *methods = class_copyMethodList(methodOwner, &count);
  for (unsigned int i = 0; methods && i < count; ++i) {
    const char *selector = sel_getName(method_getName(methods[i]));
    if (!cameraModeRelevantSelector(selector)) continue;
    const char *encoding = method_getTypeEncoding(methods[i]);
    cameraModeLog("interface phase=%s class=%s kind=%s selector=%s encoding=%s",
                  phase, cameraModeClassName(cls), kind, selector,
                  encoding ? encoding : "(absent)");
    ++matches;
  }
  free(methods);
  return matches;
}

static unsigned int cameraModeDumpClass(Class cls, const char *phase) {
  cameraModeLog("class phase=%s name=%s superclass=%s", phase,
                cameraModeClassName(cls), cameraModeClassName(class_getSuperclass(cls)));
  unsigned int matches = cameraModeDumpMethods(cls, cls, "instance", phase);
  return matches + cameraModeDumpMethods(cls, object_getClass((id)cls), "class", phase);
}

static void cameraModeDumpInterfaces(const char *phase) {
  cameraModeLog("interfaces_begin phase=%s scope=owned_instance_and_class_methods", phase);
  Class engine = objc_getClass("CAMCaptureEngine");
  unsigned int scanned = 0, matches = 0;
  if (engine) {
    matches += cameraModeDumpClass(engine, phase);
    ++scanned;
  } else {
    cameraModeLog("class phase=%s name=CAMCaptureEngine status=not_loaded", phase);
  }
  unsigned int count = 0;
  Class *classes = objc_copyClassList(&count);
  if (!classes) cameraModeLog("class_list phase=%s status=unavailable", phase);
  for (unsigned int i = 0; classes && i < count; ++i) {
    Class cls = classes[i];
    const char *name = class_getName(cls);
    if (cls == engine || !name || strncmp(name, "CAM", 3) || !strstr(name, "Capture"))
      continue;
    matches += cameraModeDumpClass(cls, phase);
    ++scanned;
  }
  free(classes);
  cameraModeLog("interfaces_end phase=%s scanned_classes=%u matching_methods=%u",
                phase, scanned, matches);
}

static Method cameraModeOwnInstanceMethod(Class cls, SEL selector) {
  unsigned int count = 0;
  Method *methods = class_copyMethodList(cls, &count);
  Method result = NULL;
  for (unsigned int i = 0; methods && i < count; ++i) {
    if (sel_isEqual(method_getName(methods[i]), selector)) {
      result = methods[i];
      break;
    }
  }
  free(methods);  // Runtime Method handles, unlike this array, are not owned here.
  return result;
}

static void cameraModeLogReadback(id self, NSInteger inputMode, unsigned long long call) {
  if (samplingCameraMode) {
    cameraModeLog("setter_return call=%llu self=%p input_mode=%lld captureMode=unread "
                  "reason=reentrant_getter", call, (void *)self, (long long)inputMode);
    return;
  }
  SEL getter = sel_registerName("captureMode");
  Class cls = object_getClass(self);
  Method method = cls ? class_getInstanceMethod(cls, getter) : NULL;
  const char *encoding = method ? method_getTypeEncoding(method) : NULL;
  if (!encoding || strcmp(encoding, cameraModeGetterEncoding)) {
    cameraModeLog("setter_return call=%llu self=%p input_mode=%lld captureMode=unread "
                  "reason=getter_abi_unverified getter_encoding=%s", call, (void *)self,
                  (long long)inputMode, encoding ? encoding : "(absent)");
    return;  // Never cast or call an unknown getter ABI, including forwarding-only methods.
  }
  samplingCameraMode = YES;
  @try {
    NSInteger actualMode = ((CameraModeGetter)objc_msgSend)(self, getter);
    cameraModeLog("setter_return call=%llu self=%p input_mode=%lld captureMode=%lld "
                  "getter_encoding=%s", call, (void *)self, (long long)inputMode,
                  (long long)actualMode, encoding);
  } @catch (id exception) {
    // A diagnostic getter must not add an exception to a successfully returned setter.
    cameraModeLog("setter_return call=%llu self=%p input_mode=%lld captureMode=unread "
                  "reason=getter_exception exception_class=%s", call, (void *)self,
                  (long long)inputMode, cameraModeClassName(object_getClass(exception)));
  } @finally {
    samplingCameraMode = NO;
  }
}

static void cameraModeLoggedSetter(id self, SEL cmd, NSInteger mode) {
  int entryErrno = errno;
  // Installation publishes the original IMP under this same lock. A caller that
  // enters during method_setImplementation waits for publication, not for the setter.
  pthread_mutex_lock(&cameraModeHookLock);
  CameraModeSetter original = originalCameraModeSetter;
  unsigned long long call = ++nextCameraModeCall;
  pthread_mutex_unlock(&cameraModeHookLock);
  cameraModeLog("setter_enter call=%llu self=%p class=%s selector=%s input_mode=%lld",
                call, (void *)self, cameraModeClassName(object_getClass(self)),
                sel_getName(cmd), (long long)mode);
  errno = entryErrno;
  original(self, cmd, mode);  // Exactly once, unchanged arguments; exceptions propagate.
  int originalErrno = errno;
  @autoreleasepool {
    cameraModeLogReadback(self, mode, call);
  }
  errno = originalErrno;
  // Neither probe mutex is held across the original IMP or the getter, including reentry.
}

static void cameraModeTryInstall(const char *phase) {
  pthread_mutex_lock(&cameraModeHookLock);
  if (cameraModeHookInstalled) {
    pthread_mutex_unlock(&cameraModeHookLock);
    cameraModeLog("hook phase=%s status=already_installed", phase);
    return;
  }
  Class engine = objc_getClass("CAMCaptureEngine");
  SEL selector = sel_registerName("setCaptureMode:");
  Method method = engine ? cameraModeOwnInstanceMethod(engine, selector) : NULL;
  if (!method) {
    Method inherited = engine ? class_getInstanceMethod(engine, selector) : NULL;
    const char *encoding = inherited ? method_getTypeEncoding(inherited) : NULL;
    pthread_mutex_unlock(&cameraModeHookLock);
    cameraModeLog("hook phase=%s status=skipped reason=%s resolved_encoding=%s", phase,
                  engine ? "setter_not_owned" : "class_not_loaded",
                  encoding ? encoding : "(absent)");
    return;  // Never replace a superclass method through an inherited Method handle.
  }
  const char *encoding = method_getTypeEncoding(method);
  if (!encoding || strcmp(encoding, cameraModeSetterEncoding)) {
    pthread_mutex_unlock(&cameraModeHookLock);
    cameraModeLog("hook phase=%s status=skipped reason=setter_abi_unverified encoding=%s "
                  "required_encoding=%s", phase, encoding ? encoding : "(absent)",
                  cameraModeSetterEncoding);
    return;
  }
  IMP current = method_getImplementation(method);
  if (!current || current == (IMP)cameraModeLoggedSetter) {
    pthread_mutex_unlock(&cameraModeHookLock);
    cameraModeLog("hook phase=%s status=skipped reason=original_imp_unavailable", phase);
    return;
  }
  IMP previous = method_setImplementation(method, (IMP)cameraModeLoggedSetter);
  if (!previous || previous == (IMP)cameraModeLoggedSetter) {
    // Defensive rollback: even an already-entered wrapper can still forward current.
    originalCameraModeSetter = (CameraModeSetter)current;
    method_setImplementation(method, current);
    pthread_mutex_unlock(&cameraModeHookLock);
    cameraModeLog("hook phase=%s status=rolled_back reason=invalid_original_imp", phase);
    return;
  }
  originalCameraModeSetter = (CameraModeSetter)previous;
  cameraModeHookInstalled = YES;
  pthread_mutex_unlock(&cameraModeHookLock);
  cameraModeLog("hook phase=%s status=installed class=CAMCaptureEngine "
                "selector=setCaptureMode: encoding=%s", phase, encoding);
}

static void cameraModeProbeRun(const char *phase) {
  cameraModeDumpInterfaces(phase);
  cameraModeTryInstall(phase);
}

static void cameraModeMainQueueRetry(void *context) {
  (void)context;
  @autoreleasepool {
    cameraModeProbeRun("main_queue_retry");
  }
}

static void cameraModeEnqueueRetry(void *context) {
  (void)context;
  dispatch_async_f(dispatch_get_main_queue(), NULL, cameraModeMainQueueRetry);
}

__attribute__((constructor)) static void installCameraModeProbe(void) {
  @autoreleasepool {
    cameraModeProbeRun("constructor");
    // Always take one late snapshot, even if the synchronous installation succeeded.
    // No captured Objective-C objects or manually owned blocks under MRC.
    static dispatch_once_t retryOnce;
    dispatch_once_f(&retryOnce, NULL, cameraModeEnqueueRetry);
  }
}
