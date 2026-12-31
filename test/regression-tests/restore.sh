#!/usr/bin/env bash
{

# Regression test: which node restore and export-repository use, and what
# they refuse (design.md §8.4, §8.5).
#
# On a source of 24 snapshots (0 8 12 16 18 20 21 22 23) and copies of it
# altered as each case needs. A restore that works is checked by the
# snapshots the new dataset holds, which must be exactly the node's Fenwick
# path; one that is refused, by its message, the new dataset not existing,
# and the repository unchanged. No message of a refusal names send or
# receive (design.md §8).
#
# 1. A healthy source: no node= restores the head; node=trusted and
#    node=latest are the head; node=N restores N; a node not present is
#    refused, naming it; node= takes only latest, trusted or a whole number.
# 2. Nodes waiting above the breadcrumb (scenarios 4, 28b): with no node=,
#    restore and export fail, naming them with their timestamps and offering
#    node=latest and node=trusted, which work, as does a waiting node named.
# 3. A node left over, dead at the head (11c): refused by both commands.
# 4. No breadcrumb (13): the highest present node is the head.
# 5. The head absent (14): no default, node=trusted refused, the message
#    naming the nodes that can be restored; node=N works. With no node
#    present at all, node=latest is refused the same way.
# 6. A node whose Fenwick path is incomplete (R7 broken): refused.
# 7. {concept:honest-prefix}: an id that cannot be read (its backend
#    identifier undecodable). Above the head, the waiting nodes' message
#    stops at it and node=latest is the node below it; a node whose path
#    avoids it restores; one whose path holds it is refused before anything
#    reaches the backend. Export leaves out a node off N's path that cannot
#    be read, with the nodes depending on it, and exits 2; on N's path, it
#    fails before starting its command.
# 8. One dataset moved between nodes: back to a
#    node whose snapshot it holds, a rollback that also discards a later
#    snapshot of the user's own; forward again; back to a node it lacks, a
#    receive from the base that discards the later snapshots; and to the
#    node it is at. Each leaves exactly the node's Fenwick path. Then onto
#    the source's own dataset, to go back for good: the next snapshot fails,
#    changing nothing, saying that the newest node's snapshot is gone, until
#    discard (scenario 39). And with the snapshot of the next node's Fenwick
#    parent destroyed alone, the next snapshot fails, changing nothing in the
#    repository, saying what to do.
#
# Shown to fail against scratch builds: with leftovers allowed, section 3
# ("3: restore: exited 0"); with an unreadable id off N's path failing the
# export, section 7c ("exited 1, not 2"); with no breadcrumb taking the
# lowest node as the head, section 4; with no node= restoring the head
# though nodes wait, section 2 ("2: restore: exited 0"); with restore
# reading each id only as it receives its node, section 7a (node 0 and
# more received before node 21's id failed); with no rollback, section 8
# ("8: back to 20, held: the dataset holds 0 …@not-diffmonger 16 20 22 23";
# and, with the moves left out, "8: snapshot after the restore: exited 0");
# with a message of snapshot that does not name the cause, section 8 ("does
# not say why"); with node=latest reading an empty optional when no node is
# present, section 5 ("does not say \"node 19, is absent\"").

set -eo pipefail

warn() { printf "%s\n" "$*" >&2; }
die()  { warn "$@"; exit 1; }

usage() {
    die "DIFFMONGER_CMD=path DIFFMONGER_DATASET=dataset $0"
}

[[ -n "$DIFFMONGER_CMD" && -x "$DIFFMONGER_CMD" ]] || usage
[[ -n "$DIFFMONGER_DATASET" ]] || usage

D="$DIFFMONGER_CMD"
dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset"
target="$DIFFMONGER_DATASET/diffmonger-temporary-restored"

repositories="$( mktemp -d "$USER-diffmonger.XXXXXXXXXXXX" )"
[[ -n "$repositories" ]] || die "Could not create a directory for the repositories"
R="$repositories/source"
X="$repositories/copy"

destroy() { zfs list -H -o name "$1" > /dev/null 2>&1 && zfs destroy -R "$1" || :; }
absent()  { ! zfs list -H -o name "$1" > /dev/null 2>&1; }
# The node numbers of a dataset's snapshots, in increasing order.
snapshots_of() {
    zfs list -H -t snapshot -o name "$1" | sed 's/.*@diffmonger-\([0-9]*\)-.*/\1/' \
        | sort -n | tr '\n' ' '
}
path_of() { "$D" util/fenwick-path node="$1" | sort -n | tr '\n' ' '; }
digest()  { ( cd "$1" && find . -type f -exec md5sum {} + | sort ); }

# Files edited by hand get their checksum recomputed (design.md §3), so
# that what is tested is reached past it.
file_checksum="$( cd "$( dirname "${BASH_SOURCE[0]}" )/.." && pwd )/file-checksum"
# Overwrite the breadcrumb's untrusted_begin (its first 8 bytes,
# little-endian), keeping the rest.
set_untrusted_begin() {
    local breadcrumb="$1/breadcrumb/cur"
    { perl -e 'print pack("Q<", $ARGV[0])' "$2"; tail -c +9 "$breadcrumb"; } > "$breadcrumb.new"
    mv "$breadcrumb.new" "$breadcrumb"
    "$file_checksum" reseal "$breadcrumb"
}
# A backend identifier the driver cannot decode: a byte of its driver
# identity changed (as list-nodes.sh section 5).
unreadable() {
    printf '\xff' | dd of="$1/snapshots/$2/id" bs=1 seek=20 conv=notrunc status=none
    "$file_checksum" reseal "$1/snapshots/$2/id"
}
fresh_copy() { rm -rf "$X"; cp -a "$R" "$X"; }

# restored <label> <repository> <node> <arguments…>: restore works, into a
# new dataset, and leaves it holding exactly the node's Fenwick path.
restored() {
    local label="$1" repo="$2" node="$3"; shift 3
    destroy "$target"
    printf ': diffmonger restore R=%s %s\n' "$repo" "$*" >&2
    "$D" restore R="$repo" dataset="$target" "$@" > /dev/null 2> "$repositories/err" \
        || die "$label: failed: $( cat "$repositories/err" )"
    [[ "$( snapshots_of "$target" )" = "$( path_of "$node" )" ]] \
        || die "$label: the dataset holds $( snapshots_of "$target" ), not node $node's path"
}

# moved <label> <node>: restore works onto the dataset already restored,
# and leaves it holding exactly the node's Fenwick path.
moved() {
    local label="$1" node="$2"
    printf ': diffmonger restore R=%s node=%s, onto the dataset restored before\n' "$R" "$node" >&2
    "$D" restore R="$R" dataset="$target" node="$node" > /dev/null 2> "$repositories/err" \
        || die "$label: failed: $( cat "$repositories/err" )"
    [[ "$( snapshots_of "$target" )" = "$( path_of "$node" )" ]] \
        || die "$label: the dataset holds $( snapshots_of "$target" ), not node $node's path"
}

# refused <label> <message> <command> <repository> <arguments…>: the command
# fails, saying message, changing nothing in the repository, never naming
# send or receive, and creating no dataset. err holds what it said.
refused() {
    local label="$1" message="$2" command="$3" repo="$4"; shift 4
    local before; before="$( digest "$repo" )"
    destroy "$target"
    printf ': diffmonger %s R=%s %s\n' "$command" "$repo" "$*" >&2
    local rc=0
    if [[ "$command" = restore ]]; then
        "$D" restore R="$repo" dataset="$target" "$@" > /dev/null 2> "$repositories/err" || rc=$?
    else
        "$D" export-repository R="$repo" cmd=touch ="$repositories/started" "$@" \
            > /dev/null 2> "$repositories/err" || rc=$?
        [[ ! -e "$repositories/started" ]] || die "$label: export started its command"
    fi
    err="$( cat "$repositories/err" )"
    (( rc == 1 )) || die "$label: exited $rc, not 1: $err"
    [[ "$err" == *"$message"* ]] || die "$label: does not say \"$message\": $err"
    ! grep -qw -e send -e receive "$repositories/err" || die "$label: names send or receive: $err"
    [[ "$before" = "$( digest "$repo" )" ]] || die "$label: the repository changed"
    absent "$target" || die "$label: a dataset was created"
}

# exported <label> <repository> <expected status> <expected nodes> <arguments…>:
# export into a new repository, which then holds exactly the nodes given.
new="$repositories/new"
exported() {
    local label="$1" repo="$2" status="$3" nodes="$4"; shift 4
    rm -rf "$new"; destroy "$target"
    "$D" init R="$new" encryption=false
    printf ': diffmonger export-repository R=%s %s\n' "$repo" "$*" >&2
    local rc=0
    "$D" export-repository R="$repo" cmd="$D" =snapshot-import =R="$new" =dataset="$target" "$@" \
        > /dev/null 2> "$repositories/err" || rc=$?
    err="$( cat "$repositories/err" )"
    (( rc == status )) || die "$label: exited $rc, not $status: $err"
    [[ "$( "$D" list-nodes R="$new" show=all | tr '\n' ' ' )" = "$nodes" ]] \
        || die "$label: the new repository holds $( "$D" list-nodes R="$new" show=all | tr '\n' ' ' )"
}

# --------------------------
# The source: 24 snapshots. Node 17, dead at 20, is kept aside for
# section 3.
# --------------------------
destroy "$dataset"
zfs create -u "$dataset"
"$D" init R="$R" encryption=false
while [[ ! -d "$R/snapshots/19" ]]; do "$D" snapshot R="$R" dataset="$dataset" > /dev/null; done
cp -a "$R/snapshots/17" "$repositories/node-17"
while [[ ! -d "$R/snapshots/23" ]]; do "$D" snapshot R="$R" dataset="$dataset" > /dev/null; done
[[ "$( "$D" list-nodes R="$R" show=all | tr '\n' ' ' )" = "0 8 12 16 18 20 21 22 23 " ]] \
    || die "setup: the source holds $( "$D" list-nodes R="$R" show=all | tr '\n' ' ' )"

# --------------------------
# 1. A healthy source.
# --------------------------
restored "1: no node=" "$R" 23
restored "1: node=trusted" "$R" 23 node=trusted
restored "1: node=latest" "$R" 23 node=latest
restored "1: node=20" "$R" 20 node=20
refused "1: node=3" "Node 3 is not present" restore "$R" node=3
for value in 4x +1 -1 +max latest1; do
    destroy "$target"; rc=0
    "$D" restore R="$R" dataset="$target" node="$value" > /dev/null 2> "$repositories/err" || rc=$?
    (( rc != 0 )) && grep -qF "invalid number: $value" "$repositories/err" \
        || die "1: node=$value: not refused as an invalid number"
    absent "$target" || die "1: node=$value: a dataset was created"
done
exported "1: export" "$R" 0 "0 8 12 16 18 20 21 22 23 "

# --------------------------
# 2. Nodes waiting above the breadcrumb: the head is 16, and 18 20 21 22 23
#    wait (scenario 28b; 4).
# --------------------------
fresh_copy; set_untrusted_begin "$X" 17
for command in restore export-repository; do
    refused "2: $command" "Nodes are waiting above the breadcrumb's head, node 16" "$command" "$X"
    for k in 18 20 21 22 23; do
        grep -qE "^  node $k, [0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z\$" \
            "$repositories/err" || die "2: $command: node $k is not named with its timestamp: $err"
    done
    [[ "$err" == *"node=latest for node 23"* && "$err" == *"node=trusted for node 16"* ]] \
        || die "2: $command: does not offer node=latest and node=trusted: $err"
done
restored "2: node=latest" "$X" 23 node=latest
restored "2: node=trusted" "$X" 16 node=trusted
restored "2: node=21" "$X" 21 node=21
exported "2: export node=trusted" "$X" 0 "0 8 12 16 " node=trusted
exported "2: export node=latest" "$X" 0 "0 8 12 16 18 20 21 22 23 " node=latest

# --------------------------
# 3. A node left over: 17, dead at the head 23, put back (as a mirror's
#    prune interrupted after its breadcrumb write leaves; 11c).
# --------------------------
fresh_copy; cp -a "$repositories/node-17" "$X/snapshots/17"
refused "3: restore" "Node 17 is left over" restore "$X" node=17
refused "3: export" "Node 17 is left over" export-repository "$X" node=17
restored "3: no node=" "$X" 23

# --------------------------
# 4. No breadcrumb: every node trusted, the highest the head (13).
# --------------------------
fresh_copy; rm "$X/breadcrumb/cur"
restored "4: no node=" "$X" 23
restored "4: node=trusted" "$X" 23 node=trusted

# --------------------------
# 5. The head absent: the breadcrumb names 19 (14).
# --------------------------
fresh_copy; set_untrusted_begin "$X" 20
for command in restore export-repository; do
    refused "5: $command" "Nodes that can be restored, to name with node=: 0 8 12 16 18 20 21 22 23." \
        "$command" "$X"
    refused "5: $command node=trusted" "node 19, is absent" "$command" "$X" node=trusted
done
restored "5: node=21" "$X" 21 node=21
fresh_copy; set_untrusted_begin "$X" 20; rm -r "$X/snapshots/"*
for command in restore export-repository; do
    refused "5: $command node=latest, no node" "node 19, is absent" "$command" "$X" node=latest
done

# --------------------------
# 6. Node 22 deleted from outside: 23's Fenwick path is incomplete.
# --------------------------
fresh_copy; rm -r "$X/snapshots/22"
refused "6: restore" "Node 23 cannot be restored: its Fenwick path lacks 22" restore "$X" node=23
refused "6: export" "Node 23 cannot be restored: its Fenwick path lacks 22" \
    export-repository "$X" node=23

# --------------------------
# 7. Ids that cannot be read ({concept:honest-prefix}).
# --------------------------
# 7a. Above the head: 21's, with the head at 16. 23's path (0 16 20 22 23)
#     avoids it.
fresh_copy; set_untrusted_begin "$X" 17; unreadable "$X" 21
refused "7a: restore" "the id of node 21 cannot be read" restore "$X"
[[ "$err" == *"node 18, "* && "$err" == *"node 20, "* && "$err" != *"node 22, "* ]] \
    || die "7a: the waiting nodes named are not 18 and 20: $err"
[[ "$err" == *"node=latest for node 20"* ]] || die "7a: node=latest is not offered as 20: $err"
restored "7a: node=latest" "$X" 20 node=latest
restored "7a: node=23" "$X" 23 node=23
refused "7a: node=21" "Cannot restore node 21: the id of node 21 cannot be read" restore "$X" node=21

# 7b. On the path, below the head: 16's. Nothing reaches the backend,
#     although node 0 comes first.
fresh_copy; unreadable "$X" 16
refused "7b: restore" "Cannot restore node 23: the id of node 16, on its Fenwick path, cannot be read" \
    restore "$X"
refused "7b: export" "the id of node 16, on its Fenwick path, cannot be read" \
    export-repository "$X" node=23

# 7c. Off N's path: 8's, on which 12 depends. Export to 23 leaves both out
#     and exits 2; to 0, below 8, it is complete.
fresh_copy; unreadable "$X" 8
exported "7c: export" "$X" 2 "0 16 18 20 21 22 23 " node=23
[[ "$err" == *"nodes left out of the export: 8 12."* && "$err" == *"The id of node 8 cannot be read"* ]] \
    || die "7c: does not name what it left out: $err"
exported "7c: export to 0" "$X" 0 "0 " node=0

# --------------------------
# 8. One dataset moved between nodes.
# --------------------------
restored "8: 23" "$R" 23
zfs snapshot "$target@not-diffmonger"
moved "8: back to 20, held" 20
moved "8: forward to 23" 23
moved "8: back to 21, not held" 21
moved "8: to 21, where it is" 21

# The snapshot of 16, the Fenwick parent of 24, destroyed alone, in a dataset
# restored to 23, which could be carried on from until then.
restored "8: 23 again" "$R" 23
name="$( zfs list -H -t snapshot -o name "$target" | grep "@diffmonger-16-" )"
zfs destroy "$name"
before="$( digest "$R" )"; rc=0
"$D" snapshot R="$R" dataset="$target" > /dev/null 2> "$repositories/err" || rc=$?
err="$( cat "$repositories/err" )"
(( rc == 1 )) || die "8: snapshot without 16's: exited $rc, not 1: $err"
[[ "$err" == *"Node 24 cannot be taken: the backend snapshot of its Fenwick parent, node 16"* \
       && "$err" == *"restore the newest node into a new dataset"* ]] \
    || die "8: snapshot without 16's: does not say why: $err"
[[ "$before" = "$( digest "$R" )" && "$( snapshots_of "$target" )" = "0 20 22 23 " ]] \
    || die "8: snapshot without 16's changed something"

# Onto the source's own dataset.
"$D" restore R="$R" dataset="$dataset" node=12 > /dev/null 2> "$repositories/err" \
    || die "8: restore onto the source's dataset failed: $( cat "$repositories/err" )"
before="$( digest "$R" )"; rc=0
"$D" snapshot R="$R" dataset="$dataset" > /dev/null 2> "$repositories/err" || rc=$?
err="$( cat "$repositories/err" )"
(( rc == 1 )) || die "8: snapshot after the restore: exited $rc, not 1: $err"
[[ "$err" == *"does not hold the backend snapshot of node 23 "* && "$err" == *"discard"* ]] \
    || die "8: snapshot after the restore: does not say why: $err"
[[ "$before" = "$( digest "$R" )" ]] || die "8: snapshot after the restore changed the repository"
"$D" discard R="$R" after=12 dataset="$dataset" > /dev/null 2>&1 || die "8: discard failed"
"$D" snapshot R="$R" dataset="$dataset" > /dev/null 2> "$repositories/err" \
    || die "8: snapshot after the discard: $( cat "$repositories/err" )"
[[ "$( "$D" list-nodes R="$R" show=all | tail -n1 )" = 13 ]] \
    || die "8: the snapshot after the discard is not node 13"

destroy "$target"
zfs destroy -R "$dataset"
rm -rf "$repositories"
echo PASS
exit 0
}
