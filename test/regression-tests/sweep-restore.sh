#!/usr/bin/env bash
{

# Sweep test: restore, killed, or the start of a child made to fail with
# EIO, before each zfs command it runs (test/interrupt.sh; design/testing.md
# §4). restore changes no file of the repository, so the points are its
# children alone: every zfs command, a kill before each leaving the
# dataset as the commands before it left it. An injected failure must make
# the run fail.
#
# design.md §8.4: an interrupted restore is continued by running it again.
# From a source of 24 snapshots (0 8 12 16 18 20 21 22 23), three starting
# states, each swept by kills and by failures:
# 1. No dataset: restoring 23 receives its whole Fenwick path, 0 16 20 22
#    23, the first full, each later one incremental with -F.
# 2. A dataset at 23 (as 1 leaves it): restoring 21 skips 0 16 20, whose
#    snapshots it holds, and receives 21 from 20, discarding 22 and 23.
# 3. A dataset at 23: restoring 22, whose whole path it holds, receives
#    nothing and rolls the dataset back to 22, discarding 23.
# After each point: the repository is unchanged (restore only reads it);
# restore run again succeeds, and the dataset holds exactly the node's
# Fenwick path.
#
# 66 points, about 6 s against the fake. On real ZFS the starting state
# is made again for each point (--backend).
#
# A kill comes before a child is started, never while a receive reads its
# stream; what a receive cut off part-way leaves is the backend's
# (design/audits/interruption-safety/restore.md §2).
#
# Shown to fail against a scratch build of restore that,
# when the dataset holds node 0's snapshot, takes it to hold the whole path
# but the target: state 1, "k=8 of 23: fork : restore run again failed"
# (after 0 and 16 were received, it received 23 from the absent 22).

set -eo pipefail

warn() { printf "%s\n" "$*" >&2; }
die()  { warn "$@"; exit 1; }

[[ -n "$DIFFMONGER_CMD" && -x "$DIFFMONGER_CMD" && -n "$DIFFMONGER_DATASET" ]] \
    || die "DIFFMONGER_CMD=path DIFFMONGER_DATASET=dataset $0"

D="$DIFFMONGER_CMD"
dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset"
target="$DIFFMONGER_DATASET/diffmonger-temporary-restored"
scratch="$( mktemp -d "$PWD/$USER-diffmonger.XXXXXXXXXXXX" )"
R="$scratch/place/repository"
. "$( dirname "${BASH_SOURCE[0]}" )/../interrupt.sh"
interrupt_build "$scratch"
mkdir "$scratch/place"
export INTERRUPT_UNDER="$scratch/place"

diffmonger() { "$D" "$@" > /dev/null || die "cmd failed: diffmonger $*"; }
destroy()    { zfs list -H -o name "$1" > /dev/null 2>&1 && zfs destroy -R "$1" || :; }
snapshots_of() {
    zfs list -H -t snapshot -o name "$1" 2> /dev/null \
        | sed 's/.*@diffmonger-\([0-9]*\)-.*/\1/' | sort -n | tr '\n' ' '
}
path_of() { "$D" util/fenwick-path node="$1" | sort -n | tr '\n' ' '; }
digest()  { ( cd "$R" && find . -type f -exec md5sum {} + | sort ); }

# The source, made once: restore only reads it.
destroy "$dataset"
diffmonger init R="$R" encryption=false
zfs create -u "$dataset"
for (( i = 0; i != 24; i++ )); do diffmonger snapshot R="$R" dataset="$dataset"; done
before="$( digest )"

restore() { "$D" restore R="$R" dataset="$target" node="$1" > /dev/null 2>&1; }
no_target() { destroy "$target"; }
at_23()     { destroy "$target"; restore 23 || die "setup: restore 23 failed"; }

node=
swept() { interrupted "$D" restore R="$R" dataset="$target" node="$node" > /dev/null 2>&1; }

# The run was stopped as it should be, restore run again succeeds, and the
# dataset is at the node.
continued() {
    local p="$interrupt_point"
    if [[ -n "$INTERRUPT_ERRNO" ]]; then
        (( interrupt_status != 0 )) || die "$p: succeeded despite the failure"
    else
        (( interrupt_status == 137 )) || die "$p: exited $interrupt_status, not killed"
    fi
    [[ "$( digest )" = "$before" ]] || die "$p: the repository changed"
    "$D" restore R="$R" dataset="$target" node="$node" > /dev/null 2> "$scratch/err" \
        || die "$p: restore run again failed: $( cat "$scratch/err" )"
    [[ "$( snapshots_of "$target" )" = "$( path_of "$node" )" ]] \
        || die "$p: the dataset holds $( snapshots_of "$target" ), not node $node's path"
}

for errno in '' EIO; do
    if [[ -n "$errno" ]]; then export INTERRUPT_ERRNO="$errno"; else unset INTERRUPT_ERRNO; fi
    node=23; sweep --backend no_target continued swept
    node=21; sweep --backend at_23 continued swept
    node=22; sweep --backend at_23 continued swept
done

rm -rf "$scratch"
destroy "$dataset"
destroy "$target"
echo PASS
}
