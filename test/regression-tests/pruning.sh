#!/usr/bin/env bash
{

# Regression test: receive's pruning routine (design.md §5, §6, §8.2;
# acceptance-scenarios.md). Quarantine is driven by moving the
# breadcrumb's A back in time, so that exactly the budget wanted has
# accrued at a rate of 1h, with half an hour of slack either side.
#
# 1. A mirror's first session trusts the newest node with no quarantine:
#    the breadcrumb (H + 1, min(ts(H), now)), here ts(H) (scenario 13's
#    first prune; design.md §5.1). A breadcrumb/tmp planted beforehand
#    changes nothing and is gone after (18).
# 2. Mirror at 12, holding 0 4 8 10 11 12, receives the source's state at
#    34 with a budget reaching 20: HEAD moves to 16, which lacks 14 and 15;
#    4, 10 and 11 are deleted; A becomes ts(16); the waiting nodes and when
#    the next can be trusted are reported (2d, 2). A session with nothing
#    new and no budget changes nothing and exits 0 (7). A budget reaching
#    30 moves HEAD to 30 and deletes what is dead at it (2).
# 3. Mirror at 30; the source's complete state at 64: HEAD moves to 64, the
#    mirror holds alive-after(64), and nothing is warned (3, 6a). The
#    nodes it deleted put back, as a prune killed after its breadcrumb
#    write leaves them: a session with nothing new deletes them, HEAD
#    staying, the breadcrumb unchanged (11c).
# 4. A complete stream whose newest node lacks part of its alive-after set:
#    everything ingested and pruned, nothing warned, exit 0 (21a). A stream
#    cut off: the prefix ingested is pruned, and receive fails (2c).
# 5. The breadcrumb's head with a malformed id, or absent: pruning fails and
#    deletes nothing, a planted leftover included; with an ingestion
#    refusal too, both are reported (14).
#
# Not covered here: several first sessions each killed before pruning
# (13), in mirroring.sh as a mirror feeding another; interruptions inside
# the routine (11e, 16), which need fault injection; the formulas of §5.1,
# in test/discovery.cpp.
#
# Shown to fail against scratch builds:
# with step 3 deleting only what the move made dead (dead at the new head
# but not at the old), section 3 ("11c: leftovers remain"); with pruning
# skipped after a failed ingestion, section 4 ("2c: no breadcrumb"); with
# discovery given a rate of zero, section 2 ("2d: holds 0 16 24 …"); with a
# warning of an incomplete newest state, section 4 ("21a: said 'warning'").

set -eo pipefail

warn() { printf "%s\n" "$*" >&2; }
die()  { warn "$@"; exit 1; }

[[ -n "$DIFFMONGER_CMD" && -x "$DIFFMONGER_CMD" && -n "$DIFFMONGER_DATASET" ]] \
    || die "DIFFMONGER_CMD=path DIFFMONGER_DATASET=dataset $0"

D="$DIFFMONGER_CMD"
sender="$( cd "$( dirname "$0" )" && pwd )/stream-sender.py"
dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset"
scratch="$( mktemp -d "$PWD/$USER-diffmonger.XXXXXXXXXXXX" )"
S="$scratch/source"
hour=3600000000000

diffmonger() {
    printf ': diffmonger %s\n' "$*" >&2
    "$D" "$@" || die "cmd failed: diffmonger $*"
}
nodes()  { ls "$1/snapshots" | sort -n | tr '\n' ' '; }
alive()  { "$D" util/alive-after node="$1" | sort -n | tr '\n' ' '; }
tree() {
    ( cd "$1" && find . -path ./temporary-snapshot -prune -o -path ./temporary-file -prune \
                     -o -printf '%p\n' | sort \
          && find . -path ./temporary-snapshot -prune -o -path ./temporary-file -prune \
                  -o -type f -exec b2sum {} + | sort ) | b2sum
}
snapshots_to() {   # node: snapshot $S until its newest node is it
    while [[ ! -d "$S/snapshots/$1" ]]; do
        diffmonger snapshot R="$S" dataset="$dataset" > /dev/null
    done
}
# The breadcrumb's fields, and a node's timestamp (design.md §3.2, §3.4).
untrusted_begin() { od -An -tu8 -N8 "$1/breadcrumb/cur" | tr -d ' '; }
authorised_at()   { od -An -td8 -j8 -N8 "$1/breadcrumb/cur" | tr -d ' '; }
ts()              { od -An -td8 -j8 -N8 "$1/snapshots/$2/id" | tr -d ' '; }
# Files edited by hand get their checksum recomputed (design.md §3), so
# that what is tested is reached past it.
file_checksum="$( cd "$( dirname "${BASH_SOURCE[0]}" )/.." && pwd )/file-checksum"
# Sets A to now minus $2 half-hours.
budget() {
    local a=$(( $( date +%s%N ) - $2*hour/2 ))
    perl -e 'open F, "+<", $ARGV[0] or die; seek F, 8, 0; print F pack("q<", $ARGV[1])' \
         "$1/breadcrumb/cur" "$a"
    "$file_checksum" reseal "$1/breadcrumb/cur"
}
# A session from $S into $1; status in rc, output in $scratch/out.
session() {
    rc=0
    "$D" send R="$S" cmd="$D" =receive =R="$1" > "$scratch/out" 2>&1 || rc=$?
}
forged() {   # mirror, source, options...
    local mirror=$1 from=$2; shift 2
    rc=0
    "$D" receive R="$mirror" cmd=python3 =-I ="$sender" ="$from" "${@/#/=}" \
         > "$scratch/out" 2>&1 || rc=$?
}
succeeded() { [[ $rc -eq 0 ]] || die "$label: failed: $( cat "$scratch/out" )"; }
failed()    { [[ $rc -ne 0 ]] || die "$label: did not fail: $( cat "$scratch/out" )"; }
says()      { grep -qF -- "$1" "$scratch/out" || die "$label: did not say '$1': $( cat "$scratch/out" )"; }
says_not()  { ! grep -qF -- "$1" "$scratch/out" || die "$label: said '$1': $( cat "$scratch/out" )"; }
holds()     { [[ "$( nodes "$1" )" = "$2" ]] || die "$label: holds $( nodes "$1" ), not $2"; }
head_is()   {
    [[ "$( untrusted_begin "$1" )" = $(( $2 + 1 )) ]] \
        || die "$label: the breadcrumb's head is $(( $( untrusted_begin "$1" ) - 1 )), not $2"
}
fresh_mirror() { rm -rf "$1"; diffmonger init-mirror R="$1" min-duration-between-snapshots=1h; }

zfs get guid "$dataset" >/dev/null 2>/dev/null && zfs destroy -R "$dataset" || :
zfs create -u "$dataset"   # real ZFS snapshots only a dataset that exists
diffmonger init R="$S" encryption=false

# 1. The first session.
label=13 M="$scratch/mirror"
snapshots_to 12
fresh_mirror "$M"
printf 'junk' > "$M/breadcrumb/tmp"
session "$M"
succeeded
holds "$M" "0 4 8 10 11 12 "
head_is "$M" 12
[[ "$( authorised_at "$M" )" = "$( ts "$M" 12 )" ]] || die "$label: A is not ts(12)"
[[ ! -e "$M/breadcrumb/tmp" ]] || die "18: breadcrumb/tmp remains"
says_not "waiting in quarantine"

# 2. Quarantine.
label=2d
snapshots_to 34
budget "$M" 17                  # 8.5h: up to 20
session "$M"
succeeded
holds "$M" "0 8 12 16 24 28 30 32 33 34 "
head_is "$M" 16
[[ "$( authorised_at "$M" )" = "$( ts "$M" 16 )" ]] || die "$label: A is not ts(16)"
says "6 nodes are waiting in quarantine above node 16; the next, node 24, can be trusted"
says_not "incomplete"

label=7 before="$( tree "$M" )"
session "$M"
succeeded
[[ "$before" = "$( tree "$M" )" ]] || die "$label: the mirror changed"
says "the next, node 24,"

label=2 present="$( nodes "$M" )"
budget "$M" 29                  # 14.5h from 16: up to 30
session "$M"
succeeded
head_is "$M" 30
expected="" alive30=" $( alive 30 )"
for n in $present; do
    [[ $n -gt 30 || "$alive30" == *" $n "* ]] && expected+="$n "
done
holds "$M" "$expected"
says "the next, node 32,"

# 3. A complete state, then the leftovers of an interrupted prune.
label=3 backup="$scratch/backup"
snapshots_to 64
cp -a "$M" "$backup"
budget "$M" 200
session "$M"
succeeded
head_is "$M" 64
holds "$M" "$( alive 64 )"
says_not "warning"
says_not "waiting in quarantine"

label=11c
for n in $( nodes "$backup" ); do
    [[ -d "$M/snapshots/$n" ]] || cp -a "$backup/snapshots/$n" "$M/snapshots/$n"
done
[[ "$( nodes "$M" )" != "$( alive 64 )" ]] || die "$label: no leftovers were made"
breadcrumb="$( b2sum < "$M/breadcrumb/cur" )"
session "$M"
succeeded
[[ "$( nodes "$M" )" = "$( alive 64 )" ]] || die "$label: leftovers remain: $( nodes "$M" )"
[[ "$breadcrumb" = "$( b2sum < "$M/breadcrumb/cur" )" ]] || die "$label: the breadcrumb changed"

# 4. A newest node without the whole of its alive-after set (64 without
# 63): nothing is said of it (design.md §9.2).
label=21a W="$scratch/incomplete"
fresh_mirror "$W"
forged "$W" "$S" nodes=0,32,48,56,60,62,64
succeeded
head_is "$W" 64
holds "$W" "0 32 48 56 60 62 64 "
says_not "warning"

label=2c
fresh_mirror "$W"
forged "$W" "$S" nodes=0,32,48,56 no-end
failed
says "the stream was cut off"
[[ -e "$W/breadcrumb/cur" ]] || die "$label: no breadcrumb"
head_is "$W" 56
says_not "warning"

# 5. A damaged breadcrumb head: nothing deleted.
label="14, malformed id" X="$scratch/damaged"
rm -rf "$X"; cp -a "$M" "$X"
cp -a "$backup/snapshots/30" "$X/snapshots/30"     # a leftover
"$file_checksum" append "$X/snapshots/64/id" x
before="$( tree "$X" )"
forged "$X" "$S" nodes=
failed
says "pruning failed"
[[ "$before" = "$( tree "$X" )" ]] || die "$label: the mirror changed"

label="14, head absent"
rm -r "$X/snapshots/64"
before="$( tree "$X" )"
forged "$X" "$S" nodes=63
failed
says "refused: node 63 is not above this mirror's greatest node, 63; and pruning failed: Node 64, the breadcrumb's head, is absent"
[[ "$before" = "$( tree "$X" )" ]] || die "$label: the mirror changed"

zfs destroy -R "$dataset"
rm -rf "$scratch"
echo PASS
exit 0
}
