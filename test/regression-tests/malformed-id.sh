#!/usr/bin/env bash
{

# Regression test: a malformed node `id` never crashes a command that reads
# it (design.md §3.2, "Malformed `id`"). `snapshot` fails with status 1 and a
# message naming the node, and `list-nodes` stops below it with status 2
# ({concept:honest-prefix}).
#
# Shown to fail against a build that trusts a length prefix it reads, and so
# aborts on a garbage one with std::bad_alloc: the first check reports status
# 134. Check 3b, a snapshot identifier with a byte left over, shown to fail
# against a build without the ZFS driver's Deserialiser::finish(), where the
# snapshot succeeds.

set -eo pipefail

# --------------------------
# Basic utilities
# --------------------------
warn() { printf "%s\n" "$*" >&2; }
die()  { warn "$@"; exit 1; }

usage() {
    die "DIFFMONGER_CMD=path DIFFMONGER_DATASET=dataset $0"
}

# --------------------------
# Required environment checks
# --------------------------
[[ -n "$DIFFMONGER_CMD" && -x "$DIFFMONGER_CMD" ]] || usage
[[ -n "$DIFFMONGER_DATASET" ]] || usage

dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset"

# --------------------------
# Repository
# --------------------------
repository="$( mktemp -d -u "$USER-diffmonger.XXXXXXXXXXXX" )"
[[ -n "$repository" ]] || die "Could not choose a repository name"

diffmonger() {
    printf ': diffmonger %s\n' "$*" >&2
    "$DIFFMONGER_CMD" "$@" || die "cmd failed: diffmonger $*"
}

# Runs diffmonger, which must fail with status 1 (not crash) and name node 2.
must_refuse_node_2() {
    printf ': diffmonger %s (must fail, naming node 2)\n' "$*" >&2
    local rc=0 err
    err="$( "$DIFFMONGER_CMD" "$@" 2>&1 >/dev/null )" || rc=$?
    printf '%s\n' "$err" >&2
    (( rc == 1 )) || die "expected status 1, got $rc: diffmonger $*"
    [[ "$err" == *"Node 2"* ]] || die "message does not name node 2: diffmonger $*"
}

# list-nodes show=all, which must stop below node 2 (design.md §1,
# {concept:honest-prefix}): status 2, nodes 0 and 1 listed, node 2 named.
must_stop_below_node_2() {
    printf ': diffmonger list-nodes show=all (must stop below node 2)\n' >&2
    local rc=0 out err
    out="$( "$DIFFMONGER_CMD" list-nodes R="$repository" show=all 2> "$repository.err" )" || rc=$?
    err="$( cat "$repository.err" )"; rm -f "$repository.err"
    printf '%s\n' "$err" >&2
    (( rc == 2 )) || die "list-nodes: expected status 2, got $rc"
    [[ "$( tr '\n' ' ' <<< "$out" )" == "0 1 " ]] || die "list-nodes listed '$out'"
    [[ "$err" == *"node 2 cannot be read"* ]] || die "list-nodes does not name node 2"
}

# Overwrites 4 bytes of a file at an offset with a u32, little-endian.
# Each id edited here gets its checksum recomputed (design.md §3), so that
# what is tested, its decoding, is reached past it.
file_checksum="$( cd "$( dirname "${BASH_SOURCE[0]}" )/.." && pwd )/file-checksum"
put_u32() {
    local file="$1" offset="$2" value="$3"
    perl -e 'print pack("V", $ARGV[0])' "$value" \
        | dd of="$file" bs=1 seek="$offset" conv=notrunc status=none
    "$file_checksum" reseal "$file"
}

# --------------------------
# Three snapshots: nodes 0, 1 and 2 (1 dies at 4)
# --------------------------
zfs get guid "$dataset" >/dev/null 2>/dev/null && zfs destroy -R "$dataset" || :
zfs create -u "$dataset"

diffmonger init R="$repository" encryption=false
for i in 1 2 3; do
    diffmonger snapshot R="$repository" dataset="$dataset"
done

id="$repository/snapshots/2/id"
cp "$id" "$id.orig"

# --------------------------
# 1. The snapshot identifier's length (bytes 16-19: after the node number
#    and the timestamp) set to 2^30, far beyond the file.
# --------------------------
put_u32 "$id" 16 1073741824
must_stop_below_node_2
must_refuse_node_2 snapshot R="$repository" dataset="$dataset"

# --------------------------
# 2. The same length set to the largest u32.
# --------------------------
put_u32 "$id" 16 4294967295
must_stop_below_node_2

# --------------------------
# 3. A well-formed id with a byte left over (design.md §3.2: malformed).
# --------------------------
cp "$id.orig" "$id"
"$file_checksum" append "$id" x
must_stop_below_node_2

# --------------------------
# 3b. A byte left over inside the snapshot identifier (its length one more,
#     and one byte appended to it): malformed. `snapshot` decodes the
#     parent's identifier, so it must fail, changing nothing.
# --------------------------
cp "$id.orig" "$id"
perl -e '
    local $/; open(my $f, "+<:raw", $ARGV[0]) or die; my $b = <$f>;
    my $n = unpack("V", substr($b, 16, 4));
    substr($b, 20 + $n, 0) = "x";
    substr($b, 16, 4) = pack("V", $n + 1);
    seek($f, 0, 0); print $f $b; close $f or die;
' "$id"
"$file_checksum" reseal "$id"
printf ': diffmonger snapshot (must fail: identifier with a byte left over)\n' >&2
rc=0
err="$( "$DIFFMONGER_CMD" snapshot R="$repository" dataset="$dataset" 2>&1 >/dev/null )" || rc=$?
printf '%s\n' "$err" >&2
(( rc == 1 )) || die "expected status 1, got $rc"
[[ "$err" == *"left over"* ]] || die "message does not say bytes are left over"
[[ ! -e "$repository/snapshots/3" ]] || die "node 3 was created"

# --------------------------
# 4. Put back, the repository works again (nothing was changed by the
#    refusals).
# --------------------------
mv "$id.orig" "$id"
diffmonger snapshot R="$repository" dataset="$dataset"
diffmonger list-nodes R="$repository" >/dev/null

# --------------------------
# Cleanup
# --------------------------
rm -rf "$repository" || :
zfs destroy -R "$dataset"

printf 'PASS\n' >&2

exit
}
