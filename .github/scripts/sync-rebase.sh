#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 iDroid contributors
#
# Keep zzdwymk/iDroid main an exact tiann/iDroid main mirror, then rebase custom.
# Never run this against an existing checkout: all Git work is isolated below.
# Production requires GIT_SSH_COMMAND supplied by the caller (deploy key).
# SYNC_REPORT_DIR must be new or empty. Reports survive temporary repo cleanup.
# refs/tags/automation/custom-base records the confirmed upstream base of custom.
# PAUSE_CUSTOM_SHA may name a previously conflicting custom SHA (40 hex digits).
# A matching custom is paused after main sync; a different custom is retried.
# Exit codes: 0 success, 20 rebase content conflict, 1 operational/lease error.
# TEST_MODE=1 permits only absolute local bare-repository overrides and optional
# data-only push barriers; no test controls are accepted in production.

set -Eeuo pipefail
umask 077

if (($#)); then
    printf 'sync-rebase: no command-line arguments are accepted\n' >&2
    exit 1
fi

# Do not inherit repository/config/trace settings from the workflow checkout.
# Keep GIT_SSH_COMMAND: it is intentionally prepared outside this script.
unset GIT_DIR GIT_WORK_TREE GIT_COMMON_DIR GIT_INDEX_FILE GIT_OBJECT_DIRECTORY
unset GIT_ALTERNATE_OBJECT_DIRECTORIES GIT_NAMESPACE GIT_SHALLOW_FILE
unset GIT_REPLACE_REF_BASE GIT_CONFIG GIT_CONFIG_COUNT GIT_CONFIG_PARAMETERS
unset GIT_EXEC_PATH GIT_TEMPLATE_DIR GIT_EXTERNAL_DIFF GIT_DIFF_OPTS
unset GIT_SSH GIT_SSH_VARIANT GIT_ASKPASS SSH_ASKPASS
unset GIT_AUTHOR_NAME GIT_AUTHOR_EMAIL GIT_COMMITTER_NAME GIT_COMMITTER_EMAIL
unset GIT_AUTHOR_DATE GIT_COMMITTER_DATE
for trace_variable in "${!GIT_TRACE@}"; do
    unset "$trace_variable"
done
export GIT_CONFIG_NOSYSTEM=1 GIT_CONFIG_SYSTEM=/dev/null GIT_CONFIG_GLOBAL=/dev/null
export GIT_ATTR_NOSYSTEM=1 GIT_TERMINAL_PROMPT=0 GCM_INTERACTIVE=never
export GIT_EDITOR=: GIT_SEQUENCE_EDITOR=: LC_ALL=C

status=error
error_stage=initialization
main_sha=
main_before=
custom_before=
custom_after=
custom_base_sha=
main_updated=false
custom_pushed=false
rebased=false
rebase_attempted=false
conflict=false
custom_paused=false
equivalent_patch_count=0
main_archive_tag=
custom_archive_tag=
work_dir=
temp_root=
report_dir=
file_protocol=never

git_safe() {
    command git -c core.hooksPath=/dev/null -c init.templateDir= \
        -c core.fsmonitor=false -c core.autocrlf=false -c core.logAllRefUpdates=true \
        -c credential.helper= -c submodule.recurse=false -c gc.auto=0 \
        -c maintenance.auto=false -c fetch.writeCommitGraph=false \
        -c protocol.allow=never -c protocol.ext.allow=never \
        -c protocol.https.allow=always -c protocol.ssh.allow=always \
        -c "protocol.file.allow=$file_protocol" "$@"
}

git_work() {
    git_safe -C "$work_dir/repo" "$@"
}

fail() {
    error_stage=$1
    printf 'sync-rebase: operation failed at %s; see report logs\n' "$error_stage" >&2
    exit 1
}

cleanup_work() {
    [[ -n "$work_dir" ]] || return 0
    local owner resolved parent base
    # Verify the exact absolute target and our marker immediately before rm.
    [[ -d "$work_dir" && ! -L "$work_dir" ]] || return 1
    resolved=$(realpath -e -- "$work_dir") || return 1
    parent=$(dirname -- "$resolved")
    base=$(basename -- "$resolved")
    [[ "$resolved" == "$work_dir" && "$parent" == "$temp_root" ]] || return 1
    [[ "$base" == idroid-sync.* && "$base" != idroid-sync. ]] || return 1
    [[ -f "$work_dir/.idroid-sync-owned" && ! -L "$work_dir/.idroid-sync-owned" ]] || return 1
    IFS= read -r owner < "$work_dir/.idroid-sync-owned" || return 1
    [[ "$owner" == "$work_dir" ]] || return 1
    rm -rf -- "$work_dir"
}

write_summary() {
    local code=$1
    [[ -n "$report_dir" && -d "$report_dir" ]] || return 0
    python3 - "$report_dir/summary.json" "$status" "$main_sha" "$main_before" \
        "$custom_before" "$custom_base_sha" "$custom_after" "$rebased" "$conflict" "$main_updated" "$custom_pushed" \
        "$rebase_attempted" "$custom_paused" "$equivalent_patch_count" \
        "$main_archive_tag" "$custom_archive_tag" "$error_stage" "$code" "$report_dir" <<'PY' || return 1
import json
import sys
keys = ["status", "main_sha", "main_before", "custom_before", "custom_base_sha", "custom_after", "rebased",
        "conflict", "main_updated", "custom_pushed", "rebase_attempted",
        "custom_paused", "equivalent_patch_count", "main_archive_tag", "custom_archive_tag",
        "error_stage", "exit_code", "report_dir"]
data = dict(zip(keys, sys.argv[2:]))
for key in ("rebased", "conflict", "main_updated", "custom_pushed", "rebase_attempted", "custom_paused"):
    data[key] = data[key] == "true"
for key in ("equivalent_patch_count", "exit_code"):
    data[key] = int(data[key])
data["official_repository"] = "tiann/iDroid"
data["fork_repository"] = "zzdwymk/iDroid"
data["equivalence_note"] = "Git patch-id evidence only; no semantic feature deletion."
with open(sys.argv[1], "w", encoding="utf-8") as out:
    json.dump(data, out, ensure_ascii=True, indent=2)
    out.write("\n")
PY
    [[ -f "$report_dir/summary.json" ]] || return 1
    if [[ -n "${GITHUB_OUTPUT:-}" ]]; then
        {
            printf 'status=%s\nmain_sha=%s\ncustom_before=%s\ncustom_after=%s\n' \
                "$status" "$main_sha" "$custom_before" "$custom_after"
            printf 'main_before=%s\ncustom_base_sha=%s\n' "$main_before" "$custom_base_sha"
            printf 'rebased=%s\nconflict=%s\nmain_updated=%s\ncustom_pushed=%s\n' \
                "$rebased" "$conflict" "$main_updated" "$custom_pushed"
            printf 'rebase_attempted=%s\nequivalent_patch_count=%s\n' \
                "$rebase_attempted" "$equivalent_patch_count"
            printf 'custom_paused=%s\n' "$custom_paused"
            printf 'main_archive_tag=%s\ncustom_archive_tag=%s\n' \
                "$main_archive_tag" "$custom_archive_tag"
            printf 'report_dir=%s\nerror_stage=%s\nexit_code=%s\n' \
                "$report_dir" "$error_stage" "$code"
        } >> "$GITHUB_OUTPUT" || return 1
    fi
    return 0
}

finish() {
    local code
    trap - EXIT
    set +e
    case "$status" in
        success|paused) code=0 ;;
        conflict) code=20 ;;
        *) code=1 ;;
    esac
    if ! cleanup_work; then
        status=error
        error_stage=cleanup
        code=1
        printf 'sync-rebase: refused unsafe or failed temporary cleanup\n' >&2
    fi
    if ! write_summary "$code"; then
        status=error
        error_stage=outputs
        code=1
        printf 'sync-rebase: failed to write result outputs\n' >&2
        unset GITHUB_OUTPUT
        write_summary "$code" || true
    fi
    printf 'sync-rebase: status=%s exit=%s report=%s\n' "$status" "$code" "$report_dir"
    exit "$code"
}
trap finish EXIT
trap 'status=error; error_stage=interrupted; exit 1' HUP INT TERM

for required in git python3 mktemp realpath; do
    command -v "$required" >/dev/null 2>&1 || fail dependencies
done

temp_root=$(realpath -e -- "${RUNNER_TEMP:-${TMPDIR:-/tmp}}") || fail temp-root
[[ -d "$temp_root" ]] || fail temp-root
requested_report=${SYNC_REPORT_DIR:-"$temp_root/idroid-sync-report"}
[[ "$requested_report" != *$'\n'* && "$requested_report" != *$'\r'* ]] || fail report-path
[[ ! -L "$requested_report" ]] || fail report-path
report_dir=$(realpath -m -- "$requested_report") || fail report-path
[[ "$report_dir" != *$'\n'* && "$report_dir" != *$'\r'* ]] || { report_dir=; fail report-path; }
if [[ -e "$report_dir" ]]; then
    [[ -d "$report_dir" ]] || { report_dir=; fail report-directory; }
    shopt -s nullglob dotglob
    report_entries=("$report_dir"/*)
    shopt -u nullglob dotglob
    ((${#report_entries[@]} == 0)) || { report_dir=; fail report-not-empty; }
else
    mkdir -p -- "$report_dir" || { report_dir=; fail report-directory; }
fi
: > "$report_dir/git.log"
: > "$report_dir/rebase.log"
: > "$report_dir/conflicted-files.txt"
: > "$report_dir/git-cherry.txt"
: > "$report_dir/equivalent-patches.txt"
: > "$report_dir/drop-evidence.txt"

pause_custom_sha=${PAUSE_CUSTOM_SHA:-}
[[ -z "$pause_custom_sha" || "$pause_custom_sha" =~ ^[0-9a-fA-F]{40}$ ]] || fail pause-custom-sha
pause_custom_sha=${pause_custom_sha,,}

official_url=https://github.com/tiann/iDroid.git
fork_url=git@github.com:zzdwymk/iDroid.git
case "${TEST_MODE:-0}" in
    0|'')
        for test_variable in "${!SYNC_TEST_@}"; do
            [[ -z "${!test_variable}" ]] || fail production-test-override
        done
        [[ -n "${GIT_SSH_COMMAND:-}" ]] || fail ssh-command-required
        ;;
    1)
        file_protocol=always
        official_url=${SYNC_TEST_OFFICIAL_URL:-}
        fork_url=${SYNC_TEST_FORK_URL:-}
        for local_remote in "$official_url" "$fork_url"; do
            [[ "$local_remote" == /* && -d "$local_remote" ]] || fail test-remote
            [[ "$(git_safe --git-dir="$local_remote" rev-parse --is-bare-repository 2>> "$report_dir/git.log")" == true ]] || fail test-remote
        done
        official_url=$(realpath -e -- "$official_url")
        fork_url=$(realpath -e -- "$fork_url")
        ;;
    *) fail test-mode ;;
esac

work_dir=$(mktemp -d -- "$temp_root/idroid-sync.XXXXXXXX") || fail temp-workspace
printf '%s\n' "$work_dir" > "$work_dir/.idroid-sync-owned"
mkdir -- "$work_dir/repo"
error_stage=init
git_safe init --quiet "$work_dir/repo" >> "$report_dir/git.log" 2>&1
git_work config user.name 'github-actions[bot]'
git_work config user.email '41898282+github-actions[bot]@users.noreply.github.com'
git_work remote add official "$official_url"
git_work remote add fork "$fork_url"

# These are full (non-shallow) fetches with fixed refs and no submodule traversal.
error_stage=fetch-official
git_work fetch --no-tags --no-recurse-submodules official \
    '+refs/heads/main:refs/remotes/official/main' >> "$report_dir/git.log" 2>&1
error_stage=fetch-fork
git_work fetch --no-tags --no-recurse-submodules fork \
    '+refs/heads/main:refs/remotes/fork/main' \
    '+refs/heads/custom:refs/remotes/fork/custom' >> "$report_dir/git.log" 2>&1
main_sha=$(git_work rev-parse --verify 'refs/remotes/official/main^{commit}')
main_before=$(git_work rev-parse --verify 'refs/remotes/fork/main^{commit}')
custom_before=$(git_work rev-parse --verify 'refs/remotes/fork/custom^{commit}')
custom_after=$custom_before
git_work update-ref refs/heads/official-main "$main_sha"

git_work fetch --no-tags --no-recurse-submodules fork \
    '+refs/tags/automation/custom-base:refs/tags/automation/custom-base' \
    >> "$report_dir/git.log" 2>&1 || fail custom-base-fetch
custom_base_sha=$(git_work rev-parse --verify 'refs/tags/automation/custom-base^{commit}') || fail custom-base
[[ "$custom_base_sha" =~ ^[0-9a-f]{40}$ ]] || fail custom-base-format
git_work cat-file -e "$custom_base_sha^{commit}" || fail custom-base-object
git_work merge-base --is-ancestor "$custom_base_sha" "$custom_before" || fail custom-base-custom-ancestor

test_barrier() {
    [[ "${TEST_MODE:-0}" == 1 ]] || return 0
    local path=$1 elapsed=0
    [[ -n "$path" ]] || return 0
    [[ "$path" == /* && -d "$path" && ! -L "$path" ]] || fail test-barrier
    printf '%s\n' "$custom_before" > "$path/ready"
    while [[ ! -f "$path/go" ]]; do
        ((elapsed < 600)) || fail test-barrier-timeout
        sleep 0.05
        elapsed=$((elapsed + 1))
    done
}

archive_ref() {
    local label=$1 sha=$2 run_tag tag existing verified
    [[ "$sha" =~ ^[0-9a-f]{40}$ ]] || fail archive-sha
    run_tag=${GITHUB_RUN_ID:-local-$(date -u +%Y%m%dT%H%M%SZ)}
    tag="archive/${label}-before-rewrite-${run_tag}-${GITHUB_RUN_ATTEMPT:-1}-${sha:0:12}"
    existing=$(git_work ls-remote --refs fork "refs/tags/$tag" 2>> "$report_dir/git.log") || fail archive-check
    if [[ -n "$existing" ]]; then
        [[ "${existing%%$'\t'*}" == "$sha" ]] || fail archive-tag-collision
    else
        git_work push --porcelain --no-verify fork "$sha:refs/tags/$tag" \
            >> "$report_dir/git.log" 2>&1 || fail archive-push
    fi
    verified=$(git_work ls-remote --refs fork "refs/tags/$tag" 2>> "$report_dir/git.log") || fail archive-verify
    [[ "${verified%%$'\t'*}" == "$sha" ]] || fail archive-verify
    printf '%s' "$tag"
}

# main is always the exact official snapshot, including after a custom conflict.
if [[ "$main_before" != "$main_sha" ]]; then
    error_stage=push-main
    main_archive_tag=$(archive_ref main "$main_before")
    test_barrier "${SYNC_TEST_BEFORE_MAIN_PUSH_DIR:-}"
    git_work push --porcelain --no-verify \
        "--force-with-lease=refs/heads/main:$main_before" fork \
        "$main_sha:refs/heads/main" >> "$report_dir/git.log" 2>&1
    main_updated=true
fi
error_stage=verify-main
remote_main=$(git_work ls-remote --refs fork refs/heads/main 2>> "$report_dir/git.log")
[[ "${remote_main%%$'\t'*}" == "$main_sha" ]] || fail verify-main

if ! git_work merge-base --is-ancestor "$custom_base_sha" "$main_sha"; then
    error_stage=upstream-history-rewritten
    printf 'sync-rebase: official main no longer descends from recorded custom base %s; main mirrored but custom preserved\n' \
        "$custom_base_sha" >&2
    fail upstream-history-rewritten
fi

# The recorded custom-conflict state (for example in an open Issue). Keep main
# current, but do not repeatedly replay or notify for the same custom snapshot.
if [[ -n "$pause_custom_sha" && "$custom_before" == "$pause_custom_sha" ]]; then
    status=paused
    custom_after=$custom_before
    custom_paused=true
    error_stage=custom-paused
    exit 0
fi

error_stage=patch-evidence
git_work cherry -v refs/heads/official-main "$custom_before" \
    > "$report_dir/git-cherry.txt" 2>> "$report_dir/git.log"
while IFS= read -r cherry_line; do
    if [[ "$cherry_line" == '- '* ]]; then
        printf '%s\n' "$cherry_line" >> "$report_dir/equivalent-patches.txt"
        equivalent_patch_count=$((equivalent_patch_count + 1))
    fi
done < "$report_dir/git-cherry.txt"
git_work checkout --quiet -b custom-work "$custom_before" >> "$report_dir/git.log" 2>&1

error_stage=ancestor-check
if git_work merge-base --is-ancestor refs/heads/official-main HEAD; then
    # Avoid replaying/recreating merges when custom already contains main.
    :
else
    ancestor_code=$?
    [[ "$ancestor_code" == 1 ]] || fail ancestor-check
    if [[ -n "$(git_work rev-list --merges "$custom_base_sha..$custom_before")" ]]; then
        # Merge commits can contain manual conflict resolutions that Git cannot
        # infer during rebase. Refuse to silently flatten or discard them.
        error_stage=custom-merge-review-required
        printf 'sync-rebase: custom contains merge commits after base %s; resolve/rebase them manually\n' \
            "$custom_base_sha" >&2
        printf 'Manual merge review required; no custom commits were changed.\n' > "$report_dir/manual-review.txt"
        status=conflict
        conflict=true
        exit 20
    fi
    rebase_attempted=true
    error_stage=rebase
    old_commit_count=$(git_work rev-list --count "$custom_base_sha..$custom_before")
    if git_work rebase --no-fork-point --reapply-cherry-picks --keep-empty --empty=keep \
        --onto "$main_sha" "$custom_base_sha" \
        > "$report_dir/rebase.log" 2>&1; then
        custom_after=$(git_work rev-parse --verify 'HEAD^{commit}')
        [[ "$custom_after" == "$custom_before" ]] || rebased=true
        new_commit_count=$(git_work rev-list --count "$main_sha..$custom_after")
        if [[ "$old_commit_count" != "$new_commit_count" ]]; then
            : > "$report_dir/range-diff.txt"
            if (( old_commit_count > 0 || new_commit_count > 0 )); then
                git_work range-diff "$custom_base_sha..$custom_before" "$main_sha..$custom_after" \
                    > "$report_dir/range-diff.txt" 2>> "$report_dir/git.log" || true
            fi
            error_stage=custom-commit-count-changed
            printf 'sync-rebase: refusing custom rewrite: commit count changed from %s to %s\n' \
                "$old_commit_count" "$new_commit_count" >&2
            fail custom-commit-count-changed
        fi
        : > "$report_dir/range-diff.txt"
        if (( old_commit_count > 0 || new_commit_count > 0 )); then
            git_work range-diff "$custom_base_sha..$custom_before" "$main_sha..$custom_after" \
                > "$report_dir/range-diff.txt" 2>> "$report_dir/git.log" || fail custom-range-diff
        fi
    else
        git_work diff --name-only --diff-filter=U \
            > "$report_dir/conflicted-files.txt" 2>> "$report_dir/git.log"
        git_work status --porcelain=v1 \
            > "$report_dir/rebase-status.txt" 2>> "$report_dir/git.log"
        if [[ -s "$report_dir/conflicted-files.txt" ]]; then
            error_stage=rebase-abort
            git_work rebase --abort >> "$report_dir/rebase.log" 2>&1 || fail rebase-abort
            custom_after=$custom_before
            status=conflict
            conflict=true
            error_stage=rebase-conflict
            exit 20
        fi
        git_work rebase --abort >> "$report_dir/rebase.log" 2>&1 || true
        fail rebase
    fi
fi

# Git's own evidence is retained; never guess whether a feature is redundant.
while IFS= read -r rebase_line; do
    case "$rebase_line" in
        *'skipped previously applied commit '*|*'dropping '*|*'patch contents already upstream'*)
            printf '%s\n' "$rebase_line" >> "$report_dir/drop-evidence.txt" ;;
    esac
done < "$report_dir/rebase.log"
error_stage=verify-custom-ancestor
git_work merge-base --is-ancestor "$main_sha" "$custom_after" || fail verify-custom-ancestor
if [[ "$custom_after" != "$custom_before" ]]; then
    error_stage=push-custom
    custom_archive_tag=$(archive_ref custom "$custom_before")
    test_barrier "${SYNC_TEST_BEFORE_CUSTOM_PUSH_DIR:-}"
    # Advance custom and its official-base record atomically; neither a
    # concurrent custom push nor a concurrent base update can be overwritten.
    git_work push --atomic --porcelain --no-verify \
        "--force-with-lease=refs/heads/custom:$custom_before" \
        "--force-with-lease=refs/tags/automation/custom-base:$custom_base_sha" fork \
        "$custom_after:refs/heads/custom" "$main_sha:refs/tags/automation/custom-base" \
        >> "$report_dir/git.log" 2>&1
    custom_pushed=true
elif [[ "$custom_base_sha" != "$main_sha" ]]; then
    # A user already rebased/merged custom themselves; preserve their exact SHA
    # and update only the bookkeeping base to current main.
    git_work push --porcelain --no-verify \
        "--force-with-lease=refs/tags/automation/custom-base:$custom_base_sha" fork \
        "$main_sha:refs/tags/automation/custom-base" >> "$report_dir/git.log" 2>&1
fi
error_stage=verify-custom-remote
remote_custom=$(git_work ls-remote --refs fork refs/heads/custom 2>> "$report_dir/git.log")
[[ "${remote_custom%%$'\t'*}" == "$custom_after" ]] || fail verify-custom-remote
status=success
error_stage=
exit 0
