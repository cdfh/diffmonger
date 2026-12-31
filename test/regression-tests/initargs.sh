#!/usr/bin/env bash
{

# Regression test: initargs holds the arguments given to init and nothing
# else (design.md §3.1), and show-init prints them after
# "diffmonger-zfs init R=<repository as given to show-init>" (§8.10).
#
# 1. init, given a relative R between its other arguments: show-init,
#    given the repository by its absolute path, prints exactly
#    "diffmonger-zfs init R=<absolute path> encryption=false raw=true";
#    with nullsep=true exactly the two arguments, each followed by a NUL;
#    initargs holds neither the binary's path, nor R=, nor nolock (the
#    parser's filter dropped R, design.md §3.1).
# 2. The repository is used as usual, the stored arguments parsed as
#    init's: snapshot, twice, says nothing of nolock, and restore restores
#    the newest node.
# 3. A mirror fed by send stores the same arguments: its show-init prints
#    the line with the mirror's own path.
#
# Shown to fail against a build whose Parser::filter() drops nothing:
# section 1 ("1: show-init printed diffmonger-zfs init R=<absolute path>
# encryption=false R=<relative path>/r raw=true").

set -eo pipefail

warn() { printf "%s\n" "$*" >&2; }
die()  { warn "$@"; exit 1; }

[[ -n "$DIFFMONGER_CMD" && -x "$DIFFMONGER_CMD" && -n "$DIFFMONGER_DATASET" ]] \
    || die "DIFFMONGER_CMD=path DIFFMONGER_DATASET=dataset $0"

D="$DIFFMONGER_CMD"
dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset"
target="$DIFFMONGER_DATASET/diffmonger-temporary-restored"
relative="$( mktemp -d "$USER-diffmonger.XXXXXXXXXXXX" )"
scratch="$( cd "$relative" && pwd )"
R="$scratch/r"
M="$scratch/mirror"

diffmonger() {
    printf ': diffmonger %s\n' "$*" >&2
    "$D" "$@" || die "cmd failed: diffmonger $*"
}
destroy() { zfs list -H -o name "$1" > /dev/null 2>&1 && zfs destroy -R "$1" || :; }
snapshots_of() {
    zfs list -H -t snapshot -o name "$1" | sed -nE 's/.*@diffmonger-([0-9]+)-.*/\1/p' \
        | sort -n | tr '\n' ' '
}
path_of() { "$D" util/fenwick-path node="$1" | sort -n | tr '\n' ' '; }

for d in "$dataset" "$target"; do destroy "$d"; done
zfs create -u "$dataset"

# 1. What init stores, and show-init prints.
diffmonger init encryption=false R="$relative/r" raw=true
line="$( "$D" show-init R="$R" )"
[[ "$line" = "diffmonger-zfs init R=$R encryption=false raw=true" ]] \
    || die "1: show-init printed $line"
"$D" show-init R="$R" nullsep=true > "$scratch/nullsep"
printf 'encryption=false\0raw=true\0' | cmp -s - "$scratch/nullsep" \
    || die "1: show-init nullsep=true printed $( tr '\0' '|' < "$scratch/nullsep" )"
for unwanted in "$D" "R=" nolock "$( basename "$D" )"; do
    ! grep -qaF -- "$unwanted" "$R/initargs" || die "1: initargs holds $unwanted"
done

# 2. The stored arguments parsed as init's.
for (( i = 0; i != 2; i++ )); do
    printf ': diffmonger snapshot R=%s dataset=%s\n' "$R" "$dataset" >&2
    "$D" snapshot R="$R" dataset="$dataset" > /dev/null 2> "$scratch/err" \
        || die "2: snapshot failed: $( cat "$scratch/err" )"
    ! grep -q nolock "$scratch/err" || die "2: snapshot said: $( cat "$scratch/err" )"
done
diffmonger restore R="$R" dataset="$target" > /dev/null 2>&1
[[ "$( snapshots_of "$target" )" = "$( path_of 1 )" ]] \
    || die "2: restored $( snapshots_of "$target" ), not $( path_of 1 )"

# 3. A mirror.
diffmonger init-mirror R="$M" min-duration-between-snapshots=1s
diffmonger send R="$R" cmd="$D" =receive =R="$M" 2> /dev/null
line="$( "$D" show-init R="$M" )"
[[ "$line" = "diffmonger-zfs init R=$M encryption=false raw=true" ]] \
    || die "3: the mirror's show-init printed $line"

for d in "$dataset" "$target"; do destroy "$d"; done
rm -rf "$scratch"
echo PASS
exit 0
}
