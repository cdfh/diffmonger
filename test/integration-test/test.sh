#!/usr/bin/env bash
{

set -eo pipefail

# --------------------------
# Basic utilities
# --------------------------
warn() { printf "%s\n" "$*" >&2; }
die()  { warn "$@"; exit 1; }

usage() {
    die "DIFFMONGER_CMD=path DIFFMONGER_DATASET=dataset SNAPSHOT_COUNT=n $0"
}

# --------------------------
# Required environment checks
# --------------------------
[[ -n "$DIFFMONGER_CMD" && -x "$DIFFMONGER_CMD" ]] || usage
[[ -n "$DIFFMONGER_DATASET" ]] || usage

[[ "$SNAPSHOT_COUNT" =~ ^[0-9]+$ && "$SNAPSHOT_COUNT" -gt 0 ]] \
    || die "SNAPSHOT_COUNT must be a positive integer"

[[ -z "$NITERATIONS" ]] && NITERATIONS=100

DIFFMONGER_PASSPHRASE="$( cat /proc/sys/kernel/random/uuid )"

printf "Using random test password: %s\n" "$DIFFMONGER_PASSPHRASE" >&2

# --------------------------
# Helpers
# --------------------------
diffmonger() {
    printf ': diffmonger %s\n' "$*" >&2
    if [[ -n "$DIFFMONGER_DEBUG" ]]; then
        gdb -ex run -ex bt -ex quit --args "$DIFFMONGER_CMD" "$@" || die "cmd failed: $*"
    else
        "$DIFFMONGER_CMD" "$@" || die "cmd failed: diffmonger $*"
    fi
}

# The primary is always encrypted, under a random passphrase.
echo_passphrase() {
    printf "%s" "$DIFFMONGER_PASSPHRASE"
}

# The passphrase of the primary's second key slot (below).
echo_second_passphrase() {
    printf "%s-second" "$DIFFMONGER_PASSPHRASE"
}

# A stand-in for a smartcard, as additional-passphrase-cmd's arguments
# (diffmonger's =word form): the challenge, on standard input, hashed after
# a fixed key, the key passed as $0 so that it needs no quoting; the answer
# is 64 hex digits. The challenge is binary, so it goes through the pipe,
# never a shell variable. Not a real HMAC (key || message is open to length
# extension), which a test does not need. Use it as
#   additional-passphrase-cmd="${hmac_cmd[@]}"
HMAC_KEY='pE5u6JrG5-iIIpMAjUV6cyV7E9agg7sX'
hmac_cmd=(bash =-c ='{ printf %s "$0"; cat; } | sha256sum | head -c 64' ="$HMAC_KEY")

get_latest_guid() {
    zfs list -H -t snapshot -o guid "$1" | tail -n1
}

latest_node_number() {
    repository="$1"
    [[ -n "$repository" ]] || die "latest_node_number: no arg given"
    { printf -- "%s\n" "-1"
      find "$repository/snapshots" -type f -path '*/blob' \
          | sed -E 's#.*/snapshots/([0-9]+)/blob$#\1#'
    } | sort -n | tail -n1
}


# --------------------------
# Main Test
# --------------------------
inner_test() {
    # init creates each repository's directory itself, and refuses one that
    # exists (design.md §8.6), so each iteration names them inside a new
    # directory, removed whole at the end.
    repositories="$( mktemp -d "$USER-diffmonger-tests.XXXXXXXXXXXX" )"
    primary_repository="$repositories/primary"
    secondary_repository="$repositories/secondary"

    # The ZFS driver's raw (design.md §4.13): the primary's in odd
    # iterations, the secondary's in even ones, so that each iteration
    # exports from one form into the other and back, and two iterations
    # cover raw snapshots, a raw mirror and restores of raw nodes.
    if (( j%2 )); then primary_raw=true secondary_raw=false
    else primary_raw=false secondary_raw=true; fi
    # Every zfs command on the secondary's dataset goes through the driver's
    # zfs-cmd (design.md §4.12): "${zfs_cmd[@]}" for its restores, and inside
    # export-repository's cmd, "${import_zfs_cmd[@]}", for snapshot-import.
    zfs_cmd=( zfs-cmd=env =zfs )
    import_zfs_cmd=( =zfs-cmd=env ==zfs )

    # --------------------------
    # Initialize primary repository
    # --------------------------
    # The keys made as on a trusted machine, the passphrase's typed part
    # from a descriptor and its additional part from the stand-in
    # smartcard; init reads them on standard input
    # (cryptographic-design.md §3, §5.1). A copy of the slot is kept, as
    # a user would keep one, for keyslot-file= below.
    diffmonger create-repository-key name=test opslimit=1 memlimit=8K \
               keyslot-copy="$repositories/primary.keyslot" \
               new-passphrase-fd=file://<( echo_passphrase ) \
               new-additional-passphrase-cmd="${hmac_cmd[@]}" \
        | diffmonger init R="$primary_repository" encryption=true raw="$primary_raw"
    diffmonger verify-keyslot R="$primary_repository" \
               keyslot-file="$repositories/primary.keyslot" \
               passphrase-fd=file://<( echo_passphrase ) \
               additional-passphrase-cmd="${hmac_cmd[@]}"

    # A second slot, under a second passphrase with no additional part,
    # is imported, and the first slot retired (cryptographic-design.md
    # §4): the export below can then open the repository only by the
    # second, and the restore only by the first's copy, kept outside it.
    diffmonger create-keyslot from="$repositories/primary.keyslot" \
               passphrase-fd=file://<( echo_passphrase ) \
               additional-passphrase-cmd="${hmac_cmd[@]}" \
               name=second opslimit=1 memlimit=8K \
               new-passphrase-fd=file://<( echo_second_passphrase ) \
        | diffmonger import-keyslot R="$primary_repository"
    diffmonger create-retirement-token from="$repositories/primary.keyslot" \
               passphrase-fd=file://<( echo_passphrase ) \
               additional-passphrase-cmd="${hmac_cmd[@]}" \
        | diffmonger retire-keyslot R="$primary_repository"
    diffmonger list-keyslots R="$primary_repository"
    [[ "$( diffmonger list-keyslots R="$primary_repository" nullsep=true \
               | tr '\0' '\n' | grep -x -e slot -e tombstone | tr '\n' ' ' )" \
           = "slot tombstone " ]] \
        || die "list-keyslots does not show one slot and one tombstone"

    diffmonger show-init R="$primary_repository" | grep -w -- "raw=$primary_raw" > /dev/null \
        || die "show-init does not show raw=$primary_raw"

    # --------------------------
    # Pick a random alive node
    # --------------------------
    stored_node="$( diffmonger util/alive-after node="$(( SNAPSHOT_COUNT - 1 ))" | shuf -n1 )"
    [[ -n "$stored_node" ]] || die "Failed to pick an alive node"
    stored_guid=""

    # --------------------------
    # Prepare dataset
    # --------------------------
    zfs get guid "$DIFFMONGER_DATASET/diffmonger-temporary-dataset" \
        >/dev/null 2>/dev/null && \
        zfs destroy -R "$DIFFMONGER_DATASET/diffmonger-temporary-dataset" || :
    zfs create -u "$DIFFMONGER_DATASET/diffmonger-temporary-dataset"

    initial_guid="$( get_latest_guid "$DIFFMONGER_DATASET/diffmonger-temporary-dataset" )"

    # --------------------------
    # Snapshot creation
    # --------------------------
    for ((i=0; i != SNAPSHOT_COUNT; i++)); do
        diffmonger snapshot R="$primary_repository" \
                   "dataset=$DIFFMONGER_DATASET/diffmonger-temporary-dataset"

        if (( i == stored_node )); then
            stored_guid="$( get_latest_guid "$DIFFMONGER_DATASET/diffmonger-temporary-dataset" )"
            [[ -n "$stored_guid" ]] || die "Failed to capture GUID at node $stored_node"

            diff <( cd "$primary_repository/snapshots" ; find -maxdepth 1 -type d |
                        perl -ne 'print "$1\n" if m#\./(\d+)$#' | sort -n ) \
                            <( diffmonger util/alive-after node="$i" | sort -n ) \
                            || die "Snapshots dir differs from expectation"
        fi
    done

    latest_guid="$( get_latest_guid "$DIFFMONGER_DATASET/diffmonger-temporary-dataset" )"

    [[ "$initial_guid" = "$latest_guid" ]] && die "Did not store any snapshots!"

    zfs destroy -R "$DIFFMONGER_DATASET/diffmonger-temporary-dataset"

    [[ -n "$stored_guid" ]] || \
        die "Did not store a GUID; should have stored node $stored_node"

    # --------------------------
    # Encrypted primary: restore with the copy of a slot kept outside it
    # (keyslot-file=), the slot itself retired; the export below tries the
    # live slot, the second, instead
    # --------------------------
    diffmonger restore R="$primary_repository" \
               dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset" \
               keyslot-file="$repositories/primary.keyslot" \
               passphrase-fd=file://<( echo_passphrase ) \
               additional-passphrase-cmd="${hmac_cmd[@]}"
    [[ "$latest_guid" \
           = "$( get_latest_guid "$DIFFMONGER_DATASET/diffmonger-temporary-dataset" )" ]] \
        || die "latest snapshot differs after restoring the encrypted primary"
    zfs destroy -R "$DIFFMONGER_DATASET/diffmonger-temporary-dataset"

    # --------------------------
    # Secondary repository: import primary repository
    # --------------------------
    # Note: secondary repository is not encrypted;
    # tests that depend on this have the keyword "secondary-repository-unencrypted"
    # in comments.
    diffmonger init R="$secondary_repository" encryption=false raw="$secondary_raw"
    diffmonger show-init R="$secondary_repository" | grep -w -- "raw=$secondary_raw" > /dev/null \
        || die "show-init does not show raw=$secondary_raw"
    diffmonger export-repository R="$primary_repository" \
               cmd="$DIFFMONGER_CMD" \
                 =snapshot-import \
                 =R="$secondary_repository" \
                 =dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset" \
                 "${import_zfs_cmd[@]}" \
               passphrase-fd=file://<( echo_second_passphrase )

    # Compare repository snapshot dirs
    diff <( cd "$primary_repository" && find snapshots | sort ) \
         <( cd "$secondary_repository" && find snapshots | sort ) \
         || die "Snapshot dirs differ"

    # Compare list-nodes' tables: the same nodes, timestamps and statuses,
    # each backend snapshot named under a tag of its own repository's
    same_table() { sed -E 's/(diffmonger-[0-9]+)-[0-9a-f]{32}/\1-TAG/'; }
    diff <( diffmonger list-nodes R="$primary_repository" | same_table ) \
         <( diffmonger list-nodes R="$secondary_repository" | same_table ) \
        || die "list-nodes output differs"

    # list-nodes matches alive-after
    diff <( diffmonger util/alive-after node="$(( SNAPSHOT_COUNT - 1))" | sort -n ) \
         <( diffmonger list-nodes R="$primary_repository" show=trusted ) \
        || die "list-nodes differs from expected nodes"

    # --------------------------
    # Mirror: send the primary to a new mirror, which then holds its nodes
    # byte for byte, and restore the latest node from the mirror (with the
    # primary's keys, which the mirror received, when encrypted)
    # --------------------------
    mirror_dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset-mirror"
    diffmonger init-mirror R="$repositories/mirror" min-duration-between-snapshots=1h
    diffmonger send R="$primary_repository" cmd="$DIFFMONGER_CMD" =receive =R="$repositories/mirror"
    diff -r "$primary_repository/snapshots" "$repositories/mirror/snapshots" \
        || die "the mirror's nodes differ from the primary's"
    # Its first session trusted them all (design.md §5.1).
    diff <( diffmonger list-nodes R="$primary_repository" show=trusted ) \
         <( diffmonger list-nodes R="$repositories/mirror" show=trusted ) \
        || die "the mirror does not trust the primary's nodes"
    diffmonger restore R="$repositories/mirror" dataset="$mirror_dataset" \
               passphrase-fd=file://<( echo_second_passphrase )
    [[ "$latest_guid" = "$( get_latest_guid "$mirror_dataset" )" ]] \
        || die "latest snapshot differs after restoring from the mirror"
    zfs destroy -R "$mirror_dataset"

    rm -rf "$primary_repository"
    zfs destroy -R "$DIFFMONGER_DATASET/diffmonger-temporary-dataset"

    # --------------------------
    # Secondary repository: restore
    # --------------------------
    diffmonger restore R="$secondary_repository" \
                                 dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset" \
                                 "${zfs_cmd[@]}"

    [[ "$latest_guid" \
           = "$( get_latest_guid "$DIFFMONGER_DATASET/diffmonger-temporary-dataset" )" ]] \
        || die "latest snapshot differs"

    # --------------------------
    # Node-specific restore check
    # --------------------------
    zfs destroy -R "$DIFFMONGER_DATASET/diffmonger-temporary-dataset"

    diffmonger restore R="$secondary_repository" \
                                 dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset" \
                                 node="$stored_node" "${zfs_cmd[@]}"

    restored_guid="$( get_latest_guid "$DIFFMONGER_DATASET/diffmonger-temporary-dataset" )"

    [[ "$restored_guid" = "$stored_guid" ]] \
        || die "node restore guid mismatch: expected $stored_guid got $restored_guid"

    # Re-export to $primary_repository (which was previously deleted)
    # at the specific node and then restore to the most recent node.
    # { keyword: secondary-repository-unencrypted }
    diffmonger init R="$primary_repository" encryption=false raw="$primary_raw"
    zfs destroy -R "$DIFFMONGER_DATASET/diffmonger-temporary-dataset"
    diffmonger export-repository R="$secondary_repository" \
               cmd="$DIFFMONGER_CMD" \
                 =snapshot-import \
                 =R="$primary_repository" \
                 =dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset" \
               node="$stored_node"

    test -f "$primary_repository/breadcrumb/cur" || die "no breadcrumb file"
    test -f "$secondary_repository/breadcrumb/cur" || \
        die "no breadcrumb file created by export"

    zfs destroy -R "$DIFFMONGER_DATASET/diffmonger-temporary-dataset"
    diffmonger restore R="$primary_repository" \
                                 dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset"

    restored_guid="$( get_latest_guid "$DIFFMONGER_DATASET/diffmonger-temporary-dataset" )"

    [[ "$restored_guid" = "$stored_guid" ]] \
        || die "node restore guid mismatch: expected $stored_guid got $restored_guid"

    # Take snapshot in the restored directory to ensure restored-directories
    # still work for new snapshots.
    diffmonger snapshot R="$primary_repository" dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset"

    # --------------------------
    # list-nodes matches alive-after
    # --------------------------
    # $primary_repository was created by exporting the secondary repository
    # at $stored_node and then taking one more snapshot, so its final node is
    # $stored_node + 1. The export can only copy nodes the secondary repository
    # still had (those alive after node $SNAPSHOT_COUNT - 1, up to $stored_node),
    # so the expected nodes are those, plus the final node, that are still alive
    # after the final node.
    final_node="$(( stored_node + 1 ))"
    expected_nodes="$(
        comm -12 \
             <( diffmonger util/alive-after node="$final_node" | sort ) \
             <( { diffmonger util/alive-after node="$(( SNAPSHOT_COUNT - 1 ))" \
                      | awk -v max="$stored_node" '$1 <= max'
                  printf '%s\n' "$final_node"
                } | sort ) \
            | sort -n )"
    actual_nodes="$( diffmonger list-nodes R="$primary_repository" show=trusted | sort -n )"

    printf 'Expected nodes: %s\n' "$( printf '%s ' $expected_nodes )" >&2

    diff <( printf '%s\n' "$expected_nodes" ) <( printf '%s\n' "$actual_nodes" ) \
        || die "list-nodes differs from expected nodes"

    [[ "$( printf '%s\n' "$actual_nodes" | head -n1 )" = 0 ]] \
        || die "list-nodes does not include node 0"
    [[ "$( printf '%s\n' "$actual_nodes" | tail -n1 )" = "$final_node" ]] \
        || die "list-nodes does not end at the final node ($final_node)"

    # Check all nodes can be restored.
    diffmonger list-nodes R="$primary_repository" show=trusted \
        | {
        while read node ; do
            diffmonger restore R="$primary_repository" node="$node" \
                       dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset"
        done ; }

    # -----------------------------
    # Check degenerative cases
    # TODO:
    # - check resurrecting old nodes doesn't have any effect
    # - check that when min-duration-between-snapshots is inf,
    #   everything gets quarantined.
    # -----------------------------
    (
        rm -rf "$primary_repository" || :
        diffmonger init R="$primary_repository" encryption=false raw="$primary_raw"

        zfs destroy -R "$DIFFMONGER_DATASET/diffmonger-temporary-dataset"
        diffmonger export-repository R="$secondary_repository" \
                   cmd="$DIFFMONGER_CMD" \
                   =snapshot-import \
                   =R="$primary_repository" \
                   =dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset"

        cp "$primary_repository/breadcrumb/cur" "$repositories/saved-breadcrumb"
        saved_head=$(( $( od -An -tu8 -N8 "$repositories/saved-breadcrumb" | tr -d ' ' ) - 1 ))
        diffmonger list-nodes R="$primary_repository" > "$repositories/table-before"

        # These snapshots should get quarantined when we restore the breadcrumb
        # file. Two, not three: a third could prune the head the old
        # breadcrumb names (a node k dies at k + 3·LSB(k)).
        diffmonger snapshot R="$primary_repository" \
                   dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset"
        diffmonger snapshot R="$primary_repository" \
                   dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset"

        # Replace the breadcrumb file with its old state;
        # now the above 2 snapshots should be quarantined.
        mv "$repositories/saved-breadcrumb" "$primary_repository/breadcrumb/cur"

        # list-nodes shows them as quarantined, in a table of the same
        # shape, and show=trusted hides them (design.md §8.3; acceptance-scenarios.md,
        # scenario 28e). The same columns, that is: their widths follow
        # the longest entry, which grows when a node number gains a digit.
        diffmonger list-nodes R="$primary_repository" > "$repositories/table-after"
        [[ "$( head -n1 "$repositories/table-before" | tr -s ' ' )" \
               = "$( head -n1 "$repositories/table-after" | tr -s ' ' )" ]] \
            || die "list-nodes' table changed shape with nodes waiting"
        [[ "$( grep -c ' quarantined$' "$repositories/table-after" )" = 2 ]] \
            || die "list-nodes does not show two quarantined nodes"
        [[ "$( diffmonger list-nodes R="$primary_repository" show=quarantined | tr '\n' ' ' )" \
               = "$(( saved_head + 1 )) $(( saved_head + 2 )) " ]] \
            || die "list-nodes show=quarantined is not the two nodes above the breadcrumb"
        # Every node at or below the breadcrumb's head is trusted: the two
        # snapshots deleted only nodes dead at their own heads.
        [[ "$( diffmonger list-nodes R="$primary_repository" show=trusted )" \
               = "$( ls "$primary_repository/snapshots" | sort -n \
                         | awk -v head="$saved_head" '$1 <= head' )" ]] \
            || die "list-nodes show=trusted is not the nodes at or below the breadcrumb's head"

        # snapshot refuses nodes waiting above the breadcrumb, changing
        # nothing (design.md §8.1 step 1; acceptance-scenarios.md, scenario 28c).
        before="$( cd "$primary_repository" && find . \( -type d -printf '%p/\n' -o -printf '%p %s\n' \) | sort )"
        ! "$DIFFMONGER_CMD" snapshot R="$primary_repository" \
          dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset" \
          2> "$repositories/refusal" \
            || die "snapshot accepted nodes waiting above the breadcrumb"
        grep -q "waiting above the breadcrumb" "$repositories/refusal" \
            || die "snapshot refused for another reason: $( cat "$repositories/refusal" )"
        [[ "$before" = "$( cd "$primary_repository" && find . \( -type d -printf '%p/\n' -o -printf '%p %s\n' \) | sort )" ]] \
            || die "snapshot changed a repository it refused"
    )

    # --------------------------
    # Cleanup
    # --------------------------
    rm -rf "$repositories"

    zfs destroy -R "$DIFFMONGER_DATASET/diffmonger-temporary-dataset"
}

for ((j=0; j != NITERATIONS; j++)); do
    inner_test
done

exit
}
