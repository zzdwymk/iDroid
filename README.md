<!-- SPDX-License-Identifier: GPL-3.0-or-later -->

# iDroid cloud maintenance

This repository uses three long-lived branches:

- `main` mirrors `tiann/iDroid:main` exactly.
- `custom` keeps personal changes and is rebased onto the official `main` when it is safe.
- `automation` is the default branch for GitHub Actions schedules and maintenance files.

See [docs/automation.md](docs/automation.md) for the maintenance process, conflict handling, permissions, and recovery refs.
