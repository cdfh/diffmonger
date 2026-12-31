#!/usr/bin/env bash
{

# Regression test: the -ssh-args companions (design.md §4.15,
# {concept:ssh-args}): a command given with its companion runs through ssh,
# with exactly the words given, and all works as it does without.
#
# ssh is a script ahead on PATH that records its arguments, then runs the
# dummy (test/dummy-ssh/ssh), which gives the remote command to sh, as sshd
# gives it to a login shell. Each companion names a destination of its own,
# so that the record shows which were used. The repositories' names, and
# one of receive-args, hold what a shell treats specially.
#
# 1. create-repository-key: its new-additional-passphrase-cmd (cat, which
#    answers a challenge with itself), and its cmd, diffmonger init, which
#    makes the source, encrypted.
# 2. snapshot, five times: every zfs through the driver's zfs-cmd-ssh-args; the
#    source holds alive-after(4).
# 3. send to receive, then, for the next node, receive from send: the mirror
#    holds the source's nodes, byte for byte.
# 4. export-repository: its additional-passphrase-cmd, its cmd, and, of the
#    snapshot-import that runs, the driver's zfs-cmd and after-initial-receive,
#    ssh within ssh; every zfs receive has the odd word of receive-args,
#    exactly; the new repository holds the source's nodes.
# 5. A companion without its command is refused, and ssh is not run.
#
# Shown to fail against the fake, each on a scratch
# build: the words sent through ssh as they are, not encoded (1, sh stops
# at the quote in the source's name); a companion ignored, its command run
# here (1: "no ssh to card"); a companion without its command not refused
# (5).

set -eo pipefail

warn() { printf "%s\n" "$*" >&2; }
die()  { warn "$@"; exit 1; }

[[ -n "$DIFFMONGER_CMD" && -x "$DIFFMONGER_CMD" && -n "$DIFFMONGER_DATASET" ]] \
    || die "DIFFMONGER_CMD=path DIFFMONGER_DATASET=dataset $0"

D="$DIFFMONGER_CMD"
dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset"
exported="$DIFFMONGER_DATASET/diffmonger-temporary-exported"
scratch="$( mktemp -d "$PWD/$USER-diffmonger.XXXXXXXXXXXX" )"
R="$scratch/it's a source"
M="$scratch/a \"\$mirror\" \\"
R2="$scratch/=100% new"
export odd="=it's a \"quoted\" \\ %d; word "
log="$scratch/zfs.log"
zfs="$( command -v zfs )" || die "no zfs on PATH"
dummy="$( cd "$( dirname "${BASH_SOURCE[0]}" )/../dummy-ssh" && pwd )/ssh"

mkdir "$scratch/bin"
cat > "$scratch/bin/ssh" <<EOF
#!/usr/bin/env bash
printf '%s\n' "\$*" >> '$scratch/ssh.log'
exec '$dummy' "\$@"
EOF
# zfs: records its verb and how many of its arguments are the odd word,
# which it leaves out, since zfs would refuse it.
cat > "$scratch/zfs" <<'EOF'
#!/usr/bin/env bash
log="$1"; shift
args=(); found=0
for a in "$@"; do if [[ "$a" = "$odd" ]]; then (( ++found )); else args+=( "$a" ); fi; done
printf '%s %s\n' "$2" "$found" >> "$log"
exec "${args[@]}"
EOF
chmod +x "$scratch/bin/ssh" "$scratch/zfs"
export PATH="$scratch/bin:$PATH"

diffmonger() {
    printf ': diffmonger %s\n' "$*" >&2
    "$D" "$@" || die "cmd failed: diffmonger $*"
}
destroy() { zfs list -H -o name "$1" > /dev/null 2>&1 && zfs destroy -R "$1" || :; }
nodes()   { ls "$1/snapshots" | sort -n | tr '\n' ' '; }
alive()   { "$D" util/alive-after node="$1" | sort -n | tr '\n' ' '; }

# through_ssh <label> <destination…>: since the last call, ssh ran for each
# destination, with its options before it and the remote command after, and
# for no other.
through_ssh() {
    local label="$1" to; shift
    for to in "$@"; do
        grep -q "^-p 22 $to@host sh -c " "$scratch/ssh.log" || die "$label: no ssh to $to"
        sed -i "/^-p 22 $to@host sh -c /d" "$scratch/ssh.log"
    done
    [[ ! -s "$scratch/ssh.log" ]] || die "$label: another ssh: $( cat "$scratch/ssh.log" )"
}

destroy "$dataset"; destroy "$exported"
zfs create -u "$dataset"
printf secret > "$scratch/pw"

# 1. The keys, and init.
diffmonger create-repository-key name=k opslimit=1 memlimit=8K \
    new-passphrase-fd="file://$scratch/pw" \
    new-additional-passphrase-cmd=cat new-additional-passphrase-cmd-ssh-args=-p =22 =card@host \
    cmd="$D" =init =R="$R" cmd-ssh-args=-p =22 =init@host
through_ssh 1 card init

# 2. The ZFS driver's.
take() {
    diffmonger snapshot R="$R" dataset="$dataset" zfs-cmd="$scratch/zfs" ="$log" ="$zfs" \
        zfs-cmd-ssh-args=-p =22 =zfs@host
}
for (( i = 0; i != 5; i++ )); do take; done
[[ "$( wc -l < "$log" )" -eq "$( wc -l < "$scratch/ssh.log" )" ]] \
    || die "2: a zfs without ssh, or an ssh without zfs"
through_ssh 2 zfs
[[ "$( nodes "$R" )" = "$( alive 4 )" ]] || die "2: nodes $( nodes "$R" ), not $( alive 4 )"

# 3. A mirror, from either end.
diffmonger init-mirror R="$M" min-duration-between-snapshots=1h
diffmonger send R="$R" cmd="$D" =receive =R="$M" cmd-ssh-args=-p =22 =mirror@host
through_ssh "3: send" mirror
diff -r "$R/snapshots" "$M/snapshots" || die "3: send: the mirror does not hold the source's nodes"
take
through_ssh "3: snapshot" zfs
diffmonger receive R="$M" cmd="$D" =send =R="$R" cmd-ssh-args=-p =22 =source@host
through_ssh "3: receive" source
cmp "$R/snapshots/5/blob" "$M/snapshots/5/blob" || die "3: receive: the mirror lacks node 5"

# 4. An export.
: > "$log"
diffmonger init R="$R2" encryption=false
diffmonger export-repository R="$R" passphrase-fd="file://$scratch/pw" \
    additional-passphrase-cmd=cat additional-passphrase-cmd-ssh-args=-p =22 =card@host \
    cmd="$D" =snapshot-import =R="$R2" =dataset="$exported" =receive-args=-u =="$odd" \
        =zfs-cmd="$scratch/zfs" =="$log" =="$zfs" =zfs-cmd-ssh-args=-p ==22 ==zfs@host \
        =after-initial-receive=touch =="$scratch/after $odd" \
        =after-initial-receive-ssh-args=-p ==22 ==after@host \
    cmd-ssh-args=-p =22 =import@host
through_ssh 4 card import zfs after
[[ -e "$scratch/after $odd" ]] || die "4: after-initial-receive did not make its file"
[[ "$( grep '^receive ' "$log" | sort | uniq -c )" =~ ^\ *$( alive 5 | wc -w )\ receive\ 1$ ]] \
    || die "4: receives without the odd word: $( cat "$log" )"
[[ "$( nodes "$R2" )" = "$( alive 5 )" ]] || die "4: imported $( nodes "$R2" ), not $( alive 5 )"

# 5. A companion without its command.
! "$D" send R="$R" cmd-ssh-args=-p =22 =mirror@host 2> "$scratch/err" \
    || die "5: send accepted a companion without cmd"
grep -q 'cmd-ssh-args: given without cmd' "$scratch/err" \
    || die "5: refused, but not for that: $( cat "$scratch/err" )"
through_ssh 5

rm -rf "$scratch"
destroy "$dataset"; destroy "$exported"
echo PASS
}
