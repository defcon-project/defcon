#!/bin/sh
# Copyright (c) 2017-2020 The Bitcoin Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.

# This simple script checks for commits beginning with: scripted-diff:
# If found, looks for a script between the lines -BEGIN VERIFY SCRIPT- and
# -END VERIFY SCRIPT-. If no ending is found, it reads until the end of the
# commit message.

# The resulting script should exactly transform the previous commit into the current
# one. Any remaining diff signals an error.

export LC_ALL=C
# A case and subshells: on its way to the list this shell runs no function the caller may export (see below). The
# subshell of each check for a GNU tool clears a trap on EXIT before it ends, whatever the check found, as the first
# checkout back does: the check, not a trap that a function of the caller's set there, gives the subshell's status.
case $1 in
    "") echo "Usage: $0 <commit>..."
        exit 1;;
esac

if ! (sed --help 2>&1 | grep -q 'GNU' || { trap - EXIT; exit 1; }; trap - EXIT); then
    echo "Error: the installed sed package is not compatible. Please make sure you have GNU sed installed in your system.";
    exit 1;
fi

if ! (grep --help 2>&1 | grep -q 'GNU' || { trap - EXIT; exit 1; }; trap - EXIT); then
    echo "Error: the installed grep package is not compatible. Please make sure you have GNU grep installed in your system.";
    exit 1;
fi

RET=0
PREV_BRANCH=$(git name-rev --name-only HEAD)
PREV_HEAD=$(git rev-parse HEAD)
# A list of the commits whose command substitution does not end with 0 fails the check: the checker does not go on
# with what it took. Git runs as it did, alone in a command substitution, but that command substitution is assigned,
# in a subshell, so that its status is kept: the status the shell gives a command substitution of Git alone (where a
# git function the caller exported sets a trap there, the trap can change that status, as it can change what is taken,
# which it could before). The command substitution takes all that Git writes, to the end, which comes once every
# process that writes it, one that a git function left behind too, has closed it. Where the shell exits on a command
# that fails (sh -e), the subshell ends there. Else it writes the status, the length of the list and the list, each of
# the first two with a "/" after it, and another "/" only once all of that was written. That is read whole, as one
# word, in a loop of its own (so that it is no command's status, which sh -e would act on), and told before any commit
# is checked, in a subshell that writes something only where the status is 0, the last "/" came and what is between
# the length's "/" and the last one has that length: "empty" where that holds no word, as the loop over the commits
# splits it, else "ok". Then it is the list, which that loop reads as it read Git's list before; an empty one leaves
# commit unset. What a write cut short leaves has too few "/", or none at its end, or ends at a "/" in the list, before
# which there are fewer characters than in the list, whatever they are: the shell counts them in the same way on both
# sides. Anything else is a list that was not given whole: the check fails and no commit is checked. The checker's own
# shell then unsets commit and exits with 1, and runs nothing else: the two lines of the error and the two checkouts
# that take it back each run in a subshell, of which none decides the status, also with sh -e. The subshell of the
# first checkout clears a trap on EXIT that a git function set in it before it ends, and ends with 1 where the
# checkout failed, so that the second runs where the first failed and only there. So a function the caller exported
# (a git or an echo that replaces its shell, sets a trap on EXIT or sets RET) changes no more than its subshell. On its
# way to the list the checker's own shell runs no such function: its argument is checked with a case, and the checks
# for GNU tools run in subshells (with lastpipe a pipeline's last command runs in the shell itself), so that no
# function of the caller's leaves a trap, a read-only or integer commit or a read-only printf there. Nothing is
# assigned to commit after the loop's last turn, as before. Once Git has run, each subshell drops a function named
# printf that the caller exported, so that no function writes the list or what is told of it. (unset, trap, exit and :
# are special builtins, which a shell run as sh finds before any function, unless a function disabled them with bash's
# enable -n, which no script holds against; the commit and the parameters a subshell sets are its own.)
# shellcheck disable=SC2030,SC2031,SC2066,SC2086
for commit in "$(commit=$(git rev-list --reverse "$1"); set -- "$?" "$commit"; unset -f printf
                 printf %s/%s/%s "$1" "${#2}" "$2" && printf /)"; do
    case $(unset -f printf
           case $commit in (0/*/*/) ;; (*) exit;; esac
           set -- "${commit#0/}"; set -- "${1%%/*}" "${1#*/}"; set -- "$1" "${2%/}"
           case ${#2} in ("$1") ;; (*) exit;; esac
           set -f; set -- $2
           case $# in (0) printf empty;; (*) printf ok;; esac) in
        (ok) commit=${commit#0/}; commit=${commit#*/}; commit=${commit%/};;
        (empty) unset commit;;
        (*) unset commit
            { (echo "Error: cannot list the commits of: $1"); (echo "Failed")
              (git checkout --quiet "$PREV_BRANCH" 2>/dev/null || { trap - EXIT; exit 1; }; trap - EXIT) ||
                  (git checkout --quiet "$PREV_HEAD"); } || :
            exit 1;;
    esac
done
for commit in ${commit-}; do
    if git rev-list -n 1 --pretty="%s" "$commit" | grep -q "^scripted-diff:"; then
        git checkout --quiet "$commit"^ || exit
        SCRIPT="$(git rev-list --format=%b -n1 "$commit" | sed '/^-BEGIN VERIFY SCRIPT-$/,/^-END VERIFY SCRIPT-$/{//!b};d')"
        if test -z "$SCRIPT"; then
            echo "Error: missing script for: $commit"
            echo "Failed"
            RET=1
        else
            echo "Running script for: $commit"
            echo "$SCRIPT"
            (eval "$SCRIPT")
            git --no-pager diff --exit-code "$commit" && echo "OK" || (echo "Failed"; false) || RET=1
        fi
        git reset --quiet --hard HEAD
     else
        if git rev-list "--format=%b" -n1 "$commit" | grep -q '^-\(BEGIN\|END\)[ a-zA-Z]*-$'; then
            echo "Error: script block marker but no scripted-diff in title of commit $commit"
            echo "Failed"
            RET=1
        fi
    fi
done
git checkout --quiet "$PREV_BRANCH" 2>/dev/null || git checkout --quiet "$PREV_HEAD"
exit $RET
