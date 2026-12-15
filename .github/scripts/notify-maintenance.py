# SPDX-License-Identifier: GPL-3.0-or-later
"""Update one GitHub Issue for branch-maintenance failures and recovery."""

from __future__ import annotations

import json
import os
from pathlib import Path
import re
import subprocess
import sys


REPOSITORY = "zzdwymk/iDroid"
ISSUE_TITLE = "[automation] custom Rebase needs attention"
SHA_PATTERN = re.compile(r"^[0-9a-fA-F]{40}$")
VALID_STATUSES = {"success", "paused", "conflict", "error"}


def gh_api(method: str, path: str, payload: dict | None = None):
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


def value_from_report(report_dir: Path) -> dict:
    if report_dir.is_symlink() or not report_dir.exists():
        return {}
    summary = report_dir / "summary.json"
    if summary.is_symlink() or not summary.is_file():
        return {}
    try:
        loaded = json.loads(summary.read_text(encoding="utf-8"))
    except (OSError, UnicodeError, json.JSONDecodeError):
        return {}
    return loaded if isinstance(loaded, dict) else {}


def valid_sha(value: str | None) -> str:
    return value.lower() if value and SHA_PATTERN.fullmatch(value) else "unknown"


def write_summary(text: str) -> None:
    path = os.environ.get("GITHUB_STEP_SUMMARY")
    if path:
        with open(path, "a", encoding="utf-8") as summary:
            summary.write(text.rstrip() + "\n")


def main() -> int:
    if os.environ.get("GITHUB_REPOSITORY") != REPOSITORY:
        raise RuntimeError("Maintenance notifications are restricted to the configured repository.")
    if not os.environ.get("GH_TOKEN"):
        raise RuntimeError("GH_TOKEN is required for the issue-only notification job.")

    job_result = os.environ.get("MAINTENANCE_JOB_RESULT", "unknown")
    if job_result in {"cancelled", "skipped"}:
        write_summary(f"## Maintenance notification\n\nThe maintenance job was {job_result}; no Issue was changed.")
        return 0

    report_dir = Path(os.environ.get("REPORT_DIR", ""))
    report = value_from_report(report_dir)

    def field(env_name: str, report_name: str, fallback: str = "unknown") -> str:
        env_value = os.environ.get(env_name, "").strip()
        report_value = report.get(report_name)
        if isinstance(report_value, (str, int, bool)) and str(report_value).strip():
            return str(report_value).strip()
        return env_value or fallback

    status = field("MAINTENANCE_STATUS", "status", "")
    main_sha = valid_sha(field("MAIN_SHA", "main_sha", ""))
    custom_before = valid_sha(field("CUSTOM_BEFORE", "custom_before", ""))
    custom_after = valid_sha(field("CUSTOM_AFTER", "custom_after", ""))
    conflict = field("CONFLICT", "conflict", "false").lower() == "true"
    error_stage = field("ERROR_STAGE", "error_stage", "unknown")
    exit_code = field("PROCESS_EXIT_CODE", "exit_code", "unknown")

    if status not in VALID_STATUSES:
        status = "error"
        error_stage = "missing-or-invalid-maintenance-report"
    if job_result != "success" and status in {"success", "paused"}:
        status = "error"
        error_stage = error_stage if error_stage != "unknown" else f"maintenance-job-{job_result}"
    if status == "conflict":
        conflict = True

    conflicts = ""
    conflict_file = report_dir / "conflicted-files.txt"
    if conflict_file.is_file() and not conflict_file.is_symlink():
        try:
            conflicts = conflict_file.read_text(encoding="utf-8", errors="replace")
        except OSError:
            conflicts = ""
    conflicts = conflicts.replace("```", "'''").strip()[:6000]
    if error_stage == "custom-merge-review-required":
        manual_review_file = report_dir / "manual-review.txt"
        if manual_review_file.is_file() and not manual_review_file.is_symlink():
            try:
                conflicts = manual_review_file.read_text(encoding="utf-8", errors="replace").strip()[:6000]
            except OSError:
                pass

    run_url = os.environ.get("RUN_URL", "").strip()
    if not run_url:
        run_id = os.environ.get("GITHUB_RUN_ID", "unknown")
        run_url = f"https://github.com/{REPOSITORY}/actions/runs/{run_id}"

    write_summary(
        "\n".join(
            [
                f"## Branch maintenance: {status}",
                "",
                f"Official main: `{main_sha}`",
                f"Custom before: `{custom_before}`",
                f"Custom result: `{custom_after}`",
                f"Error stage: `{error_stage}`; process exit: `{exit_code}`",
                "",
                f"Run: {run_url}",
            ]
        )
    )

    issues = gh_api("GET", f"repos/{REPOSITORY}/issues?state=open&per_page=100")
    if not isinstance(issues, list):
        raise RuntimeError("GitHub returned an invalid open-Issue list.")
    current = next(
        (
            issue
            for issue in issues
            if isinstance(issue, dict)
            and "pull_request" not in issue
            and issue.get("title") == ISSUE_TITLE
            and issue.get("user", {}).get("login") == "github-actions[bot]"
        ),
        None,
    )

    if status == "paused":
        # The open conflict Issue itself records why this exact custom SHA is paused.
        print("Custom remains paused; the existing Issue is left unchanged.")
        return 0

    if status == "success":
        if current:
            gh_api(
                "PATCH",
                f"repos/{REPOSITORY}/issues/{current['number']}",
                {"state": "closed", "state_reason": "completed"},
            )
            print(f"Closed recovered maintenance Issue #{current['number']}.")
        else:
            print("Maintenance succeeded; there is no open alert to close.")
        return 0

    marker = f"<!-- idroid-maintenance {main_sha} {custom_before} {status} {error_stage} -->"
    blocked_marker = f"<!-- idroid-custom-blocked {custom_before} -->"
    current_body = current.get("body", "") if current else ""
    if current and marker in current_body:
        print("This exact maintenance state is already reported; the Issue is unchanged.")
        return 0
    if current and conflict and blocked_marker in current_body:
        print("This custom SHA already has an unresolved conflict; the Issue is unchanged.")
        return 0

    if error_stage == "custom-merge-review-required":
        explanation = (
            "The custom history contains merge commits after its recorded official base. "
            "Because those merges may contain manual conflict resolutions, automation stopped "
            "without rewriting custom. `main` was synchronized independently. Review and rebase "
            "the custom history manually before retrying."
        )
    elif conflict:
        explanation = (
            "The automatic rebase found content conflicts. No rebased custom commit was pushed; "
            "the original `custom` branch is preserved. `main` is synchronized independently."
        )
    else:
        explanation = (
            f"Automatic maintenance failed at `{error_stage}` (job `{job_result}`, "
            f"script exit `{exit_code}`). Review the run and report before retrying. "
            "Any custom history update is protected by an explicit old-SHA lease."
        )

    body_lines = [
        marker,
        "@zzdwymk Automatic processing needs attention.",
        "",
        explanation,
        "",
        f"Official `main`: `{main_sha}`",
        f"`custom` before: `{custom_before}`",
        f"`custom` result: `{custom_after}`",
        "",
        "Conflicted files or diagnostic excerpt:",
        "```text",
        conflicts or "No conflict-file list was available; inspect the linked run and its artifact.",
        "```",
        "",
        "Resolve the issue in a separate custom worktree, preserve personal changes, and retry the workflow.",
        run_url,
    ]
    if conflict and custom_before != "unknown":
        body_lines.extend(["", blocked_marker])
    body = "\n".join(body_lines)

    if current:
        gh_api("PATCH", f"repos/{REPOSITORY}/issues/{current['number']}", {"body": body})
        print(f"Updated maintenance Issue #{current['number']} once for the new state.")
    else:
        issue = gh_api(
            "POST",
            f"repos/{REPOSITORY}/issues",
            {"title": ISSUE_TITLE, "body": body, "assignees": ["zzdwymk"]},
        )
        print(issue.get("html_url", f"Created maintenance Issue #{issue.get('number', 'unknown')}"))
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, RuntimeError, subprocess.SubprocessError, ValueError) as error:
        print(f"notify-maintenance: {error}", file=sys.stderr)
        raise SystemExit(1)
