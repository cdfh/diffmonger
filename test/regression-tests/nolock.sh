#!/usr/bin/env bash
{

# Regression test: nolock (design.md §4.1; scenarios 9, 29, 31, 32).
#
# On an encrypted source of 6 snapshots (0 2 3 4 5) and a mirror of it.
#
# The source and the mirror are made in rw/, and reached read-only at ro/:
# as root, through a read-only bind mount of rw/ (root ignores permissions);
# otherwise, as a copy of rw/ with write permission removed. Storage that
# cannot be locked is ro/ with a library preloaded that makes flock fail
# with ENOLCK on whatever is under a directory it is given.
#
# 1. A repository the user cannot write to (scenario 29): through ro/,
#    list-nodes and restore work without nolock, the lock taken (design.md
#    §4.1). As root only: through ro/, list-nodes waits while a send holds
#    the lock through rw/; and on a copy owned by root that another user
#    (nobody) can read but not write, list-nodes works for that user.
# 2. Storage that cannot be locked (scenario 30): through ro/, list-nodes
#    and restore fail, saying "No locks available" and mentioning both
#    nolock=true and nolock=even-when-writing, and restore creates no
#    dataset. With nolock=true, every command that never changes the
#    repository works there, as without it on the repository itself:
#    list-nodes, show-init, list-keyslots, dump-keyslot, verify-keyslot,
#    dump-backend-versions, verify, restore (the head's Fenwick path),
#    export-repository (into a new repository, which then holds the same
#    nodes), send (into a new mirror, likewise) and, on the mirror,
#    show-mirror-config. As root only, for
#    nobody, on the copy, made unlockable, list-nodes and show-init work.
#    The repositories are unchanged (scenario 9).
# 3. With nolock=true, every other command that `help` lists at the top
#    level is refused before it does anything (scenario 31): the eight that
#    may change the repository saying that nolock=true is only for the
#    commands that never change it, and that the command takes
#    nolock=even-when-writing; the rest, which take no lock, that nolock
#    (or R) is not one of their parameters (design.md §4.14). The repository and
#    the dataset are unchanged, and init and init-mirror create nothing. A
#    command added later that accepts nolock=true fails the test until it
#    is listed as one that never changes the repository.
# 4. nolock takes only true and even-when-writing: false and the empty
#    value are refused before list-nodes runs.
# 5. nolock=even-when-writing (scenario 32). While a `send` holds the
#    lock, list-nodes waits for it, list-nodes with nolock=true does not,
#    and snapshot with nolock=even-when-writing runs at once, saying so
#    first, and takes node 6.
#
# Needs a C compiler (cc) for the preloaded library. Run as root, it needs
# the directory it is run from to allow a bind mount, and makes the copy for
# nobody under ${TMPDIR:-/tmp}, which nobody must be able to reach. Run as
# another user, it skips the checks that only root can make, saying so.
#
# Shown to fail against scratch builds: with the lock on a file opened for
# writing, not on the directory, section 1 ("1: list-nodes through ro/ did
# not wait for the lock held through rw/ (exited 1)", refused the lock);
# never locking, section 1 (the same, "exited 0"); locking despite nolock,
# section 2 ("2: list-nodes: exited 1: Cannot take the lock …"); with
# nolock=true refused for no command, section 3 ("3: create-keyslot:
# Argument error …", its own parameters then being parsed); with no warning
# for even-when-writing, section 5 ("5: create-keyslot: does not say so
# first").

set -eo pipefail

warn() { printf "%s\n" "$*" >&2; }
die()  { warn "$@"; exit 1; }

usage() {
    die "DIFFMONGER_CMD=path DIFFMONGER_DATASET=dataset $0"
}

[[ -n "$DIFFMONGER_CMD" && -x "$DIFFMONGER_CMD" ]] || usage
[[ -n "$DIFFMONGER_DATASET" ]] || usage
root=false
(( EUID == 0 )) && root=true
$root || warn "$0: not root: the checks through a bind mount and as another user (nobody) are skipped"

D="$( realpath "$DIFFMONGER_CMD" )"
dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset"
target="$DIFFMONGER_DATASET/diffmonger-temporary-restored"

repositories="$( realpath "$( mktemp -d "$USER-diffmonger.XXXXXXXXXXXX" )" )"
[[ -n "$repositories" ]] || die "Could not create a directory for the repositories"
# The source and the mirror are in rw/, reached read-only at ro/.
R="$repositories/rw/source"
M="$repositories/rw/mirror"
RO="$repositories/ro/source"
MRO="$repositories/ro/mirror"
# For nobody: a copy of the source under a directory nobody can reach.
readable="$( mktemp -d "${TMPDIR:-/tmp}/nolock.XXXXXXXXXXXX" )"
C="$readable/copy"
# Undoes what makes ro/ read-only, so that it can be removed.
release_ro() {
    if $root; then
        mountpoint -q "$repositories/ro" && umount "$repositories/ro" || :
    else
        chmod -R u+w "$repositories/ro" 2> /dev/null || :
    fi
}
trap 'release_ro; rm -rf "$readable"' EXIT

destroy() { zfs list -H -o name "$1" > /dev/null 2>&1 && zfs destroy -R "$1" || :; }
absent()  { ! zfs list -H -o name "$1" > /dev/null 2>&1; }
# The node numbers of a dataset's snapshots, in increasing order.
snapshots_of() {
    zfs list -H -t snapshot -o name "$1" | sed 's/.*@diffmonger-\([0-9]*\)-.*/\1/' \
        | sort -n | tr '\n' ' '
}
path_of() { "$D" util/fenwick-path node="$1" | sort -n | tr '\n' ' '; }
digest()  { find "$1" -type f -exec md5sum {} + | sed "s|  $1/|  |" | sort; }
nodes()   { "$D" list-nodes R="$1" show=all | tr '\n' ' '; }
as_nobody() { setpriv --reuid=65534 --regid=65534 --clear-groups "$@"; }
# unlockable <directory> <command…>: runs the command with flock failing,
# with ENOLCK, on whatever is under the directory, as on storage that
# cannot be locked.
unlockable() {
    local under="$1"; shift
    LD_PRELOAD="$repositories/nolocks.so" NOLOCKS_UNDER="$under" "$@"
}
# hold_lock <repository>: starts a send of the repository to a command that
# touches held, once the lock is taken, and then sleeps, holding the lock
# meanwhile; in a session of its own, so that it and its child can be
# killed together (release_lock).
hold_lock() {
    rm -f "$repositories/held"
    setsid "$D" send R="$1" cmd=sh =-c ="touch '$repositories/held'; exec sleep 60" \
        > /dev/null 2>&1 &
    holder=$!
    for ((i = 0; i != 100; i++)); do [[ -e "$repositories/held" ]] && break; sleep 0.1; done
    [[ -e "$repositories/held" ]] || die "the send holding the lock did not start"
}
release_lock() {
    kill -KILL -- "-$holder"
    wait "$holder" 2> /dev/null || :
}

# works <label> <command…>: the command exits 0; out and err hold what it
# wrote.
works() {
    local label="$1"; shift
    printf ': %s\n' "$*" >&2
    local rc=0
    "$@" > "$repositories/out" 2> "$repositories/err" || rc=$?
    (( rc == 0 )) || die "$label: exited $rc: $( cat "$repositories/err" )"
}

# fails <label> <message> <command…>: the command exits 1, saying message
# and mentioning both values of nolock.
fails() {
    local label="$1" message="$2"; shift 2
    printf ': %s\n' "$*" >&2
    local rc=0
    "$@" > /dev/null 2> "$repositories/err" < /dev/null || rc=$?
    err="$( cat "$repositories/err" )"
    (( rc == 1 )) || die "$label: exited $rc, not 1: $err"
    [[ "$err" == *"$message"* ]] || die "$label: does not say \"$message\": $err"
    [[ "$err" == *"nolock=true"* ]] || die "$label: does not mention nolock=true: $err"
    [[ "$err" == *"nolock=even-when-writing"* ]] \
        || die "$label: does not mention nolock=even-when-writing: $err"
}

# --------------------------
# The source, encrypted, and its mirror.
# --------------------------
# No directory is changed: every file is named under $repositories ($out
# holds what the last command run by works wrote).
out="$repositories/out"
printf pw > "$repositories/pw"
P="file://$repositories/pw"
mkdir "$repositories/rw" "$repositories/ro"
cat > "$repositories/nolocks.c" <<'EOF'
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
   (a physical path), as on storage that cannot be locked; elsewhere it is
   the real one, so that commands started on other repositories lock them. */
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
cc -shared -fPIC -o "$repositories/nolocks.so" "$repositories/nolocks.c" -ldl
"$D" create-repository-key name=k opslimit=1 memlimit=8K keyslot-copy="$repositories/keyslot" \
    new-passphrase-fd="$P" \
    | "$D" init R="$R" > /dev/null
destroy "$dataset"
zfs create -u "$dataset"
for ((i = 0; i != 6; i++)); do "$D" snapshot R="$R" dataset="$dataset" > /dev/null; done
expected="$( nodes "$R" )"
[[ "$expected" = "0 2 3 4 5 " ]] || die "setup: the source holds $expected"
"$D" init-mirror R="$M" min-duration-between-snapshots=1s
"$D" send R="$R" cmd="$D" =receive =R="$M" 2> /dev/null
[[ "$( nodes "$M" )" = "$expected" ]] || die "setup: the mirror holds $( nodes "$M" )"
fingerprint="$( "$D" list-keyslots R="$R" nullsep=true | tr '\0' '\n' | sed -n 2p )"
dataset_before="$( snapshots_of "$dataset" )"

if $root; then
    mount --bind "$repositories/rw" "$repositories/ro"
    mount -o remount,bind,ro "$repositories/ro"
    cp -a "$R" "$C"
    chmod -R a+rX,go-w "$readable"
else
    cp -a "$repositories/rw/." "$repositories/ro"
    chmod -R a-w "$repositories/ro"
fi
! touch "$RO/x" 2> /dev/null || die "setup: ro/ is not read-only"

source_before="$( digest "$R" )"
mirror_before="$( digest "$M" )"

# --------------------------
# 1. A repository the user cannot write to: the lock is taken.
# --------------------------
if $root; then
    hold_lock "$R"
    printf ': diffmonger list-nodes R=%s (waits)\n' "$RO" >&2
    rc=0
    timeout 2 "$D" list-nodes R="$RO" > /dev/null 2>&1 || rc=$?
    (( rc == 124 )) \
        || die "1: list-nodes through ro/ did not wait for the lock held through rw/ (exited $rc)"
    release_lock
fi
works "1: list-nodes" "$D" list-nodes R="$RO" show=all
[[ "$( tr '\n' ' ' < "$out" )" = "$expected" ]] || die "1: list-nodes: $( cat "$out" )"
destroy "$target"
works "1: restore" "$D" restore R="$RO" dataset="$target" passphrase-fd="$P"
[[ "$( snapshots_of "$target" )" = "$( path_of 5 )" ]] \
    || die "1: restore: the dataset holds $( snapshots_of "$target" ), not node 5's path"
destroy "$target"
if $root; then
    works "1: list-nodes as nobody" as_nobody "$D" list-nodes R="$C" show=all
    [[ "$( tr '\n' ' ' < "$out" )" = "$expected" ]] \
        || die "1: list-nodes as nobody: $( cat "$out" )"
fi

# --------------------------
# 2. Storage that cannot be locked; nolock=true: every command that never
#    changes the repository.
# --------------------------
ro="$repositories/ro"
fails "2: list-nodes" "No locks available" unlockable "$ro" "$D" list-nodes R="$RO"
fails "2: restore" "No locks available" \
      unlockable "$ro" "$D" restore R="$RO" dataset="$target" passphrase-fd="$P"
absent "$target" || die "2: restore created a dataset"

works "2: list-nodes" unlockable "$ro" "$D" list-nodes R="$RO" nolock=true show=all
[[ "$( tr '\n' ' ' < "$out" )" = "$expected" ]] || die "2: list-nodes: $( cat "$out" )"
works "2: show-init, with the lock" "$D" show-init R="$R"
mv "$out" "$repositories/show-init"
works "2: show-init" unlockable "$ro" "$D" show-init R="$RO" nolock=true
[[ "$( sed "s|$RO|$R|g" "$out" )" = "$( cat "$repositories/show-init" )" ]] \
    || die "2: show-init: $( cat "$out" ), not $( cat "$repositories/show-init" )"
works "2: list-keyslots" unlockable "$ro" "$D" list-keyslots R="$RO" nolock=true
grep -q "$fingerprint" "$out" || die "2: list-keyslots does not list $fingerprint: $( cat "$out" )"
works "2: dump-keyslot" unlockable "$ro" "$D" dump-keyslot R="$RO" nolock=true fingerprint="$fingerprint"
cmp -s "$out" "$repositories/keyslot" || die "2: dump-keyslot did not write the slot"
works "2: verify-keyslot" unlockable "$ro" "$D" verify-keyslot R="$RO" nolock=true passphrase-fd="$P"
works "2: dump-backend-versions" \
      unlockable "$ro" "$D" dump-backend-versions R="$RO" nolock=true passphrase-fd="$P"
[[ "$( grep -c '^=== Node ' "$out" )" = "$( wc -w <<< "$expected" )" ]] \
    || die "2: dump-backend-versions: $( cat "$out" )"
works "2: verify" unlockable "$ro" "$D" verify R="$RO" nolock=true

destroy "$target"
works "2: restore" unlockable "$ro" "$D" restore R="$RO" nolock=true dataset="$target" passphrase-fd="$P"
[[ "$( snapshots_of "$target" )" = "$( path_of 5 )" ]] \
    || die "2: restore: the dataset holds $( snapshots_of "$target" ), not node 5's path"

destroy "$target"
"$D" init R="$repositories/exported" encryption=false > /dev/null
works "2: export-repository" unlockable "$ro" "$D" export-repository R="$RO" nolock=true passphrase-fd="$P" \
      cmd="$D" =snapshot-import =R="$repositories/exported" =dataset="$target"
[[ "$( nodes "$repositories/exported" )" = "$expected" ]] \
    || die "2: export-repository: the new repository holds $( nodes "$repositories/exported" )"
destroy "$target"

"$D" init-mirror R="$repositories/mirror2" min-duration-between-snapshots=1s
works "2: send" unlockable "$ro" "$D" send R="$RO" nolock=true cmd="$D" =receive =R="$repositories/mirror2"
[[ "$( nodes "$repositories/mirror2" )" = "$expected" ]] \
    || die "2: send: the new mirror holds $( nodes "$repositories/mirror2" )"

works "2: show-mirror-config" unlockable "$ro" "$D" show-mirror-config R="$MRO" nolock=true
[[ "$( cat "$out" )" = *"init-mirror"*"min-duration-between-snapshots=1s"* ]] \
    || die "2: show-mirror-config: $( cat "$out" )"

if $root; then
    works "2: list-nodes as nobody" \
          unlockable "$readable" as_nobody "$D" list-nodes R="$C" nolock=true show=all
    [[ "$( tr '\n' ' ' < "$out" )" = "$expected" ]] \
        || die "2: list-nodes as nobody: $( cat "$out" )"
    works "2: show-init as nobody" \
          unlockable "$readable" as_nobody "$D" show-init R="$C" nolock=true
fi

# --------------------------
# 3. nolock=true: every other command is refused.
# --------------------------
readers="dump-backend-versions, dump-keyslot, export-repository, list-keyslots, list-nodes, restore, send, show-init, show-mirror-config, verify, verify-keyslot"
writers="discard, import-keyslot, receive, retire-keyslot, set-mirror-config, snapshot, snapshot-import, trust-all-and-prune"
# The commands: the first word of each entry of the page's COMMANDS
# section, as groff renders it, indented seven columns (design.md §4.14,
# {concept:roff-pages}).
commands="$( "$D" help | awk '/^[^ ]/ { s = /^COMMANDS$/; next }
                              s && /^       [^ ]/ { print $1 }' )"
for listed in ${readers//,/} ${writers//,/}; do
    grep -qx -- "$listed" <<< "$commands" || die "3: help does not list $listed"
done
for command in $commands; do
    [[ ", $readers, " != *", $command, "* ]] || continue
    repository="$R"
    case "$command" in
        init|init-mirror) repository="$repositories/absent" ;;
    esac
    printf ': diffmonger %s R=%s nolock=true\n' "$command" "$repository" >&2
    rc=0
    "$D" "$command" R="$repository" nolock=true < /dev/null > /dev/null 2> "$repositories/err" \
        || rc=$?
    err="$( cat "$repositories/err" )"
    (( rc == 1 )) || die "3: $command: exited $rc, not 1: $err"
    if [[ ", $writers, " = *", $command, "* ]]; then
        grep -qF -- "nolock=true is only for the commands that never change the repository, and $command may change it: that takes nolock=even-when-writing. Nothing was changed." <<< "$err" \
            || die "3: $command: $err"
    else
        # init and init-mirror have R, and no nolock; the rest neither.
        grep -qE -- 'Unrecognised parameter: "(R|nolock)"' <<< "$err" || die "3: $command: $err"
    fi
    [[ ! -e "$repositories/absent" ]] || die "3: $command created the repository"
done
[[ "$( digest "$R" )" = "$source_before" ]] || die "3: the source changed"
[[ "$( snapshots_of "$dataset" )" = "$dataset_before" ]] || die "3: the dataset changed"

# --------------------------
# 4. nolock takes only true and even-when-writing.
# --------------------------
for value in false ""; do
    printf ': diffmonger list-nodes R=%s nolock=%s\n' "$R" "$value" >&2
    rc=0
    "$D" list-nodes R="$R" nolock="$value" > "$repositories/out" 2> "$repositories/err" || rc=$?
    (( rc == 1 )) || die "4: nolock=$value: exited $rc, not 1"
    grep -qF "nolock must be true or even-when-writing, not \"$value\"" "$repositories/err" \
        || die "4: nolock=$value: not refused: $( head -1 "$repositories/err" )"
    [[ ! -s "$repositories/out" ]] || die "4: nolock=$value: list-nodes ran"
done

[[ "$( digest "$R" )" = "$source_before" ]] || die "4: the source changed"

# --------------------------
# 5. nolock=even-when-writing.
# --------------------------
warning() {
    printf "%s: warning: running without the repository's lock (nolock=even-when-writing); nothing else may use the repository meanwhile, or it can be destroyed" "$1"
}

hold_lock "$R"
printf ': diffmonger list-nodes R=%s (waits)\n' "$R" >&2
rc=0
timeout 2 "$D" list-nodes R="$R" > /dev/null 2>&1 || rc=$?
(( rc == 124 )) || die "5: list-nodes did not wait for the lock held by send (exited $rc)"
works "5: list-nodes with nolock=true, the lock held" \
      timeout 5 "$D" list-nodes R="$R" nolock=true show=all
[[ "$( tr '\n' ' ' < "$out" )" = "$expected" ]] || die "5: list-nodes: $( cat "$out" )"
works "5: snapshot, the lock held" \
      timeout 10 "$D" snapshot R="$R" nolock=even-when-writing dataset="$dataset"
[[ "$( head -1 "$repositories/err" )" = "$( warning snapshot )" ]] \
    || die "5: snapshot: does not say so: $( cat "$repositories/err" )"
release_lock
after6="$( "$D" util/alive-after node=6 | sort -n | tr '\n' ' ' )"
[[ "$( nodes "$R" )" = "$after6" ]] || die "5: snapshot: the source holds $( nodes "$R" )"
[[ "$( snapshots_of "$dataset" )" = "$after6" ]] \
    || die "5: snapshot: the dataset holds $( snapshots_of "$dataset" )"

[[ "$( digest "$M" )" = "$mirror_before" ]] || die "the mirror changed"

release_ro
destroy "$target"
zfs destroy -R "$dataset"
rm -rf "$repositories"
echo PASS
exit 0
}
