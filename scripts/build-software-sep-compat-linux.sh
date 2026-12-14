#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Build only project-owned code; no download, SDK acceptance, deployment or device access.
set -euo pipefail
cd "$(dirname "$0")/.."
ROOT=$PWD
O=$(realpath -m "${AKS_SMOKE_OUT:-build/aks-compat-smoke}")
case "$O/" in "$ROOT/build/aks-compat-smoke/"*) ;; *)
  echo 'AKS_SMOKE_OUT must be inside build/aks-compat-smoke/' >&2; exit 2;; esac
mkdir -p "$O"
TOOLS=$(realpath -m "${AKS_SMOKE_TOOLS:-build/round1-dns-build}")
LLVM=${AKS_LLVM_BIN:-${ANDROID_NDK:-$HOME/.cache/idroid-offline-toolchains/android-ndk-r29}/toolchains/llvm/prebuilt/linux-x86_64/bin}
for tool in clang llvm-nm llvm-objdump; do
  test -x "$LLVM/$tool" || { echo "Missing $LLVM/$tool; set AKS_LLVM_BIN" >&2; exit 2; }
done
LINKER=${AKS_LD64:-$TOOLS/llvm-nightly/root/usr/bin/ld64.lld-24}
LDID=${LDID:-$TOOLS/ldid-src/ldid}
if [ -d "$TOOLS/llvm-nightly/root/usr/lib/x86_64-linux-gnu" ]; then
  export LD_LIBRARY_PATH="$TOOLS/llvm-nightly/root/usr/lib/x86_64-linux-gnu${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
fi
test -x "$LINKER" || { echo 'Set AKS_LD64 to an arm64e-capable linker (LLD 24 tested)' >&2; exit 2; }
command -v "$LDID" >/dev/null || { echo 'Set LDID to normally built ldid; see docs/dns-linux-build.md' >&2; exit 2; }
MIN=${AKS_IOS_MIN:-27.0}
if [ -n "${IOS_SDK:-}" ]; then
  test -d "$IOS_SDK/usr/include" || { echo 'Invalid IOS_SDK' >&2; exit 2; }
  MODE=authorized-sdk
  INCLUDES=(-isysroot "$IOS_SDK")
  LIBRARIES=(-syslibroot "$IOS_SDK" -lSystem)
  SDK_VERSION=${AKS_IOS_SDK_VERSION:?Set AKS_IOS_SDK_VERSION to your authorized SDK version}
else
  MODE=clean-room-declarations
  SDK_VERSION=$MIN
  python3 - "$O" <<'PYINTERFACE'
# SPDX-License-Identifier: GPL-3.0-or-later
import pathlib, sys
out = pathlib.Path(sys.argv[1])
inc = out / 'interfaces/include'
inc.mkdir(parents=True, exist_ok=True)
# Independently written public libc/dlfcn shapes, not an Apple SDK or implementation.
# RTLD values follow the existing public guest smoke and kernel/darwin.h.
header = '''/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef IDROID_AKS_PUBLIC_C_H
#define IDROID_AKS_PUBLIC_C_H
#define NULL ((void*)0)
typedef __SIZE_TYPE__ size_t;
typedef __UINT8_TYPE__ uint8_t;
typedef __INT32_TYPE__ int32_t;
typedef __UINT32_TYPE__ uint32_t;
typedef __UINT64_TYPE__ uint64_t;
typedef struct idroid_opaque_file FILE;
extern FILE* __stderrp;
#define stderr __stderrp
int printf(const char*, ...) __attribute__((format(printf, 1, 2)));
int fprintf(FILE*, const char*, ...) __attribute__((format(printf, 2, 3)));
void* memcpy(void*, const void*, size_t);
void* memset(void*, int, size_t);
int memcmp(const void*, const void*, size_t);
int strcmp(const char*, const char*);
enum { RTLD_NOW=2, RTLD_LOCAL=4 };
#define RTLD_DEFAULT ((void*)(__INTPTR_TYPE__)-2)
void* dlopen(const char*, int);
void* dlsym(void*, const char*);
int dlclose(void*);
#endif
'''
(inc / 'idroid-aks-public-c.h').write_text(header)
for name in ['dlfcn.h', 'stddef.h', 'stdint.h', 'stdio.h', 'string.h']:
    (inc / name).write_text('/* SPDX-License-Identifier: GPL-3.0-or-later */\n#include <idroid-aks-public-c.h>\n')
lib = out / 'interfaces/lib'
lib.mkdir(parents=True, exist_ok=True)
symbols = '''__stack_chk_fail __stack_chk_guard __stderrp bzero dlopen dlsym dlclose fprintf
fwrite fputs puts printf memcmp memcpy memset strcmp'''.split()
(lib / 'System.tbd').write_text(
    '--- !tapi-tbd\n# SPDX-License-Identifier: GPL-3.0-or-later\n'
    'tbd-version: 4\ntargets: [ arm64e-ios ]\ninstall-name: /usr/lib/libSystem.B.dylib\n'
    'current-version: 1.0\ncompatibility-version: 1.0\nexports:\n'
    '  - targets: [ arm64e-ios ]\n    symbols: [ ' + ', '.join('_' + s for s in symbols) + ', dyld_stub_binder ]\n...\n')
PYINTERFACE
  INCLUDES=(-nostdinc -I "$O/interfaces/include")
  LIBRARIES=("$O/interfaces/lib/System.tbd")
fi
"$LLVM/clang" --version > "$O/toolchain.txt"
"$LINKER" --version >> "$O/toolchain.txt"
"$LLVM/clang" -target "arm64e-apple-ios$MIN" "${INCLUDES[@]}" \
  -std=c11 -O1 -g -Wall -Wextra -Werror -fptrauth-calls -fptrauth-intrinsics \
  -fstack-protector-strong -c tests/guest/software_sep_compat.c -o "$O/software_sep_compat.o"
"$LINKER" -arch arm64e -platform_version ios "$MIN" "$SDK_VERSION" -e _main \
  -adhoc_codesign -fixup_chains -o "$O/software_sep_compat" \
  "$O/software_sep_compat.o" "${LIBRARIES[@]}"
# Normal ad-hoc signing, no subtype edits or pointer strip/resign workarounds.
"$LDID" -Cadhoc -S "$O/software_sep_compat"
"$LLVM/llvm-objdump" --macho --dylibs-used --private-headers "$O/software_sep_compat" > "$O/software_sep_compat.macho.txt"
"$LLVM/llvm-nm" -u "$O/software_sep_compat" > "$O/software_sep_compat.imports.txt"

# Compatibility entry point delegates to the common source, never a copied parser.
python3 scripts/macho-smoke-verify.py "$O/software_sep_compat" --mode "$MODE" \
  --dependency /usr/lib/libSystem.B.dylib --compat-wrapper "$O/verify-signature.py" > "$O/build-report.json"
printf 'Built %s (%s); signature verified; guest runtime NOT executed.\n' "$O/software_sep_compat" "$MODE"

if [ "${AKS_SMOKE_HOST_TESTS:-0}" = 1 ]; then
  python3 - "$ROOT" "$O" <<'PYHOST'
# SPDX-License-Identifier: GPL-3.0-or-later
# Identical C client via a host-only facade. Matching/open are NOT guest IOKit/MIG.
# Method frames use the production LE decoder and actual Go worker/model, not canned success.
import hashlib, json, os, pathlib, struct, subprocess, sys
root, out = map(pathlib.Path, sys.argv[1:3])
worker = pathlib.Path(os.environ.get('AKS_SMOKE_WORKER', str(root / 'build/sep-worker/sepemu-host'))).resolve()
assert worker.is_file(), 'Set AKS_SMOKE_WORKER to the actual private-worker binary'
shim_source = r'''// SPDX-License-Identifier: GPL-3.0-or-later
// HOST transport facade ONLY, never a MIG/guest ABI implementation.
#define IDROID_CORE_TEST_NO_MAIN
#include "../../tests/host/virtual_core_devices_test.cpp"
#include "../../kernel/software_sep_test.hpp"
#include <cstdlib>
#include <vector>
namespace {
bool scenario(const char* s) {
    const char* value = std::getenv("AKS_HOST_CASE"); return value && !std::strcmp(value, s);
}
unsigned methods;
__attribute__((constructor)) void initialize() {
    const char* worker = std::getenv("AKS_HOST_WORKER");
    unsetenv("LD_PRELOAD"); // native worker must not recursively load this host facade
    idroid::shm::init();
    if (!worker || !idroid::virtual_core_devices::init(true, worker, true, false)) {
        std::fprintf(stderr, "host production decoder/worker initialization failed\n"); ::_exit(88);
    }
}
void append(std::vector<uint8_t>& frame, uint64_t value, unsigned bytes) {
    for (unsigned i = 0; i < bytes; ++i) frame.push_back(static_cast<uint8_t>(value >> (8 * i)));
}
}
extern "C" {
uint32_t mach_task_self_ = 99;
void* IOServiceMatching(const char* service) { return const_cast<char*>(service); }
uint32_t IOServiceGetMatchingService(uint32_t port, void* matching) {
    (void)port; if (scenario("absent")) return 0;
    return !std::strcmp(static_cast<const char*>(matching), "AppleKeyStore") ? 1 : 0;
}
int32_t IOServiceOpen(uint32_t service, uint32_t task, uint32_t type, uint32_t* client) {
    if (service != 1 || !task || type || scenario("open-error")) return (int32_t)0xe00002c2;
    *client = 11; return 0;
}
int32_t IOServiceClose(uint32_t client) { return client == 11 ? 0 : (int32_t)0xe00002c2; }
int32_t IOObjectRelease(uint32_t service) { return service == 1 ? 0 : (int32_t)0xe00002c2; }
int32_t IOConnectCallMethod(uint32_t client, uint32_t selector, const uint64_t* scalar_input,
    uint32_t scalar_input_count, const void* input, size_t input_size, uint64_t* scalar_output,
    uint32_t* scalar_output_count, void* output, size_t* output_size) {
    if (client != 11 || !output_size || !output || input_size > 128 || scalar_input_count > 4)
        return (int32_t)0xe00002c2;
    ++methods;
    const char* profile = std::getenv("AKS_HOST_PROFILE");
    const uint32_t first_capacity = profile && !std::strcmp(profile, "legacy") ? 1 : 4;
    if (methods == 1 && (selector != 10 || scalar_input_count != 2 || scalar_input[0] != 0 ||
        scalar_input[1] != 7 || input_size != 32 || *output_size != 128 ||
        !scalar_output_count || *scalar_output_count != first_capacity)) ::_exit(89);
    if (scenario("transport-error")) return (int32_t)0xe00002d8;
    std::vector<uint8_t> frame;
    append(frame, selector, 4); append(frame, scalar_input_count, 4);
    for (uint32_t i = 0; i < scalar_input_count; ++i) append(frame, scalar_input[i], 8);
    append(frame, input_size, 4);
    const auto* bytes = static_cast<const uint8_t*>(input);
    frame.insert(frame.end(), bytes, bytes + input_size);
    while (frame.size() % 4) frame.push_back(0);
    append(frame, 0, 8); append(frame, 0, 8); // no OOL input
    append(frame, *output_size, 4); append(frame, scalar_output_count ? *scalar_output_count : 0, 4);
    append(frame, 0, 8); append(frame, 0, 8); // no OOL output
    idroid::software_sep_test::Decoded decoded{};
    const auto status = idroid::software_sep_test::decode(true, 2865, frame, decoded);
    using Result = idroid::software_sep_test::Result;
    if (status == Result::NoSpace) return (int32_t)0xe00002db;
    if (status != Result::Ready) return (int32_t)0xe00002c2;
    uint8_t actual[40]{};
    const size_t length = decoded.output_size;
    int32_t result = idroid::virtual_core_devices::compatibility_wrap(decoded.unwrap,
        decoded.domain, decoded.input, {actual, length});
    if (result) return result;
    memcpy(output, actual, length); *output_size = length;
    if (scalar_output_count) {
        *scalar_output_count = decoded.scalar_count;
        if (!decoded.unwrap && scalar_output) scalar_output[0] = decoded.domain;
    }
    // Intentional client-validation NEGATIVES after a real worker call, not model successes.
    if (methods == 1 && scenario("wrong-actual-length")) *output_size = 41;
    if (methods == 1 && scenario("wrong-actual-scalars")) *scalar_output_count = 4;
    if (methods == 1 && scenario("legacy-output")) memcpy(output, "IDKW", 4);
    if (methods == 1 && scenario("plaintext-output")) memcpy(static_cast<uint8_t*>(output) + 8, input, 32);
    return 0;
}
}
'''
# Resolve includes from the checkout, also for the accepted nested output directories.
shim_source = shim_source.replace('../../tests/', str(root / 'tests') + '/')
shim_source = shim_source.replace('../../kernel/', str(root / 'kernel') + '/')
(out / 'production-decoder-worker-facade.cpp').write_text(shim_source)
shim = out / 'production-decoder-worker-facade.so'
subprocess.run([os.environ.get('AKS_HOST_CXX', 'g++'), '-std=c++20', '-O1', '-g',
    '-Wall', '-Wextra', '-Werror', '-fPIC', '-shared', str(out / 'production-decoder-worker-facade.cpp'),
    str(root / 'kernel/virtual_core_devices.cpp'), '-o', str(shim)], check=True, cwd=root)
client = out / 'software_sep_compat-host-production-decoder'
subprocess.run([os.environ.get('AKS_HOST_CC', 'cc'), '-std=c11', '-O1', '-g', '-Wall', '-Wextra', '-Werror',
    '-DIDROID_AKS_IOKIT_PATH="' + str(shim) + '"', str(root / 'tests/guest/software_sep_compat.c'),
    '-ldl', '-o', str(client)], check=True, cwd=root)
cases = [
    ('real-worker', ['--expect-software'], 0, 'PASS software_sep_compat SOFTWARE_SIMULATED:'),
    ('absent', ['--expect-software'], 1, 'match original AppleKeyStore service'),
    ('open-error', ['--expect-software'], 1, 'open original AppleKeyStore public user client'),
    ('transport-error', ['--expect-software'], 1, 'first public wrap succeeds without client Boot'),
    ('wrong-actual-length', ['--expect-software'], 1, 'wrap capacity128 returns actual40'),
    ('wrong-actual-scalars', ['--expect-software'], 1, 'wrap capacity128 returns actual40'),
    ('legacy-output', ['--expect-software'], 1, 'software output is not legacy IDKW'),
    ('plaintext-output', ['--expect-software'], 1, 'software wrapped40 does not contain plaintext'),
    ('real-worker', ['--expect-legacy'], 1, 'legacy IDKW stores original class and plaintext'),
    ('real-worker', [], 2, 'usage: software_sep_compat'),
    ('real-worker', ['--unknown'], 2, 'usage: software_sep_compat'),
]
records = []
for case, args, code, marker in cases:
    env = dict(os.environ, LD_PRELOAD=str(shim), AKS_HOST_WORKER=str(worker), AKS_HOST_CASE=case,
        AKS_HOST_PROFILE='legacy' if '--expect-legacy' in args else 'software')
    result = subprocess.run([str(client), *args], env=env, capture_output=True, text=True, timeout=30)
    assert result.returncode == code and marker in result.stdout + result.stderr, (case, result.returncode, result.stdout, result.stderr)
    if code == 0:
        expected_pass = ('PASS software_sep_compat SOFTWARE_SIMULATED: 66 checks; publicIOConnectCallMethod; '
            'key32-wrap40-unwrap32; noData; noHardwareSecurity')
        assert result.stdout.splitlines()[-1] == expected_pass and not result.stderr
        assert sum(line.startswith('REFUSED software_sep_compat:') for line in result.stdout.splitlines()) == 11
        print('HOST ONLY: production LE decoder + real Go worker; NOT guest IOKit/MIG ABI', flush=True)
        print(result.stdout, end='', flush=True)
    records.append(dict(case=case, args=args, exit=code, expected_marker=marker,
        stdout=result.stdout, stderr=result.stderr))
# A missing framework must fail, never be mistaken for an absent/default service.
missing = out / 'software_sep_compat-host-missing-framework'
subprocess.run([os.environ.get('AKS_HOST_CC', 'cc'), '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror',
    '-DIDROID_AKS_IOKIT_PATH="/idroid/nonexistent/IOKit"', str(root / 'tests/guest/software_sep_compat.c'),
    '-ldl', '-o', str(missing)], check=True, cwd=root)
result = subprocess.run([str(missing), '--expect-software'], capture_output=True, text=True, timeout=10)
assert result.returncode == 1 and 'load actual public IOKit framework' in result.stderr
records.append(dict(case='missing-framework', exit=1))
original = (out / 'software_sep_compat').read_bytes()
for case in ['code-byte', 'subtype', 'adhoc-flags']:
    b = bytearray(original)
    if case == 'code-byte': b[16384] ^= 1
    elif case == 'subtype': struct.pack_into('<I', b, 8, 0)
    else:
        h = struct.unpack_from('<8I', b); pos = 32
        for _ in range(h[4]):
            cmd, length = struct.unpack_from('<II', b, pos)
            if cmd == 0x1d: offset = struct.unpack_from('<I', b, pos + 8)[0]
            pos += length
        slots = struct.unpack_from('>I', b, offset + 8)[0]
        for i in range(slots):
            slot, at = struct.unpack_from('>II', b, offset + 12 + i * 8)
            if struct.unpack_from('>I', b, offset + at)[0] == 0xfade0c02:
                struct.pack_into('>I', b, offset + at + 12, 0)
    damaged = out / ('signature-negative-' + case)
    damaged.write_bytes(b)
    result = subprocess.run([sys.executable, str(out / 'verify-signature.py'), str(damaged)], capture_output=True, text=True, timeout=10)
    assert result.returncode != 0, case
    records.append(dict(case='signature-' + case, rejected=True))
env = dict(os.environ, AKS_SMOKE_OUT=str(root / 'build/core-smoke'))
result = subprocess.run(['bash', str(root / 'scripts/build-software-sep-compat-linux.sh')], env=env,
    capture_output=True, text=True, timeout=10)
assert result.returncode == 2 and 'AKS_SMOKE_OUT must be inside build/aks-compat-smoke/' in result.stderr
records.append(dict(case='disjoint-output-path-guard', exit=2))
report = dict(kind='host transport facade with production LE decoder and real Go worker; NOT guest IOKit/MIG ABI',
    worker=str(worker), worker_sha256=hashlib.sha256(worker.read_bytes()).hexdigest(), records=records,
    passed=True, guest_runtime='not executed', legacy_guest_runtime='not executed')
(out / 'host-test-report.json').write_text(json.dumps(report, indent=2) + '\n')
print('PASS aks_compat_smoke HOST_PRODUCTION_DECODER_REAL_WORKER: %d cases; NOT guest IOKit/MIG ABI' % len(records))
PYHOST
fi
