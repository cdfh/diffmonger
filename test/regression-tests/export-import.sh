#!/usr/bin/env bash
{

# Regression test: export-repository and snapshot-import (design.md §8.5,
# §4.6). sweep-export.sh interrupts an export at every point;
# this test checks the rest, on real ZFS as on the fake. Every zfs command
# of snapshot-import runs through its zfs-cmd, a logger and then
# test/fault-cmd, which kills the import at a chosen zfs verb.
#
# Sources, made once: 51 snapshots (nodes up to 50; 50's Fenwick path is
# 0 32 48 50, its run of imports 0 16 32 40 44 46 48 49 50), 5 snapshots
# (0 2 3 4), and 1 (0). The new repository is made afresh for each section.
#
# 1. Into an existing dataset: refused, naming it; nothing created; the
#    dataset untouched; asked by listing its own snapshots (§4.11).
# 2. A plain export of 50: nodes 0 16 32 40 44 46 48 49 50; node 0's
#    snapshot named with the new repository's UUID, and each other as its
#    node says, none under the name it had (design.md §3.2); the dataset holding 50's Fenwick
#    path; GUIDs kept; every listing of a dataset's own snapshots (-d 1);
#    every zfs get of one snapshot's GUID; no incomplete-repository; the
#    scratch empty; list-nodes; a snapshot then takes 51.
# 3. An export into the same, complete, repository: refused (node 51 is
#    present), changing nothing.
# 4. Killed just after the receive of 0, 32, 44, 48, 49, 50: the export
#    fails; the nodes before it are present, with incomplete-repository and
#    the leftover snapshot received; receive's -F has destroyed what it
#    should (at 32, 16; at 48, 40 44 46); every command the CLI lists
#    refuses the repository with §4.6's message, changing nothing; an
#    export into it again is refused at node 0.
# 5. Killed at node 0's receive: incomplete-repository, no node, nothing
#    received; every command refuses; deleted and made again, the export
#    succeeds, leaving no incomplete-repository, and snapshot works. The
#    same after a kill at 48.
# 6. Killed at node 0's first zfs command, before incomplete-repository:
#    nothing left; the repository usable; an export into it again succeeds.
# 7. A snapshot run between two imports: refused for incomplete-repository;
#    the export completes with no stray node.
# 8. Headers refused by step 1 or the header check, changing nothing: a
#    node above 0 with no incomplete-repository; a node above the export's
#    last; an incomplete-repository from another export; a dangling
#    symlink named incomplete-repository.
# 9. A stream that is not the node its header claims (49's under 50's
#    header): refused, naming both identifiers; nodes up to 49 kept with
#    incomplete-repository; every command refuses.
# 10. An export at N = 0: incomplete-repository made and removed in one
#    run; snapshot works.
# 11. Input that is not export's: random bytes, a header of another
#    protocol (and of two earlier ones of this one), nothing: refused,
#    creating nothing.
# 12. Encrypted into encrypted: the wrong passphrase refused before any
#    command starts; the export succeeds; the new repository restores
#    with its own passphrase, not the old one.
#
# That a kill anywhere leaves a state that is refused, then made again, is
# checked at every point by sweep-export.sh, and here only at the points of
# sections 4 to 6.
#
# About 10 s against the fake. Shown to fail against a scratch build of
# snapshot-import accepting a later node with no incomplete-repository:
# section 8, "n > 0 … : message" (refused later, for another reason).

set -eo pipefail

warn() { printf "%s\n" "$*" >&2; }
die()  { warn "$@"; exit 1; }

[[ -n "$DIFFMONGER_CMD" && -x "$DIFFMONGER_CMD" && -n "$DIFFMONGER_DATASET" ]] \
    || die "DIFFMONGER_CMD=path DIFFMONGER_DATASET=dataset $0"

# Absolute: the test works in its scratch directory.
D="$( cd "$( dirname "$DIFFMONGER_CMD" )" && pwd )/$( basename "$DIFFMONGER_CMD" )"
tests="$( cd "$( dirname "${BASH_SOURCE[0]}" )/.." && pwd )"
src51="$DIFFMONGER_DATASET/diffmonger-temporary-dataset"
src5="$DIFFMONGER_DATASET/diffmonger-temporary-dataset5"
src1="$DIFFMONGER_DATASET/diffmonger-temporary-dataset1"
srcE="$DIFFMONGER_DATASET/diffmonger-temporary-encrypted"
new="$DIFFMONGER_DATASET/diffmonger-temporary-imported"
restored="$DIFFMONGER_DATASET/diffmonger-temporary-restored"
restored2="$DIFFMONGER_DATASET/diffmonger-temporary-restored2"
all_datasets=( "$src51" "$src5" "$src1" "$srcE" "$new" "$restored" "$restored2" )
W="$( mktemp -d "$PWD/$USER-diffmonger.XXXXXXXXXXXX" )"
OLD51="$W/old51" OLD5="$W/old5" OLD1="$W/old1" NEW="$W/new"
cd "$W"

section=
check() { local what="$1"; shift; "$@" || die "$section: $what"; }
has() { grep -q -- "$2" "$1"; }
destroy() { zfs list -H -o name "$1" > /dev/null 2>&1 && zfs destroy -R "$1" || :; }
nodes() { ls "$1/snapshots" 2> /dev/null | sort -n | tr '\n' ' ' | sed 's/ $//'; }
# The snapshots of a dataset, in order, by name after the @.
snaps() { zfs list -H -t snapshot -d 1 -o name "$1" 2> /dev/null | sed 's/.*@//' | tr '\n' ' ' \
              | sed 's/ $//'; }
guid_of() { zfs get -H -p -o value guid "$1@$2"; }
# Whether the new dataset exists, and its snapshots with their GUIDs.
zstate() {
    zfs list -H -o name "$new" 2> /dev/null || :
    zfs list -H -p -t snapshot -d 1 -o name,guid "$new" 2> /dev/null || :
}
# The UUID: the file's record, its first 16 bytes (design.md §3).
uuid_of() { od -An -tx1 -N16 "$1/repository-uuid" | tr -d ' \n'; }
# The nodes whose snapshots a dataset holds, by their names.
snap_nodes() { snaps "$1" | tr ' ' '\n' | sed -nE 's/^diffmonger-([0-9]+)-[0-9a-f]{32}$/\1/p' \
                   | tr '\n' ' ' | sed 's/ $//'; }
# The name of a dataset's snapshot of node $2.
snap_of() { snaps "$1" | tr ' ' '\n' | grep "^diffmonger-$2-"; }
# Everything in a repository, with sizes and modification times.
tree() { ( cd "$1" && find . -printf '%P %s %T@\n' | sort ); }
incomplete() { [[ -e "$1/incomplete-repository" ]]; }

# An export header (ExportProtocol.cpp) for last N, node n, from a zfs
# repository, with a dummy timestamp and backend identifier: enough for
# every refusal before a receive.
mkhdr() { python3 -I -c '
import struct,sys
uuid=bytes.fromhex("c3a7b8d3695f4c9aa5b27512132188d4")
driver=bytes.fromhex("e37cfbbe3516af29f4267ec1df50c161")
ident=b"x"*8
b=uuid + driver + struct.pack("<QQq",int(sys.argv[1]),int(sys.argv[2]),0) + struct.pack("<I",len(ident)) + ident
sys.stdout.buffer.write(struct.pack("<I",len(b)) + b)' "$1" "$2"; }

# snapshot-import's zfs-cmd: a logger of every zfs command (the
# arguments after fault-cmd and zfs's name) into $W/zfs-log, then
# test/fault-cmd.
cat > "$W/zlog" <<EOF
#!/usr/bin/env bash
printf '%s\n' "\${*:3}" >> "$W/zfs-log"
exec "\$@"
EOF
chmod +x "$W/zlog"
zcmd=( "=zfs-cmd=$W/zlog" "==$tests/fault-cmd" "==zfs" )

# A cmd= wrapper: counts its runs; on run $KILL_AT, arranges for the import's
# first zfs $KILL_VERB (default send: just after its receive) to kill it.
cat > "$W/killer" <<EOF
#!/usr/bin/env bash
n=\$(( \$(cat "$W/count" 2>/dev/null || echo 0) + 1 )); echo \$n > "$W/count"
if [[ "\$n" = "\$KILL_AT" ]]; then echo \${KILL_VERB:-send}:kill > "$W/fault"; export FAULT_FILE="$W/fault"; fi
exec "\$@"
EOF
chmod +x "$W/killer"

# A cmd= wrapper: on run $MEDDLE_AT, first runs snapshot on the new
# repository (a command between two imports), keeping its output
# and status, then the import.
cat > "$W/meddler" <<EOF
#!/usr/bin/env bash
n=\$(( \$(cat "$W/count" 2>/dev/null || echo 0) + 1 )); echo \$n > "$W/count"
if [[ "\$n" = "\$MEDDLE_AT" ]]; then
    "$D" snapshot R="$NEW" dataset="$new" < /dev/null > "$W/meddled" 2>&1
    echo \$? > "$W/meddled.rc"
fi
exec "\$@"
EOF
chmod +x "$W/meddler"

# A cmd= wrapper: keeps each node's stream; for node $SWAP_INTO, sends the
# stream kept for node $SWAP_FROM under SWAP_INTO's header. The header's
# body is the protocol's UUID, the driver's (16 bytes each), N, then the
# node (bytes 40 to 48).
cat > "$W/swapper.py" <<'EOF'
import os,struct,subprocess,sys
w=os.environ['SWAPDIR']; i=sys.stdin.buffer
lb=i.read(4); body=i.read(struct.unpack('<I',lb)[0]); stream=i.read()
node=struct.unpack('<Q',body[40:48])[0]
open(os.path.join(w,str(node)),'wb').write(stream)
if node==int(os.environ['SWAP_INTO']):
    stream=open(os.path.join(w,os.environ['SWAP_FROM']),'rb').read()
sys.exit(subprocess.run(sys.argv[1:],input=lb+body+stream).returncode)
EOF

# export_with <old> <node> <wrapper words…>: the grammar wants each element
# of cmd as its own =element, and the driver's zfs-cmd one level further.
export_with() {
    local old="$1" node="$2"; shift 2
    local -a args=( "cmd=$1" ); shift
    for w in "$@" "$D" snapshot-import "R=$NEW" "dataset=$new"; do args+=( "=$w" ); done
    "$D" export-repository R="$old" node="$node" "${args[@]}" "${zcmd[@]}"
}
export_plain() {
    "$D" export-repository R="$1" node="$2" cmd="$D" =snapshot-import =R="$NEW" \
        =dataset="$new" "${zcmd[@]}"
}
# The new repository and its dataset, made afresh.
renew() {
    rm -rf "$NEW" "$W/count" "$W/fault"
    destroy "$new"
    "$D" init R="$NEW" encryption=false > /dev/null || die "init failed"
}

# Every command the CLI lists (help, top level) is run on $NEW, which must
# hold incomplete-repository from an export up to $1. Each must refuse with
# design.md §4.6's message, changing nothing; a command that opens no
# repository must be listed below, and a command in neither list fails, so
# that a new command is classified when it is added.
refuses_all() {
    local N="$1" label="$2" before_tree before_state cmd rc commands
    before_tree="$( tree "$NEW" )"; before_state="$( zstate )"
    # The top-level page's commands: the first word of each entry of its
    # COMMANDS section, as groff renders it (design.md §4.14).
    commands="$( "$D" help 2>&1 | awk '/^[^ ]/ { s = /^COMMANDS$/; next }
                                       s && /^       [^ ]/ { print $1 }' )"
    [[ -n "$commands" ]] || die "$section: $label: could not list the CLI's commands"
    for cmd in $commands; do
        rc=0
        case "$cmd" in
            init|init-mirror|util/*|create-repository-key|create-keyslot|create-retirement-token)
                continue ;;  # open no repository
            verify-keyslot)
                "$D" verify-keyslot R="$NEW" passphrase-fd=file:///dev/null < /dev/null > out 2>&1 || rc=$? ;;
            show-init|show-mirror-config|list-nodes|dump-backend-versions|verify|list-keyslots|import-keyslot|retire-keyslot|send|receive|trust-all-and-prune)
                "$D" "$cmd" R="$NEW" < /dev/null > out 2>&1 || rc=$? ;;
            set-mirror-config)
                "$D" set-mirror-config R="$NEW" min-duration-between-snapshots=1h < /dev/null > out 2>&1 || rc=$? ;;
            discard)
                "$D" discard R="$NEW" after=0 dataset="$new" < /dev/null > out 2>&1 || rc=$? ;;
            dump-keyslot)
                "$D" dump-keyslot R="$NEW" fingerprint=000000000 < /dev/null > out 2>&1 || rc=$? ;;
            snapshot)
                "$D" snapshot R="$NEW" dataset="$new" < /dev/null > out 2>&1 || rc=$? ;;
            restore)
                "$D" restore R="$NEW" dataset="$restored" < /dev/null > out 2>&1 || rc=$? ;;
            export-repository)
                "$D" export-repository R="$NEW" node=0 cmd=true < /dev/null > out 2>&1 || rc=$? ;;
            snapshot-import)
                mkhdr 0 0 | "$D" snapshot-import R="$NEW" dataset="$new" > out 2>&1 || rc=$? ;;
            *)  die "$section: $label: command $cmd not classified in refuses_all" ;;
        esac
        (( rc != 0 )) && has out "incomplete-repository" && has out "up to node $N" \
            && has out "dataset $new" && has out "Delete the repository" \
            || die "$section: $label: $cmd not refused as it should be (rc $rc: $( head -c 300 out ))"
    done
    [[ "$before_tree" = "$( tree "$NEW" )" && "$before_state" = "$( zstate )" ]] \
        || die "$section: $label: the refusals changed something"
}

# The sources.
source_of() {  # source_of <repository> <dataset> <snapshots>
    destroy "$2"
    "$D" init R="$1" encryption=false > /dev/null || die "init failed"
    zfs create -u "$2"
    for (( i = 0; i != $3; i++ )); do
        "$D" snapshot R="$1" dataset="$2" > /dev/null 2>&1 || die "snapshot failed"
    done
}
source_of "$OLD51" "$src51" 51
source_of "$OLD5" "$src5" 5
source_of "$OLD1" "$src1" 1
path50="0 16 32 40 44 46 48 49 50"

section="1. Existing dataset"
renew
zfs create -u "$new"; before="$( zstate )"; : > "$W/zfs-log"
rc=0; export_plain "$OLD51" 50 > out 2>&1 || rc=$?
check "export fails" [ $rc -ne 0 ]
check "message" has out "Dataset $new exists"
check "no node, no incomplete-repository" bash -c "[ -z '$( nodes "$NEW" )' ] && [ ! -e '$NEW/incomplete-repository' ]"
check "dataset untouched" [ "$before" = "$( zstate )" ]
check "asked by listing its snapshots (design.md §4.11)" \
    has "$W/zfs-log" "^list -H -p -t snapshot -d 1 -o name,guid $new\$"

section="2. Plain export, then the new repository's names and queries"
renew; : > "$W/zfs-log"
rc=0; export_plain "$OLD51" 50 > out 2>&1 || rc=$?
check "export succeeds" [ $rc -eq 0 ]
check "nodes $path50" [ "$( nodes "$NEW" )" = "$path50" ]
check "the dataset holds 50's Fenwick path" [ "$( snap_nodes "$new" )" = "0 32 48 50" ]
check "node 0's snapshot named with the new repository's UUID" \
    [ "$( snap_of "$new" 0 )" = "diffmonger-0-$( uuid_of "$NEW" )" ]
"$D" list-nodes R="$NEW" > out 2>&1
for k in 0 32 48 50; do
    check "snapshot $k is the one its node names" has out " $( snap_of "$new" $k ) "
    check "  and not under the old name" [ "$( snap_of "$new" $k )" != "$( snap_of "$src51" $k )" ]
done
check "GUIDs kept (node 50)" \
    [ "$( guid_of "$new" "$( snap_of "$new" 50 )" )" = "$( guid_of "$src51" "$( snap_of "$src51" 50 )" )" ]
check "every snapshot listing is of one dataset's own (-d 1)" \
    bash -c "! grep -- '-t snapshot' '$W/zfs-log' | grep -qv -- ' -d 1 '"
check "every zfs get asks one snapshot's GUID" \
    bash -c "! grep '^get ' '$W/zfs-log' | grep -qv '^get -H -p -o value guid [^ @]*@[^ ]*\$'"
check "incomplete-repository removed at the end" bash -c "! [ -e '$NEW/incomplete-repository' ]"
check "scratch empty" [ -z "$( ls -A "$NEW/temporary-snapshot" 2> /dev/null )" ]
"$D" list-nodes R="$NEW" show=trusted > out 2>&1
check "list-nodes works" [ "$( tr '\n' ' ' < out | sed 's/ $//' )" = "$path50" ]
"$D" snapshot R="$NEW" dataset="$new" > out 2>&1
check "snapshot continues at 51" [ "$( nodes "$NEW" )" = "$path50 51" ]

section="3. Second export into the same (complete) repository"
before="$( zstate )"
rc=0; export_plain "$OLD51" 50 > out 2>&1 || rc=$?
check "fails" [ $rc -ne 0 ]
check "message" has out "node 51 is present"
check "dataset unchanged, no incomplete-repository" \
    bash -c "[ '$before' = '$( zstate )' ] && [ ! -e '$NEW/incomplete-repository' ]"

section="4. Killed after a receive; every command refuses, changing nothing"
# run → node: 1→0 3→32 5→44 7→48 8→49 9→50
for spec in "1 0 none" "3 32 0+16" "5 44 0+16+32+40" "7 48 0+16+32+40+44+46" \
            "8 49 0+16+32+40+44+46+48" "9 50 0+16+32+40+44+46+48+49"; do
    set -- $spec; at=$1 k=$2 expect="$( tr + ' ' <<< "$3" )"; [[ "$expect" != none ]] || expect=
    renew
    rc=0; KILL_AT=$at export_with "$OLD51" 50 "$W/killer" > out 2>&1 || rc=$?
    check "kill at $k: export fails" [ $rc -ne 0 ]
    check "kill at $k: nodes '$expect'" [ "$( nodes "$NEW" )" = "$expect" ]
    check "kill at $k: incomplete-repository present" incomplete "$NEW"
    check "kill at $k: leftover @$k received" bash -c "[[ ' $( snap_nodes "$new" ) ' == *' $k '* ]]"
    case $k in   # the -F of §8.5 step 3, which is why incomplete-repository exists
        32) check "kill at 32: the -F destroyed 16" \
                [ "$( snap_nodes "$new" )" = "0 32" ] ;;
        48) check "kill at 48: the -F destroyed 40 44 46" \
                [ "$( snap_nodes "$new" )" = "0 32 48" ] ;;
    esac
    refuses_all 50 "kill at $k"
    rc=0; export_plain "$OLD51" 50 > out 2>&1 || rc=$?
    check "kill at $k: an export into it again refused" [ $rc -ne 0 ]
    check "kill at $k:   at node 0, for incomplete-repository" \
        has out "Cannot import node 0: the repository holds incomplete-repository"
done

section="5. Killed at node 0's receive, after the file is created; then delete and rerun"
renew
rc=0; KILL_VERB=receive KILL_AT=1 export_with "$OLD5" 4 "$W/killer" > out 2>&1 || rc=$?
check "export fails" [ $rc -ne 0 ]
check "incomplete-repository present, no node, nothing received" \
    bash -c "[ -e '$NEW/incomplete-repository' ] && [ -z '$( nodes "$NEW" )' ] && [ -z '$( snaps "$new" )' ]"
refuses_all 4 "killed at node 0's receive"
renew
rc=0; export_plain "$OLD5" 4 > out 2>&1 || rc=$?
check "after deleting the repository and the dataset, the export succeeds" \
    [ $rc -eq 0 -a "$( nodes "$NEW" )" = "0 2 3 4" ]
check "  and leaves no incomplete-repository" bash -c "! [ -e '$NEW/incomplete-repository' ]"
rc=0; "$D" snapshot R="$NEW" dataset="$new" > out 2>&1 || rc=$?
check "  and snapshot works" [ $rc -eq 0 -a "$( nodes "$NEW" )" = "0 2 3 4 5" ]
# The same after a kill further on (node 48), where the dataset was left
# without the snapshots the next node needs.
renew
KILL_AT=7 export_with "$OLD51" 50 "$W/killer" > /dev/null 2>&1 || :
renew
rc=0; export_plain "$OLD51" 50 > out 2>&1 || rc=$?
check "after a kill at 48, delete and rerun succeeds" [ $rc -eq 0 -a "$( nodes "$NEW" )" = "$path50" ]
check "  and leaves no incomplete-repository" bash -c "! [ -e '$NEW/incomplete-repository' ]"

section="6. Killed in node 0's import before incomplete-repository exists"
renew
rc=0; KILL_VERB=list KILL_AT=1 export_with "$OLD5" 4 "$W/killer" > out 2>&1 || rc=$?
check "export fails" [ $rc -ne 0 ]
check "nothing left: no file, no node, no dataset" \
    bash -c "[ ! -e '$NEW/incomplete-repository' ] && [ -z '$( nodes "$NEW" )' ] && [ -z '$( snaps "$new" )' ]"
check "the repository is usable (list-nodes)" "$D" list-nodes R="$NEW" > /dev/null 2>&1
rc=0; export_plain "$OLD5" 4 > out 2>&1 || rc=$?
check "an export into it again succeeds" [ $rc -eq 0 -a "$( nodes "$NEW" )" = "0 2 3 4" ]

section="7. A command between two imports"
renew; rm -f "$W/meddled" "$W/meddled.rc"
rc=0; MEDDLE_AT=3 export_with "$OLD51" 50 "$W/meddler" > out 2>&1 || rc=$?
check "the snapshot before node 32's import ran, and was refused" \
    bash -c "[ -s '$W/meddled.rc' ] && [ \"\$( cat '$W/meddled.rc' )\" != 0 ]"
check "  for incomplete-repository" has "$W/meddled" "holds incomplete-repository"
check "the export completes" [ $rc -eq 0 ]
check "no stray node (exactly $path50)" [ "$( nodes "$NEW" )" = "$path50" ]
check "no incomplete-repository at the end" bash -c "! [ -e '$NEW/incomplete-repository' ]"

section="8. Headers refused by step 1 or by the header check"
renew
before_tree="$( tree "$NEW" )"; before_state="$( zstate )"
rc=0; mkhdr 50 16 | "$D" snapshot-import R="$NEW" dataset="$new" > out 2>&1 || rc=$?
check "n > 0 into a repository without incomplete-repository: refused" [ $rc -ne 0 ]
check "  message" has out "holds no incomplete-repository"
rc=0; mkhdr 3 4 | "$D" snapshot-import R="$NEW" dataset="$new" > out 2>&1 || rc=$?
check "node above last: refused" [ $rc -ne 0 ]
check "  message" has out "above the export's last node 3"
check "nothing changed" [ "$before_tree" = "$( tree "$NEW" )" -a "$before_state" = "$( zstate )" ]
renew
KILL_AT=5 export_with "$OLD51" 50 "$W/killer" > /dev/null 2>&1 || :  # N = 50, nodes up to 40
before_tree="$( tree "$NEW" )"; before_state="$( zstate )"
rc=0; mkhdr 60 48 | "$D" snapshot-import R="$NEW" dataset="$new" > out 2>&1 || rc=$?
check "incomplete-repository with another N: refused" [ $rc -ne 0 ]
check "  message" has out "incomplete-repository is from an export up to node 50"
check "nothing changed" [ "$before_tree" = "$( tree "$NEW" )" -a "$before_state" = "$( zstate )" ]
renew
ln -s "$W/nonexistent" "$NEW/incomplete-repository"
rc=0; "$D" list-nodes R="$NEW" > out 2>&1 || rc=$?
check "a dangling symlink named incomplete-repository: list-nodes refused" [ $rc -ne 0 ]
check "  message" has out "is incomplete: it holds incomplete-repository"

section="9. The stream is not the node its header claims (50's header, 49's stream; both from 48)"
renew; rm -rf "$W/swap"; mkdir "$W/swap"
rc=0; SWAPDIR="$W/swap" SWAP_INTO=50 SWAP_FROM=49 \
    export_with "$OLD51" 50 python3 -I "$W/swapper.py" > out 2>&1 || rc=$?
s50="$( snap_of "$src51" 50 )" s49="$( snap_of "$src51" 49 )"
check "export fails" [ $rc -ne 0 ]
check "names the snapshot received" \
    has out "the snapshot received is $( snap_of "$new" 50 ) (guid $( guid_of "$src51" "$s49" ))"
check "names the snapshot expected" \
    has out "$s50 (guid $( guid_of "$src51" "$s50" ))"
check "nodes up to 49, incomplete-repository kept" \
    bash -c "[ '$( nodes "$NEW" )' = '0 16 32 40 44 46 48 49' ] && [ -e '$NEW/incomplete-repository' ]"
refuses_all 50 "wrong stream"

section="10. Export at N = 0: the file is created and removed in one run"
renew
rc=0; export_plain "$OLD1" 0 > out 2>&1 || rc=$?
check "export succeeds, node 0" [ $rc -eq 0 -a "$( nodes "$NEW" )" = 0 ]
check "no incomplete-repository" bash -c "! [ -e '$NEW/incomplete-repository' ]"
rc=0; "$D" snapshot R="$NEW" dataset="$new" > out 2>&1 || rc=$?
check "snapshot works" [ $rc -eq 0 -a "$( nodes "$NEW" )" = "0 1" ]

section="11. Input that is not export's"
renew
head -c 100 /dev/urandom > junk
"$D" snapshot-import R="$NEW" dataset="$new" < junk > out 2>&1 || :
check "random bytes: no valid header" has out "no valid header"
python3 -I -c 'import struct,sys; sys.stdout.buffer.write(struct.pack("<I",40) + bytes(40))' > wrong
"$D" snapshot-import R="$NEW" dataset="$new" < wrong > out 2>&1 || :
check "wrong UUID: unknown export protocol" has out "unknown export protocol"
"$D" snapshot-import R="$NEW" dataset="$new" < /dev/null > out 2>&1 || :
check "nothing: no header" has out "End of input"
check "nothing created" \
    bash -c "[ -z '$( nodes "$NEW" )' ] && [ -z '$( snaps "$new" )' ] && [ ! -e '$NEW/incomplete-repository' ]"

section="12. Encrypted repositories"
printf old-secret > pw-old; printf new-secret > pw-new
OLDE="$W/oldE"
destroy "$srcE"; renew; rm -rf "$NEW"
"$D" create-repository-key name=old opslimit=1 memlimit=8K new-passphrase-fd="file://$W/pw-old" \
    | "$D" init R="$OLDE" > /dev/null || die "init failed"
zfs create -u "$srcE"
for (( i = 0; i != 10; i++ )); do
    "$D" snapshot R="$OLDE" dataset="$srcE" > /dev/null 2>&1 || die "snapshot failed"
done
"$D" create-repository-key name=new opslimit=1 memlimit=8K new-passphrase-fd="file://$W/pw-new" \
    | "$D" init R="$NEW" > /dev/null || die "init failed"
"$D" export-repository R="$OLDE" node=9 passphrase-fd="file://$W/pw-new" cmd=touch ="$W/touched" \
    > out 2>&1 || :
check "wrong passphrase: refused" has out "opens no live key slot"
check "wrong passphrase: no command started" bash -c "! [ -e '$W/touched' ]"
rc=0; "$D" export-repository R="$OLDE" node=9 passphrase-fd="file://$W/pw-old" cmd="$D" \
    =snapshot-import =R="$NEW" =dataset="$new" "${zcmd[@]}" > out 2>&1 || rc=$?
check "encrypted into encrypted: export succeeds" [ $rc -eq 0 -a "$( nodes "$NEW" )" = "0 4 6 7 8 9" ]
check "  and leaves no incomplete-repository" bash -c "! [ -e '$NEW/incomplete-repository' ]"
rc=0; "$D" restore R="$NEW" dataset="$restored" passphrase-fd="file://$W/pw-new" > out 2>&1 || rc=$?
check "the new repository restores with its own passphrase" \
    [ $rc -eq 0 -a "$( snap_nodes "$restored" )" = "0 8 9" ]
rc=0; "$D" restore R="$NEW" dataset="$restored2" passphrase-fd="file://$W/pw-old" > out 2>&1 || rc=$?
check "and not with the old one" [ $rc -ne 0 ]

cd ..
rm -rf "$W"
for d in "${all_datasets[@]}"; do destroy "$d"; done
echo PASS
}
