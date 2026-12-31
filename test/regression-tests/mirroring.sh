#!/usr/bin/env bash
{

# Regression test: send and receive's ingestion (design.md §8.2, §8.9, §9;
# cryptographic-design.md §5.4). Its pruning is pruning.sh's: at a rate of
# 1h, a mirror's first session trusts
# what it ingests, and the nodes of later ones wait in quarantine, so
# nothing ingested here is deleted unless dead at what a first session
# trusts.
#
# 1. send after every snapshot: the mirror holds every node, each file as
#    the source's, and the source's identity (acceptance-scenarios.md, scenario 1,
#    with every node after the first waiting). The mirror starting the
#    session (1a); a mirror feeding another, whose first session trusts the
#    newest and deletes what is dead at it; nothing new (7); text written
#    into the stream first (1b); the starter exiting with the other end's
#    status (§8.9).
# 2. receive refuses, changing nothing: no mirror-config (28); another
#    repository, from send and from a forged stream (25); another protocol
#    version.
# 3. Ingestion stops at the first bad node, keeping what came before it, and
#    fails: a missing Fenwick parent (5), a node not above the greatest (5),
#    a timestamp below the newest's (11b), a blob that does not match its
#    checksum, a malformed id, a node at the tree's limit (2^62 - 1) or above
#    it; a backend identifier that does not decode is
#    ingested, and the mirror's list-nodes stops below it; a stream cut off
#    at many points, between and
#    within nodes (2c, 4, 21), or with no end marker; each time a complete
#    session then carries on (23).
# 4. Keys: keys/public and the slots reach the mirror; a slot added later,
#    and a tombstone replacing a slot (27); a first session gets the slot and
#    ignores a tombstone it cannot check; refused: a planted slot, another
#    keys/public, keys/public sent exactly when initargs do not enable
#    encryption; a mirror tied to a source by an interrupted first session
#    (scenario 26; design.md §4.9) refuses another source, changing
#    nothing, and the same source completes it; a mirror's node restores.
#
# The limit (design.md §9.3; scenarios 8a, 8b) and a library writing to
# standard output (1c) are scenarios.sh's. Not covered: a first receive
# interrupted before repository-uuid (26), which needs fault injection.
#
# stream-sender.py, beside this file, is an independent sender written from
# design.md §9.6, used to forge streams.
#
# Shown to fail against scratch builds:
# with receive's Fenwick-path check removed, section 3 ("5: did not
# fail"); with the checksum check removed, section 3 ("checksum: did not
# fail"); with the key slot's validity check removed, section 4 ("planted
# slot: did not fail"); with repository-uuid compared only once a mirror
# has initargs, section 4 ("tied by repository-uuid: did not fail"); with
# keys/public compared only then too, section 4 ("tied by repository-uuid
# keys/public: did not fail"); with ingestion not refusing a node at the
# tree's limit, section 3 ("node 4611686018427387903: failed, but not with
# …": refused for its Fenwick path instead).

set -eo pipefail

warn() { printf "%s\n" "$*" >&2; }
die()  { warn "$@"; exit 1; }

[[ -n "$DIFFMONGER_CMD" && -x "$DIFFMONGER_CMD" && -n "$DIFFMONGER_DATASET" ]] \
    || die "DIFFMONGER_CMD=path DIFFMONGER_DATASET=dataset $0"

D="$DIFFMONGER_CMD"
sender="$( cd "$( dirname "$0" )" && pwd )/stream-sender.py"
file_checksum="$( cd "$( dirname "${BASH_SOURCE[0]}" )/.." && pwd )/file-checksum"
dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset"
scratch="$( mktemp -d "$PWD/$USER-diffmonger.XXXXXXXXXXXX" )"
S="$scratch/source"
rate=min-duration-between-snapshots=1h

diffmonger() {
    printf ': diffmonger %s\n' "$*" >&2
    "$D" "$@" || die "cmd failed: diffmonger $*"
}
nodes()  { ls "$1/snapshots" | sort -n | tr '\n' ' '; }
alive()  { "$D" util/alive-after node="$1" | sort -n | tr '\n' ' '; }
# Everything in a repository but its scratch, contents included.
tree() {
    ( cd "$1" && find . -path ./temporary-snapshot -prune -o -path ./temporary-file -prune \
                     -o -printf '%p\n' | sort \
          && find . -path ./temporary-snapshot -prune -o -path ./temporary-file -prune \
                  -o -type f -exec b2sum {} + | sort ) | b2sum
}
# Every node of $1 is in $2, byte for byte.
same_nodes() {
    local n
    for n in $( nodes "$1" ); do
        cmp -s "$1/snapshots/$n/id" "$2/snapshots/$n/id" \
            && cmp -s "$1/snapshots/$n/blob" "$2/snapshots/$n/blob" \
            || die "node $n of $2 is not $1's"
    done
}
snapshot() { diffmonger snapshot R="$1" dataset="$2" > /dev/null; }
# receive into $1 from stream-sender.py on $2 with options $3...; status in rc.
forged() {
    local mirror=$1 from=$2; shift 2
    rc=0
    "$D" receive R="$mirror" cmd=python3 =-I ="$sender" ="$from" "${@/#/=}" \
         > "$scratch/out" 2>&1 || rc=$?
}
# The last command failed, saying $1.
failed_saying() {
    [[ $rc -ne 0 ]] || die "$label: did not fail: $( cat "$scratch/out" )"
    grep -qF -- "$1" "$scratch/out" \
        || die "$label: failed, but not with '$1': $( cat "$scratch/out" )"
}
fresh_mirror() { rm -rf "$1"; diffmonger init-mirror R="$1" $rate; }

# Each dataset made afresh: real ZFS snapshots only a dataset that exists.
for d in "$dataset" "$DIFFMONGER_DATASET/diffmonger-temporary-dataset2" \
         "$DIFFMONGER_DATASET/diffmonger-temporary-dataset3"; do
    zfs get guid "$d" >/dev/null 2>/dev/null && zfs destroy -R "$d" || :
    zfs create -u "$d"
done
diffmonger init R="$S" encryption=false

# 1. send after every snapshot.
M="$scratch/mirror"
fresh_mirror "$M"
for (( i = 0; i != 24; i++ )); do
    snapshot "$S" "$dataset"
    diffmonger send R="$S" cmd="$D" =receive =R="$M" 2> /dev/null
done
[[ "$( nodes "$M" )" = "$( seq 0 23 | tr '\n' ' ' )" ]] || die "1: mirror holds $( nodes "$M" )"
same_nodes "$S" "$M"
for f in repository-uuid initargs; do
    cmp -s "$S/$f" "$M/$f" || die "1: the mirror's $f is not the source's"
done
[[ ! -e "$M/keys/public" ]] || die "1: an unencrypted source's mirror has keys/public"

label=1a M2="$scratch/mirror2"
fresh_mirror "$M2"
diffmonger receive R="$M2" cmd="$D" =send =R="$S" 2> /dev/null
[[ "$( nodes "$M2" )" = "$( alive 23 )" ]] || die "1a: mirror holds $( nodes "$M2" )"
same_nodes "$S" "$M2"

label="a mirror feeding another" M3="$scratch/mirror3"
fresh_mirror "$M3"
diffmonger send R="$M" cmd="$D" =receive =R="$M3" 2> /dev/null
same_nodes "$M3" "$M"
[[ "$( nodes "$M3" )" = "$( alive 23 )" ]] || die "$label: $( nodes "$M3" )"

label=7 before="$( tree "$M" )"
diffmonger send R="$S" cmd="$D" =receive =R="$M"
[[ "$before" = "$( tree "$M" )" ]] || die "7: a session with nothing new changed the mirror"

label=1b before="$( tree "$M2" )"
rc=0
"$D" receive R="$M2" cmd=sh =-c ='echo hello; exec "$@"' =sh ="$D" =send =R="$S" \
     > "$scratch/out" 2>&1 || rc=$?
failed_saying "did not begin with this build's protocol version and driver"
[[ "$before" = "$( tree "$M2" )" ]] || die "1b: the mirror changed"

label="exit status" rc=0
"$D" send R="$S" cmd=sh =-c ='"$@"; exit 3' =sh ="$D" =receive =R="$M" \
     > "$scratch/out" 2>&1 || rc=$?
[[ $rc -eq 3 ]] || die "$label: send exited $rc, not the other end's 3"
grep -qF "exited with status 3" "$scratch/out" || die "$label: not reported"

# 2. Refusals that change nothing.
label=28 before="$( tree "$S" )"
forged "$S" "$S"
failed_saying "has no mirror-config"
[[ "$before" = "$( tree "$S" )" ]] || die "28: receive changed a source"

label=25 S2="$scratch/source2" before="$( tree "$M" )"
diffmonger init R="$S2" encryption=false
snapshot "$S2" "$DIFFMONGER_DATASET/diffmonger-temporary-dataset2"
rc=0; "$D" send R="$S2" cmd="$D" =receive =R="$M" > "$scratch/out" 2>&1 || rc=$?
failed_saying "it mirrors another repository"
forged "$M" "$S" uuid=00112233445566778899aabbccddeeff
failed_saying "it is another repository"
forged "$M" "$S" version=7f322153359e40e3a973424d52197d12e37cfbbe3516af29f4267ec1df50c160
failed_saying "did not begin with this build's protocol version and driver"
[[ "$before" = "$( tree "$M" )" ]] || die "25: the mirror changed"

# 3. Ingestion stops at the first bad node. $S holds alive-after(23):
#    0 8 12 16 18 20 21 22 23.
copy() { rm -rf "$2"; cp -a "$1" "$2"; }
C="$scratch/copy"
check_stops() {   # label, message, expected nodes
    failed_saying "$2"
    [[ "$( nodes "$M4" )" = "$3" ]] || die "$1: the mirror holds $( nodes "$M4" ), not $3"
}
M4="$scratch/mirror4"

label=5 && fresh_mirror "$M4" && copy "$S" "$C" && rm -r "$C/snapshots/16"
rc=0; "$D" send R="$C" cmd="$D" =receive =R="$M4" > "$scratch/out" 2>&1 || rc=$?
check_stops "$label" "node 18 lacks nodes of its Fenwick path: 16" "0 8 12 "

label="not above" && fresh_mirror "$M4"
forged "$M4" "$S" nodes=0,8,8
check_stops "$label" "node 8 is not above this mirror's greatest node, 8" "0 8 "
forged "$M4" "$S" nodes=0
check_stops "$label" "node 0 is not above this mirror's greatest node, 8" "0 8 "

label=11b && fresh_mirror "$M4" && copy "$S" "$C"
perl -e 'open F, "+<", $ARGV[0] or die; seek F, 8, 0; print F pack("q<", 0)' "$C/snapshots/12/id"
forged "$M4" "$C"
check_stops "$label" "the timestamp of node 12 is below that of this mirror's newest node, 8" "0 8 "

label=checksum && fresh_mirror "$M4" && copy "$S" "$C"
printf 'x' | dd of="$C/snapshots/12/blob" bs=1 seek=3 conv=notrunc status=none
forged "$M4" "$C"
check_stops "$label" "the blob of node 12 does not match the checksum in its id" "0 8 "

label="malformed id" && fresh_mirror "$M4" && copy "$S" "$C"
"$file_checksum" append "$C/snapshots/12/id" x
forged "$M4" "$C"
check_stops "$label" "a node's id is malformed" "0 8 "

# A node at the tree's limit, 2^62 - 1, is refused, so that every node held
# has a successor for the breadcrumb (design.md §9.2); one above it is
# malformed (its id does not decode).
max=$(( (1 << 62) - 1 ))
for n in $max $(( max + 1 )); do
    label="node $n" && fresh_mirror "$M4" && copy "$S" "$C"
    mv "$C/snapshots/23" "$C/snapshots/$n"
    perl -e 'open F, "+<", $ARGV[0] or die; print F pack("Q<", $ARGV[1])' \
         "$C/snapshots/$n/id" "$n"
    forged "$M4" "$C" nodes=0,8,$n newest=22
    if (( n == max )); then
        check_stops "$label" "node $n is above the largest node a repository may hold, $(( max - 1 ))" "0 8 "
    else
        check_stops "$label" "a node's id is malformed" "0 8 "
    fi
done

# A backend identifier the driver cannot decode is ingested: it is the
# backend's, carried unchecked; the mirror's list-nodes stops below it, with
# status 2 (design.md §1, {concept:honest-prefix}; §12).
label="forged identifier" && fresh_mirror "$M4" && copy "$S" "$C"
printf '\xff' | dd of="$C/snapshots/12/id" bs=1 seek=20 conv=notrunc status=none
forged "$M4" "$C"
[[ $rc -eq 0 && "$( nodes "$M4" )" = "$( alive 23 )" ]] \
    || die "$label: not ingested: $( nodes "$M4" ): $( cat "$scratch/out" )"
rc=0; listed="$( "$D" list-nodes R="$M4" show=all 2> "$scratch/out" )" || rc=$?
[[ $rc -eq 2 && "$( tr '\n' ' ' <<< "$listed" )" = "0 8 " ]] \
    || die "$label: list-nodes exited $rc, listing $listed"
grep -qF "the id of node 12 cannot be read" "$scratch/out" || die "$label: $( cat "$scratch/out" )"

label="no end marker" && fresh_mirror "$M4"
forged "$M4" "$S" no-end
check_stops "$label" "the stream was cut off" "$( alive 23 )"

# Cut off at many points, up to past the stream's end (whose length is
# reckoned roughly, each file sent as its record, without its 16-byte
# checksum): each leaves a prefix, and fails unless everything arrived; a
# complete session then carries on to every node.
all="$( alive 23 )"
total=$(( 16 + 4 + 16 + 4 + $( stat -c %s "$S/initargs" ) - 16 + 1 + 4 ))
for n in $( nodes "$S" ); do
    total=$(( total + 4 + 1 + 4 + $( stat -c %s "$S/snapshots/$n/id" ) - 16 + 8 \
                    + $( stat -c %s "$S/snapshots/$n/blob" ) ))
done
for cut in 0 15 16 20 60 100 $( seq 150 7001 "$(( total + 8 ))" ) $(( total - 1 )) $(( total + 8 )); do
    label="cut at $cut" && fresh_mirror "$M4"
    forged "$M4" "$S" cut="$cut"
    got="$( nodes "$M4" )"
    [[ "$all" == "$got"* ]] || die "$label: the mirror holds $got, not a prefix of $all"
    [[ $rc -ne 0 || "$got" = "$all" ]] || die "$label: receive did not fail"
    forged "$M4" "$S"
    [[ $rc -eq 0 && "$( nodes "$M4" )" = "$all" ]] \
        || die "$label: the next session did not carry on: $( nodes "$M4" ): $( cat "$scratch/out" )"
    same_nodes "$S" "$M4"
done

# 4. Keys.
E="$scratch/encrypted" EM="$scratch/encrypted-mirror" pw="$scratch/pw"
edataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset3"
printf secret > "$pw"
"$D" create-repository-key name=a opslimit=1 memlimit=8K new-passphrase-fd=file://"$pw" \
    | "$D" init R="$E"
snapshot "$E" "$edataset"
fresh_mirror "$EM"
diffmonger send R="$E" cmd="$D" =receive =R="$EM" 2> /dev/null
keys_of() { ( cd "$1/keys" && for f in *; do printf '%s ' "$f"; b2sum < "$f"; done ); }
[[ "$( keys_of "$E" )" = "$( keys_of "$EM" )" ]] || die "4: the mirror's keys are not the source's"

label=27 a="$( ls "$E/keys" | grep -v public )"
"$D" create-keyslot from="$E/keys/$a" passphrase-fd=file://"$pw" name=b opslimit=1 memlimit=8K \
     new-passphrase-fd=file://"$pw" | "$D" import-keyslot R="$E" > /dev/null
"$D" create-retirement-token from="$E/keys/$a" passphrase-fd=file://"$pw" \
    | "$D" retire-keyslot R="$E" > /dev/null
b="$( ls "$E/keys" | grep -v -e public -e "$a" )"
snapshot "$E" "$edataset"
diffmonger send R="$E" cmd="$D" =receive =R="$EM" 2> /dev/null
[[ "$( keys_of "$E" )" = "$( keys_of "$EM" )" ]] || die "27: the mirror's keys are not the source's"
[[ "$( stat -c %s "$EM/keys/$a" )" = $(( 17 + 16 )) ]] || die "27: slot $a was not replaced by its tombstone"

label="first session" EM2="$scratch/encrypted-mirror2"
fresh_mirror "$EM2"
diffmonger receive R="$EM2" cmd="$D" =send =R="$E" 2> /dev/null
[[ "$( ls "$EM2/keys" | tr '\n' ' ' )" = "$( printf '%s\n' "$b" public | sort | tr '\n' ' ' )" ]] \
    || die "$label: the mirror's keys are $( ls "$EM2/keys" | tr '\n' ' ' )"

label="planted slot" before="$( tree "$EM" )"
copy "$E" "$C" && cp "$C/keys/$b" "$C/keys/000000000"
forged "$EM" "$C"
failed_saying "the slot 000000000 sent is not valid under this mirror's keys/public"
head -c 1264 /dev/urandom > "$scratch/public"   # 1248 bytes, and 16 that stand for a checksum
forged "$EM" "$E" public="$scratch/public"
failed_saying "the sender's keys/public is not this mirror's"
[[ "$before" = "$( tree "$EM" )" ]] || die "$label: the mirror changed"

label="keys/public and initargs disagree" FM="$scratch/first-mirror"
fresh_mirror "$FM"; before="$( tree "$FM" )"
forged "$FM" "$S" public="$E/keys/public"
failed_saying "the sender sent a keys/public, but its initargs disable encryption"
forged "$FM" "$E" public=none
failed_saying "the sender's initargs enable encryption, but it sent no keys/public"
[[ "$before" = "$( tree "$FM" )" ]] || die "$label: the mirror changed"

# An interrupted first session ({concept:initiation-order}, design.md §4.9;
# scenario 26), made by hand: the mirror tied to $E, with repository-uuid
# alone, or with keys/public too. Another source is refused, from send and
# from a forged stream, changing nothing; $E's next session completes it.
for planted in "repository-uuid" "repository-uuid keys/public"; do
    label="tied by $planted" && fresh_mirror "$FM"
    for f in $planted; do cp "$E/$f" "$FM/$f"; done
    before="$( tree "$FM" )"
    rc=0; "$D" send R="$S" cmd="$D" =receive =R="$FM" > "$scratch/out" 2>&1 || rc=$?
    failed_saying "it mirrors another repository"
    forged "$FM" "$S"
    failed_saying "it is another repository"
    if [[ "$planted" != repository-uuid ]]; then
        # $E's uuid, but no keys/public: refused against the one it left.
        forged "$FM" "$S" uuid="$( od -An -tx1 -N16 "$E/repository-uuid" | tr -d ' \n' )"
        failed_saying "the sender's keys/public is not this mirror's"
    fi
    "$D" show-init R="$FM" > "$scratch/out" 2>&1 && rc=0 || rc=$?
    failed_saying "is a mirror with no source yet"
    [[ "$before" = "$( tree "$FM" )" ]] || die "$label: the mirror changed"
    diffmonger send R="$E" cmd="$D" =receive =R="$FM" 2> /dev/null
    for f in repository-uuid initargs; do
        cmp -s "$E/$f" "$FM/$f" || die "$label: the mirror's $f is not the source's"
    done
    [[ "$( keys_of "$E" | grep -v "^$a " )" = "$( keys_of "$FM" )" ]] \
        || die "$label: the mirror's keys are $( ls "$FM/keys" | tr '\n' ' ' )"
    same_nodes "$E" "$FM"
done

label="restore from a mirror"
zfs get guid "$edataset-restored" >/dev/null 2>/dev/null && zfs destroy -R "$edataset-restored" || :
# Its newest node waits in quarantine, so it is named (design.md §8.4).
diffmonger restore R="$EM" node=latest dataset="$edataset-restored" \
           passphrase-fd=file://"$pw" 2> /dev/null

for d in "$dataset" "$DIFFMONGER_DATASET/diffmonger-temporary-dataset2" "$edataset" \
         "$edataset-restored"; do
    zfs destroy -R "$d"
done
rm -rf "$scratch"
echo PASS
exit 0
}
