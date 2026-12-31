# Interruption audit: `restore`

The code: `restore()`, `choose_node()` and `stream_node()` in
`src/Controller.cpp`; `exists()`, `restoreInitial()`, `restoreDiff()` and
`rollback()` in `src/drivers/zfs/ZfsDriver.cpp`. The design: design.md
§8.4, §4.3 ("A restore that ended part-way"),
`{concept:durable-backend}`.

`restore` changes no file of the repository: it reads the breadcrumb,
the listing and the `id`s of the target's Fenwick path, and streams their
`blob`s, decrypted if need be, to `zfs receive`. (`restore()` takes the
repository non-const, but calls nothing that writes; `stream_node()`
takes it const.) What it changes is the target dataset, through the
backend alone. So the audit is of the dataset.

## 1. The points

`test/regression-tests/sweep-restore.sh` counts each `zfs` command
`restore` starts. For each node of the path, in increasing order: a
lookup of its snapshot by name and GUID (`zfs get`, and `zfs list` when
the snapshot is absent, §4.11); if present, the node is skipped; if
absent, the parent's snapshot is checked and the node received, the first
in full, every later one incrementally with `-F`, which rolls the dataset
back to the parent and discards every snapshot after it. If nothing was
received, a `zfs rollback -r` to the target ends the run. Restoring 23
into no dataset makes 20 such commands; 21 onto a dataset at 23, 7; 22
onto it, 6.

## 2. Kills and power loss

The sweep kills `restore` before each `zfs` command, and makes the start
of each fail with `EIO`, from those three starting states. After each
point the repository is unchanged, `restore` run again succeeds, and the
dataset holds exactly the target's Fenwick path.

Why every point is covered by those: each `zfs` command that changes the
dataset (a receive, the rollback) is atomic in the pool, and durable when
it returns (`{concept:durable-backend}`). So at any instant, after a kill
or a power loss, the dataset is as some prefix of the run's commands left
it, which is a state the sweep reaches by killing before the next one:

- **A kill while a receive runs** (the stream passes through `restore`,
  which decrypts it): the receive, holding the repository's lock, reads to
  the end of its pipe, which `restore`'s death has closed early, and the
  stream is cut off. ZFS then creates nothing, and a `-F` receive discards
  nothing: it receives into a temporary clone, and destroys the later
  snapshots only when the receive ends (OpenZFS `dmu_recv_end`). The
  dataset is as before that receive. (A kill after the whole
  stream was written lets the receive finish: as a kill after it.)
- **A power loss** during a receive or a rollback leaves it undone or
  done, as the pool's transaction groups fall.

What every such state has in common is what makes rerunning work: the
dataset holds the snapshots of some nodes of the path, each with its
stored GUID, and every receive made since the run began left the dataset
at the node it received. The rerun skips each node whose snapshot is
present and receives the rest, each from its parent, which is then
present; if it receives nothing, the whole path is there and it rolls
back to the target. Either way it ends with the dataset at the target,
holding its Fenwick path.

A rerun interrupted in turn leaves a state of the same kind, so double
interruptions need nothing more.

**The user's receive arguments.** With `-s` among them, a cut-off receive
leaves a resumable partial state in the dataset, and ZFS then refuses the
next receive into it until the user aborts that state (`zfs receive -A`).
What those arguments do is the user's business (design.md §4.12), so
this is theirs too.

## 3. Error paths

Swept: the start of each `zfs` command failing. Reasoned: every `id` on the
path, and the secret if the repository is encrypted, are read and checked
before anything reaches the backend (§8.4), so those failures change
nothing; a receive that fails (a `blob` incomplete in a replica, say)
leaves the dataset as before it, and the run fails, to be rerun with an
older node; a rollback that would destroy a clone fails, destroying
nothing (§8.4).

## 4. Findings

No change to the repository at any point, and no state of the dataset
that a rerun does not take to the target.
