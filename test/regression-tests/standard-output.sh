#!/usr/bin/env bash
{

# Regression test: output that cannot be written to standard output makes
# the command fail, with exit status 1 and a message, once it has done
# everything else (design.md §4.5; main()'s standard_output_written()).
#
# Standard output is /dev/full, where every write fails with ENOSPC, for one
# command of each way diffmonger writes it: list-nodes on an empty
# repository (std::cout), util/alive-after (printf()) and help (a long
# output). Each exits 1, saying "Could not write standard output", and the
# repository is unchanged. The same commands with standard output on
# /dev/null exit 0.
#
# Shown to fail against a build that does not check standard output at its
# end: list-nodes exited 0.

set -eo pipefail

warn() { printf "%s\n" "$*" >&2; }
die()  { warn "$@"; exit 1; }

[[ -n "$DIFFMONGER_CMD" && -x "$DIFFMONGER_CMD" ]] \
    || die "DIFFMONGER_CMD=path $0"
[[ -c /dev/full ]] || die "/dev/full is needed"

D="$DIFFMONGER_CMD"
scratch="$( mktemp -d "$USER-diffmonger.XXXXXXXXXXXX" )"
scratch="$( cd "$scratch" && pwd )"
R="$scratch/repository"

digest() { find "$1" -type f -exec md5sum {} + | sed "s|  $1/|  |" | sort; }

printf ': diffmonger init R=%s encryption=false\n' "$R" >&2
"$D" init R="$R" encryption=false || die "init failed"
before="$( digest "$R" )"

for command in "list-nodes R=$R" "util/alive-after node=100" "help"; do
    rc=0
    # shellcheck disable=SC2086
    "$D" $command > /dev/null || rc=$?
    (( rc == 0 )) || die "$command > /dev/null: exited $rc, not 0"

    printf ': diffmonger %s > /dev/full (must fail)\n' "$command" >&2
    rc=0
    # shellcheck disable=SC2086
    "$D" $command > /dev/full 2> "$scratch/err" || rc=$?
    cat "$scratch/err" >&2
    (( rc == 1 )) || die "$command > /dev/full: exited $rc, not 1"
    grep -q '^Could not write standard output' "$scratch/err" \
        || die "$command > /dev/full: did not say \"Could not write standard output\""
done
[[ "$( digest "$R" )" = "$before" ]] || die "the repository changed"

rm -rf "$scratch"
echo PASS
exit 0
}
