# diffmonger: building and testing

How to build diffmonger, run its tests, with or without ZFS, and stop a
command at a chosen point. What the tests check, and what they do not, is in
[testing.md](testing.md).

## 1. Building

diffmonger needs g++ 13 or later (C++23), CMake, and groff to render the
help pages (`groff-base` on Debian and Fedora suffices; running diffmonger
does not need it). libsodium is built from the copy in
`externals/libsodium`, release 1.0.22, unmodified.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j2
```

This makes, in `build/`:

- `diffmonger-zfs`, diffmonger for ZFS (one `diffmonger-<driver>` for each
  backend driver, design.md §4.14);
- the unit tests, `node-test`, `serialisation-test`, `formats-test`,
  `keys-test`, `discovery-test`, `encryption-test` and
  `external-command-test`;
- `disk-usage-analysis`, a simulation of what a repository's nodes take;
- `fake-zfs/zfs`, the fake `zfs` for the tests, never installed;
- `pages/zfs/man1/*.1`, the man pages, and `pages/zfs/pages.cpp`, their text
  as groff rendered it, which is compiled into the program.

If `externals/libsodium` is replaced by another release, remove
`build/libsodium-prefix`, or an existing build directory goes on using the
old one.

The website, which the GitHub workflow `.github/workflows/site.yml`
publishes, is the documentation (`README.md` and `docs/`, through
pandoc) and every man page (through mandoc), as HTML, and
`design/proofs/Proofs.tex` (through pdflatex), as a PDF. The target the
workflow builds makes it offline, and makes again only what changed
(`cmake/site.cmake` says more; it needs pandoc, mandoc and pdflatex, and is
absent without them):

```bash
cmake --build build --target site        # build/site/index.html; every link is relative
cmake --build build --target site-serve  # builds it, then serves it at http://localhost:8000
cmake --build build --target site-watch  # rebuilds it at every change (needs entr)
```

For a quick variant (a scratch copy with a small change, or sanitizers),
compile directly against the libsodium and the pages that the CMake build
produced (a variant that changes a page needs the CMake build):

```bash
SODIUM=build/libsodium-prefix
g++ -std=c++23 -g -O1 -DDIFFMONGER_BACKEND_IS_ZFS -Isrc -Ilibs/util/include \
    -Ilibs/util/include/diffmonger/util -I$SODIUM/include \
    $(ls src/*.cpp | grep -v pages-generator) src/drivers/zfs/*.cpp \
    build/pages/zfs/pages.cpp libs/util/src/*.cpp $SODIUM/lib/libsodium.a -o dm-variant
# add: -fsanitize=address,undefined -fno-omit-frame-pointer
#      and run with ASAN_OPTIONS=detect_leaks=0
```

The test of the tree, `test/node.cpp`, needs only the headers, so it can be
built on its own:

```bash
g++ -std=c++23 -O2 -Isrc test/node.cpp -o node-test
./node-test 268435456           # 2^28 nodes, about 5 minutes
# with -O1 -fsanitize=address,undefined -fno-omit-frame-pointer:
# 2^24 in about 3 minutes (ASAN_OPTIONS=detect_leaks=0)
```

Its header lists the exhaustive runs that have been made.

## 2. Running every test

```bash
# On real ZFS, beneath a dataset kept for tests:
DIFFMONGER_CMD=./build/diffmonger-zfs DIFFMONGER_DATASET=pool1/tmp test/run-all.sh
# Without ZFS, against the fake:
DIFFMONGER_CMD=./build/diffmonger-zfs DIFFMONGER_DATASET=tank/t test/run-all.sh --fake
```

This runs the unit tests (`node-test` for 2^20 nodes; for longer runs, §1),
every regression test, the integration test and, on real ZFS, the checks of
ZFS's own behaviour. It prints PASS or FAIL for each, keeps each test's
output in a log, names the directory of logs, and exits 1 if any failed.
Against the fake it takes about five minutes. The header of
`test/run-all.sh` says the rest.

**What the tests touch.** They create, and destroy with `zfs destroy -R`,
datasets named `diffmonger-temporary-*` beneath the dataset given, and touch
nothing else in the pool. They make their repositories in the current
directory, and remove them when they pass.

**What they need.** `cc`, `b2sum`, `python3` and `perl`. `key-commands.sh`
and `keyslots.sh` check what happens at a terminal only where `script(1)` is
installed. `nolock.sh` runs as any user; as root it also checks a user who
cannot write (`setpriv` to `nobody`, who must be able to reach
`${TMPDIR:-/tmp}`), and needs the current directory to allow a bind mount.

**The fake is not ZFS.** A pass against it is not proof of behaviour on real
ZFS. It creates a dataset when it is first snapshotted, for one thing; and a
directory's size differs between filesystems (on ZFS it counts the entries),
so a test compares only files' sizes.

**One test alone** is given the same two variables. Against the fake it also
needs the fake ahead on `PATH` and a new `FAKEZFS` (§3): the fake reports a
dataset with no snapshot as absent, so a test cannot clear one left by the
test before it.

```bash
export PATH="$PWD/build/fake-zfs:$PATH" FAKEZFS="$(mktemp -d)"
DIFFMONGER_CMD=$PWD/build/diffmonger-zfs DIFFMONGER_DATASET=tank/t \
    test/regression-tests/snapshot.sh
DIFFMONGER_CMD=$PWD/build/diffmonger-zfs DIFFMONGER_DATASET=tank/t \
    SNAPSHOT_COUNT=24 NITERATIONS=2 test/integration-test/test.sh
```

The integration test is run for at least two iterations: what is set up once
and torn down in each fails only in the second.

## 3. Running diffmonger without ZFS

```bash
export PATH="$PWD/build/fake-zfs:$PATH"
export FAKEZFS="$(mktemp -d)"         # the fake's state and log

D=$PWD/build/diffmonger-zfs
W=$(mktemp -d)                        # init creates each repository in it
$D init R=$W/a encryption=false
$D snapshot R=$W/a dataset=tank/a
$D list-nodes R=$W/a
$D util/alive-after node=23           # the nodes that should exist after node 23
```

A dataset comes into existence in the fake when it is created, snapshotted
or received into, and the parent of any dataset is taken to exist. The
datasets and snapshots it holds are in `$FAKEZFS/state`, one a line, and
every call is in `$FAKEZFS/log` (`grep -c destroy "$FAKEZFS/log"` counts the
snapshots destroyed). A stream is one line naming its snapshot, unless
`FAKEZFS_STREAM_MEAN=<bytes>` adds random bytes, that many on average. The
header of `test/fake-zfs/fake-zfs.cpp` has the rest.

After 24 snapshots of a new repository, `list-nodes show=trusted` prints
`0 8 12 16 18 20 21 22 23`, one a line: the nodes that
`util/alive-after node=23` prints, from 23 down.

An encrypted repository, without a terminal:

```bash
printf secret > $W/passphrase
$D create-repository-key name=test opslimit=1 memlimit=8K \
    new-passphrase-fd=file://$W/passphrase | $D init R=$W/encrypted
$D snapshot R=$W/encrypted dataset=tank/a
$D restore R=$W/encrypted dataset=tank/b passphrase-fd=file://$W/passphrase
```

(`opslimit=1 memlimit=8K` make key derivation fast, for tests only. They are
stored in the slot, so `restore` is not given them.)

An export into a new repository:

```bash
$D init R=$W/new encryption=false
$D export-repository R=$W/a cmd=$D =snapshot-import =R=$W/new =dataset=tank/new
```

## 4. Stopping a command at a chosen point

**At a `zfs` command.** `test/fault-cmd`, given as the driver's `zfs-cmd`, kills
diffmonger at a chosen `zfs` command, or makes that command fail, on real
ZFS as on the fake; its header explains it:

```bash
export FAULT_FILE=$W/fault
echo send:kill > $FAULT_FILE     # or snapshot:fail, receive:kill, ...
$D snapshot R=$W/a dataset=tank/a zfs-cmd=test/fault-cmd =zfs
```

**At its k-th change to a repository.** `test/interrupt.c` is a library
preloaded into the run; its header says what counts as a change:

```bash
cc -shared -fPIC -o $W/interrupt.so test/interrupt.c -ldl
export INTERRUPT_UNDER=$W/a INTERRUPT_REPORT=$W/report
LD_PRELOAD=$W/interrupt.so $D snapshot R=$W/a dataset=tank/a    # counts: the report lists each change
rm $W/report
LD_PRELOAD=$W/interrupt.so INTERRUPT_AT=9 $D snapshot R=$W/a dataset=tank/a    # killed at the 9th
# with INTERRUPT_ERRNO=EIO, the 9th call fails instead
```

The sweeps (`test/regression-tests/sweep-*.sh`) do this at every change that
each command makes (testing.md §4).

**With a file edited by hand.** Every file but `diffmonger-version` and
`blob` ends in a checksum (design.md §3), which `test/file-checksum`
recomputes, so that a command reads the edited file instead of refusing it
as damaged. For example, to set the breadcrumb's `untrusted_begin`, its
first 8 bytes, little-endian:

```bash
set_untrusted_begin() {   # repository, value
    { perl -e 'print pack("Q<", $ARGV[0])' "$2"; tail -c +9 "$1/breadcrumb/cur"; } > "$1/breadcrumb/x"
    mv "$1/breadcrumb/x" "$1/breadcrumb/cur"
    test/file-checksum reseal "$1/breadcrumb/cur"
}
```
