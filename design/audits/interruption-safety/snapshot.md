# Interruption audit: `snapshot`

The code: `snapshot()`, `take_snapshot()`, `finish_node()`,
`finish_node_saying()`, `store_snapshot()`, `check_can_carry_on()` and
`backend_version()` in `src/Controller.cpp`; `emptyTemporarySnapshot()`, `commit()`,
`deleteNode()`, `writeBreadcrumb()` and `syncDirectories()` in
`src/RepositoryStructure.cpp`; `renameDurably()`,
`writeNewFileDurably()`, `createFileDurably()` and `fsyncDirectory()` in `src/sysutil-extra.cpp`; `snapshot()`, `lookup()`,
`remove_snapshot()`, `initial()`, `diff()` and `version()` in
`src/drivers/zfs/ZfsDriver.cpp`. The design: design.md §8.1, §4.2–§4.4,
§3.4; the invariants: repository-invariants.md §1 and §2.

How the audit is done is in [README.md](README.md) ("How").

---

## 1. The points

Every change `snapshot` makes, in order, as `test/interrupt.c` counts it
(design/testing.md §4): a run on nodes 0 to 7, unencrypted, taking node 8 and
pruning `prune(8) = {5, 2}`. Each fork is shown with the `zfs` command it
starts (from the fake's log).

| k | Change | Step (§8.1) |
|---|---|---|
| 1–4 | `fsync snapshots`, `breadcrumb`, `keys`, the repository | 1: what a killed run renamed, made durable (§4.4) |
| 5 | fork: `zfs get guid @…-7` | 1: the newest node's snapshot checked (S6) |
| 6 | fork: `zfs --version` | 1: the backend's version asked, before anything is changed |
| 7 | fork: `zfs get guid @…-0` | 4: the Fenwick parent's snapshot checked |
| 8 | `mkdir temporary-snapshot` | 5: the scratch emptied (here, already absent) |
| 9 | `open temporary-snapshot/blob` (`O_EXCL`) | 5 |
| 10 | fork: `zfs snapshot @…-8` | 6 |
| 11 | fork: `zfs get guid @…-8` | 6: the GUID of the snapshot just made |
| 12, 13 | fork: `zfs get guid @…-8`, `@…-0` | 7: both ends checked before the send |
| 14 | fork: `zfs send -i @…-0 @…-8` | 7 |
| 15 | `write temporary-snapshot/blob` | 7: the stream, through diffmonger |
| 16 | `fsync temporary-snapshot/blob` | 7 |
| 17–19 | `open`, `write`, `fsync temporary-snapshot/id` | 7 |
| 20 | `fsync temporary-snapshot` | 7: the node's entries |
| 21 | `rename temporary-snapshot → snapshots/8` | 8: **commit point** |
| 22, 23 | `fsync snapshots`, `fsync` the repository | 8 |
| 24, 25 | fork: `zfs get guid @…-5`, `zfs destroy @…-5` | 9, finishing 8: node 5's snapshot |
| 26 | `rename snapshots/5 → pending-deletion` | 9: node 5 leaves |
| 27, 28 | `fsync` the repository, `fsync snapshots` | 9 |
| 29–31 | `unlinkat pending-deletion/blob`, `…/id`, `remove pending-deletion` | 9 |
| 32–39 | as 24–31, for node 2 | 9 |
| 40 | `remove breadcrumb/tmp` | 9: the breadcrumb (§3.4) |
| 41–43 | `open`, `write`, `fsync breadcrumb/tmp` | 9 |
| 44 | `rename breadcrumb/tmp → breadcrumb/cur` | 9 |
| 45 | `fsync breadcrumb` | 9 |

The other runs differ only as follows:

- **Node 0** (no breadcrumb): no newest node, so no point 5; no step 4 (no parent), so no
  point 7; a
  full send (`zfs snapshot`, two `zfs get`, `zfs send`); no deletions
  (`prune(0)` is empty); the first breadcrumb. 26 points.
- **Encrypted:** `blob` is written twice (the stream's header, then its
  body), one more point within step 7, of the same kind as point 15.
- **Catching up** (step 2): after points 1–6, points 24–45 for node
  `L + 1`, skipping each member of `prune(L + 1)` already absent from
  `snapshots/`. A member whose
  backend snapshot is already gone costs two read-only forks (`zfs get`
  fails, `zfs list` says it is absent: `lookup()`), then its deletion.
- **Adopting** (step 6 finds the derived name taken): points 1–7, then the
  scratch an earlier run left removed (`unlinkat`, `remove`), then points
  8–45 for the adopted node, then points 7–23 and 40–45 for the next one
  (step 10), which prunes nothing here (`prune(9)` is empty).
- **A deletion after a partial one:** `deleteNode()` first removes what
  `pending-deletion/` holds (`unlinkat`, `remove`), then renames.

Four regions follow, used below: **A**, points 1–20, before the commit;
**B**, 21–23, the commit; **C**, 24–39, the deletions; **D**, 40–45, the
breadcrumb.

---

## 2. A kill at each point

`test/regression-tests/sweep-snapshot.sh` kills `snapshot` at every point,
from four starting states: a new repository (node 0); nodes 0 to 7 (the
table above); and the last with a first run killed just before, or just
after, its commit of node 8 (§4 below). The first two are also swept with
each change failing with `EIO`. After each point it checks that `verify`
passes on what was left (every invariant of §1 that holds of the
repository's state alone); that the next `snapshot` succeeds, so that its
step 1 found S1 and S3 holding, and S6 for the newest node, as its
step 4 did for the next one's parent; and that the result is what an uninterrupted run gives: the newest node is `t` or
`t + 1`, the nodes are exactly `alive-after(newest)`, the backend holds
exactly the nodes' snapshots (no orphan, S7), and the breadcrumb names
the newest node.

What each region leaves, and why every invariant holds (L is 7):

- **A.** The repository is unchanged but for the scratch, which is never
  read; after point 10 the dataset holds the snapshot of node 8, S7's one
  exception, for node `newest + 1`. S4 holds: nothing has been deleted
  since catching up. The next run chooses node 8 again and empties the
  scratch unread (§4.3); if the snapshot was taken, it finds the derived
  name taken, adopts it (step 6), and then takes node 9 (step 10).
- **B.** Before the rename, as A; after it, node 8 is present and
  complete (R8), with its Fenwick path (8, 0: R7), above a breadcrumb that
  still names 7 (S1: the newest node is `L + 1`; S3: the nodes are
  `alive-after(7)` and node 8). The next run finishes node 8 at step 2.
- **C.** Each member of `prune(8)` goes through three states in turn:
  present with its snapshot; present without it (after the destroy, before
  the rename); absent. Its snapshot is destroyed before its directory
  leaves, so no point leaves an orphan (S7). By property 1, `prune(8)`
  holds nothing on the Fenwick path of 8 or of 7, so S5, S6 and R5 hold at
  every point, and R7 for every node that remains. `pending-deletion/` may
  hold part of a node, never read. The next run's step 2 skips the members
  already absent, and for one present without its snapshot finds it gone
  (`SnapshotDoesNotExist`) and deletes only the directory (§8.1,
  "Finishing a node").
- **D.** The breadcrumb is the old one (7) or the new one (8), whole
  (R2); `breadcrumb/tmp` may be left, never read (§3.4). With the old one,
  the next run's step 2 finds nothing to delete and writes the new one. The
  breadcrumb's head is present at every point (R5, S2): 7 before the
  rename, 8 after.

**The tag** (`{concept:breadcrumb-tag}`). The snapshot taken at point 10 is
named under the tag of breadcrumb 7, and only point 44 replaces that
breadcrumb. So at every point from 10 to 44 what is pending, the snapshot in A
and node 8 in B, C and D, has the name that the next run derives: it adopts
the one, and finishes the other. Once point 44 is done, nothing is pending. A
run that dies in the write itself leaves the old breadcrumb with its old tag, and
the tag it drew was never in place, so no snapshot carries it.

No point leaves leftovers, a node above `L + 1`, a lone node `L + 1` under
another tag, or a breadcrumb that names an absent node, so the next run's
step 1 never refuses what a kill left.

---

## 3. A power loss at each point

A power loss can also undo any change not yet made durable (design.md
§4.4). Every `fsync` §4.4 asks of `snapshot` is in the table:

| §4.4 asks | Where |
|---|---|
| Whatever an earlier run renamed, before anything is built on it | 1–4 before 5 |
| A node's files before its commit rename | 16 (`blob`), 19 (`id`), 20 (their entries) before 21 |
| The commit rename before a breadcrumb that names the node | 22, 23 before 40 |
| Each rename to `pending-deletion/` before its files go, and so before the next node's rename | 27, 28 before 29 and 34 |
| The deletions before the breadcrumb that follows them | 35, 36 (the last rename) before 40 |
| The breadcrumb's file before its rename, then the rename | 43 before 44; 45 |

`blob` is synced through the descriptor it was written through (a
duplicate of the scratch's, sharing its open file description), while it
is open; `BlobWriter` keeps no buffer, so every byte has been written
when `commit()` syncs it.

So, region by region, what a power loss can undo, and the state it leaves:

- **A:** any part of the scratch, which the next run empties unread. The
  state is one a kill in A leaves.
- **B, before 22 and 23 have both returned:** the rename may be undone.
  The scratch then holds a whole node, and the dataset node 8's snapshot:
  the state of a kill at 21, which the next run handles by adopting.
- **C:** a rename to `pending-deletion/` not yet synced may be undone
  (the state of a kill just before that rename: node present without its
  snapshot); the removal of `pending-deletion/`'s contents, never synced,
  may be undone in part or whole, leaving in it part or all of a node.
  Nothing reads it; the next deletion removes it first (§4.2), and
  `verify` does not look at it (§8.15). Every rename before is durable,
  since each was synced before the next began.
- **D, before 45:** the old breadcrumb with its tag (and node 8 present, made
  under it: the state of a kill in D) or the new one. `breadcrumb/tmp` may
  survive, part-written if before 43; it is never read.
- **After 45** nothing is undone: the run's last change is durable before
  it exits 0.

**What an earlier run left.** A run killed between a rename and the `fsync`
of its directory leaves one rename, no more, that a power loss can still undo:
a commit, a breadcrumb's, or one to `pending-deletion/`. Points 1–4 make it
durable before the first change that rests on it. A power loss before they
have returned undoes it or not, either of which is a state that the killed
run could have left by itself, since this run has changed nothing.

Every state a power loss leaves is one a kill leaves, apart from what the
scratch holds, which nothing reads. This rests on what design.md §4.10 asks
of the filesystem: a rename is atomic across a power loss, so a node is
never in both `temporary-snapshot/` and `snapshots/`, nor in neither; and
`fsync` is honoured, directories included, and reports its errors.

**Errors from `fsync`.** A file whose `fsync` fails (`blob`, `id`,
`breadcrumb/tmp`) is abandoned: the command fails, and the next run
writes a new file through a new descriptor. Nothing ever syncs again a
file whose `fsync` failed, which on Linux could report success for data
already lost. A failed `fsync` of a directory also ends the command; the
next run may act on what the cache shows. That is safe because each of
the filesystems §4.10 names stops writing once it fails to write metadata
back (ext4 aborts its journal, XFS shuts down, Btrfs turns read-only, ZFS
suspends the pool), which is part of what "reports its errors" asks.

**The backend's durability.** The ordering between the dataset and the
repository relies on `zfs snapshot` and `zfs destroy` being durable when
they return: point 10's snapshot before the commit that records it, and
point 25's destroy before the rename at 26. Both are ZFS sync tasks, which
wait for their transaction group to reach the disk before returning
(OpenZFS `dsl_sync_task()`), on whichever pool, whether or not the
repository is on it: this is `{concept:durable-backend}` (design.md
§4.10). Without it, a power loss could leave, after a durable commit,
a node whose snapshot was lost (S6 broken: the next `snapshot` fails at
step 4, visibly, and the node still restores from its `blob`); or, after a
durable rename, a snapshot whose destroy was lost (S7 broken: an orphan
under a name never used again, costing space, never data).

---

## 4. Beyond the sweeps

### 4.1 The backend's side

`snapshot` runs `zfs get`, `zfs list`, `zfs --version`, `zfs snapshot`,
`zfs send` and `zfs destroy`, and no `zfs receive`. A sweep kills at one of
diffmonger's own calls: while `zfs send` streams (point 15, a write of
`blob`), or before or after the other children, never while one of them
runs.

- **A child outliving diffmonger.** It holds the repository's lock (§4.1),
  so the next run waits for it to end. `zfs get`, `zfs list` and
  `zfs --version` change nothing. `zfs snapshot` and `zfs destroy` are each atomic in the pool:
  once it has ended, the state is that of a kill just before its fork or
  just after its point (10 or 11; 25 or 26), both swept. `zfs send` writes
  only to the pipe, never to `blob` (§8.1, "The stream passes through
  diffmonger"); with no reader left, its next write fails with `SIGPIPE`,
  which a child has at its default (§4.1), and it ends, leaving nothing.
- **A child failing after acting**, as through `zfs-cmd=ssh …` when the
  connection drops after the remote `zfs` has run. A `zfs snapshot`
  reported as failed is looked up at once (`ZfsDriver::snapshot()`); if
  the snapshot is there, it is adopted, and step 10 takes another. A
  `zfs destroy` reported as failed ends the command before the rename;
  the next run finds the snapshot gone and deletes the directory. A lookup
  that cannot tell either way fails the command (§4.11).
- **A child that hangs** keeps the lock, and the next run waits for it,
  saying so (§4.1).

### 4.2 Double interruptions

Two recovery paths differ from an uninterrupted run, and the sweep takes
a state made by an interruption into each and sweeps it again: adopting
(starting state 3, killed before the commit) and catching up (state 4,
killed just after it). The other states a kill leaves are recovered
along the same two paths, from a later starting point:

- Catching up from partway through C or D is `finish_node()` again, on a
  state where some of its work is done. Each member of `prune(n)` only
  moves forward through its three states (§2, C), `pending-deletion/` is
  removed unread, and the breadcrumb write starts afresh. A kill during
  the recovery therefore leaves a state the first run's sweep also
  reaches, up to what the scratch holds. The recovery's only new points
  are the lookup's two read-only forks for a member whose snapshot is
  gone.
- An adopting run killed after finishing the adopted node, before step 10
  takes the next, leaves a repository with newest node `L`: the next run
  takes a fresh node as usual. The message that the adopted node may hold
  older data is then never printed. design.md §8.1 accepts that adoption
  stores older data under the rerun's time ("Adoption"); the message adds
  to it and is not relied on.

### 4.3 Error paths

The sweep makes every change fail in turn with `EIO` (starting states 1
and 2): the run always fails, and what it leaves is checked as after a
kill (§2). `test/regression-tests/snapshot.sh` makes `zfs` commands fail
through `test/fault-cmd`; `backend-version.sh` makes `zfs --version` fail
(point 6, which only the `fsync`s of step 1 precede) and checks that the
run left the repository and the dataset as they were; `streaming-failures.sh`
fails `blob`'s first write with a stream larger than a pipe's buffer still
to come, and checks that nothing hangs.

Not reached by a test, and read here:

- **A read failing.** Every read comes before the change that depends on
  it: `diffmonger-version`, `initargs`, the breadcrumb, `keys/public` and
  the listing, and the `id` of a node `L + 1` found alone, before anything
  (step 1); the head's `id` (step 3) and the
  parent's (step 4) before the scratch is touched; in `finish_node()`, the
  `id` of `n` before any deletion, and each member's before its destroy.
  So a failed read ends the command with nothing further changed.
- **A destroy that `zfs` refuses** (a snapshot with a user hold, or with a
  clone): the node is kept and the command fails; so does every later
  `snapshot`, at step 2, until the user removes the hold or the clone. This
  is §8.1's choice ("`snapshot` refuses to run when it cannot catch up").
- **What a failure says.** A failure of step 9 says that node `N` was
  stored and not finished (§8.1), and a failure of step 2 that node
  `L + 1` was left unfinished, which may follow some of its deletions, and
  that no snapshot was taken (§4.5); each also when memory runs out
  (`finish_node_saying()`). A bug is not caught, and aborts where it was
  thrown.

---

## 5. Findings

No invariant is broken by a kill, a power loss, a backend command
outliving diffmonger, a double interruption or an error, at any point of
`snapshot`.
