#!/usr/bin/env bash
{

# Regression test: the mirror configuration: init-mirror (design.md §8.7),
# mirror-config (§3.5), set-mirror-config (§8.11), show-mirror-config
# (§8.12), and the refusal of a mirror by snapshot and snapshot-import
# (§4.8).
#
# 1. init-mirror makes the layout of an empty mirror: no repository-uuid,
#    initargs or keys (R13); mirror-config holds the grammar identifier of
#    initargs and the arguments as given.
# 2. init-mirror refuses, creating nothing, an existing path, a missing
#    parameter, and every malformed or overflowing duration; the largest
#    durations that fit are accepted.
# 3. show-mirror-config prints the stored arguments as the init-mirror
#    command, each quoted for the shell, or NUL-separated.
# 4. set-mirror-config replaces the whole file with the arguments as given;
#    a bad argument changes nothing.
# 5. On a source: set-mirror-config and show-mirror-config refuse, changing
#    nothing; init does not take min-duration-between-snapshots.
# 6. snapshot and snapshot-import refuse a mirror, changing nothing and
#    running no zfs command; show-init refuses a mirror with no source.
#
# Shown to fail against scratch builds: with the refusal of §4.8 removed from
# RepositoryStructure's constructor,
# section 6, snapshot "refused, but not with 'it holds mirror-config'" (it
# failed later, for want of initargs); and with the range check removed
# from the Duration parser: section 2, "init-mirror accepted
# min-duration-between-snapshots=15251w".

set -eo pipefail

warn() { printf "%s\n" "$*" >&2; }
die()  { warn "$@"; exit 1; }

[[ -n "$DIFFMONGER_CMD" && -x "$DIFFMONGER_CMD" && -n "$DIFFMONGER_DATASET" ]] \
    || die "DIFFMONGER_CMD=path DIFFMONGER_DATASET=dataset $0"

dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset"
scratch="$( mktemp -d "$USER-diffmonger.XXXXXXXXXXXX" )"
mirror="$scratch/mirror"
source="$scratch/source"
D="$DIFFMONGER_CMD"
rate=min-duration-between-snapshots

diffmonger() {
    printf ': diffmonger %s\n' "$*" >&2
    "$D" "$@" || die "cmd failed: diffmonger $*"
}
fingerprint() { ( cd "$1" && find . \( -type d -printf '%p/\n' -o -printf '%p %s\n' \) | sort && { cat mirror-config 2>/dev/null || :; } ) | b2sum; }

# "$@" must fail, saying $message, and change nothing in $repository.
refuses() {
    local before; before="$( fingerprint "$repository" )"
    ! "$D" "$@" < /dev/null > "$scratch/out" 2>&1 || die "diffmonger $* did not refuse"
    grep -qF -- "$message" "$scratch/out" \
        || die "diffmonger $* refused, but not with '$message': $( cat "$scratch/out" )"
    [[ "$before" = "$( fingerprint "$repository" )" ]] || die "diffmonger $* changed $repository"
}

# 1. The layout of an empty mirror.
diffmonger init-mirror R="$mirror" $rate=2h $rate=1h
[[ "$( ls -A "$mirror" | tr '\n' ' ' )" \
       = "breadcrumb diffmonger-version keys mirror-config snapshots temporary-file user-data " ]] \
    || die "1: init-mirror made $( ls -A "$mirror" | tr '\n' ' ' )"
for d in breadcrumb keys snapshots temporary-file user-data; do
    [[ -z "$( ls -A "$mirror/$d" )" ]] || die "1: $d/ is not empty"
done
diffmonger init R="$source" encryption=false
cmp -s <( head -c 16 "$mirror/mirror-config" ) <( head -c 16 "$source/initargs" ) \
    || die "1: mirror-config's grammar identifier is not initargs'"

# 2. init-mirror refuses, creating nothing.
mkdir "$scratch/existing"
! "$D" init-mirror R="$scratch/existing" $rate=1h 2>/dev/null \
    || die "2: init-mirror accepted an existing directory"
[[ -z "$( ls -A "$scratch/existing" )" ]] || die "2: init-mirror wrote into an existing directory"
! "$D" init-mirror R="$scratch/new" > /dev/null 2>&1 \
    || die "2: init-mirror accepted no $rate"
for bad in "" 1 h s -1h +1h 1x 1.5h " 1h" 1hh 15251w 106752d 2562048h 153722868m \
           9223372037s 18446744073709551616s; do
    ! "$D" init-mirror R="$scratch/new" $rate="$bad" > /dev/null 2>&1 \
        || die "2: init-mirror accepted $rate=$bad"
    [[ ! -e "$scratch/new" ]] || die "2: init-mirror $rate=$bad created the mirror"
done
for good in 0s 15250w 106751d 2562047h 153722867m 9223372036s; do
    diffmonger init-mirror R="$scratch/new" $rate="$good"
    rm -rf "$scratch/new"
done

# 3. show-mirror-config.
[[ "$( "$D" show-mirror-config R="$mirror" )" \
       = "diffmonger-zfs init-mirror R=$mirror $rate=2h $rate=1h" ]] \
    || die "3: show-mirror-config printed $( "$D" show-mirror-config R="$mirror" )"
diff <( "$D" show-mirror-config R="$mirror" nullsep=true | od -c ) \
     <( printf '%s\0%s\0' $rate=2h $rate=1h | od -c ) > /dev/null \
    || die "3: show-mirror-config nullsep=true printed the wrong bytes"
diffmonger init-mirror R="$scratch/a mirror" "$rate=1h"
[[ "$( "$D" show-mirror-config R="$scratch/a mirror" )" \
       = "diffmonger-zfs init-mirror R=$scratch/a\\ mirror $rate=1h" ]] \
    || die "3: show-mirror-config printed $( "$D" show-mirror-config R="$scratch/a mirror" )"

# 4. set-mirror-config replaces the whole file; a bad argument changes nothing.
diffmonger set-mirror-config R="$mirror" $rate=0s
[[ "$( "$D" show-mirror-config R="$mirror" nullsep=true | tr '\0' ' ' )" = "$rate=0s " ]] \
    || die "4: set-mirror-config left $( "$D" show-mirror-config R="$mirror" )"
cmp -s <( head -c 16 "$mirror/mirror-config" ) <( head -c 16 "$source/initargs" ) \
    || die "4: the new mirror-config's grammar identifier is not initargs'"
repository="$mirror" message="invalid duration"
refuses set-mirror-config R="$mirror" $rate=15251w
message="Required value not given"
refuses set-mirror-config R="$mirror"

# 5. A source.
repository="$source" message="has no mirror-config"
refuses set-mirror-config R="$source" $rate=1h
refuses show-mirror-config R="$source"
message='Unrecognised parameter: "min-duration-between-snapshots"'
refuses init R="$scratch/new" encryption=false $rate=1h
[[ ! -e "$scratch/new" ]] || die "5: init with $rate created a repository"

# 6. snapshot and snapshot-import refuse a mirror; show-init one with no source.
[[ -z "$FAKEZFS" ]] || : > "$FAKEZFS/log"
repository="$mirror" message="it holds mirror-config, so it is a mirror"
refuses snapshot R="$mirror" dataset="$dataset"
refuses snapshot-import R="$mirror" dataset="$dataset"
[[ -z "$FAKEZFS" || ! -s "$FAKEZFS/log" ]] || die "6: a refused command ran zfs: $( cat "$FAKEZFS/log" )"
message="is a mirror with no source yet"
refuses show-init R="$mirror"

rm -rf "$scratch"
echo PASS
exit 0
}
