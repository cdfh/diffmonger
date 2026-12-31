# Interruption audit: `receive`, and the pruning routine

The code: `receive()`, `receiveSession()`, `takeIdentity()`,
`takeKeyEntry()`, `checkNotBehind()`, `takeNodes()`, `prune()` and `Stream`
in `src/Mirroring.cpp`; `discovery::discover()` in `src/Discovery.cpp`;
`adoptSource()`, `scratchWrite()`, `writeKeyEntry()`,
`emptyTemporarySnapshot()`, `commit()`, `discardScratch()`, `deleteNode()`,
`writeBreadcrumb()` and `syncDirectories()` in
`src/RepositoryStructure.cpp`; the durability helpers of `src/sysutil-extra.cpp`. The design: design.md §8.2, §9.2,
§9.6, §6, §5, §3.4, §4.2–§4.4, §4.9; cryptographic-design.md §5.4; the
invariants: repository-invariants.md §1 and §3.

The pruning routine (§6) is audited here once; `trust-all-and-prune`
runs it alone (trust-all-and-prune.md). How the audit is done is in [README.md](README.md) ("How").

---

## 1. The points

Every change `receive` makes to the mirror, in order, as
`test/interrupt.c` counts it. `receive` runs no backend command, and its
only child is `cmd` (here `diffmonger send` on the source); where the
sender starts the session there is none.

**A mirror's first session**, from an encrypted source at 7 with one key
slot (122 points with the sweep's two slots, 95 unencrypted):

| k | Change | Step |
|---|---|---|
| 1–4 | `fsync snapshots`, `breadcrumb`, `keys`, the mirror | §8.2 step 1: what a killed run renamed, made durable (§4.4) |
| 5 | fork: `cmd` | §8.2 step 3: the stream |
| 6–14 | `remove temporary-file`; `mkdir` it; `open`, `write`, `fsync` its file; `fsync temporary-file`; `rename` the file to `repository-uuid`; `fsync` the mirror; `fsync temporary-file` | §9.2 step 2: `repository-uuid`, a scratch write |
| 15–23 | as 6–14, to `keys/public` (`fsync keys`) | step 2: `keys/public` |
| 24–32 | as 6–14, to `initargs` | step 2: `initargs`, last (§4.9) |
| 33–41 | as 6–14, to `keys/<fingerprint>` | step 3: a key slot |
| 42–52 | `mkdir temporary-snapshot`; `open`, `write`, `fsync blob`; `open`, `write`, `fsync id`; `fsync temporary-snapshot`; `rename` to `snapshots/0`; `fsync snapshots`, `fsync` the mirror | step 4: node 0, its commit at 50 |
| 53–107 | as 42–52, for 2, 4, 5, 6, 7 | step 4 |
| 108–113 | `remove breadcrumb/tmp`; `open`, `write`, `fsync` it; `rename` to `breadcrumb/cur`; `fsync breadcrumb` | §6 step 2: the first breadcrumb, head 7 |

Nothing is deleted: all of 0 2 4 5 6 7 is `alive-after(7)`.

**A later session**, the source at 15 (101 points unencrypted; 110 in the
sweep's state 2d, whose tombstone adds 9 after the fork, as 6–14 but
renamed onto the slot it replaces):

| k | Change | Step |
|---|---|---|
| 1–4 | as above | |
| 5 | fork: `cmd` | |
| 6–71 | six commits, as 42–52 above, for 8 10 12 13 14 15 | §9.2 step 4 |
| 72–77 | the breadcrumb, head 15 | §6 step 2 |
| 78 | `rename snapshots/7 → pending-deletion` | §6 step 3, the old head first |
| 79, 80 | `fsync` the mirror, `fsync snapshots` | |
| 81–83 | `unlinkat pending-deletion/blob`, `…/id`, `remove pending-deletion` | |
| 84–101 | as 78–83, for 6, 5 and 2 | step 3, in decreasing order |

**A session with nothing to send and nothing passing quarantine** makes
five changes, the four `fsync`s and the fork: discovery leaves HEAD where
it is, so nothing is written, and nothing is dead at the head.

**The scratch.** In these tables it is empty when pruning begins: every
node was committed, and every deletion finished. Where it is not, the
pruning routine removes it once discovery has succeeded, before the
breadcrumb's points (§6 step 2): an `unlinkat` for each file and a `remove`
for each of `temporary-snapshot/` and `pending-deletion/`
(trust-all-and-prune.md §1 has them in a table). `temporary-snapshot/` holds
something there only when this session's own ingestion ended within a node,
since ingestion empties it as it starts each node; `pending-deletion/`, when
an earlier run was killed between a node's rename and the last of its
files.

---

## 2. A kill at each point

`test/regression-tests/sweep-mirror.sh` kills `receive` at every point,
and makes each change fail with `EIO`, from four starting states: a new
mirror and a source at 7 (2a), the same mirror after that session and the
source at 15 (2b), and both again with an encrypted source holding two
key slots, the second retired before the later session (2c, 2d). After
each point it checks that `verify` passes on what was left (R13 and R14
among the invariants it checks); that while the breadcrumb has not
moved every node held before is present (M1); and that the next
`receive` succeeds and leaves the mirror holding what the source holds,
with the breadcrumb at the source's newest node and, encrypted, the
source's `keys/` byte for byte.

What each part leaves, and why every invariant holds:

- **The identity (first session).** Each file appears by one rename,
  whole, in the order of §4.9, so a kill leaves one of R13's states: no
  identity, `repository-uuid` alone, `repository-uuid` and `keys/public`,
  or all three. From `repository-uuid` on, the mirror is tied: the next
  session's `takeIdentity()` refuses another source, and `adoptSource()`
  writes only what is missing (M6). `temporary-file/` may hold a part
  file, never read, removed before the next scratch write.
- **The key entries.** Each slot appears whole, and a tombstone replaces
  its slot in one rename (R1's one exception). A kill leaves some of the
  sender's entries written and the rest not; the next session sends them
  all again, and `takeKeyEntry()` accepts each one already written (the
  same slot, or the same tombstone) and writes the rest (R14).
- **The nodes.** Each node is committed whole by one rename, after its
  `blob` has matched the checksum in its `id` (R8, M2); the nodes
  committed are a prefix of those sent, each above every node before it,
  with its Fenwick path present and made from the version of its parent held
  here (R7), and a timestamp not below its predecessor's (R11). The version
  read is of a node committed, and synced, before (on opening, or earlier in
  the session). Ingestion writes no breadcrumb and deletes nothing
  (M4). The next session's report gives the new greatest node, and `send`
  goes on from there.
- **The breadcrumb.** As in `snapshot`: old or new, whole (R2), moving
  forward only (R3). Its new head was committed, durably, earlier in this
  session or a previous one, and discovery checked that its whole Fenwick
  path is present (R5).
- **The deletions.** Each made only after the breadcrumb that justifies
  it is in place (M1); each node leaves by one rename (R8), in decreasing
  order. A kill leaves the rest as leftovers, dead at the new head (R4),
  which the next pruning routine deletes whether or not HEAD moves (§6
  step 3 deletes everything dead at the head, not only what one move made
  dead). By properties 3 and 4, none of them is on the Fenwick path of a
  node above the head, so none can satisfy the Fenwick-path check of a node
  ingested meanwhile.
- **The scratch's removal.** It changes nothing that any command reads:
  `temporary-snapshot/` and `pending-deletion/` are never part of the
  repository's meaning, and `verify` does not look at them. A kill leaves
  them partly removed, which is one more state of the scratch; the next
  pruning routine, the next node started and the next deletion each remove
  what is left. It comes after discovery, so a routine whose discovery
  fails has removed nothing.

With no breadcrumb yet, a kill before the first breadcrumb write leaves
one of R12's states: a mirror holding what its first session, or several
interrupted ones, ingested. The next pruning routine trusts all of it,
taking the highest node as the head (design.md §3.4), as the first
session would have. A sender cannot bring this about: pruning runs
whatever the outcome of ingestion (§8.2), so only something outside the
session (a kill, a power loss) leaves a mirror without its first
breadcrumb.

---

## 3. A power loss at each point

What §4.4 asks of `receive`, and where:

| §4.4 asks | Where (first session; later session) |
|---|---|
| Whatever an earlier run renamed, before anything is built on it | 1–4 before 5 |
| Each identity entry and key entry before the next, all before the first node | 10–13, 19–22, 28–31, 37–40, each file and its rename synced before the next scratch write begins |
| A node's files before its commit rename | 44–49 before 50; 8–13 before 14 |
| The commit rename before the next node, and before a breadcrumb that names it | 51, 52; 15, 16 |
| The breadcrumb's file before its rename, then the rename | 111 before 112, then 113; 75, 76, 77 |
| The breadcrumb's rename before the first deletion on its account | 113 (no deletion); 77 before 78 |
| Each rename to `pending-deletion/` before its files go, and before the next node's rename | 79, 80 before 81 and 84 |

So a power loss can undo only the change in progress and the scratch:

- **A scratch write** not yet synced may be undone: the file is as it
  was (absent, or the slot a tombstone was replacing), the state of a
  kill before its rename. The next session writes it again.
- **A commit** not yet synced may be undone: the mirror's greatest node
  is the one before, the state of a kill before that commit, and the next
  `send` starts from it. What is committed stays a prefix of what was
  sent (M2), since each commit was durable before the next began.
- **The breadcrumb's rename** not yet synced may be undone. Nothing has
  been deleted on its account, since the first deletion waits for 77. The
  next session's discovery finds HEAD afresh, under quarantine as it
  stands then: the same head or a later one, both of which have passed.
- **A rename to `pending-deletion/`** not yet synced may be undone: the
  node is present, a leftover, as before that deletion began. The removal
  of `pending-deletion/`'s contents is never synced: it may be undone in
  part or whole, leaving in `pending-deletion/` part or all of a node,
  which nothing reads, and which the next deletion removes first.
- **The scratch's removal** before the breadcrumb write is never synced
  either, and may be undone in part or whole: the scratch holds what it
  held, or less, and the next run removes it again. Nothing depends on its
  being durable: it is done for the space, which a power loss does not
  take back while the system runs.

What a run killed between a rename and its `fsync` left is made durable at
points 1–4, before the first change that rests on it, as in `snapshot`
(snapshot.md §3, "What an earlier run left"): a node before the breadcrumb
that names it, and a breadcrumb before the deletions made on its account when
discovery finds HEAD already there.

Every state a power loss leaves is one a kill leaves, up to what the
scratch holds, on the filesystem that design.md §4.10 asks for. As in
`snapshot` (snapshot.md §3), every file whose `fsync` fails is abandoned,
and the next run writes a new one.

---

## 4. Beyond the sweeps

### 4.1 The backend's side, and the other end

`receive` runs no backend command (§6: pruning is offline), so a mirror
needs no dataset, and nothing of a backend can outlive it. Its only child
is `cmd`, which the lock is never given (§4.1). Killed, `receive` leaves
`cmd` running: `send` on the source (directly or through `ssh`) then
fails at its next write, its reader gone, and ends; it holds only the
source's lock, so a new session waits for it at the source. Nothing that
`cmd` does writes to the mirror, so the mirror's lock, released when
`receive` dies, protects nothing more.

What the other end does cannot hurt the mirror (§9.2: anything at all may
arrive). A sender killed, or a connection dropped, mid-stream is a
cut-off stream: what was committed stays, the node in progress is in the
scratch, pruning runs, and `receive` fails.

### 4.2 Double interruptions

The recovery paths are the ordinary ones from a later starting point: a
session on a mirror tied to its source without its whole identity
(`adoptSource()` writes what is missing), with some key entries written,
with a prefix of the nodes, or with a breadcrumb moved and leftovers
below it (discovery leaves HEAD where it is, and step 3 deletes the
leftovers). A kill during such a recovery leaves a state of the same
kind: each identity file and key entry only appears, each node only
arrives, and each leftover only goes. The sweep checks each recovery run
after a single kill, and its states 2c and 2d reach the recovery of an
identity and of key entries interrupted partway.

### 4.3 Error paths

Swept: every change failing with `EIO`, in each of the four states.
Reasoned:

- **Ingestion failing** in any way (a refusal, the limit, a cut-off
  stream, a write failing) ends ingestion and leaves what was committed;
  pruning still runs (§8.2). If both fail, both are reported.
- **A read failing.** Discovery reads the head's `id`, and each
  candidate's once it passes quarantine and has its Fenwick path; any
  failure ends pruning before the breadcrumb is written, changing nothing
  (§6). Ingestion reads the newest node's `id` for R11 when the first
  node arrives, before writing anything of it, and refuses if it cannot.
- **A deletion failing** leaves the remaining nodes as leftovers, deleted
  by the next pruning routine.
- **A full disk.** Not reached by a test, since none can fill a
  filesystem. When the mirror's filesystem fills during ingestion, the
  `blob` being written fails with `ENOSPC`, ingestion ends, and the part
  written is in `temporary-snapshot/`. The pruning routine that follows
  removes it, with whatever `pending-deletion/` holds, before it writes
  `breadcrumb/tmp` (§6 step 2), so the write has the space that this
  session took, and the deletions that follow free more. `sweep-mirror.sh`
  checks the order (both removals before `breadcrumb/tmp` is opened, on a
  mirror whose scratch holds both) and that a session that succeeded
  leaves no scratch. A filesystem with no space even then, every byte held
  by nodes, stops the routine at its breadcrumb write, having deleted
  nothing; freeing space is then the user's, as on any repository.

---

## 5. Findings

None. No invariant is broken by a kill, a power loss, a double interruption
or an error, at any point of `receive`.
