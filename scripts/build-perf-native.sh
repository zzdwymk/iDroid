#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Isolated source build of ikernel, JNI display/relay and gpu-host. No adb, no key access.
# Usage: build-perf-native.sh SOURCE NEW_OUT DONOR_APK PATCHED_REIMS_TREE [NDK]
# DONOR_APK supplies the version-matched Rust GPU runtime/compile helper, Turnip,
# firmware preparer and guest assets. Display libs default to donor too (device fixes).
# PERF_DISPLAY_MODE=source opts into rebuilt JNI only after source/binary review.
# This is deliberately NOT an all-source build.
set -euo pipefail
# Historical donor-based experiment, not the current main all-source build.
# A donor can lack current adapter/shim/native components. Require an explicit opt-in.
if [[ "${PERF_ALLOW_LEGACY_DONOR_BUILD:-0}" != 1 ]]; then
    echo "Historical donor build disabled: use scripts/build.sh, build-gpu.sh and build-apk.sh for current main; set PERF_ALLOW_LEGACY_DONOR_BUILD=1 only for a reviewed version-matched historical experiment." >&2
    exit 2
fi
if [[ $# -lt 4 || $# -gt 5 ]]; then echo "usage: $0 SOURCE NEW_OUT DONOR_APK PATCHED_REIMS_TREE [NDK]" >&2; exit 2; fi
SRC=$(realpath "$1")
OUT=$(realpath -m "$2")
DONOR=$(realpath "$3")
RVG=$(realpath "$4")
NDK=${5:-${ANDROID_NDK:-$HOME/.cache/idroid-offline-toolchains/android-ndk-r29}}
[[ "$OUT" == */build/perf/* && "$OUT" != "$SRC" && ! -e "$OUT" ]] || { echo "output must be a new directory below build/perf: $OUT" >&2; exit 2; }
[[ -f "$SRC/CMakeLists.txt" && -f "$SRC/gpu/sources.lock" && -f "$RVG/crates/reims-vgpu-c/include/reims_vgpu.h" ]] || exit 2
BIN="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin"
CC29="$BIN/aarch64-linux-android29-clang"
CXX33="$BIN/aarch64-linux-android33-clang++"
DISPLAY_MODE=${PERF_DISPLAY_MODE:-donor}
[[ "$DISPLAY_MODE" == donor || "$DISPLAY_MODE" == source ]] || exit 2
mkdir -p "$OUT/payload/lib/arm64-v8a" "$OUT/logs"
python3 - "$DONOR" "$OUT" <<'PY'
import hashlib, json, pathlib, sys, zipfile
apk, out = map(pathlib.Path, sys.argv[1:])
entries = []
with zipfile.ZipFile(apk) as z:
    for i in z.infolist():
        if i.is_dir() or not (i.filename.startswith('lib/arm64-v8a/') or i.filename.startswith('assets/')):
            continue
        rel = pathlib.PurePosixPath(i.filename)
        if rel.is_absolute() or '..' in rel.parts:
            raise ValueError('unsafe donor entry')
        data = z.read(i)
        dest = out / 'payload' / rel
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_bytes(data)
        entries.append({'path': str(rel), 'sha256': hashlib.sha256(data).hexdigest(), 'bytes': len(data)})
required = ['libikernel.so', 'libidroidpanel.so', 'libidroidrelay.so', 'libgpuhost.so', 'libreims_vgpu.so', 'libreims_vgpu_compile.so', 'libfwprep.so']
for name in required:
    if not (out / 'payload/lib/arm64-v8a' / name).is_file():
        raise ValueError('missing mandatory native component ' + name)
if not (out / 'payload/assets/gpu/reims-graphics.bundle/reims-graphics').is_file():
    raise ValueError('missing mandatory guest Metal bundle: refusing CPU-only package')
(out / 'donor-components.json').write_text(json.dumps({'apk': str(apk), 'apkSha256': hashlib.sha256(apk.read_bytes()).hexdigest(), 'entries': entries}, indent=2) + '\n')
PY
cmake -S "$SRC" -B "$OUT/kernel-make" -G 'Unix Makefiles' \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
    -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-33 > "$OUT/logs/kernel-configure.log" 2>&1
cmake --build "$OUT/kernel-make" -j "${JOBS:-6}" > "$OUT/logs/kernel-build.log" 2>&1
LIB="$OUT/payload/lib/arm64-v8a"
cp "$OUT/kernel-make/ikernel" "$LIB/libikernel.so"
"$CC29" -O2 -Wall -Wextra -shared -fPIC -o "$OUT/panel-built-from-source.so" "$SRC/app/jni/display.c" \
    -landroid -lnativewindow -llog -ldl > "$OUT/logs/panel-build.log" 2>&1
"$CC29" -O2 -Wall -Wextra -fPIE -pie -o "$OUT/relay-built-from-source.so" "$SRC/tools/display-relay.c" > "$OUT/logs/relay-build.log" 2>&1
if [[ "$DISPLAY_MODE" == source ]]; then
    cp "$OUT/panel-built-from-source.so" "$LIB/libidroidpanel.so"
    cp "$OUT/relay-built-from-source.so" "$LIB/libidroidrelay.so"
fi
"$CXX33" -std=c++17 -O2 -g -Wall -Wextra -Werror -Wno-unused-parameter \
    -I "$RVG/crates/reims-vgpu-c/include" -I "$RVG/crates/reims-vgpu-graphics/include" -I "$RVG/guest/kext/src" \
    -I "$SRC/kernel" "$SRC/gpu/host/gpu-host.cpp" -o "$OUT/gpu-host-unstripped" \
    -L "$LIB" -lreims_vgpu -lmediandk -lnativewindow -landroid -static-libstdc++ \
    -Wl,-rpath,'$ORIGIN/../lib:$ORIGIN' > "$OUT/logs/gpu-host-build.log" 2>&1
"$BIN/llvm-strip" -o "$LIB/libgpuhost.so" "$OUT/gpu-host-unstripped"
"$BIN/llvm-readelf" -h -d "$LIB/libgpuhost.so" > "$OUT/logs/gpu-host-elf.txt"
"$BIN/llvm-readelf" -h "$LIB/libikernel.so" > "$OUT/logs/kernel-elf.txt"
cp "$SRC/LICENSE" "$OUT/payload/assets/LICENSE"
python3 - "$SRC" "$OUT" "$RVG" "$NDK" "$DISPLAY_MODE" <<'PY'
import hashlib, json, pathlib, subprocess, sys
src, out, rvg, ndk = map(pathlib.Path, sys.argv[1:5])
display_mode = sys.argv[5]
def sha(p): return hashlib.sha256(p.read_bytes()).hexdigest()
rebuilt = {'lib/arm64-v8a/libikernel.so': 'CMake Release: kernel + assembly, API33, static',
           'lib/arm64-v8a/libidroidpanel.so': 'app/jni/display.c, API29',
           'lib/arm64-v8a/libidroidrelay.so': 'tools/display-relay.c, API29',
           'lib/arm64-v8a/libgpuhost.so': 'gpu/host/gpu-host.cpp + pinned patched upstream headers, API33',
           'assets/LICENSE': 'source LICENSE'}
if display_mode == 'donor':
    rebuilt.pop('lib/arm64-v8a/libidroidpanel.so')
    rebuilt.pop('lib/arm64-v8a/libidroidrelay.so')
donor = json.loads((out / 'donor-components.json').read_text())
entries = []
for p in sorted((out / 'payload').rglob('*')):
    if p.is_file():
        rel = p.relative_to(out / 'payload').as_posix()
        entries.append({'path': rel, 'sha256': sha(p), 'bytes': p.stat().st_size,
                        'strategy': rebuilt.get(rel, 'reused unchanged from matching donor APK')})
inputs = [src / 'CMakeLists.txt', src / 'tools/display-relay.c', src / 'gpu/sources.lock']
for folder in ['kernel', 'app/jni', 'gpu/host']:
    inputs += sorted(p for p in (src / folder).rglob('*') if p.is_file())
headers = []
for folder in ['crates/reims-vgpu-c/include', 'crates/reims-vgpu-graphics/include', 'guest/kext/src']:
    headers += sorted(p for p in (rvg / folder).rglob('*') if p.is_file() and p.suffix in ['.h', '.hpp'])
report = {'source': str(src), 'donorApk': donor['apk'], 'donorApkSha256': donor['apkSha256'],
          'ndk': str(ndk), 'gpuHeadersTree': str(rvg),
          'gpuHeadersHead': subprocess.check_output(['git', '-C', str(rvg), 'rev-parse', 'HEAD'], text=True).strip(),
          'gpuHeadersBase': subprocess.check_output(['git', '-C', str(rvg), 'rev-parse', 'refs/idroid/base'], text=True).strip(),
          'displayMode': display_mode, 'allSourceBuild': False, 'gpuRuntimeBuiltFromSource': False, 'guestAssetsBuiltFromSource': False,
          'sourceFiles': [{'path': str(p.relative_to(src)), 'sha256': sha(p)} for p in inputs],
          'gpuHeaderFiles': [{'path': str(p.relative_to(rvg)), 'sha256': sha(p)} for p in headers],
          'components': entries}
(out / 'native-build.json').write_text(json.dumps(report, indent=2) + '\n')
print(json.dumps({'output': str(out), 'nativeComponents': [e for e in entries if e['path'].startswith('lib/')], 'guestAssets': len(entries)-sum(e['path'].startswith('lib/') for e in entries)}, indent=2))
PY
