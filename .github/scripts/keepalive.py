# SPDX-License-Identifier: GPL-3.0-or-later
"""Create a same-tree heartbeat commit on automation after 45 idle days."""

from __future__ import annotations

from datetime import datetime, timedelta, timezone
import json
import os
import re
import subprocess
import sys


REPOSITORY = "zzdwymk/iDroid"
BRANCH = "automation"
REF = f"refs/heads/{BRANCH}"
SHA_PATTERN = re.compile(r"^[0-9a-fA-F]{40}$")
IDLE_LIMIT = timedelta(days=45)


def api(method: str, path: str, payload: dict | None = None):
    command = ["gh", "api", "--hostname", "github.com", "--method", method, path]
    if payload is not None:
        command.extend(["--input", "-"])
    result = subprocess.run(
        command,
        input=json.dumps(payload) if payload is not None else None,
        text=True,
        capture_output=True,
        check=False,
    )
    if result.returncode:
        raise RuntimeError(f"GitHub API {method} {path} failed: {result.stderr[:1000]}")
    return json.loads(result.stdout) if result.stdout.strip() else None


def write_output(text: str) -> None:
    path = os.environ.get("GITHUB_STEP_SUMMARY")
    if path:
        with open(path, "a", encoding="utf-8") as summary:
            summary.write(text.rstrip() + "\n")


def main() -> int:
    if os.environ.get("GITHUB_REPOSITORY") != REPOSITORY:
        raise RuntimeError("Heartbeat is restricted to the configured repository.")
    if os.environ.get("GITHUB_REF") != REF:
        raise RuntimeError("Heartbeat is permitted only on refs/heads/automation.")
    if not os.environ.get("GH_TOKEN"):
        raise RuntimeError("GH_TOKEN is required to update the automation ref.")

    repository = api("GET", f"repos/{REPOSITORY}")
    if repository.get("default_branch") != BRANCH:
        raise RuntimeError("The automation branch must remain the repository default branch.")

    ref = api("GET", f"repos/{REPOSITORY}/git/ref/heads/{BRANCH}")
    head = ref["object"]["sha"]
    if not isinstance(head, str) or not SHA_PATTERN.fullmatch(head):
        raise RuntimeError("The automation branch returned an invalid commit SHA.")

    commit = api("GET", f"repos/{REPOSITORY}/git/commits/{head}")
    commit_date = commit["committer"]["date"]
    last_commit = datetime.fromisoformat(commit_date.replace("Z", "+00:00"))
    if last_commit.tzinfo is None:
        raise RuntimeError("The automation commit timestamp is missing a timezone.")
    age = datetime.now(timezone.utc) - last_commit.astimezone(timezone.utc)
    tree = commit["tree"]["sha"]
    if not isinstance(tree, str) or not SHA_PATTERN.fullmatch(tree):
        raise RuntimeError("The automation branch returned an invalid tree SHA.")

    if age < IDLE_LIMIT:
        days = max(age.total_seconds(), 0) / 86400
        write_output(
            f"## Automation schedule keepalive\n\n"
            f"No heartbeat needed; `{BRANCH}` was last updated {days:.1f} days ago."
        )
        print("No heartbeat needed; automation branch activity is recent.")
        return 0

    heartbeat = api(
        "POST",
        f"repos/{REPOSITORY}/git/commits",
        {
            "message": "ci: keep automation schedule alive [skip ci]",
            "tree": tree,
            "parents": [head],
        },
    )
    heartbeat_sha = heartbeat["sha"]
    if not isinstance(heartbeat_sha, str) or not SHA_PATTERN.fullmatch(heartbeat_sha):
        raise RuntimeError("GitHub returned an invalid heartbeat commit SHA.")
    if heartbeat.get("tree", {}).get("sha") != tree or heartbeat.get("parents", [{}])[0].get("sha") != head:
        raise RuntimeError("The heartbeat did not preserve automation's tree and parent.")

    # force=false (explicit) protects any concurrent automation update.
    api(
        "PATCH",
        f"repos/{REPOSITORY}/git/refs/heads/{BRANCH}",
        {"sha": heartbeat_sha, "force": False},
    )
    verified = api("GET", f"repos/{REPOSITORY}/git/ref/heads/{BRANCH}")
    if verified.get("object", {}).get("sha") != heartbeat_sha:
        raise RuntimeError("A concurrent writer changed automation after the heartbeat push.")

    write_output(
        f"## Automation schedule keepalive\n\n"
        f"Created same-tree heartbeat `{heartbeat_sha}` on `{BRANCH}`. "
        "No source files changed; `main` and `custom` were not modified."
    )
    print(f"Created same-tree heartbeat {heartbeat_sha} on {BRANCH}.")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (KeyError, OSError, RuntimeError, subprocess.SubprocessError, ValueError) as error:
        print(f"keepalive: {error}", file=sys.stderr)
        raise SystemExit(1)
