#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run stateless DNS, core-device or AKS interface smoke in a separate scratch arena.

Does not launch launchd, use GPU/panel links, prepare Data, install an APK, or stop the
current iOS. Stages only uniquely named project-owned test files and leaves them inspectable.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
import runpy
import shlex
import subprocess
import sys
import uuid

CHECKS = {'libc-memory', 'libc-inet', 'libc-errno', 'cf-string-constant', 'cf-string-utf8',
          'cf-array-callbacks', 'cf-dictionary-callbacks', 'xpc-dictionary', 'xpc-array-nested',
          'dispatch-block-byref', 'dispatch-timer-cancel'}


VALIDATOR_PATH = Path(__file__).resolve().with_name('macho-smoke-verify.py')
VALIDATOR = runpy.run_path(str(VALIDATOR_PATH))
EXPECTED_COUNTS = {('dns', 'default'): 11, ('core', 'default'): 11,
                   ('core', 'software'): 160, ('core', 'strong'): 266,
                   ('aks', 'software'): 66, ('aks', 'legacy'): 24}


def assess_output(kind, profile, text, status):
    # Anchor to actual programme output, not syscall trace snippets. UTF8 has a digit.
    checks = []
    final = False
    count, mode_flags = None, {}
    prefix = r'^(?:\[pid [0-9]+ fd [12]\] )?'
    if kind == 'dns':
        checks = re.findall(prefix + r'dnsbridge_smoke: ([a-z0-9-]+) (PASS|FAIL)$', text, re.MULTILINE)
        final = len(re.findall(prefix + r'dnsbridge_smoke: PASS \(0 failures\)$', text, re.MULTILINE)) == 1
        count = len(checks)
        final = final and count == len(CHECKS) and {name for name, _ in checks} == CHECKS and all(value == 'PASS' for _, value in checks)
    elif kind == 'core':
        if profile == 'default':
            found = re.findall(prefix + r'PASS virtual_core_devices DEFAULT: ([0-9]+) checks; owned services absent$', text, re.MULTILINE)
            count = int(found[0]) if len(found) == 1 else None
            final = count == EXPECTED_COUNTS[(kind, profile)]
        else:
            found = re.findall(prefix + r'PASS virtual_core_devices SOFTWARE_SIMULATED: ([0-9]+) checks; SEP RFC3394 \+ baseband AT/PDP/ICMP; test_unlock=([01]) p256=([01]) owner_fork=([01]); no Apple authentication or real radio$', text, re.MULTILINE)
            flags = ('1', '1', '1') if profile == 'strong' else ('0', '0', '0')
            count = int(found[0][0]) if len(found) == 1 else None
            if len(found) == 1:
                mode_flags = dict(zip(['test_unlock', 'p256', 'owner_fork'], [value == '1' for value in found[0][1:]]))
            final = (count == EXPECTED_COUNTS[(kind, profile)] and tuple(found[0][1:]) == flags
                     if len(found) == 1 else False)
        checks = [['final', 'PASS']] if final else []
        final = final and 'FAIL virtual_core_devices:' not in text
    else:
        label = 'SOFTWARE_SIMULATED' if profile == 'software' else 'LEGACY_IDKW_COMPAT_ONLY'
        found = re.findall(prefix + r'PASS software_sep_compat ' + label + r': ([0-9]+) checks; publicIOConnectCallMethod; key32-wrap40-unwrap32; noData; noHardwareSecurity$', text, re.MULTILINE)
        count = int(found[0]) if len(found) == 1 else None
        final = count == EXPECTED_COUNTS[(kind, profile)] and 'FAIL software_sep_compat:' not in text
        checks = [['final', 'PASS']] if final else []
    return {'checks': checks, 'checkCount': count, 'expectedCheckCount': EXPECTED_COUNTS[(kind, profile)],
            'modeFlags': mode_flags, 'passed': status == 0 and final}


def self_test():
    dns = ''.join('dnsbridge_smoke: %s PASS\n' % n for n in sorted(CHECKS)) + 'dnsbridge_smoke: PASS (0 failures)\n'
    assert assess_output('dns', 'default', dns, 0)['passed']
    assert not assess_output('dns', 'default', dns.replace('dnsbridge_smoke: cf-string-utf8 PASS\n', ''), 0)['passed']
    assert not assess_output('dns', 'default', dns.replace('libc-inet PASS', 'libc-inet FAIL'), 0)['passed']
    assert not assess_output('dns', 'default', dns, 1)['passed']
    core = 'PASS virtual_core_devices SOFTWARE_SIMULATED: 266 checks; SEP RFC3394 + baseband AT/PDP/ICMP; test_unlock=1 p256=1 owner_fork=1; no Apple authentication or real radio\n'
    assert assess_output('core', 'strong', core, 0)['passed']
    assert not assess_output('core', 'software', core, 0)['passed']
    assert not assess_output('core', 'strong', core.replace('owner_fork=1', 'owner_fork=0'), 0)['passed']
    default = 'PASS virtual_core_devices DEFAULT: 11 checks; owned services absent\n'
    assert assess_output('core', 'default', default, 0)['passed']
    aks = 'PASS software_sep_compat SOFTWARE_SIMULATED: 66 checks; publicIOConnectCallMethod; key32-wrap40-unwrap32; noData; noHardwareSecurity\n'
    assert assess_output('aks', 'software', aks, 0)['passed']
    assert not assess_output('aks', 'legacy', aks, 0)['passed']
    print('smoke output assessment: 10 offline checks passed')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--serial', required=True)
    parser.add_argument('--adb', default='adb')
    parser.add_argument('--kernel', type=Path, required=True)
    parser.add_argument('--guest', type=Path, required=True)
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--kind', choices=['dns', 'core', 'aks'], default='dns')
    parser.add_argument('--profile', choices=['default', 'software', 'strong', 'legacy'], default='default')
    parser.add_argument('--worker', type=Path)
    args = parser.parse_args()
    valid = {'dns': {'default'}, 'core': {'default', 'software', 'strong'}, 'aks': {'software', 'legacy'}}
    if args.profile not in valid[args.kind]:
        parser.error('invalid kind/profile combination')
    needs_worker = args.profile in {'software', 'strong'}
    worker_bytes = b''
    if needs_worker:
        if args.worker is None or not args.worker.is_file():
            parser.error('software/strong profile requires existing --worker')
        worker_bytes = args.worker.read_bytes()
        try:
            worker_validation = VALIDATOR['validate_elf_aarch64'](worker_bytes, 'private SEP worker')
        except VALIDATOR['ValidationError'] as error:
            parser.error(str(error))
    if args.out.exists() or not args.kernel.is_file() or not args.guest.is_file():
        parser.error('new output directory and existing kernel/guest files are required')
    kernel_bytes, guest_bytes = args.kernel.read_bytes(), args.guest.read_bytes()
    # Fail locally before any ADB invocation or staging; guest smoke has no entitlements.
    dependencies = ['/usr/lib/libSystem.B.dylib']
    if args.kind == 'dns':
        dependencies = ['/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation',
                        '/System/Library/Frameworks/SystemConfiguration.framework/SystemConfiguration',
                        '/usr/lib/libSystem.B.dylib']
    try:
        kernel_validation = VALIDATOR['validate_elf_aarch64'](kernel_bytes, 'ikernel')
        guest_validation = VALIDATOR['validate_macho'](guest_bytes, args.guest.name,
            expected_dependencies=dependencies, mode='pre-staging-' + args.kind)
    except VALIDATOR['ValidationError'] as error:
        parser.error(str(error))
    artifact_validation = {'kernel': kernel_validation, 'guest': guest_validation,
                           'worker': worker_validation if needs_worker else None,
                           'validatorSha256': hashlib.sha256(VALIDATOR_PATH.read_bytes()).hexdigest(),
                           'guestRuntime': 'not executed by artifact validation'}
    args.out.mkdir(parents=True)
    (args.out / 'artifact-validation.json').write_text(json.dumps(artifact_validation, indent=2) + '\n', encoding='utf-8')
    prefix = [args.adb, '-s', args.serial]
    records = []

    def command(*parts, timeout=20, require=True):
        result = subprocess.run(prefix + list(parts), capture_output=True, timeout=timeout)
        records.append({'argv': prefix + list(parts), 'returncode': result.returncode,
                        'stdout': result.stdout.decode('utf-8', 'replace'),
                        'stderr': result.stderr.decode('utf-8', 'replace')})
        (args.out / 'commands.json').write_text(json.dumps(records, indent=2) + '\n', encoding='utf-8')
        if require and result.returncode:
            raise RuntimeError('device command failed; inspect commands.json')
        return result

    def run_as(shell_command, **kwargs):
        return command('shell', 'run-as dev.idroid.panel sh -c ' + shlex.quote(shell_command), **kwargs)

    if command('get-state').stdout.strip() != b'device':
        raise RuntimeError('device is not online and authorized')
    home = '/data/user/0/dev.idroid.panel/files'
    run_as('test ! -e ' + shlex.quote(home + '/device'))
    run_as('test -f ' + shlex.quote(home + '/root/sbin/launchd'))
    token = uuid.uuid4().hex
    remote = home + '/dev/guest-smoke-' + token
    temporary_kernel = '/data/local/tmp/idroid-dns-abi-kernel-' + token
    temporary_guest = '/data/local/tmp/idroid-dns-abi-guest-' + token
    names = {'dns': 'dnsbridge_smoke', 'core': 'virtual_core_devices', 'aks': 'software_sep_compat'}
    guest_name = names[args.kind] + '_' + token[:12]
    temporary_worker = '/data/local/tmp/idroid-core-worker-' + token
    guest_path = '/usr/local/bin/' + guest_name
    absolute_guest = home + '/root' + guest_path
    # UUID-only suffixes and fixed absolute prefixes; no supplied path becomes shell syntax.
    assert re.fullmatch('[0-9a-f]{32}', token)
    for path in ((temporary_kernel, temporary_guest, temporary_worker) if needs_worker else (temporary_kernel, temporary_guest)):
        command('shell', 'test ! -e ' + shlex.quote(path) + ' && test ! -L ' + shlex.quote(path))
    command('push', str(args.kernel), temporary_kernel, timeout=40)
    command('push', str(args.guest), temporary_guest, timeout=30)
    if needs_worker:
        command('push', str(args.worker), temporary_worker, timeout=30)
    run_as('test ! -e ' + shlex.quote(remote) + ' && test ! -L ' + shlex.quote(remote)
           + ' && mkdir -m 700 ' + shlex.quote(remote)
           + ' && mkdir -m 700 ' + shlex.quote(remote + '/scratch')
           + ' && cp ' + shlex.quote(temporary_kernel) + ' ' + shlex.quote(remote + '/ikernel')
           + ' && chmod 700 ' + shlex.quote(remote + '/ikernel'))
    if needs_worker:
        run_as('cp ' + shlex.quote(temporary_worker) + ' ' + shlex.quote(remote + '/sepemu')
               + ' && chmod 700 ' + shlex.quote(remote + '/sepemu'))
        found = run_as('sha256sum ' + shlex.quote(remote + '/sepemu')).stdout.decode().split()[0]
        if found != hashlib.sha256(worker_bytes).hexdigest():
            raise RuntimeError('copied worker hash mismatch')
    for parent in (home + '/root/usr/local', home + '/root/usr/local/bin'):
        run_as('test ! -L ' + shlex.quote(parent) + ' && mkdir -p ' + shlex.quote(parent))
    run_as('test ! -e ' + shlex.quote(absolute_guest) + ' && test ! -L ' + shlex.quote(absolute_guest)
           + ' && cp ' + shlex.quote(temporary_guest) + ' ' + shlex.quote(absolute_guest)
           + ' && chmod 755 ' + shlex.quote(absolute_guest))
    hashes = run_as('sha256sum ' + shlex.quote(remote + '/ikernel') + ' '
                    + shlex.quote(absolute_guest)).stdout.decode().splitlines()
    expected = [hashlib.sha256(kernel_bytes).hexdigest(), hashlib.sha256(guest_bytes).hexdigest()]
    if [line.split()[0] for line in hashes] != expected:
        raise RuntimeError('copied program hash mismatch')
    argv = ['timeout', '--preserve-status', '-k', '2', '60' if args.kind == 'core' else '25', remote + '/ikernel',
            '--root', home + '/root', '--scratch', remote + '/scratch', '--panel-port', '0',
            '--log', 'trap,missing', '--only', guest_name]
    guest_args = []
    if needs_worker:
        argv += ['--virtual-core-devices', '--sep-worker', remote + '/sepemu']
    if args.kind == 'core':
        guest_args = ['--expect-disabled' if args.profile == 'default' else '--expect-enabled']
        if args.profile == 'strong':
            argv += ['--allow-test-unlock']
            guest_args += ['--expect-test-unlock', '--p256', '--owner-fork']
    elif args.kind == 'aks':
        guest_args = ['--expect-software' if args.profile == 'software' else '--expect-legacy']
        if needs_worker:
            argv += ['--software-sep-test']
    argv += [guest_path] + guest_args
    log = remote + '/smoke.log'
    execute = ' '.join(shlex.quote(arg) for arg in argv) + ' > ' + shlex.quote(log) + ' 2>&1'
    result = run_as(execute, timeout=75 if args.kind == 'core' else 40, require=False)  # shell-v2 propagates the native status
    output = command('exec-out', 'run-as', 'dev.idroid.panel', 'dd', 'if=' + log, 'status=none', timeout=30).stdout
    if len(output) > 16 * 1024 * 1024:
        raise RuntimeError('smoke log exceeds bound')
    (args.out / 'smoke.log').write_bytes(output)
    text = output.decode('utf-8', 'replace')
    assessment = assess_output(args.kind, args.profile, text, result.returncode)
    checks, passed = assessment['checks'], assessment['passed']
    summary = {'serial': args.serial, 'remoteScratch': remote, 'stagedGuest': guest_path,
               'nativeReturncode': result.returncode, 'kernelSha256': expected[0], 'guestSha256': expected[1],
               'kind': args.kind, 'profile': args.profile, 'workerSha256': hashlib.sha256(worker_bytes).hexdigest() if needs_worker else None,
               'checks': checks, 'checkCount': assessment['checkCount'],
                'expectedCheckCount': assessment['expectedCheckCount'], 'modeFlags': assessment['modeFlags'],
                'runtimeArgv': argv,
                'runtimeModeFlags': {'virtualCoreDevices': '--virtual-core-devices' in argv,
                                     'softwareSepTest': '--software-sep-test' in argv,
                                     'allowTestUnlock': '--allow-test-unlock' in argv,
                                     'guestP256': '--p256' in guest_args,
                                     'guestOwnerFork': '--owner-fork' in guest_args},
                'artifactValidation': artifact_validation,
                'validatorSha256': artifact_validation['validatorSha256'],
                'passed': passed, 'installedApk': False, 'startedLaunchd': False,
               'gpuOrPanelEnabled': False, 'stoppedExistingGuest': False}
    (args.out / 'summary.json').write_text(json.dumps(summary, indent=2) + '\n', encoding='utf-8')
    print(json.dumps(summary, indent=2))
    if not passed:
        raise SystemExit(1)


if __name__ == '__main__':
    if sys.argv[1:] == ['--self-test']:
        self_test()
    else:
        main()
