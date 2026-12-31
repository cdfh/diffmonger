#!/usr/bin/env bash
{

# Regression test: asking for help does nothing else (design.md §4.14).
#
# help, a subcommand of every command, is handled by the parser after its
# first pass, before anything is called on any command. So for the top
# level and every command it lists, with R naming a directory that is not
# there, and again with R naming a repository: `<command> help` exits 0
# and writes a page to standard output, as groff rendered it, without its
# required parameters, and nothing is created or changed, and no zfs is run
# (a zfs ahead on PATH records being run).
#
# Shown to fail against a build whose parse() runs the second pass before
# showHelp(): reading the list of commands fails ("diffmonger-zfs help"
# exited 1: "… Subcommand expected"). Pages are rendered when building, so
# each must also be the rendered text, not roff: shown to fail against a
# build that prints the roff ("help lists no command"; with the list given,
# "help printed roff, not the rendered page").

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

# What must not change: the repository, and the directory where the absent
# one would be (beside them, the output, the fake zfs and its record).
mkdir "$scratch/root"
"$D" init R="$scratch/root/repository" encryption=false
tree() { ( cd "$scratch/root" && find . -printf '%P %s %T@ %m\n' | sort ); }

# The commands: the first word of each entry of the page's COMMANDS
# section, as groff renders it, indented seven columns (design.md §4.14,
# {concept:roff-pages}).
commands="$( "$D" help | awk '/^[^ ]/ { s = /^COMMANDS$/; next }
                              s && /^       [^ ]/ { print $1 }' )"
[[ -n "$commands" ]] || die "help lists no command"

# asks <label> <argument…>: runs diffmonger with the arguments, which ask for
# help, and checks that it printed a page and changed nothing.
asks() {
    local label="$1"; shift
    local before rc=0
    before="$( tree )"
    printf ': diffmonger %s\n' "$*" >&2
    "$D" "$@" < /dev/null > "$scratch/out" 2> "$scratch/err" || rc=$?
    (( rc == 0 )) || die "$label exited $rc: $( cat "$scratch/err" )"
    [[ -s "$scratch/out" ]] || die "$label printed no page"
    ! grep -q '^[.'"'"']' "$scratch/out" || die "$label printed roff, not the rendered page"
    rm "$scratch/out" "$scratch/err"
    [[ "$before" = "$( tree )" ]] || die "$label changed something"
    [[ ! -e "$scratch/zfs-was-run" ]] || die "$label ran zfs"
}

asks "help" help
for R in "$scratch/root/absent" "$scratch/root/repository"; do
    for command in $commands; do
        asks "$command help (R=$R)" "$command" R="$R" help
    done
done

rm -rf "$scratch"
echo PASS
exit 0
}
