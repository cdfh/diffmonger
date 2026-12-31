#!/usr/bin/env bash
{

# Checks on real ZFS of what the other tests take from the fake, and of what
# the fake does not model (encryption, clones, bookmarks). Refuses to run
# against the fake (built as fake-zfs/zfs). test/run-all.sh runs it unless
# given --fake.
#
# 1. Asking about a snapshot (design.md §4.11), of zfs itself: zfs get of
#    the guid of a snapshot that does not exist fails; zfs list -t snapshot
#    -d 1 of a dataset lists its own snapshots and none of a child's; it
#    fails for a dataset that does not exist, which the parent's listing
#    one level deep then tells apart (the child that exists listed, the
#    absent one not).
# 2. restore's rollback (design.md §8.4), on an unencrypted repository:
#    a dataset restored to 3, holding a later snapshot of the user's own
#    and a bookmark of it, restored to 2 (whose path it holds) is rolled
#    back: it holds 0 and 2 only, and no bookmark. With a clone of a later
#    snapshot, the rollback fails and destroys nothing: the dataset's
#    snapshots and the clone remain.
# 3. raw (design.md §4.13) on a ZFS-encrypted dataset, with raw=true and
#    encryption=false:
#    a. 6 snapshots; the newest node restored into a new dataset with no
#       key loaded: received encrypted, locked (keystatus unavailable), its
#       snapshots' GUIDs the source's.
#    b. An older node restored onto it (a rollback), then the newest again
#       (a receive with -F onto a raw-received dataset): it holds each
#       node's Fenwick path.
#    c. The newest node restored onto an existing encrypted dataset that
#       holds no snapshot (a full raw receive with -F): ZFS is expected to
#       refuse; restore fails and the dataset gains no snapshot. Its
#       message is printed, marked "MESSAGE TO CONFIRM", to be read.
#    e. export-repository raw into raw: the new repository holds the same
#       nodes; its newest restores, locked, with the source's GUIDs.
#    f. A case study of an export from a raw repository into a non-raw
#       one (design.md §4.13, §8.5 step 4; README.md "After an attack").
#       Without after-initial-receive the export fails: import's dataset,
#       received raw, is locked, and the non-raw send of node 0 needs its
#       key. With after-initial-receive=zfs =load-key =-L =file://<key>
#       =<dataset>, it succeeds: the new repository holds the same nodes
#       (the key, loaded once, serving every later node's send); import's
#       dataset has its key loaded; the newest node restores, unencrypted,
#       with the source's GUIDs.
#    (e and f come before d, so that every node exported was sent under
#    one key.)
#    d. The newest node restored into a new dataset; zfs change-key on the
#       source, a snapshot, and the new node restored onto that dataset
#       (OpenZFS issue #12614: the replica's master key overwritten): the
#       replica's key then loads with the new passphrase, and not with the
#       old.
#
# Run as root, or as a user granted $permissions (below) on
# DIFFMONGER_DATASET, which an ordinary user's log names at its start:
# zfs allow -u <user> <permissions> <dataset>, run as root. (canmount is
# needed by section 2's clone alone: every dataset is created or received
# with -u.)

set -eo pipefail

permissions=create,destroy,mount,snapshot,send,receive,rollback,clone,bookmark,hold,load-key,change-key,encryption,keyformat,keylocation,canmount

warn() { printf "%s\n" "$*" >&2; }
die()  { warn "$@"; exit 1; }

[[ -n "$DIFFMONGER_CMD" && -x "$DIFFMONGER_CMD" && -n "$DIFFMONGER_DATASET" ]] \
    || die "DIFFMONGER_CMD=path DIFFMONGER_DATASET=dataset $0"
case "$( command -v zfs )" in
    */fake-zfs/zfs) die "$0 checks real ZFS: the zfs on PATH is the fake" ;;
    "") die "$0: no zfs on PATH" ;;
esac

(( EUID == 0 )) || warn "As $USER, this needs zfs allow on $DIFFMONGER_DATASET for $permissions"

D="$( realpath "$DIFFMONGER_CMD" )"
base="$DIFFMONGER_DATASET/diffmonger-temporary-behaviour"
scratch="$( mktemp -d "$PWD/$USER-diffmonger.XXXXXXXXXXXX" )"

diffmonger() {
    printf ': diffmonger %s\n' "$*" >&2
    "$D" "$@" || die "cmd failed: diffmonger $*"
}
destroy() { zfs list -H -o name "$1" > /dev/null 2>&1 && zfs destroy -R "$1" || :; }
exists()  { zfs list -H -o name "$1" > /dev/null 2>&1; }
# The node numbers of a dataset's diffmonger snapshots, in increasing order.
snapshots_of() {
    zfs list -H -t snapshot -o name "$1" | sed -nE 's/.*@diffmonger-([0-9]+)-.*/\1/p' \
        | sort -n | tr '\n' ' '
}
# Every snapshot of a dataset, by its name after the @, in order of creation.
all_snapshots_of() { zfs list -H -t snapshot -o name -s createtxg "$1" | sed 's/.*@//' | tr '\n' ' '; }
# node<TAB>guid of each of a dataset's diffmonger snapshots. By node, not by
# name: the derived name holds a random tag (design.md §3.2), so an
# export names the same snapshot differently.
guids_of() {
    zfs list -H -p -t snapshot -o name,guid "$1" \
        | sed -nE 's/.*@diffmonger-([0-9]+)-[^[:space:]]*[[:space:]]+/\1\t/p' | sort
}
path_of() { "$D" util/fenwick-path node="$1" | sort -n | tr '\n' ' '; }
newest()  { ls "$1/snapshots" | sort -n | tail -1; }
property() { zfs get -H -o value "$2" "$1"; }
# Each of $1's diffmonger snapshots is one of $2's, with the same GUID.
same_guids() {
    local missing
    missing="$( comm -23 <( guids_of "$1" ) <( guids_of "$2" ) )"
    [[ -z "$missing" ]] || die "$label: $1's snapshots are not $2's: $missing"
}

destroy "$base"
zfs create -u "$base"
trap 'destroy "$base"' EXIT

# --------------------------
# 1. Asking about a snapshot.
# --------------------------
label=1 P="$base/plain"
zfs create -u "$P"
zfs create -u "$P/child"
zfs snapshot "$P@own"
zfs snapshot "$P/child@childs"
! zfs get -H -p -o value guid "$P@absent" > /dev/null 2>&1 \
    || die "$label: zfs get of an absent snapshot's guid succeeded"
zfs get -H -p -o value guid "$P@own" | grep -qE '^[0-9]+$' \
    || die "$label: zfs get of a snapshot's guid did not print a number"
listed="$( zfs list -H -p -t snapshot -d 1 -o name,guid "$P" | cut -f1 | tr '\n' ' ' )"
[[ "$listed" = "$P@own " ]] || die "$label: the listing of $P's snapshots is $listed"
! zfs list -H -p -t snapshot -d 1 -o name,guid "$P/absent" > /dev/null 2>&1 \
    || die "$label: listing an absent dataset's snapshots succeeded"
children="$( zfs list -H -o name -d 1 "$P" | tr '\n' ' ' )"
[[ "$children" = "$P $P/child " ]] || die "$label: $P's listing one level deep is $children"
destroy "$P"

# --------------------------
# 2. restore's rollback.
# --------------------------
label=2 S="$base/source" T="$base/target" R="$scratch/plain"
zfs create -u "$S"
diffmonger init R="$R" encryption=false
for (( i = 0; i != 4; i++ )); do diffmonger snapshot R="$R" dataset="$S" > /dev/null; done
diffmonger restore R="$R" dataset="$T" node=3 > /dev/null
[[ "$( snapshots_of "$T" )" = "$( path_of 3 )" ]] || die "$label: restored $( snapshots_of "$T" )"
zfs snapshot "$T@later"
zfs bookmark "$T@later" "$T#later"
diffmonger restore R="$R" dataset="$T" node=2 > /dev/null
[[ "$( snapshots_of "$T" )" = "$( path_of 2 )" ]] \
    || die "$label: after the rollback to 2, $T holds $( all_snapshots_of "$T" )"
! zfs list -H -t snapshot -o name "$T@later" > /dev/null 2>&1 \
    || die "$label: the rollback left $T@later"
[[ -z "$( zfs list -H -t bookmark -o name "$T" 2> /dev/null )" ]] \
    || die "$label: the rollback left the bookmarks $( zfs list -H -t bookmark -o name "$T" )"

label="2: a clone" T2="$base/target2"
diffmonger restore R="$R" dataset="$T2" node=3 > /dev/null
zfs snapshot "$T2@later"
zfs clone -o canmount=off "$T2@later" "$base/clone"
before="$( all_snapshots_of "$T2" )"
rc=0
"$D" restore R="$R" dataset="$T2" node=2 > "$scratch/out" 2>&1 || rc=$?
(( rc != 0 )) || die "$label: the rollback over a clone succeeded: $( cat "$scratch/out" )"
[[ "$( all_snapshots_of "$T2" )" = "$before" ]] \
    || die "$label: $T2 holds $( all_snapshots_of "$T2" ), not $before"
exists "$base/clone" || die "$label: the clone was destroyed"
destroy "$base/clone"; destroy "$T2"; destroy "$T"; destroy "$S"

# --------------------------
# 3. raw on a ZFS-encrypted dataset.
# --------------------------
printf 'first passphrase for the test\n' > "$scratch/key1"
printf 'second passphrase for the test\n' > "$scratch/key2"
printf 'third passphrase for the test\n' > "$scratch/key3"
encrypted() {   # dataset, key file
    zfs create -u -o encryption=on -o keyformat=passphrase -o keylocation="file://$2" "$1"
}

label=3a E="$base/encrypted" N="$base/replica" RE="$scratch/raw"
encrypted "$E" "$scratch/key1"
diffmonger init R="$RE" encryption=false raw=true
for (( i = 0; i != 6; i++ )); do diffmonger snapshot R="$RE" dataset="$E" > /dev/null; done
diffmonger restore R="$RE" dataset="$N" > /dev/null
[[ "$( snapshots_of "$N" )" = "$( path_of 5 )" ]] || die "$label: restored $( snapshots_of "$N" )"
[[ "$( property "$N" encryption )" != off ]] || die "$label: $N is not encrypted"
[[ "$( property "$N" keystatus )" = unavailable ]] \
    || die "$label: $N's key is $( property "$N" keystatus ), not unavailable"
same_guids "$N" "$E"

label=3b
diffmonger restore R="$RE" dataset="$N" node=4 > /dev/null
[[ "$( snapshots_of "$N" )" = "$( path_of 4 )" ]] || die "$label: back to 4: $( snapshots_of "$N" )"
diffmonger restore R="$RE" dataset="$N" node=5 > /dev/null
[[ "$( snapshots_of "$N" )" = "$( path_of 5 )" ]] || die "$label: on to 5: $( snapshots_of "$N" )"
same_guids "$N" "$E"

label=3c X="$base/existing"
encrypted "$X" "$scratch/key2"
rc=0
"$D" restore R="$RE" dataset="$X" > "$scratch/out" 2>&1 || rc=$?
printf '3c: MESSAGE TO CONFIRM (restore onto an encrypted dataset lacking node 0, exit %s):\n' "$rc" >&2
cat "$scratch/out" >&2
(( rc != 0 )) || die "$label: the full raw receive with -F onto $X succeeded"
[[ -z "$( all_snapshots_of "$X" )" ]] || die "$label: $X holds $( all_snapshots_of "$X" )"
destroy "$X"

label=3e RR="$scratch/raw2" ER="$base/exported-raw" node="$( newest "$RE" )"
destroy "$N"
diffmonger init R="$RR" encryption=false raw=true
diffmonger export-repository R="$RE" cmd="$D" =snapshot-import =R="$RR" =dataset="$ER" > /dev/null
[[ "$( ls "$RR/snapshots" | sort -n )" = "$( ls "$RE/snapshots" | sort -n )" ]] \
    || die "$label: the export holds $( ls "$RR/snapshots" | sort -n | tr '\n' ' ' )"
diffmonger restore R="$RR" dataset="$N" > /dev/null
[[ "$( snapshots_of "$N" )" = "$( path_of "$node" )" ]] || die "$label: restored $( snapshots_of "$N" )"
[[ "$( property "$N" keystatus )" = unavailable ]] \
    || die "$label: $N's key is $( property "$N" keystatus ), not unavailable"
same_guids "$N" "$E"
destroy "$N"

# The case study. First without after-initial-receive, which fails, since
# nothing loads the key; then, the failed export's repository and dataset
# deleted as after any failed export, with it.
label=3f RP="$scratch/plain2" EP="$base/exported-plain" node="$( newest "$RE" )"
diffmonger init R="$RP" encryption=false
rc=0
"$D" export-repository R="$RE" cmd="$D" =snapshot-import =R="$RP" =dataset="$EP" \
    > "$scratch/out" 2>&1 || rc=$?
(( rc != 0 )) || die "$label: the export into non-raw succeeded with the key not loaded"
destroy "$EP"; rm -rf "$RP"
diffmonger init R="$RP" encryption=false
diffmonger export-repository R="$RE" cmd="$D" =snapshot-import =R="$RP" =dataset="$EP" \
    =after-initial-receive=zfs ==load-key ==-L =="file://$scratch/key1" =="$EP" > /dev/null
[[ "$( ls "$RP/snapshots" | sort -n )" = "$( ls "$RE/snapshots" | sort -n )" ]] \
    || die "$label: the export holds $( ls "$RP/snapshots" | sort -n | tr '\n' ' ' )"
[[ "$( property "$EP" keystatus )" = available ]] \
    || die "$label: $EP's key is $( property "$EP" keystatus )"
diffmonger restore R="$RP" dataset="$N" > /dev/null
[[ "$( snapshots_of "$N" )" = "$( path_of "$node" )" ]] || die "$label: restored $( snapshots_of "$N" )"
[[ "$( property "$N" encryption )" = off ]] || die "$label: $N is encrypted: $( property "$N" encryption )"
same_guids "$N" "$E"
destroy "$N"; destroy "$EP"

label=3d
diffmonger restore R="$RE" dataset="$N" > /dev/null    # before the change of key
zfs change-key -o keylocation="file://$scratch/key3" "$E"
diffmonger snapshot R="$RE" dataset="$E" > /dev/null
node="$( newest "$RE" )"
diffmonger restore R="$RE" dataset="$N" node="$node" > /dev/null
[[ "$( snapshots_of "$N" )" = "$( path_of "$node" )" ]] || die "$label: restored $( snapshots_of "$N" )"
! zfs load-key -L "file://$scratch/key1" "$N" > /dev/null 2>&1 \
    || die "$label: the replica's key loaded with the old passphrase"
zfs load-key -L "file://$scratch/key3" "$N" || die "$label: the replica's key does not load with the new passphrase"
[[ "$( property "$N" keystatus )" = available ]] || die "$label: keystatus $( property "$N" keystatus )"
zfs unload-key "$N"
destroy "$N"

trap - EXIT
destroy "$base"
rm -rf "$scratch"
echo PASS
exit 0
}
