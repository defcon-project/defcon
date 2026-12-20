#!/usr/bin/env bash
# Copyright (c) 2026 The DeFCoN Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
#
# The lints the CI's Lint job runs: the ones that need only Python 3 and Git, and multiprocess for the circular
# dependency lint. Not yet: lint-includes.py, lint-logs.py and lint-locale-dependence.py, which still fail on product
# code (lint-locale-dependence.py on test code too); the lints that need flake8, mypy, codespell, shellcheck, vulture
# or cppcheck (lint-python.py, lint-spelling.py, lint-shell.py, lint-python-dead-code.py, lint-cppcheck-dash.sh);
# the subtree checks, which need subtree merges that this repository's history does not keep; and the scripted-diff
# check (commit-script-check.sh), which checks commits out and resets hard: it joins in a later change, apart from the
# caller's worktree.
#
# usage: ci/dash/lint.sh [<commit range>]   the whitespace and the commit message lints run only with a range.
export LC_ALL=C
set -u
cd "$(git rev-parse --show-toplevel)"
RANGE=${1:-}
failed=()
run() {
  echo "::group::$*"
  if "$@"; then echo "::endgroup::"; else echo "::endgroup::"; echo "::error::$* failed"; failed+=("$*"); fi
}
# The functional runner's own checks: every script is in one of its lists, and every name follows its convention.
# The hosted functional job runs without --ci, so nothing else fails on a script that no list names.
runner_lists() {
  python3 -c "import sys; sys.path.insert(0, 'test/functional'); import test_runner; test_runner.check_script_prefixes(); test_runner.check_script_list(src_dir='.', fail_on_warn=True)"
}
for lint in lint-assertions.py lint-circular-dependencies.py lint-files.py lint-format-strings.py lint-include-guards.py \
            lint-python-mutable-default-parameters.py lint-python-utf8-encoding.py lint-shell-locale.py \
            lint-submodule.py lint-tests.py check-doc.py; do
  run python3 "test/lint/$lint"
done
run runner_lists
if [ -n "$RANGE" ]; then
  run env COMMIT_RANGE="$RANGE" python3 test/lint/lint-whitespace.py
  run env COMMIT_RANGE="$RANGE" python3 test/lint/lint-git-commit-check.py
else
  echo "No commit range: the whitespace and the commit message lints do not run."
fi
if [ ${#failed[@]} -ne 0 ]; then
  printf 'failed: %s\n' "${failed[@]}"
  exit 1
fi
echo "All lints passed"
