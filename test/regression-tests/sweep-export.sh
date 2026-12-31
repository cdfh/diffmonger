#!/usr/bin/env bash
{

# Sweep test: export-repository into a new repository, its snapshot-imports
# killed, or a call made to fail with EIO, at each change they make to the
# new repository and at each child they start, counted across the imports
# (test/interrupt.sh; design/testing.md §4), against design.md
# §8.5, "What an interruption leaves". The source holds nodes 0 1 2, all
# replayed: 2's receive rolls the dataset back to 0, destroying 1 (§8.5
# step 3). After each point, the export has failed, and:
#
# - if the new repository holds incomplete-repository, every command
#   refuses it (list-nodes, and an export into it again, which changes
#   nothing); the repository and its dataset are deleted, and the
#   repository made again with init, as the user would (§4.6);
# - if it holds no node, the dataset was never created;
# - otherwise the export is complete, and verify passes.
#
# Then the export, run again unless complete, succeeds: the new repository
# holds 0 1 2 with the breadcrumb at 2, verify passes, and its dataset holds
# 2's Fenwick path, 0 2. Swept by kills and by failures: 180 points, about
# 35 s against the fake (each point runs the export twice).
#
# Shown to fail against a scratch build of
# snapshot-import removing incomplete-repository before finishing the last
# node: "k=75 of 81: fsync .: the breadcrumb is at 1, not 2".

set -eo pipefail

warn() { printf "%s\n" "$*" >&2; }
die()  { warn "$@"; exit 1; }

[[ -n "$DIFFMONGER_CMD" && -x "$DIFFMONGER_CMD" && -n "$DIFFMONGER_DATASET" ]] \
    || die "DIFFMONGER_CMD=path DIFFMONGER_DATASET=dataset $0"

D="$DIFFMONGER_CMD"
dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset"
imported="$DIFFMONGER_DATASET/diffmonger-temporary-imported"
scratch="$( mktemp -d "$PWD/$USER-diffmonger.XXXXXXXXXXXX" )"
S="$scratch/source" N="$scratch/new"
. "$( dirname "${BASH_SOURCE[0]}" )/../interrupt.sh"
interrupt_build "$scratch"
export INTERRUPT_UNDER="$N"

diffmonger() { "$D" "$@" > /dev/null || die "cmd failed: diffmonger $*"; }
destroy()    { zfs list -H -o name "$1" > /dev/null 2>&1 && zfs destroy -R "$1" || :; }
exists()     { zfs list -H -o name "$1" > /dev/null 2>&1; }
nodes()      { ls "$1/snapshots" | sort -n | tr '\n' ' '; }
head_of()    { echo $(( $( od -An -tu8 -N8 "$1/breadcrumb/cur" | tr -d ' ' ) - 1 )); }
backend()    { zfs list -H -t snapshot -o name "$1" \
                   | sed -nE 's/.*@diffmonger-([0-9]+)-.*/\1/p' | sort -n | tr '\n' ' '; }
fingerprint() { ( cd "$1" && find . \( -type d -printf '%p/\n' -o -printf '%p %s\n' \) | sort ); }

# The source, made once (the export only reads it), and a new repository
# with no dataset, made afresh.
fresh_target() {
    destroy "$imported"
    rm -rf "$N"
    diffmonger init R="$N" encryption=false
}
setup() {
    if [[ ! -d "$S" ]]; then
        destroy "$dataset"
        diffmonger init R="$S" encryption=false
        zfs create -u "$dataset"
        for (( i = 0; i != 3; i++ )); do diffmonger snapshot R="$S" dataset="$dataset"; done
    fi
    fresh_target
}

# export_into <cmd's elements up to diffmonger>
export_into() {
    timeout -k 5 120 "$D" export-repository R="$S" cmd="$@" =snapshot-import =R="$N" \
        =dataset="$imported" > /dev/null 2>&1
}
swept() { export_into env =LD_PRELOAD="$INTERRUPT_LIBRARY" ="$D"; }

recovered() {
    local p="$interrupt_point" before
    (( interrupt_status != 0 )) || die "$p: the export succeeded despite the interruption"
    (( interrupt_status != 124 )) || die "$p: the export hung"
    if [[ -e "$N/incomplete-repository" ]]; then
        ! "$D" list-nodes R="$N" > /dev/null 2>&1 \
            || die "$p: list-nodes accepted a repository holding incomplete-repository"
        before="$( fingerprint "$N" )"
        ! "$D" export-repository R="$S" cmd="$D" =snapshot-import =R="$N" \
            =dataset="$imported" > /dev/null 2>&1 || die "$p: an export into it again succeeded"
        [[ "$( fingerprint "$N" )" = "$before" ]] || die "$p: an export into it again changed it"
        fresh_target
    elif [[ -z "$( nodes "$N" )" ]]; then
        ! exists "$imported" || die "$p: no node, but the dataset was created"
    fi
    [[ -n "$( nodes "$N" )" ]] || export_into "$D" || die "$p: the export, run again, failed"
    "$D" verify R="$N" > /dev/null 2> "$scratch/err" \
        || die "$p: verify failed: $( cat "$scratch/err" )"
    [[ "$( nodes "$N" )" = "0 1 2 " ]] || die "$p: the new repository holds $( nodes "$N" )"
    [[ "$( head_of "$N" )" = 2 ]] || die "$p: the breadcrumb is at $( head_of "$N" ), not 2"
    [[ "$( backend "$imported" )" = "0 2 " ]] \
        || die "$p: the dataset holds $( backend "$imported" ), not 0 2"
}

for errno in '' EIO; do
    if [[ -n "$errno" ]]; then export INTERRUPT_ERRNO="$errno"; else unset INTERRUPT_ERRNO; fi
    sweep --backend --opens . setup recovered swept
done

rm -rf "$scratch"
destroy "$dataset"
destroy "$imported"
echo PASS
}
