#!/usr/bin/env bash
{

# Regression test: the key slots of a repository (cryptographic-design.md
# §4): import-keyslot, list-keyslots, dump-keyslot and retire-keyslot, and
# the scratch write through temporary-file/ (design.md §9.2) that the
# writers use.
#
# - Each refuses a repository without keys/public, changing nothing.
# - import-keyslot writes the slot, byte for byte, under its fingerprint,
#   and its passphrase then opens the repository; it refuses, changing
#   nothing: a terminal, garbage, a byte left over, a slot another
#   repository signed, a fingerprint naming a slot or a tombstone, the name
#   of a live slot, and a mirror with no repository-uuid. Whatever was left
#   in temporary-file/ is discarded.
# - list-keyslots: every field of each live slot, then the tombstones; with
#   nullsep=true, NUL-terminated records beginning with their kind; a slot
#   whose signature does not verify is shown as such in the table, and
#   skipped with a warning with nullsep=true; an entry that does not parse
#   is skipped with a warning. Changes nothing.
# - dump-keyslot: the slot byte for byte, which the passphrase opens; refuses
#   a terminal, a fingerprint naming nothing, a tombstone and a slot whose
#   signature does not verify. With name=, the same slot; refuses a name
#   that no live slot has, one that two have (a planted slot being one of
#   them) and one whose only slot does not verify. Changes nothing.
# - retire-keyslot: the tombstone (the byte 3 and the token) replaces the
#   slot, and the slot's name and comment are printed; refuses, changing
#   nothing, a token retiring no slot, fingerprint= naming another, the
#   last live slot without last=true, and anything but 16 bytes. A slot
#   planted with a real slot's commitment, under a name that sorts first,
#   is neither retired nor counted as a live slot.
#
# Needs no dataset: every check works on keys/ alone. Every slot uses
# 1 pass and 8 KiB.
#
# Shown to fail: with import_keyslot()'s name check
# removed, "import refuses a live slot's name" fails; with its validity
# check removed, "import refuses a slot another repository signed" fails;
# with retire_keyslot() counting slots whose signature does not verify,
# "retire refuses the last valid slot, a planted copy beside it" fails;
# with list_keyslots() printing invalid slots with nullsep=true, "the
# planted slot skipped" fails; with
# liveSlotNamed() passing over slots whose signature does not verify,
# "dump-keyslot refuses a name that a planted slot has too" fails, and
# "dump-keyslot refuses a name whose one slot does not verify" with it.

set -o pipefail

warn() { printf "%s\n" "$*" >&2; }
die()  { warn "$@"; exit 1; }

[[ -n "$DIFFMONGER_CMD" && -x "$DIFFMONGER_CMD" ]] \
    || die "DIFFMONGER_CMD=path $0"
command -v b2sum > /dev/null || die "b2sum is needed"
# A repository's files end with a checksum (design.md §3); what is compared
# here is the record before it.
file_checksum="$( cd "$( dirname "${BASH_SOURCE[0]}" )/.." && pwd )/file-checksum"
D=$DIFFMONGER_CMD

work=$(mktemp -d "${TMPDIR:-/tmp}/keyslots.XXXXXX")
# Its files are named under $work, and it changes no directory, so that a
# relative DIFFMONGER_CMD works. $rel is $work
# relative to the current directory, for a relative R.
rel=$(realpath --relative-to=. "$work")
a=$work/a u=$work/u out=$work/out err=$work/err

failures=0
check() { local what=$1; shift; if "$@"; then :; else warn "FAIL: $what"; failures=$((failures + 1)); fi; }
has() { grep -q -- "$2" "$1"; }
tree() { find "$1" -printf '%P %s\n' | sort; cat "$1"/keys/* 2>/dev/null | b2sum; }
fp_of() {   # key slot file, passphrase file
    $D verify-keyslot keyslot-file="$1" passphrase-fd="$P/$2" \
        | sed -E 's/.*\(([0-9a-z]{9})\).*/\1/'
}

printf 'pw-a' > "$work/pw-a"
printf 'pw-b' > "$work/pw-b"
printf 'pw-c' > "$work/pw-c"
printf 'pw-x' > "$work/pw-x"
P=file://$work
fast=(opslimit=1 memlimit=8K)

$D create-repository-key name=first "${fast[@]}" keyslot-copy="$work/a.keyslot" \
   new-passphrase-fd=$P/pw-a > "$work/keys-a" || die "create-repository-key"
$D create-repository-key name=other "${fast[@]}" keyslot-copy="$work/x.keyslot" \
   new-passphrase-fd=$P/pw-x > "$work/keys-x" || die "create-repository-key"
$D create-keyslot from="$work/a.keyslot" passphrase-fd=$P/pw-a name=second \
   comment="the second one" date=2026-01-02 "${fast[@]}" keyslot-copy="$work/b.keyslot" \
   new-passphrase-fd=$P/pw-b > "$work/slot-b" || die "create-keyslot"
$D create-keyslot from="$work/a.keyslot" passphrase-fd=$P/pw-a name=first "${fast[@]}" \
   new-passphrase-fd=$P/pw-c > "$work/slot-first" || die "create-keyslot"
$D create-keyslot from="$work/x.keyslot" passphrase-fd=$P/pw-x name=foreign "${fast[@]}" \
   new-passphrase-fd=$P/pw-c > "$work/slot-x" || die "create-keyslot"
fp_a=$(fp_of "$work/a.keyslot" pw-a)
fp_b=$(fp_of "$work/b.keyslot" pw-b)

$D init R="$a" < "$work/keys-a" > /dev/null 2>&1 || die "init"
$D init R="$u" encryption=false > /dev/null 2>&1 || die "init"

# --------------------------
# Without keys/public
# --------------------------
before=$(tree "$u")
for cmd in import-keyslot list-keyslots "dump-keyslot fingerprint=$fp_a" retire-keyslot; do
    $D $cmd R="$u" < /dev/null > "$out" 2>&1
    check "$cmd refuses a repository without keys/public" [ $? -ne 0 ]
    check "  saying why" has "$out" "has no keys/public"
done
check "  changing nothing" [ "$(tree "$u")" = "$before" ]

# --------------------------
# import-keyslot
# --------------------------
refused_import() {   # what, message, stdin file
    local before; before=$(tree "$a")
    $D import-keyslot R="$a" < "$3" > "$out" 2>&1
    check "import refuses $1" [ $? -ne 0 ]
    check "  saying \"$2\"" has "$out" "$2"
    check "  changing nothing" [ "$(tree "$a")" = "$before" ]
}
head -c 100 /dev/urandom > "$work/garbage"
refused_import "garbage" "does not hold a slot" "$work/garbage"
{ cat "$work/slot-b"; printf x; } > "$work/longer"
refused_import "a byte left over" "does not hold a slot" "$work/longer"
head -c 1000 /dev/zero > "$work/huge"
refused_import "more than any slot" "more than any key slot" "$work/huge"
refused_import "a slot another repository signed" "not valid under" "$work/slot-x"
refused_import "a live slot's name" "has the name first already" "$work/slot-first"
if command -v script > /dev/null; then
    before=$(tree "$a")
    script -qc "$D import-keyslot R=$a" /dev/null > "$out" 2>&1
    check "import refuses a terminal" has "$out" "standard input is a terminal"
    check "  changing nothing" [ "$(tree "$a")" = "$before" ]
fi

mv "$a/initargs" "$work/initargs.saved"
refused_import "a mirror with no source yet" "no source yet" "$work/slot-b"
mv "$work/initargs.saved" "$a/initargs"

mkdir -p "$a/temporary-file" && printf junk > "$a/temporary-file/junk"
$D import-keyslot R="$a" < "$work/slot-b" > "$out" 2>&1
check "import a slot" [ $? -eq 0 ]
check "  saying so" has "$out" "Imported slot $fp_b (second)"
check "  keys/<fingerprint> is the slot, byte for byte" cmp -s "$a/keys/$fp_b" "$work/slot-b"
check "  temporary-file/ emptied" [ -z "$(ls -A "$a/temporary-file")" ]
$D verify-keyslot R="$a" fingerprint=$fp_b passphrase-fd=$P/pw-b > "$out" 2>&1
check "  its passphrase opens the repository" has "$out" "opens; its secret is this repository's"
refused_import "a fingerprint naming a slot" "exists already" "$work/slot-b"

# --------------------------
# list-keyslots
# --------------------------
# A planted slot: a's slot under a name that is not its fingerprint, so its
# signature does not verify; it carries a's commitment. And an entry that
# does not parse.
cp "$a/keys/$fp_a" "$a/keys/000000000"
printf garbage > "$a/keys/zzzzzzzzz"

before=$(tree "$a")
$D list-keyslots R="$rel/a" > "$out" 2> "$err"
check "list-keyslots" [ $? -eq 0 ]
check "  changing nothing" [ "$(tree "$a")" = "$before" ]
check "  the path, relative as R is" has "$out" "  $fp_b  $rel/a/keys/$fp_b"
check "  the name" has "$out" "name:      second"
check "  the comment" has "$out" "comment:   the second one"
check "  the date" has "$out" "date:      2026-01-02"
check "  the limits" has "$out" "limits:    opslimit=1 memlimit=8K"
check "  a slot whose signature verifies" \
    [ "$(grep -A5 "  $fp_b " "$out" | grep -c 'signature: verifies')" -eq 1 ]
check "  a slot whose signature does not" \
    [ "$(grep -A5 '  000000000 ' "$out" | grep -c 'DOES NOT VERIFY')" -eq 1 ]
check "  the unparsable entry skipped with a warning" has "$err" "zzzzzzzzz is neither"
check "  no tombstone yet" [ "$(sed -n '/^Tombstones/,$p' "$out" | tail -n +2)" = "  (none)" ]

$D list-keyslots R="$rel/a" nullsep=true > "$out" 2> "$err"
check "list-keyslots nullsep=true: the record of the second slot" \
    has <(tr '\0' '|' < "$out") \
    "slot|$fp_b|$rel/a/keys/$fp_b|second|the second one|2026-01-02|1|8K|verifies|"
check "  the planted slot skipped" [ "$(tr '\0' '\n' < "$out" | grep -c 000000000)" -eq 0 ]
check "  with a warning" has "$err" "skipping slot 000000000: its signature does not verify"
check "  two slots, nine fields each" [ "$(tr -cd '\0' < "$out" | wc -c)" -eq 18 ]

# --------------------------
# dump-keyslot
# --------------------------
before=$(tree "$a")
$D dump-keyslot R="$a" fingerprint=$fp_b > "$work/dumped" 2> "$err"
check "dump-keyslot" [ $? -eq 0 ]
check "  the slot, byte for byte" cmp -s "$work/dumped" "$a/keys/$fp_b"
check "  which is the copy that create-keyslot kept" cmp -s "$work/dumped" "$work/b.keyslot"
check "  which the passphrase opens" \
    has <($D verify-keyslot keyslot-file="$work/dumped" passphrase-fd=$P/pw-b) "opens"
check "  in either case" \
    cmp -s "$work/dumped" <($D dump-keyslot R="$a" fingerprint=${fp_b^^} 2> /dev/null)
$D dump-keyslot R="$a" fingerprint=111111111 > "$out" 2>&1
check "dump-keyslot refuses a fingerprint naming nothing" has "$out" "No key slot 111111111"
$D dump-keyslot R="$a" fingerprint=000000000 > "$out" 2>&1
check "dump-keyslot refuses a slot whose signature does not verify" has "$out" "not valid under"
# By name. "second" is b's alone. "first" is a's, and the planted copy's,
# whose signature does not verify: a clash all the same. "foreign" is the
# name of one slot only, another repository's, put here under its own
# fingerprint: its signature does not verify.
check "dump-keyslot by name: the same slot" \
    cmp -s "$work/b.keyslot" <($D dump-keyslot R="$a" name=second 2> /dev/null)
$D dump-keyslot R="$a" name=first > "$out" 2> "$err"
check "dump-keyslot refuses a name that a planted slot has too" \
    has "$err" "2 live key slots of $a have the name first: 000000000, $fp_a"
check "  writing nothing" [ ! -s "$out" ]
fp_x=$(fp_of "$work/slot-x" pw-c)
cp "$work/slot-x" "$a/keys/$fp_x"
$D dump-keyslot R="$a" name=foreign > "$out" 2> "$err"
check "dump-keyslot refuses a name whose one slot does not verify" has "$err" "not valid under"
check "  writing nothing" [ ! -s "$out" ]
rm "$a/keys/$fp_x"
$D dump-keyslot R="$a" name=third > "$out" 2>&1
check "dump-keyslot refuses a name that no live slot has" has "$out" "No live key slot named third"
if command -v script > /dev/null; then
    script -qc "$D dump-keyslot R=$a fingerprint=$fp_b" /dev/null > "$out" 2>&1
    check "dump-keyslot refuses a terminal" has "$out" "Standard output is a terminal"
fi
check "  changing nothing" [ "$(tree "$a")" = "$before" ]

# --------------------------
# retire-keyslot
# --------------------------
refused_retire() {   # what, message, stdin file, arguments…
    local what=$1 message=$2 input=$3; shift 3
    local before; before=$(tree "$a")
    $D retire-keyslot R="$a" "$@" < "$input" > "$out" 2>&1
    check "retire refuses $what" [ $? -ne 0 ]
    check "  saying \"$message\"" has "$out" "$message"
    check "  changing nothing" [ "$(tree "$a")" = "$before" ]
}
$D create-retirement-token from="$work/a.keyslot" passphrase-fd=$P/pw-a \
   > "$work/token-a" || die "token"
$D create-retirement-token from="$work/a.keyslot" passphrase-fd=$P/pw-a retire="$work/b.keyslot" \
   > "$work/token-b" || die "token"
$D create-retirement-token from="$work/x.keyslot" passphrase-fd=$P/pw-x \
   > "$work/token-x" || die "token"
refused_retire "a token retiring no slot" "retires no live slot" "$work/token-x"
refused_retire "fingerprint= naming another" "not $fp_b as fingerprint= says" \
    "$work/token-a" fingerprint=$fp_b
# A token of 15 bytes and its checksum; of 17 and its checksum; and of 16
# whose checksum does not match.
"$file_checksum" record "$work/token-a" | head -c 15 > "$work/token-15"
"$file_checksum" seal "$work/token-15"
{ "$file_checksum" record "$work/token-a"; printf x; } > "$work/token-17"
"$file_checksum" seal "$work/token-17"
cp "$work/token-a" "$work/token-damaged"
# Its first byte inverted, so that it changes.
perl -e 'open F, "+<:raw", $ARGV[0] or die; read F, my $b, 1; seek F, 0, 0; print F chr(255 - ord $b); close F or die' "$work/token-damaged"
refused_retire "15 bytes" "does not hold a retirement token" "$work/token-15"
refused_retire "17 bytes" "more than a retirement token" "$work/token-17"
refused_retire "a damaged token" "checksum does not match" "$work/token-damaged"

$D retire-keyslot R="$a" fingerprint=$fp_b < "$work/token-b" > "$out" 2>&1
check "retire a slot" [ $? -eq 0 ]
check "  printing its name and comment" has "$out" "Retired slot $fp_b (second): the second one"
check "  the tombstone: the byte 3, then the token" \
    cmp -s <("$file_checksum" record "$a/keys/$fp_b") <(printf '\003'; "$file_checksum" record "$work/token-b")
check "  temporary-file/ emptied" [ -z "$(ls -A "$a/temporary-file")" ]
$D list-keyslots R="$a" > "$out" 2> /dev/null
check "  listed as a tombstone" [ "$(sed -n '/^Tombstones/,$p' "$out" | tail -n +2)" = "  $fp_b" ]
refused_import "a fingerprint naming a tombstone" "exists already" "$work/slot-b"
refused_retire "a slot already retired" "retires no live slot" "$work/token-b"

# a's slot is now the last whose signature verifies; the planted copy,
# whose fingerprint sorts first and which carries a's commitment, is
# neither the target nor a live slot that remains.
refused_retire "the last valid slot, a planted copy beside it" "the last live slot" "$work/token-a"
$D retire-keyslot R="$a" last=true < "$work/token-a" > "$out" 2>&1
check "retire the last slot with last=true" [ $? -eq 0 ]
check "  a's slot, not the planted copy" \
    cmp -s <("$file_checksum" record "$a/keys/$fp_a") <(printf '\003'; "$file_checksum" record "$work/token-a")
check "  the planted copy untouched" \
    cmp -s <("$file_checksum" record "$a/keys/000000000") <("$file_checksum" record "$work/keys-a" | tail -c +1249)

rm -rf "$work"
if [ $failures -ne 0 ]; then die "$failures check(s) failed"; fi
echo PASS
exit 0
}
