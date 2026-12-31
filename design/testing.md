# diffmonger: how it is tested

What the tests are for, what each kind checks, how faults are injected, and
what no test reaches. How to build and run them is in
[reproducing.md](reproducing.md).

## Principles

- **Prove first; test generally.** Correctness is shown by reasoning (the
  proofs, the invariants), and the code states what it relies on in
  assertions: `assert()`, and `always_assert()` (`src/assert.hpp`) where it
  must hold in release builds too. The tests drive the code through many
  states, at random where that helps, so that the assertions can fire. A
  test earns its place by checking a property of the design under varied
  conditions, a behaviour that depends on something outside diffmonger (ZFS,
  the filesystem), or a bug that was found; not argument syntax, the wording
  of messages, or what the code plainly does.
- **Test against the definition or a property, never a copy.** Comparing a
  function with a second implementation of the same algorithm proves
  nothing.
- **Show that a test can fail.** Each check is run once on a deliberately
  broken copy of the code, and the test's header says which breakage it was
  shown to catch. Long exhaustive runs are recorded there too, so that they
  are not repeated.
- **An assertion never changes the complexity of the code that makes it.** A
  property that would take longer to check belongs in a test.

## 1. The kinds of test

`test/run-all.sh` runs them all, against real ZFS or, with `--fake`,
against the fake (§2), and says which failed.

- **Unit tests** (`test/*.cpp`, built by CMake beside diffmonger): pure
  code, no ZFS and no repository. `node.cpp`, the tree (every check of the
  tree goes there); `discovery.cpp`, discovery and quarantine, with an
  injected clock; `formats.cpp`, `serialisation.cpp`, `keys.cpp` and
  `encryption.cpp`, the formats and the cryptography, against their
  definitions. Each header says what it checks. One runs programs, since
  what it checks depends on them: `external-command.cpp`, that a command
  run through `ssh` gets exactly its words (design.md §4.15), through a
  dummy `ssh` (`test/dummy-ssh/ssh`, never installed: no network, the far
  side's login shell being `sh`) and this machine's `sh`. The regression
  test `ssh-args.sh` runs diffmonger through the same dummy.
- **Regression tests** (`test/regression-tests/*.sh`): diffmonger run as
  a user runs it, one script per concern, each header listing its checks
  and recording when it was shown to fail. The acceptance scenarios
  (acceptance-scenarios.md) are mapped to them by the header of
  `scenarios.sh`.
- **The integration test** (`test/integration-test/test.sh`): an
  encrypted source and a mirror fed by it through many snapshots, checked
  against the tree and restored from both, over several iterations.
- **ZFS's own behaviour** (`test/real-zfs/zfs-behaviour.sh`): what the
  design relies on of `zfs` itself, and what the fake does not model;
  real ZFS only.

Every test but the last runs on real ZFS as on the fake, as an ordinary
user with `zfs allow`.

## 2. The fake zfs

`test/fake-zfs/fake-zfs.cpp`, built by CMake as `build/fake-zfs/zfs`
(never installed), about 2 ms a call. It models what diffmonger and the
tests use: which datasets exist, the ordered snapshots of each with their
GUIDs, send and receive (full and incremental, `-F`), `rollback`, `get` of
a snapshot's GUID, and the forms of `list` diffmonger uses; its header has
the details. Its state and a log of every call are in `$FAKEZFS`. A stream
is one header line, tens of bytes, unless `FAKEZFS_STREAM_MEAN` adds random
bytes: the tests write no large streams, to spare the disk they run on. A
pass against the fake is not proof of behaviour on real ZFS.

## 3. Faults

Three ways, each usable on real ZFS as on the fake:

- **At a `zfs` command**: `test/fault-cmd`, given as the zfs driver's
  `zfs-cmd`, kills diffmonger or fails the next `zfs <verb>` named in
  `FAULT_FILE`. The way to make the backend fail (`snapshot.sh`,
  `file-modes.sh`, `export-import.sh`).
- **At every change diffmonger makes** (the sweeps, §4): a library,
  `test/interrupt.c`, preloaded into one run.
- **Particular calls**: small preloaded libraries a test compiles itself,
  `nolocks.so` (`flock` failing with `ENOLCK`: `nolock.sh`, `scenarios.sh`)
  and `noise.so` (`scenarios.sh`).

## 4. The sweeps

Each command that changes a repository or a dataset is interrupted at
every change it makes, in turn, and what it leaves is checked: `sweep-snapshot.sh`
(`init`, `snapshot`), `sweep-mirror.sh` (`init-mirror`, `receive`,
`trust-all-and-prune`, `set-mirror-config`), `sweep-export.sh`
(`export-repository` and its `snapshot-import`s), `sweep-keys.sh`
(`create-repository-key keyslot-copy=`, `import-keyslot`, `retire-keyslot`),
`sweep-discard.sh` (`discard`), `sweep-restore.sh` (`restore`, which changes no repository: its points
are its `zfs` commands). About eighteen hundred points, kills and
`EIO`s counted together, in about three minutes against the fake. `streaming-failures.sh` uses the same library
for failures partway through a stream to or from a `zfs` child.

**The library.** `test/interrupt.c`, compiled by the test with `cc` and
loaded with `LD_PRELOAD` into the one process under test, wraps the C
library's functions that change files. Nothing in diffmonger or its build
changes: without `LD_PRELOAD` the binary tested is the one shipped. A
change is a call, on a path or a descriptor under `INTERRUPT_UNDER`, that
creates (`open` with `O_CREAT`, `mkdir`, `link`, …), writes (`write`,
`pwrite`, `writev`, `truncate`; not to descriptors 0 to 2, the command's
output), makes durable (`fsync`, `fdatasync`), renames or removes; and any
`fork`, the start of a child, so that the states between two `zfs`
commands are reached too. Counting creations and writes reaches empty and
half-written files. Each change is a line of a report, `<k> <call>
<path>`. At the k-th (`INTERRUPT_AT`) the process is killed with SIGKILL
before the call, or, with `INTERRUPT_ERRNO`, the call fails doing nothing.
`INTERRUPT_READS` fails a read instead. The library removes itself from
the environment, so that children run without it; processes run one after
another with one report count together (the imports of an export). Its
header has the rest.

**The sweep.** `sweep` (`test/interrupt.sh`) makes the starting state, runs
the command counting its n changes, then for k = 1 … n puts the starting
state back, runs the command stopped at the k-th, checks that it made the
counting run's first k − 1 changes (a command whose changes differ between
runs is found, not swept wrongly; the order in which a directory removed
whole is emptied is not compared, since ZFS lists it differently from run
to run), and runs the test's check: typically that `verify` passes on what
was left, that the next run or the documented recovery succeeds, and that
the result is what an uninterrupted run gives. For a command that may
change an existing repository, it also checks that the command's first
changes are the `fsync`s that make durable what a killed run renamed
(design.md §4.4). A hang fails. The starting
state is put back by copying; for a command that changes a dataset, on
real ZFS, it is made again instead, since no copy puts back a destroyed
snapshot.

**What the sweeps cannot see:**

- calls that do not go through the dynamic linker: a raw `syscall`, or one
  the C library makes inside itself (so `remove` is wrapped itself). A
  function the code starts to use outside the wrapped list goes
  uncounted, without warning: nothing checks the list against the code but a
  run under `strace`, by hand;
- a statically linked diffmonger (the sweep then fails, saying so);
- power loss, which can lose writes not yet made durable (design.md §4.4):
  the interruption audit reads it (§5);
- double interruptions, the recovery run interrupted too: two of
  `snapshot`'s states are made by an interruption and then swept; others
  are not in the suite, since they need pairs of points, and the
  interruption audit reads them (§5).

## 5. What no test reaches

- **Power loss**, and the backend's side of an interruption (a `zfs
  receive` killed midway, a `zfs` outliving diffmonger): the interruption
  audit (`design/audits/interruption-safety/`) reads each, at the points
  the sweeps count.
- **Behaviour of real ZFS beyond the fake's model**, except what
  `zfs-behaviour.sh` checks: only running the suite on real ZFS does.
- **Platforms other than Linux and glibc.**
