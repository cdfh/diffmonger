# Interruption audit: `discard`

The code: `discard()` and `destroy_snapshot()` in `src/Controller.cpp`;
`discardScratch()`, `writeBreadcrumb()`, `deleteNode()` and `syncDirectories()` in
`src/RepositoryStructure.cpp`; `findDerived()` and `remove_snapshot()` in
`src/drivers/zfs/ZfsDriver.cpp`. The design: design.md §8.16, §4.2, §4.4.

## 1. The points

`sweep-discard.sh`'s second state: a source holding 0 4 6 7 8 9, its
breadcrumb at 9, and in its dataset also the snapshot of a run killed before
it committed node 10, which left what it wrote of the node's `blob` in
`temporary-snapshot/`; `after=7`, with the dataset (32 points):

| k | Change | Step (§8.16) |
|---|---|---|
| 1–4 | `fsync snapshots`, `breadcrumb`, `keys`, the repository | 1, on opening (§4.4) |
| 5 | fork: `zfs get` of node 7's snapshot | 3 |
| 6 | fork: `zfs get` of the derived name for node 10 | 4 |
| 7, 8 | fork: `zfs get`, `zfs destroy` of the snapshot found | 4 |
| 9, 10 | `unlinkat temporary-snapshot/blob`; `remove temporary-snapshot` | 5: the scratch |
| 11–16 | `remove breadcrumb/tmp`; `open`, `write`, `fsync` it; `rename` to `breadcrumb/cur`; `fsync breadcrumb` | 5: head 7, a new tag |
| 17, 18 | fork: `zfs get`, `zfs destroy` of node 9's snapshot | 6 |
| 19–24 | `rename snapshots/9 → pending-deletion`; `fsync` the repository, `fsync snapshots`; `unlinkat` its `blob` and `id`; `remove pending-deletion` | 6 |
| 25–32 | as 17–24, for node 8 | 6, in decreasing order |

A question about a snapshot that is absent costs a listing too (§4.11).
Without the dataset (its third state, 24 points) there is no fork: 1–4,
9–16, and 19–24 for each node. On a mirror (its first, 70 points), whose
scratch is empty, the same without 9 and 10, with more nodes, the old head
among them.

## 2. Kills

The sweep kills the command at each point, and makes each change fail with
`EIO`. What each region leaves:

- **Points 1–6:** nothing has changed.
- **Points 7–11:** the snapshot of node 10 may be gone. It was no node's; the
  next `snapshot` takes one under that name, as if the killed one had never
  run. From point 10 the scratch may be gone too, in part or whole: what it
  held was never read, and the next `snapshot` would have discarded it as it
  started its node. Everything else is as it was, and the source can carry
  on without the `discard`.
- **Points 12–15:** the same, and perhaps a `breadcrumb/tmp`, never read
  (design.md §3.4).
- **Points 16–32:** the breadcrumb names node 7, which is present with its
  Fenwick path (R5), checked at step 3 and never deleted after. Every node
  still present is above it, and present with its own path (R7), since they
  go in decreasing order. In a dataset, each still has its backend snapshot,
  but for one whose destroy was the last thing done (S6), which the next
  `discard` tolerates.

  A mirror so left has nodes waiting in quarantine, which later sessions and
  pruning treat as any others. A source so left is refused by `snapshot`,
  changing nothing, whatever number of nodes is left: node 8 alone, at points
  20 to 27, looks like an unfinished node `L + 1`, but its name carries the
  tag of breadcrumb 7 as it was when node 8 was taken, not that of the one
  written at point 15 (S1).

Run again, `discard` finds the nodes left above `after`, writes the
breadcrumb again, with another tag, and finishes. Run again after the last
deletion's rename, it finds nothing to do: what is in `pending-deletion/` goes
at the next deletion, or before the next breadcrumb write of a `discard` or
of the pruning routine.

Step 4 is done only by a run that finds the old breadcrumb: after point 15
the snapshot of node 10 could be neither found nor adopted, which is why it
comes before.

## 3. Power loss

| §4.4 asks | Where |
|---|---|
| Whatever an earlier run renamed, before anything is built on it | 1–4 before 5 |
| The new breadcrumb's head and its path, durable before it | nodes that were there before, so 1–4 |
| The breadcrumb's `tmp`, then the rename | 14 before 15; 16 |
| The breadcrumb before the first destroy or deletion made on its account | 16 before 17 |
| Each destroy before the node's rename (`{concept:durable-backend}`) | 18 before 19; 26 before 27 |
| Each deletion's rename before the next | 20, 21 before 25 |

The scratch's removal (9, 10) is never synced, and need not be: undone, the
scratch holds what it held, which nothing reads.

A power loss before 16 has returned leaves the old breadcrumb or the new one,
with every node present: a state a kill leaves. The snapshot of node 10,
destroyed durably before, stays destroyed. After 16, at most one deletion's
rename can be undone: that node is back, above the head, its backend
snapshot perhaps gone, as after a kill at 19. So every state a power loss
leaves is one a kill leaves, up to what the scratch holds.

## 4. Beyond the sweep

- **Another command between the two runs.** `trust-all-and-prune` would move
  the head to the newest node left, undoing the `discard` as far as it can:
  that is what `snapshot`'s message warns of. `receive`, on a mirror, ingests
  above the greatest node left, or refuses, and prunes by quarantine, which
  the lower head only makes stricter. The reading commands show the nodes
  left as quarantined; `restore` without `node=` asks.
- **The second run without the dataset,** the first having had it, or the
  reverse: the snapshots of the nodes that the run without it dropped stay,
  and are harmless (design.md §8.16).
- **A `zfs destroy` that fails** (a clone, a hold, a snapshot that is not as
  recorded): the breadcrumb has moved, nothing is deleted from that node
  down, the command fails with `zfs`'s message or the driver's and says that
  running it again finishes. Run without the dataset, it does so whatever the
  dataset holds.
- **A read failing.** Every `id` read is read before the first change, those
  of the nodes to drop included when there is a dataset.

## 5. Findings

None. No invariant is broken by a kill, a power loss, a double interruption
or an error, at any point of `discard`.
