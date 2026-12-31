#!/usr/bin/env bash
{

# Regression test: descriptors 0–2 closed at start-up are pointed at
# /dev/null before anything is opened (design.md §4.7), so that no file
# diffmonger opens takes a standard number and receives its output.
#
# On a repository of 3 snapshots. The first descriptor a command opens after
# the protocol check is the repository directory, for the lock (design.md
# §4.1); a write to it fails.
#
# 1. list-nodes with standard output closed: exits 0 (the table would
#    otherwise go to the directory's descriptor, and fail).
# 2. restore of an absent node with standard error closed: exits 1.
# 3. snapshot with all three closed: exits 0, and the new node restores (its
#    Fenwick path), with list-nodes listing every node.
# The repository is unchanged by 1 and 2.
#
# Not tested here, being checked by hand: with /dev/null missing, a command
# with a closed descriptor refuses, doing nothing.
#
# Shown to fail against a build that leaves the descriptors closed: section
# 1 ("1: list-nodes exited 1").

set -eo pipefail

warn() { printf "%s\n" "$*" >&2; }
die()  { warn "$@"; exit 1; }

[[ -n "$DIFFMONGER_CMD" && -x "$DIFFMONGER_CMD" && -n "$DIFFMONGER_DATASET" ]] \
    || die "DIFFMONGER_CMD=path DIFFMONGER_DATASET=dataset $0"

D="$DIFFMONGER_CMD"
dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset"
target="$DIFFMONGER_DATASET/diffmonger-temporary-restored"
scratch="$( mktemp -d "$USER-diffmonger.XXXXXXXXXXXX" )"
scratch="$( cd "$scratch" && pwd )"
R="$scratch/repository"

diffmonger() {
    printf ': diffmonger %s\n' "$*" >&2
    "$D" "$@" || die "cmd failed: diffmonger $*"
}
destroy() { zfs list -H -o name "$1" > /dev/null 2>&1 && zfs destroy -R "$1" || :; }
snapshots_of() {
    zfs list -H -t snapshot -o name "$1" | sed -nE 's/.*@diffmonger-([0-9]+)-.*/\1/p' \
        | sort -n | tr '\n' ' '
}
path_of() { "$D" util/fenwick-path node="$1" | sort -n | tr '\n' ' '; }
alive_after() { "$D" util/alive-after node="$1" | sort -n | tr '\n' ' '; }
digest() { find "$1" -type f -exec md5sum {} + | sed "s|  $1/|  |" | sort; }

for d in "$dataset" "$target"; do destroy "$d"; done
zfs create -u "$dataset"
diffmonger init R="$R" encryption=false
for (( i = 0; i != 3; i++ )); do diffmonger snapshot R="$R" dataset="$dataset"; done
before="$( digest "$R" )"

# 1. Standard output closed.
printf ': diffmonger list-nodes R=%s >&-\n' "$R" >&2
rc=0
"$D" list-nodes R="$R" >&- || rc=$?
(( rc == 0 )) || die "1: list-nodes exited $rc"
[[ "$( digest "$R" )" = "$before" ]] || die "1: the repository changed"

# 2. Standard error closed.
printf ': diffmonger restore R=%s node=99 … 2>&- (must fail)\n' "$R" >&2
rc=0
"$D" restore R="$R" node=99 dataset="$target" 2>&- > /dev/null || rc=$?
(( rc == 1 )) || die "2: restore exited $rc, not 1"
[[ "$( digest "$R" )" = "$before" ]] || die "2: the repository changed"

# 3. All three closed.
printf ': diffmonger snapshot R=%s … <&- >&- 2>&-\n' "$R" >&2
rc=0
"$D" snapshot R="$R" dataset="$dataset" <&- >&- 2>&- || rc=$?
(( rc == 0 )) || die "3: snapshot exited $rc"
listed="$( "$D" list-nodes R="$R" show=all | tr '\n' ' ' )"
[[ "$listed" = "$( alive_after 3 )" ]] || die "3: list-nodes lists $listed"
diffmonger restore R="$R" dataset="$target" > /dev/null 2>&1
[[ "$( snapshots_of "$target" )" = "$( path_of 3 )" ]] \
    || die "3: restored $( snapshots_of "$target" ), not $( path_of 3 )"

for d in "$dataset" "$target"; do destroy "$d"; done
rm -rf "$scratch"
echo PASS
exit 0
}
