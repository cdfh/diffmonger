#!/usr/bin/env bash
{

# Regression test: a file of a repository larger than its format allows is
# refused unread (design.md §3; ioutil::tryReadFile()'s max), the message
# naming the file and the bound, and nothing is changed.
#
# On repositories made by init and init-mirror, with node 0 written by hand
# (no backend command is run, so no dataset is needed), each file one byte
# over its bound, a record's bound and its 16-byte checksum (design.md §3):
# 1 MiB (repositoryFileMaxSize) for an id, initargs, mirror-config and
# incomplete-repository; the largest key slot for a file given as
# keyslot-file=.
#
# 1. An id: list-nodes stops below it ({concept:honest-prefix}), exiting 2.
# 2. initargs: list-nodes fails.
# 3. mirror-config: show-mirror-config fails.
# 4. incomplete-repository: list-nodes refuses the repository, its message
#    saying that the file cannot be read.
# 5. keyslot-file=: verify-keyslot fails.
#
# Each says "holds more than <bound> bytes", and the repository is unchanged.
#
# 6. A directory in snapshots/ named by a number above the tree's limit,
#    2^62 - 1, is not a node, as one too large for 64 bits is not (design.md
#    §5.2): list-nodes on an empty repository holding both lists no node and
#    exits 0.
# The bounds on repository-uuid (early-refusals.sh) and breadcrumb/cur
# (breadcrumb.sh) are tested where their messages are.
#
# Shown to fail against a build with no bounds: section 1 (the id read
# whole, then refused as malformed, with another message); and against one
# that takes such a directory for a node: section 6 (list-nodes exited 1,
# "Node overflow: node too big").

set -eo pipefail

warn() { printf "%s\n" "$*" >&2; }
die()  { warn "$@"; exit 1; }

[[ -n "$DIFFMONGER_CMD" && -x "$DIFFMONGER_CMD" ]] \
    || die "DIFFMONGER_CMD=path $0"

D="$DIFFMONGER_CMD"
scratch="$( mktemp -d "$USER-diffmonger.XXXXXXXXXXXX" )"
scratch="$( cd "$scratch" && pwd )"
# Each bound with the checksum that ends the file.
mib=$(( (1 << 20) + 16 ))
slot=$(( 472 + 16 ))   # KeySlot::maxEncodedSize

diffmonger() {
    printf ': diffmonger %s\n' "$*" >&2
    "$D" "$@" || die "cmd failed: diffmonger $*"
}
digest() { find "$1" -type f -exec md5sum {} + | sed "s|  $1/|  |" | sort; }
# oversized <file> <bound>: one byte more than the bound.
oversized() { head -c $(( $2 + 1 )) /dev/zero > "$1"; }
# refused <label> <status> <repository> <bound> <command…>
refused() {
    local label="$1" status="$2" repository="$3" bound="$4"; shift 4
    local before rc=0
    before="$( digest "$repository" )"
    printf ': %s (must fail)\n' "$*" >&2
    "$@" > /dev/null 2> "$scratch/err" < /dev/null || rc=$?
    cat "$scratch/err" >&2
    (( rc == status )) || die "$label: exited $rc, not $status"
    grep -qF "holds more than $bound bytes" "$scratch/err" \
        || die "$label: does not say that the file holds more than $bound bytes"
    [[ "$( digest "$repository" )" = "$before" ]] || die "$label: the repository changed"
}
# fresh <repository>: a repository holding node 0, written by hand, with no
# breadcrumb (a state of R12).
fresh() {
    diffmonger init R="$1" encryption=false
    mkdir "$1/snapshots/0"
    : > "$1/snapshots/0/blob"
}

# 1. An id.
R="$scratch/id"
fresh "$R"
oversized "$R/snapshots/0/id" $mib
refused "1: id" 2 "$R" $mib "$D" list-nodes R="$R"

# 2. initargs.
R="$scratch/initargs"
fresh "$R"
oversized "$R/initargs" $mib
refused "2: initargs" 1 "$R" $mib "$D" list-nodes R="$R"

# 3. mirror-config.
R="$scratch/mirror"
diffmonger init-mirror R="$R" min-duration-between-snapshots=1h
oversized "$R/mirror-config" $mib
refused "3: mirror-config" 1 "$R" $mib "$D" show-mirror-config R="$R"

# 4. incomplete-repository.
R="$scratch/incomplete"
fresh "$R"
oversized "$R/incomplete-repository" $mib
refused "4: incomplete-repository" 1 "$R" $mib "$D" list-nodes R="$R"
grep -qF "holds incomplete-repository" "$scratch/err" \
    || die "4: list-nodes did not refuse the repository as incomplete"

# 5. A file given as keyslot-file=.
printf 'secret' > "$scratch/pw"
oversized "$scratch/keyslot" $slot
refused "5: keyslot-file=" 1 "$scratch/id" $slot \
        "$D" verify-keyslot keyslot-file="$scratch/keyslot" passphrase-fd=file://"$scratch/pw"

# 6. A name in snapshots/ above the tree's limit.
R="$scratch/names"
diffmonger init R="$R" encryption=false
mkdir "$R/snapshots/4611686018427387904" "$R/snapshots/18446744073709551616"
printf ': diffmonger list-nodes R=%s show=all\n' "$R" >&2
rc=0
listed="$( "$D" list-nodes R="$R" show=all )" || rc=$?
(( rc == 0 )) || die "6: list-nodes exited $rc, not 0"
[[ -z "$listed" ]] || die "6: list-nodes listed $listed"

rm -rf "$scratch"
echo PASS
exit 0
}
