# SPDX-License-Identifier: GPL-3.0-or-later
"""Offline integration tests: real Git, fake GitHub API, isolated temporary repos.

Run with python3 .github/scripts/test_upstream_sync.py (requires PyYAML).
No real remotes, developer checkouts, credentials, or network are used.
"""

import os
from pathlib import Path
import subprocess
import tempfile
import unittest

import yaml


ROOT = Path(__file__).resolve().parents[2]
WORKFLOW = ROOT / '.github/workflows/sync-upstream.yml'
CONFIG = yaml.safe_load(WORKFLOW.read_text())
SYNC = CONFIG['jobs']['sync']['steps'][0]['run']
WORKFLOW_PATH = '.github/workflows/sync-upstream.yml'


def git(*args, cwd=None, check=True):
    return subprocess.run(['/usr/bin/git', *map(str, args)], cwd=cwd,
                          text=True, capture_output=True, check=check).stdout.strip()


class SyncTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix='idroid-sync-test-')
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.seed = self.root / 'seed'
        self.source = self.root / 'upstream.git'
        self.target = self.root / 'fork.git'
        self.runner = self.root / 'runner'
        self.runner.mkdir()
        self.bin = self.root / 'bin'
        self.bin.mkdir()
        git('init', '-b', 'main', self.seed)
        git('config', 'user.name', 'Fixture', cwd=self.seed)
        git('config', 'user.email', 'fixture@example.invalid', cwd=self.seed)
        (self.seed / 'code.txt').write_text('base\n')
        git('add', '.', cwd=self.seed)
        git('commit', '-m', 'base', cwd=self.seed)
        git('clone', '--bare', self.seed, self.source)
        git('clone', '--bare', self.seed, self.target)
        self.base = git('rev-parse', 'HEAD', cwd=self.seed)
        fixture_workflow = self.seed / WORKFLOW_PATH
        fixture_workflow.parent.mkdir(parents=True)
        fixture_workflow.write_text(WORKFLOW.read_text())
        (self.seed / 'personal.txt').write_text('personal changes\n')
        self.commit('automation and personal changes')
        git('push', str(self.target), 'HEAD:main', cwd=self.seed)
        self.original = git('rev-parse', 'main', cwd=self.target)
        self.script = self.root / 'sync.sh'
        self.script.write_text(SYNC)
        self.make_executable('git', '\n'.join([
            '#!/usr/bin/env python3',
            'import os, sys',
            'a = sys.argv[1:]',
            'if len(a) == 6 and a[2:4] == ["remote", "add"]:',
            '    a[5] = os.environ["FIXTURE_SOURCE" if a[4] == "upstream" else "FIXTURE_TARGET"]',
            'if "push" in a and os.environ.get("FIXTURE_RACE"):',
            '    marker = os.environ["FIXTURE_RACE"]',
            '    if not os.path.exists(marker):',
            '        open(marker, "w").close()',
            '        t = os.environ["FIXTURE_TARGET"]',
            '        import subprocess',
            '        def g(*x, **kw):',
            '            return subprocess.check_output(["/usr/bin/git", "-C", t, *x], text=True, **kw).strip()',
            '        old = g("rev-parse", "main")',
            '        new = g("commit-tree", g("rev-parse", "main^{tree}"), "-p", old, input="personal concurrent push\\n")',
            '        g("update-ref", "refs/heads/main", new, old)',
            'os.execv("/usr/bin/git", ["git", *a])',
        ]) + '\n')
        self.make_executable('gh', '\n'.join([
            '#!/usr/bin/env python3',
            'import os, subprocess, sys',
            'path = sys.argv[2]',
            's = os.environ["FIXTURE_SOURCE"]',
            't = os.environ["FIXTURE_TARGET"]',
            'def g(repo, *a):',
            '    return subprocess.check_output(["/usr/bin/git", "-C", repo, *a], text=True).strip()',
            'if path == "meta": print("github.com ssh-ed25519 fixture")',
            'elif path.endswith("/git/ref/heads/main"):',
            '    print(g(s if path.startswith("repos/tiann/") else t, "rev-parse", "main"))',
            'elif "/compare/" in path:',
            '    source, target = path.split("/compare/", 1)[1].split("...")',
            '    # Both objects are available in the fork after a merge. Before',
            '    # merging, compute source-only commits in the fixture seed.',
            '    print(g(os.environ["FIXTURE_SEED"], "rev-list", "--count", target + ".." + source))',
            'else: print(os.environ.get("FIXTURE_PUSHED_AT", "2099-01-01T00:00:00Z"))',
        ]) + '\n')

    def make_executable(self, name, content):
        file = self.bin / name
        file.write_text(content)
        file.chmod(0o755)

    def commit(self, message):
        git('add', '.', cwd=self.seed)
        git('commit', '-m', message, cwd=self.seed)

    def upstream_change(self, conflict=False):
        git('checkout', '-B', 'upstream-fixture', self.base, cwd=self.seed)
        (self.seed / 'code.txt').write_text('upstream update\n')
        self.commit('upstream update')
        git('push', str(self.source), 'HEAD:main', cwd=self.seed)
        if conflict:
            git('checkout', 'main', cwd=self.seed)
            (self.seed / 'code.txt').write_text('personal conflicting update\n')
            self.commit('personal conflict')
            git('push', str(self.target), 'HEAD:main', cwd=self.seed)
            self.original = git('rev-parse', 'main', cwd=self.target)

    def run_sync(self, **extra):
        # Let the fake API see newly created merge objects without a network.
        alternates = self.seed / '.git/objects/info/alternates'
        alternates.write_text(str(self.target / 'objects') + '\n')
        env = dict(os.environ, PATH=str(self.bin) + ':' + os.environ['PATH'],
                   FIXTURE_SOURCE=str(self.source), FIXTURE_TARGET=str(self.target),
                   FIXTURE_SEED=str(self.seed), GITHUB_REPOSITORY='zzdwymk/iDroid',
                   RUNNER_TEMP=str(self.runner), UPSTREAM_SYNC_SSH_KEY='not-a-real-key',
                   GITHUB_STEP_SUMMARY=str(self.root / 'summary'), **extra)
        result = subprocess.run(['bash', self.script], env=env, text=True, capture_output=True)
        if result.returncode:
            return result
        self.assertFalse((self.runner / 'upstream-sync-key').exists())
        return result

    def assert_ok(self, result):
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_no_update_does_not_commit(self):
        self.assert_ok(self.run_sync())
        self.assertEqual(git('rev-parse', 'main', cwd=self.target), self.original)
        self.assertFalse((self.runner / 'upstream-sync.git').exists())

    def test_merge_preserves_personal_files_and_workflow(self):
        self.upstream_change()
        self.assert_ok(self.run_sync())
        self.assertEqual(git('show', 'main:code.txt', cwd=self.target), 'upstream update')
        self.assertEqual(git('show', 'main:personal.txt', cwd=self.target), 'personal changes')
        self.assertEqual(git('rev-parse', 'main:' + WORKFLOW_PATH, cwd=self.target),
                         git('rev-parse', self.original + ':' + WORKFLOW_PATH, cwd=self.target))
        source = git('rev-parse', 'main', cwd=self.source)
        git('merge-base', '--is-ancestor', source, 'main', cwd=self.target)
        self.assertIn('Signed-off-by:', git('log', '-1', '--format=%B', cwd=self.target))

    def test_conflict_never_pushes(self):
        self.upstream_change(conflict=True)
        result = self.run_sync()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('Nothing was pushed', result.stdout)
        self.assertEqual(git('rev-parse', 'main', cwd=self.target), self.original)
        self.assertFalse((self.runner / 'upstream-sync-key').exists())

    def test_idle_keepalive_retains_tree(self):
        self.assert_ok(self.run_sync(FIXTURE_PUSHED_AT='2020-01-01T00:00:00Z'))
        self.assertNotEqual(git('rev-parse', 'main', cwd=self.target), self.original)
        self.assertEqual(git('rev-parse', 'main^{tree}', cwd=self.target),
                         git('rev-parse', self.original + '^{tree}', cwd=self.target))

    def test_concurrent_push_is_preserved(self):
        self.upstream_change()
        self.assert_ok(self.run_sync(FIXTURE_RACE=str(self.root / 'race')))
        self.assertIn('personal concurrent push', git('log', '--format=%s', 'main', cwd=self.target))
        self.assertIn('upstream update', git('log', '--format=%s', 'main', cwd=self.target))


if __name__ == '__main__':
    unittest.main(verbosity=2)
