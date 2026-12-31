#!/usr/bin/env bash
{

# Regression test: discard (design.md §8.16; acceptance-scenarios.md).
# sweep-discard.sh interrupts it at every point.
#
# 1. On a mirror at rate 1h, its head 12, with nodes up to 34 waiting (38):
#    after=12, the head itself; after=20, above it and not present; after=9,
#    below it and pruned. The nodes left are those at or below; the head is
#    the highest of them, or as it was if that is lower; the breadcrumb's A
#    is unchanged and its tag new. The next session brings the source's
#    nodes above, and the mirror is whole.
# 2. On the mirror, with nothing above after (38b): says so, changes
#    nothing, exits 0.
# 3. On the mirror: with a dataset, refused (40a); with no breadcrumb, none
#    is written; a node above after whose id cannot be read is dropped; what
#    would be kept that cannot be carried on from is refused, changing
#    nothing: an id that cannot be read, or a node missing, on the Fenwick
#    path of the newest kept, the breadcrumb's head absent, and node 0
#    absent.
# 4. A source whose dataset has been put back to node 4, with 7 and with 9
#    the newest (39): snapshot refuses, changing nothing; after=4, with the dataset and without; then snapshot
#    takes a new node 5, and node and backend snapshots agree.
# 5. A source whose dataset was not put back. Without the dataset (39a): the
#    dataset is untouched; each later snapshot is a new one, and those of
#    the dropped nodes stay. With it (39d): the dropped nodes' snapshots are
#    destroyed, and no other.
# 6. An unfinished node L + 1 dropped by after=L (39c), and the snapshot of a
#    run interrupted before its commit (42), each with the dataset and
#    without: the next snapshot under that number is a new one. With the
#    dataset, that snapshot is destroyed.
# 7. With a dataset that does not hold the snapshot of the newest node kept
#    (40): one put back to before it, another, and one that does not exist;
#    and with an id above after that cannot be read: refused, changing
#    nothing.
# 8. Killed, and failing, at the destroy of the one node to drop, which is
#    then alone above the head (39b): snapshot refuses it, naming discard;
#    the failure says to run it again; run again, it finishes.
#
# Shown to fail against scratch builds: with the head
# always the newest node kept, section 1 ("38: after=20: the head is 16, not
# 12"); with the breadcrumb written only when its head moves, section 1 ("38:
# after=12: the breadcrumb's tag is the old one"); without step 4, section 6
# ("42: with the dataset: the dataset holds 0 4 6 7 8 10 , not 0 4 6 7 8");
# with snapshot not asking for the newest node's snapshot, section 4 ("39:
# from 7, with the dataset: snapshot ran before the discard").

set -eo pipefail

warn() { printf "%s\n" "$*" >&2; }
die()  { warn "$@"; exit 1; }

[[ -n "$DIFFMONGER_CMD" && -x "$DIFFMONGER_CMD" && -n "$DIFFMONGER_DATASET" ]] \
    || die "DIFFMONGER_CMD=path DIFFMONGER_DATASET=dataset $0"

D="$DIFFMONGER_CMD"
dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset"
other="$DIFFMONGER_DATASET/diffmonger-temporary-other"
scratch="$( mktemp -d "$PWD/$USER-diffmonger.XXXXXXXXXXXX" )"
S="$scratch/source" M="$scratch/mirror" X="$scratch/copy"
here="$( cd "$( dirname "${BASH_SOURCE[0]}" )/.." && pwd )"
export FAULT_FILE="$scratch/fault"
zfs_cmd=( zfs-cmd="$here/fault-cmd" =zfs )

diffmonger() {
    printf ': diffmonger %s\n' "$*" >&2
    "$D" "$@" || die "$label: cmd failed: diffmonger $*"
}
destroy() { zfs list -H -o name "$1" > /dev/null 2>&1 && zfs destroy -R "$1" || :; }
nodes()   { ls "$1/snapshots" | sort -n | tr '\n' ' '; }
alive()   { "$D" util/alive-after node="$1" | sort -n | tr '\n' ' '; }
# The numbers of $2… at or below $1.
upto()    { local n="$1" k; shift; for k in "$@"; do (( k > n )) || printf '%s ' "$k"; done; }
digest()  { ( cd "$1" && find . -type f -exec md5sum {} + | sort ); }
head_of() { echo $(( $( od -An -tu8 -N8 "$1/breadcrumb/cur" | tr -d ' ' ) - 1 )); }
a_of()    { od -An -tx1 -j8 -N8 "$1/breadcrumb/cur"; }
tag_of()  { od -An -tx1 -j16 -N16 "$1/breadcrumb/cur"; }
# name<TAB>guid of each snapshot of the dataset, and the nodes of those with
# a derived name.
snaps()   { zfs list -H -p -t snapshot -o name,guid "$dataset"; }
backend() { snaps | sed -nE 's/.*@diffmonger-([0-9]+)-[0-9a-f]{32}\t.*/\1/p' | sort -n | tr '\n' ' '; }
# The name of node $1's snapshot, by its id in the source.
snap_of() { "$D" list-nodes R="$S" | awk -v n="$1" '$1 == n { print $3 }'; }
snapshot() { diffmonger snapshot R="$S" dataset="$dataset"; }
whole()   { diffmonger verify R="$1" > /dev/null; }
# discard; its status in rc, standard error in err.
discard() {
    printf ': diffmonger discard %s\n' "$*" >&2
    rc=0
    err="$( "$D" discard "$@" 2>&1 > /dev/null )" || rc=$?
}
discards() { discard "$@"; (( rc == 0 )) || die "$label: exited $rc: $err"; }
# refused <message> <repository> <discard's other parameters…>
refused() {
    local message="$1" repository="$2" before before_snaps; shift 2
    before="$( digest "$repository" )" before_snaps="$( snaps )"
    discard R="$repository" "$@"
    (( rc == 1 )) || die "$label: exited $rc, not 1: $err"
    [[ "$err" == *"$message"* && "$err" == *"Nothing was changed"* ]] || die "$label: says: $err"
    [[ "$( digest "$repository" )" = "$before" && "$( snaps )" = "$before_snaps" ]] \
        || die "$label: something changed"
}
fresh_copy() { rm -rf "$X"; cp -a "$M" "$X"; }

# A source and its dataset, made afresh, holding nodes up to $1.
source_to() {
    destroy "$dataset"
    rm -rf "$S"
    zfs create -u "$dataset"
    diffmonger init R="$S" encryption=false
    while [[ ! -d "$S/snapshots/$1" ]]; do snapshot; done
}
# The source holds exactly $1, and the dataset their backend snapshots.
agree() {
    [[ "$( nodes "$S" )" = "$1" ]] || die "$label: holds $( nodes "$S" ), not $1"
    [[ "$( backend )" = "$1" ]] || die "$label: the dataset holds $( backend ), not $1"
    whole "$S"
}
# Takes a snapshot, which must be node $1 and new: its GUID not in $2.
takes_new() {
    snapshot
    [[ "$( ls "$S/snapshots" | sort -n | tail -n1 )" = "$1" ]] \
        || die "$label: the snapshot after it left $( nodes "$S" ), not $1 the newest"
    local guid; guid="$( zfs get -H -p -o value guid "$dataset@$( snap_of "$1" )" )"
    ! grep -q "	$guid\$" <<< "$2" || die "$label: node $1 is an old snapshot, adopted"
}

# --------------------------
# 1. A mirror.
# --------------------------
label=setup
source_to 12
diffmonger init-mirror R="$M" min-duration-between-snapshots=1h
diffmonger send R="$S" cmd="$D" =receive =R="$M" 2> /dev/null
while [[ ! -d "$S/snapshots/34" ]]; do snapshot; done
diffmonger send R="$S" cmd="$D" =receive =R="$M" 2> /dev/null
held="0 4 8 10 11 12 16 24 28 30 32 33 34 "
[[ "$( nodes "$M" )" = "$held" && "$( head_of "$M" )" = 12 ]] \
    || die "setup: the mirror holds $( nodes "$M" ), its head $( head_of "$M" )"

for spec in "12 12" "20 12" "9 8"; do
    after="${spec% *}" head="${spec#* }" label="38: after=${spec% *}"
    fresh_copy
    discards R="$X" after="$after"
    # shellcheck disable=SC2086
    [[ "$( nodes "$X" )" = "$( upto "$after" $held )" ]] || die "$label: holds $( nodes "$X" )"
    [[ "$( head_of "$X" )" = "$head" ]] || die "$label: the head is $( head_of "$X" ), not $head"
    [[ "$( a_of "$X" )" = "$( a_of "$M" )" ]] || die "$label: the breadcrumb's A changed"
    [[ "$( tag_of "$X" )" != "$( tag_of "$M" )" ]] || die "$label: the breadcrumb's tag is the old one"
    whole "$X"
    diffmonger send R="$S" cmd="$D" =receive =R="$X" 2> /dev/null
    [[ "$( ls "$X/snapshots" | sort -n | tail -n1 )" = 34 ]] \
        || die "$label: after a session, holds $( nodes "$X" )"
    for k in $( nodes "$S" ); do
        diff -r "$S/snapshots/$k" "$X/snapshots/$k" || die "$label: after a session, node $k"
    done
    whole "$X"
done

# --------------------------
# 2. Nothing above after.
# --------------------------
label=38b
fresh_copy
before="$( digest "$X" )"
for after in 34 1000; do
    discards R="$X" after=$after
    [[ "$err" == *"no node above $after is present; nothing was changed"* ]] || die "$label: says: $err"
    [[ "$( digest "$X" )" = "$before" ]] || die "$label: the mirror changed"
done

# --------------------------
# 3. A mirror's refusals, and what is no obstacle.
# --------------------------
label=40a
refused "a mirror has no dataset" "$X" after=12 dataset="$dataset"

label="no breadcrumb"
rm "$X/breadcrumb/cur"
discards R="$X" after=20
[[ ! -e "$X/breadcrumb/cur" ]] || die "$label: one was written"
[[ "$( nodes "$X" )" = "0 4 8 10 11 12 16 " ]] || die "$label: holds $( nodes "$X" )"

label="an unreadable id above after"
fresh_copy
echo damaged > "$X/snapshots/24/id"
discards R="$X" after=16
[[ "$( nodes "$X" )" = "0 4 8 10 11 12 16 " ]] || die "$label: holds $( nodes "$X" )"

label="an unreadable id on the path"
fresh_copy
echo damaged > "$X/snapshots/16/id"
refused "the id of node 16, on its Fenwick path, cannot be read" "$X" after=24
discards R="$X" after=15
whole "$X"

label="a node missing from the path"
fresh_copy
rm -r "$X/snapshots/16"
refused "its Fenwick path lacks 16" "$X" after=24

label="the head absent"
fresh_copy
rm -r "$X/snapshots/12"
refused "The breadcrumb names node 12, which is not present" "$X" after=11

label="node 0 absent"
fresh_copy
rm -r "$X/snapshots/0"
refused "No node at or below 2 is present" "$X" after=2

# --------------------------
# 4. A source whose dataset has been put back.
# --------------------------
for newest in 7 9; do
    for given in with without; do
        label="39: from $newest, $given the dataset"
        source_to $newest
        old="$( snaps )"
        zfs rollback -r "$dataset@$( snap_of 4 )"
        before="$( digest "$S" )" before_snaps="$( snaps )"
        ! err="$( "$D" snapshot R="$S" dataset="$dataset" 2>&1 )" \
            || die "$label: snapshot ran before the discard"
        [[ "$err" == *"does not hold the backend snapshot of node $newest "* \
               && "$err" == *"discard drops the nodes above"* ]] || die "$label: snapshot says: $err"
        [[ "$( digest "$S" )" = "$before" && "$( snaps )" = "$before_snaps" ]] \
            || die "$label: a refused snapshot changed something"
        arguments=( R="$S" after=4 )
        [[ $given = without ]] || arguments+=( dataset="$dataset" )
        discards "${arguments[@]}"
        # shellcheck disable=SC2046
        kept="$( upto 4 $( alive $newest ) )"
        [[ "$( nodes "$S" )" = "$kept" && "$( head_of "$S" )" = 4 ]] \
            || die "$label: holds $( nodes "$S" ), not $kept"
        takes_new 5 "$old"
        # A node that was dead at the old head is not brought back.
        [[ "$( nodes "$S" )" = "${kept}5 " ]] || die "$label: then holds $( nodes "$S" )"
        whole "$S"
    done
done

# --------------------------
# 5. A source whose dataset was not put back.
# --------------------------
label=39a
source_to 9
old="$( snaps )"
discards R="$S" after=4
[[ "$( snaps )" = "$old" ]] || die "$label: the dataset changed"
for n in 5 6 7 8 9; do takes_new $n "$old"; done
[[ "$( nodes "$S" )" = "$( alive 9 )" ]] || die "$label: holds $( nodes "$S" )"
for n in 6 7 8 9; do
    left="$( grep "@diffmonger-$n-" <<< "$old" )"
    grep -qxF -- "$left" <<< "$( snaps )" || die "$label: the dropped node $n's snapshot is gone"
done
whole "$S"

label=39d
source_to 9
zfs snapshot "$dataset@not-diffmonger"
old="$( snaps )"
discards R="$S" after=4 dataset="$dataset"
[[ "$( snaps )" = "$( grep -E '@(diffmonger-[0-4]-|not-diffmonger)' <<< "$old" )" ]] \
    || die "$label: the dataset holds $( snaps ), from $old"
agree "$( nodes "$S" )"
takes_new 5 "$old"
agree "$( nodes "$S" )"

# --------------------------
# 6. What an interrupted snapshot left.
# --------------------------
# interrupted_at <verb>: a snapshot killed at its first zfs command of verb.
interrupted_at() {
    echo "$1:kill" > "$FAULT_FILE"
    ! "$D" snapshot R="$S" dataset="$dataset" "${zfs_cmd[@]}" 2> /dev/null \
        || die "$label: the snapshot was not killed"
}
for given in with without; do
    arguments=( R="$S" )
    [[ $given = without ]] || arguments+=( dataset="$dataset" )

    label="39c: $given the dataset"
    source_to 7
    interrupted_at destroy
    [[ -d "$S/snapshots/8" && "$( head_of "$S" )" = 7 ]] || die "$label: setup"
    old="$( snaps )"
    discards "${arguments[@]}" after=7
    [[ ! -e "$S/snapshots/8" ]] || die "$label: node 8 was kept"
    [[ $given = with ]] || [[ "$( snaps )" = "$old" ]] || die "$label: the dataset changed"
    [[ $given = without ]] || agree "$( nodes "$S" )"
    takes_new 8 "$old"
    [[ "$( nodes "$S" )" = "$( alive 8 )" ]] || die "$label: then holds $( nodes "$S" )"

    label="42: $given the dataset"
    source_to 9
    interrupted_at send
    old="$( snaps )"
    grep -q '@diffmonger-10-' <<< "$old" || die "$label: setup: the dataset holds $old"
    discards "${arguments[@]}" after=8
    [[ $given = with ]] || [[ "$( snaps )" = "$old" ]] || die "$label: the dataset changed"
    [[ $given = without ]] || agree "$( nodes "$S" )"
    takes_new 9 "$old"
    takes_new 10 "$old"
done

# --------------------------
# 7. A dataset that cannot be the source's, and an id that names no snapshot.
# --------------------------
label="40: put back too far"
source_to 9
cp -a "$S" "$scratch/kept"
zfs rollback -r "$dataset@$( snap_of 4 )"
refused "does not hold the backend snapshot of node 8" "$S" after=8 dataset="$dataset"
label="40: another dataset"
destroy "$other"
zfs create -u "$other"
refused "does not hold the backend snapshot of node 4" "$S" after=4 dataset="$other"
label="40: no such dataset"
destroy "$other"
refused "does not hold the backend snapshot of node 4" "$S" after=4 dataset="$other"
label="an unreadable id above after, with a dataset"
echo damaged > "$S/snapshots/9/id"
refused "The id of node 9, to be dropped, cannot be read" "$S" after=4 dataset="$dataset"
discards R="$S" after=4
agree "$( nodes "$S" )"

# --------------------------
# 8. Interrupted with one node left.
# --------------------------
for how in kill fail; do
    label="39b: $how"
    source_to 9
    old="$( snaps )"
    echo "destroy:$how" > "$FAULT_FILE"
    discard R="$S" after=8 dataset="$dataset" "${zfs_cmd[@]}"
    (( rc != 0 )) || die "$label: exited 0"
    [[ -d "$S/snapshots/9" && "$( head_of "$S" )" = 8 ]] \
        || die "$label: holds $( nodes "$S" ), its head $( head_of "$S" )"
    [[ $how = kill || "$err" == *"running it again finishes"* ]] || die "$label: says: $err"
    ! err="$( "$D" snapshot R="$S" dataset="$dataset" 2>&1 )" || die "$label: snapshot accepted node 9"
    [[ "$err" == *"nodes waiting above the breadcrumb: 9"*"If a discard was interrupted, run it again"* ]] \
        || die "$label: snapshot says: $err"
    [[ "$( snaps )" = "$old" ]] || die "$label: the dataset changed"
    discards R="$S" after=8 dataset="$dataset"
    agree "$( nodes "$S" )"
    takes_new 9 "$old"
done

rm -rf "$scratch"
destroy "$dataset"
echo PASS
exit
}
