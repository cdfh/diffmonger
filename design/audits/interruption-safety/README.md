# The interruption audit

For every command, what a repository (and, where the command touches one,
a dataset) holds if the process is killed, or power is lost, at each change
the command makes, checked against every invariant of
[repository-invariants.md](../../repository-invariants.md), and what the
next run makes of it. It checks the code as written against design.md,
where the sweeps (design/testing.md §4) check behaviour and design.md states
intent.

## The files

| File | Commands |
|---|---|
| [snapshot.md](snapshot.md) | `snapshot` |
| [receive.md](receive.md) | `receive`, and the pruning routine (design.md §6) |
| [trust-all-and-prune.md](trust-all-and-prune.md) | `trust-all-and-prune` |
| [discard.md](discard.md) | `discard` |
| [init.md](init.md) | `init` |
| [init-mirror.md](init-mirror.md) | `init-mirror` |
| [set-mirror-config.md](set-mirror-config.md) | `set-mirror-config` |
| [snapshot-import.md](snapshot-import.md) | `snapshot-import`, and an export as a whole |
| [export-repository.md](export-repository.md) | `export-repository` |
| [restore.md](restore.md) | `restore` |
| [key-commands.md](key-commands.md) | `import-keyslot`, `retire-keyslot`, `create-repository-key`, `create-keyslot`, `create-retirement-token` |
| [reading-commands.md](reading-commands.md) | `list-nodes`, `dump-backend-versions`, `show-init`, `show-mirror-config`, `verify`, `verify-keyslot`, `list-keyslots`, `dump-keyslot`, `send`, `util/` |

## How

- One file per command, or per group of commands sharing their writes;
  each names the code it covers. It describes the code it is kept with: a
  change to the order or the durability of a command's writes, or to what it
  reads before writing, rechecks the sections it touches.
- **The points** are those the command's sweep counts
  (`test/regression-tests/sweep-*.sh`, `test/interrupt.c`): every
  creation, write, fsync, rename and removal under the repository, and
  every child started, in order, so that the list is mechanical rather
  than read off the code. Each is tied to the step of design.md it
  belongs to.
- **A kill** at each point: the state left and the next run's handling
  are what the sweep checks; the audit cites them, and says why every
  invariant holds in each state, rather than deriving each again.
- **A power loss** at each point, which the sweeps cannot reach: which
  earlier changes may be undone, not yet made durable by an `fsync`
  (design.md §4.4), whether every invariant holds in each state that
  leaves, and what the next run does with it. It rests on what design.md
  §4.10 asks of the filesystem and of the backend
  (`{concept:durable-backend}`).
- **Beyond the sweeps:** the backend's side (a `zfs` command outliving
  diffmonger, a receive cut off), double interruptions where a recovery
  path differs from the first run's, and the error paths no test reaches.
- **A finding** is fixed, in the code where it departs from design.md and
  otherwise in the design, before the file is closed: what "Findings" lists
  is what is left. A gap in a sweep is closed by extending it.
