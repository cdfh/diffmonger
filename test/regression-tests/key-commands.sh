#!/usr/bin/env bash
{

# Regression test: the commands that need a passphrase
# (cryptographic-design.md §3): create-repository-key, create-keyslot,
# create-retirement-token and verify-keyslot, on files alone. Their
# cryptography is checked by test/keys.cpp; this checks the commands:
#
# - what each writes (the repository key, a slot and its copy, a token), its size and
#   layout, and that the passphrase opens what was made and nothing else;
# - the typed part taken byte for byte from passphrase-fd;
# - refusals before any passphrase is asked for (memlimit=, opslimit=,
#   name=, comment=, date=, an existing keyslot-copy=, both additional parameters,
#   standard output a terminal), and of an empty passphrase;
# - from= opened or nothing written; check-passphrase-against;
# - a signal at the terminal's passphrase prompt: SIGINT ends the command
#   and SIGTSTP stops it with echo back on, a stopped command asks again
#   when continued, an ignored signal is not noticed;
# - additional-passphrase-cmd: given the 32-byte challenge, asked twice for
#   a new slot and refused if it answers differently, refused if it fails
#   or writes more than 64 KiB; its answer read under a 64 KiB
#   locked-memory limit;
# - cmd=: the output on the command's standard input; its failure reported,
#   and, of create-repository-key, no copy kept;
# - argument errors, not crashes: an empty command (cmd:,
#   new-additional-passphrase-cmd:), and passphrase-fd= of a descriptor
#   that is not open.
#
# Needs no dataset and no repository. Every slot uses 1 pass and 8 KiB.
#
# Shown to fail: with PassphraseReader::forNewSheet()
# asking the command once, "a command answering differently is refused"
# fails; with the terminal check removed, "standard output a terminal" fails
# (when script(1) is installed); with ExistingFile's test inverted,
# the checks that give from= or keyslot-file= fail.
# Run as an unprivileged user (setpriv to nobody) against a build that locks
# a 64 KiB + 1 buffer for the answer: "a command's answer under a 64 KiB
# locked-memory limit" fails (mlock: Cannot allocate memory).
# Against a build that checks neither an empty command nor the descriptor:
# "an empty new-additional-passphrase-cmd: exits 1" (a segmentation fault),
# "an empty cmd: exits 1" (taken as no cmd), and both passphrase-fd checks
# (aborted, status 134) fail.
# Against a build whose prompt holds no signal, the three checks of echo and
# of asking twice fail; with ignored signals held too, "an ignored SIGHUP is
# not noticed" fails (three prompts).
# Against a scratch build that keeps another slot as keyslot-copy=, and does
# not name it when cmd= fails: "the copy is that slot, byte for byte", "and
# names the copy" and "which is the slot sent, byte for byte" fail.

set -o pipefail

warn() { printf "%s\n" "$*" >&2; }
die()  { warn "$@"; exit 1; }

[[ -n "$DIFFMONGER_CMD" && -x "$DIFFMONGER_CMD" ]] \
    || die "DIFFMONGER_CMD=path $0"
D=$DIFFMONGER_CMD

work=$(mktemp -d "${TMPDIR:-/tmp}/key-commands.XXXXXX")
trap 'rm -rf "$work"' EXIT
# Its files are named under $work, and it changes no directory, so that a
# relative DIFFMONGER_CMD works.

failures=0
check() { local what=$1; shift; if "$@"; then :; else warn "FAIL: $what"; failures=$((failures + 1)); fi; }
size() { stat -c %s "$1"; }
has() { grep -q -- "$2" "$1"; }

fast=(opslimit=1 memlimit=8K)
printf 'pw' > "$work/pw"
printf 'pw2' > "$work/pw2"
printf 'pw\n' > "$work/pwnl"
P=file://$work
s1=$work/s1 out=$work/out err=$work/err
# Everything a key command writes ends with a checksum (design.md §3): the
# slot cut from the repository key that create-repository-key writes is made a file
# with one.
file_checksum="$( cd "$( dirname "${BASH_SOURCE[0]}" )/.." && pwd )/file-checksum"

# --------------------------
# create-repository-key
# --------------------------
$D create-repository-key name=laptop comment="my laptop" date=2026-11-30 keyslot-copy="$s1" \
    "${fast[@]}" new-passphrase-fd=$P/pw > "$work/keys" 2> "$err"
check "create-repository-key succeeds" [ $? -eq 0 ]
check "the copy is mode 0600" [ "$(stat -c %a "$s1")" = 600 ]
check "no .partial file left beside the copy" [ -z "$(ls -A "$work" | grep '^s1\.partial')" ]
# keys: 1248 bytes of keys/public, then the slot: the 67-byte sheet, the
# envelope (u8 6 "laptop", u8 9 "my laptop", u32 date, 16-byte commitment),
# 64-byte signature.
check "keys: 1248 + 67 + 1+6 + 1+9 + 4 + 16 + 64 bytes and a 16-byte checksum" \
    [ "$(size "$work/keys")" -eq 1432 ]
"$file_checksum" record "$work/keys" | tail -c +1249 > "$work/slot1"
date_le=$(od -An -tu4 -j $((1248 + 67 + 1 + 6 + 1 + 9)) -N4 "$work/keys" | tr -d ' ')
check "date=2026-11-30 is day 20787" [ "$date_le" = 20787 ]
"$file_checksum" seal "$work/slot1"
check "the copy is that slot, byte for byte" cmp -s "$work/slot1" "$s1"

$D verify-keyslot keyslot-file="$s1" passphrase-fd=$P/pw > "$out"
check "the passphrase opens the slot" [ $? -eq 0 ]
check "  and says so" has "$out" "opens"
$D verify-keyslot keyslot-file="$s1" passphrase-fd=$P/pw2 > "$out"
check "another passphrase does not" [ $? -eq 1 ]
check "  and says so" has "$out" "does not open"
$D verify-keyslot keyslot-file="$s1" passphrase-fd=$P/pwnl > /dev/null
check "nor one with a trailing newline (taken byte for byte)" [ $? -eq 1 ]

# --------------------------
# Refused before any passphrase: no passphrase source is given, and there is
# no terminal, so a refusal for any other reason would name /dev/tty.
# --------------------------
refused() {   # what, message, arguments…
    local what=$1 message=$2; shift 2
    $D "$@" > "$out" 2> "$err"
    local rc=$?
    check "$what: refused" [ $rc -ne 0 ]
    check "$what: says why" has "$err" "$message"
    check "$what: nothing written" [ ! -s "$out" ]
}
refused "memlimit=17K" "16K below, 18K above" create-repository-key name=x memlimit=17K
refused "opslimit=0" "passes are 1 to 255" create-repository-key name=x opslimit=0
refused "opslimit=256" "passes are 1 to 255" create-repository-key name=x opslimit=256
refused "name=Laptop" "a name is 1 to 64" create-repository-key name=Laptop
refused "a non-ASCII comment" "printable ASCII" create-repository-key name=x comment=$'\xc3\xa9'
refused "date=2026-02-30" "not a date" create-repository-key name=x date=2026-02-30
refused "date=1969-12-31" "not a date" create-repository-key name=x date=1969-12-31
sum=$(b2sum "$s1")
refused "an existing keyslot-copy=" "exists" create-repository-key name=x keyslot-copy="$s1"
check "  the file unchanged" [ "$(b2sum "$s1")" = "$sum" ]
check "  no .partial file left" [ -z "$(ls -A "$work" | grep '\.partial-')" ]
refused "both additional parameters" "not both" create-repository-key name=x "${fast[@]}" \
    new-passphrase-fd=$P/pw new-additional-passphrase-fd=$P/pw new-additional-passphrase-cmd=true
refused "an empty passphrase" "empty passphrase" create-repository-key name=x "${fast[@]}" \
    keyslot-copy="$work/empty" new-passphrase-fd=file:///dev/null
check "  no copy" [ ! -e "$work/empty" ]
if command -v script > /dev/null; then
    script -qc "$D create-repository-key name=x new-passphrase-fd=$P/pw" /dev/null > "$out" 2>&1
    check "standard output a terminal" has "$out" "Standard output is a terminal"
else
    warn "script(1) not installed: standard output as a terminal not checked"
fi

# --------------------------
# A signal at the passphrase prompt (cryptographic-design.md §3): it takes
# effect with echo back on. Asked at a terminal of script(1)'s, under a
# shell with job control, as a user's is; the signals are sent by a second
# process, which also looks at the terminal.
# --------------------------
if command -v script > /dev/null; then
    cat > "$work/prompt.sh" <<'EOF'
set -m
trap : INT   # or the command's death of SIGINT would end this shell too
echo_is() { stty -a < /dev/tty | grep -qE "(^| )$1( |\$)"; }
until_() { local i; for (( i = 0; i < 1000; i++ )); do "$@" && return; sleep 0.01; done; return 1; }
stopped() { grep -q '^State:[[:space:]]*T' "/proc/$1/status"; }
gone() { ! kill -0 "$1" 2> /dev/null; }
say() { echo "$*" >> "$work/result"; }
{
    until_ [ -s "$work/pid" ]; pid=$( < "$work/pid" )
    until_ echo_is -echo || say "never asked"
    # Ignored, so not to be noticed. Nothing shows when it has not been:
    # the pause gives a second prompt the time to appear.
    kill -HUP "$pid"; sleep 0.3
    kill -TSTP "$pid"
    until_ stopped "$pid" || say "not stopped"
    echo_is echo && say "echo on while stopped"
    : > "$work/looked"
    until_ echo_is -echo && say "echo off again"
    kill -INT "$pid"
    until_ gone "$pid" || kill -KILL "$pid"
} &
bash -c 'trap "" HUP; echo $$ > "$work/pid"; exec "$D" create-repository-key name=x opslimit=1 memlimit=8K' \
    > "$work/tty-keys"
say "stopped: status $?"
until_ [ -e "$work/looked" ]
fg > /dev/null
say "ended: status $?"
wait
echo_is echo && say "echo on at the end"
EOF
    # script types end-of-file at the end of its input: one that never ends.
    mkfifo "$work/never"
    ( export D work; script -qc 'bash "$work/prompt.sh"' /dev/null <> "$work/never" > "$out" 2>&1 )
    prompts=$(grep -o 'Passphrase for the new key slot: ' "$out" | wc -l)
    check "SIGTSTP at the prompt stops the command" has "$work/result" "^stopped: status 148$"
    check "  with echo back on" has "$work/result" "^echo on while stopped$"
    check "  continued, it asks again with echo off" has "$work/result" "^echo off again$"
    check "  and has asked twice: an ignored SIGHUP is not noticed" [ "$prompts" -eq 2 ]
    check "SIGINT at the prompt ends the command, as SIGINT does" has "$work/result" "^ended: status 130$"
    check "  with echo back on" has "$work/result" "^echo on at the end$"
    check "  and nothing written" [ ! -s "$work/tty-keys" ]
else
    warn "script(1) not installed: a signal at the passphrase prompt not checked"
fi

# --------------------------
# create-keyslot
# --------------------------
$D create-keyslot from="$s1" passphrase-fd=$P/pw name=card "${fast[@]}" \
    new-passphrase-fd=$P/pw2 > "$work/slot2"
check "create-keyslot succeeds" [ $? -eq 0 ]
check "the slot is 67 + 1+4 + 1 + 4 + 16 + 64 bytes and a 16-byte checksum" \
    [ "$(size "$work/slot2")" -eq 173 ]
$D verify-keyslot keyslot-file="$work/slot2" passphrase-fd=$P/pw2 > /dev/null
check "the new passphrase opens the new slot" [ $? -eq 0 ]
$D verify-keyslot keyslot-file="$work/slot2" passphrase-fd=$P/pw > /dev/null
check "the old one does not" [ $? -eq 1 ]
refused "from= with the wrong passphrase" "does not open from=$s1" create-keyslot from="$s1" \
    passphrase-fd=$P/pw2 name=card "${fast[@]}" keyslot-copy="$work/s3" new-passphrase-fd=$P/pw2
check "  no copy" [ ! -e "$work/s3" ]
printf '\003%016d' 0 > "$work/tombstone"
"$file_checksum" seal "$work/tombstone"
refused "a tombstone as from=" "tombstone" create-keyslot \
    from="$work/tombstone" name=card

$D create-keyslot from="$s1" passphrase-fd=$P/pw name=same "${fast[@]}" \
    check-passphrase-against="$work/slot2" new-passphrase-fd=$P/pw2 > "$work/slot3"
check "check-passphrase-against: a passphrase that opens it" [ $? -eq 0 ]
$D verify-keyslot keyslot-file="$work/slot3" passphrase-fd=$P/pw2 > /dev/null
check "  and the new slot takes it" [ $? -eq 0 ]
refused "check-passphrase-against: one that does not" "does not open $work/slot2" \
    create-keyslot from="$s1" passphrase-fd=$P/pw name=same "${fast[@]}" \
    keyslot-copy="$work/s3" check-passphrase-against="$work/slot2" new-passphrase-fd=$P/pw
check "  no copy" [ ! -e "$work/s3" ]

# --------------------------
# additional-passphrase-cmd
# --------------------------
# The stand-in card keeps its files beside itself, in $work.
cat > "$work/card" <<'EOF'
#!/bin/sh
# Records each challenge; answers with a keyed hash of it.
dir=$(dirname "$0")
cat > "$dir/challenge.$$"
cat "$dir/challenge.$$" >> "$dir/challenges"
{ printf key; cat "$dir/challenge.$$"; } | b2sum | cut -c1-64
EOF
chmod +x "$work/card"
challenges=$work/challenges
: > "$challenges"
$D create-repository-key name=c "${fast[@]}" keyslot-copy="$work/s4" new-passphrase-fd=file:///dev/null \
    new-additional-passphrase-cmd="$work/card" > /dev/null
check "a slot with a command's answer alone" [ $? -eq 0 ]
check "  the command asked twice, 32 bytes each" [ "$(size "$challenges")" -eq 64 ]
check "  the same challenge both times" \
    cmp -s <(head -c 32 "$challenges") <(tail -c 32 "$challenges")
$D verify-keyslot keyslot-file="$work/s4" passphrase-fd=file:///dev/null \
    additional-passphrase-cmd="$work/card" > /dev/null
check "  opens with the command" [ $? -eq 0 ]
$D verify-keyslot keyslot-file="$work/s4" passphrase-fd=file:///dev/null > /dev/null
check "  not without it" [ $? -eq 1 ]
# Under a 64 KiB locked-memory limit, the kernel's default before Linux 5.16
# (8 MiB since). Root is exempt from the limit, so this guards only when the
# test is run as an ordinary user.
( ulimit -l 64 && exec $D create-repository-key name=c "${fast[@]}" new-passphrase-fd=$P/pw \
      new-additional-passphrase-cmd="$work/card" ) > /dev/null
check "a command's answer under a 64 KiB locked-memory limit" [ $? -eq 0 ]
refused "a command answering differently" "answered the same challenge differently" \
    create-repository-key name=c "${fast[@]}" new-passphrase-fd=$P/pw \
    new-additional-passphrase-cmd=sh =-c ='head -c 8 /dev/urandom'
refused "a command that fails" 'additional-passphrase-cmd failed: "false"' \
    create-repository-key name=c "${fast[@]}" new-passphrase-fd=$P/pw \
    new-additional-passphrase-cmd=false
refused "a command writing more than 64 KiB" "more than 64 KiB" \
    create-repository-key name=c "${fast[@]}" new-passphrase-fd=$P/pw \
    new-additional-passphrase-cmd=sh =-c ='head -c 65537 /dev/zero'
$D create-repository-key name=c "${fast[@]}" new-passphrase-fd=$P/pw \
    new-additional-passphrase-cmd=sh =-c ='head -c 65536 /dev/zero' > /dev/null
check "a command writing exactly 64 KiB" [ $? -eq 0 ]

# --------------------------
# create-retirement-token
# --------------------------
$D create-retirement-token from="$s1" passphrase-fd=$P/pw > "$work/t1"
check "a token of 16 bytes" [ $? -eq 0 ] && check "  16 bytes and a 16-byte checksum" [ "$(size "$work/t1")" -eq 32 ]
$D create-retirement-token from="$work/slot2" passphrase-fd=$P/pw2 retire="$work/slot1" \
    > "$work/t1b"
check "retire=: the same token from another slot of the secret" \
    cmp -s "$work/t1" "$work/t1b"
$D create-retirement-token from="$work/slot2" passphrase-fd=$P/pw2 > "$work/t2"
differ() { ! cmp -s "$1" "$2"; }
check "another slot, another token" differ "$work/t1" "$work/t2"
refused "a token with the wrong passphrase" "does not open" create-retirement-token \
    from="$s1" passphrase-fd=$P/pw2

# --------------------------
# cmd=
# --------------------------
$D create-keyslot from="$s1" passphrase-fd=$P/pw name=tee "${fast[@]}" \
    new-passphrase-fd=$P/pw2 cmd=tee ="$work/copy" > "$out"
check "cmd=tee: succeeds" [ $? -eq 0 ]
check "  the slot reaches the command" [ "$(size "$work/copy")" -eq 172 ]
check "  and its standard output passes through" cmp -s "$work/copy" "$out"
refused "cmd=false" "has not reached the repository" create-repository-key name=f \
    "${fast[@]}" keyslot-copy="$work/s5" new-passphrase-fd=$P/pw cmd=false
check "  and says that no copy was kept" has "$err" "no copy of the key slot was kept"
check "  and leaves none, nor a .partial file" [ -z "$(ls -A "$work" | grep '^s5')" ]
$D create-keyslot from="$s1" passphrase-fd=$P/pw name=kept "${fast[@]}" \
    keyslot-copy="$work/s6" new-passphrase-fd=$P/pw2 cmd=sh =-c ="cat > $work/sent; false" \
    > /dev/null 2> "$err"
check "create-keyslot whose cmd fails: fails" [ $? -eq 1 ]
check "  and names the copy" has "$err" "import-keyslot takes its copy, $work/s6"
check "  which is the slot sent, byte for byte" cmp -s "$work/s6" "$work/sent"

# --------------------------
# Argument errors, not crashes: an empty command, and a descriptor that is
# not open.
# --------------------------
argument_error() {   # what, arguments…
    local what=$1; shift
    $D "$@" > "$out" 2> "$err"
    check "$what: exits 1" [ $? -eq 1 ]
    check "$what: an argument error" has "$err" "Argument error"
    check "$what: nothing written" [ ! -s "$out" ]
}
argument_error "an empty new-additional-passphrase-cmd" create-repository-key name=x \
    "${fast[@]}" new-passphrase-fd=$P/pw new-additional-passphrase-cmd:
argument_error "an empty cmd" create-repository-key name=x "${fast[@]}" \
    new-passphrase-fd=$P/pw cmd:
argument_error "new-passphrase-fd of a descriptor not open" create-repository-key name=x \
    "${fast[@]}" new-passphrase-fd=97
argument_error "new-passphrase-fd=-1" create-repository-key name=x "${fast[@]}" \
    new-passphrase-fd=-1
$D create-repository-key name=x "${fast[@]}" new-passphrase-fd=3 3< "$work/pw" \
    > "$work/keys3"
check "new-passphrase-fd=3, open: succeeds" [ $? -eq 0 ]
check "  and writes the repository key" [ -s "$work/keys3" ]

if [ $failures -ne 0 ]; then
    die "$failures check(s) failed"
fi
echo PASS
exit 0
}
