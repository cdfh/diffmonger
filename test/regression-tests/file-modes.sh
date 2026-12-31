#!/usr/bin/env bash
{

# Regression test: every file diffmonger creates in a repository has mode
# 0666, and every directory 0777, less the umask; a key slot's copy, kept
# outside any repository, 0600 whatever the umask (design.md §3).
#
# Under umasks 000, 022 and 077: an encrypted source (create-repository-key
# with keyslot-copy=, init), 3 snapshots, a mirror fed by send (scratch writes,
# the breadcrumb, mirror-config), and a snapshot that fails at the send of
# its blob, which leaves temporary-snapshot/blob. Every file and directory
# of both repositories has the mode the umask gives, and the copy 0600.
#
# Shown to fail against a build whose scratch write makes files 0600:
# "umask 000: …/mirror/initargs 600 (not 666)", and likewise
# repository-uuid.

set -eo pipefail

warn() { printf "%s\n" "$*" >&2; }
die()  { warn "$@"; exit 1; }

[[ -n "$DIFFMONGER_CMD" && -x "$DIFFMONGER_CMD" && -n "$DIFFMONGER_DATASET" ]] \
    || die "DIFFMONGER_CMD=path DIFFMONGER_DATASET=dataset $0"

D="$( realpath "$DIFFMONGER_CMD" )"
dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset"
scratch="$( mktemp -d "$USER-diffmonger.XXXXXXXXXXXX" )"
scratch="$( cd "$scratch" && pwd )"
# A failed send injected through the driver's zfs-cmd (test/fault-cmd).
export FAULT_FILE="$scratch/fault"
zfs_cmd=( zfs-cmd="$( cd "$( dirname "${BASH_SOURCE[0]}" )/.." && pwd )/fault-cmd" =zfs )

destroy() { zfs list -H -o name "$1" > /dev/null 2>&1 && zfs destroy -R "$1" || :; }

# modes <umask> <path…>: every file and directory under each path has the
# mode its umask gives.
modes() {
    local mask="$1"; shift
    local file="$( printf %o $(( 0666 & ~0$mask )) )" dir="$( printf %o $(( 0777 & ~0$mask )) )"
    local wrong
    wrong="$( find "$@" \( -type f ! -perm "$file" -printf '%p %m (not '"$file"')\n' \) \
                     -o \( -type d ! -perm "$dir" -printf '%p %m (not '"$dir"')\n' \) )"
    [[ -z "$wrong" ]] || die "umask $mask: $wrong"
}

for mask in 000 022 077; do
    destroy "$dataset"
    zfs create -u "$dataset"
    w="$scratch/$mask"
    mkdir "$w"
    (
        umask "$mask"
        printf pw > "$w/pw"
        "$D" create-repository-key name=k opslimit=1 memlimit=8K keyslot-copy="$w/keyslot" \
            new-passphrase-fd=file://"$w/pw" | "$D" init R="$w/source"
        for (( i = 0; i != 3; i++ )); do
            "$D" snapshot R="$w/source" dataset="$dataset" > /dev/null
        done
        "$D" init-mirror R="$w/mirror" min-duration-between-snapshots=1s
        "$D" send R="$w/source" cmd="$D" =receive =R="$w/mirror" 2> /dev/null
        # A send that fails after part of the blob: temporary-snapshot/blob.
        echo send:fail > "$FAULT_FILE"
        ! "$D" snapshot R="$w/source" dataset="$dataset" "${zfs_cmd[@]}" > /dev/null 2>&1
    ) || die "umask $mask: a command failed"
    [[ -e "$w/source/temporary-snapshot/blob" ]] \
        || die "umask $mask: the failed snapshot left no temporary-snapshot/blob"
    modes "$mask" "$w/source" "$w/mirror"
    [[ "$( stat -c %a "$w/keyslot" )" = 600 ]] \
        || die "umask $mask: the key slot's copy is $( stat -c %a "$w/keyslot" ), not 600"
done

destroy "$dataset"
rm -rf "$scratch"
echo PASS
exit 0
}
