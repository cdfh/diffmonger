# Sourced by the sweep tests (test/regression-tests/sweep-*.sh): builds the
# library test/interrupt.c and, with it, kills a command, or makes a call
# fail, at each change it makes in turn
# (design/testing.md §4). Expects die() from the test.
#
# interrupt_build <directory>
#     Compiles the library into the directory with cc, and sets
#     INTERRUPT_LIBRARY to it and INTERRUPT_REPORT to a report beside it.
#     The test exports INTERRUPT_UNDER, the directories whose changes
#     count, separated by ':' (the library's header).
#
# interrupted <command…>
#     Runs the command with the library preloaded, under a timeout
#     (INTERRUPT_TIMEOUT seconds, default 60), exiting 124 if it hangs. The
#     command swept is given in this form, or, where the process to
#     interrupt is a child, with the library put in its cmd=
#     (cmd=env =LD_PRELOAD="$INTERRUPT_LIBRARY" =…), the parent under
#     timeout.
#
# sweep [--backend] [--opens <repository>] <setup> <check> <command…>
#     Runs setup (a function making the starting state) and the command,
#     counting its changes: n of them (those of every process run with the
#     library, one after another). Then, for k = 1 … n: the starting
#     state again, the command with INTERRUPT_AT=k, and check, a function
#     that dies naming $interrupt_point if what the interrupted run left is
#     wrong. The command must not hang, must have made the counting run's
#     first k − 1 changes (its changes must not differ from run to run),
#     and must be stopped at the k-th. With INTERRUPT_ERRNO set (EIO,
#     ENOSPC, …) the k-th change fails with that errno instead of the
#     process being killed. check sees:
#       interrupt_k       k
#       interrupt_point   "k=<k> of <n>: <call> <path>", for messages
#       interrupt_status  the command's exit status (137 when killed)
#
#     The starting state is made once, and put back for each k by copying
#     the directories under test (and, on the fake zfs, its state), kept
#     beside the library: they must not hold the library's directory. With
#     --backend, saying that the command changes the backend (a dataset),
#     setup is run again for each k instead on real ZFS, where no copy
#     puts a destroyed snapshot back. With --opens, saying that the command
#     may change an existing repository (named as the report shows it), its
#     first four changes must be the fsyncs that make durable what a killed
#     run may have renamed (design.md §4.4), before it builds on it.
#
# interrupt_only_fsyncs_left
#     For a check: dies unless all that the run had left to do, from the point
#     on, was to fsync directories. What a command that may write finds must
#     need no more to be durable (design.md §4.4, §4.9): that is all that such
#     a command does before it builds on it. (INTERRUPT_UNDER one directory.)
#
# interrupt_precedes <a> <b>
#     For a check: dies unless the command, in the counting run, made a
#     change matching a and one matching b, the first of a's before the
#     first of b's. Each is an extended regular expression for a change as
#     reported, "<call> <path>", from its start.
#
# Paths in the report are shown relative to the directories under test,
# and UUIDs, with or without hyphens (the random part of a key
# slot copy's partial name), as UUID, so that runs compare. Runs are compared without
# the names unlinkat removes: a directory removed whole is emptied in the
# order the filesystem lists it, which on ZFS changes from run to run.

interrupt_build() {
    command -v cc > /dev/null || die "interrupt.sh: needs a C compiler (cc)"
    INTERRUPT_LIBRARY="$1/interrupt.so"
    INTERRUPT_REPORT="$1/interrupt-report"
    cc -O2 -Wall -Wextra -shared -fPIC -o "$INTERRUPT_LIBRARY" \
        "$( dirname "${BASH_SOURCE[0]}" )/interrupt.c" -ldl \
        || die "interrupt.sh: cannot build the library"
    export INTERRUPT_REPORT
}

interrupted() {
    timeout -k 5 "${INTERRUPT_TIMEOUT:-60}" env LD_PRELOAD="$INTERRUPT_LIBRARY" "$@"
}

# The changes in a report as compared between runs: as shown, with the
# last component of what unlinkat removes left out.
interrupt_compared() {
    interrupt_changes "$1" | sed 's|^\([0-9]* unlinkat .*/\)[^/]*$|\1*|'
}

# The changes in a report, one a line, numbered, paths shown as above.
interrupt_changes() {
    local d edits=()
    local IFS=:
    for d in $INTERRUPT_UNDER; do
        edits+=( -e "s|$( realpath "$d" )/||g" -e "s|$( realpath "$d" )\$|.|" )
    done
    unset IFS
    grep -E '^[0-9]+ ' "$1" | sed "${edits[@]}" \
        -e 's/[0-9a-f]\{8\}-\?[0-9a-f]\{4\}-\?[0-9a-f]\{4\}-\?[0-9a-f]\{4\}-\?[0-9a-f]\{12\}/UUID/g'
}

# The starting state saved, and put back.
interrupt_save() {
    local d i=0 saved="$( dirname "$INTERRUPT_LIBRARY" )/saved"
    rm -rf "$saved"; mkdir "$saved"
    local IFS=:
    for d in $INTERRUPT_UNDER; do
        [[ ! -e "$d" ]] || cp -a "$d" "$saved/$(( i ))"
        (( ++i ))
    done
    [[ -z "$FAKEZFS" ]] || cp -a "$FAKEZFS" "$saved/fakezfs"
}
interrupt_restore() {
    local d i=0 saved="$( dirname "$INTERRUPT_LIBRARY" )/saved"
    local IFS=:
    for d in $INTERRUPT_UNDER; do
        rm -rf "$d"
        [[ ! -e "$saved/$i" ]] || cp -a "$saved/$i" "$d"
        (( ++i ))
    done
    [[ -z "$FAKEZFS" ]] || { rm -rf "$FAKEZFS"; cp -a "$saved/fakezfs" "$FAKEZFS"; }
}

interrupt_only_fsyncs_left() {
    local call path
    while read -r _ call path; do
        [[ "$call" = fsync && -d "$INTERRUPT_UNDER/$path" ]] \
            || die "$interrupt_point: accepted, with more left than to fsync directories:" \
                   "$call $path"
    done < <( tail -n "+$interrupt_k" <<< "$counted" )
}

interrupt_precedes() {
    local a b
    a="$( awk -v re="^[0-9]+ $1" '$0 ~ re { print NR; exit }' <<< "$counted" )"
    b="$( awk -v re="^[0-9]+ $2" '$0 ~ re { print NR; exit }' <<< "$counted" )"
    [[ -n "$a" && -n "$b" ]] && (( a < b )) \
        || die "$interrupt_point: no '$1' before the first '$2' (changes ${a:-none} and ${b:-none})"
}

sweep() {
    local replay=false opens=
    [[ "$1" = --backend ]] && { [[ -n "$FAKEZFS" ]] || replay=true; shift; }
    [[ "$1" = --opens ]] && { opens="$2"; shift 2; }
    local setup="$1" check="$2"; shift 2
    local counted compared n

    "$setup"
    $replay || interrupt_save
    rm -f "$INTERRUPT_REPORT"
    ( unset INTERRUPT_ERRNO; "$@" ) || die "sweep: the command failed uninterrupted: $*"
    n="$( sed -n 's/^end //p' "$INTERRUPT_REPORT" 2> /dev/null | tail -n1 )"
    [[ -n "$n" ]] || die "sweep: no report: the library was not loaded into the command: $*"
    (( n > 0 )) || die "sweep: the command made no change under $INTERRUPT_UNDER: $*"
    counted="$( interrupt_changes "$INTERRUPT_REPORT" )"
    compared="$( interrupt_compared "$INTERRUPT_REPORT" )"
    [[ -z "$opens" || "$( head -n 4 <<< "$counted" | cut -d ' ' -f 2- | sort )" \
       = "$( printf 'fsync %s\n' "$opens"{,/breadcrumb,/keys,/snapshots} \
              | sed 's|\./||' | sort )" ]] \
        || die "sweep: the command did not begin by syncing $opens:" "$( head -n 4 <<< "$counted" )"

    for (( interrupt_k = 1; interrupt_k <= n; interrupt_k++ )); do
        interrupt_point="k=$interrupt_k of $n: $( sed -n "${interrupt_k}s/^[0-9]* //p" <<< "$counted" )"
        printf ': %s\n' "$interrupt_point${INTERRUPT_ERRNO:+ ($INTERRUPT_ERRNO)}" >&2
        if $replay; then "$setup"; else interrupt_restore; fi
        rm -f "$INTERRUPT_REPORT"
        interrupt_status=0
        INTERRUPT_AT=$interrupt_k "$@" || interrupt_status=$?
        (( interrupt_status != 124 )) || die "$interrupt_point: the command hung"
        [[ "$( interrupt_compared "$INTERRUPT_REPORT" | head -n "$interrupt_k" )" \
           = "$( head -n "$interrupt_k" <<< "$compared" )" ]] \
            || die "$interrupt_point: the command's changes differ from the counting run's:" \
                   "$( interrupt_changes "$INTERRUPT_REPORT" | head -n "$interrupt_k" )"
        grep -qx "fired $interrupt_k" "$INTERRUPT_REPORT" \
            || die "$interrupt_point: the command was not stopped there"
        "$check"
    done
}
