#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Explicit finite app-UID network check. Never installs, stops, or boots iOS.

Without --run this only records device/package identity. --run puts one native probe in
a fresh app-private developer directory and asks the installed daemon to check example.com.
Scratch binaries remain for inspection; the probe removes only its own verified report inode.
"""
import argparse
import hashlib
import json
from pathlib import Path
import shlex
import subprocess
import sys
import re
import uuid


def assess_report(output, returncode):
    """Typed stage results, not adb exec-out's unreliable native exit propagation."""
    dns = re.findall(r"^android_dns: errno=([0-9]+) ipv4_records=([0-9]+)$", output, re.MULTILINE)
    endpoint = re.findall(r"^private_dns_endpoint: errno=([0-9]+) \(zero-data connect only\)$", output, re.MULTILINE)
    guest = re.findall(r"^installed_guest_check: errno=([0-9]+) stages=([+HTSB-]{0,3}) \(\+ success, - failure, S TLS, H HTTP, T timeout\)$", output, re.MULTILINE)
    valid = len(dns) == len(endpoint) == len(guest) == 1
    android_ok = valid and int(dns[0][0]) == 0 and int(dns[0][1]) > 0
    endpoint_ok = valid and int(endpoint[0]) == 0
    guest_ok = valid and int(guest[0][0]) == 0 and guest[0][1] == '+++'
    return {'reportValid': valid, 'androidDnsPassed': android_ok,
            'privateEndpointVerified': endpoint_ok, 'guestNetworkPassed': guest_ok,
            'passed': returncode == 0 and android_ok and endpoint_ok and guest_ok}


def self_test():
    def report(endpoint=0, records=2, stages='+++', guest_error=0):
        return ('android_dns: errno=0 ipv4_records=%d\n' % records
                + 'private_dns_endpoint: errno=%d (zero-data connect only)\n' % endpoint
                + 'installed_guest_check: errno=%d stages=%s (+ success, - failure, S TLS, H HTTP, T timeout)\n' % (guest_error, stages))
    assert assess_report(report(), 0)['passed']
    denied = assess_report(report(endpoint=13), 0)
    assert not denied['passed'] and denied['guestNetworkPassed'] and not denied['privateEndpointVerified']
    assert not assess_report(report(), 1)['passed']
    assert not assess_report(report(records=0), 0)['passed']
    assert not assess_report(report(stages='+-'), 0)['guestNetworkPassed']
    assert not assess_report(report(stages='++T'), 0)['guestNetworkPassed']
    assert not assess_report(report(guest_error=110), 0)['guestNetworkPassed']
    assert not assess_report(report() + report(), 0)['reportValid']
    assert not assess_report('unavailable\n', 0)['passed']
    print('device report assessment: 9 offline checks passed')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--serial', required=True)
    parser.add_argument('--adb', default='adb')
    parser.add_argument('--adb-port', type=int, default=5037)
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--probe', type=Path)
    parser.add_argument('--run', action='store_true')
    args = parser.parse_args()
    if not 1 <= args.adb_port <= 65535:
        parser.error('invalid ADB port')
    if args.out.exists():
        parser.error('output directory must be new')
    if args.run and (args.probe is None or not args.probe.is_file()):
        parser.error('--run requires an existing --probe')
    if args.run:
        image = args.probe.read_bytes()
        if len(image) < 20 or image[:6] != b'\x7fELF\x02\x01' or int.from_bytes(image[18:20], 'little') != 183:
            parser.error('probe must be little-endian ELF64 AArch64')
    args.out.mkdir(parents=True)
    records = []
    prefix = [args.adb, '-P', str(args.adb_port), '-s', args.serial]

    def command(*parts, timeout=15, require=True):
        argv = prefix + list(parts)
        result = subprocess.run(argv, capture_output=True, text=True, timeout=timeout)
        records.append({'argv': argv, 'returncode': result.returncode, 'stdout': result.stdout, 'stderr': result.stderr})
        (args.out / 'commands.json').write_text(json.dumps(records, indent=2) + '\n', encoding='utf-8')
        if require and result.returncode:
            raise RuntimeError('device command failed; see commands.json')
        return result

    def run_as(shell_command, **kwargs):
        return command('shell', 'run-as dev.idroid.panel sh -c ' + shlex.quote(shell_command), **kwargs)

    state = command('get-state').stdout.strip()
    if state != 'device':
        raise RuntimeError('device is not authorized/online')
    model = command('shell', 'getprop ro.product.model').stdout.strip()
    package = command('shell', 'pm path dev.idroid.panel').stdout.strip()
    if not package.startswith('package:'):
        raise RuntimeError('iDroid package not found')
    summary = {'serial': args.serial, 'model': model, 'package': package, 'ranDeviceProbe': False,
               'changedInstalledPackage': False, 'rebootedOrStoppedGuest': False}
    if args.run:
        token = uuid.uuid4().hex
        temporary = '/data/local/tmp/idroid-networkdiag-' + token
        remote = '/data/user/0/dev.idroid.panel/files/dev/connectivity-network-' + token
        # Both absolute destinations are fixed-prefix + validated UUID, never a supplied shell path.
        assert len(token) == 32 and all(c in '0123456789abcdef' for c in token)
        command('shell', 'test ! -e ' + shlex.quote(temporary) + ' && test ! -L ' + shlex.quote(temporary))
        command('push', str(args.probe), temporary, timeout=30)
        run_as('test ! -e ' + shlex.quote(remote) + ' && test ! -L ' + shlex.quote(remote)
               + ' && mkdir -m 700 ' + shlex.quote(remote)
               + ' && cp ' + shlex.quote(temporary) + ' ' + shlex.quote(remote + '/networkdiag')
               + ' && chmod 700 ' + shlex.quote(remote + '/networkdiag'))
        checksum = run_as('sha256sum ' + shlex.quote(remote + '/networkdiag')).stdout.split()[0]
        expected = hashlib.sha256(image).hexdigest()
        if checksum != expected:
            raise RuntimeError('copied probe hash mismatch')
        result = command('shell', 'run-as dev.idroid.panel ' + shlex.quote(remote + '/networkdiag'), timeout=45, require=False)
        (args.out / 'probe.txt').write_text(result.stdout + result.stderr, encoding='utf-8')
        summary.update(ranDeviceProbe=True, remoteScratch=remote, probeSha256=expected,
                       probeReturncode=result.returncode, probeOutput=result.stdout,
                       **assess_report(result.stdout, result.returncode))
    (args.out / 'summary.json').write_text(json.dumps(summary, indent=2) + '\n', encoding='utf-8')
    print(json.dumps(summary, indent=2))
    if args.run and not summary['passed']:
        raise SystemExit(1)


if __name__ == '__main__':
    if sys.argv[1:] == ['--self-test']:
        self_test()
    else:
        main()
