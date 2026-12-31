#!/usr/bin/env bash
{

# Regression test: the zfs driver's zfs-cmd, the command run in place of zfs
# (design.md §3.1, §4.12).
#
# Every diffmonger run here (but section 5's) has, ahead on PATH, a zfs that
# records that it was run and fails; zfs-cmd is a wrapper, given its log file as
# its own argument, which records the lock it inherited (every directory
# among its descriptors, the lock being a descriptor of the repository
# directory, design.md §4.1) and its arguments,
# then runs the real zfs by its full path. So a zfs run other than through
# zfs-cmd is seen, and zfs-cmd's elements are shown to be passed in order.
#
# 1. zfs-cmd is not a parameter of init: given there, init refuses it and
#    creates nothing, so it is never kept in initargs. init runs no zfs
#    (checked after both inits, here and in section 4).
# 2. 24 snapshots with zfs-cmd: every zfs ran through it, holding the
#    repository's lock (design.md §4.1), among them zfs snapshot, get, send
#    and destroy; the repository and the dataset hold alive-after(23).
# 3. restore into a new dataset with zfs-cmd: zfs list and receive through it,
#    holding the lock; the new dataset holds 23's Fenwick path.
# 4. export-repository, with zfs-cmd given to snapshot-import (in export's cmd):
#    every zfs of the import ran through it, holding the new repository's
#    lock; the new repository holds the source's nodes.
# 5. Without zfs-cmd, the zfs on PATH is run: snapshot fails on the failing one.
# 6. An empty zfs-cmd (zfs-cmd:) is refused, naming it, and changes nothing.
#
# Shown to fail against a scratch build
# with zfs_get_guid() running "zfs" rather than zfs-cmd: section 2 ("2: zfs
# was run from PATH"); and with DIFFMONGER_CMD a script running zfs list
# before diffmonger init: section 1 ("1: init: zfs was run from PATH").

set -eo pipefail

warn() { printf "%s\n" "$*" >&2; }
die()  { warn "$@"; exit 1; }

[[ -n "$DIFFMONGER_CMD" && -x "$DIFFMONGER_CMD" && -n "$DIFFMONGER_DATASET" ]] \
    || die "DIFFMONGER_CMD=path DIFFMONGER_DATASET=dataset $0"

D="$DIFFMONGER_CMD"
dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset"
target="$DIFFMONGER_DATASET/diffmonger-temporary-restored"
exported="$DIFFMONGER_DATASET/diffmonger-temporary-exported"
scratch="$( mktemp -d "$USER-diffmonger.XXXXXXXXXXXX" )"
# Physical (-P): the lock is compared with the path /proc/<pid>/fd shows,
# in which symlinks are resolved.
scratch="$( cd "$scratch" && pwd -P )"
R="$scratch/source"
R2="$scratch/exported"
log="$scratch/log"
bypassed="$scratch/bypassed"
zfs="$( command -v zfs )" || die "no zfs on PATH"

mkdir "$scratch/bin"
cat > "$scratch/bin/zfs" <<EOF
#!/usr/bin/env bash
printf '%s\n' "\$*" >> '$bypassed'
echo "zfs-cmd.sh: zfs run from PATH: \$*" >&2
exit 1
EOF
cat > "$scratch/wrap" <<'EOF'
#!/usr/bin/env bash
log="$1"; shift
lock=
for fd in /proc/$$/fd/*; do
    target="$( readlink "$fd" )" || continue
    [[ -d "$target" ]] && lock="${lock:+$lock,}$target"
done
printf '%s %s\n' "${lock:-none}" "$*" >> "$log"
exec "$@"
EOF
chmod +x "$scratch/bin/zfs" "$scratch/wrap"
zfs_cmd=( zfs-cmd="$scratch/wrap" ="$log" ="$zfs" )

diffmonger() {
    printf ': diffmonger %s\n' "$*" >&2
    PATH="$scratch/bin:$PATH" "$D" "$@" || die "cmd failed: diffmonger $*"
}
destroy() { zfs list -H -o name "$1" > /dev/null 2>&1 && zfs destroy -R "$1" || :; }
snapshots_of() {
    zfs list -H -t snapshot -o name "$1" | sed -nE 's/.*@diffmonger-([0-9]+)-.*/\1/p' \
        | sort -n | tr '\n' ' '
}
alive()   { "$D" util/alive-after node="$1" | sort -n | tr '\n' ' '; }
path_of() { "$D" util/fenwick-path node="$1" | sort -n | tr '\n' ' '; }
nodes()   { ls "$1/snapshots" | sort -n | tr '\n' ' '; }
fingerprint() { ( cd "$R" && find . \( -type d -printf '%p/\n' -o -printf '%p %s\n' \) | sort ); }

# no_zfs <label>: no zfs has run, from PATH or through zfs-cmd.
no_zfs() {
    [[ ! -e "$bypassed" ]] || die "$1: zfs was run from PATH: $( cat "$bypassed" )"
    [[ ! -s "$log" ]] || die "$1: zfs was run through zfs-cmd: $( cat "$log" )"
}

# through <label> <lock> <verb…>: since the log was last emptied, zfs ran
# at least once, never from PATH, always holding <lock>, and ran each verb.
through() {
    local label="$1" lock="$2"; shift 2
    [[ ! -e "$bypassed" ]] || die "$label: zfs was run from PATH: $( cat "$bypassed" )"
    [[ -s "$log" ]] || die "$label: zfs-cmd was never run"
    local other; other="$( grep -v "^$lock " "$log" | head -n1 )" || :
    [[ -z "$other" ]] || die "$label: zfs ran without $lock: $other"
    local verb
    for verb in "$@"; do
        grep -q "^$lock $zfs $verb " "$log" || die "$label: no zfs $verb through zfs-cmd"
    done
    : > "$log"
}

destroy "$dataset"; destroy "$target"; destroy "$exported"
zfs create -u "$dataset"

# 1. Not a parameter of init.
! PATH="$scratch/bin:$PATH" "$D" init R="$R" encryption=false "${zfs_cmd[@]}" \
    2> "$scratch/err" || die "1: init accepted zfs-cmd"
grep -q 'Unrecognised parameter: "zfs-cmd"' "$scratch/err" \
    || die "1: init refused, but not zfs-cmd: $( cat "$scratch/err" )"
[[ ! -e "$R" ]] || die "1: init created the repository"
diffmonger init R="$R" encryption=false
no_zfs "1: init"

# 2. snapshot.
for (( i = 0; i != 24; i++ )); do diffmonger snapshot R="$R" dataset="$dataset" "${zfs_cmd[@]}"; done
through 2 "$R" snapshot get send destroy
[[ "$( nodes "$R" )" = "$( alive 23 )" ]] || die "2: nodes $( nodes "$R" ), not $( alive 23 )"
[[ "$( snapshots_of "$dataset" )" = "$( alive 23 )" ]] \
    || die "2: the dataset holds $( snapshots_of "$dataset" ), not $( alive 23 )"

# 3. restore.
diffmonger restore R="$R" dataset="$target" "${zfs_cmd[@]}"
through 3 "$R" list receive
[[ "$( snapshots_of "$target" )" = "$( path_of 23 )" ]] \
    || die "3: the new dataset holds $( snapshots_of "$target" ), not $( path_of 23 )"

# 4. export-repository; snapshot-import's own zfs-cmd, inside export's.
diffmonger init R="$R2" encryption=false
no_zfs "4: init"
diffmonger export-repository R="$R" \
    cmd="$D" =snapshot-import =R="$R2" =dataset="$exported" \
        =zfs-cmd="$scratch/wrap" =="$log" =="$zfs"
through 4 "$R2" list receive
[[ "$( nodes "$R2" )" = "$( alive 23 )" ]] || die "4: imported $( nodes "$R2" ), not $( alive 23 )"

# 5. Without zfs-cmd, zfs is the one on PATH.
before="$( fingerprint )"
! PATH="$scratch/bin:$PATH" "$D" snapshot R="$R" dataset="$dataset" 2> /dev/null \
    || die "5: snapshot without zfs-cmd worked with a failing zfs on PATH"
[[ -s "$bypassed" ]] || die "5: snapshot without zfs-cmd did not run the zfs on PATH"
rm "$bypassed"
[[ "$before" = "$( fingerprint )" ]] || die "5: the failed snapshot changed the repository"

# 6. An empty zfs-cmd.
! PATH="$scratch/bin:$PATH" "$D" snapshot R="$R" dataset="$dataset" zfs-cmd: 2> "$scratch/err" \
    || die "6: snapshot accepted an empty zfs-cmd"
grep -q "empty command" "$scratch/err" \
    || die "6: refused, but not as empty: $( cat "$scratch/err" )"
no_zfs 6
[[ "$before" = "$( fingerprint )" ]] || die "6: the refusal changed the repository"

rm -rf "$scratch"
destroy "$dataset"; destroy "$target"; destroy "$exported"
echo PASS
}
