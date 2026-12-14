#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Validate project-owned smoke artifacts, not Apple identity or certificate trust.

Independently expressed public Mach-O/code-signing wire layouts; Python stdlib only.
This checks bytes and regular ad-hoc integrity, not build provenance or guest runtime.
"""
import argparse
import hashlib
import json
from pathlib import Path
import plistlib
import struct
import sys
from xml.parsers.expat import ExpatError


class ValidationError(ValueError):
    """A bounded structural or integrity check failed."""


def require(condition, message):
    if not condition:
        raise ValidationError(message)


def span(data, offset, size, label):
    require(0 <= offset <= len(data) and 0 <= size <= len(data) - offset,
            'out-of-bounds ' + label)
    return data[offset:offset + size]


def unpack(fmt, data, offset=0, label='record'):
    return struct.unpack(fmt, span(data, offset, struct.calcsize(fmt), label))


def cstring(data, offset, end, label):
    require(0 <= offset < end <= len(data), 'invalid ' + label + ' offset')
    at = data.find(b'\0', offset, end)
    require(at >= 0, 'unterminated ' + label)
    try:
        return data[offset:at].decode('utf-8')
    except UnicodeDecodeError as error:
        raise ValidationError('invalid UTF-8 ' + label) from error


def superblob(data, magic, label):
    actual, length, count = unpack('>III', data, label=label)
    require(actual == magic and length == len(data), 'invalid ' + label + ' header')
    require(count <= (length - 12) // 8, 'invalid ' + label + ' index count')
    entries, ranges = {}, []
    for n in range(count):
        slot, at = unpack('>II', data, 12 + n * 8, label + ' index')
        require(slot not in entries and at >= 12 + count * 8, 'duplicate/overlapping ' + label + ' index')
        kind, size = unpack('>II', data, at, label + ' blob')
        require(size >= 8, 'short ' + label + ' blob')
        blob = span(data, at, size, label + ' blob')
        ranges.append((at, at + size))
        entries[slot] = (kind, blob)
    ranges.sort()
    require(all(a[1] <= b[0] for a, b in zip(ranges, ranges[1:])), 'overlapping ' + label + ' blobs')
    return entries


def validate_chained(data, segment_count):
    version, starts, imports, symbols, count, fmt, symbol_fmt = unpack('<7I', data, label='chained header')
    require(version == 0 and symbol_fmt == 0 and fmt in (1, 2, 3), 'unsupported chained format')
    require(28 <= starts < len(data) and 28 <= imports <= len(data) and 28 <= symbols <= len(data),
            'invalid chained offsets')
    import_size = {1: 4, 2: 8, 3: 16}[fmt]
    span(data, imports, count * import_size, 'chained imports')
    require(imports + count * import_size <= symbols, 'overlapping chained imports/symbols')
    segments, = unpack('<I', data, starts, 'chained segment count')
    require(segments == segment_count, 'chained segment count mismatch')
    span(data, starts + 4, segments * 4, 'chained starts index')
    require(starts + 4 + segments * 4 <= imports, 'chained starts overlaps imports')
    for n in range(segments):
        relative, = unpack('<I', data, starts + 4 + n * 4)
        if not relative:
            continue
        require(relative >= 4 + segments * 4, 'chained starts overlaps index')
        at = starts + relative
        size, page, pointer, seg_offset, maximum, pages = unpack('<IHHQIH', data, at, 'chained segment')
        require(size >= 22 + pages * 2 and size % 2 == 0 and page in (4096, 16384) and pointer != 0,
                'invalid chained segment')
        span(data, at, size, 'chained segment')
        require(at + size <= imports, 'chained segment overlaps imports')
        for p in range(pages):
            value, = unpack('<H', data, at + 22 + p * 2)
            if value == 0xffff:
                continue
            if value & 0x8000:
                index = value & 0x7fff
                require(pages <= index < (size - 22) // 2, 'invalid chained overflow index')
                while True:
                    value, = unpack('<H', data, at + 22 + index * 2)
                    require((value & 0x7fff) < page, 'invalid chained overflow start')
                    index += 1
                    if value & 0x8000:
                        break
                    require(index < (size - 22) // 2, 'unterminated chained overflow')
            else:
                require(value < page, 'invalid chained page start')
    for n in range(count):
        word, = unpack('<Q' if fmt == 3 else '<I', data, imports + n * import_size)
        name_offset = word >> (32 if fmt == 3 else 9)
        cstring(data, symbols + name_offset, len(data), 'chained symbol')


def validate_directory(cd, executable, signature_offset, entries):
    magic, length, version, flags, hashes, ident, special, count, limit32 = unpack('>9I', cd, label='CodeDirectory')
    hs, ht, platform, shift = unpack('>4B', cd, 36, 'CodeDirectory hash format')
    require(magic == 0xfade0c02 and length == len(cd) and version in (0x20001, 0x20100, 0x20200, 0x20300, 0x20400, 0x20500, 0x20600),
            'invalid/unsupported CodeDirectory version')
    header_size = 44
    for minimum, size in [(0x20100, 48), (0x20200, 52), (0x20300, 64), (0x20400, 88),
                          (0x20500, 96), (0x20600, 108)]:
        if version >= minimum:
            header_size = size
    span(cd, 0, header_size, 'CodeDirectory versioned header')
    require(flags == 2, 'CodeDirectory flags must be exactly ad-hoc 2')
    require(ht in (1, 2, 3, 4), 'unsupported CodeDirectory hash type')
    digest, expected_size = {1: (hashlib.sha1, 20), 2: (hashlib.sha256, 32),
                             3: (hashlib.sha256, 20), 4: (hashlib.sha384, 48)}[ht]
    require(hs == expected_size and shift <= 20, 'invalid CodeDirectory hash/page size')
    limit = limit32
    if version >= 0x20100:
        scatter, = unpack('>I', cd, 44)
        require(scatter == 0, 'scattered CodeDirectory unsupported for smoke')
    if version >= 0x20200:
        team, = unpack('>I', cd, 48)
        require(team == 0, 'ad-hoc smoke must not claim a team identifier')
    if version >= 0x20300:
        limit64, = unpack('>Q', cd, 56)
        if limit64:
            require(limit32 in (0, min(limit64, 0xffffffff)), 'inconsistent CodeDirectory 64-bit limit')
            limit = limit64
    require(limit == signature_offset and limit > 0, 'CodeDirectory must cover all pre-signature bytes')
    if version >= 0x20400:
        base, size, exec_flags = unpack('>QQQ', cd, 64)
        require(base <= limit and size <= limit - base, 'invalid CodeDirectory executable segment')
    if version >= 0x20500:
        runtime, preencrypt = unpack('>II', cd, 88)
        require(preencrypt == 0, 'pre-encrypted smoke CodeDirectory unsupported')
    if version >= 0x20600:
        linkage_type, application_type, subtype, at, size = unpack('>BBHII', cd, 96)
        require(at == 0 and size == 0, 'linked smoke CodeDirectory unsupported')
    first_hash = hashes - special * hs
    require(first_hash >= header_size, 'special hashes overlap CodeDirectory header')
    span(cd, first_hash, (special + count) * hs, 'CodeDirectory hash table')
    require(header_size <= ident < first_hash and cstring(cd, ident, first_hash, 'code identifier'),
            'missing CodeDirectory identifier')
    page = (1 << shift) if shift else limit  # exponent 0 means one unpaged slot.
    require(count == (limit + page - 1) // page, 'CodeDirectory page count mismatch')
    for n in range(count):
        actual = digest(executable[n * page:min((n + 1) * page, limit)]).digest()[:hs]
        require(cd[hashes + n * hs:hashes + (n + 1) * hs] == actual, 'code page hash mismatch')
    for slot in range(1, special + 1):
        stored = cd[hashes - slot * hs:hashes - (slot - 1) * hs]
        if slot in entries:
            require(stored == digest(entries[slot][1]).digest()[:hs], 'special slot hash mismatch')
        else:
            require(stored == bytes(hs), 'unverifiable nonzero special slot hash')
    for slot in entries:
        if 0 < slot < 0x1000:
            require(slot <= special, 'embedded special slot not covered by CodeDirectory')
    return {'version': hex(version), 'hash_type': ht, 'code_pages': count, 'special_slots': special,
            'code_limit': limit, 'flags': flags}


def decode_der_entitlements(data):
    """Decode bounded plist DER values, never certificates or executable content."""
    def value(at, end, depth):
        require(depth <= 64 and at + 2 <= end, 'invalid DER entitlement nesting/header')
        tag, length = data[at:at + 2]
        at += 2
        if length & 0x80:
            width = length & 0x7f
            require(1 <= width <= 4 and at + width <= end and data[at] != 0, 'invalid DER length')
            length = int.from_bytes(data[at:at + width], 'big')
            require(length >= 128, 'nonminimal DER length')
            at += width
        stop = at + length
        require(stop <= end, 'out-of-bounds DER value')
        if tag in (0x30, 0x31):
            children = []
            while at < stop:
                child, at = value(at, stop, depth + 1)
                children.append(child)
            if tag == 0x31:
                result = {}
                for child in children:
                    require(isinstance(child, list) and len(child) == 2 and isinstance(child[0], str)
                            and child[0] not in result, 'invalid/duplicate DER dictionary key')
                    result[child[0]] = child[1]
                return result, stop
            return children, stop
        body = data[at:stop]
        if tag == 0x0c:
            try:
                return body.decode('utf-8'), stop
            except UnicodeDecodeError as error:
                raise ValidationError('invalid DER UTF-8') from error
        if tag == 1:
            require(body in (bytes([0]), bytes([255])), 'invalid DER boolean')
            return body == bytes([255]), stop
        if tag == 2:
            require(body and not (len(body) > 1 and ((body[0] == 0 and body[1] < 128)
                    or (body[0] == 255 and body[1] >= 128))), 'invalid DER integer')
            return int.from_bytes(body, 'big', signed=True), stop
        if tag == 4:
            return body, stop
        raise ValidationError('unsupported DER entitlement tag')
    result, end = value(0, len(data), 0)
    require(end == len(data) and isinstance(result, dict), 'invalid DER entitlement root/trailing data')
    return result


def validate_macho(data, name='artifact', expected_entitlements=None, expected_dependencies=None, mode='artifact-validation'):
    magic, cpu, subtype, filetype, commands, command_bytes, flags, reserved = unpack('<8I', data, label='Mach-O header')
    require((magic, cpu, subtype, filetype) == (0xfeedfacf, 0x100000c, 0x80000002, 2),
            'expected thin little-endian MH_EXECUTE AArch64 ARM64E/PAC00 (0x80000002)')
    end = 32 + command_bytes
    span(data, 32, command_bytes, 'load commands')
    require(commands <= command_bytes // 8, 'impossible load command count')
    pos, signature, chained, ios, segments = 32, None, None, [], []
    dependencies, auth_stubs = [], []
    for _ in range(commands):
        cmd, size = unpack('<II', data, pos, 'load command')
        require(size >= 8 and size % 8 == 0 and size <= end - pos, 'invalid load command size')
        lc = span(data, pos, size, 'load command')
        if cmd in (0x1d, 0x80000034):
            require(size == 16, 'invalid linkedit command size')
            off, length = unpack('<II', lc, 8)
            require(off >= end and length > 0, 'invalid linkedit data range')
            span(data, off, length, 'linkedit data')
            if cmd == 0x1d:
                require(signature is None, 'duplicate LC_CODE_SIGNATURE')
                signature = (off, length)
            else:
                require(chained is None, 'duplicate LC_DYLD_CHAINED_FIXUPS')
                chained = (off, length)
        elif cmd == 0x32:
            platform, minimum, sdk, tools = unpack('<4I', lc, 8, 'LC_BUILD_VERSION')
            require(size == 24 + tools * 8 and platform == 2 and minimum > 0 and sdk >= minimum,
                    'invalid/non-iOS LC_BUILD_VERSION')
            ios.append('LC_BUILD_VERSION')
        elif cmd in (0x24, 0x25, 0x2f, 0x30):
            require(size == 16 and cmd == 0x25, 'non-iOS legacy minimum-version command')
            minimum, sdk = unpack('<II', lc, 8)
            require(minimum > 0 and (sdk == 0 or sdk >= minimum), 'invalid legacy iOS minimum version')
            ios.append('LC_VERSION_MIN_IPHONEOS')
        elif cmd in (0xc, 0x80000018, 0x8000001f, 0x20, 0x80000023):
            start, stamp, current, compatible = unpack('<4I', lc, 8, 'dylib command')
            require(start >= 24, 'invalid dylib name offset')
            dependencies.append(cstring(lc, start, size, 'dylib name'))
        elif cmd == 0x19:
            segment, addr, vsize, off, length, maximum, protection, count, segflags = unpack('<16s4Q4I', lc, 8, 'segment')
            require(size == 72 + count * 80, 'invalid segment section count')
            span(data, off, length, 'segment file data')
            require(length <= vsize, 'segment file size exceeds virtual size')
            segments.append((off, length, segment))
            for n in range(count):
                section, owner, address, length_s, offset, alignment, reloc, relocs, sflags, r1, r2, r3 = unpack('<16s16s2Q8I', lc, 72 + n * 80, 'section')
                require(owner == segment and addr <= address <= addr + vsize and length_s <= addr + vsize - address,
                        'invalid section virtual range')
                if sflags & 0xff not in (1, 0xc, 0x12):
                    span(data, offset, length_s, 'section file data')
                    require(off <= offset <= off + length and length_s <= off + length - offset,
                            'section outside segment file range')
                if section.rstrip(b'\0') == b'__auth_stubs':
                    require(offset >= end and length_s > 0 and sflags & 0xff == 8 and protection & 4 and r2 > 0 and length_s % r2 == 0,
                            'empty/non-executable authenticated stubs')
                    auth_stubs.append((offset, length_s))
        pos += size
    require(pos == end and ios and chained is not None and auth_stubs, 'missing iOS/authenticated stubs/chained fixups')
    if expected_dependencies is not None:
        require(dependencies == list(expected_dependencies), 'unexpected linked runtime')
    require(signature is not None, 'missing LC_CODE_SIGNATURE')
    offset, length = signature
    require(offset + length == len(data), 'signature must end at artifact EOF')
    require(chained[0] + chained[1] <= offset, 'chained fixups overlap signature')
    require(all(at + size <= offset for at, size in auth_stubs), 'authenticated stubs overlap signature')
    validate_chained(span(data, *chained, 'chained fixups'), len(segments))
    sig = span(data, offset, length, 'signature')
    _, sig_size = unpack('>II', sig, label='signature header')
    require(12 <= sig_size <= len(sig) and not any(sig[sig_size:]), 'invalid signature size/padding')
    entries = superblob(sig[:sig_size], 0xfade0cc0, 'signature')
    for slot, (kind, blob) in entries.items():
        if slot == 0 or 0x1000 <= slot <= 0x1005:
            require(kind == 0xfade0c02, 'invalid CodeDirectory slot')
        elif slot == 2:
            nested = superblob(blob, 0xfade0c01, 'requirements')
            require(all(k == 0xfade0c00 and len(b) >= 12 for k, b in nested.values()), 'invalid requirement blob')
        elif slot in (5, 7):
            require(kind == {5: 0xfade7171, 7: 0xfade7172}[slot], 'invalid entitlement blob type')
        elif slot == 0x10000:
            require(kind == 0xfade0b01 and len(blob) == 8, 'nonempty CMS is not normal ad-hoc signing')
        else:
            raise ValidationError('unsupported signature slot ' + hex(slot))
    if expected_entitlements is None:
        require(5 not in entries and 7 not in entries, 'smoke unexpectedly entitled')
    else:
        require(5 in entries, 'missing required DNS entitlements')
        try:
            actual = plistlib.loads(entries[5][1][8:])
        except (ValueError, plistlib.InvalidFileException, OverflowError, ExpatError) as error:
            raise ValidationError('invalid XML entitlements') from error
        require(actual == expected_entitlements, 'DNS entitlement changed')
        if 7 in entries:
            require(decode_der_entitlements(entries[7][1][8:]) == expected_entitlements,
                    'DNS DER entitlement changed')
    directories = [validate_directory(blob, data, offset, entries) for kind, blob in entries.values() if kind == 0xfade0c02]
    require(0 in entries and directories and any(d['hash_type'] in (2, 3) for d in directories),
            'missing valid SHA256 CodeDirectory')
    return {'name': name, 'bytes': len(data), 'sha256': hashlib.sha256(data).hexdigest(),
            'architecture': 'arm64e', 'cpusubtype': '0x80000002', 'pointer_authentication': 'PAC ABI version 0',
            'signature': 'ad-hoc flags 2; all code page and embedded special-slot hashes verified',
            'authenticated_imports': True, 'chained_fixups': True, 'ios_commands': ios,
            'dependencies': dependencies, 'code_directories': len(directories), 'directories': directories,
            'code_pages': [d['code_pages'] for d in directories], 'hash_types': [d['hash_type'] for d in directories],
            'entitlements': 'existing DNS only' if expected_entitlements is not None else 'none',
            'mode': mode, 'runtime': 'not executed by validator', 'provenance': 'not certified',
            'validator_sha256': hashlib.sha256(Path(__file__).read_bytes()).hexdigest()}


def validate_elf_aarch64(data, name='ELF artifact'):
    require(len(data) >= 64 and data[:7] == b'\x7fELF\x02\x01\x01', 'expected ELF64 little-endian ' + name)
    kind, machine, version = unpack('<HHI', data, 16, 'ELF header')
    require(machine == 183 and version == 1 and kind in (2, 3), 'expected AArch64 executable ' + name)
    header_size, = unpack('<H', data, 52)
    require(header_size == 64, 'invalid ELF header size')
    return {'name': name, 'architecture': 'AArch64', 'e_machine': machine, 'bytes': len(data),
            'sha256': hashlib.sha256(data).hexdigest()}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('artifact', type=Path)
    parser.add_argument('--entitlements', type=Path)
    parser.add_argument('--dependency', action='append')
    parser.add_argument('--mode', default='artifact-validation')
    parser.add_argument('--compat-wrapper', type=Path)
    args = parser.parse_args()
    try:
        expected = plistlib.loads(args.entitlements.read_bytes()) if args.entitlements else None
        record = validate_macho(args.artifact.read_bytes(), args.artifact.name, expected, args.dependency, args.mode)
        if args.compat_wrapper:
            extra = ['--mode', args.mode]
            for dependency in args.dependency or []:
                extra += ['--dependency', dependency]
            if args.entitlements:
                extra += ['--entitlements', str(args.entitlements.resolve())]
            args.compat_wrapper.write_text('# SPDX-License-Identifier: GPL-3.0-or-later\n'
                'import runpy, sys\n'
                'sys.argv.extend(' + repr(extra) + ')\n'
                'runpy.run_path(' + repr(str(Path(__file__).resolve())) + ', run_name="__main__")\n', encoding='utf-8')
        print(json.dumps(record, sort_keys=True))
    except (ValidationError, OSError, ValueError, ExpatError) as error:
        parser.exit(1, 'artifact validation failed: ' + str(error) + '\n')


if __name__ == '__main__':
    main()
