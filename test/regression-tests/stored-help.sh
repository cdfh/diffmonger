#!/usr/bin/env bash
{

# Regression test: help stored in initargs or mirror-config is corruption,
# not a request for a page (design.md §4.14; command-line-justifications.md,
# "Why help is a subcommand the parser provides", "Stored arguments refuse
# it").
#
# A repository's initargs, and a mirror's mirror-config, each gain a last
# argument "help", written into the stored list as the codec writes it
# (design.md §3.1). Then snapshot, which parses initargs, and receive, which
# parses mirror-config, each exit 1, saying the stored arguments do not
# parse, print nothing on standard output (no page), run no zfs (a zfs ahead
# on PATH records being run), and change nothing.
#
# Shown to fail against a build whose root parsing stored
# arguments ignored help instead of refusing it (a parse that returned
# without setting anything, so that the defaults were read as the stored
# values): snapshot ran on with encryption=true, the default, and refused for
# a missing public key instead ("snapshot did not say the stored arguments do
# not parse").

set -eo pipefail

warn() { printf "%s\n" "$*" >&2; }
die()  { warn "$@"; exit 1; }

[[ -n "$DIFFMONGER_CMD" && -x "$DIFFMONGER_CMD" ]] || die "DIFFMONGER_CMD=path $0"
D="$DIFFMONGER_CMD"

scratch="$( mktemp -d "$PWD/$USER-diffmonger.XXXXXXXXXXXX" )"
mkdir "$scratch/bin"
printf '#!/bin/sh\n: > "%s/zfs-was-run"\nexit 1\n' "$scratch" > "$scratch/bin/zfs"
chmod +x "$scratch/bin/zfs"
export PATH="$scratch/bin:$PATH"

R="$scratch/repository"
M="$scratch/mirror"
"$D" init R="$R" encryption=false
"$D" init-mirror R="$M" min-duration-between-snapshots=1h

# plant <file> <offset of the list>: the stored list, of one argument, gains
# a second, "help" (a u32 count, then each argument as a u32 length and its
# bytes, little-endian); the file's checksum is recomputed (design.md §3).
file_checksum="$( cd "$( dirname "${BASH_SOURCE[0]}" )/.." && pwd )/file-checksum"
plant() {
    local file="$1" offset="$2"
    [[ "$( od -An -tx1 -j "$offset" -N 4 "$file" | tr -d ' ' )" = 01000000 ]] \
        || die "$file does not hold one argument at $offset"
    "$file_checksum" record "$file" > "$scratch/record"
    { head -c "$offset" "$scratch/record"
      printf '\002\000\000\000'
      tail -c +$(( offset + 5 )) "$scratch/record"
      printf '\004\000\000\000help'; } > "$scratch/planted"
    "$file_checksum" seal "$scratch/planted"
    cat "$scratch/planted" > "$file"
    rm "$scratch/planted" "$scratch/record"
}
# initargs: the core's grammar and the driver's, then the list; mirror-config:
# the core's grammar, then the list.
plant "$R/initargs" 32
plant "$M/mirror-config" 16

tree() { ( cd "$1" && find . -printf '%P %s %T@ %m\n' | sort && { cat initargs mirror-config 2>/dev/null || :; } | b2sum ); }

# refused <label> <repository> <argument…>
refused() {
    local label="$1" repository="$2"; shift 2
    local before rc=0
    before="$( tree "$repository" )"
    printf ': diffmonger %s\n' "$*" >&2
    "$D" "$@" < /dev/null > "$scratch/out" 2> "$scratch/err" || rc=$?
    cat "$scratch/err" >&2
    [[ ! -e "$scratch/zfs-was-run" ]] || die "$label ran zfs"
    (( rc == 1 )) || die "$label exited $rc, not 1"
    grep -Eq 'do(es)? not parse' "$scratch/err" || die "$label did not say the stored arguments do not parse"
    [[ ! -s "$scratch/out" ]] || die "$label printed on standard output"
    [[ "$before" = "$( tree "$repository" )" ]] || die "$label changed something"
}

refused "snapshot" "$R" snapshot R="$R" dataset=tank/absent
refused "receive" "$M" receive R="$M"

rm -rf "$scratch"
echo PASS
exit 0
}
