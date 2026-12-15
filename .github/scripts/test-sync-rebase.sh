#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 iDroid contributors
#
# Offline regression tests. Only disposable local repositories are mutated.
# Run: bash build/github-sync/maintenance/test-sync-rebase.sh

set -Eeuo pipefail
umask 077
export LC_ALL=C GIT_CONFIG_NOSYSTEM=1 GIT_CONFIG_SYSTEM=/dev/null
export GIT_CONFIG_GLOBAL=/dev/null GIT_TERMINAL_PROMPT=0
unset GIT_DIR GIT_WORK_TREE GIT_COMMON_DIR GIT_INDEX_FILE GIT_CONFIG_COUNT
unset GIT_CONFIG_PARAMETERS GIT_OBJECT_DIRECTORY GIT_ALTERNATE_OBJECT_DIRECTORIES
unset PAUSE_CUSTOM_SHA

script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
sync_script=$script_dir/sync-rebase.sh
[[ -f "$sync_script" ]] || { printf 'Missing sync script\n' >&2; exit 1; }
temp_parent=$(realpath -e -- "${TMPDIR:-/tmp}")
test_root=$(mktemp -d -- "$temp_parent/idroid-sync-tests.XXXXXXXX")
printf '%s\n' "$test_root" > "$test_root/.idroid-sync-tests-owned"
active_pid=
passed=0

cleanup() {
    local result=$? resolved parent base owner
    trap - EXIT
    set +e
    if [[ -n "$active_pid" ]]; then
        kill "$active_pid" 2>/dev/null
        wait "$active_pid" 2>/dev/null
    fi
    resolved=$(realpath -e -- "$test_root")
    parent=$(dirname -- "$resolved")
    base=$(basename -- "$resolved")
    IFS= read -r owner < "$test_root/.idroid-sync-tests-owned"
    if [[ -d "$test_root" && ! -L "$test_root" && "$resolved" == "$test_root" && \
          "$parent" == "$temp_parent" && "$base" == idroid-sync-tests.* && \
          -f "$test_root/.idroid-sync-tests-owned" && ! -L "$test_root/.idroid-sync-tests-owned" && \
          "$owner" == "$test_root" ]]; then
        # Exact absolute target verified above; no pre-existing repo is removed.
        rm -rf -- "$test_root"
    else
        printf 'Refused unsafe test cleanup: %s\n' "$test_root" >&2
        result=1
    fi
    exit "$result"
}
trap cleanup EXIT

git_test() {
    command git -c core.hooksPath=/dev/null -c init.templateDir= \
        -c core.autocrlf=false -c core.fsmonitor=false "$@"
}

die() {
    printf 'FAIL: %s\n' "$*" >&2
    if [[ -f "${report:-}/summary.json" ]]; then
        python3 - "$report" <<'PY'
from pathlib import Path
import sys
for name in ("summary.json", "git.log", "rebase.log"):
    path = Path(sys.argv[1]) / name
    print("---", name, "---")
    if path.exists():
        print(path.read_text())
PY
    fi
    exit 1
}

equal() {
    [[ "$1" == "$2" ]] || die "${3:-values differ}: expected [$2], got [$1]"
}

json_value() {
    python3 - "$report/summary.json" "$1" <<'PY'
import json
import sys
value = json.load(open(sys.argv[1]))[sys.argv[2]]
print(str(value).lower() if isinstance(value, bool) else value)
PY
}

head_of() {
    git_test --git-dir="$fork" rev-parse "refs/heads/$1"
}

init_fixture() {
    case_dir=$test_root/$1
    mkdir -- "$case_dir"
    official=$case_dir/official.git
    fork=$case_dir/fork.git
    work=$case_dir/work
    runner_temp=$case_dir/runner
    mkdir -- "$runner_temp"
    git_test init --quiet --bare -b main "$official"
    git_test init --quiet --bare -b main "$fork"
    git_test init --quiet -b main "$work"
    git_test -C "$work" config user.name 'Offline Test'
    git_test -C "$work" config user.email 'offline@example.invalid'
    git_test -C "$work" remote add official "$official"
    git_test -C "$work" remote add fork "$fork"
    printf 'base\n' > "$work/common.txt"
    printf 'base\n' > "$work/conflict.txt"
    git_test -C "$work" add .
    git_test -C "$work" commit --quiet -m base
    base_sha=$(git_test -C "$work" rev-parse HEAD)
    git_test -C "$work" push --quiet official main
    git_test -C "$work" push --quiet fork main main:custom
    git_test -C "$work" push --quiet fork "$base_sha:refs/tags/automation/custom-base"
    report=$case_dir/report
    run_code=0
}

commit_file() {
    printf '%s\n' "$2" > "$work/$1"
    git_test -C "$work" add -- "$1"
    git_test -C "$work" commit --quiet -m "$3"
}

advance_official() {
    git_test -C "$work" checkout --quiet main
    commit_file "$1" "$2" "$3"
    official_sha=$(git_test -C "$work" rev-parse HEAD)
    git_test -C "$work" push --quiet official main
}

start_custom() {
    git_test -C "$work" checkout --quiet -B custom "$base_sha"
}

push_custom() {
    custom_sha=$(git_test -C "$work" rev-parse HEAD)
    git_test -C "$work" push --quiet fork HEAD:custom
}

run_sync() {
    run_code=0
    TEST_MODE=1 SYNC_TEST_OFFICIAL_URL="$official" SYNC_TEST_FORK_URL="$fork" \
        RUNNER_TEMP="$runner_temp" SYNC_REPORT_DIR="$report" \
        GITHUB_OUTPUT="$case_dir/github-output" bash "$sync_script" \
        > "$case_dir/stdout" 2> "$case_dir/stderr" || run_code=$?
}

assert_clean() {
    shopt -s nullglob dotglob
    local leftovers=("$runner_temp"/*)
    shopt -u nullglob dotglob
    ((${#leftovers[@]} == 0)) || die 'isolated work directory leaked'
}

assert_success() {
    equal "$run_code" 0 'script exit'
    equal "$(json_value status)" success 'result status'
    equal "$(json_value conflict)" false 'conflict status'
    equal "$(json_value custom_paused)" false 'custom not paused'
    equal "$(head_of main)" "$official_sha" 'main is official'
    if [[ "$(json_value main_updated)" == true ]]; then
        main_archive=$(json_value main_archive_tag)
        [[ -n "$main_archive" ]] || die 'missing main recovery tag'
        equal "$(git_test --git-dir="$fork" rev-parse "refs/tags/$main_archive")" \
            "$(json_value main_before)" 'main recovery tag'
    fi
    if [[ "$(json_value custom_pushed)" == true ]]; then
        custom_archive=$(json_value custom_archive_tag)
        [[ -n "$custom_archive" ]] || die 'missing custom recovery tag'
        equal "$(git_test --git-dir="$fork" rev-parse "refs/tags/$custom_archive")" \
            "$(json_value custom_before)" 'custom recovery tag'
    fi
    git_test --git-dir="$fork" merge-base --is-ancestor "$official_sha" "$(head_of custom)" \
        || die 'custom does not contain official main'
    equal "$(git_test --git-dir="$fork" rev-parse refs/tags/automation/custom-base)" \
        "$official_sha" 'recorded official base'
    equal "$(json_value custom_after)" "$(head_of custom)" 'reported custom SHA'
    assert_clean
}

pass() {
    passed=$((passed + 1))
    printf 'PASS %02d: %s\n' "$passed" "$1"
}

init_fixture fast-forward
advance_official official.txt official 'official advance'
run_sync
assert_success
equal "$(head_of custom)" "$official_sha" 'custom fast-forward'
equal "$(json_value main_updated)" true 'main updated'
equal "$(json_value custom_pushed)" true 'custom updated'
pass 'pure official fast-forward synchronizes both main and custom'

init_fixture independent
advance_official official.txt official 'official advance'
start_custom
commit_file personal.txt personal 'personal feature'
push_custom
run_sync
assert_success
equal "$(git_test --git-dir="$fork" show custom:personal.txt)" personal 'personal content'
equal "$(git_test --git-dir="$fork" log -1 --format=%s custom)" 'personal feature' 'personal commit'
equal "$(json_value custom_before)" "$custom_sha" 'original custom SHA'
equal "$(json_value rebased)" true 'rebase happened'
pass 'independent personal feature survives rebase'

init_fixture equivalent
advance_official equivalent.txt implemented 'official equivalent patch'
start_custom
commit_file equivalent.txt implemented 'personal equivalent patch'
commit_file personal.txt retained 'personal still needed'
push_custom
run_sync
assert_success
equal "$(json_value equivalent_patch_count)" 1 'equivalent patch count'
equal "$(git_test --git-dir="$fork" rev-list --count "$official_sha..custom")" 2 'equivalent patch commit retained'
equal "$(git_test --git-dir="$fork" show custom:personal.txt)" retained 'non-equivalent feature retained'
[[ -s "$report/equivalent-patches.txt" && -f "$report/range-diff.txt" ]] || die 'missing Git equivalence/rebase evidence'
[[ ! -s "$report/drop-evidence.txt" ]] || die 'rebase silently dropped an equivalent commit'
pass 'Git-equivalent patch commit is retained as empty beside the independent feature'

init_fixture becomes-empty
git_test -C "$work" checkout --quiet main
printf 'implemented\n' > "$work/subset.txt"
printf 'official extra\n' > "$work/official-extra.txt"
git_test -C "$work" add .
git_test -C "$work" commit --quiet -m 'official implements a larger patch'
official_sha=$(git_test -C "$work" rev-parse HEAD)
git_test -C "$work" push --quiet official main
start_custom
commit_file subset.txt implemented 'personal subset becomes empty'
commit_file personal.txt retained 'personal independent feature'
push_custom
run_sync
assert_success
equal "$(json_value equivalent_patch_count)" 0 'larger official patch is not identical patch-id'
equal "$(git_test --git-dir="$fork" rev-list --count "$official_sha..custom")" 2 'empty commit is retained'
equal "$(git_test --git-dir="$fork" show custom:personal.txt)" retained 'independent feature preserved'
[[ -s "$report/range-diff.txt" ]] || die 'missing range-diff evidence'
pass 'a non-equivalent patch that becomes empty remains in custom history'

init_fixture diverged-main
start_custom
commit_file personal.txt retained 'old personal main history'
push_custom
git_test -C "$work" push --quiet fork HEAD:main
advance_official official.txt official 'official advance'
run_sync
assert_success
git_test --git-dir="$fork" cat-file -e main:personal.txt 2>/dev/null && die 'main is not a pure official tree'
equal "$(git_test --git-dir="$fork" show custom:personal.txt)" retained 'old main personal feature retained on custom'
pass 'explicit main lease replaces diverged old main with the pure official snapshot'

init_fixture conflict
advance_official conflict.txt official 'official conflicting change'
start_custom
commit_file conflict.txt personal 'personal conflicting change'
push_custom
run_sync
equal "$run_code" 20 'conflict exit'
equal "$(json_value status)" conflict 'conflict status'
equal "$(json_value conflict)" true 'conflict flag'
equal "$(head_of main)" "$official_sha" 'main still synchronized'
equal "$(head_of custom)" "$custom_sha" 'remote custom preserved'
equal "$(json_value custom_after)" "$custom_sha" 'reported original custom'
equal "$(json_value custom_pushed)" false 'conflict not pushed'
equal "$(< "$report/conflicted-files.txt")" conflict.txt 'conflict filenames'
assert_clean
pass 'content conflict aborts rebase; custom unchanged and main synchronized'

init_fixture merges
advance_official official.txt official 'official advance'
start_custom
commit_file trunk.txt trunk 'personal trunk'
git_test -C "$work" checkout --quiet -b personal-side
commit_file side.txt side 'personal side'
git_test -C "$work" checkout --quiet custom
commit_file trunk-two.txt trunk-two 'personal second trunk'
git_test -C "$work" merge --quiet --no-ff personal-side -m 'personal merge'
push_custom
run_sync
equal "$run_code" 20 'merge review required'
equal "$(json_value error_stage)" custom-merge-review-required 'merge preservation guard'
equal "$(head_of main)" "$official_sha" 'main still synchronized'
equal "$(head_of custom)" "$custom_sha" 'merge history is preserved'
equal "$(json_value custom_pushed)" false 'merge history is not rewritten'
assert_clean
pass 'custom merge commits stop for review without changing custom'

init_fixture unchanged
official_sha=$base_sha
start_custom
commit_file personal.txt personal 'already on current main'
push_custom
run_sync
assert_success
equal "$(head_of custom)" "$custom_sha" 'unchanged exact SHA'
equal "$(json_value rebase_attempted)" false 'no needless rebase'
equal "$(json_value rebased)" false 'no rewrite'
equal "$(json_value main_updated)" false 'no main push'
equal "$(json_value custom_pushed)" false 'no custom push'
pass 'already-current main/custom does not rewrite history or push'

init_fixture current-merge
official_sha=$base_sha
start_custom
commit_file trunk.txt trunk 'current trunk'
git_test -C "$work" checkout --quiet -b current-side
commit_file side.txt side 'current side'
git_test -C "$work" checkout --quiet custom
git_test -C "$work" merge --quiet --no-ff current-side -m 'current merge'
push_custom
run_sync
assert_success
equal "$(head_of custom)" "$custom_sha" 'current merge exact SHA'
equal "$(json_value rebase_attempted)" false 'current merge is not recreated'
pass 'already-current merge history remains byte-for-byte identical'

wait_ready() {
    local barrier=$1 iteration=0
    until [[ -f "$barrier/ready" ]]; do
        kill -0 "$active_pid" 2>/dev/null || die 'sync process stopped before barrier'
        ((iteration < 600)) || die 'sync push barrier timeout'
        sleep 0.05
        iteration=$((iteration + 1))
    done
}

finish_background() {
    run_code=0
    wait "$active_pid" || run_code=$?
    active_pid=
}

init_fixture custom-lease
advance_official official.txt official 'official advance'
start_custom
commit_file personal.txt personal 'personal feature'
push_custom
barrier=$case_dir/barrier
mkdir -- "$barrier"
    TEST_MODE=1 SYNC_TEST_OFFICIAL_URL="$official" SYNC_TEST_FORK_URL="$fork" \
        CUSTOM_BASE_SHA="$base_sha" \
    SYNC_TEST_BEFORE_CUSTOM_PUSH_DIR="$barrier" RUNNER_TEMP="$runner_temp" \
    SYNC_REPORT_DIR="$report" bash "$sync_script" > "$case_dir/stdout" 2> "$case_dir/stderr" &
active_pid=$!
wait_ready "$barrier"
commit_file concurrent.txt concurrent 'concurrent custom writer'
push_custom
concurrent_sha=$custom_sha
: > "$barrier/go"
finish_background
equal "$run_code" 1 'custom lease failure exit'
equal "$(json_value status)" error 'lease error status'
equal "$(json_value error_stage)" push-custom 'custom push failure stage'
equal "$(json_value custom_pushed)" false 'stale custom not pushed'
equal "$(head_of custom)" "$concurrent_sha" 'concurrent custom writer protected'
equal "$(head_of main)" "$official_sha" 'main remains synchronized'
assert_clean
pass 'explicit custom lease rejects stale rebased result and preserves concurrent update'

init_fixture main-lease
advance_official official.txt official 'official advance'
barrier=$case_dir/barrier
mkdir -- "$barrier"
TEST_MODE=1 SYNC_TEST_OFFICIAL_URL="$official" SYNC_TEST_FORK_URL="$fork" \
    SYNC_TEST_BEFORE_MAIN_PUSH_DIR="$barrier" RUNNER_TEMP="$runner_temp" \
    SYNC_REPORT_DIR="$report" bash "$sync_script" > "$case_dir/stdout" 2> "$case_dir/stderr" &
active_pid=$!
wait_ready "$barrier"
start_custom
commit_file concurrent.txt concurrent 'concurrent main writer'
concurrent_sha=$(git_test -C "$work" rev-parse HEAD)
git_test -C "$work" push --quiet fork HEAD:main
: > "$barrier/go"
finish_background
equal "$run_code" 1 'main lease failure exit'
equal "$(json_value error_stage)" push-main 'main push failure stage'
equal "$(head_of main)" "$concurrent_sha" 'concurrent main writer protected'
equal "$(head_of custom)" "$base_sha" 'custom untouched on main lease failure'
assert_clean
pass 'explicit main lease protects a concurrent main update before custom work'

init_fixture rewritten-upstream
old_custom=$(head_of custom)
old_base=$(git_test --git-dir="$fork" rev-parse refs/tags/automation/custom-base)
git_test -C "$work" checkout --quiet --orphan official-rewritten
git_test -C "$work" rm -rf --quiet .
printf 'rewritten upstream\n' > "$work/rewritten.txt"
git_test -C "$work" add rewritten.txt
git_test -C "$work" commit --quiet -m 'rewritten official history'
official_sha=$(git_test -C "$work" rev-parse HEAD)
git_test -C "$work" push --quiet --force official HEAD:main
run_sync
equal "$run_code" 1 'upstream rewrite exit'
equal "$(json_value error_stage)" upstream-history-rewritten 'upstream rewrite guard'
equal "$(head_of main)" "$official_sha" 'main still mirrors rewritten official'
equal "$(head_of custom)" "$old_custom" 'custom preserved after upstream rewrite'
equal "$(git_test --git-dir="$fork" rev-parse refs/tags/automation/custom-base)" \
    "$old_base" 'old custom base preserved after upstream rewrite'
assert_clean
pass 'upstream history rewrite updates exact main, but cannot replay custom or move its base'

init_fixture production-guard
run_code=0
TEST_MODE=0 SYNC_TEST_OFFICIAL_URL="$official" SYNC_TEST_FORK_URL="$fork" \
    GIT_SSH_COMMAND='false' RUNNER_TEMP="$runner_temp" SYNC_REPORT_DIR="$report" \
    bash "$sync_script" > "$case_dir/stdout" 2> "$case_dir/stderr" || run_code=$?
equal "$run_code" 1 'production override rejected'
equal "$(json_value error_stage)" production-test-override 'override guard stage'
equal "$(head_of main)" "$base_sha" 'override did not mutate main'
equal "$(head_of custom)" "$base_sha" 'override did not mutate custom'
assert_clean
pass 'production rejects local/alternate remote injection before any Git network work'

init_fixture hostile-checkout
advance_official official.txt official 'official advance'
start_custom
printf '#!/bin/sh\ntouch "%s"\n' "$case_dir/source-executed" > "$work/evil.sh"
printf '*.txt filter=evil\n' > "$work/.gitattributes"
git_test -C "$work" add .
git_test -C "$work" commit --quiet -m 'source that must not execute'
push_custom
hostile_template=$case_dir/hostile-template
mkdir -p -- "$hostile_template/hooks"
printf '#!/bin/sh\ntouch "%s"\n' "$case_dir/hook-executed" > "$hostile_template/hooks/post-checkout"
chmod +x -- "$hostile_template/hooks/post-checkout"
export GIT_TEMPLATE_DIR=$hostile_template
export GIT_DIR=$work/.git GIT_WORK_TREE=$work
export GIT_CONFIG_COUNT=1 GIT_CONFIG_KEY_0=filter.evil.smudge
export GIT_CONFIG_VALUE_0="touch '$case_dir/filter-executed'"
run_sync
unset GIT_TEMPLATE_DIR GIT_DIR GIT_WORK_TREE GIT_CONFIG_COUNT GIT_CONFIG_KEY_0 GIT_CONFIG_VALUE_0
assert_success
[[ ! -e "$case_dir/source-executed" && ! -e "$case_dir/hook-executed" && ! -e "$case_dir/filter-executed" ]] \
    || die 'repository source, hook, or inherited filter executed'
equal "$(git_test -C "$work" rev-parse HEAD)" "$custom_sha" 'existing checkout not mutated'
pass 'source is never executed; inherited repo/config/template hooks cannot escape isolation'

init_fixture submodules
advance_official official.txt official 'official advance'
start_custom
printf '[submodule "vendor"]\n\tpath = vendor\n\turl = %s\n' "$case_dir/does-not-exist.git" > "$work/.gitmodules"
git_test -C "$work" add .gitmodules
git_test -C "$work" update-index --add --cacheinfo "160000,$base_sha,vendor"
git_test -C "$work" commit --quiet -m 'personal gitlink is not fetched'
push_custom
run_sync
assert_success
equal "$(git_test --git-dir="$fork" rev-parse custom:vendor)" "$base_sha" 'gitlink retained'
pass 'submodule gitlinks survive without fetching or running their content'

init_fixture report-guard
mkdir -- "$report"
printf 'preserve me\n' > "$report/sentinel"
run_sync
equal "$run_code" 1 'nonempty report rejected'
equal "$(< "$report/sentinel")" 'preserve me' 'existing report untouched'
[[ ! -e "$report/summary.json" ]] || die 'existing report was overwritten'
equal "$(head_of main)" "$base_sha" 'main unchanged on report rejection'
assert_clean
pass 'nonempty report directory is rejected without overwriting existing artifacts'

init_fixture paused-custom
advance_official conflict.txt official 'official advances while custom is paused'
start_custom
commit_file conflict.txt personal 'previously conflicting personal feature'
push_custom
PAUSE_CUSTOM_SHA=${custom_sha^^} run_sync
equal "$run_code" 0 'paused is a successful maintenance operation'
equal "$(json_value status)" paused 'paused status'
equal "$(json_value custom_paused)" true 'paused flag'
equal "$(json_value error_stage)" custom-paused 'paused stage'
equal "$(json_value custom_after)" "$custom_sha" 'paused original SHA'
equal "$(json_value conflict)" false 'no new conflict attempt'
equal "$(json_value rebase_attempted)" false 'paused does not attempt rebase'
equal "$(json_value custom_pushed)" false 'paused does not push custom'
equal "$(json_value main_updated)" true 'main updates despite paused custom'
equal "$(head_of main)" "$official_sha" 'paused main is pure official'
equal "$(head_of custom)" "$custom_sha" 'paused custom untouched'
[[ ! -s "$report/rebase.log" && ! -s "$report/git-cherry.txt" ]] || die 'paused performed patch/rebase work'
[[ "$(< "$case_dir/github-output")" == *'status=paused'* && \
   "$(< "$case_dir/github-output")" == *'custom_paused=true'* ]] || die 'missing paused GitHub outputs'
assert_clean
pass 'same custom SHA pauses before patch/rebase while main continues syncing'

init_fixture stale-pause
advance_official official.txt official 'official advance'
start_custom
commit_file personal.txt personal 'old personal feature'
push_custom
paused_old_sha=$custom_sha
commit_file newer.txt newer 'user updates custom after prior pause'
push_custom
PAUSE_CUSTOM_SHA=$paused_old_sha run_sync
assert_success
equal "$(json_value rebase_attempted)" true 'new custom retries rebase'
equal "$(git_test --git-dir="$fork" show custom:newer.txt)" newer 'new custom work retained'
equal "$(json_value custom_before)" "$custom_sha" 'new custom original SHA'
pass 'stale pause SHA does not block user-updated custom from rebasing'

init_fixture invalid-pause
advance_official official.txt official 'official advance must not be fetched'
invalid_values=("$(printf '%039d' 0)" "$(printf '%041d' 0)" \
    'gggggggggggggggggggggggggggggggggggggggg' $'0000000000000000000000000000000000000000\n')
invalid_index=0
for invalid_pause in "${invalid_values[@]}"; do
    invalid_index=$((invalid_index + 1))
    report=$case_dir/report-$invalid_index
    PAUSE_CUSTOM_SHA=$invalid_pause run_sync
    equal "$run_code" 1 'invalid pause rejected'
    equal "$(json_value error_stage)" pause-custom-sha 'invalid pause validation stage'
    equal "$(json_value status)" error 'invalid pause error status'
    equal "$(json_value custom_paused)" false 'invalid pause not treated as pause'
    equal "$(head_of main)" "$base_sha" 'invalid pause does not update main'
    equal "$(head_of custom)" "$base_sha" 'invalid pause does not touch custom'
    [[ ! -s "$report/git.log" ]] || die 'invalid pause reached Git operations'
    assert_clean
done
pass 'invalid pause SHA rejects wrong length, nonhex, and newline before Git work'

printf '\nAll %s offline sync/rebase tests passed.\n' "$passed"
