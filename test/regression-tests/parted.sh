#!/usr/bin/env bash
{

# Regression test: repositories that have parted (design.md §3.2,
# {concept:id-chain}; §9.2 step 4; §17; acceptance-scenarios.md 35 to 37, 41
# and 45).
#
# 1. (35) Mirrors A at 9 and B at 5; the source is lost and carried on from
#    a copy of B (design.md §17.1), with a push to A after every snapshot.
#    While the source is at 5 to 23, each push fails, saying why, and A
#    ingests nothing; from 24 each succeeds. Every node A holds restores:
#    each is restored when A is seen to have it, and all of them at the end.
#    Once A has trusted its newest node, what it holds above 9 is the
#    source's; its node 8 is still the lost source's, and restores.
# 2. (35a) With discard after=5 on A, with the source at 5, 9 and 15: A's
#    next session succeeds and brings every node the source holds above the
#    highest A kept.
# 3. (35b) With send from A into the copy of B before its mirror-config is
#    deleted: the copy is level with A, and every later push to A succeeds.
# 4. (36) An encrypted source whose newest node is the mirror's greatest,
#    but another version of it: refused; the key slot added since is taken;
#    nothing is ingested; pruning runs, and trusts the node that waited.
#    A sender that has no node, and one that is merely behind, are refused
#    too; a level one is not.
# 5. (37) A copy of a repository in which node 8 has been replaced by
#    another version of itself: verify fails, naming node 10, made from it;
#    restore and export-repository of a node above it fail, sending nothing
#    and starting nothing; and discard refuses to keep such a node as its
#    newest, changing nothing. Node 8 itself, whose parent is the same,
#    restores. A repository made by export and snapshot-import passes verify.
# 6. (41) snapshot killed between its commit rename and the fsync; then send.
#    Before it starts anything, send syncs snapshots/ and the repository, the
#    mirror takes the node, and the next snapshot carries on from it. (What
#    a power loss then leaves is the interruption audit's:
#    design/audits/interruption-safety/reading-commands.md.) If either sync
#    fails, so does send, having started nothing. As root, through a
#    read-only bind mount: send works, and so it does when the filesystem
#    refuses the sync with EINVAL, as one that is never written does; where
#    the filesystem can be written, that is a failure.
# 7. (45) The ZFS snapshot of the newest node, 8, destroyed at the source, with
#    a mirror level: snapshot refuses, changing nothing, until discard after=7
#    with the dataset; then it takes a new 8. The mirror refuses the source at
#    8 and at 9 and is unchanged, until discard after=7 there; then it takes
#    the new 8 and 9.
#
# Shown to fail against scratch builds: with the sender's
# newest node not looked at, section 1 ("35: was not refused"); with only its
# number looked at, section 1 ("35, the source at 9: was not refused"); with a
# node ingested whichever version of its parent it was made from, section 1
# ("35, the source at 10: was not refused"); with the sender's newest node
# looked at before its key entries, section 4 ("36: the sender's key entries
# were not taken"); and with the check that a node belongs with its parent
# taken out of verify, restore, export-repository and discard in turn, section
# 5 ("37: verify exited 0, not 1"; restore failing in the backend instead; the
# export starting; "37: discard exited 0, not 1").
# Section 6: with no sync, and with the child started before the syncs ("41,
# sync 1 failing: exited 1: 1 fork"); with EINVAL always a failure ("41,
# read-only: failed: send: fsync …: Invalid argument"); with it never one
# ("41, EINVAL where it can be written: exited 0"). send has also been run
# from repositories in squashfs and erofs images, which refuse the fsync.
# Section 7 has no broken build of its own: its refusals are those of section 1
# and of discard.sh 4.

set -eo pipefail

warn() { printf "%s\n" "$*" >&2; }
die()  { warn "$@"; exit 1; }

[[ -n "$DIFFMONGER_CMD" && -x "$DIFFMONGER_CMD" && -n "$DIFFMONGER_DATASET" ]] \
    || die "DIFFMONGER_CMD=path DIFFMONGER_DATASET=dataset $0"

D="$DIFFMONGER_CMD"
here="$( cd "$( dirname "${BASH_SOURCE[0]}" )" && pwd )"
file_checksum="$here/../file-checksum"
dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset"
dataset2="$DIFFMONGER_DATASET/diffmonger-temporary-dataset2"
target="$DIFFMONGER_DATASET/diffmonger-temporary-dataset3"
scratch="$( mktemp -d "$PWD/$USER-diffmonger.XXXXXXXXXXXX" )"
S="$scratch/source" A="$scratch/A" B="$scratch/B" C="$scratch/copy"
rate=min-duration-between-snapshots=1h

diffmonger() {
    printf ': diffmonger %s\n' "$*" >&2
    "$D" "$@" || die "$label: cmd failed: diffmonger $*"
}
destroy() { zfs list -H -o name "$1" > /dev/null 2>&1 && zfs destroy -R "$1" || :; }
nodes()   { ls "$1/snapshots" | sort -n | tr '\n' ' '; }
newest()  { ls "$1/snapshots" | sort -n | tail -n1; }
alive()   { "$D" util/alive-after node="$1" | sort -n | tr '\n' ' '; }
above()   { local n="$1" k; shift; for k in "$@"; do (( k <= n )) || printf '%s ' "$k"; done; }
digest()  { ( cd "$1" && find . -type f -exec md5sum {} + | sort ); }
head_of() { echo $(( $( od -An -tu8 -N8 "$1/breadcrumb/cur" | tr -d ' ' ) - 1 )); }
same()    { cmp -s "$1/snapshots/$3/id" "$2/snapshots/$3/id" \
                && cmp -s "$1/snapshots/$3/blob" "$2/snapshots/$3/blob"; }
snapshots_to() {   # repository, dataset, node
    while [[ ! -d "$1/snapshots/$3" ]]; do diffmonger snapshot R="$1" dataset="$2"; done
}
session() {        # from, to; its status in rc, what it says in $scratch/out
    rc=0
    "$D" send R="$1" cmd="$D" =receive =R="$2" > "$scratch/out" 2>&1 || rc=$?
}
succeeded() { (( rc == 0 )) || die "$label: failed: $( cat "$scratch/out" )"; }
# The last session was refused, saying $1 and what to do.
refused() {
    (( rc != 0 )) || die "$label: was not refused: $( cat "$scratch/out" )"
    local text
    for text in "$1" "run discard on this mirror" "the source may have been compromised"; do
        grep -qF -- "$text" "$scratch/out" \
            || die "$label: does not say '$text': $( cat "$scratch/out" )"
    done
}
holds()    { [[ "$( nodes "$1" )" = "$2" ]] || die "$label: holds $( nodes "$1" ), not $2"; }
restores() {       # repository, nodes…: each restores into a new dataset
    local repository="$1" n; shift
    for n in "$@"; do
        destroy "$target"
        "$D" restore R="$repository" dataset="$target" node="$n" > "$scratch/restored" 2>&1 \
            || die "$label: node $n does not restore: $( cat "$scratch/restored" )"
    done
    destroy "$target"
}
# Carries on from repository $1, a copy of a mirror, in the new dataset $2
# (design.md §17.1 steps 4 to 6).
carry_on() {
    rm "$1/mirror-config"
    diffmonger trust-all-and-prune R="$1"
    destroy "$2"
    diffmonger restore R="$1" dataset="$2" node="$( newest "$1" )" > /dev/null 2>&1
}

# --------------------------
# 1. The source carried on from the mirror that was behind (35).
# --------------------------
label=setup
destroy "$dataset"; destroy "$dataset2"; destroy "$target"
zfs create -u "$dataset"
diffmonger init R="$S" encryption=false
diffmonger init-mirror R="$A" $rate
diffmonger init-mirror R="$B" $rate
for (( i = 0; i != 10; i++ )); do
    snapshots_to "$S" "$dataset" $i
    session "$S" "$A"; succeeded
    (( i > 5 )) || { session "$S" "$B"; succeeded; }
done
holds "$A" "0 1 2 3 4 5 6 7 8 9 "
holds "$B" "0 1 2 3 4 5 "
cp -a "$A" "$scratch/A-at-9"

label=35
cp -a "$B" "$C"
carry_on "$C" "$dataset2"
session "$C" "$A"
refused "this mirror's greatest node is 9, and the sender's newest is 5"
before="$( digest "$A" )" had="$( nodes "$A" )"
restores "$A" $had
for (( i = 6; i != 28; i++ )); do
    label="35, the source at $i"
    snapshots_to "$C" "$dataset2" $i
    [[ $i != @(9|12|15) ]] || cp -a "$C" "$scratch/source-at-$i"
    session "$C" "$A"
    if (( i < 24 )); then
        if (( i < 9 )); then
            refused "this mirror's greatest node is 9, and the sender's newest is $i"
        elif (( i == 9 )); then
            refused "this mirror's greatest node is 9, which is also the sender's newest, but another version of it"
        else
            refused "was made from another version of its Fenwick parent, node 8, than this mirror holds"
        fi
        [[ "$( digest "$A" )" = "$before" ]] || die "$label: A changed"
    else
        succeeded
        restores "$A" $( above "${had##* }" $( nodes "$A" ) )
    fi
done
label=35
holds "$A" "$had$( above 9 $( alive 24 ) )25 26 27 "
restores "$A" $( nodes "$A" )
diffmonger verify R="$A"
diffmonger trust-all-and-prune R="$A"
holds "$A" "$( alive 27 )"
for n in $( above 9 $( nodes "$A" ) ); do
    same "$A" "$C" $n || die "$label: node $n of A is not the source's"
done
! same "$A" "$C" 8 || die "$label: node 8 of A is not the lost source's"
restores "$A" $( nodes "$A" )

# --------------------------
# 2. discard on the mirror (35a).
# --------------------------
for i in 5 9 15; do
    label="35a, the source at $i"
    rm -rf "$A"; cp -a "$scratch/A-at-9" "$A"
    diffmonger discard R="$A" after=5
    holds "$A" "0 1 2 3 4 5 "
    if (( i == 5 )); then from="$B"; else from="$scratch/source-at-$i"; fi
    session "$from" "$A"; succeeded
    holds "$A" "0 1 2 3 4 5 $( above 5 $( nodes "$from" ) )"
    restores "$A" $( nodes "$A" )
    diffmonger verify R="$A"
done

# --------------------------
# 3. The copy brought up to date first (35b).
# --------------------------
label=35b
rm -rf "$A" "$C"; cp -a "$scratch/A-at-9" "$A"; cp -a "$B" "$C"
session "$A" "$C"; succeeded
for n in $( nodes "$A" ); do same "$A" "$C" $n || die "$label: node $n of the copy is not A's"; done
carry_on "$C" "$dataset2"
for (( i = 10; i != 18; i++ )); do
    label="35b, the source at $i"
    snapshots_to "$C" "$dataset2" $i
    session "$C" "$A"; succeeded
    same "$A" "$C" $i || die "$label: A does not hold it"
done
restores "$A" $( nodes "$A" )

# --------------------------
# 4. The sender's newest node (36).
# --------------------------
label=36 E="$scratch/encrypted" E2="$scratch/encrypted2" M="$scratch/encrypted-mirror"
pw="$scratch/pw"
printf secret > "$pw"
destroy "$dataset"; destroy "$dataset2"
zfs create -u "$dataset"
"$D" create-repository-key name=a opslimit=1 memlimit=8K new-passphrase-fd=file://"$pw" \
    | "$D" init R="$E"
snapshots_to "$E" "$dataset" 4
diffmonger init-mirror R="$M" $rate
session "$E" "$M"; succeeded
cp -a "$E" "$E2"
snapshots_to "$E" "$dataset" 5
session "$E" "$M"; succeeded
session "$E" "$M"; succeeded       # level
[[ "$( head_of "$M" )" = 4 ]] || die "$label: the mirror's head is $( head_of "$M" ), not 4"
diffmonger restore R="$E2" dataset="$dataset2" passphrase-fd=file://"$pw" node=4 > /dev/null 2>&1
snapshots_to "$E2" "$dataset2" 5
a="$( ls "$E2/keys" | grep -v public )"
"$D" create-keyslot from="$E2/keys/$a" passphrase-fd=file://"$pw" name=b opslimit=1 memlimit=8K \
     new-passphrase-fd=file://"$pw" | "$D" import-keyslot R="$E2" > /dev/null
before="$( digest "$M/snapshots" )"
# A, two hours ago: the budget is two numbers.
perl -e 'open F, "+<", $ARGV[0] or die; seek F, 8, 0; print F pack("q<", $ARGV[1])' \
     "$M/breadcrumb/cur" $(( $( date +%s%N ) - 7200000000000 ))
"$file_checksum" reseal "$M/breadcrumb/cur"
session "$E2" "$M"
refused "this mirror's greatest node is 5, which is also the sender's newest, but another version of it"
diff -r "$E2/keys" "$M/keys" || die "$label: the sender's key entries were not taken"
[[ "$( head_of "$M" )" = 5 ]] || die "$label: pruning did not run"
[[ "$( digest "$M/snapshots" | grep -v '/3/' )" = "$( grep -v '/3/' <<< "$before" )" ]] \
    || die "$label: the mirror's nodes changed"

label="36, no node" before="$( digest "$M" )"
rm -rf "$scratch/empty"; cp -a "$E" "$scratch/empty"; rm -r "$scratch"/empty/snapshots/*
rm "$scratch/empty/breadcrumb/cur"
session "$scratch/empty" "$M"
refused "this mirror's greatest node is 5, and the sender has none"
label="36, behind"
rm -rf "$scratch/behind"; cp -a "$E" "$scratch/behind"
diffmonger discard R="$scratch/behind" after=4
session "$scratch/behind" "$M"
refused "this mirror's greatest node is 5, and the sender's newest is 4"
[[ "$( digest "$M" )" = "$before" ]] || die "$label: the mirror changed"

# --------------------------
# 5. A repository of two versions mixed (37).
# --------------------------
label=37 X="$scratch/mixed"
cp -a "$scratch/source-at-12" "$X"
holds "$X" "$( alive 12 )"
diffmonger verify R="$X"
rm -r "$X/snapshots/8"; cp -a "$scratch/A-at-9/snapshots/8" "$X/snapshots/8"
before="$( digest "$X" )"
# fails <message> <command…>
fails() {
    local message="$1"; shift
    rc=0
    "$D" "$@" > "$scratch/out" 2>&1 || rc=$?
    (( rc == 1 )) || die "$label: $1 exited $rc, not 1: $( cat "$scratch/out" )"
    grep -qF -- "$message" "$scratch/out" || die "$label: $1 says: $( cat "$scratch/out" )"
    [[ "$( digest "$X" )" = "$before" ]] || die "$label: $1 changed the repository"
}
why="does not belong with its Fenwick parent, node 8"
fails "Node 10 cannot be restored: node 10 $why" verify R="$X"
destroy "$target"
for n in 10 11 12; do
    fails "nothing was sent to the backend: node $(( n == 11 ? 10 : n )) $why" \
          restore R="$X" dataset="$target" node=$n
    ! zfs list -H "$target" > /dev/null 2>&1 || die "$label: restore node=$n made the dataset"
    fails "nothing was started: node 10 $why" \
          export-repository R="$X" node=$n cmd=touch ="$scratch/started"
    [[ ! -e "$scratch/started" ]] || die "$label: export-repository node=$n started its command"
done
fails "node 10 $why" discard R="$X" after=11
grep -qF "nothing was changed" "$scratch/out" || die "$label: discard says: $( cat "$scratch/out" )"
restores "$X" 8
diffmonger discard R="$X" after=8
diffmonger verify R="$X"

label="37, an export" X="$scratch/exported"
diffmonger init R="$X" encryption=false
diffmonger export-repository R="$scratch/source-at-12" node=12 \
           cmd="$D" =snapshot-import =R="$X" =dataset="$target" > /dev/null
holds "$X" "$( nodes "$scratch/source-at-12" )"
diffmonger verify R="$X"

# --------------------------
# 6. send syncs before it sends (41).
# --------------------------
label=41 P="$scratch/place" M="$scratch/mirror"
S="$P/source"
. "$here/../interrupt.sh"
interrupt_build "$scratch"
mkdir "$P"
export INTERRUPT_UNDER="$P"
# counts <command…>: its changes under $P, one a line, in changes; its status
# in rc, what it says in $scratch/out.
counts() {
    rm -f "$INTERRUPT_REPORT"
    rc=0
    interrupted "$@" > "$scratch/out" 2>&1 || rc=$?
    changes="$( interrupt_changes "$INTERRUPT_REPORT" )"
}
destroy "$dataset"
zfs create -u "$dataset"
diffmonger init R="$S" encryption=false
diffmonger init-mirror R="$M" $rate
snapshots_to "$S" "$dataset" 4
session "$S" "$M"; succeeded
# Nodes 5 and 7 are each made from the node before them, in as many steps.
counts "$D" snapshot R="$S" dataset="$dataset"
succeeded
k="$( awk '/ rename .* -> source\/snapshots\/5$/ { print $1 }' <<< "$changes" )"
[[ -n "$k" ]] || die "$label: snapshot's commit is not in: $changes"
snapshots_to "$S" "$dataset" 6
export INTERRUPT_AT=$(( k + 1 ))
counts "$D" snapshot R="$S" dataset="$dataset"
unset INTERRUPT_AT
[[ "$( tail -n2 <<< "$changes" )" = "$k rename source/temporary-snapshot -> source/snapshots/7
$(( k + 1 )) fsync source/snapshots" ]] && (( rc == 137 )) \
    || die "$label: snapshot was not killed before its fsync: exited $rc: $changes"

synced="1 fsync source/snapshots
2 fsync source"
send=( "$D" send R="$S" cmd="$D" =receive =R="$M" )
for (( k = 1; k != 3; k++ )); do
    label="41, sync $k failing"
    export INTERRUPT_AT=$k INTERRUPT_ERRNO=EIO
    counts "${send[@]}"
    unset INTERRUPT_AT INTERRUPT_ERRNO
    (( rc == 1 )) && [[ "$changes" = "$( head -n$k <<< "$synced" )" ]] \
        || die "$label: exited $rc: $changes: $( cat "$scratch/out" )"
    [[ ! -e "$M/snapshots/7" ]] || die "$label: node 7 was sent"
done
label="41, EINVAL where it can be written"
export INTERRUPT_AT=1 INTERRUPT_ERRNO=EINVAL
counts "${send[@]}"
unset INTERRUPT_AT INTERRUPT_ERRNO
(( rc == 1 )) || die "$label: exited $rc: $( cat "$scratch/out" )"

label=41
counts "${send[@]}"
succeeded
[[ "$changes" = "$synced
3 fork " ]] || die "$label: send does otherwise than sync, then start its command: $changes"
same "$S" "$M" 7 || die "$label: the mirror does not hold node 7"
snapshots_to "$S" "$dataset" 8
session "$S" "$M"; succeeded

if (( $( id -u ) == 0 )); then
    label="41, read-only"
    mkdir "$scratch/ro"
    trap 'umount "$scratch/ro"' EXIT
    mount --bind "$P" "$scratch/ro"
    mount -o remount,bind,ro "$scratch/ro"
    export INTERRUPT_UNDER="$scratch/ro"
    for error in "" EINVAL; do
        rm -rf "$M"
        diffmonger init-mirror R="$M" $rate
        [[ -z "$error" ]] || export INTERRUPT_AT=1 INTERRUPT_ERRNO="$error"
        counts "$D" send R="$scratch/ro/source" cmd="$D" =receive =R="$M"
        unset INTERRUPT_AT INTERRUPT_ERRNO
        succeeded
        [[ "$( head -n2 <<< "$changes" )" = "$synced" ]] || die "$label: $error: $changes"
        holds "$M" "$( nodes "$S" )"
    done
    umount "$scratch/ro"
    trap - EXIT
else
    warn "$0: not root: send through a read-only mount is skipped"
fi

# --------------------------
# 7. The newest node's ZFS snapshot destroyed (45).
# --------------------------
label=45
unset INTERRUPT_UNDER
rm -rf "$S" "$M"
destroy "$dataset"
zfs create -u "$dataset"
diffmonger init R="$S" encryption=false
diffmonger init-mirror R="$M" $rate
snapshots_to "$S" "$dataset" 8
session "$S" "$M"; succeeded
name="$( "$D" list-nodes R="$S" | awk '$1 == 8 { print $3 }' )"
zfs destroy "$dataset@$name"
before="$( digest "$S" )"
rc=0; "$D" snapshot R="$S" dataset="$dataset" > "$scratch/out" 2>&1 || rc=$?
(( rc == 1 )) && [[ "$( digest "$S" )" = "$before" ]] \
    || die "$label: snapshot exited $rc, or changed something: $( cat "$scratch/out" )"
for text in "does not hold the backend snapshot of node 8 " "run it on each mirror too"; do
    grep -qF -- "$text" "$scratch/out" \
        || die "$label: snapshot does not say '$text': $( cat "$scratch/out" )"
done
diffmonger discard R="$S" after=7 dataset="$dataset"
snapshots_to "$S" "$dataset" 8
! same "$S" "$M" 8 || die "$label: node 8 is not a new one"
before="$( digest "$M" )"
session "$S" "$M"
refused "this mirror's greatest node is 8, which is also the sender's newest, but another version of it"
snapshots_to "$S" "$dataset" 9
session "$S" "$M"
refused "was made from another version of its Fenwick parent, node 8, than this mirror holds"
[[ "$( digest "$M" )" = "$before" ]] || die "$label: the mirror changed"
diffmonger discard R="$M" after=7
session "$S" "$M"; succeeded
for n in 8 9; do same "$S" "$M" $n || die "$label: the mirror does not hold the new node $n"; done
restores "$M" $( nodes "$M" )

destroy "$dataset"; destroy "$dataset2"; destroy "$target"
rm -rf "$scratch"
printf 'PASS\n' >&2
exit 0
}
