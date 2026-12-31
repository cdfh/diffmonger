#!/usr/bin/env bash
{

# Regression test: trust-all-and-prune (design.md §8.8;
# acceptance-scenarios.md).
#
# A mirror at rate 1h holds the source's state at 12, trusted by its first
# session, and the source's state at 34, waiting in quarantine.
#
# 1. On a copy with mirror-config deleted (§17.1): snapshot refuses the
#    nodes waiting; trust-all-and-prune moves the head to 34, with no
#    quarantine, and deletes what is dead at it, leaving alive-after(34);
#    nothing waits. Then the head restored into a new dataset, snapshot
#    carries on at 35 (scenario 28c).
# 2. On the mirror itself, mirror-config and all: the same.
# 3. The newest node lacking part of its alive-after set (33 removed):
#    nothing warned, exit 0, the head moved (28d).
# 4. No breadcrumb (a first session killed before its pruning, 13): the
#    highest node is the head, and the breadcrumb is written for it.
# 5. The breadcrumb's head absent (14): fails, changing nothing.
# 6. A healthy source whose newest node is its head: nothing changes.
#
# Shown to fail against scratch builds: with a rate of
# one hour, section 1 ("the breadcrumb's head is 12, not 34"); with its
# pruning deleting nothing, section 1 ("holds 0 4 8 10 11 12 … not
# alive-after(34)"); with a warning of an incomplete newest state, section 3
# ("28d: warned").

set -eo pipefail

warn() { printf "%s\n" "$*" >&2; }
die()  { warn "$@"; exit 1; }

[[ -n "$DIFFMONGER_CMD" && -x "$DIFFMONGER_CMD" && -n "$DIFFMONGER_DATASET" ]] \
    || die "DIFFMONGER_CMD=path DIFFMONGER_DATASET=dataset $0"

D="$DIFFMONGER_CMD"
dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset"
restored="$DIFFMONGER_DATASET/diffmonger-temporary-restored"
scratch="$( mktemp -d "$PWD/$USER-diffmonger.XXXXXXXXXXXX" )"
S="$scratch/source" M="$scratch/mirror" X="$scratch/copy"

diffmonger() {
    printf ': diffmonger %s\n' "$*" >&2
    "$D" "$@" || die "cmd failed: diffmonger $*"
}
destroy() { zfs list -H -o name "$1" > /dev/null 2>&1 && zfs destroy -R "$1" || :; }
nodes()   { ls "$1/snapshots" | sort -n | tr '\n' ' '; }
alive()   { "$D" util/alive-after node="$1" | sort -n | tr '\n' ' '; }
digest()  { ( cd "$1" && find . -type f -exec md5sum {} + | sort ); }
head_is() {
    local untrusted_begin; untrusted_begin="$( od -An -tu8 -N8 "$1/breadcrumb/cur" | tr -d ' ' )"
    [[ "$untrusted_begin" = $(( $2 + 1 )) ]] \
        || die "$label: the breadcrumb's head is $(( untrusted_begin - 1 )), not $2"
}
set_untrusted_begin() {
    local breadcrumb="$1/breadcrumb/cur"
    { perl -e 'print pack("Q<", $ARGV[0])' "$2"; tail -c +9 "$breadcrumb"; } > "$breadcrumb.new"
    mv "$breadcrumb.new" "$breadcrumb"
}
snapshots_to() {
    while [[ ! -d "$S/snapshots/$1" ]]; do
        diffmonger snapshot R="$S" dataset="$dataset" > /dev/null
    done
}
# trust-all-and-prune on $1; status in rc, standard error in $scratch/err.
trust() {
    printf ': diffmonger trust-all-and-prune R=%s\n' "$1" >&2
    rc=0
    "$D" trust-all-and-prune R="$1" > /dev/null 2> "$scratch/err" || rc=$?
    err="$( cat "$scratch/err" )"
}
fresh_copy() { rm -rf "$X"; cp -a "$M" "$X"; }

destroy "$dataset"
zfs create -u "$dataset"   # real ZFS snapshots only a dataset that exists
diffmonger init R="$S" encryption=false
snapshots_to 12
diffmonger init-mirror R="$M" min-duration-between-snapshots=1h
diffmonger send R="$S" cmd="$D" =receive =R="$M" 2> /dev/null
snapshots_to 34
diffmonger send R="$S" cmd="$D" =receive =R="$M" 2> /dev/null
[[ "$( nodes "$M" )" = "0 4 8 10 11 12 16 24 28 30 32 33 34 " ]] \
    || die "setup: the mirror holds $( nodes "$M" )"
label=setup head_is "$M" 12

# 1. A copy made a source (28c).
label=28c
fresh_copy; rm "$X/mirror-config"
! "$D" snapshot R="$X" dataset="$restored" 2> "$scratch/err" \
    || die "$label: snapshot accepted nodes waiting"
grep -q "waiting above the breadcrumb" "$scratch/err" || die "$label: $( cat "$scratch/err" )"
trust "$X"
(( rc == 0 )) || die "$label: failed: $err"
head_is "$X" 34
[[ "$( nodes "$X" )" = "$( alive 34 )" ]] || die "$label: holds $( nodes "$X" ), not alive-after(34)"
[[ -z "$( "$D" list-nodes R="$X" show=quarantined )" ]] || die "$label: nodes still wait"
[[ "$err" != *warning* ]] || die "$label: warned: $err"
destroy "$restored"
diffmonger restore R="$X" dataset="$restored" 2> /dev/null
diffmonger snapshot R="$X" dataset="$restored" > /dev/null
[[ "$( nodes "$X" )" = "$( alive 35 )" ]] || die "$label: after snapshot, holds $( nodes "$X" )"

# 2. The mirror itself.
label="on the mirror"
fresh_copy
trust "$X"
(( rc == 0 )) || die "$label: failed: $err"
head_is "$X" 34
[[ "$( nodes "$X" )" = "$( alive 34 )" ]] || die "$label: holds $( nodes "$X" )"

# 3. The newest node without its whole alive-after set (28d).
label=28d
fresh_copy; rm -r "$X/snapshots/33"
trust "$X"
(( rc == 0 )) || die "$label: failed: $err"
[[ "$err" != *warning* ]] || die "$label: warned: $err"
head_is "$X" 34

# 4. No breadcrumb (13).
label=13
fresh_copy; rm "$X/breadcrumb/cur"
trust "$X"
(( rc == 0 )) || die "$label: failed: $err"
head_is "$X" 34
[[ "$( nodes "$X" )" = "$( alive 34 )" ]] || die "$label: holds $( nodes "$X" )"

# 5. The breadcrumb's head absent (14): node 14 never existed.
label=14
fresh_copy; set_untrusted_begin "$X" 15
before="$( digest "$X" )"
trust "$X"
(( rc != 0 )) || die "$label: did not fail"
[[ "$before" = "$( digest "$X" )" ]] || die "$label: the repository changed"

# 6. A healthy source: nothing to trust or delete.
label="healthy source"
before="$( digest "$S" )"
trust "$S"
(( rc == 0 )) || die "$label: failed: $err"
[[ "$before" = "$( digest "$S" )" ]] || die "$label: the repository changed"

destroy "$restored"
zfs destroy -R "$dataset"
rm -rf "$scratch"
echo PASS
exit 0
}
