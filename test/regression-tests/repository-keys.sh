#!/usr/bin/env bash
{

# Regression test: keys in a repository (cryptographic-design.md §2, §5.1–
# §5.3; design.md §3.2).
#
# - init with encryption reads the repository key on standard input: refuses a
#   terminal, nothing, garbage, a byte left over, and keys whose slot
#   another repository signed, creating nothing; otherwise writes
#   keys/public and the slot, byte for byte. Without encryption it reads
#   nothing.
# - Each node's id holds optional(bytes[1120]): present (1, then 1120 bytes)
#   with encryption, absent (0) without.
# - snapshot refuses an encrypted repository without keys/public, changing
#   nothing.
# - restore finds the secret: from a live slot; from keyslot-file=; not
#   from a wrong passphrase, nor another repository's key slot, nor with no
#   live slot and no keyslot-file= (which it then suggests); a slot whose
#   signature does not verify, and an entry that does not parse, are
#   skipped with a warning, and the planted slot's challenge is never put
#   to an additional-passphrase-cmd. Each refusal comes before anything is
#   received.
# - restore refuses an id whose session key disagrees with initargs.
# - verify-keyslot with R: every live slot, fingerprint=, keyslot-file=
#   with whether the secret is the repository's.
#
# Shown to fail: with the signature check removed from
# findRepositorySecret(), "the planted slot's challenge is never asked"
# fails; with readInitKeys() not checking validKeys(), "init refuses keys
# whose slot another repository signed" fails; with stream_node()'s
# agreement check removed, "an id without a session key in an encrypted
# repository is refused" fails.

set -o pipefail

warn() { printf "%s\n" "$*" >&2; }
die()  { warn "$@"; exit 1; }

[[ -n "$DIFFMONGER_CMD" && -x "$DIFFMONGER_CMD" && -n "$DIFFMONGER_DATASET" ]] \
    || die "DIFFMONGER_CMD=path DIFFMONGER_DATASET=dataset $0"
command -v b2sum > /dev/null || die "b2sum is needed"
D=$DIFFMONGER_CMD

dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset"
restored="$DIFFMONGER_DATASET/diffmonger-temporary-restored"

work=$(mktemp -d "${TMPDIR:-/tmp}/repository-keys.XXXXXX")
# Its files are named under $work, and it changes no directory, so that a
# relative DIFFMONGER_CMD, or a relative entry of PATH, works.
a=$work/a out=$work/out err=$work/err

failures=0
check() { local what=$1; shift; if "$@"; then :; else warn "FAIL: $what"; failures=$((failures + 1)); fi; }
has() { grep -q -- "$2" "$1"; }
absent() { ! zfs list "$1" > /dev/null 2>&1; }
size() { stat -c %s "$1"; }

printf 'pw-a' > "$work/pw-a"
printf 'pw-b' > "$work/pw-b"
P=file://$work
fast=(opslimit=1 memlimit=8K)

$D create-repository-key name=a "${fast[@]}" keyslot-copy="$work/a.keyslot" new-passphrase-fd=$P/pw-a \
    > "$work/keys-a" || die "create-repository-key"
$D create-repository-key name=b "${fast[@]}" keyslot-copy="$work/b.keyslot" new-passphrase-fd=$P/pw-b \
    > "$work/keys-b" || die "create-repository-key"
# The repository key ends with a checksum, as every file does (design.md §3); what is
# cut from it or compared is its record, sealed again where it is given
# to a command.
file_checksum="$( cd "$( dirname "${BASH_SOURCE[0]}" )/.." && pwd )/file-checksum"
"$file_checksum" record "$work/keys-a" > "$work/keys-a.record"
"$file_checksum" record "$work/keys-b" > "$work/keys-b.record"

# --------------------------
# init
# --------------------------
refused_init() {   # what, message, stdin file
    $D init R="$work/r" < "$3" > "$out" 2> "$err"
    local rc=$?
    check "init refuses $1" [ $rc -ne 0 ]
    check "  saying why" has "$err" "$2"
    check "  creating nothing" [ ! -e "$work/r" ]
}
: > "$work/empty"
refused_init "nothing" "does not hold a repository key" "$work/empty"
head -c 100 /dev/urandom > "$work/garbage"
refused_init "garbage" "does not hold a repository key" "$work/garbage"
cp "$work/keys-a" "$work/damaged"
# Its first byte inverted, so that it changes.
perl -e 'open F, "+<:raw", $ARGV[0] or die; read F, my $b, 1; seek F, 0, 0; print F chr(255 - ord $b); close F or die' "$work/damaged"
refused_init "keys whose checksum does not match" "checksum does not match" "$work/damaged"
{ cat "$work/keys-a.record"; printf x; } > "$work/longer"
"$file_checksum" seal "$work/longer"
refused_init "a byte left over" "does not hold a repository key" "$work/longer"
{ head -c 1248 "$work/keys-a.record"; tail -c +1249 "$work/keys-b.record"; } > "$work/mixed"
"$file_checksum" seal "$work/mixed"
refused_init "keys whose slot another repository signed" "not valid" "$work/mixed"
if command -v script > /dev/null; then
    script -qc "$D init R=$work/r" /dev/null > "$err" 2>&1
    check "init refuses a terminal" has "$err" "standard input is a terminal"
    check "  creating nothing" [ ! -e "$work/r" ]
fi

$D init R="$a" < "$work/keys-a" > /dev/null 2>&1
check "init with keys" [ $? -eq 0 ]
check "keys/public is the keys' first 1248 bytes" \
    cmp -s <("$file_checksum" record "$a/keys/public") <(head -c 1248 "$work/keys-a.record")
fp_a=$($D verify-keyslot keyslot-file="$work/a.keyslot" passphrase-fd=$P/pw-a \
           | sed -E 's/.*\(([0-9a-z]{9})\).*/\1/')
check "keys/<fingerprint> is the slot" \
    cmp -s <("$file_checksum" record "$a/keys/$fp_a") <(tail -c +1249 "$work/keys-a.record")
check "  and nothing else in keys/" \
    [ "$(ls "$a/keys" | LC_ALL=C sort | tr '\n' ' ')" = "$(printf '%s\n' "$fp_a" public | LC_ALL=C sort | tr '\n' ' ')" ]

printf 'not keys' | $D init R="$work/u" encryption=false > /dev/null 2>&1
check "init without encryption reads nothing" [ $? -eq 0 ]
check "  and writes no keys/public" [ ! -e "$work/u/keys/public" ]

# --------------------------
# id
# --------------------------
zfs destroy -R "$dataset" > /dev/null 2>&1; zfs create -u "$dataset"
for _ in 1 2 3; do $D snapshot R="$a" dataset="$dataset" > /dev/null 2>&1 || die "snapshot"; done
$D snapshot R="$work/u" dataset="$dataset" > /dev/null 2>&1 || die "snapshot"
id=$a/snapshots/2/id
# The id's record ends with the blob's checksum and, but for node 0's, a 1
# and the parent's; the file, with its own.
check "an encrypted id: 1, then 1120 bytes, before the checksums" \
    [ "$(od -An -tu1 -j $(( $(size "$id") - 16 - 17 - 32 - 1121 )) -N1 "$id" | tr -d ' ')" = 1 ]
id=$work/u/snapshots/0/id
check "an unencrypted id: 0 before the checksums" \
    [ "$(od -An -tu1 -j $(( $(size "$id") - 16 - 1 - 32 - 1 )) -N1 "$id" | tr -d ' ')" = 0 ]

mv "$a/keys/public" "$work/public.saved"
tree() { find "$1" -printf '%P %s\n' | sort; }
before=$(tree "$a")
$D snapshot R="$a" dataset="$dataset" > "$out" 2>&1
check "snapshot refuses an encrypted repository without keys/public" [ $? -ne 0 ]
check "  saying why" has "$out" "keys/public is missing"
check "  changing nothing" [ "$(tree "$a")" = "$before" ]
mv "$work/public.saved" "$a/keys/public"

# --------------------------
# restore
# --------------------------
restore() {   # what, expect (ok|fail), message, arguments…
    local what=$1 expect=$2 message=$3; shift 3
    zfs destroy -R "$restored" > /dev/null 2>&1
    $D restore R="$a" dataset="$restored" "$@" > "$out" 2>&1 < /dev/null
    local rc=$?
    if [ "$expect" = ok ]; then
        check "restore $what" [ $rc -eq 0 ]
    else
        check "restore $what: refused" [ $rc -ne 0 ]
        check "  before anything is received" absent "$restored"
    fi
    [ -z "$message" ] || check "  saying \"$message\"" has "$out" "$message"
}
restore "from the live slot" ok "Opened slot $fp_a" passphrase-fd=$P/pw-a
restore "with a wrong passphrase" fail "opens no live key slot" passphrase-fd=$P/pw-b
restore "from keyslot-file=" ok "" keyslot-file="$work/a.keyslot" passphrase-fd=$P/pw-a
restore "from another repository's key slot" fail "not this repository's" \
    keyslot-file="$work/b.keyslot" passphrase-fd=$P/pw-b

# A planted slot (b's, valid under b's keys only) and a garbage entry.
fp_b=$($D verify-keyslot keyslot-file="$work/b.keyslot" passphrase-fd=$P/pw-b \
           | sed -E 's/.*\(([0-9a-z]{9})\).*/\1/')
tail -c +1249 "$work/keys-b.record" > "$a/keys/$fp_b"
"$file_checksum" seal "$a/keys/$fp_b"
printf garbage > "$a/keys/zzzzzzzzz"
restore "with a planted slot and a garbage entry" ok "Opened slot $fp_a" passphrase-fd=$P/pw-a

# Every slot is tried with a wrong typed part; the command records each
# challenge it is given, beside itself in $work.
cat > "$work/card" <<'EOF'
#!/bin/sh
cat >> "$(dirname "$0")/challenges"
printf answer
EOF
chmod +x "$work/card"
: > "$work/challenges"
restore "with a wrong passphrase and a command" fail "signature does not verify" \
    passphrase-fd=$P/pw-b additional-passphrase-cmd="$work/card"
check "the planted slot's challenge is never asked (one valid slot, one challenge)" \
    [ "$(size "$work/challenges")" -eq 32 ]
check "the garbage entry skipped with a warning" has "$out" "zzzzzzzzz is neither"
rm "$a/keys/$fp_b" "$a/keys/zzzzzzzzz"

mv "$a/keys/$fp_a" "$work/slot-a.saved"
restore "with no live slot" fail "give keyslot-file=" passphrase-fd=$P/pw-a
restore "with no live slot, from keyslot-file=" ok "" keyslot-file="$work/slot-a.saved" \
    passphrase-fd=$P/pw-a
mv "$work/slot-a.saved" "$a/keys/$fp_a"

# An id whose session key disagrees with initargs: node 0's, the key taken out.
cp "$a/snapshots/0/id" "$work/id.saved"
python3 - "$a/snapshots/0/id" <<'EOF'
import hashlib, sys
p = sys.argv[1]
b = open(p, 'rb').read()[:-16]   # the record, less the file's checksum
at = len(b) - 1 - 32 - 1121       # the session key, the blob's checksum, no parent's
assert b[at] == 1
b = b[:at] + b'\0' + b[-33:]
open(p, 'wb').write(b + hashlib.blake2b(b, digest_size=16).digest())
EOF
restore "an id without a session key in an encrypted repository is refused" fail \
    "holds no session key" passphrase-fd=$P/pw-a node=0
cp "$work/id.saved" "$a/snapshots/0/id"

# --------------------------
# verify-keyslot with R
# --------------------------
$D verify-keyslot R="$a" passphrase-fd=$P/pw-a > "$out" 2>&1
check "verify-keyslot R: every live slot" [ $? -eq 0 ]
check "  opening the repository's own" has "$out" "opens; its secret is this repository's"
$D verify-keyslot R="$a" fingerprint=$fp_a passphrase-fd=$P/pw-b > "$out" 2>&1
check "verify-keyslot fingerprint= with a wrong passphrase" [ $? -ne 0 ]
check "  saying so" has "$out" "does not open"
$D verify-keyslot R="$a" keyslot-file="$work/b.keyslot" passphrase-fd=$P/pw-b > "$out" 2>&1
check "verify-keyslot keyslot-file= of another repository" has "$out" "NOT this repository's"
$D verify-keyslot R="$a" fingerprint=000000000 passphrase-fd=$P/pw-a > "$out" 2>&1
check "verify-keyslot fingerprint= naming no slot" has "$out" "No key slot"

zfs destroy -R "$dataset" > /dev/null 2>&1
zfs destroy -R "$restored" > /dev/null 2>&1
rm -rf "$work"
if [ $failures -ne 0 ]; then die "$failures check(s) failed"; fi
echo PASS
exit 0
}
