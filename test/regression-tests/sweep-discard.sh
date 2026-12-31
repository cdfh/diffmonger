#!/usr/bin/env bash
{

# Sweep test: discard (design.md §8.16; acceptance-scenarios.md, 38a, 39b),
# killed, or a call made to fail with EIO, at each change it makes to the
# repository and at each child it starts (test/interrupt.sh; design/testing.md
# §4). An injected failure must make the run fail.
#
# After each point, verify passes on what the run left (every invariant holds
# at every instant), no node at or below after is gone, and none is gone while
# the breadcrumb is still the old one; discard run again succeeds, verify
# passes, and the repository holds the nodes at or below after, its breadcrumb
# at the highest of them with its A unchanged. Starting states:
#
# 1. A mirror at rate 1h, its head 7, with nodes 8 to 15 waiting: after=5,
#    which drops the head too.
# 2. A source at 9, its dataset not put back, with the backend snapshot of a
#    run interrupted before it committed node 10, and what that run wrote of
#    the node's blob in temporary-snapshot/: after=7, given the
#    dataset. The scratch is removed before the breadcrumb is written, which
#    a full filesystem would otherwise refuse (§8.16 step 5).
#    Once the breadcrumb has moved and until every node is dropped,
#    snapshot refuses the source, changing nothing, also when node 8 alone is
#    left; at the end the dataset holds the snapshots of the nodes left and
#    no other, and snapshot takes node 8 anew.
# 3. As 2, without the dataset: the same, but that the dataset never changes,
#    and the new snapshot is not the old node 8's.
#
# 252 points; about 30 s against the fake.
#
# Shown to fail against a scratch build without step 4:
# state 2, "k=1 of 27: … the dataset holds 0 4 6 7 10 , not 0 4 6 7"; and
# against one deleting before it writes the breadcrumb: state 1, "k=6
# of 70: fsync repository: holds … 14 before the breadcrumb moved". The
# scratch's removal shown to fail against a scratch build
# that never removes it: state 2, "k=1 of 30: fsync repository/snapshots: no
# 'remove repository/temporary-snapshot$' before the first 'open
# repository/breadcrumb/tmp$' (changes none and 10)"; and against one that
# removes it after writing the breadcrumb: "… (changes 16 and 10)".

set -eo pipefail

warn() { printf "%s\n" "$*" >&2; }
die()  { warn "$@"; exit 1; }

[[ -n "$DIFFMONGER_CMD" && -x "$DIFFMONGER_CMD" && -n "$DIFFMONGER_DATASET" ]] \
    || die "DIFFMONGER_CMD=path DIFFMONGER_DATASET=dataset $0"

D="$DIFFMONGER_CMD"
dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset"
scratch="$( mktemp -d "$PWD/$USER-diffmonger.XXXXXXXXXXXX" )"
S="$scratch/source" P="$scratch/place" R="$scratch/place/repository"
here="$( cd "$( dirname "${BASH_SOURCE[0]}" )/.." && pwd )"
. "$here/interrupt.sh"
interrupt_build "$scratch"
mkdir "$P"
export INTERRUPT_UNDER="$P"

diffmonger() { "$D" "$@" > /dev/null || die "cmd failed: diffmonger $*"; }
destroy()    { zfs list -H -o name "$1" > /dev/null 2>&1 && zfs destroy -R "$1" || :; }
nodes()      { ls "$1/snapshots" | sort -n | tr '\n' ' '; }
snaps()      { zfs list -H -p -t snapshot -o name,guid "$dataset"; }
backend()    { snaps | sed -nE 's/.*@diffmonger-([0-9]+)-.*/\1/p' | sort -n | tr '\n' ' '; }
head_of()    { echo $(( $( od -An -tu8 -N8 "$R/breadcrumb/cur" | tr -d ' ' ) - 1 )); }
a_of()       { od -An -tx1 -j8 -N8 "$R/breadcrumb/cur"; }
# The source $1, made afresh with its dataset, holding nodes 0 to $2.
source_to() {
    rm -rf "$1"
    destroy "$dataset"
    diffmonger init R="$1" encryption=false
    zfs create -u "$dataset"
    for (( i = 0; i <= $2; i++ )); do diffmonger snapshot R="$1" dataset="$dataset"; done
}

# What each state holds: all its nodes, those to keep, its head and A, and
# its dataset's snapshots.
all= kept= old_head= a= old_snaps= after=
starts() {
    after="$1" all="$( nodes "$R" )" old_head="$( head_of )" a="$( a_of )" old_snaps="$( snaps )"
    kept="$( for k in $all; do (( k > after )) || printf '%s ' "$k"; done )"
}
waiting() {
    source_to "$S" 7
    rm -rf "$R"
    diffmonger init-mirror R="$R" min-duration-between-snapshots=1h
    "$D" send R="$S" cmd="$D" =receive =R="$R" > /dev/null 2>&1 || die "setup: send failed"
    for (( i = 8; i <= 15; i++ )); do
        diffmonger snapshot R="$S" dataset="$dataset"
        "$D" send R="$S" cmd="$D" =receive =R="$R" > /dev/null 2>&1 || die "setup: send failed"
    done
    starts 5
    [[ "$old_head" = 7 && "$( wc -w <<< "$all" )" -ge 12 ]] \
        || die "setup: the mirror holds $all, its head $old_head"
}
source_at_9() {
    source_to "$R" 9
    export FAULT_FILE="$scratch/fault"
    echo send:kill > "$FAULT_FILE"
    ! "$D" snapshot R="$R" dataset="$dataset" zfs-cmd="$here/fault-cmd" =zfs > /dev/null 2>&1 \
        || die "setup: the snapshot was not killed"
    starts 7
    [[ "$( backend )" = "${all}10 " ]] || die "setup: the dataset holds $( backend ), the source $all"
    [[ -e "$R/temporary-snapshot/blob" ]] || die "setup: the killed snapshot left no blob in the scratch"
}

plain()   { "$D" discard R="$R" after="$after" "$@"; }
swept()   { interrupted "$D" discard R="$R" after="$after" > /dev/null 2>&1; }
swept_with_dataset() {
    interrupted "$D" discard R="$R" after="$after" dataset="$dataset" > /dev/null 2>&1
}

# checked <discard's other parameters…>: what the run left, and discard run
# again.
checked() {
    local p="$interrupt_point" k held before
    if [[ -n "$INTERRUPT_ERRNO" ]]; then
        (( interrupt_status != 0 )) || die "$p: succeeded despite the failure"
    else
        (( interrupt_status == 137 )) || die "$p: exited $interrupt_status, not killed"
    fi
    "$D" verify R="$R" > /dev/null 2> "$scratch/err" \
        || die "$p: verify failed on what the run left: $( cat "$scratch/err" )"
    held="$( nodes "$R" )"
    for k in $kept; do [[ -d "$R/snapshots/$k" ]] || die "$p: node $k is gone"; done
    [[ "$( head_of )" != "$old_head" || "$held" = "$all" ]] \
        || die "$p: holds $held before the breadcrumb moved"

    if [[ ! -e "$R/mirror-config" && "$( head_of )" != "$old_head" && "$held" != "$kept" ]]; then
        before="$( snaps )"
        ! "$D" snapshot R="$R" dataset="$dataset" > /dev/null 2> "$scratch/err" \
            || die "$p: snapshot accepted a source holding $held, its head $( head_of )"
        grep -q "waiting above the breadcrumb" "$scratch/err" \
            || die "$p: snapshot says: $( cat "$scratch/err" )"
        [[ "$( nodes "$R" )" = "$held" && "$( snaps )" = "$before" ]] \
            || die "$p: a refused snapshot changed something"
        # One node left alone, which looks most like an unfinished one's.
        [[ "$held" != "${kept}8 " ]] || alone=true
    fi

    plain "$@" > /dev/null 2> "$scratch/err" || die "$p: run again, it failed: $( cat "$scratch/err" )"
    "$D" verify R="$R" > /dev/null 2> "$scratch/err" \
        || die "$p: verify failed after it was run again: $( cat "$scratch/err" )"
    [[ "$( nodes "$R" )" = "$kept" ]] || die "$p: holds $( nodes "$R" ), not $kept"
    [[ " $kept" = *" $( head_of ) " && "$( a_of )" = "$a" ]] \
        || die "$p: the breadcrumb's head is $( head_of ), or its A has changed"
}
discarded() { checked; }
takes_8() {
    diffmonger snapshot R="$R" dataset="$dataset"
    [[ "$( nodes "$R" )" = *" 8 " ]] || die "$interrupt_point: snapshot left $( nodes "$R" )"
    local name; name="$( "$D" list-nodes R="$R" | awk '$1 == 8 { print $3 }' )"
    ! grep -qF -- "$name" <<< "$old_snaps" || die "$interrupt_point: the old node 8's snapshot was adopted"
}
discarded_with_dataset() {
    interrupt_precedes 'remove repository/temporary-snapshot$' 'open repository/breadcrumb/tmp$'
    checked dataset="$dataset"
    # Whichever run destroyed node 10's snapshot: the first does so before it
    # writes the breadcrumb, after which the second could not find it.
    [[ "$( backend )" = "$kept" ]] || die "$interrupt_point: the dataset holds $( backend ), not $kept"
    takes_8
}
discarded_without_dataset() {
    [[ "$( snaps )" = "$old_snaps" ]] || die "$interrupt_point: the dataset changed"
    checked
    [[ "$( snaps )" = "$old_snaps" ]] || die "$interrupt_point: run again, it changed the dataset"
    takes_8
}

for errno in '' EIO; do
    if [[ -n "$errno" ]]; then export INTERRUPT_ERRNO="$errno"; else unset INTERRUPT_ERRNO; fi
    sweep --opens repository waiting discarded swept
    alone=false
    sweep --backend --opens repository source_at_9 discarded_with_dataset swept_with_dataset
    $alone || die "no point left node 8 alone above the breadcrumb"
    sweep --backend --opens repository source_at_9 discarded_without_dataset swept
done

rm -rf "$scratch"
destroy "$dataset"
echo PASS
exit
}
