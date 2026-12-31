# diffmonger: repository invariants

This file lists what must be true of a repository **at every instant**,
including the instant after any command has been killed at any point. It is
the reference against which every step of every command is checked: a step is
acceptable only if every invariant holds before it, after it, and if the
process dies part-way through it.

[design.md](design.md) says what each command does and why. This file says
what no command may ever break. Where the two disagree, one of them is wrong
and both must be corrected.

Terms (`L`, `A`, HEAD, present, `alive-after`, `prune`, graduated, source,
mirror, replica, ingest, properties 1–8) are those of design.md §1. An
invariant that holds because of the way nodes reach a mirror carries the tag
`{concept:mirror-streaming}`, as in design.md; one that depends on a listing
of `snapshots/` carries `{concept:dir-listing-for-mirror}` or
`{concept:dir-listing-for-snapshotting}`.

**What the invariants assume.** Nothing changes a repository's files except
diffmonger, the user deleting `mirror-config` from a copy of a mirror
(design.md §17.1), and the user removing a damaged `breadcrumb/cur` from a
copy used only to restore from, as diffmonger's message offers (design.md
§3.4); such a copy then holds no breadcrumb, a state R12 otherwise
excludes, and is read as any repository with no breadcrumb is. diffmonger is also tolerant of a key slot deleted by
hand (cryptographic-design.md §2), though deleting one is not a feature. No invariant
depends on either file being kept. On a mirror, the sender can
run `receive` and nothing else (design.md §9.4). Nothing is assumed about what
arrives through the pipe.

**How each invariant is kept** is not said here: every step of every command
must keep every invariant.

---

## 1. Every repository

**R0. A repository says that it is one.** `diffmonger-version` exists and
holds exactly two UUIDs: the protocol version the repository follows, then
its backend driver's identifier (design.md §3.1). It is the last thing
`init` or `init-mirror` writes, and it never changes. A
directory in which either did not finish has no such file and is not a
repository.
*Relied on by:* the rule that no command other than `init`
and `init-mirror` creates, changes or removes anything in a directory unless this file is
present with a pair it knows (design.md §4.0). That rule is what stops
diffmonger deleting from a directory that is not a repository.

**R1. Write-once.** Every entry other than `breadcrumb/`, `mirror-config`,
`temporary-snapshot/`, `temporary-file/` and `pending-deletion/` is created once and never
modified, with one exception: a key
slot is replaced, once and by one rename, by its tombstone
(cryptographic-design.md §2). The only
removals are of whole node directories, by pruning and by `discard`, and of
`incomplete-repository`, created once and removed once, by the first and
last imports of an export (design.md §8.5). A node number is used again only
after `discard` has dropped it (design.md §8.16).
*Relied on by:* the mirror's defences (an ingested
node cannot be replaced); every argument below that says "still present".

**R2. The breadcrumb is whole.** `breadcrumb/cur` either does not exist or is
a complete, valid breadcrumb. It is never empty, short, half-written or
corrupt.

**R3. The breadcrumb only moves forward.** From one `breadcrumb/cur` to the
next, neither the head `L` nor the time `A` decreases, except that `discard`
moves `L` back to the newest node it keeps, leaving `A` as it is (design.md
§8.16). Every other move from `(L, A)` to a head `H` writes `cutoff(H) ≤ A_new
≤ max(A, now)`, and on a mirror `ts(H) ≥ ts(L)`.

**R4. Nothing is added at or below the breadcrumb, and what is dead there is
on its way out.** No node directory is ever created at a number `k ≤ L`. A
node directory at `k ≤ L` outside `alive-after(L)` is a leftover (design.md
§1): it exists only on a mirror, only after a prune was interrupted after its
breadcrumb write (or, with no breadcrumb yet, after several first `receive`s
were each interrupted before their pruning, R12), and the next pruning
routine that runs deletes it. In a source there are none.
*Relied on by:* the pruning routine's step 3, which finds leftovers in the
listing; R9 makes that listing exact (`{concept:dir-listing-for-mirror}`).
In a source, `snapshot` refuses a repository that holds leftovers
(design.md §8.1, `{concept:dir-listing-for-snapshotting}`).

**R5. The breadcrumb head is present and restorable.** Once a repository has
a breadcrumb, the head `L` is present, with every node on its Fenwick path.

**R6. Nothing above HEAD has any effect below it.** No node above HEAD is
trusted, chosen by default by any reading command, or the cause of any
deletion. No node above HEAD is ever deleted, except by `discard`, which its
administrator runs (design.md §8.16). (Such nodes are listed by `list-nodes`,
marked as quarantined.)

**R10. Reading needs nothing but the repository's own record.** What
`list-nodes`, `restore` and `export-repository` trust is determined by the
breadcrumb alone (with no breadcrumb, by the listing of `snapshots/`, R12):
not by `mirror-config`, the quarantine rate or the clock. A copy of a
repository reads the same anywhere.

**R11. Timestamps never decrease.** For any two present nodes `k < k′`,
`ts(k) ≤ ts(k′)`. (Equal timestamps are allowed: after the clock has gone
backwards, `snapshot` reuses the previous one, design.md §3.2.)
*Relied on by:* R3 (`ts(H) ≥ ts(L)` on a mirror). There is never a reason
for a timestamp to decrease, so a repository in which one does is refused
at the point where it would arise, rather than tolerated afterwards.

**R12. A repository has a breadcrumb, except before its first breadcrumb
write.** Once `breadcrumb/cur` exists it is never removed (R2). A repository
without one is in exactly one of these states:
- it holds no node;
- a source holding node 0 alone: its first `snapshot` was interrupted
  between the commit of node 0 and the breadcrumb write (design.md §8.1);
- a mirror holding only what its first `receive`, or several `receive`s,
  ingested, each interrupted before its pruning wrote the breadcrumb
  (design.md §8.2, §6);
- the destination of an unfinished export, holding `incomplete-repository`
  and node 0 alone (design.md §8.5 steps 4 and 5), refused by every command
  but `snapshot-import` (section 2's exemption).
*Relied on by:* the rule that with no breadcrumb every present node is
trusted, the highest being taken as the head (design.md §3.4, design-rationale.md, “No breadcrumb means everything is trusted”): in
each state above, every node came from `snapshot` itself or from the first
state a mirror was sent, which its first prune trusts anyway.

**R13. A repository has a `repository-uuid` and `initargs`, except a
mirror with no source yet.** Both exist, unless the repository was made by
`init-mirror` and its first `receive` has not yet written `initargs`
(design.md §4.9, §8.7, §9.2; `{concept:initiation-order}`). Such a
repository holds nothing of a source, or `repository-uuid` alone, or
`repository-uuid` and `keys/public`, all of them its one source's; and no
key slot, no node and no breadcrumb.
*Relied on by:* `receive`, which reports its `repository-uuid` if it has
one and takes from the sender what it lacks (design.md §9.2 step 2);
`show-init`, `import-keyslot` and every command that reads `initargs`,
which refuse a repository without them (design.md §8.10;
cryptographic-design.md §4); and `snapshot` and `snapshot-import`, which
name node 0's backend snapshot by `repository-uuid` (design.md §3.2).

**R14. The keys are the repository's own.** `keys/public` exists exactly
when `initargs` enable encryption, except in a mirror with no source yet,
which may hold its source's (R13); it is never changed once written. Every key slot in `keys/` is valid under it (cryptographic-design.md §2): its
file is named by its sheet's fingerprint and its signature verifies. Every
tombstone replaced a slot whose commitment its token hashes to.
*Relied on by:* `snapshot` and `snapshot-import`, which seal each session
key to `keys/public` (design.md §8.1, §8.5); `receive`, which checks what
arrives against it (design.md §9.2 steps 2–3); `restore` and
`export-repository`, which trust a live slot only once its signature
verifies (design.md §8.4); and `retire-keyslot`, which finds a slot by its
commitment (cryptographic-design.md §4).

**R7. Every present node can be restored.** For every present node,
trusted, quarantined or a leftover, every node on its Fenwick path is
present, and is the one it was made from: each belongs with its parent
(design.md §3.2, `{concept:id-chain}`). So every node that `list-nodes` prints can be restored, at every
instant. (`list-nodes` warns about any printed node whose Fenwick path is
incomplete, which can only mean that R7 has been broken from outside;
design.md §8.3.) This, and not a full alive-after set, is what every
repository holds: nothing relies on any node's alive-after set being present
(S3; §4).

**R8. A node directory is never half-built.** A directory in `snapshots/`
holds a complete node. It never holds a node that is still being written, nor
one that is partly deleted. This is true of a source and of a mirror.

**R9. Only diffmonger writes to `snapshots/`.** Every entry there was created
by a commit rename and is removed only by pruning or by `discard`. A listing
of the directory is therefore an exact record of the nodes the repository
holds.
*Relied on by:* discovery, which lists the
directory and trusts the list to be complete (design.md §5.2,
`{concept:dir-listing-for-mirror}`); and `snapshot`'s check of the state
before it changes anything (design.md §8.1,
`{concept:dir-listing-for-snapshotting}`).

---

## 2. A source

These hold in addition, for a repository whose nodes were all created by
`snapshot`, or by `snapshot-import` (design.md §8.5) and then `snapshot`.

A repository holding `incomplete-repository` (design.md §4.6) is the
destination of an unfinished export. It is exempt from this section: every
command except `snapshot-import` refuses it, so nothing is ever carried on
from it, and it is deleted rather than repaired. Only the invariants of
section 1 are kept for it.

**S1. At most one unfinished node, and it is `snapshot`'s.** The newest node
is `L` or `L + 1`. If it is `L + 1`, its backend snapshot has the derived name
(design.md §3.2): `snapshot` made it under the breadcrumb in place
(`{concept:breadcrumb-tag}`). With
no breadcrumb, the repository is empty or holds node 0 alone (R12).
*Checked by:* `snapshot`, from its listing of `snapshots/`, before it changes
anything; it refuses a repository where S1 or S3 does not hold (design.md
§8.1, `{concept:dir-listing-for-snapshotting}`).
A `discard` that was interrupted can leave nodes above `L`, one or more, each
made under an earlier breadcrumb; `snapshot`
refuses the repository until it has been run again (design.md §8.16).
An import killed between its commit and its breadcrumb write can leave one
node above `L + 1`, since the export's node numbers have gaps. The
repository then holds `incomplete-repository`, so this is no exception
(above).

**S2. The breadcrumb head is present.**

**S3. Nothing dead is held.** Between commands the node directories are a
subset of:

- `alive-after(L)`, when the newest node is `L`; or
- `alive-after(L)` together with node `L + 1`, when the newest node is
  `L + 1`.

They always include `L` (S2) and, by R7, the Fenwick path of every node
present. The repository never holds anything dead at `L`.

It need not hold the whole of `alive-after(newest)`. A repository made by
`snapshot` alone does (it starts empty, and each step deletes exactly
`prune(n)`), unless `discard` has been run on it (design.md §8.16), but
nothing relies on it: every present node has its Fenwick
path (R7), and that is all that restoring a node, or taking the next
snapshot, needs (S5, S6). A repository whose nodes came from an export at an
older node holds less (design.md §8.5), because an intermediate
node's alive-after set cannot in general be assembled later (design.md §1,
property 6). Such a repository is an ordinary source.
*Checked by:* `snapshot`, as for S1.

**S4. Nothing is deleted before the commit.** From the start of a `snapshot`
(after catching up) until its commit rename, no node directory and no backend
snapshot is removed.
*Relied on by:* a `snapshot` that fails for
any reason before its commit leaves the repository as it found it.

**S5. The newest node and the one before it are restorable.**

**S6. The dataset holds what the next snapshot needs.** The backend snapshot
of every node on the newest node's Fenwick path exists in the dataset and
matches its stored identifier.
*Rests on:* `{concept:durable-backend}` (design.md §4.10), across a power
loss.
*Outside diffmonger's control:* anything else that destroys snapshots in the
dataset, and the user putting it back (design.md §17.3). `discard` without
a dataset asks nothing of it (design.md §8.16). `snapshot` checks the
newest node's snapshot and the next node's parent's (steps 1 and 4), and
fails.

**S7. Pruning orphans no backend snapshot, and only an interrupted run's is
adopted.** A node's backend snapshot is destroyed before `snapshot` deletes
the node, and before `discard` does when it is given the dataset. A backend snapshot under the derived name for the next node
(design.md §3.2, `{concept:breadcrumb-tag}`) was left by a run of `snapshot`
that ended between `zfs snapshot` and the commit, since when nothing has
written the breadcrumb.
The backend snapshots of nodes that a `discard` without the dataset dropped,
and one left by a run interrupted before it, remain in the dataset, unless
putting it back destroyed them (design.md §8.16).
Each carries the tag of an earlier breadcrumb, so none has the derived name.
*Rests on:* `{concept:durable-backend}` (design.md §4.10), across a power
loss.
*Outside diffmonger's control:* `trust-all-and-prune` run on a source whose
dataset is live, which the user must not do (design.md §8.8): it deletes
nodes without destroying their backend snapshots; and a repository's files
put back to an earlier state, or two copies of one mirror carried on from
in turn (design.md §10), whose breadcrumb holds a tag that a snapshot
already in the dataset may carry.
*Relied on by:* adoption (design.md §8.1 step 6), which takes a snapshot under
the next node's derived name for one an interrupted run left.

---

## 3. A mirror

A mirror is covered by R0–R14. Nothing in section 2 applies to it: it moves in
jumps, so it writes its breadcrumb before deleting, and can hold leftovers
while a prune is unfinished (R4). All
of this section is `{concept:mirror-streaming}`.

**M1. Deletion only follows quarantine.** Every deletion on a mirror, except
by `discard`, which its administrator runs and its sender cannot (design.md
§8.16, §9.4), is made on account of a head that had passed quarantine, or,
with no breadcrumb yet, of its highest node (R12), and whose Fenwick path was
present at the time.

**M2. Every node was ingested whole, and in order.** Each node in a mirror was
committed by `receive` after the whole of it had arrived, with its `blob`
matching the checksum in its `id`, and belonging with its parent in the mirror
(`{concept:id-chain}`). Its number was greater than every node then in the
mirror, and its timestamp not below that of the newest (R11).

**M3. An ingested node never changes.** Nothing the sender does afterwards
alters or removes it. Only the mirror's own pruning, or its administrator's
`discard`, removes it.

**M4. Ingesting is not trusting.** Ingestion never writes the breadcrumb and
never deletes anything; it replaces a key slot only by its tombstone.

**M5. The queue is bounded.** A mirror holds at most the limit of design.md
§9.3 in nodes above its breadcrumb, or in all, with no breadcrumb.

**M6. A mirror has one source.** Once a mirror has a `repository-uuid`, it
is that of the first sender, every other identity file and everything
ingested is that sender's, and nothing is written from a sender whose
`repository-uuid` differs (`{concept:initiation-order}`).

*(M7, M8 and M9 were retired; their numbers are not reused.)*

---

## 4. What is not an invariant

These may be false at any time, and nothing may rely on them:

- That `alive-after(L)`, or the alive-after set of any node, is completely
  present. (False in a source while node `L + 1` is unfinished, in a source
  rebuilt by an export at an older node (S3), after `discard`
  (design.md §8.16), and on a mirror whose HEAD
  stopped at an intermediate node, design.md §6.) What every repository holds
  is the Fenwick path of every present node (R7).
- That nothing dead lies at or below the breadcrumb, on a mirror. (Leftovers:
  R4.)
- That the newest node is trusted.
- Anything at all about what arrives through the pipe, until `receive` has
  checked it.
- That the newest node in a mirror has its full alive-after set. A transfer
  may have been cut off, the source may itself hold less (S3), or the sender
  may have left nodes out.
- That `breadcrumb/tmp`, `temporary-snapshot/`, `temporary-file/` or
  `pending-deletion/` is
  absent, empty or meaningful.
- That a node above HEAD was written by an honest sender.
- That the clock has not gone backwards.
- That the source's clock is right. (A slow one weakens quarantine; it breaks
  no invariant. design.md §5.1.)
