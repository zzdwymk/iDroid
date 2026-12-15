# Cloud upstream synchronization

`zzdwymk/iDroid:main` automatically merges `tiann/iDroid:main` in GitHub
Actions. Nothing runs on, pulls into, or resets a local development checkout.

- **Schedule:** every five minutes, at minutes 02, 07, 12, ..., 57 UTC. GitHub
  may delay or drop scheduled runs under load; this is polling, not real-time
  push delivery. A manual **Run workflow** is available on **Sync upstream main**.
- **No destructive mirror:** commits already on `main` are retained. A normal
  fast-forward push publishes a merge commit, including upstream's workflow
  changes. Concurrent personal pushes cause a retry, never a force push.
- **Keep the monitor:** the synchronization workflow is checked after merging
  and must remain byte-identical. Do not force-reset `main` to upstream or delete
  the workflow: either action can remove the scheduled task itself. The fork
  is expected to be ahead of upstream by its automation and merge commits;
  `behind 0` means all upstream commits are included.
- **Conflicts and errors:** no conflicting merge is pushed. A failure creates
  one Issue assigned to the repository owner, linking to the run. Repeated
  failures do not create duplicate Issues. A successful run closes the alert.
  The alert job is separate so it can also report a sync-job timeout.
  Notifications follow the owner's GitHub notification settings.
- **Idle-repository protection:** when there have been no repository pushes for
  45 days, an empty commit keeps scheduled workflows from reaching GitHub's
  60-day inactivity cutoff. Up-to-date checks otherwise produce no commits.
- **Credentials:** the `upstream-sync` environment permits only the `main`
  branch and holds `UPSTREAM_SYNC_SSH_KEY`. This key can write only this fork,
  not upstream. The sync token remains `contents: read`; the separate alert
  job has only `issues: write` and no access to the key. The sync job uses a
  bare repository and never checks out or executes
  upstream/repository scripts with the key. GitHub SSH host keys come from
  GitHub's HTTPS API. The key is removed from the runner at exit.
- **CI:** synchronization and heartbeat commit messages contain `[skip ci]` to
  avoid launching the upstream project's builds on every cloud synchronization.
  No existing workflow is enabled or disabled by this monitor.

The previous automation stopped on 2026-12-15 after the default branch was
replaced and its workflows, deploy keys, and environments were subsequently
removed. Restoring only the old workflow would not have restored its missing
credentials, and the old target `upstream/main` branch was also deleted.
