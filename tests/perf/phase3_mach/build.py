#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Offline SDK-free Mach-O build + structural/ad-hoc signature verification."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[2]
DEFAULT_BIN = Path.home() / '.cache/idroid-offline-toolchains/android-ndk-r29/toolchains/llvm/prebuilt/linux-x86_64/bin'


def verify(path, architecture):
    b = path.read_bytes()
    magic, cpu, subtype, filetype, ncmds, sizeofcmds, flags, reserved = struct.unpack_from('<8I', b)
    assert magic == 0xFEEDFACF and cpu == 0x0100000C and filetype == 2
    assert (subtype & 0xFFFFFF) == (2 if architecture == 'arm64e' else 0)
    assert 32 + sizeofcmds <= len(b)
    off, commands, segments = 32, [], []
    entry, signature, platform, dylibs, dylinker = None, None, None, [], None
    for _ in range(ncmds):
        cmd, size = struct.unpack_from('<II', b, off)
        assert size >= 8 and size % 8 == 0 and off + size <= 32 + sizeofcmds
        commands.append(hex(cmd))
        if cmd == 0x19:
            name = b[off + 8:off + 24].split(b'\0')[0].decode()
            vmaddr, vmsize, fileoff, filesize, maxprot, initprot = struct.unpack_from('<4Q2I', b, off + 24)
            assert fileoff + filesize <= len(b)
            segments.append(dict(name=name, vmaddr=vmaddr, vmsize=vmsize, fileoff=fileoff, filesize=filesize, initprot=initprot))
        elif cmd == 0xB:
            assert struct.unpack_from('<I', b, off + 28)[0] == 0, 'No undefined SDK/libc symbols'
        elif cmd == 0x2C:
            assert struct.unpack_from('<I', b, off + 16)[0] == 0, 'Unencrypted clean probe'
        elif cmd == 0x80000028:
            entry = struct.unpack_from('<Q', b, off + 8)[0]
        elif cmd == 0x32:
            platform = struct.unpack_from('<I', b, off + 8)[0]
        elif cmd == 0xE:
            nameoff = struct.unpack_from('<I', b, off + 8)[0]
            dylinker = b[off + nameoff:off + size].split(b'\0')[0].decode()
            assert dylinker == '/usr/lib/dyld'
        elif cmd == 0xC:
            nameoff = struct.unpack_from('<I', b, off + 8)[0]
            dylibs.append(b[off + nameoff:off + size].split(b'\0')[0].decode())
        elif cmd == 0x1D:
            signature = struct.unpack_from('<II', b, off + 8)
        off += size
    assert off == 32 + sizeofcmds and platform == 2 and entry is not None and signature and dylinker
    assert '/usr/lib/libSystem.B.dylib' in dylibs
    assert any(s['name'] == '__TEXT' and s['initprot'] & 4 and s['fileoff'] <= entry < s['fileoff'] + s['filesize'] for s in segments)
    sigoff, sigsize = signature
    assert sigoff + sigsize <= len(b)
    smagic, slength, count = struct.unpack_from('>III', b, sigoff)
    assert smagic == 0xFADE0CC0 and slength <= sigsize
    cd = None
    for i in range(count):
        slot, rel = struct.unpack_from('>II', b, sigoff + 12 + i * 8)
        if slot == 0:
            cd = sigoff + rel
    assert cd is not None
    cmagic, length, version, cflags, hashoff, identoff, special, slots, limit = struct.unpack_from('>9I', b, cd)
    hashsize, hashtype, spare, pageshift = struct.unpack_from('>4B', b, cd + 36)
    assert cmagic == 0xFADE0C02 and cflags & 2 and hashtype == 2 and hashsize == 32
    assert cd + length <= sigoff + slength and limit == sigoff and slots == (limit + (1 << pageshift) - 1) >> pageshift
    for i in range(slots):
        begin, end = i << pageshift, min((i + 1) << pageshift, limit)
        expected = b[cd + hashoff + i * hashsize:cd + hashoff + (i + 1) * hashsize]
        assert hashlib.sha256(b[begin:end]).digest() == expected, f'CodeDirectory hash slot {i}'
    return dict(path=str(path), sha256=hashlib.sha256(b).hexdigest(), bytes=len(b), architecture=architecture,
                cpu_subtype=hex(subtype), platform=platform, entry_file_offset=entry, commands=commands,
                segments=segments, dylibs=dylibs, code_signature='ad-hoc-sha256-all-code-slots-verified',
                signature_offset=sigoff, signature_bytes=sigsize, code_slots=slots)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--toolchain-bin', type=Path, default=DEFAULT_BIN)
    p.add_argument('--output', type=Path, default=REPO / 'build/perf/phase3_mach')
    p.add_argument('--arch', choices=['arm64', 'arm64e', 'both'], default='arm64')
    a = p.parse_args()
    a.output.mkdir(parents=True, exist_ok=True)
    commands, files = [], []
    def run(argv):
        commands.append([str(v) for v in argv])
        print(' '.join(str(v) for v in argv), flush=True)
        subprocess.run(commands[-1], check=True)
    clang, lld = a.toolchain_bin / 'clang', a.toolchain_bin / 'ld64.lld'
    # LLVM file magic requires the YAML marker at byte zero.
    # SPDX/provenance remains in source; only declarations go into build/.
    stub = a.output / 'libsystem-link-only.tbd'
    stub.write_text('\n'.join(line for line in (HERE / 'libsystem.tbd').read_text().splitlines() if not line.startswith('#')) + '\n')
    for arch in ['arm64', 'arm64e'] if a.arch == 'both' else [a.arch]:
        objects = []
        for source in ['probe.c', 'traps.S']:
            obj = a.output / f'{Path(source).stem}.{arch}.o'
            run([clang, '-target', f'{arch}-apple-ios16.0', '-ffreestanding', '-nostdinc', '-fno-builtin',
                 '-fno-stack-protector', '-fno-unwind-tables', '-fno-asynchronous-unwind-tables', '-O2',
                 '-Wall', '-Wextra', '-Werror', '-c', HERE / source, '-o', obj])
            objects.append(obj)
        binary = a.output / f'phase3_mach_probe.{arch}'
        run([lld, '-arch', arch, '-platform_version', 'ios', '16.0', '16.0', '-e', '_phase3_main',
             '-adhoc_codesign', '-no_uuid', '-needed_library', stub, *objects, '-o', binary])
        os.chmod(binary, 0o755)
        files.append(verify(binary, arch))
    record = dict(schema='idroid.phase3.mach-build.v1', runtime_executed=False, sdk_used=False,
                  source_sha256={f: hashlib.sha256((HERE / f).read_bytes()).hexdigest() for f in ['abi.h', 'probe.c', 'traps.S', 'libsystem.tbd']},
                  commands=commands, artifacts=files)
    (a.output / 'build-manifest.json').write_text(json.dumps(record, indent=2) + '\n')
    print(json.dumps(files, indent=2))

if __name__ == '__main__':
    main()
