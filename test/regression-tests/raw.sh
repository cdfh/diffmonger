#!/usr/bin/env bash
{

# Regression test: the ZFS driver's raw, a parameter of init kept in
# initargs, which makes every zfs send raw (-w) (design.md §4.13).
#
# The sends are seen through the driver's zfs-cmd (design.md §4.12): a wrapper,
# given its log file as its own argument, that records its arguments and
# runs zfs. So the test runs on real ZFS as on the fake (which does not
# model raw streams: on it, only the arguments are checked).
#
# 1. raw=true: show-init shows it; over 8 snapshots, every send has -w, the
#    full one and the incremental ones; the newest node restores.
# 2. The default: no send has -w; the newest node restores.
# 3. An export sends each node afresh under the new repository's raw
#    (design.md §8.5 step 4): from the raw repository into a non-raw one
#    without -w, from the non-raw into a raw one with it; the newest node
#    restores from each.
#
# Shown to fail against a build without raw: section 1 ("1: a send without
# -w").

set -eo pipefail

warn() { printf "%s\n" "$*" >&2; }
die()  { warn "$@"; exit 1; }

[[ -n "$DIFFMONGER_CMD" && -x "$DIFFMONGER_CMD" && -n "$DIFFMONGER_DATASET" ]] \
    || die "DIFFMONGER_CMD=path DIFFMONGER_DATASET=dataset $0"

D="$DIFFMONGER_CMD"
raw_dataset="$DIFFMONGER_DATASET/diffmonger-temporary-dataset"
plain_dataset="$DIFFMONGER_DATASET/diffmonger-temporary-plain"
target="$DIFFMONGER_DATASET/diffmonger-temporary-restored"
to_plain="$DIFFMONGER_DATASET/diffmonger-temporary-exported"
to_raw="$DIFFMONGER_DATASET/diffmonger-temporary-exported-raw"
scratch="$( mktemp -d "$USER-diffmonger.XXXXXXXXXXXX" )"
scratch="$( cd "$scratch" && pwd )"
log="$scratch/log"

cat > "$scratch/wrap" <<'EOF'
#!/usr/bin/env bash
log="$1"; shift
printf '%s\n' "$*" >> "$log"
exec "$@"
EOF
chmod +x "$scratch/wrap"
zfs_cmd=( zfs-cmd="$scratch/wrap" ="$log" =zfs )

diffmonger() {
    printf ': diffmonger %s\n' "$*" >&2
    "$D" "$@" || die "cmd failed: diffmonger $*"
}
destroy() { zfs list -H -o name "$1" > /dev/null 2>&1 && zfs destroy -R "$1" || :; }
snapshots_of() {
    zfs list -H -t snapshot -o name "$1" | sed -nE 's/.*@diffmonger-([0-9]+)-.*/\1/p' \
        | sort -n | tr '\n' ' '
}
path_of() { "$D" util/fenwick-path node="$1" | sort -n | tr '\n' ' '; }

# sends <label> <raw: true|false>: since the log was last emptied, zfs sent
# at least one full and one incremental stream, every one with -w if raw,
# none if not.
sends() {
    local label="$1" raw="$2" sent
    sent="$( grep '^zfs send ' "$log" )" || die "$label: no send"
    grep -q -- ' -i ' <<< "$sent" || die "$label: no incremental send"
    grep -qv -- ' -i ' <<< "$sent" || die "$label: no full send"
    if [[ "$raw" = true ]]; then
        ! grep -v '^zfs send -w ' <<< "$sent" || die "$label: a send without -w"
    else
        ! grep -- ' -w' <<< "$sent" || die "$label: a send with -w"
    fi
    : > "$log"
}
# restores <label> <repository>: its node 7 restores into a new dataset.
restores() {
    destroy "$target"
    diffmonger restore R="$2" dataset="$target" "${zfs_cmd[@]}" > /dev/null
    [[ "$( snapshots_of "$target" )" = "$( path_of 7 )" ]] \
        || die "$1: restored $( snapshots_of "$target" ), not $( path_of 7 )"
    : > "$log"
}
# export_into <label> <from> <to> <dataset>: export everything into <to>.
export_into() {
    diffmonger export-repository R="$2" \
        cmd="$D" =snapshot-import =R="$3" =dataset="$4" \
            =zfs-cmd="$scratch/wrap" =="$log" ==zfs > /dev/null
}

for d in "$raw_dataset" "$plain_dataset" "$target" "$to_plain" "$to_raw"; do destroy "$d"; done
zfs create -u "$raw_dataset"
zfs create -u "$plain_dataset"

# 1. raw=true.
diffmonger init R="$scratch/raw" encryption=false raw=true
"$D" show-init R="$scratch/raw" | grep -q 'raw=true' || die "1: show-init does not show raw=true"
for (( i = 0; i != 8; i++ )); do
    diffmonger snapshot R="$scratch/raw" dataset="$raw_dataset" "${zfs_cmd[@]}"
done
sends 1 true
restores 1 "$scratch/raw"

# 2. The default.
diffmonger init R="$scratch/plain" encryption=false
for (( i = 0; i != 8; i++ )); do
    diffmonger snapshot R="$scratch/plain" dataset="$plain_dataset" "${zfs_cmd[@]}"
done
sends 2 false
restores 2 "$scratch/plain"

# 3. Exports.
diffmonger init R="$scratch/to-plain" encryption=false
export_into 3 "$scratch/raw" "$scratch/to-plain" "$to_plain"
sends "3: raw into non-raw" false
restores "3: raw into non-raw" "$scratch/to-plain"
diffmonger init R="$scratch/to-raw" encryption=false raw=true
export_into 3 "$scratch/plain" "$scratch/to-raw" "$to_raw"
sends "3: non-raw into raw" true
restores "3: non-raw into raw" "$scratch/to-raw"

rm -rf "$scratch"
for d in "$raw_dataset" "$plain_dataset" "$target" "$to_plain" "$to_raw"; do destroy "$d"; done
echo PASS
}
