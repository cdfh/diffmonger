# diffmonger: design summary

The design in brief, and the place to begin reading it: what diffmonger is,
its concepts, its invariants by name, and a map of where each rule is
specified. The rules themselves are in [design.md](design.md) and
[cryptographic-design.md](cryptographic-design.md), and the invariants, in
full, in [repository-invariants.md](repository-invariants.md). Before
changing or relying on a rule, read its section there (§10 says which), and
search for the named concepts (§8) that the change touches.

This file adds no rule. Where it and design.md differ, design.md is right.

## 1. What diffmonger is

A backup system for snapshots of a dataset (ZFS first; a git driver is
expected). A **source** repository takes snapshots and stores each as a
**node**: a backend stream (`blob`) and its metadata (`id`), in a plain
directory, optionally encrypted. Nodes are thinned on a fixed schedule (the
tree, §2), so that after `n` snapshots a repository holds at most twice as many
nodes as `n` has binary digits, spread so that one survives within a
factor of two of any distance back.
A **mirror** receives the source's nodes over a two-way pipe and trusts them
only at a fixed rate (quarantine), so that a compromised source cannot make
it delete good backups. A **replica** is a plain copy of a repository on
storage that runs nothing, restored from only.

Everything is designed to be safe against interruption at any instant,
power loss included, and to recover by running the command again.

## 2. The tree

- **Node** `0, 1, 2, …`. Node 0 holds a full stream; node `k > 0` an
  incremental one from its **Fenwick parent** `k − LSB(k)`.
- **Fenwick path** of `n`: `n`, its parent, and so on to 0. Restoring `n`
  needs exactly these nodes.
- **Death point** `T(k) = k + 3·LSB(k)` (`time_of_demise()`); node 0 never
  dies.
- **alive-after(n)**: 0 and every `k ≤ n` with `T(k) > n`.
  **prune(n)**: every `k` with `T(k) = n`.
- **Properties 1–8** (design.md §1, "Properties of the tree"; checked in
  `test/node.cpp`): prune(n) avoids the Fenwick paths of `n` and `n − 1`;
  paths nest; alive-after sets are closed under Fenwick parents; pruning to
  an earlier alive-after set never deletes what a later node needs; dead
  stays dead; an intermediate alive-after set cannot be reassembled later;
  `|alive-after(n)| ≤ 2·bits(n)`; node distribution within a factor of two.
- Node numbers stay below `2^62` (`tree::max_node`); a repository holds
  nodes up to `2^62 − 2`.

## 3. A repository

A directory (design.md §2), recognised by `diffmonger-version` alone: two
UUIDs, the protocol version and the backend driver's identifier, written
last by `init` or `init-mirror` and never changed. Every other command
checks it first, before the lock, and refuses anything else (§4.0).

| Entry | In brief |
|---|---|
| `repository-uuid`, `initargs` | Identity; `initargs` holds `init`'s arguments, less `R`, with the identifiers of the two grammars (core's, driver's) they are written in |
| `keys/public`, `keys/<fingerprint>` | Public keys; key slots, each replaceable once by its tombstone |
| `snapshots/<n>/` | A node: `blob`, and `id` (number, timestamp `ts`, backend snapshot identifier, the backend's version text, sealed session key, `blob`'s BLAKE2b-256 checksum, the checksum of the parent's `id`) |
| `breadcrumb/cur` (`tmp`) | The only mutable record: `untrusted_begin = L + 1`, the time `A`, and a random tag, new at every write (`{concept:breadcrumb-tag}`) |
| `mirror-config` | `receive`'s parameters (the quarantine rate); the only file particular to a mirror |
| `incomplete-repository` | Present while an export into the repository is unfinished |
| `temporary-snapshot/`, `temporary-file/`, `pending-deletion/` | Scratch: never part of the repository's meaning |
| `user-data/` | The user's |

Everything is write-once except the breadcrumb, `mirror-config`, the scratch,
and a slot's one replacement by its tombstone. Deletion is only of whole
nodes, by pruning and by `discard`. Each node's `id` holds the checksum that
ends its Fenwick parent's `id`, so it vouches for its whole path, as a git
commit does (`{concept:id-chain}`). Every file diffmonger writes carries a
16-byte BLAKE2b checksum after its record (`{concept:file-checksum}`), except
`diffmonger-version` and `blob`. Every encoding is defined in
`src/Formats.hpp` with `Serialisation.hpp`; once coded, the code defines
the bytes and design.md keeps meaning, bounds and what is refused (§3).
Nothing read is trusted for an allocation. Each `id` holds what its backend
said of its own version when the node was made (for ZFS, `zfs --version`),
at most 64 KiB of text that only the driver understands, encrypted with
the repository, for the user who must one day rebuild the system that made
a node; diffmonger never acts on it, and only `dump-backend-versions`
reads it (`{concept:backend-version}`). A ZFS node's snapshot is named
`diffmonger-<node>-<tag>`, with the tag of the breadcrumb in place when it was
made (node 0: the repository's uuid). Only the next node's name can be
derived; every other is in its node's `id` alone. So `snapshot` adopts only
the snapshot of its own interrupted run, never one left from before a
`discard` or made under another repository's breadcrumb.

## 4. Trust: breadcrumb, HEAD, quarantine, pruning

- **Breadcrumb head `L`**: the most recently trusted node. **HEAD `H`**: `L`
  moved forward as far as the contents and quarantine allow, computed only
  by discovery.
- **Categories** relative to `L` and `H`: graduated (trusted), quarantined
  (`> H`), stale (`L < k ≤ H`, not alive at `H`), leftover (`≤ L`, not alive
  at `L`; mirror only, after an interrupted prune). With no breadcrumb,
  every present node is trusted and the highest is the head.
- **The breadcrumb** is authoritative, written always the same way
  (`tmp`, durable, rename, durable), never names a head that may be absent,
  and depends on the clock only through a cap. A damaged one stops every
  command; one whose head is missing stops the writers.
- **Quarantine** (§5.1), per node number, rate `m`:
  `E = max(A, now)`, `cutoff(N) = A + (N − L)·m`, passes iff
  `cutoff(N) ≤ E`; on a move to `H`, `A_new = max(cutoff(H), min(ts(H), E))`.
- **Discovery** (§5.2), pure, from one listing of `snapshots/`: the highest
  node above `L` that passes and has its whole Fenwick path.
- **Reading commands never evaluate quarantine**: they trust what the
  breadcrumb records.
- **Pruning on a mirror** (§6; `receive`, and `trust-all-and-prune` with
  `m = 0`): remove the scratch (`temporary-snapshot/`, `pending-deletion/`),
  so that a full filesystem has room for the breadcrumb; move the breadcrumb;
  then delete what is dead at `L` in decreasing order. **`snapshot`** instead deletes `prune(n)` and then
  writes the breadcrumb (with `m = 0`). Backend snapshots are destroyed only
  by `snapshot`, and by `discard` given the dataset, and only when the name
  holds the node's number and the GUID is the one stored.
- **`discard after=N`** (§8.16) drops every node above `N`, the same on every
  repository: the scratch is removed, the breadcrumb written (a new tag, even when the head
  does not move), then deletion in decreasing order. Given a source's dataset, which
  is optional, it destroys the dropped nodes' backend snapshots there;
  without it, those a dataset holds are harmless and the user's to destroy. It alone moves the breadcrumb back or deletes
  above HEAD, and a sender can never run it.
- **`{concept:honest-prefix}`**: reading commands use nothing from the
  lowest node whose `id` cannot be read upward; everything below it lists,
  restores and exports in full.

## 5. Rules for every command (design.md §4)

- **§4.0** the version check first; **§4.1** an exclusive `flock` on the repository directory
  for the whole run, readers included, held by backend children only; a
  command that has to wait for it says so on standard error, and only then;
  `nolock=true` for readers, `nolock=even-when-writing` for writers.
- **§4.2 interruption safety**: no cleanup code; one commit rename per node,
  in and out (`pending-deletion/`); everything before a commit is
  repeatable; recovery by ordering, not bookkeeping; the newest committed
  node always restorable; unexpected means do not mutate; at most one
  unfinished node in a source. **§4.3** lists the few earlier runs
  recognised explicitly.
- **§4.4 durability**: each ordering relied on is `fsync`ed before the next
  step depends on it, directories included; and a command that may write
  first syncs the directories, for what a killed run renamed and did not sync.
- **§4.5 exit status**: 0, 1, or 2 for a reading command stopped at an
  unreadable `id` (and `dump-backend-versions` at a text it cannot read); a
  bug aborts (134).
- **§4.6** `incomplete-repository` refuses every command but
  `snapshot-import`; **§4.7** descriptors 0–2 pointed at `/dev/null` if
  closed; **§4.8** `snapshot` and `snapshot-import` refuse a repository with
  `mirror-config`; **§4.9** the order of creation
  (`{concept:initiation-order}`).
- **§4.10** Linux 5.11+, local filesystems (`{concept:linux-specific}`);
  a backend whose snapshots and destroys are durable when its command
  returns (`{concept:durable-backend}`); `bash` for the `show-` commands
  (`{concept:requires-bash}`); `ssh`, and `sh` with a POSIX `printf` on
  the far side, for a companion (`{concept:requires-sh}`).
- **§4.11** a backend question has three answers (exists, absent, unknown);
  only the first two are acted on. **§4.12** every `zfs` runs through the
  driver's `zfs-cmd`; **§4.13** the driver's `raw`.
- **§4.15** every parameter naming a command has a companion, its name with
  `-ssh-args`, which runs it on another host through `ssh`, the words
  encoded so that the far side's login shell passes them unchanged and its
  `sh` decodes them with `printf` (`{concept:ssh-args}`); refused without
  its command; a failed command shows the command run. In the code, an
  immutable `ExternalCommand` of two kinds.
- **§4.14** one build per driver, `diffmonger-zfs`
  (`{concept:driver-per-build}`); a two-pass parser of its own grammar
  (docs/grammar.md); `R` and `nolock` are each command's; `help` is a
  subcommand the parser provides; pages in man(7) roff rendered by groff
  at build time (`{concept:roff-pages}`).

## 6. Commands (design.md §8)

| Command | § | In brief |
|---|---|---|
| `init` | 8.6 | Creates a source with `mkdir`; encryption keys on stdin; writes `diffmonger-version` last |
| `init-mirror` | 8.7 | Creates an empty mirror with its `mirror-config`; the first `receive` ties it to a source |
| `snapshot` | 8.1 | Refuses unless the newest node's backend snapshot is in the dataset, and unless the backend says its version (`ignore-version-failure=true` goes ahead, recording the failure); catches up node `L + 1`, takes node `L + 1`, commits, finishes it (prune, then breadcrumb); adopts its own snapshot left by an interrupted run |
| `send` | 8.9 | Syncs `snapshots/`, then streams identity, key entries and every node above the mirror's greatest |
| `receive` | 8.2, 9.2 | Ingests (checking everything), then prunes; the only command a sender may run on the mirror host |
| `list-nodes` | 8.3 | Table, or `show=` for scripts; three kinds of warning |
| `restore` | 8.4 | Leaves the dataset at `N`, and the repository unchanged; asks when nodes are above the breadcrumb (`node=latest`/`trusted`) |
| `export-repository`, `snapshot-import` | 8.5 | Replays the present nodes of `alive-after(N)` into a new repository and dataset; import receives (`{concept:import-receives}`), and records its own backend's version, asked before it receives; an interrupted export is redone, not resumed |
| `trust-all-and-prune` | 8.8 | Pruning with `m = 0`; never on a source with a live dataset |
| `show-init`, `set-mirror-config`, `show-mirror-config` | 8.10–8.12 | The stored arguments |
| `verify` | 8.15 | Checks every file and every state-only invariant, keyless; stops at the first problem; does not show that no node is missing (a copy is compared with its original) |
| `discard` | 8.16 | Drops every node above `after`; given a source's dataset, destroys their backend snapshots too. No passphrase |
| `dump-backend-versions` | 8.17 | Prints each node's backend version: a heading at the margin, the text indented and escaped, `(same as node M)` for the text last shown; needs the passphrase with encryption; a text that cannot be read is reported and the dump goes on, with status 2 |
| Key commands | 8.13, 8.14 | cryptographic-design.md §3, §4 |

## 7. Mirroring, encryption, threat model, recovery

- **Mirroring** (§9, all `{concept:mirror-streaming}`): either end starts
  the pipe; each sends `diffmonger-version`'s 32 bytes first; `receive`
  reports its identity and greatest node; then size-prefixed messages of at
  most 1 MiB (§9.6). Ingestion refuses any node not above everything held,
  malformed, without its Fenwick path, not made from the mirror's own version
  of its parent, with a decreasing timestamp, or whose
  `blob` does not match; and every node of a sender that is behind the mirror; what is committed is a prefix of what was sent. A
  limit of 1,000,000 nodes above the breadcrumb (§9.3).
- **Encryption** (cryptographic-design.md, whose §1 summarises its files and
  commands): a repository secret, from which a sealing key pair (X-Wing:
  X25519 with ML-KEM-768; each node's session key is sealed to it, and
  the node's backend version is encrypted under a key derived from the
  session key), a
  signing key pair (Ed25519; signs key slots) and a retirement key are
  derived. The secret with its public keys is the **repository key**, which
  `create-repository-key` makes and `init` reads. A **key slot** is the secret under one passphrase (its
  **sheet**, a word the user never meets) and a signed envelope; what the
  user keeps outside the repository is a copy of a whole slot; a
  **tombstone** retires a slot. A snapshot needs only `keys/public`;
  passphrases are used only on a trusted machine, by commands that change
  no repository. design.md §3.3 is all that design.md needs of it.
- **Threat model** (§12): the source may be compromised at any time; the
  defence is the mirror, assuming the sender can run only
  `diffmonger receive R=<mirror>` there. The attack is flooding; the defence
  is quarantine. The mirror host is trusted, never administered from the
  source, and the passphrase is never typed on either (what breaking these
  costs: §19). **Principles** (§11): when in doubt do not delete; do not
  mutate on the unexpected; robust by construction; no modes; no redundant
  state; failures visible; the repository leads and the dataset follows.
- **Recovery** (§17): after a loss, or an attack in which the passphrase
  cannot have become known, carry on from a copy of a mirror (`send` into it
  from any mirror further ahead, or `discard` back to the last good node;
  delete `mirror-config`, `trust-all-and-prune`, restore the head into a
  new dataset). If the passphrase may be known, export to a new repository.
  Two repositories of one identity that each made nodes above a common one
  have **parted**: the mirror may refuse the source, and `discard` is run
  on it. Going
  back on a live source: put the dataset back, then `discard`, there and on
  each mirror; the same when only the newest nodes' snapshots were destroyed
  (§17.3).

## 8. Named concepts

Each is tagged `{concept:name}` wherever something depends on it; search
for the tag before changing anything it covers.

| Concept | Defined | In brief |
|---|---|---|
| `mirror-streaming` | §1, §9 | Nodes enter a mirror only through `receive`, streamed by `send`, in increasing order |
| `mirror-differs-only-by-mirror-config` | §1 | A mirror is a source's layout plus `mirror-config` |
| `dir-listing-for-mirror` | §1 | Pruning lists `snapshots/` once and trusts it as exact |
| `dir-listing-for-snapshotting` | §1 | `snapshot` lists once to check the state, never to search |
| `honest-prefix` | §1 | Readers stop at the first unreadable `id`, working in full below it |
| `file-checksum` | §3 | Every file carries a 16-byte checksum |
| `id-chain` | §3.2 | A node's `id` names the version of its parent it was made from |
| `backend-version` | §3.2 | A node's `id` records what its backend said of its own version; opaque, bounded, encrypted with the repository, never acted on |
| `breadcrumb-tag` | §3.4 | Every write of the breadcrumb draws a random tag, which the next node's backend snapshot carries in its name |
| `initiation-order` | §4.9 | One order of creation for every command |
| `linux-specific` | §4.10 | What relies on Linux beyond POSIX |
| `durable-backend` | §4.10 | A backend snapshot created or destroyed is durable when its command returns |
| `requires-bash` | §4.10 | `show-init` and `show-mirror-config` quote with `bash` |
| `requires-sh` | §4.10 | A command run through `ssh` is decoded on the far side by `sh` and its `printf` |
| `driver-per-build` | §4.14 | One executable per backend driver |
| `ssh-args` | §4.15 | A command's `-ssh-args` companion runs it through `ssh`, its words encoded for any common login shell and decoded by `sh` |
| `roff-pages` | §4.14 | Help pages in man(7) roff, laid out by groff, or by `man` at a terminal |
| `import-receives` | §8.5 | Import creates every backend snapshot itself; export only reads |

## 9. Invariants by name

From [repository-invariants.md](repository-invariants.md), which states
each in full and what relies on it. Every step of every command keeps
every one, at every instant, whatever is interrupted.

Every repository:

- **R0** a repository says it is one (`diffmonger-version`).
- **R1** write-once (bar the breadcrumb, `mirror-config`, scratch, a slot's
  tombstone; removals only of whole nodes and of `incomplete-repository`).
- **R2** the breadcrumb is whole. **R3** it only moves forward (bar
  `discard`).
- **R4** nothing is added at or below the breadcrumb; what is dead there is
  a leftover, on its way out.
- **R5** the breadcrumb head is present and restorable.
- **R6** nothing above HEAD has any effect below it.
- **R7** every present node can be restored (its Fenwick path is present, and
  is the one it was made from).
- **R8** a node directory is never half-built.
- **R9** only diffmonger writes to `snapshots/`.
- **R10** reading needs nothing but the repository's own record.
- **R11** timestamps never decrease.
- **R12** a breadcrumb exists, except in four states before the first one.
- **R13** `repository-uuid` and `initargs` exist, except in a mirror with
  no source yet.
- **R14** the keys are the repository's own.

A source: **S1** at most one unfinished node, and it is `snapshot`'s; **S2** the breadcrumb head is
present; **S3** nothing dead is held; **S4** nothing is deleted before the
commit; **S5** the newest node and the one before it are restorable;
**S6** the dataset holds what the next snapshot needs; **S7** pruning orphans
no backend snapshot, and only an interrupted run's is adopted.

A mirror: **M1** deletion only follows quarantine; **M2** every node was
ingested whole and in order; **M3** an ingested node never changes; **M4**
ingesting is not trusting; **M5** the queue is bounded; **M6** a mirror has
one source.

Not invariants (§4 there): a complete alive-after set anywhere; no
leftovers on a mirror; the newest node being trusted; anything about what
arrives through the pipe; the scratch being absent or meaningful; the
clocks.

## 10. Where each rule is

**design.md** (Part I, protocol; Part II, design):

| § | Topic |
|---|---|
| 1 | Terms, categories of node, named concepts, properties of the tree |
| 2 | Repository layout |
| 3 | File formats, checksums; 3.1 `diffmonger-version`, `initargs`, grammars; 3.2 a node, `id`, the backend's version, the largest node; 3.3 keys (pointer); 3.4 the breadcrumb; 3.5 `mirror-config`; 3.6 `incomplete-repository` |
| 4.0–4.9 | Recognising a repository, locking, interruption safety, earlier runs, durability, exit status, incomplete repository, descriptors, mirrors filled only by `receive`, order of creation |
| 4.10–4.13 | System requirements; asking the backend; the `zfs` command; `raw` |
| 4.14 | Builds, the command line, `R` and `nolock`, help, pages shown through `man`, argument errors |
| 4.15 | Commands run through `ssh`: the `-ssh-args` companions, the remote command, a failed command's message |
| 5 | Discovery: 5.1 quarantine, 5.2 finding HEAD |
| 6 | Pruning |
| 8.1–8.17 | The commands (table in §6 above) |
| 9.1–9.6 | Mirroring: arrangement, ingestion, limit, what the user arranges, the stream's encoding |
| 10 | Outside diffmonger's control |
| 11, 12 | Principles; threat model |
| 16, 17, 19 | Deliberately not provided; recovering a source (after a loss, after an attack, going back); when §12's rules are broken |

**cryptographic-design.md**: §1 summary of files and commands; §2 keys,
sheets, slots, tombstones, the passphrase, encryption of `blob` and of the
backend's version; §3 the
commands that need a passphrase; §4 key slots in a repository; §5 keys in
`init`, `snapshot`, `restore`/`export-repository` and `receive`.

**The arguments** for each rule are in `design-justifications/`
(design-rationale.md, command-line-justifications.md,
cryptographic-justifications.md), pointed to from each rule by heading.
**How it is tested** is in [testing.md](testing.md), how to build it and run
the tests in [reproducing.md](reproducing.md), and what each command leaves
when it is interrupted in
[audits/interruption-safety/](audits/interruption-safety/README.md).
