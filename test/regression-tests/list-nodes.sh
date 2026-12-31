#!/usr/bin/env bash
{

# Regression test: list-nodes (design.md §8.3).
#
# 0. A breadcrumb whose untrusted_begin names a node that exists, as an
#    interruption leaves between a node's commit rename and the breadcrumb's
#    write: the command ends, listing every node (a discovery that looks for
#    the next node from there can loop forever).
# 1. The table: a header, then one row per node with its timestamp, its
#    backend snapshot's name and its status; show=trusted, quarantined and
#    all; no warnings on a healthy source; nothing changed (scenario 9).
# 2. Nodes above the breadcrumb are quarantined and a node dead at its head
#    is left over: in the table, never in show= (scenarios 28e, 11c's
#    listing). With no breadcrumb, the highest node is the head (13).
# 3. The warnings, each given only by the modes §8.3 says, on standard error
#    only: the trusted set damaged (an absent head; a malformed head id, at
#    which every mode stops, with status 2) (14); a node that cannot be
#    restored. Nothing is said of a node missing that no present node
#    needs (4, 21a).
# 4. A mirror with no source yet lists an empty table; show= takes only its
#    three values.
# 5. A snapshot identifier the driver cannot decode stops every mode below
#    its node, with status 2 ({concept:honest-prefix}); nothing a sender
#    chose reaches the terminal raw.
#
# Shown to fail against scratch builds:
# with leftovers counted as trusted, section 2 ("2: 17 is trusted"); with
# nodes above an absent head not counted as quarantined, section 3 ("3a:
# table: 20 is left over"); with the listing going on
# past an unreadable id, section 5 ("5: printed '0 … 23'"); with status 0
# when it stops, section 3 ("3a: malformed id: exited 0, not 2"); with a
# warning of an incomplete newest state, section 3 ("3c: warned").

set -eo pipefail

# --------------------------
# Basic utilities
# --------------------------
warn() { printf "%s\n" "$*" >&2; }
die()  { warn "$@"; exit 1; }

usage() {
    die "DIFFMONGER_CMD=path DIFFMONGER_DATASET=dataset [TIMEOUT=seconds] $0"
}

# --------------------------
# Required environment checks
# --------------------------
[[ -n "$DIFFMONGER_CMD" && -x "$DIFFMONGER_CMD" ]] || usage
[[ -n "$DIFFMONGER_DATASET" ]] || usage

[[ -z "$TIMEOUT" ]] && TIMEOUT=10

SNAPSHOT_COUNT=3
final_node="$(( SNAPSHOT_COUNT - 1 ))"
dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset"

# --------------------------
# Repositories
# --------------------------
# init creates the repository's directory itself, and refuses one that
# exists (design.md §8.6), so it is named inside a new directory.
repositories="$( mktemp -d "$USER-diffmonger.XXXXXXXXXXXX" )"
[[ -n "$repositories" ]] || die "Could not create a directory for the repositories"
repository="$repositories/repository"
copy="$repositories/copy"

# --------------------------
# Helpers
# --------------------------
diffmonger() {
    printf ': diffmonger %s\n' "$*" >&2
    "$DIFFMONGER_CMD" "$@" || die "cmd failed: diffmonger $*"
}

# Like diffmonger(), but fails the test if the command does not finish in time.
diffmonger_must_finish() {
    printf ': timeout %s diffmonger %s\n' "$TIMEOUT" "$*" >&2
    local rc=0
    timeout "$TIMEOUT" "$DIFFMONGER_CMD" "$@" || rc=$?
    (( rc != 124 )) || die "hung (no exit after ${TIMEOUT}s): diffmonger $*"
    (( rc == 0 )) || die "cmd failed: diffmonger $*"
}

# Files edited by hand get their checksum recomputed (design.md §3), so
# that what is tested is reached past it.
file_checksum="$( cd "$( dirname "${BASH_SOURCE[0]}" )/.." && pwd )/file-checksum"

# Overwrite the breadcrumb's untrusted_begin (its first 8 bytes, little-endian),
# keeping the rest of the file.
set_untrusted_begin() {
    local breadcrumb="$1/breadcrumb/cur"
    { perl -e 'print pack("Q<", $ARGV[0])' "$2"
      tail -c +9 "$breadcrumb"
    } > "$breadcrumb.new"
    mv "$breadcrumb.new" "$breadcrumb"
    "$file_checksum" reseal "$breadcrumb"
}


# --------------------------
# Build a small repository
# --------------------------
zfs get guid "$dataset" >/dev/null 2>/dev/null && zfs destroy -R "$dataset" || :
zfs create -u "$dataset"

diffmonger init R="$repository" encryption=false

for ((i=0; i != SNAPSHOT_COUNT; i++)); do
    diffmonger snapshot R="$repository" dataset="$dataset"
done

# --------------------------
# 0. Make the breadcrumb one node behind
# (as if interrupted after the rename, before the breadcrumb write)
# --------------------------
rm -rf "$copy"
cp -a "$repository" "$copy"
set_untrusted_begin "$copy" "$final_node"

expected_nodes="$( diffmonger util/alive-after node="$final_node" | sort -n )"
actual_nodes="$( diffmonger_must_finish list-nodes R="$copy" show=all | sort -n )"

diff <( printf '%s\n' "$expected_nodes" ) <( printf '%s\n' "$actual_nodes" ) \
    || die "list-nodes differs from alive-after node=$final_node"

# --------------------------
# 1. The table, on a healthy source of 24 snapshots, holding alive-after(23)
#    (0 8 12 16 18 20 21 22 23). Node 17, dead at 20, is kept aside for
#    section 2.
# --------------------------
R="$repositories/source"
diffmonger init R="$R" encryption=false
while [[ ! -d "$R/snapshots/19" ]]; do
    diffmonger snapshot R="$R" dataset="$dataset" > /dev/null
done
cp -a "$R/snapshots/17" "$repositories/node-17"
while [[ ! -d "$R/snapshots/23" ]]; do
    diffmonger snapshot R="$R" dataset="$dataset" > /dev/null
done

alive23="0 8 12 16 18 20 21 22 23 "
[[ "$( "$DIFFMONGER_CMD" util/alive-after node=23 | sort -n | tr '\n' ' ' )" = "$alive23" ]] \
    || die "alive-after(23) is not $alive23"

tree() {
    ( cd "$1" && find . \( -type d -printf '%p/\n' -o -printf '%p %s\n' \) | sort \
          && find . -type f -exec md5sum {} + | sort ) | md5sum
}
# list-nodes on $1 with arguments $2...: stdout in out, stderr in err,
# status in rc.
list() {
    local repository=$1; shift
    rc=0
    "$DIFFMONGER_CMD" list-nodes R="$repository" "$@" > "$repositories/out" \
        2> "$repositories/err" || rc=$?
    out="$( cat "$repositories/out" )" err="$( cat "$repositories/err" )"
}
ok()        { (( rc == 0 )) || die "$label: exited $rc: $err"; }
partial()   { (( rc == 2 )) || die "$label: exited $rc, not 2: $err"; }
shows()     { [[ "$( tr '\n' ' ' <<< "$out" | sed 's/^ $//' )" = "$1" ]] \
                  || die "$label: printed '$out', not '$1'"; }
no_warning(){ [[ -z "$err" ]] || die "$label: warned: $err"; }
warns()     { [[ "$err" == *"$1"* ]] || die "$label: did not warn '$1': $err"; }
row()       { grep -E "^ *$1 " <<< "$out" || die "$label: no row for node $1: $out"; }
status_of() { row "$1" | sed -E 's/^ *[0-9]+ +[^ ]+ +[^ ]+ +//'; }

label=1 before="$( tree "$R" )"
name="$( zfs list -H -t snapshot -o name "$dataset" | sed -nE 's/.*@(diffmonger-23-[0-9a-f]{32})$/\1/p' )"
[[ -n "$name" ]] || die "$label: the dataset holds no snapshot of node 23"
list "$R"; ok; no_warning
[[ "$( head -n1 <<< "$out" )" =~ ^node\ +timestamp\ +snapshot\ +status$ ]] \
    || die "$label: header is '$( head -n1 <<< "$out" )'"
[[ "$( tail -n +2 <<< "$out" | awk '{print $1}' | tr '\n' ' ' )" = "$alive23" ]] \
    || die "$label: rows are not $alive23"
for n in $alive23; do
    [[ "$( status_of "$n" )" = trusted ]] || die "$label: node $n is not trusted"
done
row 23 | grep -qE "^ *23  [0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z  $name  trusted$" \
    || die "$label: row 23 is '$( row 23 )'"
list "$R" show=trusted; ok; no_warning; shows "$alive23"
list "$R" show=quarantined; ok; no_warning; shows ""
list "$R" show=all; ok; no_warning; shows "$alive23"
[[ "$before" = "$( tree "$R" )" ]] || die "$label: list-nodes changed the repository"

# --------------------------
# 2. Quarantined and left over: the head moved back to 20, node 17 put back.
# --------------------------
label=2 C="$repositories/c"
rm -rf "$C"; cp -a "$R" "$C"; set_untrusted_begin "$C" 21
cp -a "$repositories/node-17" "$C/snapshots/17"
list "$C"; ok; no_warning
[[ "$( status_of 17 )" = "left over (to be deleted)" ]] || die "$label: 17 is $( status_of 17 )"
for n in 0 8 12 16 18 20; do
    [[ "$( status_of $n )" = trusted ]] || die "$label: $n is $( status_of $n )"
done
for n in 21 22 23; do
    [[ "$( status_of $n )" = quarantined ]] || die "$label: $n is $( status_of $n )"
done
label="2: show=trusted"; list "$C" show=trusted; ok; no_warning; shows "0 8 12 16 18 20 "
label="2: show=quarantined"; list "$C" show=quarantined; ok; no_warning; shows "21 22 23 "
label="2: show=all"; list "$C" show=all; ok; no_warning; shows "$alive23"

label="2: no breadcrumb" N="$repositories/n"
rm -rf "$N"; cp -a "$R" "$N"; rm "$N/breadcrumb/cur"
cp -a "$repositories/node-17" "$N/snapshots/17"
list "$N"; ok; no_warning
[[ "$( status_of 17 )" = "left over (to be deleted)" ]] || die "$label: 17 is $( status_of 17 )"
[[ "$( status_of 23 )" = trusted ]] || die "$label: 23 is $( status_of 23 )"
list "$N" show=all; ok; shows "$alive23"

# --------------------------
# 3. Warnings.
# --------------------------
# a. The head, 19, absent.
label="3a: table" X="$repositories/x"
rm -rf "$X"; cp -a "$R" "$X"; set_untrusted_begin "$X" 20
damaged="the trusted set is damaged: node 19, the breadcrumb's head, is absent"
list "$X"; ok; warns "$damaged"
for n in 20 21 22 23; do
    [[ "$( status_of $n )" = quarantined ]] || die "$label: $n is $( status_of $n )"
done
label="3a: show=trusted"; list "$X" show=trusted; ok; warns "$damaged"; shows "0 8 12 16 18 "
label="3a: show=all"; list "$X" show=all; ok; warns "$damaged"; shows "$alive23"
label="3a: show=quarantined"; list "$X" show=quarantined; ok; no_warning; shows "20 21 22 23 "

# The head's id malformed: every mode stops below it, with status 2
# (design.md §4.5) and warning 4; those asking for trusted nodes warn that
# the trusted set is damaged.
label="3a: malformed id"
rm -rf "$X"; cp -a "$R" "$X"; "$file_checksum" append "$X/snapshots/23/id" x
stopped="the id of node 23 cannot be read"
list "$X" show=trusted; partial; shows "0 8 12 16 18 20 21 22 "; warns "$stopped"
warns "the trusted set is damaged: the id of node 23, the breadcrumb's head, cannot be read"
list "$X" show=quarantined; partial; shows ""; warns "$stopped"
[[ "$err" != *"trusted set"* ]] || die "$label: show=quarantined warned of the trusted set"
list "$X"; partial; warns "$stopped"
[[ "$( tail -n +2 <<< "$out" | awk '{print $1}' | tr '\n' ' ' )" = "0 8 12 16 18 20 21 22 " ]] \
    || die "$label: the table holds $out"

# b. Node 22, on 23's Fenwick path, removed, with 21 to 23 quarantined.
label="3b"
rm -rf "$X"; cp -a "$C" "$X"; rm -r "$X/snapshots/17" "$X/snapshots/22"
cannot="node 23 cannot be restored: its Fenwick path lacks 22"
list "$X" show=quarantined; ok; warns "$cannot"; shows "21 23 "
list "$X" show=trusted; ok; no_warning
list "$X"; ok; warns "$cannot"

# c. Node 21, alive at 23 but on no Fenwick path of a present node, removed.
label="3c"
rm -rf "$X"; cp -a "$R" "$X"; rm -r "$X/snapshots/21"
list "$X"; ok; no_warning
list "$X" show=all; ok; no_warning; shows "0 8 12 16 18 20 22 23 "
list "$X" show=quarantined; ok; no_warning; shows ""
list "$X" show=trusted; ok; no_warning

# --------------------------
# 5. A forged snapshot identifier ({concept:honest-prefix}), which
#    ingestion carries unchecked: node 21's made one the
#    driver cannot decode (the first byte of its GUID's length changed), with 21
#    to 23 quarantined. Every mode stops below it, status 2. Then node 22's
#    identifier with a name carrying an escape sequence and a backslash,
#    which the ZFS driver refuses: the listing stops there, the name shown
#    escaped in the warning.
# --------------------------
label=5
rm -rf "$X"; cp -a "$C" "$X"; rm -r "$X/snapshots/17"
printf '\xff' | dd of="$X/snapshots/21/id" bs=1 seek=20 conv=notrunc status=none
"$file_checksum" reseal "$X/snapshots/21/id"
stopped="the id of node 21 cannot be read"
for mode in "" show=trusted show=quarantined show=all; do
    list "$X" $mode; partial; warns "$stopped"
done
list "$X" show=all; shows "0 8 12 16 18 20 "
list "$X" show=quarantined; shows ""
list "$X"
[[ "$( tail -n +2 <<< "$out" | awk '{print $1}' | tr '\n' ' ' )" = "0 8 12 16 18 20 " ]] \
    || die "$label: the table holds $out"

label="5: forged name"
rm -rf "$X"; cp -a "$R" "$X"
perl -e '
    local $/; open(my $f, "+<:raw", $ARGV[0]) or die; my $b = <$f>;
    my $n = unpack("V", substr($b, 16, 4));
    my $id = substr($b, 20, $n);
    my $g = unpack("V", substr($id, 0, 4));    # the GUID, then the name
    my $at = 4 + $g;
    my $name = "diffmonger-22-\e[31m\\";
    $id = substr($id, 0, $at) . pack("V", length $name) . $name;
    substr($b, 20, $n) = $id;
    substr($b, 16, 4) = pack("V", length $id);
    seek($f, 0, 0); truncate($f, 0); print $f $b; close $f or die;
' "$X/snapshots/22/id"
"$file_checksum" reseal "$X/snapshots/22/id"
list "$X"; partial
warns 'the id of node 22 cannot be read (Invalid snapshot name: diffmonger-22-\x1b[31m\\)'
[[ "$out$err" != *$'\e'* ]] || die "$label: an escape character reached the terminal"
[[ "$( tail -n +2 <<< "$out" | awk '{print $1}' | tr '\n' ' ' )" = "0 8 12 16 18 20 21 " ]] \
    || die "$label: the table holds $out"

# --------------------------
# 4. A mirror with no source; show= refused.
# --------------------------
label=4 M="$repositories/mirror"
diffmonger init-mirror R="$M" min-duration-between-snapshots=1h
list "$M"; ok; no_warning
[[ "$( wc -l <<< "$out" )" = 1 && "$out" =~ ^node ]] || die "$label: printed '$out'"
list "$M" show=trusted; ok; shows ""
list "$R" show=bogus
(( rc != 0 )) || die "$label: show=bogus accepted"
[[ "$err" == *"show must be trusted, quarantined or all"* ]] || die "$label: $err"

# --------------------------
# Cleanup
# --------------------------
rm -rf "$repositories" || :
zfs destroy -R "$dataset"

printf 'PASS\n' >&2

exit
}
