#!/usr/bin/env bash
{

# Regression test: the backend's version, recorded with each node
# ({concept:backend-version}; design.md §3.2, §8.1, §8.5, §8.17, §9.2;
# cryptographic-design.md §2).
#
# The backend's version is what `zfs --version` prints. To give it another
# value, or make it fail, on real ZFS as on the fake, the driver's zfs-cmd is a
# wrapper that answers --version itself, from a file, and runs zfs for
# everything else.
#
# 1. snapshot records what zfs --version printed with each node, in clear in
#    an unencrypted repository's id; dump-backend-versions prints it, with
#    no passphrase: a heading per node, the text indented, and "(same as
#    node N)" where it is the text last shown; a version that changes and
#    changes back is shown each time, also once pruning has removed nodes. list-nodes shows nothing of it. The
#    dump changes nothing.
# 2. A text is shown a line to a line, every byte outside printable ASCII
#    escaped, so that a text holding a heading does not pass for one; a
#    text with no newline at its end, and one of a single newline.
# 3. A backend that cannot say its version (it fails, or prints nothing)
#    fails snapshot, which says ignore-version-failure=true, and leaves no
#    node and no backend snapshot. With ignore-version-failure=true the
#    snapshot is taken, with a warning, and the node records what was
#    printed and the failure.
# 4. A text of exactly 65536 bytes is recorded whole; a longer one is cut
#    to 65536 bytes, the cut marked, and the snapshot taken.
# 5. A mirror holds the same texts. A sender whose id holds a text of 65537
#    bytes is refused, the mirror unchanged; in a repository whose id holds
#    one, list-nodes and dump-backend-versions stop below it, with status 2.
# 6. With encryption the id holds neither text in clear; the dump needs the
#    passphrase, and with a wrong one prints nothing. A text altered in an
#    id is reported under its heading, the dump goes on, and exits 2; the
#    node still restores, and verify accepts it.
# 7. snapshot-import records its own backend's version, not the exported
#    node's; if its backend cannot say, the export stops at node 0, having
#    created nothing, and with ignore-version-failure=true goes through.
#
# Shown to fail against the fake, each on a scratch build with one change:
# with "same as" never said, "1: dump"; with
# a text's lines printed unindented, "1: dump" (node 0's own text), and
# unescaped, "2: dump"; with the version asked for after the backend
# snapshot is taken, "3: failing: the repository was changed"; with the
# codec's bound on the text removed, "5: an id with 65537 bytes of text was
# ingested"; with the text encrypted under the session key itself, and
# still opened under the derived key, "6: dump exited 2".

set -eo pipefail

warn() { printf "%s\n" "$*" >&2; }
die()  { warn "$@"; exit 1; }

[[ -n "$DIFFMONGER_CMD" && -x "$DIFFMONGER_CMD" && -n "$DIFFMONGER_DATASET" ]] \
    || die "DIFFMONGER_CMD=path DIFFMONGER_DATASET=dataset $0"

D="$DIFFMONGER_CMD"
here="$( cd "$( dirname "${BASH_SOURCE[0]}" )" && pwd )"
file_checksum="$here/../file-checksum"
sender="$here/stream-sender.py"
dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset"
dataset2="$DIFFMONGER_DATASET/diffmonger-temporary-dataset2"
target="$DIFFMONGER_DATASET/diffmonger-temporary-dataset3"
scratch="$( mktemp -d "$PWD/$USER-diffmonger.XXXXXXXXXXXX" )"
S="$scratch/source" M="$scratch/mirror" E="$scratch/encrypted" N="$scratch/new"
out="$scratch/out" err="$scratch/err"

destroy() { zfs list -H -o name "$1" > /dev/null 2>&1 && zfs destroy -R "$1" || :; }
nodes()   { ls "$1/snapshots" | sort -n | tr '\n' ' '; }
snaps()   { zfs list -H -t snapshot -d 1 -o name "$1" 2> /dev/null | sort | tr '\n' ' '; }
digest()  { ( cd "$1" && find . -type f -exec md5sum {} + | sort ); }
ts()      { "$D" list-nodes R="$1" | awk -v n="$2" '$1 == n { print $2 }'; }
has()     { grep -qF -- "$1" "$2" || die "$label: does not say '$1': $( head -c 600 "$2" )"; }

# The driver's zfs-cmd: zfs, but for --version, which prints the file text and
# exits with the status in the file status (0 without one).
cat > "$scratch/version-cmd" <<SH
#!/usr/bin/env bash
if [[ "\$2" = --version ]]; then
    cat "$scratch/text"
    exit "\$( cat "$scratch/status" 2> /dev/null || echo 0 )"
fi
exec "\$@"
SH
chmod +x "$scratch/version-cmd"
zcmd=( "zfs-cmd=$scratch/version-cmd" =zfs )
version() { printf '%s' "$1" > "$scratch/text"; rm -f "$scratch/status"; }

# snapshot [repository [dataset]]; its status in rc.
snapshot() {
    rc=0
    "$D" snapshot R="${1:-$S}" dataset="${2:-$dataset}" "${zcmd[@]}" "${@:3}" > "$out" 2> "$err" \
        || rc=$?
}
taken() { (( rc == 0 )) || die "$label: snapshot failed: $( cat "$err" )"; }
# dump <repository> [parameter…]: standard output in $out, status in rc.
dump() {
    rc=0
    "$D" dump-backend-versions R="$1" "${@:2}" > "$out" 2> "$err" < /dev/null || rc=$?
}

destroy "$dataset"; destroy "$dataset2"; destroy "$target"
zfs create -u "$dataset"

# --------------------------
# 1. Recorded, and dumped.
# --------------------------
label=1
A=$'zfs-9.9.1-1\nzfs-kmod-9.9.1-1\n' B=$'zfs-9.9.2-1\nzfs-kmod-9.9.1-1\n'
"$D" init R="$S" encryption=false
# Node 0 through zfs itself: what it prints is what is recorded.
rc=0; "$D" snapshot R="$S" dataset="$dataset" > "$out" 2> "$err" || rc=$?; taken
zfs --version > "$scratch/real"
[[ "$( "$file_checksum" version "$S/snapshots/0/id" | md5sum )" = "$( md5sum < "$scratch/real" )" ]] \
    || die "1: node 0's id does not hold what zfs --version prints"
version "$A"; snapshot; taken; snapshot; taken
version "$B"; snapshot; taken
[[ "$( nodes "$S" )" = "0 1 2 3 " ]] || die "1: the repository holds $( nodes "$S" )"
[[ "$( "$file_checksum" version "$S/snapshots/3/id" )"$'\n' = "$B" ]] \
    || die "1: node 3's id does not hold its text in clear"
before="$( digest "$S" )"
dump "$S"
(( rc == 0 )) || die "1: dump exited $rc: $( cat "$err" )"
[[ ! -s "$err" ]] || die "1: dump warned: $( cat "$err" )"
{
    printf '=== Node 0 (%s) ===\n' "$( ts "$S" 0 )"
    sed 's/^/    /' "$scratch/real"
    printf '\n=== Node 1 (%s) ===\n    zfs-9.9.1-1\n    zfs-kmod-9.9.1-1\n' "$( ts "$S" 1 )"
    printf '\n=== Node 2 (%s) ===\n(same as node 1)\n' "$( ts "$S" 2 )"
    printf '\n=== Node 3 (%s) ===\n    zfs-9.9.2-1\n    zfs-kmod-9.9.1-1\n' "$( ts "$S" 3 )"
} > "$scratch/expected"
cmp -s "$out" "$scratch/expected" \
    || die "1: dump: $( diff "$scratch/expected" "$out" )"
[[ "$before" = "$( digest "$S" )" ]] || die "1: the dump changed the repository"
# Back to the first version, in node 4, which prunes node 1: the text is
# shown again, since the one last shown is another.
version "$A"; snapshot; taken
[[ "$( nodes "$S" )" = "0 2 3 4 " ]] || die "1: the repository holds $( nodes "$S" )"
dump "$S"
[[ "$( tail -n 3 "$out" )" = "=== Node 4 ($( ts "$S" 4 )) ==="$'\n'"    zfs-9.9.1-1"$'\n'"    zfs-kmod-9.9.1-1" ]] \
    || die "1: a version that changes back: $( cat "$out" )"
[[ "$( grep -c '^(same as node ' "$out" )" = 0 ]] || die "1: dump: $( cat "$out" )"
"$D" list-nodes R="$S" > "$out"
! grep -q '9\.9\.' "$out" || die "1: list-nodes shows the version"

# --------------------------
# 2. Escaped, a line to a line.
# --------------------------
label=2
version $'=== Node 9 (2026-01-01T00:00:00Z) ===\n(same as node 0)\n\ttab \\ back\x1b[31m\r\n\nlast'
snapshot; taken                 # node 5
version $'\n'; snapshot; taken  # node 6
dump "$S"
(( rc == 0 )) || die "2: dump exited $rc: $( cat "$err" )"
# Nodes 0, 2, 4, 5 and 6 are present; node 4's text is node 2's.
[[ "$( grep -c '^===' "$out" )" = 5 ]] || die "2: headings: $( cat "$out" )"
[[ "$( grep '^(' "$out" )" = "(same as node 2)" ]] || die "2: words at the margin: $( cat "$out" )"
{
    printf '=== Node 5 (%s) ===\n' "$( ts "$S" 5 )"
    printf '%s\n' '    === Node 9 (2026-01-01T00:00:00Z) ===' '    (same as node 0)' \
           '    \x09tab \\ back\x1b[31m\x0d' '    ' '    last' ''
    printf '=== Node 6 (%s) ===\n    \n' "$( ts "$S" 6 )"
} > "$scratch/expected"
sed -n '/^=== Node 5 /,$p' "$out" > "$scratch/tail"
cmp -s "$scratch/tail" "$scratch/expected" \
    || die "2: dump: $( diff "$scratch/expected" "$scratch/tail" )"

# --------------------------
# 3. A backend that cannot say.
# --------------------------
label=3
refused() {
    (( rc == 1 )) || die "3: $1: snapshot exited $rc: $( cat "$err" )"
    has "ignore-version-failure=true" "$err"; has "Nothing was changed" "$err"; has "$2" "$err"
    [[ "$before" = "$( digest "$S" )" ]] || die "3: $1: the repository was changed"
    [[ "$before_snaps" = "$( snaps "$dataset" )" ]] || die "3: $1: a backend snapshot was left"
}
before="$( digest "$S" )"; before_snaps="$( snaps "$dataset" )"
version $'half a ver'; echo 3 > "$scratch/status"
snapshot; refused "failing" "exit code: 3"
version ''
snapshot; refused "silent" "printed nothing"
version $'half a ver'; echo 3 > "$scratch/status"
snapshot "$S" "$dataset" ignore-version-failure=true; taken   # node 7
has "Warning: the backend's version could not be had" "$err"
dump "$S"
(( rc == 0 )) || die "3: dump exited $rc: $( cat "$err" )"
sed -n '/^=== Node 7 /,$p' "$out" > "$scratch/tail"
[[ "$( sed -n 2p "$scratch/tail" )" = "    half a ver" ]] || die "3: dump: $( cat "$scratch/tail" )"
[[ "$( sed -n 3p "$scratch/tail" )" = "    [diffmonger: incomplete: "*"exit code: 3]" ]] \
    || die "3: dump: $( cat "$scratch/tail" )"
[[ "$( wc -l < "$scratch/tail" )" = 3 ]] || die "3: dump: $( cat "$scratch/tail" )"

# --------------------------
# 4. The longest text, and one longer.
# --------------------------
label=4
field_size() { "$file_checksum" version "$1" | wc -c; }
version "$( head -c 65535 /dev/zero | tr '\0' v )"$'\n'
snapshot; taken                                               # node 8
[[ "$( field_size "$S/snapshots/8/id" )" = 65536 ]] || die "4: 65536 bytes were not kept whole"
cmp -s <( "$file_checksum" version "$S/snapshots/8/id" ) "$scratch/text" \
    || die "4: 65536 bytes were changed"
version "$( head -c 70000 /dev/zero | tr '\0' w )"
snapshot; taken                                               # node 9
[[ "$( field_size "$S/snapshots/9/id" )" = 65536 ]] \
    || die "4: a longer text was recorded as $( field_size "$S/snapshots/9/id" ) bytes"
"$file_checksum" version "$S/snapshots/9/id" > "$scratch/field"
[[ "$( tail -n 1 "$scratch/field" )" = "[diffmonger: cut here: "*"65536 bytes"* ]] \
    || die "4: the cut is not marked: $( tail -c 200 "$scratch/field" )"
[[ "$( head -n 1 "$scratch/field" | tr -d w | wc -c )" = 1 ]] || die "4: the text is not its beginning"
"$D" verify R="$S" || die "4: verify refuses the source"

# --------------------------
# 5. A mirror; a text too long.
# --------------------------
label=5
"$D" init-mirror R="$M" min-duration-between-snapshots=1h
"$D" send R="$S" cmd="$D" =receive =R="$M" || die "5: send failed"
dump "$S"; mv "$out" "$scratch/dump-source"
dump "$M"
(( rc == 0 )) || die "5: dump exited $rc: $( cat "$err" )"
cmp -s "$out" "$scratch/dump-source" || die "5: the mirror's dump differs from the source's"

version "$A"; snapshot; taken                                 # node 10
cp -a "$S" "$scratch/forged"
head -c 65537 /dev/zero | tr '\0' x > "$scratch/long"
"$file_checksum" version "$scratch/forged/snapshots/10/id" "$scratch/long"
before="$( digest "$M" )"
rc=0
"$D" receive R="$M" cmd=python3 =-I ="$sender" ="$scratch/forged" > "$out" 2> "$err" || rc=$?
(( rc == 1 )) && [[ ! -d "$M/snapshots/10" ]] \
    || die "5: an id with 65537 bytes of text was ingested (status $rc)"
has "a backend version of more than 65536 bytes" "$err"
[[ "$before" = "$( digest "$M" )" ]] || die "5: the refusal changed the mirror"
for command in "list-nodes show=all" dump-backend-versions; do
    rc=0; "$D" $command R="$scratch/forged" > "$out" 2> "$err" || rc=$?
    (( rc == 2 )) || die "5: $command exited $rc, not 2: $( cat "$err" )"
    has "the id of node 10 cannot be read" "$err"
    ! grep -qE '^(10$|=== Node 10 )' "$out" || die "5: $command used node 10"
    grep -qE '^(9$|=== Node 9 )' "$out" || die "5: $command did not reach node 9"
done
"$D" send R="$S" cmd="$D" =receive =R="$M" || die "5: the honest send failed afterwards"

# --------------------------
# 6. Encrypted.
# --------------------------
label=6
printf secret > "$scratch/pw"; printf wrong > "$scratch/wrong"
P="passphrase-fd=file://$scratch/pw"
destroy "$dataset2"; zfs create -u "$dataset2"
"$D" create-repository-key name=k opslimit=1 memlimit=8K new-passphrase-fd="file://$scratch/pw" \
    | "$D" init R="$E" > /dev/null || die "6: init failed"
version "$A"; snapshot "$E" "$dataset2"; taken
version "$B"; snapshot "$E" "$dataset2"; taken; snapshot "$E" "$dataset2"; taken
[[ "$( "$file_checksum" version "$E/snapshots/0/id" | wc -c )" = $(( ${#A} + 16 )) ]] \
    || die "6: the encrypted text is not the text and a 16-byte tag"
! grep -qa '9\.9\.' "$E"/snapshots/*/id || die "6: an id holds the text in clear"
cmp -s <( "$file_checksum" version "$E/snapshots/1/id" ) \
       <( "$file_checksum" version "$E/snapshots/2/id" ) \
    && die "6: two nodes hold the same ciphertext of the same text"
dump "$E" "$P"
(( rc == 0 )) || die "6: dump exited $rc: $( cat "$err" )"
{
    printf '=== Node 0 (%s) ===\n    zfs-9.9.1-1\n    zfs-kmod-9.9.1-1\n' "$( ts "$E" 0 )"
    printf '\n=== Node 1 (%s) ===\n    zfs-9.9.2-1\n    zfs-kmod-9.9.1-1\n' "$( ts "$E" 1 )"
    printf '\n=== Node 2 (%s) ===\n(same as node 1)\n' "$( ts "$E" 2 )"
} > "$scratch/expected"
cmp -s "$out" "$scratch/expected" || die "6: dump: $( diff "$scratch/expected" "$out" )"
dump "$E" "passphrase-fd=file://$scratch/wrong"
(( rc == 1 )) && [[ ! -s "$out" ]] || die "6: a wrong passphrase: status $rc, printing $( cat "$out" )"

# Node 1's text altered: its last byte, in the tag. Node 2 was made from
# node 0, so node 1's id can change without parting anything.
"$file_checksum" version "$E/snapshots/1/id" \
    | perl -0777 -pe 'substr($_, -1) ^= "\x01"' > "$scratch/altered"
"$file_checksum" version "$E/snapshots/1/id" "$scratch/altered"
dump "$E" "$P"
(( rc == 2 )) || die "6: an altered text: dump exited $rc, not 2: $( cat "$err" )"
has "the backend version of node 1 cannot be read" "$err"
{
    printf '=== Node 0 (%s) ===\n    zfs-9.9.1-1\n    zfs-kmod-9.9.1-1\n' "$( ts "$E" 0 )"
    printf '\n=== Node 1 (%s) ===\n(cannot be read: ' "$( ts "$E" 1 )"
} > "$scratch/expected"
cmp -s <( head -c "$( wc -c < "$scratch/expected" )" "$out" ) "$scratch/expected" \
    || die "6: an altered text: dump: $( cat "$out" )"
[[ "$( tail -n 3 "$out" )" = "=== Node 2 ($( ts "$E" 2 )) ==="$'\n'"    zfs-9.9.2-1"$'\n'"    zfs-kmod-9.9.1-1" ]] \
    || die "6: the dump did not go on to node 2: $( cat "$out" )"
"$D" verify R="$E" || die "6: verify refuses an id whose text was altered"
destroy "$target"
"$D" restore R="$E" node=1 dataset="$target" "$P" "${zcmd[@]}" > "$out" 2> "$err" \
    || die "6: node 1 does not restore: $( cat "$err" )"
destroy "$target"

# --------------------------
# 7. An import records its own backend's version.
# --------------------------
label=7
C=$'zfs-9.9.3-1\n'
import=( cmd="$D" =snapshot-import =R="$N" =dataset="$target" "=zfs-cmd=$scratch/version-cmd" ==zfs )
"$D" init R="$N" encryption=false
version "$C"; echo 1 > "$scratch/status"
before="$( digest "$N" )"
rc=0; "$D" export-repository R="$S" node=10 "${import[@]}" > "$out" 2> "$err" || rc=$?
(( rc != 0 )) || die "7: the export succeeded with a backend that cannot say its version"
has "ignore-version-failure=true" "$err"
[[ "$before" = "$( digest "$N" )" ]] || die "7: the failed import changed the repository"
zfs list -H -o name "$target" > /dev/null 2>&1 && die "7: the failed import created the dataset"
"$D" export-repository R="$S" node=10 "${import[@]}" =ignore-version-failure=true \
    > "$out" 2> "$err" || die "7: the export failed: $( cat "$err" )"
dump "$N"
(( rc == 0 )) || die "7: dump exited $rc: $( cat "$err" )"
[[ "$( grep -c '^=== Node ' "$out" )" = "$( wc -w <<< "$( nodes "$N" )" )" ]] \
    || die "7: dump: $( cat "$out" )"
[[ "$( sed -n 2,3p "$out" )" = "    zfs-9.9.3-1"$'\n'"    [diffmonger: incomplete: "*"exit code: 1]" ]] \
    || die "7: node 0 does not record the import's version: $( cat "$out" )"
[[ "$( grep -c '^(same as node 0)$' "$out" )" = $(( $( wc -w <<< "$( nodes "$N" )" ) - 1 )) ]] \
    || die "7: the other nodes do not record the import's version: $( cat "$out" )"
! grep -q '9\.9\.[12]' "$out" || die "7: an imported node records the exported node's version"

# --------------------------
# Cleanup
# --------------------------
rm -rf "$scratch" || :
destroy "$dataset"; destroy "$dataset2"; destroy "$target"

printf 'PASS\n' >&2

exit
}
