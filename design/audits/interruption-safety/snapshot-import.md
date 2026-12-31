# Interruption audit: `snapshot-import` (and the export it serves)

The code: `snapshot_import()` in `src/Controller.cpp`, with
`store_snapshot()`, `finish_node()` and `backend_version()` (snapshot.md);
`createIncompleteRepository()`, `removeIncompleteRepository()` and the
primitives of snapshot.md in `src/RepositoryStructure.cpp`;
`checkImportableInitial()`, `importInitial()`,
`importDiff()` and `expectedImport()` in `src/drivers/zfs/ZfsDriver.cpp`.
The design: design.md §8.5, §4.6, §3.6, §4.4,
`{concept:import-receives}`, `{concept:durable-backend}`.

`export-repository` changes nothing of the repository it reads
(export-repository.md); every change an export makes is made by the
imports it runs, one process per node, each taking the new repository's
lock.

---

## 1. The points

`sweep-export.sh` exports nodes 0 1 2 into a new repository with no
dataset: 90 points across the three imports.

| k | Change | Step (§8.5) |
|---|---|---|
| 1–4 | `fsync snapshots`, `breadcrumb`, `keys`, the repository | node 0, on opening (§4.4) |
| 5, 6 | fork: the backend's check (the dataset must not exist) | node 0, step 2 |
| 7 | fork: `zfs --version` | the backend's version asked, before step 3 |
| 8–11 | `open`, `write`, `fsync incomplete-repository`; `fsync` the repository | step 3: the marker, durable before anything is received |
| 12, 13 | `mkdir temporary-snapshot`; `open blob` | step 3: the scratch |
| 14 | fork: `zfs receive` (full, no `-F`) | step 3 |
| 15 | fork: `zfs get guid` of the snapshot received | step 4: its identifier, checked against the header's |
| 16, 17 | fork: `zfs get guid`, `zfs send` from the new dataset | step 4: the blob, sent afresh |
| 18–26 | `blob` written and synced, `id`, the scratch synced, `rename` to `snapshots/0`, `fsync snapshots`, `fsync` the repository | step 4: the commit at 24 |
| 27–32 | the breadcrumb, head 0, whose tag names node 1's snapshot | step 5 (nothing to delete) |
| 33–36 | as 1–4 | node 1, on opening |
| 37 | as 7 | node 1: the version, before step 3 |
| 38–60 | as 12–32, for node 1, its receive incremental with `-F`, the parent's snapshot checked before it and before the send (a fork each) | steps 3–5 |
| 61–88 | as 33–60, for node 2, whose receive from 0 rolls the dataset back past 1 | on opening, steps 3–5 |
| 89, 90 | `unlink incomplete-repository`; `fsync` the repository | step 5, for `N`: the export's last change |

`finish_node()` deletes nothing in an import: no member of `prune(n)` is
replayed (§8.5 step 5).

---

## 2. A kill at each point

The sweep kills the import at each point, and makes each change fail with
`EIO`. After each, the export has failed, and: a repository holding
`incomplete-repository` is refused by every command (`list-nodes`, and the
export run again into it, which changes nothing), and is deleted with its
dataset and made again; one holding no node has no dataset; and one past
point 90 is complete, and `verify` passes. Then the export succeeds, with
0 1 2 present, the breadcrumb at 2, and the dataset holding 2's Fenwick
path.

Why that is all there is (design.md §8.5, "What an interruption
leaves"):

- **Points 1–8:** nothing has changed (steps 1 and 2 only read, and so
  does asking the backend's version): the
  repository is empty and the dataset does not exist. The export is
  simply run again.
- **Points 9–90:** `incomplete-repository` exists, from its creation (whole
  or not: it counts by its existence, §3.6, §4.9) to its removal. Every
  command but `snapshot-import` refuses the repository (§4.6), and import
  refuses it too, at node 0 (step 1), so nothing anyone runs acts on what
  the interruption left: received snapshots with no node, a partial
  scratch, nodes above `L + 1` (the export's numbers have gaps), a
  breadcrumb behind its nodes. Section 1 of repository-invariants.md is
  kept throughout (each node by one commit, the breadcrumb whole, R7 by
  the Fenwick-parent check of step 1); section 2 is exempt while the file
  exists. The repository is deleted with its dataset, and the export run
  again.
- **After point 90:** complete, and an ordinary source: its nodes are a
  set closed under Fenwick parents with nothing dead at its head, the
  breadcrumb at `N` (S1, S3), and every snapshot of `N`'s Fenwick path in
  the dataset (S6). Snapshots of other replayed nodes, destroyed by the
  `-F` of later receives, are absent; `snapshot` finds them already gone
  when it prunes their nodes, which is not an error (§8.1).

An interrupted export is never resumed, so there is no recovery path to
interrupt again: no double interruption differs from a single one.

---

## 3. A power loss at each point

What §4.4 asks of an import, and where:

| §4.4 asks | Where |
|---|---|
| Whatever an earlier run renamed, before anything is built on it: here, what the import before did | 1–4, 33–36, 61–64 |
| `incomplete-repository`, file and entry, before the first receive | 10, 11 before 14 |
| The received snapshot before the commit that records it | the receive is durable when it ends (`{concept:durable-backend}`), before 24 |
| A node's files before its commit, the commit before its breadcrumb | as in snapshot.md: 19, 22, 23 before 24; 25, 26 before 27 |
| The breadcrumb for `N` before the removal of `incomplete-repository` | 88 before 89 |

So a power loss can undo only what a kill at an earlier point would not
yet have done. Before point 11 has returned, `incomplete-repository` may be
lost, but nothing has been received: the repository is empty and the
dataset absent. From point 11 to point 90, the file is durable, and every
state is one the previous section refuses. Before point 90 has returned,
the removal may be undone: complete in content, but refused (§8.5 accepts
this; a rerun costs time, not data). After it, the repository is
complete and durable, and so is every snapshot it records.

---

## 4. Beyond the sweeps

**The backend's side.** Killed while `zfs receive` runs, import leaves the
receive running: it holds the new repository's lock and reads the
export's stream, which is import's own standard input, to its end. It may
finish, leaving a snapshot with no node; the export, finding its command
killed, fails. With `-s` among the user's receive arguments, a cut-off
receive leaves a resumable partial receive in the dataset. Every such
state has `incomplete-repository`, so it is never acted on: the dataset is
deleted with the repository.

**The other end.** An export killed mid-stream gives the import a
stream that ends early: the receive fails, and so does the import, with
`incomplete-repository` in place. An export whose decryption fails cuts
the stream short in the same way, and reports its own error (§8.5).

**Error paths.** Swept: every change failing with `EIO`. Tested
(`backend-version.sh`): a backend that cannot give its version fails node
0's import before step 3, with nothing changed. Reasoned:
`after-initial-receive` failing, the received snapshot not being the one
the header names, and every refusal of steps 1 and 2 come before a commit
or leave `incomplete-repository`, and say so. A failure of step 5 after a
node's commit says nothing of that node, unlike `snapshot`'s (snapshot.md
§4.3): nothing is lost, since the repository is refused and the export
must be run again in any case, so the message would add nothing the
user acts on.

---

## 5. Findings

No invariant is broken by a kill, a power loss, a backend command
outliving the import, or an error, at any point of an export.
