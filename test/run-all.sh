#!/usr/bin/env bash
{

# Runs every test: the unit tests, the regression tests
# (test/regression-tests/), the integration test
# (test/integration-test/test.sh) and, on real ZFS only, the checks of
# ZFS's own behaviour (test/real-zfs/zfs-behaviour.sh), and says which
# failed.
#
#   DIFFMONGER_CMD=./build/diffmonger-zfs DIFFMONGER_DATASET=pool1/tmp \
#       test/run-all.sh [--fake]
#
# It takes the environment the tests take, and passes it to them
# unchanged, running each in the current directory, as when it is run by
# hand (the tests create their repositories there, and remove them when
# they pass). DIFFMONGER_CMD is the diffmonger to test; the unit tests are
# looked for beside it, where CMake builds them (design/reproducing.md §1),
# and one missing fails. DIFFMONGER_DATASET is a ZFS dataset kept for tests:
# the tests create, and destroy with zfs destroy -R, datasets named
# diffmonger-temporary-* beneath it, and nothing else. zfs is the first on
# PATH, which may hold a wrapper (a tracer, say). SNAPSHOT_COUNT and
# NITERATIONS are test.sh's (default here 24 and 2: two iterations, since
# what is set up once and torn down per iteration fails only in the
# second). NODE_TEST_N is the nodes node-test checks (default 2^20;
# design/reproducing.md §1 for exhaustive runs).
#
# With --fake, zfs is the fake (test/fake-zfs/fake-zfs.cpp), which CMake
# builds beside DIFFMONGER_CMD as fake-zfs/zfs, put ahead of PATH, each
# test with a state of its own, and the dataset need not exist (tank/t will
# do); a pass against it is not proof of behaviour on real ZFS.
#
# Each test's output goes to a log, in a directory made under TMPDIR and
# named at the end. Exits 0 if every test passed, 1 otherwise.

set -o pipefail

warn() { printf "%s\n" "$*" >&2; }
die()  { warn "$@"; exit 1; }
usage() { die "Usage: DIFFMONGER_CMD=path DIFFMONGER_DATASET=dataset $0 [--fake]"; }

fake=false
[[ "$1" = --fake ]] && { fake=true; shift; }
[[ $# -eq 0 && -n "$DIFFMONGER_CMD" && -n "$DIFFMONGER_DATASET" ]] || usage
[[ -x "$DIFFMONGER_CMD" && ! -d "$DIFFMONGER_CMD" ]] || die "Not executable: $DIFFMONGER_CMD"
export DIFFMONGER_CMD DIFFMONGER_DATASET
export SNAPSHOT_COUNT="${SNAPSHOT_COUNT:-24}" NITERATIONS="${NITERATIONS:-2}"
export USER="${USER:-$( id -un )}"
build="$( dirname "$DIFFMONGER_CMD" )"
tests="$( dirname "${BASH_SOURCE[0]}" )"

if $fake; then
    [[ -x "$build/fake-zfs/zfs" ]] || die "No fake zfs at $build/fake-zfs/zfs (CMake builds it)"
    export PATH="$( cd "$build/fake-zfs" && pwd ):$PATH"
else
    command -v zfs > /dev/null || die "No zfs on PATH (--fake runs against the fake)"
fi

logs="$( mktemp -d "${TMPDIR:-/tmp}/diffmonger-tests.XXXXXXXX" )" || die "mktemp failed"
failed=()

# run <name> <command…>: runs the command, with its own fake state if
# --fake, its output in <name>.log.
run() {
    local name="$1"; shift
    printf '%-28s ' "$name"
    if ( if $fake; then export FAKEZFS="$logs/$name.fakezfs"; mkdir "$FAKEZFS" || exit; fi
         "$@" ) > "$logs/$name.log" 2>&1; then
        echo PASS
    else
        echo "FAIL (exit $?; $logs/$name.log)"
        failed+=( "$name" )
    fi
}

for t in serialisation formats keys discovery encryption; do
    run "$t-test" "$build/$t-test"   # fails, as not found, if not built
done
run external-command-test "$build/external-command-test" "$tests/dummy-ssh"
run node-test "$build/node-test" "${NODE_TEST_N:-1048576}"

for t in "$tests"/regression-tests/*.sh; do
    run "$( basename "$t" )" bash "$t"
done

run test.sh bash "$tests/integration-test/test.sh"
$fake || run zfs-behaviour.sh bash "$tests/real-zfs/zfs-behaviour.sh"

echo "Logs: $logs"
if [[ ${#failed[@]} -eq 0 ]]; then
    echo "All passed$( $fake && echo ' (against the fake zfs)' )."
else
    echo "Failed: ${failed[*]}"
    exit 1
fi
}
