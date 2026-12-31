# Interruption audit: `trust-all-and-prune`

The code: `TrustAllAndPrune::execute()` in `src/CommandLineInterface.cpp`,
which calls `prune()` (`src/Mirroring.cpp`) with a rate of zero, and what
`prune()` calls. The design: design.md §8.8 and §6.

`trust-all-and-prune` is the pruning routine of §6 with `mindur = 0`, and
nothing else: no stream, no ingestion, no backend command. The routine is
audited in receive.md (its pruning, §1 to §4 there); this file records
only what differs.

## 1. The points

On a mirror at rate 1h whose head is 7, with 8 10 12 13 14 15 waiting,
and whose scratch holds what a session that ran out of space leaves (part
of a `blob` in `temporary-snapshot/`) and what a killed deletion leaves (a
node's two files in `pending-deletion/`), as `sweep-mirror.sh` makes it
(39 points):

| k | Change | Step (§6) |
|---|---|---|
| 1–4 | `fsync snapshots`, `breadcrumb`, `keys`, the mirror | 1, on opening (§4.4) |
| 5, 6 | `unlinkat temporary-snapshot/blob`; `remove temporary-snapshot` | 2: the scratch |
| 7–9 | `unlinkat pending-deletion/blob` and `id`; `remove pending-deletion` | 2: the scratch |
| 10–15 | `remove breadcrumb/tmp`; `open`, `write`, `fsync` it; `rename` to `breadcrumb/cur`; `fsync breadcrumb` | 2: head 15 |
| 16–21 | `rename snapshots/7 → pending-deletion`; `fsync` the repository, `fsync snapshots`; `unlinkat` its `blob` and `id`; `remove pending-deletion` | 3 |
| 22–39 | as 16–21, for 6, 5 and 2 | 3, in decreasing order |

With the scratch empty, as a run that finished leaves it, points 5–9 are
not made (34 points), and the rest are receive.md's later session from its
breadcrumb write on (there, points 72–101).

## 2. Kills, power loss, double interruptions, errors

`sweep-mirror.sh` section 3 kills the command at each point, and makes each
change fail with `EIO`; after each, `verify` passes, no node is deleted
before the breadcrumb moves, and the command run again leaves the
mirror with the breadcrumb at 15, `alive-after(15)` and no scratch; and
both of the scratch's directories are removed before `breadcrumb/tmp` is
opened. What each point
leaves, what a power loss can undo, and how a rerun recovers, are as for
the pruning routine in receive.md §2 to §4. With a rate of zero every
node with its Fenwick path passes, so a rerun after a power loss that
undid the breadcrumb moves to the same head.

What differs from `receive`: the command is run by whoever administers
the repository, so its failures are seen; it is run on a source only once
its dataset is lost (§8.8), since it destroys no backend snapshot, and a
source whose dataset is live would be left with orphans (S7). That
condition is the user's, and no interruption bears on it.

## 3. Findings

None. Nothing fills the scratch in this command, and what an earlier
`receive` or a killed deletion left there is removed before the breadcrumb
is written (receive.md §4.3, "A full disk"). A filesystem with no space
for `breadcrumb/tmp` even then stops the command before it deletes
anything.

No invariant is broken by a kill, a power loss, a double interruption or
an error, at any point of `trust-all-and-prune`.
