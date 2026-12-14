// SPDX-License-Identifier: GPL-3.0-or-later

// Stateless smoke for the DNS bridge's public CF/XPC/dispatch interfaces. Does
// not start DNS, contact a Mach service, publish configd keys, or write files.
#include <CoreFoundation/CoreFoundation.h>
#include <arpa/inet.h>
#include <dispatch/dispatch.h>
#include <errno.h>
#include <ifaddrs.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include <xpc/xpc.h>

static int failures;
static void check(int ok, const char* name) {
  printf("dnsbridge_smoke: %s %s\n", name, ok ? "PASS" : "FAIL");
  if (!ok) ++failures;
}

int main(void) {
  _Static_assert(sizeof(void*) == 8 && sizeof(size_t) == 8 && sizeof(ssize_t) == 8, "LP64");
  _Static_assert(sizeof(socklen_t) == 4, "Darwin socklen_t");
  _Static_assert(sizeof(struct sockaddr) == 16, "Darwin sockaddr");
  _Static_assert(sizeof(struct sockaddr_in) == 16, "Darwin sockaddr_in");
  _Static_assert(offsetof(struct sockaddr_in, sin_addr) == 4, "Darwin IPv4 address offset");
  _Static_assert(sizeof(struct sockaddr_storage) == 128, "Darwin sockaddr_storage");
  _Static_assert(sizeof(struct ifaddrs) == 56 && offsetof(struct ifaddrs, ifa_addr) == 24,
                 "Darwin ifaddrs");

  char* memory = malloc(32);
  if (!memory) return 1;
  memcpy(memory, "idroid-dns", 11);
  check(strlen(memory) == 10 && !strcmp(memory, "idroid-dns"), "libc-memory");
  free(memory);
  struct in_addr addr;
  char text[INET_ADDRSTRLEN];
  check(inet_pton(AF_INET, "127.0.0.1", &addr) == 1 &&
        inet_ntop(AF_INET, &addr, text, sizeof text) && !strcmp(text, "127.0.0.1") &&
        ntohl(addr.s_addr) == INADDR_LOOPBACK, "libc-inet");
  errno = 0;
  check(close(-1) == -1 && errno == EBADF, "libc-errno");

  CFStringRef string = CFStringCreateWithCString(NULL, "idroid-dns", kCFStringEncodingUTF8);
  check(string && CFEqual(string, CFSTR("idroid-dns")), "cf-string-constant");
  char copied[32];
  check(string && CFStringGetCString(string, copied, sizeof copied, kCFStringEncodingUTF8) &&
        !strcmp(copied, "idroid-dns"), "cf-string-utf8");
  const void* values[] = {string};
  CFArrayRef array = string ? CFArrayCreate(NULL, values, 1, &kCFTypeArrayCallBacks) : NULL;
  check(array && CFArrayGetCount(array) == 1 &&
        CFEqual(CFArrayGetValueAtIndex(array, 0), CFSTR("idroid-dns")), "cf-array-callbacks");
  const void* keys[] = {CFSTR("name")};
  CFDictionaryRef dictionary = string ? CFDictionaryCreate(NULL, keys, values, 1,
      &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks) : NULL;
  check(dictionary && CFEqual(CFDictionaryGetValue(dictionary, CFSTR("name")), string),
        "cf-dictionary-callbacks");
  if (dictionary) CFRelease(dictionary);
  if (array) CFRelease(array);
  if (string) CFRelease(string);

  xpc_object_t xdict = xpc_dictionary_create(NULL, NULL, 0);
  if (!xdict) return 1;
  xpc_dictionary_set_string(xdict, "name", "idroid-dns");
  xpc_dictionary_set_int64(xdict, "error", -65562);
  xpc_dictionary_set_uint64(xdict, "id", UINT64_C(0x1020304050607080));
  const uint8_t bytes[] = {127, 0, 0, 1};
  xpc_dictionary_set_data(xdict, "address", bytes, sizeof bytes);
  size_t count = 0;
  const void* data = xpc_dictionary_get_data(xdict, "address", &count);
  const char* name = xpc_dictionary_get_string(xdict, "name");
  check(xpc_get_type(xdict) == XPC_TYPE_DICTIONARY && name && !strcmp(name, "idroid-dns") &&
        xpc_dictionary_get_int64(xdict, "error") == -65562 &&
        xpc_dictionary_get_uint64(xdict, "id") == UINT64_C(0x1020304050607080) &&
        data && count == sizeof bytes && !memcmp(data, bytes, count), "xpc-dictionary");
  xpc_object_t xarray = xpc_array_create(NULL, 0);
  if (!xarray) { xpc_release(xdict); return 1; }
  xpc_object_t child = xpc_dictionary_create(NULL, NULL, 0);
  if (!child) { xpc_release(xarray); xpc_release(xdict); return 1; }
  xpc_dictionary_set_uint64(child, "rtype", 1);
  xpc_array_append_value(xarray, child);
  xpc_dictionary_set_value(xdict, "results", xarray);
  check(xpc_array_get_count(xarray) == 1 &&
        xpc_dictionary_get_value(xdict, "results") == xarray, "xpc-array-nested");
  xpc_release(child);
  xpc_release(xarray);
  xpc_release(xdict);

  dispatch_queue_t queue = dispatch_queue_create("dev.idroid.dns.smoke", NULL);
  dispatch_semaphore_t semaphore = dispatch_semaphore_create(0);
  if (!queue || !semaphore) return 1;
  __block int dispatched = 0;
  dispatch_async(queue, ^{ dispatched = 1; dispatch_semaphore_signal(semaphore); });
  long waited = dispatch_semaphore_wait(semaphore,
      dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC));
  check(waited == 0 && dispatched == 1, "dispatch-block-byref");
  // On timeout the outstanding block can still use the semaphore; process exit
  // cleans it up instead of releasing a potentially live object.
  if (waited != 0) return 1;
  dispatch_release(semaphore);

  dispatch_semaphore_t cancelled = dispatch_semaphore_create(0);
  if (!cancelled) return 1;
  dispatch_source_t timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, queue);
  if (!timer) return 1;
  __block int fired = 0;
  dispatch_source_set_event_handler(timer, ^{ fired = 1; dispatch_source_cancel(timer); });
  dispatch_source_set_cancel_handler(timer, ^{ dispatch_semaphore_signal(cancelled); });
  dispatch_source_set_timer(timer, dispatch_time(DISPATCH_TIME_NOW, 10 * 1000 * 1000),
                            DISPATCH_TIME_FOREVER, 0);
  dispatch_resume(timer);
  waited = dispatch_semaphore_wait(cancelled,
      dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC));
  check(waited == 0 && fired == 1, "dispatch-timer-cancel");
  if (waited != 0) return 1;
  dispatch_release(timer);
  dispatch_release(cancelled);
  dispatch_release(queue);
  printf("dnsbridge_smoke: %s (%d failures)\n", failures ? "FAIL" : "PASS", failures);
  return failures ? 1 : 0;
}
