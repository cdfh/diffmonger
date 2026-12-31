#!/usr/bin/env bash
{

# Regression test: diffmonger failing partway through a stream to or from a
# zfs child, with more than a pipe buffer (64 KiB) still to pass, does not
# hang: the pipe's end is closed before the child is waited on (design.md
# §4.1, "Starting children"; design/testing.md §4).
#
# A send's stream is made larger than the backend's own by the padder, the
# zfs driver's zfs-cmd, which runs zfs and, after a send, writes PAD more bytes
# of zeros into the pipe. Failures are made by the preloaded library
# (test/interrupt.sh). A run that hangs is stopped after 60 s and fails the
# test. No large stream reaches the disk, which it would wear: the padded
# stream's first write to blob fails.
#
# 1. snapshot, the child (zfs send) writing 1 MiB more than its stream:
#    the first write of blob fails with EIO, before anything is written.
#    snapshot fails, naming the error, leaving no child running; the next
#    snapshot (no padding) succeeds and verify passes.
# 2. The same, the repository encrypted (diffmonger encrypts as it reads).
# 3. restore, the child (zfs receive) reading, of an encrypted node 0 (the
#    stream passes through diffmonger, which decrypts it): the first read
#    of its blob fails with EIO, the child waiting for its stream. restore
#    fails, leaving no child running. The size of the stream does not
#    matter here: a child reading waits for as long as the pipe's write end
#    is open.
#
# Shown to fail against scratch builds whose
# store_snapshot() and stream_node() keep a copy of the pipe's end open
# until after waiting for the child: "plain: snapshot: hung", and, with
# only stream_node()'s, "restore: hung".

set -eo pipefail

warn() { printf "%s\n" "$*" >&2; }
die()  { warn "$@"; exit 1; }

[[ -n "$DIFFMONGER_CMD" && -x "$DIFFMONGER_CMD" && -n "$DIFFMONGER_DATASET" ]] \
    || die "DIFFMONGER_CMD=path DIFFMONGER_DATASET=dataset $0"

D="$( cd "$( dirname "$DIFFMONGER_CMD" )" && pwd )/$( basename "$DIFFMONGER_CMD" )"
dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset"
restored="$DIFFMONGER_DATASET/diffmonger-temporary-restored"
scratch="$( mktemp -d "$PWD/$USER-diffmonger.XXXXXXXXXXXX" )"
. "$( dirname "${BASH_SOURCE[0]}" )/../interrupt.sh"
interrupt_build "$scratch"
R="$scratch/place/repository"
mkdir "$scratch/place"
export INTERRUPT_UNDER="$scratch/place"

destroy() { zfs list -H -o name "$1" > /dev/null 2>&1 && zfs destroy -R "$1" || :; }

cat > "$scratch/padder" <<'EOF'
#!/usr/bin/env bash
# The driver's zfs-cmd: runs zfs, then, after a send, PAD bytes of zeros.
"$@" || exit
[[ "$2" != send || -z "$PAD" ]] || head -c "$PAD" /dev/zero
EOF
chmod +x "$scratch/padder"
padded=( zfs-cmd="$scratch/padder" =zfs )

printf secret > "$scratch/pw"
"$D" create-repository-key name=k opslimit=1 memlimit=8K new-passphrase-fd="file://$scratch/pw" \
    > "$scratch/keys" || die "create-repository-key failed"

fresh() {   # fresh plain|encrypted: a new repository, and its dataset
    rm -rf "$R"
    destroy "$dataset"
    destroy "$restored"
    if [[ "$1" = encrypted ]]; then
        "$D" init R="$R" < "$scratch/keys" > /dev/null || die "init failed"
    else
        "$D" init R="$R" encryption=false > /dev/null || die "init failed"
    fi
    zfs create -u "$dataset"
}
# No padder left running.
no_child() {
    ! pgrep -f "$scratch/padder" > /dev/null || die "$1: a child was left running"
}
# The number of the change or read in a report whose line matches $2.
numbered() { sed -n "s|^\\(r\\?[0-9]*\\) $2\$|\\1|p" "$1" | head -n1 | tr -d r; }

# 1 and 2. snapshot.
for kind in plain encrypted; do
    label="${kind}: snapshot"
    fresh "$kind"
    rm -f "$INTERRUPT_REPORT"
    interrupted "$D" snapshot R="$R" dataset="$dataset" "${padded[@]}" > /dev/null 2>&1 \
        || die "$label: the counting run failed"
    k="$( numbered "$INTERRUPT_REPORT" "write $R/temporary-snapshot/blob" )"
    [[ -n "$k" ]] || die "$label: no write of blob in a snapshot"
    fresh "$kind"
    rm -f "$INTERRUPT_REPORT"
    rc=0
    PAD=1048576 INTERRUPT_AT=$k INTERRUPT_ERRNO=EIO \
        interrupted "$D" snapshot R="$R" dataset="$dataset" "${padded[@]}" \
        > /dev/null 2> "$scratch/err" || rc=$?
    (( rc != 124 )) || die "$label: hung"
    (( rc != 0 )) || die "$label: succeeded despite the failure"
    grep -qx "fired $k" "$INTERRUPT_REPORT" || die "$label: the failure was not injected"
    grep -q "Input/output error" "$scratch/err" \
        || die "$label: the error is not named: $( cat "$scratch/err" )"
    no_child "$label"
    "$D" snapshot R="$R" dataset="$dataset" > /dev/null 2> "$scratch/err" \
        || die "$label: the next snapshot failed: $( cat "$scratch/err" )"
    "$D" verify R="$R" > /dev/null 2> "$scratch/err" \
        || die "$label: verify failed: $( cat "$scratch/err" )"
done

# 3. restore.
label="restore"
fresh encrypted
"$D" snapshot R="$R" dataset="$dataset" > /dev/null || die "$label: snapshot failed"
blob="$( realpath "$R/snapshots/0/blob" )"
rm -f "$INTERRUPT_REPORT"
INTERRUPT_READS=0 interrupted "$D" restore R="$R" dataset="$restored" \
    passphrase-fd="file://$scratch/pw" > /dev/null 2>&1 || :
k="$( grep -E "^r[0-9]+ read $blob\$" "$INTERRUPT_REPORT" | sed -n '1s/^r\([0-9]*\) .*/\1/p' )"
[[ -n "$k" ]] || die "$label: the blob was not read"
destroy "$restored"
rm -f "$INTERRUPT_REPORT"
rc=0
INTERRUPT_READS=$k INTERRUPT_ERRNO=EIO interrupted "$D" restore R="$R" dataset="$restored" \
    passphrase-fd="file://$scratch/pw" > /dev/null 2> "$scratch/err" || rc=$?
(( rc != 124 )) || die "$label: hung"
(( rc != 0 )) || die "$label: succeeded despite the failure"
grep -qx "fired r$k" "$INTERRUPT_REPORT" || die "$label: the failure was not injected"
no_child "$label"
! pgrep -f "receive.*$restored" > /dev/null || die "$label: zfs receive was left running"

rm -rf "$scratch"
destroy "$dataset"
destroy "$restored"
echo PASS
}
