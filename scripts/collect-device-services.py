#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Read-only, fixed-path firmware interface evidence. Never installs or changes the device.

All firmware bytes stay in an ignored build directory. No keychain, credentials, or user
documents are collected. A screenshot is optional and only taken while iDroid has focus.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess

SERVICES = {
    'appstored.bin': 'System/Library/PrivateFrameworks/AppStoreDaemon.framework/Support/appstored',
    'itunesstored.bin': 'System/Library/PrivateFrameworks/iTunesStore.framework/Support/itunesstored',
    'bluetoothd.bin': 'usr/sbin/bluetoothd',
    'locationd.bin': 'usr/libexec/locationd',
}
MACHO = (b'\xcf\xfa\xed\xfe', b'\xfe\xed\xfa\xcf', b'\xca\xfe\xba\xbe', b'\xca\xfe\xba\xbf')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--serial', required=True)
    parser.add_argument('--adb', default='adb')
    parser.add_argument('--adb-port', type=int, default=5037)
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--screenshot', action='store_true')
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    out = args.out.resolve()
    if not 1 <= args.adb_port <= 65535 or root / 'build' not in out.parents or out.exists():
        parser.error('a new directory below this worktree build/ and a valid ADB port are required')
    out.mkdir(parents=True)
    prefix = [args.adb, '-P', str(args.adb_port), '-s', args.serial]
    commands = []

    def command(*parts, timeout=30):
        result = subprocess.run(prefix + list(parts), capture_output=True, timeout=timeout)
        commands.append({'argv': prefix + list(parts), 'returncode': result.returncode,
                         'stdoutBytes': len(result.stdout), 'stderr': result.stderr.decode('utf-8', 'replace')})
        if result.returncode:
            raise RuntimeError('read-only ADB command failed')
        return result.stdout

    if command('get-state').strip() != b'device':
        raise RuntimeError('device is not online and authorized')
    model = command('shell', 'getprop ro.product.model').decode().strip()
    package = command('shell', 'pm path dev.idroid.panel').decode().strip()
    if not package.startswith('package:'):
        raise RuntimeError('iDroid is not installed')
    files = []
    for name, relative in SERVICES.items():
        remote = 'files/root/' + relative
        size = int(command('exec-out', 'run-as', 'dev.idroid.panel', 'stat', '-c', '%s', remote).strip())
        if not 0 < size <= 64 * 1024 * 1024:
            raise RuntimeError('unexpected service size: ' + name)
        data = command('exec-out', 'run-as', 'dev.idroid.panel', 'dd', 'if=' + remote, 'status=none', timeout=90)
        if len(data) != size or data[:4] not in MACHO:
            raise RuntimeError('incomplete or denied Mach-O read: ' + name)
        (out / name).write_bytes(data)
        files.append({'name': name, 'source': remote, 'bytes': size, 'sha256': hashlib.sha256(data).hexdigest()})
    for name in ('ikernel.log', 'gpu-host.log'):
        remote = 'files/' + name
        size = int(command('exec-out', 'run-as', 'dev.idroid.panel', 'stat', '-c', '%s', remote).strip())
        if not 0 <= size <= 8 * 1024 * 1024:
            files.append({'name': name, 'skipped': 'log exceeds 8 MiB bound'})
            continue
        data = command('exec-out', 'run-as', 'dev.idroid.panel', 'dd', 'if=' + remote, 'status=none')
        if len(data) > 8 * 1024 * 1024:
            raise RuntimeError('log grew beyond bound')
        (out / name).write_bytes(data)
        files.append({'name': name, 'bytes': len(data), 'sha256': hashlib.sha256(data).hexdigest()})
    screenshot = {'requested': args.screenshot, 'captured': False}
    if args.screenshot:
        before = command('shell', 'dumpsys window').decode('utf-8', 'replace')
        focused = lambda text: bool(re.search(r'mCurrentFocus=.*dev\.idroid\.panel/.*MainActivity', text))
        if focused(before):
            image = command('exec-out', 'screencap', '-p')
            after = command('shell', 'dumpsys window').decode('utf-8', 'replace')
            if image[:8] != b'\x89PNG\r\n\x1a\n':
                raise RuntimeError('invalid screenshot')
            (out / 'idroid-current.png').write_bytes(image)
            screenshot.update(captured=True, focusVerified=focused(after), bytes=len(image))
        else:
            screenshot['skipped'] = 'iDroid is not the focused Android window'
    report = {'serial': args.serial, 'model': model, 'package': package,
              'readOnlyDeviceActions': True, 'files': files, 'screenshot': screenshot, 'commands': commands}
    (out / 'collection.json').write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
    print(json.dumps({key: report[key] for key in ('model', 'readOnlyDeviceActions', 'files', 'screenshot')}, indent=2))


if __name__ == '__main__':
    main()
