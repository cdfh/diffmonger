#!/usr/bin/env bash
{

# Regression test: the breadcrumb's place and how it is replaced
# (design.md §3.4, §4.4; acceptance-scenarios.md, scenario 18).
#
# - `init` creates `breadcrumb/`, empty: no breadcrumb until the first one is
#   written.
# - Each breadcrumb write leaves `breadcrumb/cur`, a 32-byte record and its
#   16-byte checksum (design.md §3), and no `breadcrumb/tmp`; and a tag that
#   it did not have before ({concept:breadcrumb-tag}).
# - `breadcrumb/tmp` is never read: whatever it holds (garbage, nothing, or a
#   well-formed breadcrumb naming another head) changes nothing a command
#   does, no reader touches it, and the next write replaces it. Such a file
#   is also exactly what a write interrupted before its rename leaves.
# - A `breadcrumb/cur` of any size but 48 bytes, whose checksum does not
#   match, or whose untrusted_begin is 0 or above the largest node number,
#   which only corruption can produce, makes every command fail,
#   readers included, changing nothing; the message says how a copy used
#   only to restore from can be read (removing the file, never on a live
#   mirror).
#
# Shown to fail against builds whose init creates no `breadcrumb/` ("no
# breadcrumb/ directory"); whose message gives no advice ("list-nodes with
# a 0-byte breadcrumb: does not say how a copy can be read"); and that
# accept an untrusted_begin above the largest node number ("list-nodes with
# a huge-byte breadcrumb: not reported as corruption").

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
scratch="$( mktemp -d "$USER-diffmonger.XXXXXXXXXXXX" )"
[[ -n "$scratch" ]] || die "Could not create a scratch directory"
repository="$scratch/repository"
cur="$repository/breadcrumb/cur"
tmp="$repository/breadcrumb/tmp"
# The checksum that ends the file (design.md §3).
file_checksum="$( cd "$( dirname "${BASH_SOURCE[0]}" )/.." && pwd )/file-checksum"

diffmonger() {
    printf ': diffmonger %s\n' "$*" >&2
    "$DIFFMONGER_CMD" "$@" || die "cmd failed: diffmonger $*"
}

# Every entry under the repository with its type, size, mode and, for
# regular files, its content's hash.
fingerprint() {
    ( cd "$repository" && find . \( -type d -printf '%p %y %m\n' -o -printf '%p %y %s %m\n' \) | sort
      find . -type f -exec sha256sum {} + | sort )
}

# untrusted_begin: the first 8 bytes of breadcrumb/cur, little-endian.
untrusted_begin() {
    perl -e 'local $/; my $b = <STDIN>; print unpack("Q<", $b), "\n"' < "$cur"
}

# A breadcrumb's record: untrusted_begin, then A, then a tag of zeros.
breadcrumb_bytes() {
    perl -e 'print pack("Q<q<x16", $ARGV[0], $ARGV[1])' "$1" "$2"
}

# After a breadcrumb write: cur is 48 bytes with untrusted_begin $1 and a
# tag not seen before, and there is no tmp.
tags=
written() {
    [[ "$( stat -c %s "$cur" )" == 48 ]] || die "breadcrumb/cur is not 48 bytes"
    local tag; tag="$( od -An -tx1 -j16 -N16 "$cur" | tr -d ' \n' )"
    [[ "$tags" != *"$tag"* ]] || die "the breadcrumb's tag, $tag, was used before"
    tags+=" $tag"
    [[ "$( untrusted_begin )" == "$1" ]] || die "untrusted_begin is $( untrusted_begin ), not $1"
    [[ ! -e "$tmp" ]] || die "breadcrumb/tmp was left behind"
}

# list-nodes show=trusted, whose output (one line, space-separated) must be $1, and
# which must change nothing.
lists() {
    local before after
    before="$( fingerprint )"
    [[ "$( "$DIFFMONGER_CMD" list-nodes R="$repository" show=trusted | tr '\n' ' ' )" == "$1" ]] \
        || die "list-nodes: expected '$1'"
    after="$( fingerprint )"
    [[ "$before" == "$after" ]] || die "list-nodes changed the repository"
}

zfs get guid "$dataset" >/dev/null 2>/dev/null && zfs destroy -R "$dataset" || :
zfs create -u "$dataset"

# --------------------------
# 1. init creates breadcrumb/, empty.
# --------------------------
diffmonger init R="$repository" encryption=false
[[ -d "$repository/breadcrumb" ]] || die "no breadcrumb/ directory"
[[ -z "$( ls -A "$repository/breadcrumb" )" ]] || die "breadcrumb/ is not empty after init"
lists ""

# --------------------------
# 2. Each write leaves cur, whole, and no tmp.
# --------------------------
diffmonger snapshot R="$repository" dataset="$dataset"
written 1
diffmonger snapshot R="$repository" dataset="$dataset"
diffmonger snapshot R="$repository" dataset="$dataset"
written 3
lists "0 1 2 "

# --------------------------
# 3. breadcrumb/tmp is never read (scenario 18), and the next write
#    replaces it.
# --------------------------
expected=4
for kind in garbage empty well-formed; do
    listed="$( "$DIFFMONGER_CMD" list-nodes R="$repository" show=trusted | tr '\n' ' ' )"
    case "$kind" in
        garbage)     head -c 100 /dev/urandom > "$tmp" ;;
        empty)       : > "$tmp" ;;
        # A breadcrumb naming node 0 as head: read, it would change the list.
        well-formed) breadcrumb_bytes 1 0 > "$tmp"; "$file_checksum" seal "$tmp" ;;
    esac
    lists "$listed"
    diffmonger snapshot R="$repository" dataset="$dataset"
    written "$expected"
    expected=$(( expected + 1 ))
done

# --------------------------
# 4. A breadcrumb/cur that is not 48 bytes, whose checksum does not
#    match, or that names no head, or one above the largest node (design.md
#    §3.2): every command fails, changing nothing,
#    saying how a copy used only to restore from can be read (design.md
#    §3.4).
# --------------------------
cp "$cur" "$scratch/good"
for size in 0 47 49 zero huge damaged; do
    cp "$scratch/good" "$cur"
    if [[ "$size" = zero ]]; then
        { head -c 8 /dev/zero; tail -c +9 "$scratch/good"; } > "$cur"
        "$file_checksum" reseal "$cur"
    elif [[ "$size" = huge ]]; then
        { head -c 8 /dev/zero | tr '\0' '\377'; tail -c +9 "$scratch/good"; } > "$cur"
        "$file_checksum" reseal "$cur"
    elif [[ "$size" = damaged ]]; then
        { head -c 8 /dev/zero; tail -c +9 "$scratch/good"; } > "$cur"
    else
        truncate -s "$size" "$cur"
    fi
    for command in "list-nodes" "snapshot dataset=$dataset" \
                   "restore node=0 dataset=$dataset-restored"; do
        before="$( fingerprint )"
        rc=0
        # shellcheck disable=SC2086
        err="$( "$DIFFMONGER_CMD" $command R="$repository" 2>&1 >/dev/null )" || rc=$?
        printf '%s\n' "$err" >&2
        (( rc == 1 )) || die "$command with a $size-byte breadcrumb: expected status 1, got $rc"
        [[ "$err" == *"corrupt"* ]] || die "$command with a $size-byte breadcrumb: not reported as corruption"
        [[ "$err" == *"never on a live mirror, removing breadcrumb/cur makes every node trusted"* ]] \
            || die "$command with a $size-byte breadcrumb: does not say how a copy can be read"
        after="$( fingerprint )"
        [[ "$before" == "$after" ]] || die "$command with a $size-byte breadcrumb changed the repository"
    done
done
cp "$scratch/good" "$cur"
diffmonger snapshot R="$repository" dataset="$dataset"
written "$expected"

# --------------------------
# Cleanup
# --------------------------
rm -rf "$scratch" || :
zfs destroy -R "$dataset"

printf 'PASS\n' >&2

exit
}
