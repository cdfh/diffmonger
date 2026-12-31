#!/usr/bin/env bash
{

# Regression test: the checksums (design.md §3, §3.2, §8.1).
#
# Every file of a repository but diffmonger-version and blob, and the
# copy of a key slot that create-repository-key keeps, ends with the BLAKE2b-128 hash
# of the bytes before it, its record ({concept:file-checksum}). Every
# node's `id` record holds the BLAKE2b-256 hash of its `blob` exactly
# as stored, before the checksum that ends its Fenwick parent's `id`
# ({concept:id-chain}): of the backend's stream without encryption, of the ciphertext
# with it. The hashes are checked with b2sum, independently of diffmonger.
# Every node still restores (the `id` parses with nothing left over), and
# verify passes. The copy, one byte changed, is refused as damaged, not
# opened with the passphrase and found wrong (cryptographic-design.md §2).
#
# Shown to fail against builds that write no hash of the blob in `id`, and
# no checksum after a file's record ("snapshots/3/id does not end with its
# record's hash"); and the damaged copy against a scratch build that drops
# its checksum unchecked ("a damaged key slot: does not say so").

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
command -v b2sum >/dev/null || die "b2sum is needed"

dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset"
restored="$DIFFMONGER_DATASET/diffmonger-temporary-restored"

scratch="$( mktemp -d "$USER-diffmonger.XXXXXXXXXXXX" )"
[[ -n "$scratch" ]] || die "Could not create a scratch directory"
printf 'secret' > "$scratch/passphrase"

diffmonger() {
    printf ': diffmonger %s\n' "$*" >&2
    "$DIFFMONGER_CMD" "$@" || die "cmd failed: diffmonger $*"
}

# The last 16 bytes of file $1, in hex.
last16() {
    tail -c 16 "$1" | od -An -tx1 -v | tr -d ' \n'
}

# File $1 ends with the BLAKE2b-128 hash of the bytes before it.
check_file() {
    [[ "$( last16 "$1" )" == "$( head -c -16 "$1" | b2sum -l 128 | cut -d' ' -f1 )" ]] \
        || die "$1 does not end with its record's hash"
}

# Every file of repository $1 but diffmonger-version and blob ends
# with its record's hash; and each id's record ends with the BLAKE2b-256 hash
# of its blob and its parent's checksum.
check_checksums() {
    local file node id blob stored computed chained expected count=0
    while IFS= read -r -d '' file; do
        check_file "$file"
        count=$(( count + 1 ))
    done < <( find "$1" -type f ! -name diffmonger-version ! -name blob -print0 )
    (( count > 0 )) || die "no files in $1"
    count=0
    for node in $( ls "$1/snapshots" | sort -n ); do
        id="$1/snapshots/$node/id"
        blob="$1/snapshots/$node/blob"
        # The record's last field: the checksum that ends the parent's id
        # ({concept:id-chain}), after a 1; for node 0, a 0 alone.
        if (( node == 0 )); then
            chained=0 expected=00
        else
            chained=16 expected="01$( last16 "$1/snapshots/$(( node & (node - 1) ))/id" )"
        fi
        [[ "$( head -c -16 "$id" | tail -c "$(( chained + 1 ))" | od -An -tx1 -v | tr -d ' \n' )" \
           = "$expected" ]] || die "node $node of $1: id does not end with its parent's checksum"
        stored="$( head -c "-$(( 16 + chained + 1 ))" "$id" | tail -c 32 | od -An -tx1 -v | tr -d ' \n' )"
        computed="$( b2sum -l 256 < "$blob" | cut -d' ' -f1 )"
        [[ "$stored" == "$computed" ]] \
            || die "node $node of $1: id does not hold its blob's hash"
        count=$(( count + 1 ))
    done
    (( count > 0 )) || die "no nodes in $1"
}

# Restores every node of repository $1 listed by list-nodes into $restored.
restores_all() {
    local node
    for node in $( "$DIFFMONGER_CMD" list-nodes R="$1" show=all ); do
        zfs destroy -R "$restored" 2>/dev/null || :
        # The passphrase from a file, as create-repository-key was given it
        # (ignored without encryption).
        diffmonger restore R="$1" node="$node" dataset="$restored" \
                   passphrase-fd="file://$scratch/passphrase" < /dev/null
    done
}

for encryption in false true; do
    repository="$scratch/repository-$encryption"

    zfs destroy -R "$dataset" 2>/dev/null || :
    zfs create -u "$dataset"

    if [[ "$encryption" == true ]]; then
        diffmonger create-repository-key name=test opslimit=1 memlimit=8K \
                   new-passphrase-fd="file://$scratch/passphrase" keyslot-copy="$scratch/keyslot" \
            | diffmonger init R="$repository" encryption=true
        check_file "$scratch/keyslot"
        cp "$scratch/keyslot" "$scratch/damaged"
        printf '\002' | dd of="$scratch/damaged" bs=1 seek=0 count=1 conv=notrunc status=none   # its kind, 1
        rc=0
        "$DIFFMONGER_CMD" verify-keyslot keyslot-file="$scratch/damaged" \
            passphrase-fd="file://$scratch/passphrase" > /dev/null 2> "$scratch/err" || rc=$?
        cat "$scratch/err" >&2
        (( rc == 1 )) || die "a damaged key slot: exited $rc, not 1"
        grep -qF "its checksum does not match its content" "$scratch/err" \
            || die "a damaged key slot: does not say so"
    else
        diffmonger init R="$repository" encryption=false
    fi
    for _ in 1 2 3 4 5; do
        diffmonger snapshot R="$repository" dataset="$dataset"
    done

    check_checksums "$repository"
    restores_all "$repository"
    diffmonger verify R="$repository"
done

# --------------------------
# Cleanup
# --------------------------
rm -rf "$scratch" || :
zfs destroy -R "$dataset"
zfs destroy -R "$restored" 2>/dev/null || :

printf 'PASS\n' >&2

exit
}
