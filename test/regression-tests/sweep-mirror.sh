#!/usr/bin/env bash
{

# Sweep test: the commands that change a mirror, killed, or a call made to
# fail with EIO, at each change they make to it and at each child they
# start (test/interrupt.sh; design/testing.md §4). An injected
# failure must make the run fail. Each section, swept by kills and by
# failures:
#
# 1. init-mirror (design.md §8.7, §4.9): after each point, the mirror is
#    whole (verify passes) and init-mirror had only directories left to
#    fsync; or every command refuses it as no repository (list-nodes;
#    diffmonger-version is renamed into place last, §4.0, §4.9); then
#    deleted, init-mirror succeeds.
# 2. receive (§8.2, §6, §9.2), into a mirror at rate 0s, which trusts what
#    it receives at once, so that each session ends by pruning to the
#    source's newest node; from four starting states:
#    a. a new mirror: the first session, tying it to the source, ingesting
#       the source's 0 2 4 5 6 7 and writing its first breadcrumb;
#    b. the mirror after that session, the source at 15: ingesting 8 10 12
#       13 14 15, then moving the breadcrumb from 7 to 15 and deleting
#       7 6 5 2.
#    c. as a, the source encrypted with two key slots: the first session
#       also writes keys/public, between repository-uuid and initargs, and
#       then both slots (§9.2 steps 2 and 3, §4.9);
#    d. the mirror after c's session, the source at 15 with its second
#       slot retired: the tombstone replaces the mirror's slot, then as b.
#    After each point: verify passes on what the run left (every invariant
#    holds at every instant, R13 and R14 among them); while the breadcrumb
#    has not moved, every node held before is present (nothing is deleted
#    before the breadcrumb moves, invariant M1; acceptance-scenarios.md
#    scenario 16); the next receive succeeds, after which verify passes and
#    the mirror holds what the source holds, alive-after(15), with the
#    breadcrumb at 15 (scenario 23), and, encrypted, the source's keys/
#    byte for byte.
#    A session that succeeded leaves no temporary-snapshot/ and no
#    pending-deletion/, whatever the run before it left there (§6 step 2).
# 3. trust-all-and-prune (§8.8), on a mirror at rate 1h whose head is 7,
#    with the source's 8 10 12 13 14 15 waiting in quarantine, and whose
#    scratch holds what a session that ran out of space leaves in
#    temporary-snapshot/ and a killed deletion in pending-deletion/: both
#    are removed before the breadcrumb is written, which a full filesystem
#    would otherwise refuse (§6 step 2); the breadcrumb moves to 15, then
#    7 6 5 2 are deleted. After each point, as for 2b, with
#    trust-all-and-prune run again in place of receive.
# 4. set-mirror-config (§8.11), from rate 1h to 2h: after each point,
#    verify passes and show-mirror-config shows 1h or 2h; set again, it
#    shows 2h.
#
# 998 points; about 60 s against the fake.
#
# Shown to fail against a scratch build of the pruning
# routine deleting before it writes the breadcrumb: section 2b, "k=69 of
# 97: fsync .: verify failed on what the run left: The breadcrumb's head,
# node 7, is not present (R5)". Sections 2c and 2d shown to fail:
# against a scratch build whose adoptSource() writes
# initargs before keys/public, 2c, "k=17 of 117: fsync mirror: verify
# failed on what the run left: Its initargs enable encryption, but it has
# no keys/public (R14)"; against one whose takeKeyEntry() never writes a
# tombstone, 2d, "k=1 of 97: fork : the mirror's keys/ is not the
# source's". The scratch's removal shown to fail:
# against a scratch build whose pruning routine never removes it, 2b, "k=97
# of 101: fsync mirror: run again, it left the scratch: …/pending-deletion";
# against one that removes it after writing the breadcrumb, 3, "k=1 of 39:
# fsync mirror/snapshots: no 'remove mirror/temporary-snapshot$' before the
# first 'open mirror/breadcrumb/tmp$' (changes 12 and 6)".

set -eo pipefail

warn() { printf "%s\n" "$*" >&2; }
die()  { warn "$@"; exit 1; }

[[ -n "$DIFFMONGER_CMD" && -x "$DIFFMONGER_CMD" && -n "$DIFFMONGER_DATASET" ]] \
    || die "DIFFMONGER_CMD=path DIFFMONGER_DATASET=dataset $0"

D="$DIFFMONGER_CMD"
dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset"
scratch="$( mktemp -d "$PWD/$USER-diffmonger.XXXXXXXXXXXX" )"
S="$scratch/source" P="$scratch/place" M="$scratch/place/mirror"
. "$( dirname "${BASH_SOURCE[0]}" )/../interrupt.sh"
interrupt_build "$scratch"
mkdir "$P"
export INTERRUPT_UNDER="$P"

diffmonger() { "$D" "$@" > /dev/null || die "cmd failed: diffmonger $*"; }
destroy()    { zfs list -H -o name "$1" > /dev/null 2>&1 && zfs destroy -R "$1" || :; }
nodes()      { ls "$1/snapshots" | sort -n | tr '\n' ' '; }
newest()     { ls "$1/snapshots" | sort -n | tail -n1; }
head_of()    { echo $(( $( od -An -tu8 -N8 "$1/breadcrumb/cur" | tr -d ' ' ) - 1 )); }
snapshots()  { for (( i = 0; i != $1; i++ )); do diffmonger snapshot R="$S" dataset="$dataset"; done; }
receive()    { "$D" receive R="$M" cmd="$D" =send =R="$S" "$@"; }

# The run was stopped as it should be: killed, or failing.
stopped() {
    if [[ -n "$INTERRUPT_ERRNO" ]]; then
        (( interrupt_status != 0 )) || die "$interrupt_point: succeeded despite the failure"
    else
        (( interrupt_status == 137 )) || die "$interrupt_point: exited $interrupt_status, not killed"
    fi
}
# verify <when>: verify passes on the mirror.
verified() {
    "$D" verify R="$M" > /dev/null 2> "$scratch/err" \
        || die "$interrupt_point: verify failed $1: $( cat "$scratch/err" )"
}

# The source, made once (nothing here changes it), holding nodes 0 to 7.
source_at_7() {
    rm -rf "$S" "$M"
    destroy "$dataset"
    diffmonger init R="$S" encryption=false
    zfs create -u "$dataset"
    snapshots 8
}

# Keys for an encrypted source: two slots, and the token retiring the
# second.
fast=( opslimit=1 memlimit=8K )
printf first > "$scratch/pw1"
printf second > "$scratch/pw2"
"$D" create-repository-key name=first "${fast[@]}" keyslot-copy="$scratch/first.keyslot" \
    new-passphrase-fd="file://$scratch/pw1" > "$scratch/keys" || die "create-repository-key failed"
"$D" create-keyslot from="$scratch/first.keyslot" passphrase-fd="file://$scratch/pw1" name=second \
    "${fast[@]}" keyslot-copy="$scratch/second.keyslot" new-passphrase-fd="file://$scratch/pw2" \
    > "$scratch/slot" || die "create-keyslot failed"
"$D" create-retirement-token from="$scratch/second.keyslot" passphrase-fd="file://$scratch/pw2" \
    > "$scratch/token" || die "create-retirement-token failed"

# As source_at_7, encrypted, with both slots.
encrypted_source_at_7() {
    rm -rf "$S" "$M"
    destroy "$dataset"
    "$D" init R="$S" < "$scratch/keys" > /dev/null || die "setup: init failed"
    "$D" import-keyslot R="$S" < "$scratch/slot" > /dev/null || die "setup: import failed"
    zfs create -u "$dataset"
    snapshots 8
}

# 1. init-mirror.
no_mirror() { rm -rf "$M"; }
init_mirror() {
    interrupted "$D" init-mirror R="$M" min-duration-between-snapshots=0s > /dev/null 2>&1
}
init_mirror_recovered() {
    stopped
    if ! "$D" verify R="$M" > /dev/null 2>&1; then
        ! "$D" list-nodes R="$M" > /dev/null 2>&1 \
            || die "$interrupt_point: verify refused the mirror, but list-nodes accepted it"
        rm -rf "$M"
        "$D" init-mirror R="$M" min-duration-between-snapshots=0s > /dev/null 2> "$scratch/err" \
            || die "$interrupt_point: init-mirror failed: $( cat "$scratch/err" )"
    else
        interrupt_only_fsyncs_left
    fi
    verified "after init-mirror"
}

# 2 and 3. Pruning.
held=
# a. A new mirror, the source at 7.
first_session() {
    source_at_7
    diffmonger init-mirror R="$M" min-duration-between-snapshots=0s
    held=
}
# b. The mirror after its first session, the source at 15.
second_session() {
    first_session
    receive > /dev/null 2>&1 || die "setup: receive failed"
    snapshots 8
    held="$( nodes "$M" )"
}
# The mirror at rate 1h after its first session, the source's next nodes
# waiting in quarantine.
waiting() {
    source_at_7
    diffmonger init-mirror R="$M" min-duration-between-snapshots=1h
    receive > /dev/null 2>&1 || die "setup: receive failed"
    held="$( nodes "$M" )"
    snapshots 8
    receive > /dev/null 2>&1 || die "setup: receive failed"
    [[ "$( head_of "$M" )" = 7 && "$( newest "$M" )" = 15 ]] \
        || die "setup: the mirror's head is $( head_of "$M" ), its newest $( newest "$M" )"
    mkdir "$M/temporary-snapshot" "$M/pending-deletion"
    echo part > "$M/temporary-snapshot/blob"
    echo whole > "$M/pending-deletion/blob"
    echo whole > "$M/pending-deletion/id"
}
# c. A new mirror, the encrypted source at 7.
encrypted_first_session() {
    encrypted_source_at_7
    diffmonger init-mirror R="$M" min-duration-between-snapshots=0s
    held=
}
# d. The mirror after that session, the source at 15, its second slot
# retired.
encrypted_second_session() {
    encrypted_first_session
    receive > /dev/null 2>&1 || die "setup: receive failed"
    "$D" retire-keyslot R="$S" < "$scratch/token" > /dev/null || die "setup: retire failed"
    snapshots 8
    held="$( nodes "$M" )"
}
swept_receive() { interrupted "$D" receive R="$M" cmd="$D" =send =R="$S" > /dev/null 2>&1; }
swept_trust()   { interrupted "$D" trust-all-and-prune R="$M" > /dev/null 2>&1; }

# pruned <command…>: what the run left, and the command run again.
pruned() {
    local p="$interrupt_point" k
    stopped
    verified "on what the run left"
    if [[ -n "$held" && "$( head_of "$M" )" = 7 ]]; then
        for k in $held; do
            [[ -d "$M/snapshots/$k" ]] || die "$p: node $k deleted before the breadcrumb moved"
        done
    fi
    "$@" > /dev/null 2> "$scratch/err" || die "$p: run again, it failed: $( cat "$scratch/err" )"
    verified "after it was run again"
    [[ "$( nodes "$M" )" = "$( nodes "$S" )" ]] \
        || die "$p: the mirror holds $( nodes "$M" ), the source $( nodes "$S" )"
    [[ "$( head_of "$M" )" = "$( newest "$S" )" ]] \
        || die "$p: the mirror's breadcrumb is at $( head_of "$M" ), not $( newest "$S" )"
    [[ ! -e "$M/temporary-snapshot" && ! -e "$M/pending-deletion" ]] \
        || die "$p: run again, it left the scratch: $( ls -d "$M"/temporary-snapshot "$M"/pending-deletion 2> /dev/null | tr '\n' ' ' )"
}
received() { pruned receive; }
# As received, and the mirror's keys/ is the source's, byte for byte.
received_keys() {
    received
    diff -r "$S/keys" "$M/keys" > /dev/null \
        || die "$interrupt_point: the mirror's keys/ is not the source's"
}
trusted() {
    interrupt_precedes 'remove mirror/temporary-snapshot$' 'open mirror/breadcrumb/tmp$'
    interrupt_precedes 'remove mirror/pending-deletion$' 'open mirror/breadcrumb/tmp$'
    pruned "$D" trust-all-and-prune R="$M"
}

# 4. set-mirror-config.
rate() { "$D" show-mirror-config R="$M" | grep -o 'min-duration-between-snapshots=[0-9a-z]*'; }
at_1h() {
    source_at_7
    diffmonger init-mirror R="$M" min-duration-between-snapshots=1h
    receive > /dev/null 2>&1 || die "setup: receive failed"
}
set_2h() {
    interrupted "$D" set-mirror-config R="$M" min-duration-between-snapshots=2h > /dev/null 2>&1
}
set_again() {
    local p="$interrupt_point" r
    stopped
    verified "on what the run left"
    r="$( rate )"
    [[ "$r" = *=1h || "$r" = *=2h ]] || die "$p: the rate is '$r', not 1h or 2h"
    "$D" set-mirror-config R="$M" min-duration-between-snapshots=2h > /dev/null 2> "$scratch/err" \
        || die "$p: set again, it failed: $( cat "$scratch/err" )"
    verified "after it was set again"
    [[ "$( rate )" = *=2h ]] || die "$p: the rate is '$( rate )', not 2h"
}

for errno in '' EIO; do
    if [[ -n "$errno" ]]; then export INTERRUPT_ERRNO="$errno"; else unset INTERRUPT_ERRNO; fi
    sweep no_mirror init_mirror_recovered init_mirror
    sweep --opens mirror first_session received swept_receive
    sweep --opens mirror second_session received swept_receive
    sweep --opens mirror encrypted_first_session received_keys swept_receive
    sweep --opens mirror encrypted_second_session received_keys swept_receive
    sweep --opens mirror waiting trusted swept_trust
    sweep --opens mirror at_1h set_again set_2h
done

rm -rf "$scratch"
destroy "$dataset"
echo PASS
}
