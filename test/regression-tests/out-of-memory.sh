#!/usr/bin/env bash
{

# Regression test: running out of memory is a failure, reported, with exit
# status 1, and not an abort (design.md §4.5; main() catches std::bad_alloc).
#
# A repository of one snapshot. restore node=0 is run with the zfs driver's
# zfs-cmd=yes =-- (design.md §4.12), so that the first backend question, a zfs
# get whose output diffmonger reads whole, is answered by yes's endless
# output; under a 256 MiB limit on diffmonger's address space (ulimit -v),
# reading it runs out of memory. restore must exit 1, saying "Out of memory", within a
# minute, and change neither the repository nor any dataset.
#
# It relies on a backend command's output being read whole
# (systemvp_str()). If that output is ever bounded, this test needs another
# way to run out of memory.
#
# Shown to fail against a build whose main() does not catch std::bad_alloc:
# restore aborted (status 134, "terminate called after throwing an instance
# of 'std::bad_alloc'").

set -eo pipefail

warn() { printf "%s\n" "$*" >&2; }
die()  { warn "$@"; exit 1; }

[[ -n "$DIFFMONGER_CMD" && -x "$DIFFMONGER_CMD" && -n "$DIFFMONGER_DATASET" ]] \
    || die "DIFFMONGER_CMD=path DIFFMONGER_DATASET=dataset $0"

D="$DIFFMONGER_CMD"
dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset"
target="$DIFFMONGER_DATASET/diffmonger-temporary-restored"
scratch="$( mktemp -d "$USER-diffmonger.XXXXXXXXXXXX" )"
scratch="$( cd "$scratch" && pwd )"
R="$scratch/repository"

diffmonger() {
    printf ': diffmonger %s\n' "$*" >&2
    "$D" "$@" || die "cmd failed: diffmonger $*"
}
destroy() { zfs list -H -o name "$1" > /dev/null 2>&1 && zfs destroy -R "$1" || :; }
datasets() {
    zfs list -H -t snapshot -o name "$dataset"
    zfs list -H -o name "$target" 2>&1 || :
}
digest() { find "$1" -type f -exec md5sum {} + | sed "s|  $1/|  |" | sort; }

for d in "$dataset" "$target"; do destroy "$d"; done
zfs create -u "$dataset"
diffmonger init R="$R" encryption=false
diffmonger snapshot R="$R" dataset="$dataset"
before="$( digest "$R" )"
zfs_before="$( datasets )"

printf ': ulimit -v 262144; diffmonger restore R=%s node=0 dataset=%s zfs-cmd=yes =-- (must fail)\n' \
       "$R" "$target" >&2
rc=0
( ulimit -v 262144; exec timeout 60 "$D" restore R="$R" node=0 dataset="$target" zfs-cmd=yes =-- ) \
    > /dev/null 2> "$scratch/stderr" || rc=$?
cat "$scratch/stderr" >&2
(( rc == 1 )) || die "restore exited $rc, not 1"
grep -q '^Out of memory$' "$scratch/stderr" || die "restore did not say \"Out of memory\""
[[ "$( digest "$R" )" = "$before" ]] || die "the repository changed"
[[ "$( datasets )" = "$zfs_before" ]] || die "the datasets changed"

destroy "$dataset"
rm -rf "$scratch"
echo PASS
exit 0
}
