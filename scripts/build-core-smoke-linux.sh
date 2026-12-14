#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Build project-owned stateless smoke only; no downloads, SDK agreements or deployment.
set -euo pipefail
cd "$(dirname "$0")/.."
ROOT=$PWD
O=$(realpath -m "${CORE_SMOKE_OUT:-build/core-smoke}")
case "$O/" in "$ROOT/build/"*) ;; *) echo 'CORE_SMOKE_OUT must be inside build/' >&2; exit 2;; esac
mkdir -p "$O"
TOOLS=$(realpath -m "${CORE_SMOKE_TOOLS:-build/round1-dns-build}")
LLVM=${CORE_LLVM_BIN:-${ANDROID_NDK:-$HOME/.cache/idroid-offline-toolchains/android-ndk-r29}/toolchains/llvm/prebuilt/linux-x86_64/bin}
for tool in clang llvm-nm llvm-objdump; do
  test -x "$LLVM/$tool" || { echo "Missing $LLVM/$tool; set CORE_LLVM_BIN" >&2; exit 2; }
done
LINKER=${CORE_LD64:-$TOOLS/llvm-nightly/root/usr/bin/ld64.lld-24}
LDID=${LDID:-$TOOLS/ldid-src/ldid}
if [ -d "$TOOLS/llvm-nightly/root/usr/lib/x86_64-linux-gnu" ]; then
  export LD_LIBRARY_PATH="$TOOLS/llvm-nightly/root/usr/lib/x86_64-linux-gnu${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
fi
test -x "$LINKER" || { echo 'Set CORE_LD64 to an arm64e-capable linker (LLD 24 tested)' >&2; exit 2; }
command -v "$LDID" >/dev/null || { echo 'Set LDID to normally built ldid; see docs/dns-linux-build.md' >&2; exit 2; }
MIN=${CORE_IOS_MIN:-27.0}
if [ -n "${IOS_SDK:-}" ]; then
  test -d "$IOS_SDK/usr/include" || { echo 'Invalid IOS_SDK' >&2; exit 2; }
  MODE=authorized-sdk
  INCLUDES=(-isysroot "$IOS_SDK")
  LIBRARIES=(-syslibroot "$IOS_SDK" -lSystem)
  SDK_VERSION=${CORE_IOS_SDK_VERSION:?Set CORE_IOS_SDK_VERSION to your authorized SDK version}
else
  MODE=clean-room-declarations
  SDK_VERSION=$MIN
  python3 - "$O" <<'PY'
# SPDX-License-Identifier: GPL-3.0-or-later
import pathlib, sys
out = pathlib.Path(sys.argv[1])
inc = out / 'interfaces/include'
inc.mkdir(parents=True, exist_ok=True)
# Public libc/dlfcn shapes only, independently written. No implementation or Apple SDK.
# Darwin RTLD values follow the project's public dlsym smoke and kernel/darwin.h.
header = '''/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef IDROID_CORE_PUBLIC_C_H
#define IDROID_CORE_PUBLIC_C_H
#define NULL ((void*)0)
typedef __SIZE_TYPE__ size_t;
typedef __INT8_TYPE__ int8_t;
typedef __UINT8_TYPE__ uint8_t;
typedef __INT16_TYPE__ int16_t;
typedef __UINT16_TYPE__ uint16_t;
typedef __INT32_TYPE__ int32_t;
typedef __UINT32_TYPE__ uint32_t;
typedef __INT64_TYPE__ int64_t;
typedef __UINT64_TYPE__ uint64_t;
#define UINT32_MAX 0xffffffffU
#define UINT64_C(x) x##ULL
#define INT64_C(x) x##LL
#define offsetof(t, m) __builtin_offsetof(t, m)
typedef struct idroid_opaque_file FILE;
extern FILE* __stderrp;
#define stderr __stderrp
int printf(const char*, ...) __attribute__((format(printf, 1, 2)));
int fprintf(FILE*, const char*, ...) __attribute__((format(printf, 2, 3)));
void* memcpy(void*, const void*, size_t);
void* memset(void*, int, size_t);
int memcmp(const void*, const void*, size_t);
int strcmp(const char*, const char*);
int strncmp(const char*, const char*, size_t);
size_t strlen(const char*);
char* strstr(const char*, const char*);
enum { RTLD_LAZY=1, RTLD_NOW=2, RTLD_LOCAL=4 };
#define RTLD_DEFAULT ((void*)(__INTPTR_TYPE__)-2)
void* dlopen(const char*, int);
void* dlsym(void*, const char*);
int dlclose(void*);
#endif
'''
(inc / 'idroid-core-public-c.h').write_text(header)
for name in ['dlfcn.h', 'stddef.h', 'stdint.h', 'stdio.h', 'string.h']:
    (inc / name).write_text('/* SPDX-License-Identifier: GPL-3.0-or-later */\n#include <idroid-core-public-c.h>\n')
lib = out / 'interfaces/lib'
lib.mkdir(parents=True, exist_ok=True)
symbols = '''__stack_chk_fail __stack_chk_guard __stderrp bzero dlopen dlsym dlclose fprintf
fwrite fputs puts printf memcmp memcpy memset strcmp strncmp strlen strstr'''.split()
(lib / 'System.tbd').write_text(
    '--- !tapi-tbd\n# SPDX-License-Identifier: GPL-3.0-or-later\n'
    'tbd-version: 4\ntargets: [ arm64e-ios ]\ninstall-name: /usr/lib/libSystem.B.dylib\n'
    'current-version: 1.0\ncompatibility-version: 1.0\nexports:\n'
    '  - targets: [ arm64e-ios ]\n    symbols: [ ' + ', '.join('_' + s for s in symbols) + ', dyld_stub_binder ]\n...\n')
PY
  INCLUDES=(-nostdinc -I "$O/interfaces/include")
  LIBRARIES=("$O/interfaces/lib/System.tbd")
fi
"$LLVM/clang" --version > "$O/toolchain.txt"
"$LINKER" --version >> "$O/toolchain.txt"
"$LLVM/clang" -target "arm64e-apple-ios$MIN" "${INCLUDES[@]}" \
  -std=c11 -O1 -g -Wall -Wextra -Werror -fptrauth-calls -fptrauth-intrinsics \
  -fstack-protector-strong -c tests/guest/virtual_core_devices.c -o "$O/virtual_core_devices.o"
"$LINKER" -arch arm64e -platform_version ios "$MIN" "$SDK_VERSION" -e _main \
  -adhoc_codesign -fixup_chains -o "$O/virtual_core_devices" \
  "$O/virtual_core_devices.o" "${LIBRARIES[@]}"
"$LDID" -Cadhoc -S "$O/virtual_core_devices"
"$LLVM/llvm-objdump" --macho --dylibs-used --private-headers "$O/virtual_core_devices" > "$O/virtual_core_devices.macho.txt"
"$LLVM/llvm-nm" -u "$O/virtual_core_devices" > "$O/virtual_core_devices.imports.txt"

# Compatibility entry point delegates to the common source, never a copied parser.
python3 scripts/macho-smoke-verify.py "$O/virtual_core_devices" --mode "$MODE" \
  --dependency /usr/lib/libSystem.B.dylib --compat-wrapper "$O/verify-signature.py" > "$O/build-report.json"
printf 'Built %s (%s); signature verified, guest runtime still required.\n' "$O/virtual_core_devices" "$MODE"

# Opt-in Linux client negatives, never a fake successful SEP/baseband transport.
if [ "${CORE_SMOKE_HOST_TESTS:-0}" = 1 ]; then
  python3 - "$ROOT" "$O" <<'PYHOST'
# SPDX-License-Identifier: GPL-3.0-or-later
# Offline client-failure tests only. This is deliberately NOT an IOKit/model emulator.
import json, os, pathlib, struct, subprocess, sys
root, out = map(pathlib.Path, sys.argv[1:3])
shim = r'''/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "virtual_core_devices.hpp"
uint32_t mach_task_self_ = 99;
static int is(const char *s) { const char *v = getenv("CORE_SHIM_CASE"); return v && !strcmp(v, s); }
void *IOServiceMatching(const char *s) { return (void *)s; }
uint32_t IOServiceGetMatchingService(uint32_t p, void *m) {
    (void)p; if (is("absent")) return 0;
    return !strcmp((const char *)m, IDROID_VC_SEP_SERVICE) ? 1 : 2;
}
int32_t IOServiceOpen(uint32_t s, uint32_t task, uint32_t type, uint32_t *c) {
    (void)task; if (type) return (int32_t)0xe00002c7; *c=s+10; return 0;
}
int32_t IOServiceClose(uint32_t c) { (void)c; return 0; }
int32_t IOObjectRelease(uint32_t s) { (void)s; return 0; }
int32_t IOConnectCallStructMethod(uint32_t c, uint32_t method, const void *in, size_t n,
                                 void *out, size_t *size) {
    (void)c; (void)in; (void)n;
    if (is("transport-error")) return (int32_t)0xe00002d8;
    if (method && !is("accept-unknown")) return (int32_t)0xe00002c7;
    if (*size != sizeof(struct idroid_vc_sep_info)) return (int32_t)0xe00002c2;
    struct idroid_vc_sep_info info = {0};
    info.header.version=IDROID_VC_VERSION; info.header.size=sizeof info;
    info.source=1; info.locked=1; info.max_data=256; info.max_keys=64;
    memcpy(info.source_label,"SOFTWARE_SIMULATED",18);
    if (is("hardware-claim")) info.hardware_protected=1;
    if (is("apple-claim")) info.apple_credentials=1;
    if (is("unexpected-test-authorization")) info.test_unlock_authorized=1;
    if (is("wrong-source")) info.source=0;
    if (is("bad-header")) info.header.version=2;
    memcpy(out,&info,sizeof info);
    if (is("short-output")) --*size;
    return 0;
}
'''
(out / 'negative-call-shim.c').write_text(shim)
cc = os.environ.get('CORE_HOST_CC', 'cc')
subprocess.run([cc, '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror', '-shared', '-fPIC',
                '-I', str(root / 'kernel'), str(out / 'negative-call-shim.c'),
                '-o', str(out / 'negative-call-shim.so')], check=True)
client = out / 'virtual_core_devices-host-negative'
subprocess.run([cc, '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror',
                '-DIDROID_VC_IOKIT_PATH="' + str(out / 'negative-call-shim.so') + '"',
                str(root / 'tests/guest/virtual_core_devices.c'), '-ldl', '-o', str(client)], check=True)
cases = [
    ('absent', [], 0, 'PASS virtual_core_devices DEFAULT'),
    ('present', [], 1, 'default publishes neither core test service'),
    ('absent', ['--expect-enabled'], 1, 'explicit profile publishes both owned services'),
    ('hardware-claim', ['--expect-enabled'], 1, 'SEP starts OFF/locked'),
    ('apple-claim', ['--expect-enabled'], 1, 'SEP starts OFF/locked'),
    ('wrong-source', ['--expect-enabled'], 1, 'SEP starts OFF/locked'),
    ('unexpected-test-authorization', ['--expect-enabled'], 1, 'SEP starts OFF/locked'),
    ('present', ['--expect-enabled', '--expect-test-unlock'], 1, 'SEP starts OFF/locked'),
    ('short-output', ['--expect-enabled'], 1, 'SEP starts OFF/locked'),
    ('bad-header', ['--expect-enabled'], 1, 'SEP starts OFF/locked'),
    ('transport-error', ['--expect-enabled'], 1, 'SEP starts OFF/locked'),
    ('accept-unknown', ['--expect-enabled'], 1, 'SEP unknown selector unsupported'),
    ('absent', ['--p256'], 1, 'optional crypto/fork flags require enabled mode'),
    ('absent', ['--unknown'], 2, 'usage: virtual_core_devices'),
]
records = []
for case, args, code, marker in cases:
    env = dict(os.environ, CORE_SHIM_CASE=case, LD_PRELOAD=str(out / 'negative-call-shim.so'))
    result = subprocess.run([str(client), *args], env=env, capture_output=True, text=True, timeout=10)
    assert result.returncode == code and marker in result.stdout + result.stderr, (case, args, result.returncode, result.stdout, result.stderr)
    records.append(dict(case=case, args=args, exit=code, expected_marker=marker))
# Reject normal IOKit dlopen failure as failure, not default-absence success.
missing = out / 'virtual_core_devices-host-missing-framework'
subprocess.run([cc, '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror',
                '-DIDROID_VC_IOKIT_PATH="/idroid/nonexistent/IOKit"',
                str(root / 'tests/guest/virtual_core_devices.c'), '-ldl', '-o', str(missing)], check=True)
result = subprocess.run([str(missing)], capture_output=True, text=True, timeout=10)
assert result.returncode == 1 and 'load actual public IOKit framework' in result.stderr
records.append(dict(case='missing-framework', exit=1))
original = (out / 'virtual_core_devices').read_bytes()
for case in ['code-byte', 'subtype', 'adhoc-flags']:
    b = bytearray(original)
    if case == 'code-byte':
        b[16384] ^= 1
    elif case == 'subtype':
        struct.pack_into('<I', b, 8, 0)
    else:
        h = struct.unpack_from('<8I', b)
        pos = 32
        for _ in range(h[4]):
            cmd, length = struct.unpack_from('<II', b, pos)
            if cmd == 0x1d: offset = struct.unpack_from('<I', b, pos + 8)[0]
            pos += length
        slots = struct.unpack_from('>I', b, offset + 8)[0]
        for i in range(slots):
            slot, at = struct.unpack_from('>II', b, offset + 12 + i * 8)
            if struct.unpack_from('>I', b, offset + at)[0] == 0xfade0c02:
                struct.pack_into('>I', b, offset + at + 12, 0)
    path = out / ('signature-negative-' + case)
    path.write_bytes(b)
    result = subprocess.run([sys.executable, str(out / 'verify-signature.py'), str(path)], capture_output=True, text=True, timeout=10)
    assert result.returncode != 0, case
    records.append(dict(case='signature-' + case, rejected=True))
# The output guard must reject outside build/ before constructing any build inputs.
env = dict(os.environ, CORE_SMOKE_OUT='/tmp/idroid-core-smoke-guard-probe')
result = subprocess.run(['bash', str(root / 'scripts/build-core-smoke-linux.sh')], env=env,
                        capture_output=True, text=True, timeout=10)
assert result.returncode == 2 and 'CORE_SMOKE_OUT must be inside build/' in result.stderr
records.append(dict(case='output-path-guard', exit=2))
report = dict(kind='offline client and signature validation only', tests=records,
              passed=True, guest_runtime='not executed', owned_backend='not implemented by shim')
(out / 'host-negative-report.json').write_text(json.dumps(report, indent=2) + '\n')
print('PASS core_smoke OFFLINE_HOST_NEGATIVES: %d cases; no guest runtime or backend PASS claim' % len(records))
PYHOST
fi

# Optional identical client frames through the actual dispatcher/Go crypto model.
if [ "${CORE_SMOKE_REAL_METHOD_TESTS:-0}" = 1 ]; then
  python3 - "$ROOT" "$O" <<'PYREAL'
# SPDX-License-Identifier: GPL-3.0-or-later
import hashlib, json, os, pathlib, subprocess, sys
root, out = map(pathlib.Path, sys.argv[1:3])
worker = pathlib.Path(os.environ.get('CORE_SMOKE_WORKER', str(root / 'build/sep-worker/sepemu-host'))).resolve()
assert worker.is_file(), 'Set CORE_SMOKE_WORKER to the NEW private-worker binary, not the earlier info-only model CLI'
shim_source = r'''
// SPDX-License-Identifier: GPL-3.0-or-later
// Offline transport facade ONLY: matching/open are a host shim, but every struct
// request goes through the production dispatcher + ISSP + real Go worker/model.
// Shared allocation/lock use core-iokit's portable host fixtures, not a guest ABI.
#define IDROID_CORE_TEST_NO_MAIN
#include "../../tests/host/virtual_core_devices_test.cpp"
#include <cstdlib>

namespace {
const char* name(uint32_t service) {
    return service == 1 ? IDROID_VC_SEP_SERVICE : IDROID_VC_BASEBAND_SERVICE;
}
__attribute__((constructor)) void initialize() {
    const char* worker = std::getenv("CORE_METHOD_WORKER");
    const char* authorization = std::getenv("CORE_METHOD_ALLOW");
    const bool allow = authorization && !std::strcmp(authorization, "1");
    // The native Go worker must not load this testing facade or recursively initialize.
    unsetenv("LD_PRELOAD");
    idroid::shm::init();
    if (!worker || !idroid::virtual_core_devices::init(true, worker, false, allow)) {
        std::fprintf(stderr, "real-method host shim initialization failed\n");
        ::_exit(88);
    }
}
}
extern "C" {
uint32_t mach_task_self_ = 99;
void* IOServiceMatching(const char* service) { return const_cast<char*>(service); }
uint32_t IOServiceGetMatchingService(uint32_t port, void* match) {
    (void)port;
    if (!idroid::virtual_core_devices::present()) return 0;
    if (!std::strcmp(static_cast<const char*>(match), IDROID_VC_SEP_SERVICE)) return 1;
    if (!std::strcmp(static_cast<const char*>(match), IDROID_VC_BASEBAND_SERVICE)) return 2;
    return 0;
}
int32_t IOServiceOpen(uint32_t service, uint32_t task, uint32_t type, uint32_t* client) {
    (void)task;
    int32_t result = idroid::virtual_core_devices::open(name(service), type);
    if (!result) *client = service + 10;
    return result;
}
int32_t IOServiceClose(uint32_t client) { (void)client; return 0; }
int32_t IOObjectRelease(uint32_t service) { (void)service; return 0; }
int32_t IOConnectCallStructMethod(uint32_t client, uint32_t selector, const void* input,
                                 size_t input_size, void* output, size_t* output_size) {
    return idroid::virtual_core_devices::method(name(client - 10), selector,
        {static_cast<const uint8_t*>(input), input_size},
        {static_cast<uint8_t*>(output), *output_size});
}
}
'''
(out / 'real-method-call-shim.cpp').write_text(shim_source)
shim = out / 'real-method-call-shim.so'
subprocess.run([os.environ.get('CORE_HOST_CXX', 'g++'), '-std=c++20', '-O1', '-g',
                '-Wall', '-Wextra', '-Werror', '-fPIC', '-shared',
                str(out / 'real-method-call-shim.cpp'), str(root / 'kernel/virtual_core_devices.cpp'),
                '-o', str(shim)], check=True, cwd=root)
client = out / 'virtual_core_devices-host-real-method'
subprocess.run([os.environ.get('CORE_HOST_CC', 'cc'), '-std=c11', '-O1', '-g',
                '-Wall', '-Wextra', '-Werror', '-DIDROID_VC_IOKIT_PATH="' + str(shim) + '"',
                str(root / 'tests/guest/virtual_core_devices.c'), '-ldl', '-o', str(client)], check=True, cwd=root)
records = []
for allow, arguments in [(False, ['--expect-enabled']), (True, ['--expect-enabled', '--expect-test-unlock'])]:
    env = dict(os.environ, LD_PRELOAD=str(shim), CORE_METHOD_WORKER=str(worker),
               CORE_METHOD_ALLOW='1' if allow else '0')
    result = subprocess.run([str(client), *arguments], env=env, capture_output=True, text=True, timeout=60)
    print('HOST_REAL_METHOD test_unlock=%d (host facade, NOT guest IOKit ABI)' % allow, flush=True)
    print(result.stdout, end='', flush=True)
    print(result.stderr, end='', file=sys.stderr, flush=True)
    records.append(dict(allow_test_unlock=allow, args=arguments, exit=result.returncode,
                        stdout=result.stdout, stderr=result.stderr))
    report = dict(kind='host transport facade with production dispatcher and real Go worker only; not guest ABI',
                  worker=str(worker), worker_sha256=hashlib.sha256(worker.read_bytes()).hexdigest(),
                  records=records, p256_security_guest_runtime='not executed')
    (out / 'real-method-report.json').write_text(json.dumps(report, indent=2) + '\n')
    assert result.returncode == 0 and 'PASS virtual_core_devices SOFTWARE_SIMULATED:' in result.stdout
print('PASS core_smoke HOST_REAL_METHOD: real SEP RFC3394 and baseband model; not guest ABI/P256 Security validation')
PYREAL
fi
