#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later

# Build only project-owned guest programs. Never downloads or accepts an Apple SDK.
# Default: minimal independently written API declarations, not an ABI-validated SDK.
set -euo pipefail
cd "$(dirname "$0")/.."
ROOT=$PWD
O=$(realpath -m "${DNS_LINUX_OUT:-build/round1-dns-build}")
case "$O/" in "$ROOT/build/"*) ;; *) echo 'DNS_LINUX_OUT must be inside build/' >&2; exit 2;; esac
mkdir -p "$O"
LLVM=${DNS_LLVM_BIN:-${ANDROID_NDK:-$HOME/.cache/idroid-offline-toolchains/android-ndk-r29}/toolchains/llvm/prebuilt/linux-x86_64/bin}
for tool in clang llvm-nm llvm-objdump; do
  test -x "$LLVM/$tool" || { echo "Missing $LLVM/$tool; set DNS_LLVM_BIN" >&2; exit 2; }
done
LINKER=${DNS_LD64:-$O/llvm-nightly/root/usr/bin/ld64.lld-24}
if [ -d "$O/llvm-nightly/root/usr/lib/x86_64-linux-gnu" ]; then
  export LD_LIBRARY_PATH="$O/llvm-nightly/root/usr/lib/x86_64-linux-gnu${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
fi
test -x "$LINKER" || { echo 'Set DNS_LD64 to an arm64e-capable linker (LLD 24 tested); NDK LLD 21 is insufficient' >&2; exit 2; }
LDID=${LDID:-$O/ldid-src/ldid}
command -v "$LDID" >/dev/null || { echo 'Set LDID to a normally built ldid (see docs/dns-linux-build.md)' >&2; exit 2; }
MIN=${DNS_IOS_MIN:-27.0}

if [ -n "${IOS_SDK:-}" ]; then
  test -d "$IOS_SDK/usr/include" || { echo 'Invalid IOS_SDK' >&2; exit 2; }
  MODE=authorized-sdk
  INCLUDES=(-isysroot "$IOS_SDK")
  LIBRARIES=(-syslibroot "$IOS_SDK" -lSystem -framework CoreFoundation -framework SystemConfiguration)
  SDK_VERSION=${DNS_IOS_SDK_VERSION:?Set DNS_IOS_SDK_VERSION to your authorized SDK version}
else
  MODE=clean-room-declarations
  SDK_VERSION=$MIN
  python3 - "$O" <<'PY'
# SPDX-License-Identifier: GPL-3.0-or-later
import pathlib, sys
out = pathlib.Path(sys.argv[1])
inc = out / 'interfaces/include'
inc.mkdir(parents=True, exist_ok=True)
# Public API names/types; libc constants/layouts independently expressed from
# kernel/darwin.h, kernel/bsd_if.cpp and the project's already-running idroid-dns.
# Opaque CF callback records are never dereferenced here. No Apple implementation.
header = r'''// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-room declarations ONLY: not an Apple SDK and not runtime ABI validation.
#ifndef IDROID_DNS_API_H
#define IDROID_DNS_API_H
typedef __SIZE_TYPE__ size_t;
typedef __PTRDIFF_TYPE__ ptrdiff_t;
typedef __INTPTR_TYPE__ intptr_t;
typedef __UINTPTR_TYPE__ uintptr_t;
typedef __INT8_TYPE__ int8_t;
typedef __UINT8_TYPE__ uint8_t;
typedef __INT16_TYPE__ int16_t;
typedef __UINT16_TYPE__ uint16_t;
typedef __INT32_TYPE__ int32_t;
typedef __UINT32_TYPE__ uint32_t;
typedef __INT64_TYPE__ int64_t;
typedef __UINT64_TYPE__ uint64_t;
typedef intptr_t ssize_t;
typedef uint32_t socklen_t;
#define NULL ((void*)0)
#define offsetof(t, m) __builtin_offsetof(t, m)
#define UINT64_C(n) n##ULL
int* __error(void);
#define errno (*__error())
enum { ENOENT = 2, EINTR = 4, EIO = 5, EBADF = 9, ENOMEM = 12, EINVAL = 22,
       EAGAIN = 35, EWOULDBLOCK = 35, ETIMEDOUT = 60, ENOSYS = 78 };
enum { F_GETFL = 3, F_SETFL = 4, O_NONBLOCK = 4, AF_INET = 2, PF_ROUTE = 17,
       SOCK_DGRAM = 2, CTL_NET = 4, INET_ADDRSTRLEN = 16 };
#define INADDR_LOOPBACK 0x7f000001U
#define htons(x) __builtin_bswap16((uint16_t)(x))
#define ntohs(x) __builtin_bswap16((uint16_t)(x))
#define htonl(x) __builtin_bswap32((uint32_t)(x))
#define ntohl(x) __builtin_bswap32((uint32_t)(x))
struct in_addr { uint32_t s_addr; };
struct sockaddr { uint8_t sa_len, sa_family; char sa_data[14]; };
struct sockaddr_in { uint8_t sin_len, sin_family; uint16_t sin_port;
  struct in_addr sin_addr; char sin_zero[8]; };
struct sockaddr_storage { uint8_t ss_len, ss_family; char pad1[6];
  int64_t alignment; char pad2[112]; };
struct ifaddrs { struct ifaddrs* ifa_next; char* ifa_name; unsigned ifa_flags;
  struct sockaddr *ifa_addr, *ifa_netmask, *ifa_dstaddr; void* ifa_data; };
typedef struct idroid_opaque_file FILE;
extern FILE* __stderrp;
#define stderr __stderrp
int printf(const char*, ...) __attribute__((format(printf, 1, 2)));
int fprintf(FILE*, const char*, ...) __attribute__((format(printf, 2, 3)));
int snprintf(char*, size_t, const char*, ...) __attribute__((format(printf, 3, 4)));
void* malloc(size_t);
void free(void*);
void exit(int) __attribute__((noreturn));
void* memcpy(void*, const void*, size_t);
void* memset(void*, int, size_t);
int memcmp(const void*, const void*, size_t);
int strcmp(const char*, const char*);
size_t strlen(const char*);
char* strerror(int);
int socket(int, int, int);
int bind(int, const struct sockaddr*, socklen_t);
ssize_t recvfrom(int, void*, size_t, int, struct sockaddr*, socklen_t*);
ssize_t sendto(int, const void*, size_t, int, const struct sockaddr*, socklen_t);
int close(int);
int fcntl(int, int, ...);
int getifaddrs(struct ifaddrs**);
void freeifaddrs(struct ifaddrs*);
unsigned if_nametoindex(const char*);
const char* inet_ntop(int, const void*, char*, socklen_t);
int inet_pton(int, const char*, void*);
int sysctl(const int*, unsigned, void*, size_t*, const void*, size_t);
int sysctlbyname(const char*, void*, size_t*, const void*, size_t);
typedef unsigned char Boolean;
typedef long CFIndex;
typedef uint32_t CFStringEncoding;
typedef const void* CFTypeRef;
typedef const void* CFPropertyListRef;
typedef const struct __CFAllocator* CFAllocatorRef;
typedef const struct __CFString* CFStringRef;
typedef const struct __CFArray* CFArrayRef;
typedef const struct __CFDictionary* CFDictionaryRef;
typedef struct CFArrayCallBacks CFArrayCallBacks;
typedef struct CFDictionaryKeyCallBacks CFDictionaryKeyCallBacks;
typedef struct CFDictionaryValueCallBacks CFDictionaryValueCallBacks;
extern const CFArrayCallBacks kCFTypeArrayCallBacks;
extern const CFDictionaryKeyCallBacks kCFTypeDictionaryKeyCallBacks;
extern const CFDictionaryValueCallBacks kCFTypeDictionaryValueCallBacks;
enum { kCFStringEncodingUTF8 = 0x08000100 };
#define CFSTR(s) ((CFStringRef)__builtin___CFStringMakeConstantString(s))
CFStringRef CFStringCreateWithCString(CFAllocatorRef, const char*, CFStringEncoding);
Boolean CFStringGetCString(CFStringRef, char*, CFIndex, CFStringEncoding);
CFArrayRef CFArrayCreate(CFAllocatorRef, const void**, CFIndex, const CFArrayCallBacks*);
CFIndex CFArrayGetCount(CFArrayRef);
const void* CFArrayGetValueAtIndex(CFArrayRef, CFIndex);
CFDictionaryRef CFDictionaryCreate(CFAllocatorRef, const void**, const void**, CFIndex,
  const CFDictionaryKeyCallBacks*, const CFDictionaryValueCallBacks*);
const void* CFDictionaryGetValue(CFDictionaryRef, const void*);
Boolean CFEqual(CFTypeRef, CFTypeRef);
void CFRelease(CFTypeRef);
typedef struct dispatch_queue_s* dispatch_queue_t;
typedef const struct dispatch_queue_attr_s* dispatch_queue_attr_t;
typedef struct dispatch_source_s* dispatch_source_t;
typedef struct dispatch_semaphore_s* dispatch_semaphore_t;
typedef const struct dispatch_source_type_s* dispatch_source_type_t;
typedef uint64_t dispatch_time_t;
typedef void (^dispatch_block_t)(void);
extern const struct dispatch_source_type_s _dispatch_source_type_read;
extern const struct dispatch_source_type_s _dispatch_source_type_timer;
#define DISPATCH_SOURCE_TYPE_READ (&_dispatch_source_type_read)
#define DISPATCH_SOURCE_TYPE_TIMER (&_dispatch_source_type_timer)
#define DISPATCH_TIME_NOW 0ULL
#define DISPATCH_TIME_FOREVER (~0ULL)
#define NSEC_PER_SEC 1000000000ULL
#define QOS_CLASS_USER_INITIATED 0x19U
dispatch_queue_t dispatch_queue_create(const char*, dispatch_queue_attr_t);
dispatch_queue_t dispatch_get_global_queue(intptr_t, uintptr_t);
void dispatch_async(dispatch_queue_t, dispatch_block_t);
void dispatch_main(void) __attribute__((noreturn));
void dispatch_release(void*);
void dispatch_resume(void*);
dispatch_source_t dispatch_source_create(dispatch_source_type_t, uintptr_t, uintptr_t, dispatch_queue_t);
void dispatch_source_set_event_handler(dispatch_source_t, dispatch_block_t);
void dispatch_source_set_cancel_handler(dispatch_source_t, dispatch_block_t);
void dispatch_source_cancel(dispatch_source_t);
void dispatch_source_set_timer(dispatch_source_t, dispatch_time_t, uint64_t, uint64_t);
dispatch_time_t dispatch_time(dispatch_time_t, int64_t);
dispatch_semaphore_t dispatch_semaphore_create(long);
long dispatch_semaphore_signal(dispatch_semaphore_t);
long dispatch_semaphore_wait(dispatch_semaphore_t, dispatch_time_t);
typedef void* xpc_object_t;
typedef struct _xpc_connection_s* xpc_connection_t;
typedef const struct _xpc_type_s* xpc_type_t;
typedef void (^xpc_handler_t)(xpc_object_t);
extern const struct _xpc_type_s _xpc_type_dictionary, _xpc_type_connection, _xpc_type_error;
#define XPC_TYPE_DICTIONARY (&_xpc_type_dictionary)
#define XPC_TYPE_CONNECTION (&_xpc_type_connection)
#define XPC_TYPE_ERROR (&_xpc_type_error)
#define XPC_CONNECTION_MACH_SERVICE_LISTENER 1ULL
xpc_type_t xpc_get_type(xpc_object_t);
xpc_object_t xpc_retain(xpc_object_t);
void xpc_release(xpc_object_t);
void xpc_connection_set_event_handler(xpc_connection_t, xpc_handler_t);
void xpc_connection_cancel(xpc_connection_t);
void xpc_connection_resume(xpc_connection_t);
void xpc_connection_send_message(xpc_connection_t, xpc_object_t);
xpc_object_t xpc_dictionary_create(const char* const*, const xpc_object_t*, size_t);
xpc_object_t xpc_dictionary_create_reply(xpc_object_t);
const char* xpc_dictionary_get_string(xpc_object_t, const char*);
uint64_t xpc_dictionary_get_uint64(xpc_object_t, const char*);
int64_t xpc_dictionary_get_int64(xpc_object_t, const char*);
xpc_object_t xpc_dictionary_get_value(xpc_object_t, const char*);
const void* xpc_dictionary_get_data(xpc_object_t, const char*, size_t*);
void xpc_dictionary_set_string(xpc_object_t, const char*, const char*);
void xpc_dictionary_set_uint64(xpc_object_t, const char*, uint64_t);
void xpc_dictionary_set_int64(xpc_object_t, const char*, int64_t);
void xpc_dictionary_set_data(xpc_object_t, const char*, const void*, size_t);
void xpc_dictionary_set_value(xpc_object_t, const char*, xpc_object_t);
xpc_object_t xpc_array_create(const xpc_object_t*, size_t);
void xpc_array_append_value(xpc_object_t, xpc_object_t);
size_t xpc_array_get_count(xpc_object_t);
#endif
'''
(inc / 'idroid-dns-api.h').write_text(header)
for name in ['CoreFoundation/CoreFoundation.h', 'dispatch/dispatch.h', 'xpc/xpc.h',
             'arpa/inet.h', 'errno.h', 'fcntl.h', 'ifaddrs.h', 'net/if.h', 'netinet/in.h',
             'stddef.h', 'stdint.h', 'stdio.h', 'stdlib.h', 'string.h', 'sys/socket.h',
             'sys/sysctl.h', 'unistd.h']:
    path = inc / name
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text('// SPDX-License-Identifier: GPL-3.0-or-later\n#include <idroid-dns-api.h>\n')

# Text link stubs contain only symbol names and install IDs (no code/data).
# The project-owned, previously running idroid-dns binary confirms these IDs.
stubs = {
 'CoreFoundation': ('/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation', '''
 CFArrayCreate CFArrayGetCount CFArrayGetValueAtIndex CFDictionaryCreate CFDictionaryGetValue
 CFEqual CFRelease CFStringCreateWithCString CFStringGetCString kCFTypeArrayCallBacks
 kCFTypeDictionaryKeyCallBacks kCFTypeDictionaryValueCallBacks __CFConstantStringClassReference'''),
 'SystemConfiguration': ('/System/Library/Frameworks/SystemConfiguration.framework/SystemConfiguration', '''
 SCDynamicStoreCopyValue SCDynamicStoreCreate SCDynamicStoreSetMultiple SCError SCErrorString'''),
 'System': ('/usr/lib/libSystem.B.dylib', '''
 _Block_object_assign _Block_object_dispose _NSConcreteGlobalBlock _NSConcreteStackBlock
 __error __stack_chk_fail __stack_chk_guard __stderrp _dispatch_source_type_read
 _dispatch_source_type_timer _xpc_type_connection _xpc_type_dictionary _xpc_type_error
 bind close dispatch_async dispatch_get_global_queue dispatch_main dispatch_queue_create
 dispatch_release dispatch_resume dispatch_source_create dispatch_source_set_event_handler
 dispatch_source_set_cancel_handler dispatch_source_cancel dispatch_source_set_timer dispatch_time
 dispatch_semaphore_create dispatch_semaphore_signal dispatch_semaphore_wait exit fcntl fprintf
 free fwrite freeifaddrs getifaddrs if_nametoindex inet_ntop inet_pton malloc memcmp memcpy memset
 printf recvfrom sendto snprintf socket strcmp strerror strlen sysctl sysctlbyname
 xpc_array_append_value xpc_array_create xpc_array_get_count xpc_connection_cancel
 xpc_connection_create_mach_service xpc_connection_resume xpc_connection_send_message
 xpc_connection_set_event_handler xpc_dictionary_create xpc_dictionary_create_reply
 xpc_dictionary_get_string xpc_dictionary_get_uint64 xpc_dictionary_get_int64
 xpc_dictionary_get_data xpc_dictionary_get_value xpc_dictionary_set_data xpc_dictionary_set_int64
 xpc_dictionary_set_string xpc_dictionary_set_uint64 xpc_dictionary_set_value xpc_get_type
 xpc_release xpc_retain''')
}
lib = out / 'interfaces/lib'
lib.mkdir(parents=True, exist_ok=True)
for name, (install_id, symbols) in stubs.items():
    exports = ', '.join('_' + s for s in symbols.split())
    if name == 'System':
        exports += ', dyld_stub_binder'  # Mach-O lazy binding entry point (no C underscore).
    (lib / (name + '.tbd')).write_text(
        '--- !tapi-tbd\n# SPDX-License-Identifier: GPL-3.0-or-later\n'
        'tbd-version: 4\ntargets: [ arm64e-ios ]\ninstall-name: ' + install_id + '\n'
        'current-version: 1.0\ncompatibility-version: 1.0\nexports:\n'
        '  - targets: [ arm64e-ios ]\n    symbols: [ ' + exports + ' ]\n...\n')
PY
  INCLUDES=(-nostdinc -I "$O/interfaces/include")
  LIBRARIES=("$O/interfaces/lib/CoreFoundation.tbd" "$O/interfaces/lib/SystemConfiguration.tbd" "$O/interfaces/lib/System.tbd")
fi

"$LLVM/clang" --version > "$O/toolchain.txt"
"$LINKER" --version >> "$O/toolchain.txt"
for name in idroid-dns dnsbridge_smoke; do
  if [ "$name" = idroid-dns ]; then src=guest/dns/idroid-dns.c; else src=tests/guest/dnsbridge_smoke.c; fi
  "$LLVM/clang" -target "arm64e-apple-ios$MIN" "${INCLUDES[@]}" \
    -std=c11 -O1 -g -Wall -Wextra -Werror -fblocks -fptrauth-calls -fptrauth-intrinsics -fstack-protector-strong -c "$src" -o "$O/$name.o"
  "$LINKER" -arch arm64e -platform_version ios "$MIN" "$SDK_VERSION" -e _main \
    -adhoc_codesign -fixup_chains -o "$O/$name" "$O/$name.o" "${LIBRARIES[@]}"
  if [ "$name" = idroid-dns ]; then
    "$LDID" -Cadhoc -Sguest/dns/idroid-dns.entitlements "$O/$name"
  else
    "$LDID" -Cadhoc -S "$O/$name"
  fi
  "$LLVM/llvm-objdump" --macho --dylibs-used --private-headers "$O/$name" > "$O/$name.macho.txt"
  "$LLVM/llvm-nm" -u "$O/$name" > "$O/$name.imports.txt"
done

# One stdlib verifier for project-owned artifacts; no Apple trust or SDK input.
python3 - "$O" "$MODE" <<'PY'
# SPDX-License-Identifier: GPL-3.0-or-later
import json, pathlib, plistlib, runpy, sys
out, mode = pathlib.Path(sys.argv[1]), sys.argv[2]
validate = runpy.run_path('scripts/macho-smoke-verify.py')['validate_macho']
expected = plistlib.loads(pathlib.Path('guest/dns/idroid-dns.entitlements').read_bytes())
dependencies = ['/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation',
                '/System/Library/Frameworks/SystemConfiguration.framework/SystemConfiguration',
                '/usr/lib/libSystem.B.dylib']
records = [validate((out / name).read_bytes(), name,
                    expected if name == 'idroid-dns' else None, dependencies, mode)
           for name in ['idroid-dns', 'dnsbridge_smoke']]
for record in records:
    print(json.dumps(record, sort_keys=True))
(out / 'build-report.json').write_text(json.dumps(records, indent=2) + '\n')
PY
echo "Built $O/idroid-dns and $O/dnsbridge_smoke ($MODE); guest runtime smoke still required."
