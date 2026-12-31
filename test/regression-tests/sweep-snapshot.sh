#!/usr/bin/env bash
{

# Sweep test: the commands that make and change a source, killed, or a call
# made to fail with EIO, at each change they make to the repository and at
# each child they start (test/interrupt.sh;
# design/testing.md §4). An injected failure must make the run
# fail.
#
# init (design.md §8.6, §4.9), of an encrypted repository, swept by kills
# and by failures: after each point, the repository is whole (verify
# passes) and init had only directories left to fsync; or
# every command refuses it as no repository (list-nodes; diffmonger-version
# is renamed into place last, §4.0, §4.9); then deleted, init succeeds.
#
# snapshot (§8.1, §4.2, §4.3): after each point, verify passes on what the
# run left (every invariant holds at every instant); the next snapshot
# succeeds, verify passes, and the repository and the dataset hold
# alive-after(t) or alive-after(t + 1), t being the newest node an
# uninterrupted run leaves, with the breadcrumb at the newest and every
# backend snapshot a node's (invariants S1 to S7). Starting states, swept
# by kills, the first two also by failures:
# 1. A new repository: the first snapshot, node 0, with no breadcrumb
#    before it.
# 2. Nodes 0 to 7: node 8, pruning 5 and then 2.
# 3. As 2, with a snapshot of node 8 killed just before its commit: the
#    next adopts the backend snapshot it left (§8.1 step 6), commits 8 and
#    finishes it, then takes 9 (step 10).
# 4. As 2, with a snapshot of node 8 killed just after its commit: the next
#    finishes 8 (prunes 5 and 2), then takes 9.
#
# 326 points; about 30 s against the fake. On real ZFS the snapshot states
# are made again for each point (--backend; test/interrupt.sh), which took
# about 0.4 s a point when forced on the fake.
#
# Shown to fail against a scratch build whose
# finish_node() writes the breadcrumb before pruning: state 2, "k=23 of 39:
# fsync breadcrumb: the next snapshot failed: … nodes left over, dead at
# the breadcrumb: 2 5".
#
# The check that each command syncs the repository's directories first
# (--opens) shown to fail against a scratch build that
# never does: "sweep: the command did not begin by syncing repository: 1
# mkdir repository/temporary-snapshot …".
#
# interrupt_only_fsyncs_left shown to fail against a build
# whose init writes diffmonger-version in place: "k=26 of 27: fsync
# repository/diffmonger-version: accepted, with more left than to fsync
# directories: fsync repository/diffmonger-version".

set -eo pipefail

warn() { printf "%s\n" "$*" >&2; }
die()  { warn "$@"; exit 1; }

[[ -n "$DIFFMONGER_CMD" && -x "$DIFFMONGER_CMD" && -n "$DIFFMONGER_DATASET" ]] \
    || die "DIFFMONGER_CMD=path DIFFMONGER_DATASET=dataset $0"

D="$DIFFMONGER_CMD"
dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset"
scratch="$( mktemp -d "$PWD/$USER-diffmonger.XXXXXXXXXXXX" )"
R="$scratch/place/repository"
. "$( dirname "${BASH_SOURCE[0]}" )/../interrupt.sh"
interrupt_build "$scratch"
mkdir "$scratch/place"
export INTERRUPT_UNDER="$scratch/place"

diffmonger() { "$D" "$@" > /dev/null || die "cmd failed: diffmonger $*"; }
destroy()    { zfs list -H -o name "$1" > /dev/null 2>&1 && zfs destroy -R "$1" || :; }
nodes()      { ls "$R/snapshots" | sort -n | tr '\n' ' '; }
backend()    { zfs list -H -t snapshot -o name "$dataset" \
                   | sed -nE 's/.*@diffmonger-([0-9]+)-.*/\1/p' | sort -n | tr '\n' ' '; }
alive()      { "$D" util/alive-after node="$1" | sort -n | tr '\n' ' '; }
untrusted_begin() { od -An -tu8 -N8 "$R/breadcrumb/cur" | tr -d ' '; }

# A repository and dataset holding nodes 0 to $1 − 1, made afresh.
taken() {
    destroy "$dataset"
    rm -rf "$R"
    diffmonger init R="$R" encryption=false
    zfs create -u "$dataset"
    for (( i = 0; i != $1; i++ )); do diffmonger snapshot R="$R" dataset="$dataset"; done
}
fresh()  { taken 0; }
eight()  { taken 8; }
# As eight, with a snapshot of node 8 killed $2 changes after its commit,
# whose number a counting run finds.
eight_killed() {
    local k
    eight
    rm -f "$INTERRUPT_REPORT"
    interrupted "$D" snapshot R="$R" dataset="$dataset" > /dev/null
    k="$( interrupt_changes "$INTERRUPT_REPORT" \
              | sed -n 's|^\([0-9]*\) rename repository/temporary-snapshot -> repository/snapshots/8$|\1|p' )"
    [[ -n "$k" ]] || die "setup: no commit of node 8 in a snapshot"
    eight
    rm -f "$INTERRUPT_REPORT"
    ( unset INTERRUPT_ERRNO
      ! INTERRUPT_AT=$(( k + $1 )) interrupted "$D" snapshot R="$R" dataset="$dataset" \
          > /dev/null 2>&1 ) || die "setup: the snapshot was not killed"
}
before_commit() { eight_killed 0; }
after_commit()  { eight_killed 1; }

# The snapshot swept, and what an uninterrupted run leaves as newest node.
swept() { interrupted "$D" snapshot R="$R" dataset="$dataset" > /dev/null 2>&1; }
newest=

# The run was stopped as it should be: killed, or failing.
stopped() {
    if [[ -n "$INTERRUPT_ERRNO" ]]; then
        (( interrupt_status != 0 )) || die "$interrupt_point: succeeded despite the failure"
    else
        (( interrupt_status == 137 )) || die "$interrupt_point: exited $interrupt_status, not killed"
    fi
}

# init.
printf secret > "$scratch/pw"
"$D" create-repository-key name=k opslimit=1 memlimit=8K new-passphrase-fd="file://$scratch/pw" \
    > "$scratch/keys" || die "create-repository-key failed"
no_repository() { rm -rf "$R"; }
swept_init() { interrupted "$D" init R="$R" < "$scratch/keys" > /dev/null 2>&1; }
initialised() {
    stopped
    if ! "$D" verify R="$R" > /dev/null 2>&1; then
        ! "$D" list-nodes R="$R" > /dev/null 2>&1 \
            || die "$interrupt_point: verify refused the repository, but list-nodes accepted it"
        rm -rf "$R"
        "$D" init R="$R" < "$scratch/keys" > /dev/null 2> "$scratch/err" \
            || die "$interrupt_point: init failed: $( cat "$scratch/err" )"
    else
        interrupt_only_fsyncs_left
    fi
    "$D" verify R="$R" > /dev/null 2> "$scratch/err" \
        || die "$interrupt_point: verify failed after init: $( cat "$scratch/err" )"
}

# snapshot.
recovered() {
    local p="$interrupt_point" newest_now
    stopped
    "$D" verify R="$R" > /dev/null 2> "$scratch/err" \
        || die "$p: verify failed on what the run left: $( cat "$scratch/err" )"
    "$D" snapshot R="$R" dataset="$dataset" > /dev/null 2> "$scratch/err" \
        || die "$p: the next snapshot failed: $( cat "$scratch/err" )"
    "$D" verify R="$R" > /dev/null 2> "$scratch/err" \
        || die "$p: verify failed: $( cat "$scratch/err" )"
    newest_now="$( ls "$R/snapshots" | sort -n | tail -n1 )"
    [[ "$newest_now" = "$newest" || "$newest_now" = $(( newest + 1 )) ]] \
        || die "$p: the newest node is $newest_now, not $newest or $(( newest + 1 ))"
    [[ "$( nodes )" = "$( alive "$newest_now" )" ]] \
        || die "$p: nodes $( nodes ), not alive-after($newest_now)"
    [[ "$( backend )" = "$( nodes )" ]] || die "$p: backend holds $( backend ), not $( nodes )"
    [[ "$( untrusted_begin )" = $(( newest_now + 1 )) ]] \
        || die "$p: the breadcrumb's head is $(( $( untrusted_begin ) - 1 )), not $newest_now"
}

unset INTERRUPT_ERRNO
sweep no_repository initialised swept_init
newest=0; sweep --backend --opens repository fresh recovered swept
newest=8; sweep --backend --opens repository eight recovered swept
newest=9; sweep --backend --opens repository before_commit recovered swept
newest=9; sweep --backend --opens repository after_commit recovered swept
export INTERRUPT_ERRNO=EIO
sweep no_repository initialised swept_init
newest=0; sweep --backend --opens repository fresh recovered swept
newest=8; sweep --backend --opens repository eight recovered swept

rm -rf "$scratch"
destroy "$dataset"
echo PASS
}
