#!/usr/bin/env bash
{

# Sweep test: the key commands that write files (cryptographic-design.md
# §3, §4), killed, or a call made to fail with EIO, at each change they
# make to the files under test and at each child they start
# (test/interrupt.sh; design/testing.md §4). An injected
# failure must make the run fail. Each section, swept by kills and by
# failures:
#
# 1. create-repository-key with keyslot-copy=, its keys given to init by cmd= (a
#    partial file; then the key handed over, the fork of cmd; then a rename
#    that replaces nothing): after each point, the copy is absent, or it is
#    whole, opened by its passphrase, and the key was handed over: init
#    made the repository, and the copy's secret is that repository's
#    (verify-keyslot). A partial file may be left beside it (§3). If absent,
#    the command run again, into no repository, writes it, whole.
# 2. import-keyslot of a second slot into an encrypted source (design.md
#    §9.2's scratch write): after each point, verify passes and the slot is
#    there or not; if not, imported again; then two live slots.
# 3. retire-keyslot of that second slot: after each point, verify passes
#    and the slot is live or a tombstone; if live, retired again; then one
#    live slot and one tombstone.
#
# create-keyslot's keyslot-copy= is written by the same code, and not swept
# again. 64 points, a few seconds.
#
# Shown to fail against a scratch build that writes the copy in place:
# section 1, at the copy's own write: it does not open as the run left it
# ("… too short to hold its checksum"). That a copy at its name means the
# keys were handed over shown to fail against a build that names the copy
# before it emits the keys: section 1, at the fsync after the rename: it
# does not open a repository made with its keys ("Refusing
# …/place/repository: … does not exist").
#
# The check that each command syncs the repository's directories first
# (--opens) shown to fail against a scratch build that
# never does: "sweep: the command did not begin by syncing repository: 1
# mkdir repository/temporary-file …".

set -eo pipefail

warn() { printf "%s\n" "$*" >&2; }
die()  { warn "$@"; exit 1; }

[[ -n "$DIFFMONGER_CMD" && -x "$DIFFMONGER_CMD" ]] || die "DIFFMONGER_CMD=path $0"

D="$DIFFMONGER_CMD"
scratch="$( mktemp -d "$PWD/$USER-diffmonger.XXXXXXXXXXXX" )"
P="$scratch/place" R="$scratch/place/repository" copy="$scratch/place/keyslot"
. "$( dirname "${BASH_SOURCE[0]}" )/../interrupt.sh"
interrupt_build "$scratch"
mkdir "$P"
export INTERRUPT_UNDER="$P"

fast=( opslimit=1 memlimit=8K )
printf first > "$scratch/pw1"
printf second > "$scratch/pw2"
pw1="file://$scratch/pw1" pw2="file://$scratch/pw2"
"$D" create-repository-key name=first "${fast[@]}" keyslot-copy="$scratch/first.keyslot" \
    new-passphrase-fd="$pw1" > "$scratch/keys" || die "create-repository-key failed"
"$D" create-keyslot from="$scratch/first.keyslot" passphrase-fd="$pw1" name=second "${fast[@]}" \
    keyslot-copy="$scratch/second.keyslot" new-passphrase-fd="$pw2" > "$scratch/slot" \
    || die "create-keyslot failed"
"$D" create-retirement-token from="$scratch/second.keyslot" passphrase-fd="$pw2" \
    > "$scratch/token" || die "create-retirement-token failed"

# The run was stopped as it should be: killed, or failing.
stopped() {
    if [[ -n "$INTERRUPT_ERRNO" ]]; then
        (( interrupt_status != 0 )) || die "$interrupt_point: succeeded despite the failure"
    else
        (( interrupt_status == 137 )) || die "$interrupt_point: exited $interrupt_status, not killed"
    fi
}
verified() {
    "$D" verify R="$R" > /dev/null 2> "$scratch/err" \
        || die "$interrupt_point: verify failed $1: $( cat "$scratch/err" )"
}
# The number of live slots and of tombstones, "<live> <tombstones>".
slots() {
    local records; records="$( "$D" list-keyslots R="$R" nullsep=true | tr '\0' '\n' )"
    echo "$( grep -cx slot <<< "$records" ) $( grep -cx tombstone <<< "$records" )"
}

# 1. create-repository-key.
no_copy() { rm -rf "$R" "$copy" "$copy".partial-*; }
create=( "$D" create-repository-key name=first "${fast[@]}" keyslot-copy="$copy"
         new-passphrase-fd="$pw1" cmd="$D" =init =R="$R" )
swept_create() { interrupted "${create[@]}" > /dev/null 2>&1; }
# The copy opens, and its secret is the repository's that init made.
opens() {
    "$D" verify-keyslot R="$R" keyslot-file="$copy" passphrase-fd="$pw1" 2> "$scratch/err" \
        | grep -q "opens; its secret is this repository's" \
        || die "$interrupt_point: the copy does not open a repository made with its keys," \
               "$1: $( cat "$scratch/err" )"
}
created() {
    stopped
    if [[ -e "$copy" ]]; then
        opens "as the run left it"
    else
        no_copy
        "${create[@]}" > /dev/null 2> "$scratch/err" \
            || die "$interrupt_point: run again, it failed: $( cat "$scratch/err" )"
        opens "once written again"
    fi
}

# 2. import-keyslot.
one_slot() {
    rm -rf "$R"
    "$D" init R="$R" < "$scratch/keys" > /dev/null 2>&1 || die "setup: init failed"
}
swept_import() { interrupted "$D" import-keyslot R="$R" < "$scratch/slot" > /dev/null 2>&1; }
imported() {
    local now
    stopped
    verified "on what the run left"
    now="$( slots )"
    case "$now" in
        "1 0") "$D" import-keyslot R="$R" < "$scratch/slot" > /dev/null 2> "$scratch/err" \
                   || die "$interrupt_point: imported again, it failed: $( cat "$scratch/err" )" ;;
        "2 0") ;;
        *) die "$interrupt_point: live slots and tombstones: $now" ;;
    esac
    verified "after the import"
    [[ "$( slots )" = "2 0" ]] || die "$interrupt_point: live slots and tombstones: $( slots )"
}

# 3. retire-keyslot.
two_slots() {
    one_slot
    "$D" import-keyslot R="$R" < "$scratch/slot" > /dev/null 2>&1 || die "setup: import failed"
}
swept_retire() { interrupted "$D" retire-keyslot R="$R" < "$scratch/token" > /dev/null 2>&1; }
retired() {
    local now
    stopped
    verified "on what the run left"
    now="$( slots )"
    case "$now" in
        "2 0") "$D" retire-keyslot R="$R" < "$scratch/token" > /dev/null 2> "$scratch/err" \
                   || die "$interrupt_point: retired again, it failed: $( cat "$scratch/err" )" ;;
        "1 1") ;;
        *) die "$interrupt_point: live slots and tombstones: $now" ;;
    esac
    verified "after the retirement"
    [[ "$( slots )" = "1 1" ]] || die "$interrupt_point: live slots and tombstones: $( slots )"
}

for errno in '' EIO; do
    if [[ -n "$errno" ]]; then export INTERRUPT_ERRNO="$errno"; else unset INTERRUPT_ERRNO; fi
    sweep no_copy created swept_create
    sweep --opens repository one_slot imported swept_import
    sweep --opens repository two_slots retired swept_retire
done

rm -rf "$scratch"
echo PASS
}
