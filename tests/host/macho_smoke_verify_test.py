#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Offline metadata/integrity tests; fixtures never execute as guest programs."""
import hashlib
import json
from pathlib import Path
import plistlib
import random
import runpy
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
API = runpy.run_path(str(ROOT / 'scripts/macho-smoke-verify.py'))
validate = API['validate_macho']
Error = API['ValidationError']


def make_super(entries, magic=0xfade0cc0):
    offset = 12 + len(entries) * 8
    index, bodies = [], []
    for slot, body in entries:
        index.append(struct.pack('>II', slot, offset))
        bodies.append(body)
        offset += len(body)
    return struct.pack('>III', magic, offset, len(entries)) + b''.join(index + bodies)


def directory(data, hash_type=2, special=None, limit64=False):
    special = special or {2: struct.pack('>III', 0xfade0c01, 12, 0)}
    digest, hs = {1: (hashlib.sha1, 20), 2: (hashlib.sha256, 32)}[hash_type]
    identifier = b'owned-fixture\0'
    first = 88 + len(identifier)
    count_special = max(special, default=0)
    hashes = first + count_special * hs
    length = hashes + hs
    header = struct.pack('>9I4BI', 0xfade0c02, length, 0x20400, 2, hashes, 88,
                         count_special, 1, 0 if limit64 else len(data), hs, hash_type, 0, 9, 0)
    header += struct.pack('>IIIQ3Q', 0, 0, 0, len(data) if limit64 else 0, 0, len(data), 1)
    values = [digest(special[slot]).digest() if slot in special else bytes(hs)
              for slot in range(count_special, 0, -1)]
    return header + identifier + b''.join(values) + digest(data).digest()


def fixture(hash_types=(2,), cms=None, limit64=False, legacy=False, special=None):
    """Synthetic wire fixture, not evidence of a compiler or iOS ABI/runtime."""
    segment = struct.pack('<II16s4Q4I', 0x19, 152, b'__TEXT', 0x100000000, 512, 0, 512, 5, 5, 1, 0)
    segment += struct.pack('<16s16s2Q8I', b'__auth_stubs', b'__TEXT', 0x100000100, 16,
                           256, 2, 0, 0, 0x80000408, 0, 16, 0)
    ios = struct.pack('<4I', 0x25, 16, 0x1b0000, 0x1b0000) if legacy else struct.pack('<6I', 0x32, 24, 2, 0x1b0000, 0x1b0000, 0)
    chained = struct.pack('<4I', 0x80000034, 16, 464, 36)
    requirements = struct.pack('>III', 0xfade0c01, 12, 0)
    special = special if special is not None else {2: requirements}
    extra = list(special.items())
    if cms is not None:
        extra.append((0x10000, struct.pack('>II', 0xfade0b01, 8 + len(cms)) + cms))
    dummy = bytes(512)
    signature_size = len(make_super([(0 if n == 0 else 0x1000 + n - 1, directory(dummy, ht, special=special, limit64=limit64))
                                     for n, ht in enumerate(hash_types)] + extra))
    signature = struct.pack('<4I', 0x1d, 16, 512, signature_size)
    commands = segment + ios + chained + signature
    data = bytearray(struct.pack('<8I', 0xfeedfacf, 0x100000c, 0x80000002, 2, 4, len(commands), 0, 0) + commands)
    data.extend(bytes(512 - len(data)))
    struct.pack_into('<9I', data, 464, 0, 28, 36, 36, 0, 1, 0, 1, 0)
    sig = make_super([(0 if n == 0 else 0x1000 + n - 1, directory(data, ht, special=special, limit64=limit64))
                      for n, ht in enumerate(hash_types)] + extra)
    return bytes(data) + sig


def cd_location(data):
    slot, at = struct.unpack_from('>II', data, 512 + 12)
    return 512 + at


def rehash(data):
    """Only synthetic fixtures: repair page hashes to isolate structural checks."""
    data = bytearray(data)
    count, = struct.unpack_from('>I', data, 520)
    for n in range(count):
        slot, at = struct.unpack_from('>II', data, 524 + n * 8)
        cd = 512 + at
        kind, = struct.unpack_from('>I', data, cd)
        if kind == 0xfade0c02:
            hashes, = struct.unpack_from('>I', data, cd + 16)
            ht = data[cd + 37]
            digest = hashlib.sha1 if ht == 1 else hashlib.sha256
            hs = data[cd + 36]
            data[cd + hashes:cd + hashes + hs] = digest(data[:512]).digest()
    return bytes(data)


class ValidatorTest(unittest.TestCase):
    def test_single_sha256_directory_is_sufficient(self):
        record = validate(fixture())
        self.assertEqual(record['code_directories'], 1)
        self.assertEqual(record['code_pages'], [1])

    def test_all_valid_directories_and_empty_cms(self):
        self.assertEqual(validate(fixture((2, 1), cms=b''))['code_directories'], 2)

    def test_sha1_only_is_rejected(self):
        with self.assertRaisesRegex(Error, 'SHA256'):
            validate(fixture((1,)))

    def test_64_bit_code_limit(self):
        self.assertEqual(validate(fixture(limit64=True))['directories'][0]['code_limit'], 512)

    def test_legacy_ios_minimum_is_accepted(self):
        self.assertEqual(validate(fixture(legacy=True))['ios_commands'], ['LC_VERSION_MIN_IPHONEOS'])

    def test_nonempty_cms_is_rejected(self):
        with self.assertRaisesRegex(Error, 'nonempty CMS'):
            validate(fixture(cms=b'not-an-ad-hoc-signature'))

    def test_every_truncation_is_rejected(self):
        original = fixture()
        for size in range(len(original)):
            with self.subTest(size=size), self.assertRaises(Error):
                validate(original[:size])

    def test_header_and_load_command_mutations(self):
        original = fixture()
        for offset, fmt, value in [(0, '<I', 0xcafebabe), (4, '<I', 0x1000007), (8, '<I', 2),
                                   (8, '<I', 0x81000002), (12, '<I', 6), (16, '<I', 1000),
                                   (20, '<I', 0xffffffff), (36, '<I', 7), (36, '<I', 8),
                                   (32 + 64, '<I', 1000), (184, '<I', 0x31),
                                   (192, '<I', 1), (208, '<I', 0x31),
                                   (216, '<I', 0xffffffff), (224, '<I', 0x31)]:
            changed = bytearray(original)
            struct.pack_into(fmt, changed, offset, value)
            with self.subTest(offset=offset, value=value), self.assertRaises(Error):
                validate(rehash(changed))

    def test_auth_stubs_cannot_be_empty_or_nominal_section(self):
        for offset, fmt, value in [(32 + 72 + 40, '<Q', 0), (32 + 72 + 64, '<I', 0),
                                   (32 + 72 + 72, '<I', 0), (32 + 60, '<I', 1),
                                   (32 + 72 + 48, '<I', 0xffffffff)]:
            changed = bytearray(fixture())
            struct.pack_into(fmt, changed, offset, value)
            with self.subTest(offset=offset), self.assertRaises(Error):
                validate(rehash(changed))

    def test_chained_fixups_structural_bounds(self):
        for offset, value in [(464, 1), (468, 1), (472, 0xffffffff), (480, 0xffffffff),
                              (484, 9), (488, 1), (492, 10000), (496, 1)]:
            changed = bytearray(fixture())
            struct.pack_into('<I', changed, offset, value)
            with self.subTest(offset=offset), self.assertRaises(Error):
                validate(rehash(changed))

    def test_page_and_special_hash_mutations(self):
        original = fixture()
        cd = cd_location(original)
        hashes, = struct.unpack_from('>I', original, cd + 16)
        for at in [256, cd + hashes, cd + hashes - 32, cd + hashes - 64]:
            changed = bytearray(original)
            changed[at] ^= 1
            with self.subTest(at=at), self.assertRaisesRegex(Error, 'hash'):
                validate(changed)

    def test_bad_alternate_directory_cannot_hide_behind_valid_primary(self):
        changed = bytearray(fixture((2, 1)))
        slot, at = struct.unpack_from('>II', changed, 532)
        hashes, = struct.unpack_from('>I', changed, 512 + at + 16)
        changed[512 + at + hashes] ^= 1
        with self.assertRaisesRegex(Error, 'hash'):
            validate(changed)

    def test_directory_bounds_flags_and_version(self):
        original = fixture()
        cd = cd_location(original)
        for offset, value in [(4, 10), (8, 0x20401), (12, 3), (12, 0), (16, 0),
                              (20, 0), (24, 0xffffffff), (28, 0xffffffff), (32, 511),
                              (44, 1), (48, 1), (56, 1)]:
            changed = bytearray(original)
            struct.pack_into('>I', changed, cd + offset, value)
            with self.subTest(offset=offset), self.assertRaises(Error):
                validate(changed)

    def test_superblob_duplicate_overlap_and_bounds(self):
        original = fixture()
        for offset, value in [(516, 0xffffffff), (520, 0xffffffff), (524, 2),
                              (528, 12), (528, 0xffffffff), (536, 28), (540, 0)]:
            changed = bytearray(original)
            struct.pack_into('>I', changed, offset, value)
            with self.subTest(offset=offset), self.assertRaises(Error):
                validate(changed)

    def test_malformed_requirements_are_rejected(self):
        changed = bytearray(fixture())
        slot, at = struct.unpack_from('>II', changed, 532)
        struct.pack_into('>I', changed, 512 + at + 8, 0xffffffff)
        with self.assertRaisesRegex(Error, 'requirements'):
            validate(changed)

    def test_elf_machine_not_just_magic(self):
        data = bytearray(64)
        data[:7] = b'\x7fELF\x02\x01\x01'
        struct.pack_into('<HHI', data, 16, 2, 183, 1)
        struct.pack_into('<H', data, 52, 64)
        self.assertEqual(API['validate_elf_aarch64'](data)['e_machine'], 183)
        for machine in [0, 62, 40]:
            struct.pack_into('<H', data, 18, machine)
            with self.assertRaises(Error):
                API['validate_elf_aarch64'](data)
        with self.assertRaises(Error):
            API['validate_elf_aarch64'](data[:20])

    def test_der_strict_lengths_and_values(self):
        decode = API['decode_der_entitlements']
        self.assertEqual(decode(bytes.fromhex('310a30080c036b65790101ff')), {'key': True})
        for data in [b'', bytes.fromhex('3180'), bytes.fromhex('318100'),
                     bytes.fromhex('310a30080c036b6579010101'), bytes.fromhex('310a30080c036b65790101ff00')]:
            with self.subTest(data=data), self.assertRaises(Error):
                decode(data)

    def test_dns_xml_and_der_must_match_policy_and_noentitlement_smoke(self):
        expected = {'key': True}
        xml = plistlib.dumps(expected)
        der = bytes.fromhex('310a30080c036b65790101ff')
        entries = {2: struct.pack('>III', 0xfade0c01, 12, 0),
                   5: struct.pack('>II', 0xfade7171, 8 + len(xml)) + xml,
                   7: struct.pack('>II', 0xfade7172, 8 + len(der)) + der}
        data = fixture(special=entries)
        self.assertEqual(validate(data, expected_entitlements=expected)['entitlements'], 'existing DNS only')
        with self.assertRaisesRegex(Error, 'unexpectedly entitled'):
            validate(data)
        with self.assertRaisesRegex(Error, 'DNS entitlement changed'):
            validate(data, expected_entitlements={'key': False})
        # Intentionally re-sign only the synthetic fixture to isolate DER policy mismatch.
        wrong = bytes.fromhex('310a30080c036b6579010100')
        entries[7] = struct.pack('>II', 0xfade7172, 8 + len(wrong)) + wrong
        with self.assertRaisesRegex(Error, 'DER entitlement changed'):
            validate(fixture(special=entries), expected_entitlements=expected)
        with self.assertRaisesRegex(Error, 'missing required DNS'):
            validate(fixture(), expected_entitlements=expected)
        malformed = b'<plist><dict>'
        entries[5] = struct.pack('>II', 0xfade7171, 8 + len(malformed)) + malformed
        with self.assertRaisesRegex(Error, 'invalid XML'):
            validate(fixture(special=entries), expected_entitlements=expected)

    def test_runner_rejects_bad_artifacts_before_adb_or_output_creation(self):
        runner = runpy.run_path(str(ROOT / 'scripts/test-guest-smoke-device.py'))
        elf = bytearray(64)
        elf[:7] = bytes.fromhex('7f454c46020101')
        struct.pack_into('<HHI', elf, 16, 2, 183, 1)
        struct.pack_into('<H', elf, 52, 64)
        with tempfile.TemporaryDirectory() as tmp:
            kernel, guest, out = Path(tmp) / 'kernel', Path(tmp) / 'guest', Path(tmp) / 'new-out'
            kernel.write_bytes(elf)
            guest.write_bytes(fixture()[:32])
            args = ['runner', '--serial', 'NO-DEVICE', '--kernel', str(kernel), '--guest', str(guest),
                    '--out', str(out), '--kind', 'core']
            with mock.patch.object(sys, 'argv', args), mock.patch.object(subprocess, 'run') as command, \
                    mock.patch.object(sys, 'stderr'), self.assertRaises(SystemExit) as error:
                runner['main']()
            self.assertEqual(error.exception.code, 2)
            command.assert_not_called()
            self.assertFalse(out.exists())
            struct.pack_into('<H', elf, 18, 62)
            kernel.write_bytes(elf)
            guest.write_bytes(fixture())
            with mock.patch.object(sys, 'argv', args), mock.patch.object(subprocess, 'run') as command, \
                    mock.patch.object(sys, 'stderr'), self.assertRaises(SystemExit) as error:
                runner['main']()
            self.assertEqual(error.exception.code, 2)
            command.assert_not_called()
            self.assertFalse(out.exists())

    def test_deterministic_malformed_fuzz_never_escapes_parser(self):
        rng = random.Random(271)
        original = fixture()
        for n in range(1000):
            data = bytearray(original if n % 2 else rng.randbytes(rng.randrange(1024)))
            if n % 2:
                start = rng.randrange(len(data))
                data[start:start + min(4, len(data) - start)] = rng.randbytes(min(4, len(data) - start))
            try:
                validate(data)
            except Error:
                pass

    def test_cli_and_compatibility_entrypoint(self):
        with tempfile.TemporaryDirectory() as tmp:
            path, wrapper = Path(tmp) / 'owned-fixture', Path(tmp) / 'verify-signature.py'
            path.write_bytes(fixture())
            result = subprocess.run([sys.executable, str(ROOT / 'scripts/macho-smoke-verify.py'), str(path),
                                     '--compat-wrapper', str(wrapper)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            result = subprocess.run([sys.executable, str(wrapper), str(path)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            path.write_bytes(fixture()[:100])
            result = subprocess.run([sys.executable, str(wrapper), str(path)], capture_output=True, text=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn('artifact validation failed', result.stderr)

    def test_runner_exact_counts_flags_and_existing_assessment(self):
        assess = runpy.run_path(str(ROOT / 'scripts/test-guest-smoke-device.py'))['assess_output']
        core = 'PASS virtual_core_devices SOFTWARE_SIMULATED: 266 checks; SEP RFC3394 + baseband AT/PDP/ICMP; test_unlock=1 p256=1 owner_fork=1; no Apple authentication or real radio\n'
        result = assess('core', 'strong', core, 0)
        self.assertTrue(result['passed'])
        self.assertEqual(result['checkCount'], 266)
        self.assertTrue(all(result['modeFlags'].values()))
        for bad in [core.replace('266', '1'), core + core, 'trace ' + core, core.replace('owner_fork=1', 'owner_fork=0')]:
            self.assertFalse(assess('core', 'strong', bad, 0)['passed'])
        for kind, profile, text, count in [
            ('core', 'default', 'PASS virtual_core_devices DEFAULT: 11 checks; owned services absent\n', 11),
            ('core', 'software', core.replace('266', '160').replace('=1', '=0'), 160),
            ('aks', 'software', 'PASS software_sep_compat SOFTWARE_SIMULATED: 66 checks; publicIOConnectCallMethod; key32-wrap40-unwrap32; noData; noHardwareSecurity\n', 66),
            ('aks', 'legacy', 'PASS software_sep_compat LEGACY_IDKW_COMPAT_ONLY: 24 checks; publicIOConnectCallMethod; key32-wrap40-unwrap32; noData; noHardwareSecurity\n', 24)]:
            result = assess(kind, profile, text, 0)
            self.assertTrue(result['passed'])
            self.assertEqual(result['checkCount'], count)

    def test_runner_summary_records_prevalidated_artifacts_without_device_access(self):
        guest = ROOT / 'build/core-smoke/virtual_core_devices'
        if not guest.is_file():
            self.skipTest('optional locally built core guest is absent')
        runner = runpy.run_path(str(ROOT / 'scripts/test-guest-smoke-device.py'))
        elf = bytearray(64)
        elf[:7] = bytes.fromhex('7f454c46020101')
        struct.pack_into('<HHI', elf, 16, 2, 183, 1)
        struct.pack_into('<H', elf, 52, 64)
        hashes = [hashlib.sha256(elf).hexdigest(), hashlib.sha256(guest.read_bytes()).hexdigest()]
        log = b'PASS virtual_core_devices DEFAULT: 11 checks; owned services absent\n'
        def transport(argv, **kwargs):
            text = ' '.join(argv)
            stdout = b''
            if argv[-1] == 'get-state':
                stdout = b'device\n'
            elif 'sha256sum' in text:
                stdout = ('\n'.join(value + '  owned-artifact' for value in hashes) + '\n').encode()
            elif 'exec-out' in argv:
                stdout = log
            return subprocess.CompletedProcess(argv, 0, stdout, b'')
        with tempfile.TemporaryDirectory() as tmp:
            kernel, out = Path(tmp) / 'kernel', Path(tmp) / 'new-output'
            kernel.write_bytes(elf)
            args = ['runner', '--serial', 'MOCK-ONLY-NO-DEVICE', '--kernel', str(kernel),
                    '--guest', str(guest), '--out', str(out), '--kind', 'core']
            with mock.patch.object(sys, 'argv', args), mock.patch.object(subprocess, 'run', side_effect=transport), \
                    mock.patch.object(sys, 'stdout'):
                runner['main']()
            summary = json.loads((out / 'summary.json').read_text())
            artifacts = json.loads((out / 'artifact-validation.json').read_text())
            self.assertTrue(summary['passed'])
            self.assertEqual(summary['checkCount'], 11)
            self.assertEqual(summary['expectedCheckCount'], 11)
            self.assertEqual(summary['validatorSha256'], artifacts['validatorSha256'])
            self.assertEqual(summary['artifactValidation'], artifacts)
            self.assertEqual(artifacts['kernel']['e_machine'], 183)
            self.assertEqual(artifacts['guest']['code_directories'], 1)
            self.assertFalse(any(summary['runtimeModeFlags'].values()))
            self.assertIn('--scratch', summary['runtimeArgv'])

    def test_present_real_owned_artifacts(self):
        paths = ['build/round1-dns-build/idroid-dns', 'build/round1-dns-build/dnsbridge_smoke',
                 'build/core-smoke/virtual_core_devices', 'build/aks-compat-smoke/software_sep_compat']
        if not all((ROOT / p).is_file() for p in paths):
            self.skipTest('optional locally built project-owned artifacts are absent')
        for relative in paths:
            data = (ROOT / relative).read_bytes()
            expected = plistlib.loads((ROOT / 'guest/dns/idroid-dns.entitlements').read_bytes()) if relative.endswith('/idroid-dns') else None
            with self.subTest(path=relative):
                record = validate(data, Path(relative).name, expected)
                self.assertIn(2, record['hash_types'])
                changed = bytearray(data)
                changed[16384] ^= 1
                with self.assertRaisesRegex(Error, 'hash'):
                    validate(changed, expected_entitlements=expected)
                with self.assertRaises(Error):
                    validate(data[:-1], expected_entitlements=expected)


if __name__ == '__main__':
    unittest.main()
