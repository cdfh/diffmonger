#!/usr/bin/env bash
{

# Regression test: snapshot (design.md §8.1).
#
# 1. Pruning destroys each pruned node's backend snapshot: after 24
#    snapshots the repository and the dataset both hold alive-after(23).
# 2. A failure before the commit deletes nothing (acceptance-scenarios.md,
#    scenario 19), and the next run adopts the backend snapshot it left
#    (scenario 15).
# 3. Killed after the commit, while finishing the node: the next snapshot
#    finishes it, then takes the next (scenario 12).
# 4. A destroy is refused when the name in id does not hold the node's
#    number, here an id copied from another node with its number patched:
#    nothing destroyed, and the node stays stored; catching up
#    then fails the same way and takes no snapshot (scenario 17).
# 5. snapshot refuses, changing nothing, a repository it did not leave
#    (step 1, invariants S1 and S3): nodes and no
#    breadcrumb; a node left over, dead at the breadcrumb; a breadcrumb
#    naming an absent node (scenario 14).
# 6. What an earlier breadcrumb's tag tells apart ({concept:breadcrumb-tag},
#    design.md §3.4), both looking, by the numbers, like what an interrupted
#    snapshot leaves (2 and 3): a backend snapshot under the next node's
#    number and another tag is left alone, and a new one taken; a node alone
#    above the breadcrumb, made under another tag, is refused.
#
# Shown to fail against builds whose pruning destroys no backend snapshot:
# section 1, the dataset held all 24 snapshots; and without the name check
# in ZfsDriver::remove_snapshot(): section 4, "snapshot accepted a forged
# id".

# Section 6 shown to fail: with nextNodeTag() giving the
# repository's uuid for every node, "6: the snapshot under another tag was
# adopted"; with check_can_carry_on() not comparing names, "snapshot did not
# refuse (waiting above the breadcrumb: 32)".

set -eo pipefail

warn() { printf "%s\n" "$*" >&2; }
die()  { warn "$@"; exit 1; }

[[ -n "$DIFFMONGER_CMD" && -x "$DIFFMONGER_CMD" && -n "$DIFFMONGER_DATASET" ]] \
    || die "DIFFMONGER_CMD=path DIFFMONGER_DATASET=dataset $0"

dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset"
scratch="$( mktemp -d "$USER-diffmonger.XXXXXXXXXXXX" )"
repository="$scratch/repository"
# Faults are injected through the driver's zfs-cmd (test/fault-cmd), so that
# sections 2 and 3 run on real ZFS as on the fake.
export FAULT_FILE="$scratch/fault"
zfs_cmd=( zfs-cmd="$( cd "$( dirname "${BASH_SOURCE[0]}" )/.." && pwd )/fault-cmd" =zfs )

diffmonger() {
    printf ': diffmonger %s\n' "$*" >&2
    "$DIFFMONGER_CMD" "$@" || die "cmd failed: diffmonger $*"
}
snapshot() { diffmonger snapshot R="$repository" dataset="$dataset" "${zfs_cmd[@]}"; }

# Node numbers, one line, in increasing order: in snapshots/, and of the
# repository's backend snapshots.
nodes()    { ls "$repository/snapshots" | sort -n | tr '\n' ' '; }
backend()  { zfs list -H -t snapshot -o name "$dataset" \
                 | sed -nE 's/.*@diffmonger-([0-9]+)-.*/\1/p' | sort -n | tr '\n' ' '; }
alive()    { "$DIFFMONGER_CMD" util/alive-after node="$1" | sort -n | tr '\n' ' '; }
untrusted_begin() {
    perl -e 'local $/; print unpack("Q<", <STDIN>), "\n"' < "$repository/breadcrumb/cur"
}
fingerprint() { ( cd "$repository" && find . \( -type d -printf '%p/\n' -o -printf '%p %s\n' \) | sort ); }

# snapshot must fail, saying $1, and change nothing in the repository.
refuses() {
    local before; before="$( fingerprint )"
    ! "$DIFFMONGER_CMD" snapshot R="$repository" dataset="$dataset" "${zfs_cmd[@]}" 2> "$scratch/err" \
        || die "snapshot did not refuse ($1)"
    grep -q "$1" "$scratch/err" || die "snapshot refused, but not with '$1': $( cat "$scratch/err" )"
    [[ "$before" = "$( fingerprint )" ]] || die "snapshot changed a repository it refused"
}

zfs get guid "$dataset" >/dev/null 2>/dev/null && zfs destroy -R "$dataset" || :
zfs create -u "$dataset"
diffmonger init R="$repository" encryption=false

# 1. Pruning destroys backend snapshots.
for (( i = 0; i != 24; i++ )); do snapshot; done
[[ "$( nodes )" = "$( alive 23 )" ]] || die "1: nodes $( nodes ), not $( alive 23 )"
[[ "$( backend )" = "$( alive 23 )" ]] || die "1: backend holds $( backend ), not $( alive 23 )"

# 2. Node 24 would prune 21 and 22; its send fails, before the commit. The
#    next snapshot adopts the backend snapshot left for 24, then takes 25
#    (design.md §8.1 steps 6 and 10).
before="$( fingerprint | grep -v temporary-snapshot )"
echo send:fail > "$FAULT_FILE"
! "$DIFFMONGER_CMD" snapshot R="$repository" dataset="$dataset" "${zfs_cmd[@]}" || die "2: snapshot succeeded"
[[ "$before" = "$( fingerprint | grep -v temporary-snapshot )" ]] \
    || die "2: a failure before the commit changed the repository"
snapshot
[[ "$( nodes )" = "$( alive 25 )" ]] || die "2: nodes $( nodes ), not $( alive 25 )"
[[ "$( backend )" = "$( alive 25 )" ]] || die "2: backend holds $( backend ), not $( alive 25 )"

# Takes snapshots until the next node, n, prunes something.
next_pruning() {
    n=$(( $( untrusted_begin ) ))
    while [[ -z "$( "$DIFFMONGER_CMD" util/prune node="$n" )" ]]; do snapshot; n=$(( n + 1 )); done
}

# 3. Killed at node n's first destroy, after its commit.
next_pruning
echo destroy:kill > "$FAULT_FILE"
! "$DIFFMONGER_CMD" snapshot R="$repository" dataset="$dataset" "${zfs_cmd[@]}" || die "3: snapshot not killed"
[[ -d "$repository/snapshots/$n" && "$( untrusted_begin )" = "$n" ]] \
    || die "3: expected node $n stored and the breadcrumb at $(( n - 1 ))"
snapshot
[[ "$( untrusted_begin )" = "$(( n + 2 ))" ]] || die "3: breadcrumb not at $(( n + 1 ))"
[[ "$( nodes )" = "$( alive $(( n + 1 )) )" ]] || die "3: nodes $( nodes ), not $( alive $(( n + 1 )) )"
[[ "$( backend )" = "$( nodes )" ]] || die "3: backend holds $( backend ), not $( nodes )"

# 4. Node k, which n will prune, gets the id of node n - 1 with its number
#    patched to k. Without the name check, the GUID check would pass and
#    n - 1's snapshot would be destroyed.
next_pruning
k="$( "$DIFFMONGER_CMD" util/prune node="$n" | head -n1 )"
cp "$repository/snapshots/$k/id" "$scratch/real-id"
{ perl -e 'print pack("Q<", $ARGV[0])' "$k"; tail -c +9 "$repository/snapshots/$(( n - 1 ))/id"; } \
    > "$repository/snapshots/$k/id"
# Its checksum recomputed (design.md §3), so that the name check is reached.
"$( cd "$( dirname "${BASH_SOURCE[0]}" )/.." && pwd )/file-checksum" reseal "$repository/snapshots/$k/id"
held="$( backend )"
refused="$( ! "$DIFFMONGER_CMD" snapshot R="$repository" dataset="$dataset" "${zfs_cmd[@]}" 2>&1 )" \
    || die "4: snapshot accepted a forged id"
grep -q "not a name of node $k's snapshot" <<< "$refused" || die "4: wrong failure: $refused"
[[ -d "$repository/snapshots/$k" && -d "$repository/snapshots/$n" ]] || die "4: $k or $n gone"
[[ "$( backend )" = "${held}$n " ]] || die "4: backend holds $( backend ), not ${held}$n"
# Catching up fails the same way, so no snapshot is taken (scenario 17).
refuses "not a name of node $k's snapshot"
[[ "$( backend )" = "${held}$n " ]] || die "4: a snapshot was taken"
# With the real id back, the next snapshot finishes n and takes n + 1.
mv "$scratch/real-id" "$repository/snapshots/$k/id"
snapshot
[[ "$( nodes )" = "$( alive $(( n + 1 )) )" ]] || die "4: nodes $( nodes ), not $( alive $(( n + 1 )) )"
[[ "$( backend )" = "$( nodes )" ]] || die "4: backend holds $( backend ), not $( nodes )"

# 5. Repositories snapshot did not leave.
L=$(( $( untrusted_begin ) - 1 ))
mv "$repository/breadcrumb/cur" "$scratch/cur"
refuses "nodes and no breadcrumb"
mv "$scratch/cur" "$repository/breadcrumb/cur"
dead="$( comm -23 <( seq 0 "$L" | sort ) <( "$DIFFMONGER_CMD" util/alive-after node="$L" | sort ) \
           | sort -n | tail -n1 )"
cp -r "$repository/snapshots/$L" "$repository/snapshots/$dead"
refuses "left over, dead at the breadcrumb: $dead"
rm -r "$repository/snapshots/$dead"
mv "$repository/snapshots/$L" "$scratch/head"
refuses "which is not present"
mv "$scratch/head" "$repository/snapshots/$L"
snapshot

# 6. Another tag: here the repository's uuid, which is node 0's alone.
n="$( untrusted_begin )"
other="$dataset@diffmonger-$n-$( od -An -tx1 -N16 "$repository/repository-uuid" | tr -d ' \n' )"
zfs snapshot "$other"
snapshot
# Adopted, it would have been followed by n + 1 (step 10).
[[ "$( untrusted_begin )" = "$(( n + 1 ))" ]] || die "6: the snapshot under another tag was adopted"
zfs get -H -p -o value guid "$other" > /dev/null || die "6: the snapshot under another tag is gone"
zfs destroy "$other"
[[ "$( backend )" = "$( nodes )" ]] || die "6: backend holds $( backend ), not $( nodes )"
# Node n alone above the breadcrumb, whose tag is not the one n was made
# under: the old breadcrumb put back with its tag (bytes 16 to 31) changed.
n=$(( n + 1 ))
cur="$repository/breadcrumb/cur"
cp "$cur" "$scratch/cur"
snapshot
{ head -c 16 "$scratch/cur"; head -c 16 /dev/zero; tail -c 16 "$scratch/cur"; } > "$cur"
"$( cd "$( dirname "${BASH_SOURCE[0]}" )/.." && pwd )/file-checksum" reseal "$cur"
refuses "waiting above the breadcrumb: $n"
[[ "$( backend )" = "$( nodes )" ]] || die "6: a refused snapshot changed the dataset"
# With the tag it was made under, n is an unfinished node, and is finished.
cp "$scratch/cur" "$cur"
snapshot
[[ "$( untrusted_begin )" = "$(( n + 2 ))" ]] || die "6: node $n was not finished"
[[ "$( nodes )" = "$( alive $(( n + 1 )) )" ]] || die "6: nodes $( nodes ), not $( alive $(( n + 1 )) )"
[[ "$( backend )" = "$( nodes )" ]] || die "6: backend holds $( backend ), not $( nodes )"

rm -rf "$scratch"
zfs destroy -R "$dataset"
echo PASS
}
