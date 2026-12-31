#!/usr/bin/env bash
{

# Regression test: snapshot-import's step 1 refuses, changing nothing, a
# node that would break an invariant (design.md §8.5 step 1;
# repository-invariants.md R5, R11).
#
# A source of 3 snapshots (nodes 0 1 2), and two copies of it with node 2's
# timestamp changed in its id (bytes 8–15, the i64 of nanoseconds since the
# epoch, design.md §3.2): equal to node 1's, and the epoch, below it. Export
# reads the timestamp from id and sends it in each header, so the copies
# stand for a header that breaks R11 as well as for a source that does.
#
# 1. Equal timestamps are allowed: the export of the first copy succeeds,
#    and the new repository holds 0 1 2, node 2 with node 1's timestamp.
# 2. A timestamp below: the export of the second copy fails at node 2, whose
#    import refuses, saying why, before it receives anything. The new
#    repository holds nodes 0 and 1 and incomplete-repository, and its
#    dataset holds snapshots of 0 and 1 only.
# 3. A breadcrumb whose head is gone (R5), which only outside interference
#    makes: the source exported through a command that, once node 1 is
#    imported, moves node 1, the breadcrumb's head, out of the new
#    repository before running the import of node 2 (whose Fenwick parent,
#    node 0, is present). The import of node 2 refuses, as corrupt, before
#    it receives anything: the new repository holds node 0 and
#    incomplete-repository, and its dataset snapshots of 0 and 1 only.
#
# Shown to fail against a build that does not compare the timestamps:
# section 2 ("2: the export succeeded"); and against one that checks the
# breadcrumb for node 0 only: section 3 ("3: the export succeeded").

set -eo pipefail

warn() { printf "%s\n" "$*" >&2; }
die()  { warn "$@"; exit 1; }

[[ -n "$DIFFMONGER_CMD" && -x "$DIFFMONGER_CMD" && -n "$DIFFMONGER_DATASET" ]] \
    || die "DIFFMONGER_CMD=path DIFFMONGER_DATASET=dataset $0"

D="$DIFFMONGER_CMD"
dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset"
equal_dataset="$DIFFMONGER_DATASET/diffmonger-temporary-exported"
below_dataset="$DIFFMONGER_DATASET/diffmonger-temporary-exported-below"
gone_dataset="$DIFFMONGER_DATASET/diffmonger-temporary-exported-gone"
scratch="$( mktemp -d "$USER-diffmonger.XXXXXXXXXXXX" )"
scratch="$( cd "$scratch" && pwd )"
R="$scratch/source"

diffmonger() {
    printf ': diffmonger %s\n' "$*" >&2
    "$D" "$@" || die "cmd failed: diffmonger $*"
}
destroy() { zfs list -H -o name "$1" > /dev/null 2>&1 && zfs destroy -R "$1" || :; }
snapshots_of() {
    zfs list -H -t snapshot -o name "$1" | sed -nE 's/.*@diffmonger-([0-9]+)-.*/\1/p' \
        | sort -n | tr '\n' ' '
}
nodes() { ls "$1/snapshots" | sort -n | tr '\n' ' '; }
# timestamp <repository> <node>: the 8 bytes of the node's timestamp, in hex.
timestamp() { od -An -tx1 -j8 -N8 "$1/snapshots/$2/id" | tr -d ' \n'; }
# set_timestamp <repository> <node> <8 bytes as \x escapes>, the id's
# checksum recomputed (design.md §3).
file_checksum="$( cd "$( dirname "${BASH_SOURCE[0]}" )/.." && pwd )/file-checksum"
set_timestamp() {
    printf "$3" | dd of="$1/snapshots/$2/id" bs=1 seek=8 count=8 conv=notrunc status=none
    "$file_checksum" reseal "$1/snapshots/$2/id"
}

for d in "$dataset" "$equal_dataset" "$below_dataset" "$gone_dataset"; do destroy "$d"; done
zfs create -u "$dataset"

diffmonger init R="$R" encryption=false
for (( i = 0; i != 3; i++ )); do diffmonger snapshot R="$R" dataset="$dataset"; done
[[ "$( nodes "$R" )" = "0 1 2 " ]] || die "setup: the source holds $( nodes "$R" )"

# Export reads only the repository, not the dataset, so copies will do.
cp -a "$R" "$scratch/equal"
cp -a "$R" "$scratch/below"
set_timestamp "$scratch/equal" 2 "$( timestamp "$R" 1 | sed 's/../\\x&/g' )"
[[ "$( timestamp "$scratch/equal" 2 )" = "$( timestamp "$R" 1 )" ]] \
    || die "setup: node 2's timestamp was not set"
set_timestamp "$scratch/below" 2 '\x00\x00\x00\x00\x00\x00\x00\x00'

# --------------------------
# 1. Equal timestamps.
# --------------------------
diffmonger init R="$scratch/equal-new" encryption=false
diffmonger export-repository R="$scratch/equal" \
    cmd="$D" =snapshot-import =R="$scratch/equal-new" =dataset="$equal_dataset" > /dev/null
[[ "$( nodes "$scratch/equal-new" )" = "0 1 2 " ]] \
    || die "1: the new repository holds $( nodes "$scratch/equal-new" )"
[[ "$( timestamp "$scratch/equal-new" 2 )" = "$( timestamp "$R" 1 )" ]] \
    || die "1: node 2 does not have node 1's timestamp"
[[ ! -e "$scratch/equal-new/incomplete-repository" ]] \
    || die "1: the new repository is incomplete"

# --------------------------
# 2. A timestamp below.
# --------------------------
new="$scratch/below-new"
diffmonger init R="$new" encryption=false
printf ': diffmonger export-repository R=%s … (must fail at node 2)\n' "$scratch/below" >&2
rc=0
"$D" export-repository R="$scratch/below" \
    cmd="$D" =snapshot-import =R="$new" =dataset="$below_dataset" \
    > /dev/null 2> "$scratch/err" || rc=$?
cat "$scratch/err" >&2
(( rc != 0 )) || die "2: the export succeeded"
grep -qF "Cannot import node 2: its timestamp, 1970-01-01T00:00:00Z, is below that of node 1" \
    "$scratch/err" || die "2: the import of node 2 did not refuse for R11"
[[ "$( nodes "$new" )" = "0 1 " ]] || die "2: the new repository holds $( nodes "$new" )"
[[ -e "$new/incomplete-repository" ]] || die "2: incomplete-repository is gone"
[[ "$( snapshots_of "$below_dataset" )" = "0 1 " ]] \
    || die "2: the dataset holds $( snapshots_of "$below_dataset" )"

# --------------------------
# 3. A breadcrumb whose head is gone.
# --------------------------
new="$scratch/gone-new"
diffmonger init R="$new" encryption=false
# Run for each node: node 1 is present only once imported, so it is moved
# out before the import of node 2, the breadcrumb then naming it.
cat > "$scratch/remove-head" <<END
#!/usr/bin/env bash
[[ -d "$new/snapshots/1" ]] && mv "$new/snapshots/1" "$scratch/node-1"
exec "$D" "\$@"
END
chmod +x "$scratch/remove-head"
printf ': diffmonger export-repository R=%s … (must fail at node 2)\n' "$R" >&2
rc=0
"$D" export-repository R="$R" \
    cmd="$scratch/remove-head" =snapshot-import =R="$new" =dataset="$gone_dataset" \
    > /dev/null 2> "$scratch/err" || rc=$?
cat "$scratch/err" >&2
(( rc != 0 )) || die "3: the export succeeded"
grep -qF "Cannot import node 2: the breadcrumb names node 1, which is not present" \
    "$scratch/err" || die "3: the import of node 2 did not refuse for R5"
[[ "$( nodes "$new" )" = "0 " ]] || die "3: the new repository holds $( nodes "$new" )"
[[ -e "$new/incomplete-repository" ]] || die "3: incomplete-repository is gone"
[[ "$( snapshots_of "$gone_dataset" )" = "0 1 " ]] \
    || die "3: the dataset holds $( snapshots_of "$gone_dataset" )"

for d in "$dataset" "$equal_dataset" "$below_dataset" "$gone_dataset"; do destroy "$d"; done
rm -rf "$scratch"
echo PASS
exit 0
}
