#!/usr/bin/env bash
{

# Acceptance test: the scenarios of acceptance-scenarios.md that no other test
# covers end to end. Runs on real ZFS, as every test does, and against the
# fake.
#
# Where each scenario is covered (a section number is that test's):
#
#   1   mirroring.sh 1; test.sh
#   1a  mirroring.sh 1 (the mirror starting the session, cmd running send
#       locally; not through ssh to a forced command)
#   1b  mirroring.sh 1
#   1c  here, 1
#   2   pruning.sh 2 (the budget made by moving A); discovery-test 1
#   2a  discovery-test 1
#   2b  discovery-test 1
#   2c  pruning.sh 4; mirroring.sh 3
#   2d  pruning.sh 2; discovery-test 1
#   3   pruning.sh 3; discovery-test 1
#   4   mirroring.sh 3 (cut off); restore.sh 2; list-nodes.sh 3;
#       discovery-test 1
#   5   mirroring.sh 3
#   6   here, 2; discovery-test 1
#   6a  pruning.sh 3
#   6b  here, 2; discovery-test 1
#   7   mirroring.sh 1; pruning.sh 2
#   8a  here, 3
#   8b  here, 3
#   9   list-nodes.sh 1; nolock.sh 2 (every reading command)
#   11  discovery-test 1 and property b
#   11a discovery-test 1
#   11b mirroring.sh 3
#   11c pruning.sh 3; list-nodes.sh 2; restore.sh 3
#   11d here, 4
#   11e sweep-mirror.sh 2b, for a kill at each point; power loss is the
#       interruption audit's (design/audits/interruption-safety/receive.md)
#   12  snapshot.sh 3 (the state an interruption leaves, made by hand);
#       sweep-snapshot.sh 4
#   13  pruning.sh 1; mirroring.sh 1 (a mirror feeding another);
#       list-nodes.sh 2; restore.sh 4; trust-all-and-prune.sh 4
#   14  pruning.sh 5; snapshot.sh 5; trust-all-and-prune.sh 5;
#       list-nodes.sh 3; restore.sh 5
#   15  snapshot.sh 2 (made by hand); sweep-snapshot.sh 3
#   16  sweep-mirror.sh 2b
#   17  snapshot.sh 4
#   18  breadcrumb.sh; pruning.sh 1
#   19  snapshot.sh 2
#   20  protocol-version.sh
#   21  mirroring.sh 3
#   21a pruning.sh 4; list-nodes.sh 3
#   22  here, 5
#   23  mirroring.sh 3 (a stream cut off at many points, then a complete
#       session); the receiving process killed at each point:
#       sweep-mirror.sh 2
#   24  here, 6
#   25  mirroring.sh 2
#   26  mirroring.sh 4 (made by hand)
#   27  mirroring.sh 4
#   28  mirroring.sh 2
#   28a here, 7
#   28b restore.sh 2
#   28c trust-all-and-prune.sh 1; test.sh
#   28d trust-all-and-prune.sh 3
#   28e list-nodes.sh 2; test.sh
#   29  nolock.sh 1, 2
#   30  here, 8
#   31  nolock.sh 3
#   32  nolock.sh 5
#   33  nolock.sh 5; here, 6
#   34  here, 6
#   35  parted.sh 1
#   35a parted.sh 2
#   35b parted.sh 3
#   36  parted.sh 4
#   37  parted.sh 5
#   41  parted.sh 6 (send syncs before it sends); the power loss is the
#       interruption audit's (design/audits/interruption-safety/
#       reading-commands.md)
#   38  discard.sh 1
#   38a sweep-discard.sh 1
#   38b discard.sh 2
#   39  discard.sh 4
#   39a discard.sh 5
#   39b sweep-discard.sh 2, 3; discard.sh 8
#   39c discard.sh 6
#   39d discard.sh 5
#   40  discard.sh 7
#   40a discard.sh 3
#   42  discard.sh 6
#   43  snapshot.sh 6 (the lost repository's snapshot made by hand)
#   44  the sweeps (--opens, test/interrupt.sh), that each command syncs
#       first; power loss is the interruption audit's
#   45  parted.sh 7
#
# Here, on an unencrypted source and mirrors at a rate of 1h, whose budget
# is made by moving the breadcrumb's A back in time (as pruning.sh does):
#
# 1. (1c) A library writing to standard output during send and receive run
#    without cmd, each as the other's cmd: a library preloaded that prints
#    whenever a directory is opened (opendir(), fdopendir()), as listing
#    snapshots/ does. The text reaches standard error, the session
#    succeeds, and the mirror holds the source's nodes.
# 2. (6) A forged node 1,000,000,000 sent alone: refused for its Fenwick
#    path, the mirror unchanged. (6b) Sent after a forged Fenwick path:
#    ingested, quarantined (list-nodes show=quarantined lists them), and
#    with a budget of ten numbers the head stays; an honest session is
#    then refused, ingesting nothing (a denial, not a loss), until discard
#    drops them.
# 3. (8a) A mirror holding 1,000,000 nodes above its breadcrumb (their
#    directories, made by hand; ids only where discovery reads them):
#    nothing ingested, the limit reported, and pruning still moves the head
#    one number, shortening the queue. (8b) The next session ingests one
#    node, up to the limit, and fails at the next.
# 4. (11d) A mirror whose head is 12 holds a node left over, dead at it, as
#    a prune killed after its breadcrumb write leaves; the next session
#    brings 14 and 16 but not 15, of 16's alive-after set: the head moves to
#    16, the leftover and what is dead at 16 are deleted, nothing is said
#    of the node missing, and receive exits 0.
# 5. (22) Nodes changed and removed on the sender after the mirror ingested
#    them: the next session sends only the new node; the mirror's earlier
#    nodes are unchanged, byte for byte, the removed one kept.
# 6. (24, 33) While a send holds the source's lock, snapshot waits, saying
#    so. (34) The send killed (with its child), the next command takes the
#    lock at once, and says nothing of waiting.
# 7. (28a) A copy of a mirror with nodes waiting, without mirror-config:
#    list-nodes prints what it prints on the mirror, in every mode;
#    restore with no node fails as on the mirror; node=trusted and
#    node=latest restore the same snapshots as from the mirror.
# 8. (30) Storage where the lock cannot be taken (flock failing with
#    ENOLCK on the source, by a library preloaded): list-nodes and restore
#    fail, naming nolock=true and nolock=even-when-writing, and restore
#    creates no dataset; with nolock=true both work; the repository is
#    unchanged.
#
# Needs a C compiler (cc) for the preloaded libraries, and room for a
# million empty directories under the directory it is run from (section 3
# takes a few minutes, most of it making and removing them).
#
# Shown to fail, each against a scratch build breaking
# what the section checks: send and receive leaving standard output on the
# stream, section 1 ("1c: failed: … the stream was cut off"); ingestion
# without the Fenwick-path check, section 2 ("6: did not fail"); pruning at
# a rate of zero, section 2 ("6b: holds 0 536870912 …", the honest nodes
# deleted); no limit, section 3 ("8a: did not fail"); pruning deleting
# nothing while the newest state is incomplete, section 4 ("11d: holds 0 4
# 8 9 10 11 12 14 16"); send sending every node, section 5 run alone ("22:
# failed: sending node 0"; the full test fails earlier, in section 1); no
# lock, section 6 ("24: snapshot did not wait"); a lock that a killed
# holder never releases (a file made with O_EXCL, removed at exit),
# section 6 ("34: failed"); list-nodes saying more when mirror-config is
# present, section 7 ("28a: list-nodes warned otherwise on the copy"); a
# lock refused with ENOLCK taken as held, section 8 ("30: did not fail");
# a warning of an incomplete newest state, section 4 ("11d: warned"); the
# message of a wait for the lock never printed, section 6 ("24: did not say
# 'snapshot: waiting for the lock of …'"), or printed before every attempt,
# section 6 ("34: list-nodes said that it waited, the lock free").

set -eo pipefail

warn() { printf "%s\n" "$*" >&2; }
die()  { warn "$@"; exit 1; }

[[ -n "$DIFFMONGER_CMD" && -x "$DIFFMONGER_CMD" && -n "$DIFFMONGER_DATASET" ]] \
    || die "DIFFMONGER_CMD=path DIFFMONGER_DATASET=dataset $0"
command -v cc > /dev/null || die "$0 needs a C compiler, cc"

D="$( realpath "$DIFFMONGER_CMD" )"
sender="$( cd "$( dirname "$0" )" && pwd )/stream-sender.py"
dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset"
target="$DIFFMONGER_DATASET/diffmonger-temporary-restored"
target2="$DIFFMONGER_DATASET/diffmonger-temporary-restored2"
scratch="$( mktemp -d "$PWD/$USER-diffmonger.XXXXXXXXXXXX" )"
S="$scratch/source"
hour=3600000000000

diffmonger() {
    printf ': diffmonger %s\n' "$*" >&2
    "$D" "$@" || die "cmd failed: diffmonger $*"
}
nodes()  { ls "$1/snapshots" | sort -n | tr '\n' ' '; }
alive()  { "$D" util/alive-after node="$1" | sort -n | tr '\n' ' '; }
tree() {
    ( cd "$1" && find . -path ./temporary-snapshot -prune -o -path ./temporary-file -prune \
                     -o -printf '%p\n' | sort \
          && find . -path ./temporary-snapshot -prune -o -path ./temporary-file -prune \
                  -o -type f -exec b2sum {} + | sort ) | b2sum
}
snapshots_to() {   # node: snapshot $S until its newest node is it
    while [[ ! -d "$S/snapshots/$1" ]]; do
        diffmonger snapshot R="$S" dataset="$dataset" > /dev/null
    done
}
# The node numbers of a dataset's snapshots, in increasing order.
snapshots_of() {
    zfs list -H -t snapshot -o name "$1" | sed 's/.*@diffmonger-\([0-9]*\)-.*/\1/' \
        | sort -n | tr '\n' ' '
}
path_of() { "$D" util/fenwick-path node="$1" | sort -n | tr '\n' ' '; }
destroy() { zfs list -H -o name "$1" > /dev/null 2>&1 && zfs destroy -R "$1" || :; }
untrusted_begin() { od -An -tu8 -N8 "$1/breadcrumb/cur" | tr -d ' '; }
ts() { od -An -td8 -j8 -N8 "$1/snapshots/$2/id" | tr -d ' '; }
# Files edited by hand get their checksum recomputed (design.md §3), so
# that what is tested is reached past it.
file_checksum="$( cd "$( dirname "${BASH_SOURCE[0]}" )/.." && pwd )/file-checksum"
# Sets A to now minus $2 half-hours.
budget() {
    local a=$(( $( date +%s%N ) - $2*hour/2 ))
    perl -e 'open F, "+<", $ARGV[0] or die; seek F, 8, 0; print F pack("q<", $ARGV[1])' \
         "$1/breadcrumb/cur" "$a"
    "$file_checksum" reseal "$1/breadcrumb/cur"
}
# forge <repository> <node> <from node directory> <timestamp>: a node made
# from another's files, its number and timestamp patched (design.md §3.2).
forge() {
    mkdir "$1/snapshots/$2"
    cp "$3/id" "$3/blob" "$1/snapshots/$2/"
    perl -e 'open F, "+<", $ARGV[0] or die; print F pack("Q<q<", $ARGV[1], $ARGV[2])' \
         "$1/snapshots/$2/id" "$2" "$4"
    "$file_checksum" reseal "$1/snapshots/$2/id"
    [[ ! -d "$1/snapshots/$(( $2 & ($2 - 1) ))" ]] || "$file_checksum" rechain "$1" "$2"
}
session() {   # from, to; status in rc
    rc=0
    "$D" send R="$1" cmd="$D" =receive =R="$2" > "$scratch/out" 2>&1 || rc=$?
}
forged() {   # mirror, source, options...
    local mirror=$1 from=$2; shift 2
    rc=0
    "$D" receive R="$mirror" cmd=python3 =-I ="$sender" ="$from" "${@/#/=}" \
         > "$scratch/out" 2>&1 || rc=$?
}
succeeded() { [[ $rc -eq 0 ]] || die "$label: failed: $( cat "$scratch/out" )"; }
failed()    { [[ $rc -ne 0 ]] || die "$label: did not fail: $( cat "$scratch/out" )"; }
says()      { grep -qF -- "$1" "$scratch/out" || die "$label: did not say '$1': $( cat "$scratch/out" )"; }
holds()     { [[ "$( nodes "$1" )" = "$2" ]] || die "$label: holds $( nodes "$1" ), not $2"; }
head_is()   {
    [[ "$( untrusted_begin "$1" )" = $(( $2 + 1 )) ]] \
        || die "$label: the breadcrumb's head is $(( $( untrusted_begin "$1" ) - 1 )), not $2"
}
fresh_mirror() { rm -rf "$1"; diffmonger init-mirror R="$1" min-duration-between-snapshots=1h; }
# Every node of $1 is in $2, byte for byte.
same_nodes() {
    local n
    for n in $( nodes "$1" ); do
        cmp -s "$1/snapshots/$n/id" "$2/snapshots/$n/id" \
            && cmp -s "$1/snapshots/$n/blob" "$2/snapshots/$n/blob" \
            || die "$label: node $n of $2 is not $1's"
    done
}

for d in "$dataset" "$target" "$target2"; do destroy "$d"; done
zfs create -u "$dataset"   # real ZFS snapshots only a dataset that exists
diffmonger init R="$S" encryption=false

# --------------------------
# 1. A library writing to standard output (1c).
# --------------------------
cat > "$scratch/noise.c" <<'EOF'
#define _GNU_SOURCE
#include <dirent.h>
#include <dlfcn.h>
#include <stdio.h>
static void noise(void)
{
    fputs("noise from a library\n", stdout);
    fflush(stdout);
}
DIR *opendir(char const *name)
{
    static DIR *(*real)(char const *);
    if (!real)
        real = (DIR *(*)(char const *)) dlsym(RTLD_NEXT, "opendir");
    noise();
    return real(name);
}
DIR *fdopendir(int fd)
{
    static DIR *(*real)(int);
    if (!real)
        real = (DIR *(*)(int)) dlsym(RTLD_NEXT, "fdopendir");
    noise();
    return real(fd);
}
EOF
cc -shared -fPIC -o "$scratch/noise.so" "$scratch/noise.c" -ldl

label=1c M="$scratch/mirror1"
snapshots_to 3
fresh_mirror "$M"
# receive, run as send's cmd, without a cmd of its own.
session_noisy_receive() {
    rc=0
    "$D" send R="$S" cmd=env =LD_PRELOAD="$scratch/noise.so" ="$D" =receive =R="$M" \
         > "$scratch/out" 2> "$scratch/err" || rc=$?
    cat "$scratch/err" >> "$scratch/out"
}
session_noisy_receive
succeeded
grep -qF "noise from a library" "$scratch/err" || die "$label: receive: the text is not on standard error"
same_nodes "$S" "$M"
snapshots_to 5
# send, run as receive's cmd, without a cmd of its own.
rc=0
"$D" receive R="$M" cmd=env =LD_PRELOAD="$scratch/noise.so" ="$D" =send =R="$S" \
     > "$scratch/out" 2> "$scratch/err" || rc=$?
cat "$scratch/err" >> "$scratch/out"
succeeded
grep -qF "noise from a library" "$scratch/err" || die "$label: send: the text is not on standard error"
[[ -d "$M/snapshots/5" ]] || die "$label: send: node 5 was not ingested"
same_nodes "$S" "$M"

# --------------------------
# 2. Forged nodes far above (6, 6b).
# --------------------------
label=6 M="$scratch/mirror2" F="$scratch/forged"
fresh_mirror "$M"
session "$S" "$M"
succeeded
greatest="$( nodes "$M" | awk '{ print $NF }' )"
head_is "$M" "$greatest"
rm -rf "$F"; cp -a "$S" "$F"; rm -rf "$F"/snapshots/*
t="$( ts "$S" "$greatest" )"
forge "$F" 1000000000 "$S/snapshots/$greatest" "$t"
before="$( tree "$M" )"
forged "$M" "$F"
failed
says "node 1000000000 lacks nodes of its Fenwick path"
[[ "$before" = "$( tree "$M" )" ]] || die "$label: the mirror changed"

label=6b
path="$( "$D" util/fenwick-path node=1000000000 | sort -n | grep -vx 0 | tr '\n' ' ' )"
# Each belonging with its parent, so that only quarantine stands in the way.
rm -r "$F/snapshots/1000000000"; cp -a "$S/snapshots/0" "$F/snapshots/0"
for n in $path; do
    [[ -d "$F/snapshots/$n" ]] || forge "$F" "$n" "$S/snapshots/$greatest" "$t"
done
expected="$( nodes "$M" )$path"
forged "$M" "$F"
succeeded
holds "$M" "$expected"
head_is "$M" "$greatest"
rc=0; "$D" list-nodes R="$M" show=quarantined > "$scratch/listed" 2> "$scratch/out" || rc=$?
succeeded
[[ "$( tr '\n' ' ' < "$scratch/listed" )" = "$path" ]] \
    || die "$label: list-nodes show=quarantined: $( tr '\n' ' ' < "$scratch/listed" )"
budget "$M" 20                  # 10h: ten numbers above the head
before="$( nodes "$M" )"
snapshots_to 7
session "$S" "$M"
failed
says "this mirror's greatest node is 1000000000, and the sender's newest is 7"
says "run discard on this mirror"
holds "$M" "$before"            # nothing below the forged nodes ingested
head_is "$M" "$greatest"        # and none of them graduated
diffmonger discard R="$M" after="$greatest"
session "$S" "$M"
succeeded
[[ "$( nodes "$M" | awk '{ print $NF }' )" = 7 ]] || die "$label: after discard, holds $( nodes "$M" )"

# --------------------------
# 3. The limit (8a, 8b).
# --------------------------
label=8a M="$scratch/mirror3" F="$scratch/forged3"
fresh_mirror "$M"
forged "$M" "$S" nodes=0,4
succeeded
head_is "$M" 4
holds "$M" "0 4 "
t="$( ts "$M" 4 )"
# 1,000,000 nodes above the head, 5 to 1000004: directories, of which only
# 5 (where the head moves) and 1000004 (the greatest, whose id discovery
# reads) have files.
python3 -I -c '
import os, sys
for n in range(5, 1000004):
    os.mkdir(f"{sys.argv[1]}/snapshots/{n}")' "$M"
forge "$M" 1000004 "$M/snapshots/4" "$t"
rmdir "$M/snapshots/5"
forge "$M" 5 "$M/snapshots/4" "$t"
rm -rf "$F"; cp -a "$S" "$F"; rm -rf "$F"/snapshots/*
cp -a "$M/snapshots/1000004" "$F/snapshots/"
forge "$F" 1000005 "$M/snapshots/4" "$t"
forge "$F" 1000006 "$M/snapshots/4" "$t"
budget "$M" 3                   # 1.5h: one number
forged "$M" "$F"
failed
says "this mirror holds 1000000 nodes above its breadcrumb, the limit"
[[ ! -e "$M/snapshots/1000005" ]] || die "$label: node 1000005 was ingested"
head_is "$M" 5                  # pruning ran, and shortened the queue

label=8b
forged "$M" "$F"
failed
says "this mirror holds 1000000 nodes above its breadcrumb, the limit"
[[ -d "$M/snapshots/1000005" ]] || die "$label: node 1000005 was not ingested"
[[ ! -e "$M/snapshots/1000006" ]] || die "$label: node 1000006 was ingested"
rm -rf "$M" "$F"

# --------------------------
# 4. A leftover, and a newest node without its whole alive-after set (11d).
# --------------------------
label=11d M="$scratch/mirror4" C="$scratch/copy4"
snapshots_to 12
fresh_mirror "$M"
forged "$M" "$S" nodes=0,4,8,10,11,12
succeeded
head_is "$M" 12
holds "$M" "$( alive 12 )"
forge "$M" 9 "$M/snapshots/8" "$( ts "$M" 8 )"       # dead at 12: left over
snapshots_to 16
rm -rf "$C"; cp -a "$S" "$C"; rm -r "$C/snapshots/15"
budget "$M" 10                  # 5h: up to 16
forged "$M" "$C" nodes=14,16
succeeded
! grep -qF warning "$scratch/out" || die "$label: warned: $( cat "$scratch/out" )"
head_is "$M" 16
holds "$M" "$( alive 16 | sed 's/\b15 //' )"

# --------------------------
# 5. Nodes changed on the sender after their ingestion (22).
# --------------------------
label=22 M="$scratch/mirror5" C="$scratch/copy5" K="$scratch/kept5"
fresh_mirror "$M"
session "$S" "$M"
succeeded
rm -rf "$K"; cp -a "$M/snapshots" "$K"
old="$( nodes "$M" )"
snapshots_to 17
rm -rf "$C"; cp -a "$S" "$C"
first="$( awk '{ print $1 }' <<< "$old" )"   # 0
second="$( awk '{ print $2 }' <<< "$old" )"
printf 'x' | dd of="$C/snapshots/$first/blob" bs=1 seek=3 conv=notrunc status=none
rm -r "$C/snapshots/$second"
session "$C" "$M"
succeeded
holds "$M" "${old}17 "
for n in $old; do
    cmp -s "$K/$n/id" "$M/snapshots/$n/id" && cmp -s "$K/$n/blob" "$M/snapshots/$n/blob" \
        || die "$label: node $n changed on the mirror"
done

# --------------------------
# 6. The lock (24, 33, 34).
# --------------------------
label=24
# A send to a command that touches held, once the lock is taken, and then
# sleeps, holds the lock meanwhile; in a session of its own, so that it and
# its child can be killed together.
rm -f "$scratch/held"
setsid "$D" send R="$S" cmd=sh =-c ="touch '$scratch/held'; exec sleep 60" \
    > /dev/null 2>&1 &
holder=$!
for ((i = 0; i != 100; i++)); do [[ -e "$scratch/held" ]] && break; sleep 0.1; done
[[ -e "$scratch/held" ]] || die "$label: the send holding the lock did not start"
before="$( tree "$S" )"
printf ': diffmonger snapshot R=%s (waits)\n' "$S" >&2
rc=0
timeout 3 "$D" snapshot R="$S" dataset="$dataset" > "$scratch/out" 2>&1 || rc=$?
(( rc == 124 )) || die "$label: snapshot did not wait for the lock held by send (exited $rc): $( cat "$scratch/out" )"
says "snapshot: waiting for the lock of $S."
[[ "$before" = "$( tree "$S" )" ]] || die "$label: snapshot changed the source while waiting"

label=34
kill -KILL -- "-$holder"
wait "$holder" 2> /dev/null || :
rc=0
timeout 10 "$D" list-nodes R="$S" > /dev/null 2> "$scratch/out" || rc=$?
succeeded
! grep -qF "waiting for the lock" "$scratch/out" \
    || die "$label: list-nodes said that it waited, the lock free: $( cat "$scratch/out" )"

# --------------------------
# 7. A copy of a mirror, without mirror-config (28a).
# --------------------------
label=28a M="$scratch/mirror7" C="$scratch/copy7"
fresh_mirror "$M"
forged "$M" "$S" nodes=0,16
succeeded
head_is "$M" 16
session "$S" "$M"                # 17 waits
succeeded
rm -rf "$C"; cp -a "$M" "$C"; rm "$C/mirror-config"
for mode in "" show=trusted show=quarantined show=all; do
    rc=0; "$D" list-nodes R="$M" $mode > "$scratch/a" 2> "$scratch/a.err" || rc=$?
    rca=$rc
    rc=0; "$D" list-nodes R="$C" $mode > "$scratch/b" 2> "$scratch/b.err" || rc=$?
    [[ $rc -eq $rca ]] || die "$label: list-nodes $mode exited $rc on the copy, $rca on the mirror"
    cmp -s "$scratch/a" "$scratch/b" || die "$label: list-nodes $mode printed otherwise on the copy"
    cmp -s <( sed "s#$M#R#g" "$scratch/a.err" ) <( sed "s#$C#R#g" "$scratch/b.err" ) \
        || die "$label: list-nodes $mode warned otherwise on the copy"
done
rc=0; "$D" restore R="$M" dataset="$target" < /dev/null > "$scratch/a" 2>&1 || rc=$?
rca=$rc
rc=0; "$D" restore R="$C" dataset="$target" < /dev/null > "$scratch/b" 2>&1 || rc=$?
(( rca != 0 && rc != 0 )) || die "$label: restore with no node: exited $rca on the mirror, $rc on the copy"
cmp -s <( sed "s#$M#R#g" "$scratch/a" ) <( sed "s#$C#R#g" "$scratch/b" ) \
    || die "$label: restore with no node failed otherwise on the copy: $( cat "$scratch/b" )"
for node in trusted latest; do
    destroy "$target"; destroy "$target2"
    diffmonger restore R="$M" dataset="$target" node=$node > /dev/null
    diffmonger restore R="$C" dataset="$target2" node=$node > /dev/null
    [[ "$( snapshots_of "$target" )" = "$( snapshots_of "$target2" )" ]] \
        || die "$label: node=$node: the copy restored $( snapshots_of "$target2" ), the mirror $( snapshots_of "$target" )"
done
destroy "$target"; destroy "$target2"

# --------------------------
# 8. Storage where the lock cannot be taken (30).
# --------------------------
cat > "$scratch/nolocks.c" <<'EOF'
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <unistd.h>
/* flock fails with ENOLCK on a descriptor of anything under NOLOCKS_UNDER
   (a physical path), as on storage that cannot be locked; elsewhere,
   zfs's included, it is the real one. */
int flock(int fd, int operation)
{
    static int (*real)(int, int);
    char const *under = getenv("NOLOCKS_UNDER");
    char link[64], target[PATH_MAX];
    snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
    ssize_t const n = readlink(link, target, sizeof target - 1);
    if (under && n > 0)
    {
        size_t const length = strlen(under);
        target[n] = 0;
        if (strncmp(target, under, length) == 0
            && (target[length] == 0 || target[length] == '/'))
        {
            errno = ENOLCK;
            return -1;
        }
    }
    if (!real)
        real = (int (*)(int, int)) dlsym(RTLD_NEXT, "flock");
    return real(fd, operation);
}
EOF
cc -shared -fPIC -o "$scratch/nolocks.so" "$scratch/nolocks.c" -ldl

label=30
before="$( tree "$S" )"
for cmd in "list-nodes R=$S" "restore R=$S dataset=$target"; do
    rc=0
    LD_PRELOAD="$scratch/nolocks.so" NOLOCKS_UNDER="$( realpath "$S" )" "$D" $cmd < /dev/null > "$scratch/out" 2>&1 || rc=$?
    failed
    says "Cannot take the lock"
    says "nolock=true"
    says "nolock=even-when-writing"
done
! zfs list -H -o name "$target" > /dev/null 2>&1 || die "$label: restore created $target"
for cmd in "list-nodes R=$S" "restore R=$S dataset=$target"; do
    rc=0
    LD_PRELOAD="$scratch/nolocks.so" NOLOCKS_UNDER="$( realpath "$S" )" "$D" $cmd nolock=true < /dev/null > "$scratch/out" 2>&1 || rc=$?
    succeeded
done
[[ "$( snapshots_of "$target" )" = "$( path_of 17 )" ]] \
    || die "$label: restore with nolock=true restored $( snapshots_of "$target" )"
[[ "$before" = "$( tree "$S" )" ]] || die "$label: the source changed"

destroy "$target"; destroy "$target2"
zfs destroy -R "$dataset"
rm -rf "$scratch"
echo PASS
exit 0
}
