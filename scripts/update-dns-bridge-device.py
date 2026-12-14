#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Back up and atomically update only the project DNS bridge; restart only its verified PID.

Default is read-only. Requires --run for replacement/one TERM. Does not prepare firmware,
modify launchd policy, change user Data/keybags/accounts, stop iOS, or bypass permissions.
"""
import argparse
import hashlib
import json
from pathlib import Path
import shlex
import subprocess
import sys
import uuid


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--serial', required=True)
    p.add_argument('--binary', type=Path, required=True)
    p.add_argument('--pid', type=int, required=True)
    p.add_argument('--out', type=Path, required=True)
    p.add_argument('--run', action='store_true')
    args = p.parse_args()
    if args.out.exists() or args.pid <= 1:
        p.error('new evidence directory and explicit DNS PID required')
    root = Path(__file__).resolve().parents[1]
    data = args.binary.read_bytes()
    validation = subprocess.run([sys.executable, str(root / 'scripts/macho-smoke-verify.py'),
        str(args.binary), '--entitlements', str(root / 'guest/dns/idroid-dns.entitlements')],
        capture_output=True, text=True, check=True)
    expected = hashlib.sha256(data).hexdigest()
    args.out.mkdir(parents=True)
    (args.out / 'artifact.json').write_text(validation.stdout, encoding='utf-8')
    prefix = ['adb', '-s', args.serial]
    records = []
    def command(*parts, require=True, timeout=30):
        r = subprocess.run(prefix + list(parts), capture_output=True, timeout=timeout)
        records.append({'argv': prefix + list(parts), 'returncode': r.returncode,
                        'stdout': r.stdout.decode('utf-8', 'replace') if len(r.stdout) < 4096 else '<binary>',
                        'stderr': r.stderr.decode('utf-8', 'replace')})
        (args.out / 'commands.json').write_text(json.dumps(records, indent=2) + '\n', encoding='utf-8')
        if require and r.returncode:
            raise RuntimeError('device operation failed; inspect commands.json; no privilege retry')
        return r
    def run_as(text, **kw):
        return command('shell', 'run-as dev.idroid.panel sh -c ' + shlex.quote(text), **kw)
    q = shlex.quote
    home = '/data/user/0/dev.idroid.panel/files'
    target = home + '/root/usr/libexec/idroid-dns'
    canonical = '/data/data/dev.idroid.panel/files/root/usr/libexec/idroid-dns'
    if command('get-state').stdout.strip() != b'device':
        raise RuntimeError('device not online and authorized')
    if int(command('exec-out', 'run-as', 'dev.idroid.panel', 'id', '-u').stdout.strip()) != 10431:
        raise RuntimeError('wrong app UID')
    run_as('test -f ' + q(target) + ' && test ! -L ' + q(target))
    actual_path = command('exec-out', 'run-as', 'dev.idroid.panel', 'realpath', target).stdout.decode().strip()
    if actual_path not in (target, canonical):
        raise RuntimeError('resolved target is not the intended DNS file')
    image_path = '/proc/%d/fd/2015' % args.pid
    image = command('exec-out', 'run-as', 'dev.idroid.panel', 'readlink', image_path).stdout.decode().strip()
    if image not in (target, canonical):
        raise RuntimeError('explicit PID is not the current project DNS image')
    old = command('exec-out', 'run-as', 'dev.idroid.panel', 'dd', 'if=' + target, 'status=none').stdout
    if not 0 < len(old) < 1024 * 1024 or old[:4] != b'\xcf\xfa\xed\xfe':
        raise RuntimeError('old DNS backup incomplete/invalid')
    old_sha = hashlib.sha256(old).hexdigest()
    mode = command('exec-out', 'run-as', 'dev.idroid.panel', 'stat', '-c', '%a', target).stdout.decode().strip()
    if not mode.isdigit() or len(mode) > 4:
        raise RuntimeError('invalid existing mode')
    (args.out / 'original-idroid-dns.bin').write_bytes(old)
    report = {'target': target, 'resolvedTarget': actual_path, 'dnsPid': args.pid,
              'oldSha256': old_sha, 'newSha256': expected, 'mode': mode,
              'changed': False, 'termDispatched': False, 'originalIosStopped': False,
              'userDataOrPolicyChanged': False, 'restartVerified': False}
    if args.run:
        token = uuid.uuid4().hex
        backup = home + '/dev/dns-bridge-update-' + token
        temporary = '/data/local/tmp/idroid-dns-update-' + token
        staged = target + '.update-' + token
        run_as('test ! -e ' + q(backup) + ' && test ! -L ' + q(backup)
               + ' && mkdir -m 700 ' + q(backup) + ' && cp ' + q(target) + ' ' + q(backup + '/original'))
        command('shell', 'test ! -e ' + q(temporary) + ' && test ! -L ' + q(temporary))
        command('push', str(args.binary), temporary)
        run_as('test ! -e ' + q(staged) + ' && test ! -L ' + q(staged)
               + ' && cp ' + q(temporary) + ' ' + q(staged) + ' && chmod ' + mode + ' ' + q(staged))
        new_check = run_as('sha256sum ' + q(staged)).stdout.decode().split()[0]
        backup_check = run_as('sha256sum ' + q(backup + '/original')).stdout.decode().split()[0]
        current_check = run_as('sha256sum ' + q(target)).stdout.decode().split()[0]
        if (new_check, backup_check, current_check) != (expected, old_sha, old_sha):
            raise RuntimeError('staged/backup/current checksum changed; no replacement')
        # Both exact absolute paths have been observed and checked above; same-dir rename.
        run_as('mv ' + q(staged) + ' ' + q(target))
        report.update(changed=True, remoteBackup=backup)
        (args.out / 'summary.json').write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
        guard = 'image=$(readlink ' + q(image_path) + '); case "$image" in '
        guard += '|'.join(q(x) for x in (target, canonical, target + ' (deleted)', canonical + ' (deleted)'))
        guard += ') kill -TERM ' + str(args.pid) + ';; *) exit 25;; esac'
        signal = run_as(guard, require=False)
        if signal.returncode:
            # Roll back only this exact replacement, not an intervening writer's file.
            current = run_as('sha256sum ' + q(target)).stdout.decode().split()[0]
            if current == expected:
                rollback = target + '.rollback-' + token
                run_as('test ! -e ' + q(rollback) + ' && cp ' + q(backup + '/original')
                       + ' ' + q(rollback) + ' && chmod ' + mode + ' ' + q(rollback)
                       + ' && mv ' + q(rollback) + ' ' + q(target))
                report.update(changed=False, rolledBack=True)
            else:
                report['rollbackSkipped'] = 'target changed by another writer'
            (args.out / 'summary.json').write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
            raise RuntimeError('DNS PID confirmation/TERM failed; no alternate permission path')
        report['termDispatched'] = True
        report['newFileVerified'] = run_as('sha256sum ' + q(target)).stdout.decode().split()[0] == expected
    (args.out / 'summary.json').write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    main()
