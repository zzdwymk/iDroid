#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Synthetic host logic checks; no results from this suite are performance evidence."""
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
HERE = Path(__file__).resolve().parent
OUT = HERE.parents[2] / 'build/perf/phase3_mach'

class ProbeLogic(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        OUT.mkdir(parents=True, exist_ok=True)
        cls.tmp = tempfile.TemporaryDirectory(prefix='host-logic-', dir=OUT)
        cls.binary = Path(cls.tmp.name) / 'mock'
        subprocess.run(['cc', '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', str(HERE / 'probe.c'),
                        str(HERE / 'mock_traps.c'), '-o', str(cls.binary)], check=True)
    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()
    def run_probe(self, args=(), fault=None):
        env = dict(os.environ)
        if fault:
            env['PHASE3_MOCK_FAULT'] = fault
        result = subprocess.run([str(self.binary), '--iterations', '3', '--warmup', '2', *args],
                                capture_output=True, text=True, env=env, timeout=3)
        records = [json.loads(line.removeprefix('IDROID_PHASE3 ')) for line in result.stdout.splitlines()]
        return result, records
    def test_all_and_quantized_clock(self):
        result, records = self.run_probe()
        self.assertEqual(result.returncode, 0, result.stderr)
        samples = [r for r in records if r['kind'] == 'sample']
        self.assertEqual(len(samples), 9)
        self.assertEqual({r['case'] for r in samples}, {'clock_bracket', 'mach_queued_self_send_recv', 'mach_semaphore_self_signal_wait'})
        for sample in samples:
            self.assertIsNone(sample['caller_cpu_ns'])
            self.assertEqual(sample['wall_ns'], 41)  # 1 synthetic tick * 125/3; not measured data.
        self.assertEqual(records[-1]['kind'], 'end')
        self.assertFalse(records[0]['sdk_libc_timing'])
        spec = importlib.util.spec_from_file_location('phase3_existing_analyzer', HERE.parent / 'ikernel_phase3.py')
        analyzer = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(analyzer)
        parsed = analyzer.parse_probe(result.stdout, source='synthetic-host-logic-only')
        summary = analyzer.summarize_probe(parsed)
        self.assertTrue(summary['trial_complete'], summary['warnings'])
        self.assertEqual(len(summary['rows']), 3)
        self.assertTrue(all(row['caller_cpu']['count'] == 0 for row in summary['rows']))
    def test_payload_boundaries_and_independent_cases(self):
        for case, payload in [('ipc', '0'), ('ipc', '4096'), ('semaphore', '0')]:
            with self.subTest(case=case, payload=payload):
                result, records = self.run_probe(['--case', case, '--payload', payload])
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(len([r for r in records if r['kind'] == 'sample']), 6)
    def test_input_rejections(self):
        for args in [('--iterations', '0'), ('--iterations', '10001'), ('--warmup', '1001'),
                     ('--payload', '4097'), ('--payload', '-1'), ('--payload', 'x'),
                     ('--case', 'native'), ('--bad', '1'), ('--case',)]:
            with self.subTest(args=args):
                result, records = self.run_probe(args)
                self.assertEqual(result.returncode, 2)
                self.assertEqual(records[-1]['kind'], 'error')
                self.assertNotEqual(records[-1]['kind'], 'end')
    def test_faults_fail_closed(self):
        for fault, stage in [('send', 'queued-send'), ('receive', 'queued-recv'),
                             ('payload', 'message-payload-integrity'), ('semaphore', 'semaphore-self-signal'),
                             ('create-size', 'semaphore-create-descriptor'), ('zero-timebase', 'invalid-timebase'),
                             ('backwards-clock', 'clock-backwards')]:
            with self.subTest(fault=fault):
                result, records = self.run_probe(fault=fault)
                self.assertEqual(result.returncode, 2, result.stderr)
                self.assertEqual(records[-1]['stage'], stage)
                self.assertFalse(any(r['kind'] == 'end' for r in records))
    def test_partial_and_failed_output(self):
        result, records = self.run_probe(fault='partial-write')
        self.assertEqual(result.returncode, 0)
        self.assertEqual(records[-1]['kind'], 'end')
        result, records = self.run_probe(fault='write')
        self.assertEqual(result.returncode, 3)
        self.assertFalse(records)

class MachOStructure(unittest.TestCase):
    def test_signature_and_tamper_detection(self):
        binary = OUT / 'phase3_mach_probe.arm64'
        self.assertTrue(binary.is_file(), 'run build.py --arch arm64 first')
        spec = importlib.util.spec_from_file_location('phase3_build', HERE / 'build.py')
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        record = module.verify(binary, 'arm64')
        self.assertEqual(record['code_signature'], 'ad-hoc-sha256-all-code-slots-verified')
        with tempfile.TemporaryDirectory(prefix='tamper-', dir=OUT) as tmp:
            bad = Path(tmp) / 'bad.arm64'
            data = bytearray(binary.read_bytes()); data[0x4000] ^= 1; bad.write_bytes(data)
            with self.assertRaises(AssertionError):
                module.verify(bad, 'arm64')

if __name__ == '__main__':
    unittest.main()
