#!/usr/bin/env bash
{

# Regression test: four refusals made before anything is done.
#
# On an unencrypted repository U and an encrypted one E, each of 6
# snapshots (nodes 0 2 3 4 5), on datasets of their own. Copies are altered; the
# originals are not.
#
# 1. A session key that disagrees with initargs (cryptographic-design.md
#    §2): a copy of U whose node 2 has E's id (a session key, encryption
#    disabled), and a copy of E whose node 2 has U's (none, encryption
#    enabled). restore of node 3 (path 0 2 3) fails, naming node 2 and the
#    corruption, before anything is received: the target dataset is never
#    created. export-repository fails likewise before starting the import:
#    the new repository holds no node and no incomplete-repository.
# 2. repository-uuid read exactly (design.md §3): with a byte added to its
#    record, and its record cut to 8 bytes, each with its checksum
#    recomputed, a new repository's first snapshot, whose backend snapshot
#    it would name (§3.2), fails, naming the file and saying that it holds
#    more than 32 bytes (16 and the checksum), or is not 16 bytes and
#    their checksum, taking no node and no backend snapshot.
# 3. export-repository of a copy of U without node 2, node 3's Fenwick
#    parent (node 5's path, 0 4 5, is whole): refused as corruption (R7),
#    nothing started.
# 4. dataset=-x (a name zfs would read as an option): snapshot and restore
#    refuse it as an invalid dataset name, changing nothing.
#
# Shown to fail against a build without these refusals: section 1 ("1:
# restore of the unencrypted copy: does not say …", having received node
# 0). Sections 2 to 4 checked by hand against it: the longer
# repository-uuid accepted, the shorter one "Unexpected EOF"; the export's
# refusal not called corruption; dataset=-x given to zfs.

set -eo pipefail

warn() { printf "%s\n" "$*" >&2; }
die()  { warn "$@"; exit 1; }

[[ -n "$DIFFMONGER_CMD" && -x "$DIFFMONGER_CMD" && -n "$DIFFMONGER_DATASET" ]] \
    || die "DIFFMONGER_CMD=path DIFFMONGER_DATASET=dataset $0"

D="$DIFFMONGER_CMD"
dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset"
edataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset2"
target="$DIFFMONGER_DATASET/diffmonger-temporary-restored"
scratch="$( mktemp -d "$USER-diffmonger.XXXXXXXXXXXX" )"
scratch="$( cd "$scratch" && pwd )"
U="$scratch/unencrypted"
E="$scratch/encrypted"
pw="$scratch/pw"

diffmonger() {
    printf ': diffmonger %s\n' "$*" >&2
    "$D" "$@" || die "cmd failed: diffmonger $*"
}
destroy() { zfs list -H -o name "$1" > /dev/null 2>&1 && zfs destroy -R "$1" || :; }
absent()  { ! zfs list -H -o name "$1" > /dev/null 2>&1; }
snapshots_of() {
    zfs list -H -t snapshot -o name "$1" | sed -nE 's/.*@diffmonger-([0-9]+)-.*/\1/p' \
        | sort -n | tr '\n' ' '
}
nodes() { ls "$1/snapshots" | sort -n | tr '\n' ' '; }

# refused <label> <message> <command…>: the command exits 1 saying message.
refused() {
    local label="$1" message="$2"; shift 2
    printf ': %s (must fail)\n' "$*" >&2
    local rc=0
    "$@" > /dev/null 2> "$scratch/err" < /dev/null || rc=$?
    (( rc == 1 )) || die "$label: exited $rc, not 1: $( cat "$scratch/err" )"
    grep -qF -- "$message" "$scratch/err" \
        || die "$label: does not say \"$message\": $( cat "$scratch/err" )"
}

for d in "$dataset" "$edataset" "$target"; do destroy "$d"; zfs create -u "$d"; done
destroy "$target"

diffmonger init R="$U" encryption=false
printf secret > "$pw"
"$D" create-repository-key name=k opslimit=1 memlimit=8K new-passphrase-fd=file://"$pw" \
    | diffmonger init R="$E"
for (( i = 0; i != 6; i++ )); do
    diffmonger snapshot R="$U" dataset="$dataset" > /dev/null
    diffmonger snapshot R="$E" dataset="$edataset" > /dev/null
done
[[ "$( nodes "$U" )" = "0 2 3 4 5 " && "$( nodes "$E" )" = "0 2 3 4 5 " ]] \
    || die "setup: U holds $( nodes "$U" ), E $( nodes "$E" )"

# --------------------------
# 1. A session key that disagrees with initargs.
# --------------------------
cp -a "$U" "$scratch/u-keyed"
cp "$E/snapshots/2/id" "$scratch/u-keyed/snapshots/2/id"
cp -a "$E" "$scratch/e-keyless"
cp "$U/snapshots/2/id" "$scratch/e-keyless/snapshots/2/id"

refused "1: restore of the unencrypted copy" \
        "the id of node 2 holds a session key, but encryption is disabled" \
        "$D" restore R="$scratch/u-keyed" node=3 dataset="$target"
absent "$target" || die "1: restore of the unencrypted copy created the dataset"
refused "1: restore of the encrypted copy" \
        "the id of node 2 holds no session key, but encryption is enabled" \
        "$D" restore R="$scratch/e-keyless" node=3 dataset="$target" passphrase-fd=file://"$pw"
absent "$target" || die "1: restore of the encrypted copy created the dataset"

diffmonger init R="$scratch/new" encryption=false
refused "1: export of the unencrypted copy" \
        "the id of node 2 holds a session key, but encryption is disabled" \
        "$D" export-repository R="$scratch/u-keyed" \
        cmd="$D" =snapshot-import =R="$scratch/new" =dataset="$target"
[[ -z "$( nodes "$scratch/new" )" && ! -e "$scratch/new/incomplete-repository" ]] \
    || die "1: the export started: the new repository holds $( nodes "$scratch/new" )"
absent "$target" || die "1: the export created the dataset"

# --------------------------
# 2. repository-uuid read exactly.
# --------------------------
file_checksum="$( cd "$( dirname "${BASH_SOURCE[0]}" )/.." && pwd )/file-checksum"
diffmonger init R="$scratch/empty" encryption=false
cp -a "$scratch/empty" "$scratch/long"
{ "$file_checksum" record "$scratch/empty/repository-uuid"; printf x; } > "$scratch/long/repository-uuid"
"$file_checksum" seal "$scratch/long/repository-uuid"
cp -a "$scratch/empty" "$scratch/short"
"$file_checksum" record "$scratch/empty/repository-uuid" | head -c 8 > "$scratch/short/repository-uuid"
"$file_checksum" seal "$scratch/short/repository-uuid"
before="$( snapshots_of "$dataset" )"
for copy in long short; do
    if [[ $copy = long ]]; then
        message="repository-uuid): it holds more than 32 bytes"
    else
        message="repository-uuid is not 16 bytes and their checksum"
    fi
    refused "2: snapshot, repository-uuid $copy" "$message" \
            "$D" snapshot R="$scratch/$copy" dataset="$dataset"
    [[ -z "$( nodes "$scratch/$copy" )" ]] \
        || die "2: $copy: the copy holds $( nodes "$scratch/$copy" )"
    [[ "$( snapshots_of "$dataset" )" = "$before" ]] \
        || die "2: $copy: the dataset holds $( snapshots_of "$dataset" )"
done

# --------------------------
# 3. An absent Fenwick parent: corruption.
# --------------------------
cp -a "$U" "$scratch/no-parent"
rm -r "$scratch/no-parent/snapshots/2"
diffmonger init R="$scratch/new2" encryption=false
refused "3: export" \
        "is present but its Fenwick parent 2 is not: the repository is corrupt (invariant R7)" \
        "$D" export-repository R="$scratch/no-parent" \
        cmd="$D" =snapshot-import =R="$scratch/new2" =dataset="$target"
[[ -z "$( nodes "$scratch/new2" )" ]] || die "3: the export started"

# --------------------------
# 4. A dataset name beginning with '-'.
# --------------------------
digest() { find "$1" -type f -exec md5sum {} + | sed "s|  $1/|  |" | sort; }
before_u="$( digest "$U" )"
refused "4: snapshot" "Invalid dataset name: -x" "$D" snapshot R="$U" dataset=-x
refused "4: restore" "Invalid dataset name: -x" "$D" restore R="$U" dataset=-x
[[ "$( digest "$U" )" = "$before_u" ]] || die "4: the repository changed"
[[ "$( snapshots_of "$dataset" )" = "$before" ]] || die "4: the dataset changed"

for d in "$dataset" "$edataset" "$target"; do destroy "$d"; done
rm -rf "$scratch"
echo PASS
exit 0
}
