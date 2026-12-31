#!/usr/bin/env bash
{

# Regression test: the protocol version check (design.md §3.1, §4.0, §4.1,
# §8.6; acceptance-scenarios.md, scenario 20).
#
# - `init` writes `diffmonger-version`, holding exactly 32 bytes, the
#   protocol version and the zfs driver's identifier, and no `lock` (the
#   lock is taken on the directory, design.md §4.1).
# - Every command except `init` refuses a directory whose
#   `diffmonger-version` is missing or holds anything but that, including a
#   directory that otherwise is a repository, and changes nothing there:
#   nothing is created, and a file there is not emptied.
# - A `diffmonger-version` that is a directory fails the command too (its
#   message is the read error, not §4.0's), changing nothing. (A FIFO there
#   would hang it, deliberately not guarded against.)
# - `init` creates the directory with one `mkdir` (§8.6): it refuses an
#   existing directory, even an empty one, and a missing parent, creating
#   and changing nothing.
# - With the file put back, the repository works again.
#
# Shown to fail against a build without the check: init writes no
# diffmonger-version ("does not hold exactly the protocol version"), and
# with the file put in by hand after init, the first refusal is not made
# (list-nodes on a directory that is not a repository fails reading
# initargs, after creating a file there); against one that writes the
# version as text and a newline: init's check fails; and against one that
# accepts any driver: the protocol version with another driver's identifier
# ("expected status 1, got 0: … list-nodes").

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
restored="$DIFFMONGER_DATASET/diffmonger-temporary-restored"

# The protocol version, 7f322153-359e-40e3-a973-424d52197d12, then the zfs
# driver's identifier, e37cfbbe-3516-af29-f426-7ec1df50c161, as the hex of
# their 32 bytes (design.md §3.1).
protocol='7f322153359e40e3a973424d52197d12'
version="${protocol}e37cfbbe3516af29f4267ec1df50c161"

# Writes the bytes whose hex is $1 (no 00 byte) to standard output.
bytes() { printf "$( printf '%s' "$1" | sed 's/../\\x&/g' )"; }

# --------------------------
# Repositories
# --------------------------
scratch="$( mktemp -d "$USER-diffmonger.XXXXXXXXXXXX" )"
[[ -n "$scratch" ]] || die "Could not create a scratch directory"
repository="$scratch/repository"
other="$scratch/other"

diffmonger() {
    printf ': diffmonger %s\n' "$*" >&2
    "$DIFFMONGER_CMD" "$@" || die "cmd failed: diffmonger $*"
}

# A listing of every entry under a directory with its type, size, mode and,
# for regular files, its content's hash: equal listings mean nothing was
# created, changed or removed.
fingerprint() {
    ( cd "$1" && find . \( -type d -printf '%p %y %m\n' -o -printf '%p %y %s %m\n' \) | sort
      find . -type f -exec sha256sum {} + | sort )
}

# Runs diffmonger on $target, which must refuse with status 1 within ten
# seconds, citing design.md §4.0 (unless $any_message is set), and leave
# $target exactly as it was.
must_refuse() {
    local command="$1"; shift
    printf ': diffmonger %s R=%s %s (must refuse)\n' "$command" "$target" "$*" >&2
    local before after rc=0 err
    before="$( fingerprint "$target" )"
    err="$( timeout 10 "$DIFFMONGER_CMD" "$command" R="$target" "$@" 2>&1 >/dev/null </dev/null )" || rc=$?
    printf '%s\n' "$err" >&2
    (( rc != 124 )) || die "timed out: diffmonger $command R=$target $*"
    (( rc == 1 )) || die "expected status 1, got $rc: diffmonger $command R=$target $*"
    [[ -n "$any_message" || "$err" == *"§4.0"* ]] || die "message is not the protocol version refusal: diffmonger $*"
    after="$( fingerprint "$target" )"
    [[ "$before" == "$after" ]] || die "the directory changed: diffmonger $command R=$target $*"
}

# Every command that opens an existing repository.
refused_by_every_command() {
    must_refuse list-nodes
    must_refuse list-nodes show=all
    must_refuse show-init
    must_refuse snapshot dataset="$dataset"
    must_refuse restore dataset="$restored"
    must_refuse verify-keyslot fingerprint=000000000 passphrase-fd=file:///dev/null
    must_refuse export-repository cmd=true
    must_refuse snapshot-import dataset="$restored"
}

# --------------------------
# init writes diffmonger-version, and no lock file
# --------------------------
zfs get guid "$dataset" >/dev/null 2>/dev/null && zfs destroy -R "$dataset" || :
zfs get guid "$restored" >/dev/null 2>/dev/null && zfs destroy -R "$restored" || :
zfs create -u "$dataset"

diffmonger init R="$repository" encryption=false
[[ "$( od -An -v -tx1 "$repository/diffmonger-version" | tr -d ' \n' )" == "$version" ]] \
    || die "diffmonger-version does not hold exactly the protocol version and the zfs driver"
[[ ! -e "$repository/lock" ]] || die "init created a lock file"

diffmonger snapshot R="$repository" dataset="$dataset"
diffmonger snapshot R="$repository" dataset="$dataset"

# --------------------------
# 1. A directory that is not a repository, empty and then holding a file
#    with content (named lock): refused; nothing is created, and the file is
#    not emptied.
# --------------------------
mkdir "$other"
target="$other"
refused_by_every_command
printf 'not a lock\n' > "$other/lock"
refused_by_every_command
[[ "$( cat "$other/lock" )" == "not a lock" ]] || die "lock was emptied"

# --------------------------
# 2. The repository without diffmonger-version: otherwise a repository.
# --------------------------
target="$repository"
mv "$repository/diffmonger-version" "$scratch/diffmonger-version"
refused_by_every_command

# --------------------------
# 3. diffmonger-version holding anything but exactly the version.
# --------------------------
# The protocol version in text and a newline, one byte more or less, one
# bit wrong in either UUID, the protocol version alone, the protocol version
# with another driver's identifier (a build refuses another driver's
# repository, §4.14), two other UUIDs (the grammars'), nothing.
for content in \
    '7f322153-359e-40e3-a973-424d52197d12'$'\n' \
    "${version}0a" \
    "${version:0:62}" \
    "${version:0:62}60" \
    "${version:0:30}13${version:32}" \
    "$protocol" \
    "${protocol}00112233445566778899aabbccddeeff" \
    '8d76c74f606f7add0a29efd4c28669c145ef5f45809140f190afbcae88e781e8' \
    ''
do
    if [[ "$content" =~ ^([0-9a-f][0-9a-f])*$ ]]; then
        bytes "$content" > "$repository/diffmonger-version"
    else
        printf '%s' "$content" > "$repository/diffmonger-version"
    fi
    refused_by_every_command
done
rm "$repository/diffmonger-version"

# A directory: the read fails, so the command does.
mkdir "$repository/diffmonger-version"
any_message=1 refused_by_every_command
rmdir "$repository/diffmonger-version"

# --------------------------
# 4. Put back, the repository works again (nothing was changed above).
# --------------------------
mv "$scratch/diffmonger-version" "$repository/diffmonger-version"
diffmonger snapshot R="$repository" dataset="$dataset"
[[ "$( "$DIFFMONGER_CMD" list-nodes R="$repository" show=all | tr '\n' ' ' )" == "0 1 2 " ]] \
    || die "unexpected nodes after the refusals"

# --------------------------
# 5. verify-keyslot with R opens the repository as a reading command does
#    (cryptographic-design.md §3), so it refuses one holding
#    incomplete-repository (design.md §4.6), before asking any passphrase.
# --------------------------
: > "$repository/incomplete-repository"
rc=0
err="$( "$DIFFMONGER_CMD" verify-keyslot R="$repository" fingerprint=000000000 \
            passphrase-fd=file:///dev/null 2>&1 </dev/null )" || rc=$?
printf '%s\n' "$err" >&2
(( rc == 1 )) || die "verify-keyslot: expected status 1, got $rc"
[[ "$err" == *"incomplete-repository"* ]] || die "verify-keyslot: not the incomplete-repository refusal"
rm "$repository/incomplete-repository"

# --------------------------
# 6. init refuses an existing directory, even an empty one, and a missing
#    parent (design.md §8.6), creating and changing nothing.
# --------------------------
init_must_fail() {
    printf ': diffmonger init R=%s (must fail)\n' "$1" >&2
    local before after rc=0
    before="$( fingerprint "$scratch" )"
    "$DIFFMONGER_CMD" init R="$1" encryption=false >/dev/null 2>&1 || rc=$?
    (( rc == 1 )) || die "init: expected status 1, got $rc: $1"
    after="$( fingerprint "$scratch" )"
    [[ "$before" == "$after" ]] || die "init changed something: $1"
}
mkdir "$scratch/empty"
init_must_fail "$scratch/empty"
init_must_fail "$scratch/empty/"
init_must_fail "$scratch/missing/repository"
init_must_fail "$repository"
: > "$scratch/file"
init_must_fail "$scratch/file"

# --------------------------
# Cleanup
# --------------------------
rm -rf "$scratch" || :
zfs destroy -R "$dataset"

printf 'PASS\n' >&2

exit
}
