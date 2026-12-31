#!/usr/bin/env bash
{

# Regression test: verify (design.md §8.15).
#
# On an encrypted source of 7 snapshots (nodes 0 2 4 5 6; the head 6, whose
# Fenwick path is 0 4 6) and a mirror of it.
#
# 1. verify passes on the source and on the mirror: exit 0, nothing
#    printed, nothing changed.
# 2. On a copy, each damage makes verify fail, exiting 1, naming what is
#    wrong, and changing nothing:
#    a. a byte of node 5's blob;
#    b. a byte of node 5's id, its checksum left as it was;
#    c. node 4 removed, which node 5's Fenwick path holds (R7);
#    d. node 6, the breadcrumb's head, removed (R5);
#    e. a byte of repository-uuid, keys/public, the key slot, and, on the
#       mirror, mirror-config;
#    f. node 0's blob and node 5's both damaged: node 0 is named, the first
#       in increasing order, where verify stops;
#    g. the layout: breadcrumb/ removed;
#    h. the identity: keys/public removed (R14), a slot planted under a
#       name that is not its fingerprint (R14), repository-uuid removed
#       (R13), and initargs naming a grammar this build does not know;
#    i. node 5's id, its checksum recomputed: its timestamp set to 0 (R11),
#       and its session key removed (cryptographic-design.md §2).
# 3. A backend identifier the driver cannot decode, in an id whose checksum
#    matches: verify passes (it leaves the backend's part undecoded, as a
#    mirror stores it), where list-nodes stops below it, exiting 2.
#
# Shown to fail against scratch builds:
# with the blob's check removed, 2a ("2a: exited 0, not 1"); with the
# Fenwick path's, 2c ("2c: exited 0, not 1"); with the head's, 2d ("2d:
# exited 0, not 1"); with the key slots not read, 2e ("2e keys: exited 0,
# not 1"); and with the backend identifier decoded (read_id() for
# readNodeEntry()), 3 ("3: exited 1, not 0"); with no check of the layout,
# the identity or what an id's fields say, every case of 2g to 2i (each
# exits 0).

set -eo pipefail

warn() { printf "%s\n" "$*" >&2; }
die()  { warn "$@"; exit 1; }

[[ -n "$DIFFMONGER_CMD" && -x "$DIFFMONGER_CMD" ]] \
    || die "DIFFMONGER_CMD=path DIFFMONGER_DATASET=dataset $0"
[[ -n "$DIFFMONGER_DATASET" ]] || die "DIFFMONGER_DATASET=dataset is needed"

D="$DIFFMONGER_CMD"
dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset"
scratch="$( mktemp -d "$PWD/$USER-diffmonger.XXXXXXXXXXXX" )"
S="$scratch/source" M="$scratch/mirror" X="$scratch/copy"

diffmonger() {
    printf ': diffmonger %s\n' "$*" >&2
    "$D" "$@" || die "cmd failed: diffmonger $*"
}
destroy() { zfs list -H -o name "$1" > /dev/null 2>&1 && zfs destroy -R "$1" || :; }
digest() { ( cd "$1" && find . -type f -exec md5sum {} + | sort ); }
nodes() { ls "$1/snapshots" | sort -n | tr '\n' ' '; }
# A byte of file $1, at offset $2, changed (its bits inverted, so that it
# changes whatever it was); the checksum left as it was.
damage() {
    perl -e 'open F, "+<:raw", $ARGV[0] or die; seek F, $ARGV[1], 0; read F, my $b, 1;
             seek F, $ARGV[1], 0; print F chr(255 - ord $b); close F or die' "$1" "$2"
}

# passes <label> <repository>: verify exits 0, printing nothing, changing
# nothing.
passes() {
    local before rc=0
    before="$( digest "$2" )"
    printf ': diffmonger verify R=%s\n' "$2" >&2
    "$D" verify R="$2" > "$scratch/out" 2>&1 || rc=$?
    (( rc == 0 )) || die "$1: exited $rc, not 0: $( cat "$scratch/out" )"
    [[ ! -s "$scratch/out" ]] || die "$1: printed $( cat "$scratch/out" )"
    [[ "$( digest "$2" )" = "$before" ]] || die "$1: the repository changed"
}
# fails <label> <repository> <message>: verify exits 1, saying the message
# on standard error and printing nothing on standard output, changing
# nothing.
fails() {
    local before rc=0
    before="$( digest "$2" )"
    printf ': diffmonger verify R=%s (must fail)\n' "$2" >&2
    "$D" verify R="$2" > "$scratch/out" 2> "$scratch/err" || rc=$?
    cat "$scratch/err" >&2
    (( rc == 1 )) || die "$1: exited $rc, not 1"
    [[ ! -s "$scratch/out" ]] || die "$1: printed $( cat "$scratch/out" )"
    grep -qF -- "$3" "$scratch/err" || die "$1: does not say '$3'"
    [[ "$( digest "$2" )" = "$before" ]] || die "$1: the repository changed"
}
fresh() { rm -rf "$X"; cp -a "$1" "$X"; }
# Files edited to reach a check past their checksum get it recomputed
# (design.md §3).
file_checksum="$( cd "$( dirname "${BASH_SOURCE[0]}" )/.." && pwd )/file-checksum"

destroy "$dataset"
zfs create -u "$dataset"
printf secret > "$scratch/pw"
diffmonger create-repository-key name=test opslimit=1 memlimit=8K \
           new-passphrase-fd="file://$scratch/pw" | diffmonger init R="$S"
for _ in 1 2 3 4 5 6 7; do diffmonger snapshot R="$S" dataset="$dataset" > /dev/null; done
[[ "$( nodes "$S" )" = "0 2 4 5 6 " ]] || die "setup: the source holds $( nodes "$S" )"
diffmonger init-mirror R="$M" min-duration-between-snapshots=1s
diffmonger send R="$S" cmd="$D" =receive =R="$M" 2> /dev/null
[[ "$( nodes "$M" )" = "0 2 4 5 6 " ]] || die "setup: the mirror holds $( nodes "$M" )"

# --------------------------
# 1. verify passes.
# --------------------------
passes "1: the source" "$S"
passes "1: the mirror" "$M"

# --------------------------
# 2. Each damage fails it.
# --------------------------
fresh "$S"; damage "$X/snapshots/5/blob" 3
fails "2a" "$X" "Node 5: its blob does not match the checksum in its id"

fresh "$S"; damage "$X/snapshots/5/id" 8
fails "2b" "$X" "Node 5: its id is malformed (its checksum does not match its content)"

fresh "$S"; rm -r "$X/snapshots/4"
fails "2c" "$X" "Node 5 cannot be restored: its Fenwick path lacks 4"

fresh "$S"; rm -r "$X/snapshots/6"
fails "2d" "$X" "The breadcrumb's head, node 6, is not present"

fresh "$S"; damage "$X/repository-uuid" 0
fails "2e repository-uuid" "$X" "repository-uuid is not 16 bytes and their checksum"
fresh "$S"; damage "$X/keys/public" 0
fails "2e keys/public" "$X" "keys/public is not 1248 bytes of public keys and their checksum"
fresh "$S"; slot="$( ls "$X/keys" | grep -v public )"; damage "$X/keys/$slot" 10
fails "2e keys" "$X" "keys/$slot is neither a key slot nor a tombstone"
fresh "$M"; damage "$X/mirror-config" 0
fails "2e mirror-config" "$X" "mirror-config: it is malformed"

fresh "$S"; damage "$X/snapshots/0/blob" 3; damage "$X/snapshots/5/blob" 3
fails "2f" "$X" "Node 0: its blob does not match the checksum in its id"

fresh "$S"; rm -r "$X/breadcrumb"
fails "2g" "$X" "breadcrumb is not a directory"

fresh "$S"; rm "$X/keys/public"
fails "2h keys/public" "$X" "Its initargs enable encryption, but it has no keys/public (R14)"
fresh "$S"; cp "$X/keys/$slot" "$X/keys/000000000"
fails "2h planted slot" "$X" "The key slot 000000000 is not valid under keys/public"
fresh "$S"; rm "$X/repository-uuid"
fails "2h repository-uuid" "$X" "It has initargs but no repository-uuid (R13)"
fresh "$S"; damage "$X/initargs" 0; "$file_checksum" reseal "$X/initargs"
fails "2h initargs" "$X" "grammar"

fresh "$S"
perl -e 'open F, "+<:raw", $ARGV[0] or die; seek F, 8, 0; print F pack("q<", 0); close F or die' \
     "$X/snapshots/5/id"
"$file_checksum" reseal "$X/snapshots/5/id"
fails "2i timestamp" "$X" "Node 5's timestamp is below that of the node before it (R11)"
fresh "$S"
python3 -I -c '
import sys
p = sys.argv[1]
b = open(p, "rb").read()[:-16]   # the record, less the file checksum
at = len(b) - 17 - 32 - 1121     # the optional session key, then the blob and the parent checksums
assert b[at] == 1
open(p, "wb").write(b[:at] + b"\0" + b[-49:] + bytes(16))
' "$X/snapshots/5/id"
"$file_checksum" reseal "$X/snapshots/5/id"
fails "2i session key" "$X" "the id of node 5 holds no session key, but encryption is enabled"

# --------------------------
# 3. A backend identifier the driver cannot decode, its checksum matching.
# --------------------------
fresh "$M"
damage "$X/snapshots/5/id" 20
"$file_checksum" reseal "$X/snapshots/5/id"
passes "3" "$X"
rc=0; "$D" list-nodes R="$X" > /dev/null 2>&1 || rc=$?
(( rc == 2 )) || die "3: list-nodes exited $rc, not 2"

rm -rf "$scratch"
destroy "$dataset"
printf 'PASS\n' >&2
exit 0
}
