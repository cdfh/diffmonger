# diffmonger: protocol and design specification

This document specifies how diffmonger behaves. Where the code does
anything else, the code is wrong. Encryption and keys are specified in
[cryptographic-design.md](cryptographic-design.md). What must hold at every
instant, whatever was interrupted, is collected in
[repository-invariants.md](repository-invariants.md).

- [Part I: Protocol](#part-i-protocol) says what a repository is, what is in
  it, and in what order each command changes it.
- [Part II: Design](#part-ii-design) gives the principles, the threat model,
  what is deliberately not provided, and the recovery procedure.

This document states the rules, not the arguments for them. The arguments are
in [design-justifications/design-rationale.md](design-justifications/design-rationale.md);
a reference of the form "design-rationale.md, “Heading”" points to a heading
there. Section numbers are not consecutive; nothing is missing where one is
skipped.

The user-facing introduction and usage are in [README.md](../README.md).

**Named concepts.** A design decision that much else depends on is given a
name, written `{concept:name}`, and every statement that depends on it carries
that tag. Searching for the tag finds everything that would have to be
reconsidered if the decision changed. There are eighteen:
`{concept:mirror-streaming}` (defined in §1, and §9),
`{concept:dir-listing-for-mirror}`,
`{concept:dir-listing-for-snapshotting}`,
`{concept:mirror-differs-only-by-mirror-config}` and
`{concept:honest-prefix}` (§1), `{concept:file-checksum}` (§3),
`{concept:id-chain}` and `{concept:backend-version}` (§3.2),
`{concept:breadcrumb-tag}` (§3.4),
`{concept:import-receives}` (§8.5),
`{concept:initiation-order}` (§4.9), `{concept:linux-specific}`,
`{concept:durable-backend}`, `{concept:requires-bash}` and
`{concept:requires-sh}` (§4.10), `{concept:driver-per-build}` and
`{concept:roff-pages}` (§4.14), and `{concept:ssh-args}` (§4.15).

**`diffmonger` in commands shown.** diffmonger is built once per backend
driver, as `diffmonger-<driver>` (`diffmonger-zfs` for ZFS), and each build
serves only repositories of its own driver (§4.14). A command shown here as
`diffmonger …` is run by the build for the repository's driver.

---

# Part I: Protocol

## 1. Terms

**Node.** A stored snapshot, identified by a number `0, 1, 2, …`. Node 0 holds
a full stream; every other node holds an incremental stream from its Fenwick
parent.

**LSB(k).** The lowest set bit of `k`.

**Fenwick parent.** For `k > 0`, the node `k − LSB(k)`.

**Fenwick path of n.** `n`, its parent, its parent's parent, and so on down to
0. Restoring node `n` needs exactly the nodes on its Fenwick path.

**Death point.** `T(k) = k + 3·LSB(k)` for `k > 0`. Node 0 never dies. Node `k`
is deleted when node `T(k)` is created.

**alive-after(n).** The nodes that should exist once node `n` exists:
node 0 and every `k` with `0 < k ≤ n` and `T(k) > n`.

**prune(n).** The nodes that die when `n` is created: every `k` with
`T(k) = n`.

**Breadcrumb.** The one mutable file in a repository, `breadcrumb/cur`. It
records which node was most recently trusted, and when (§3.4).

**Breadcrumb head (L).** The most recently trusted node according to the
breadcrumb: `untrusted_begin − 1`.

**HEAD (H).** The newest trusted node as computed by discovery (§5): the
breadcrumb head, moved forward as far as the repository's contents and the
quarantine allow.

**Present.** A node is present when its directory exists in `snapshots/`
(§3.2).

**Source, mirror, replica.** The three roles a copy of the data can have.

- A **source** is a repository that takes snapshots of a dataset.
- A **mirror** is a repository that holds a second copy of a source's nodes
  and decides for itself, by quarantine, when to trust and prune them. It is
  fed by `receive`, whose parameters are in the mirror's `mirror-config`
  (§3.5).
- A **replica** is a plain copy of a repository's files, kept somewhere that
  runs nothing (cloud file storage, say). It is only ever restored from.

Roles describe how a repository is used, not modes of the code. Every command
behaves the same on every repository; only `receive` reads `mirror-config`.
That the file exists is one state other commands check: a repository holding
it is filled only by `receive`, so the commands that add a node by other
means refuse it, and `discard` takes no dataset on it (§4.8, §8.16; §11,
principle 6). A copy of a mirror can
therefore be restored from anywhere, with or without that file.

**`{concept:mirror-differs-only-by-mirror-config}`.** A mirror's layout differs from a source's by
one file only, `mirror-config` (§2, §3.5). Everything else a mirror holds
has the meaning and format it has in a source, so deleting `mirror-config`
from a copy of a mirror leaves a repository that every command treats as a
source's (§17.1), and a copy of a mirror restores like one. While the file
exists, `snapshot` and `snapshot-import` refuse the repository (§4.8). A further file
particular to mirrors would have to be weighed everywhere this tag appears.

**`{concept:mirror-streaming}`.** Nodes enter a mirror's repository in one way
only: the sender's `send` streams them, over a two-way pipe, to the mirror's
own `receive`, which checks each one and commits it. `send` starts the pipe by
running a command it is given (`ssh`, `sudo -u`, or `diffmonger … receive`
itself). `receive` first tells `send` the greatest node it holds; `send` then
streams every node above that, in increasing order of node number. The sender
can run `receive` and nothing else on the mirror host (§9).

**Ingest.** A node is *ingested* when `receive` commits it to the mirror.
Ingesting is not trusting.

**Categories of node.** Every node directory falls into exactly one category,
relative to `L` and `H` (with `H ≥ L`). With no breadcrumb, `L` is taken to be
the highest present node (§3.4):

| Category | Definition | Treatment |
|---|---|---|
| Graduated | `k ≤ L` and `k ∈ alive-after(L)`, or `L < k ≤ H` and `k ∈ alive-after(H)` | Trusted. Listed, restorable. |
| Quarantined | `k > H` | Ingested, not yet trusted. Restorable only when named explicitly. |
| Stale | `L < k ≤ H` and `k ∉ alive-after(H)` | Superseded on the way to `H`. Deleted by pruning. |
| Leftover | `k ≤ L` and `k ∉ alive-after(L)` | Dead at the breadcrumb head; left by a mirror's prune that was interrupted after its breadcrumb write, or, before a mirror's first breadcrumb, by several first `receive`s each interrupted before its pruning (§3.4). Shown by `list-nodes` as such, never restored, deleted by the next prune (§6). |

Leftovers arise only on a mirror: its pruning routine writes the breadcrumb
before deleting (§6). Nothing is ever ingested at or below the breadcrumb
(`{concept:mirror-streaming}`), and in a source `snapshot` deletes before it
writes the breadcrumb (§8.1), so in a source there are none.

**`{concept:dir-listing-for-mirror}`.** The pruning routine (§6), run by
`receive` and `trust-all-and-prune`, lists `snapshots/` once per run and
trusts the listing as an exact record of the nodes present (R9). Discovery
takes its candidates from it (§5.2), and the deletion sweep finds leftovers
in it (§6). No second record of the nodes is kept.

**`{concept:dir-listing-for-snapshotting}`.** `snapshot` lists `snapshots/`
once, before it changes anything, and refuses unless the repository is in a
state it can carry on from (§8.1). The listing is a check, never a search:
the next node number is still `L + 1`, and what a prune deletes is still
`prune(n)` alone.

**Every present node can be restored.** Its whole Fenwick path is present, and
is the one it was made from (`{concept:id-chain}`, §3.2), at every instant, in
a source and in a mirror (repository-invariants.md R7). That, and not a full
alive-after set, is what every repository must hold: no command relies on a
node's alive-after set being present, in a source or in a mirror
(design-rationale.md, “Why HEAD needs only its Fenwick path”;
repository-invariants.md S3).

**`{concept:honest-prefix}`.** A node's `id` *cannot be read* when it does
not decode (§3.2), names another node, or holds a backend snapshot
identifier that the driver cannot decode. An honest sender never sends such
a node. Ingestion refuses an `id` that does not decode, but carries the
backend's identifier inside it, like the `blob`, unchecked: both are the
backend's, and a forged node may hold anything in them (§12). Nodes are
ingested in increasing order, so every node above the lowest present node
whose `id` cannot be read came from the sender after it misbehaved. The
reading commands therefore use nothing from there up: `list-nodes` lists
the nodes below it, names it, and exits 2 (§4.5, §8.3); `restore` and
`export-repository` of a node below it never read it, and work in full
(§8.4, §8.5). A node named explicitly is still the user's choice, above it
or not. Outside the threat model (a failing disk, an incomplete copy), the
same rule recovers what can be recovered. A command that changes the
repository fails on an `id` it cannot read, changing nothing (§4.2,
principle 7). On a mirror none decodes a backend identifier, and the only
`id`s above HEAD that one reads (the newest node's, by ingestion, §9.2; the
node HEAD moves to, by discovery, §5.2) are ones ingestion decoded.
A `blob` that cannot be restored is found only by restoring it (§8.4).
(Why: design-rationale.md, “Why reading commands stop at the first
unreadable `id`”.)

### Properties of the tree

These hold for all `n`. The protocol depends on them. Properties 1, 2, 3, 6
(its example), 7 and 8 are checked by brute force in `test/node.cpp` (no
exceptions up to `n = 2^28`), which also pins the code's `prune()` and
`alive_after()` to the definition `T(k) = k + 3·LSB(k)` given by
`time_of_demise()`. Properties 4 and 5 follow directly from the definition,
because a node's death point never changes. All eight are proved in
`design/proofs/Proofs.tex`, which also proves that `prune()` and `alive_after()`
compute what they are defined to; its Summary says which result proves
which property.

1. `prune(n)` contains no node on the Fenwick path of `n` or of `n − 1`.
2. The Fenwick path of `n`, without `n` itself, is contained in the Fenwick
   path of `n − 1`.
3. If node `C` is in `alive-after(m)`, every node on `C`'s Fenwick path is in
   `alive-after(m)`. So a repository that still holds a node holds everything
   needed to restore it.
4. If `k ≤ s < b` and `k ∈ alive-after(b)`, then `k ∈ alive-after(s)`. So
   pruning to `alive-after(s)` never deletes anything a later node `b` needs.
5. Once a node is dead it stays dead: if `k ∉ alive-after(m)` and `k ≤ m`,
   then `k ∉ alive-after(m′)` for every `m′ > m`.
6. `alive-after(c)` for an intermediate `c` cannot in general be assembled
   later. For example, 10 of the nodes alive at 8192 (such as 8191) are dead by
   10000. A full alive-after set is only obtainable for the newest node of a
   complete copy of a repository.
7. `alive-after(n)` holds at most twice as many nodes as `n` has binary digits.
8. **Node distribution.** For every `0 < d ≤ n`, some node of `alive-after(n)`
   lies in `[n − d, n − ⌊d/2⌋]`. So however far back one looks from the
   newest node, a node survives within a factor of two of that distance.

## 2. Repository layout

A repository is a directory:

| Entry | Written | Purpose |
|---|---|---|
| `diffmonger-version` | once, by `init` or `init-mirror`, last | Two UUIDs: the version of the diffmonger protocol the repository follows, and its backend driver's identifier. A directory without it is not a repository (§3.1, §4.0). |
| `repository-uuid` | once, by `init`; in a mirror by its first `receive` | Random identifier of this repository. |
| `initargs` | once, by `init`; in a mirror by its first `receive` | The arguments given to `init`, with the identifiers of the two grammars they are written in, the core's and the driver's (§3.1). |
| `keys/public` | once, by `init`; in a mirror by its first `receive` | The repository's public keys, when encryption is enabled (§3.3). |
| `keys/<fingerprint>` | once each, by `init` or `import-keyslot`; in a mirror by `receive`; replaced once, by its tombstone | A key slot, or, once it is retired, its tombstone (§3.3). |
| `user-data/` | by the user | Not used by diffmonger. |
| `snapshots/<node>/` | once each | One directory per node (§3.2). `<node>` is the node number in canonical decimal (no sign, no leading zeros). |
| `temporary-snapshot/` | scratch | Staging area for the node being built. Never part of the repository's meaning. |
| `temporary-file/` | scratch | Where a file is written before being renamed into place (a scratch write, §9.2): by `init` and `init-mirror`, for `diffmonger-version`; by `receive`, for `initargs`, `keys/public`, `repository-uuid`, and each key slot and tombstone; by `import-keyslot`, its slot; by `retire-keyslot`, its tombstone; by `set-mirror-config`, `mirror-config`. Emptied completely before each use. Never part of the repository's meaning. |
| `pending-deletion/` | scratch | Where a node directory is moved to be deleted (§4.2). Never part of the repository's meaning. |
| `breadcrumb/cur` | replaced | The breadcrumb: the only file that is ever changed after creation (§3.4). |
| `breadcrumb/tmp` | scratch | The next breadcrumb while it is being written (§3.4). Never read. |
| `mirror-config` | by `init-mirror`; replaced by `set-mirror-config` | The parameters of `receive` (§3.5). Read by no other command but `show-mirror-config`. |
| `incomplete-repository` | by `snapshot-import` of an export's first node; removed by the import of its last | Present while an export into this repository has not finished, or was interrupted (§3.6, §4.6, §8.5). Every command except `snapshot-import` refuses the repository while it exists. |

Everything except `breadcrumb/`, `mirror-config`, `incomplete-repository`,
`temporary-snapshot/`, `temporary-file/` and `pending-deletion/` is created once and never
modified, except that a key slot is replaced, once, by its tombstone (§3.3).
Deletion happens only by pruning (§6, §8.1) and by `discard` (§8.16), and only
to whole nodes. A node number that `discard` has dropped may be used again, for
another node.

In a mirror, `repository-uuid`, `initargs` and `keys/public` are copies of
the source's, written by the first `receive` (§8.7, §9.2), and the rest of
`keys/` and `snapshots/` are filled by ingestion (§9). A mirror therefore has the layout of an ordinary
repository, and so does a replica of it, which is what lets `restore` work on
either (`{concept:mirror-differs-only-by-mirror-config}`).

Any other entry is ignored: it is never read, listed, trusted or deleted.

## 3. File formats

**Where a format is defined.** Each encoding, of a file or of a message
between two commands (§8.5, §9.6), has one definition. While the code does
not have it, this document defines it completely. Once the code has it, the
code defines its bytes, and must be written so that the format can be read
from it; this document then keeps what each field means, its bounds, what
is refused, and whatever an argument depends on (which bytes are hashed,
signed or authenticated), and names the code that encodes it. Where this
document and the code differ, the code is brought into line. The code
encodes with `Serialisation.hpp` (`libs/util`), extended where a format
needs it, and every encoding diffmonger defines is in one header,
`src/Formats.hpp`: each record's type, its codec, and a comment giving its
fields in the types below, free of I/O and of cryptography. An encoding
private to a backend driver (for ZFS, the snapshot identifier in `id`)
belongs to that driver; this document says only what it holds.

The formats are written in these types, which are the encodings of
`Serialisation.hpp`:

| Type | Encoding |
|---|---|
| `u8`, `u32`, `u64` | 1, 4 or 8 bytes, unsigned, little-endian |
| `i64` | 8 bytes, two's complement, little-endian |
| `uuid` | 16 bytes, in the order its hex digits are written (RFC 9562) |
| `bytes[n]` | exactly `n` bytes, with no length |
| `bytes` | a `u32` length, then that many bytes |
| `bytes<u8>` | a `u8` length, then that many bytes |
| `list(T)` | a `u32` count, then that many `T` |
| `optional(T)` | a byte 0, for none; or a byte 1, then a `T`. Any other first byte is malformed |

A file or message is malformed unless it decodes exactly, with nothing left
over. A length or count read is never trusted for an allocation: one larger
than the bytes left is malformed. A length or count too large for its type
is refused when encoding. A `u32` is ample for every length here: the only
large thing diffmonger moves, a `blob`, is copied as a stream, never
encoded, and its length in a message (§9.6) is a `u64` field of its own.
A file is read only up to the most its format allows, and one larger is
refused unread: a fixed-size file at its size, a key entry or a file given
as a key slot at the largest slot, and an `id`, `initargs`, `mirror-config` or
`incomplete-repository` at the bound on a message of the stream, 1 MiB
(§9.6), since an `id` and `initargs` reach a mirror in one message
(`repositoryFileMaxSize`, `src/Formats.hpp`); each with its checksum
(below).

**`{concept:file-checksum}`. Every file carries a checksum.** A file that
diffmonger writes holds its record, as the formats here define it,
followed by the record's checksum: its BLAKE2b hash with a 16-byte output
(libsodium's `crypto_generichash`), `bytes[16]`, the hash of `blob`'s
checksum (§3.2) with a shorter output. This holds for every file of a repository and for a copy of a key slot
(cryptographic-design.md §2), with two exceptions: `diffmonger-version`,
whose format must outlast every other (§3.1, §4.0) and which is compared
with known 128-bit identifiers, as strong a check; and `blob`, whose
checksum is in its `id`. A file is read whole, and
its checksum checked and removed before its record is decoded; a file whose
checksum does not match is malformed, as one that does not decode is, and
is treated as such wherever this document says what a malformed file does.
Every size given here is a record's, the file being 16 bytes longer. A
message between two diffmonger processes is not a file: the stream (§9.6)
and an export (§8.5) carry records without a checksum, and a command that
stores a record it was given writes the checksum itself. Everything the
key commands write, to a file or to standard output, is a file
(cryptographic-design.md §1.1), so a slot that `create-keyslot` writes can
be kept and given where a slot file is taken. The checksum guards against accidental damage only: whoever can
write a file can compute its checksum. One implementation writes and checks
it (`src/FileChecksum.hpp`), where files are written and read, so that no
record carries it as a field. (Why: design-rationale.md, “Why every file
carries a checksum”.)

Every file diffmonger creates in a repository is created with mode 0666,
and every directory with 0777: the umask decides the rest (`newFileMode`,
`src/sysutil-extra.hpp`). The one file it creates outside any repository,
a copy of a key slot (`keyslot-copy=`), is the secret under one
passphrase, and is 0600 (cryptographic-design.md §3).

### 3.1 `diffmonger-version`, `initargs` and `repository-uuid`

A repository carries the identifiers of four protocols, two in
`diffmonger-version` and two in `initargs`. They are separate concepts, each
changes without the others, and each is checked by the part of diffmonger it
belongs to. Every one names a version of a protocol, never of an
implementation.

**The protocol version and the driver's identifier**, in
`diffmonger-version`, which holds exactly 32 bytes: two UUIDs, each in the
order its hex digits are written (RFC 9562): binary, like `repository-uuid`
and the identifiers in `initargs` (design-rationale.md, “Why
`diffmonger-version` is binary”).

- The first names the version of the protocol described in this document:
  the layout, the file formats and the rules. The current version is
  `7f322153-359e-40e3-a973-424d52197d12`.
- The second names the repository's backend driver and the version of its
  part of the protocol: its encodings, of the snapshot identifier in `id`
  and of what `blob` holds (§3.2). For ZFS it is
  `e37cfbbe-3516-af29-f426-7ec1df50c161`.

A change to the protocol gets a new first UUID; a change to a driver's part
a new second one, for that driver alone. The file is written by `init` or
`init-mirror`, last, with the pair of the build that runs it, and never
changes. It is checked first, by every command (§4.0), and the pair begins
the stream between `send` and `receive` in each direction (§9.6)
(`{concept:driver-per-build}`; design-rationale.md, “Why
`diffmonger-version` names the driver”).

**The argument grammars**, in `initargs`. `initargs` holds two 16-byte
identifiers followed by the list of arguments that were given to `init`, in
their original command-line form, less those of `R` (§4.14): `uuid`,
`uuid`, then `list(bytes)` (`InitArgs`, `src/Formats.hpp`). The parser
leaves them out: its filter (`Parser::filter()`) reads the command line by
the grammar, as its first pass does, and drops the elements of the
parameters it is given, each named by its path (`diffmonger-zfs`, `init`,
`R`); every other element is kept, unchanged and in order. Nothing is
converted: what is kept is what was typed, so `show-init` prints it back. They name the grammars those arguments are
written in, so that a later diffmonger knows how to parse them:

- the first, the core's grammar: the syntax of the command line
  (docs/grammar.md) and the core's parameters of `init` (`encryption`). The
  current one is `8d76c74f-606f-7add-0a29-efd4c28669c1`;
- the second, the driver's grammar: the driver's parameters of `init` (for
  ZFS, `raw`, §4.13). The ZFS driver's current one is
  `45ef5f45-8091-40f1-90af-bcae88e781e8`.

The grammars belong to the command-line interface, not to the repository
protocol: if the command line changes, the stored arguments are in an old
grammar, but nothing else about the repository has changed. Each changes on
its own: a parameter added to one driver's `init` is a new grammar
identifier for that driver, and touches neither the core's nor any other
driver's. They are checked by the commands that parse the stored
arguments, after the protocol check, which parse them with the core's
parameter definitions of the first grammar and the driver's of the second,
declared together on one command; a name in both is refused when that
command is built. diffmonger keeps the parsers of a few earlier grammars,
to read the `initargs` and `mirror-config` (§3.5) they wrote.

A change of grammar therefore touches only `initargs` (a newer diffmonger
either keeps the old parser or the stored arguments are rewritten by a
migration tool), and a change of protocol touches only `diffmonger-version`.
(Why: design-rationale.md, “Why the grammar has identifiers of its own”.)

The arguments fix the repository's parameters for its lifetime: whether
encryption is enabled, and the driver's `init` parameters (for ZFS, `raw`).
The driver itself is not among them: `diffmonger-version` names it. To
change them, export to a new repository. The quarantine rate is not among
them: it belongs to a mirror, not to the source (§3.5).

The backend driver's other parameters, its run parameters, are given with
each command that uses the backend (`snapshot`, `snapshot-import`,
`restore`, and `discard`, which takes only some), declared on it by the build's driver like any other parameter
(§4.14), and are not kept: they say what the command acts on and how the
backend is reached on the host it runs on, which another run, a restore on
another host say, may need to change. No grammar identifier covers them.
For ZFS they are `dataset`, `receive-args`, `initial-receive-args` and
`zfs-cmd`, the command run as `zfs` (§4.12). (Why: design-rationale.md, “Why
the `zfs` command is given with each command”.)

`repository-uuid` holds 16 random bytes.

### 3.2 A node

`snapshots/<node>/` contains:

| File | Content |
|---|---|
| `blob` | The backend's stream for this node (for ZFS, the output of `zfs send`, raw if the repository is, §4.13), encrypted if the repository uses encryption. |
| `id` | (`NodeEntry`, `src/Formats.hpp`.) Node number (`u64`); timestamp (`i64`, nanoseconds since the Unix epoch), written as `ts(N)`; the backend's snapshot identifier (`bytes`, in the driver's own encoding); the backend's version text (`bytes`: at most 64 KiB of text, encrypted if the repository uses encryption; `{concept:backend-version}`, below); the node's session key sealed to the repository's sealing public key (`optional(bytes[1120])`, present exactly when encryption is enabled, §3.3); the checksum of `blob` (`bytes[32]`); the checksum that ends the `id` file of the node's Fenwick parent (`optional(bytes[16])`, present exactly when the node is not node 0; `{concept:id-chain}`, below). |

For the ZFS driver the snapshot identifier holds the ZFS snapshot's GUID
and its name; its encoding is the driver's (`src/drivers/zfs/ZfsDriver.cpp`), in the
version that the driver's identifier in `diffmonger-version` names (§3.1).
The name is always

```
diffmonger-<node>-<tag>
```

where `<tag>` is the tag of the breadcrumb in place when the snapshot is
taken or received (§3.4, `{concept:breadcrumb-tag}`), as 32 hex digits. Node
0 is made before there is a breadcrumb, and its tag is the repository's uuid,
written the same way. The **derived name** is this name for the node about to
be made, which the breadcrumb gives. For any other node the name is in its
`id` and nowhere else: it cannot be worked out from the node's number.

A node's timestamp is never earlier than the timestamp of the node before it:
`snapshot` takes `max(now, ts(L))`, reading `ts(L)` from the breadcrumb head's
`id` (§8.1). When the clock has gone backwards, the earlier timestamp is
reused. So timestamps never decrease from node to node, even
across a change of clock. That is an invariant of every repository
(repository-invariants.md R11): there is never a reason for a timestamp to
decrease, so a node that would break it is refused, by `snapshot-import`
(§8.5) and by ingestion (§9.2), as a node without its Fenwick path is.

**The checksum** is a cryptographic hash of the bytes of `blob` exactly as
stored, so of the ciphertext when encryption is enabled; it can be checked
without any key. It is computed while the blob is written (§8.1). `receive`
checks it before committing a node to a mirror (§9.2). It is never checked
when computing HEAD (design-rationale.md, “Completeness and integrity”).
Nothing depends on it for robustness: under `{concept:mirror-streaming}` the
framing of the stream tells a complete node from a partial one. It is kept as
a further check. The
hash is BLAKE2b with a 32-byte output (libsodium's `crypto_generichash`).

**`{concept:id-chain}`. A node names the version of its parent it was made
from.** The `id` of every node but node 0 holds the checksum that ends its
Fenwick parent's `id` file (`{concept:file-checksum}`, §3), which `snapshot`
(§8.1) and `snapshot-import` (§8.5) take from the parent in the repository
they add the node to. The parent's checksum covers the parent's own such
field, so this one checksum vouches for the node's whole Fenwick path, as a
commit's hash does in git. A node *belongs with* its parent when the
parent's `id` ends with the checksum the node holds. In a repository every
node does (repository-invariants.md R7): `receive` refuses one that does not
(§9.2), and no file of a node ever changes. Two copies of one repository that
have parted (§17) hold different nodes under one number, and this is what
tells them apart. `verify`, `restore` and `export-repository` check it for
the nodes they read; a node that does not belong with its parent can be only
the work of outside interference (two copies mixed by hand, say), and they
fail. It guards against mistakes, not forgery: whoever controls a sender can
send nodes that do not restore in any case (§12). (Why: design-rationale.md,
“Why a node names its parent's version”.)

**`{concept:backend-version}`. A node records what its backend said of
itself.** Each `id` holds a text, the *backend's version*, which the backend
driver gathers when the node is made: for ZFS, the output of
`zfs --version`, which gives the version of the tools and of the kernel
module. It is there so that, if a later version of the backend ever fails to
restore a node, the user can see which version made it and build such a
system again. It is for people: diffmonger never reads it, compares it or
acts on it, and no command warns when it changes. To everything but the
driver it is opaque bytes, so a driver can gather more without a change of
format; it cannot depend on the dataset, which need not exist when it is
asked for (§8.5).

- **One copy in each node,** in its `id`, so that it is checksummed,
  committed, sent to a mirror (§9.6) and pruned with its node, by what
  exists for `id`.
- **At most 64 KiB of text** (`NodeEntry::maxBackendVersionSize`). The
  command that makes a node cuts a longer text to that, marking the cut
  (§8.1), and an `id` holding more is malformed (below), so a mirror
  refuses it (§9.2). A repository may hold a million such `id`s that a
  compromised sender wrote (§9.3), so no reading command keeps the text of
  more than one node in memory.
- **Encrypted if the repository uses encryption,** in one piece, under a
  key derived from the node's session key, so with nothing but
  `keys/public` (cryptographic-design.md §2); the field is then the text
  and a 16-byte tag. A version can say much about a system. Without
  encryption it is stored as it is, as `blob` is. Whether it is encrypted
  follows from the session key's presence, as for `blob`.
- **Nothing derived from the text is stored in clear,** such as a hash of
  it to show where it changes: there are few versions of a backend, so a
  hash would give the text to whoever holds the repository.
- **`snapshot` and `snapshot-import` fill it in** (§8.1, §8.5), each with
  what its own backend says when it runs; `dump-backend-versions` (§8.17)
  prints it, and is the one command that reads it.

(Why: design-rationale.md, “Why a node records its backend's version”.)

**Malformed `id`.** An `id` whose checksum does not match (§3), that cannot
be parsed, that has bytes left over, that has a parent's checksum in node 0
or none in another node, that holds a backend's version of more than 64 KiB
(or, with a session key, one shorter than its tag),
or that names a different node number from its directory, is malformed.
Parsing never trusts a length it has read: a length larger than the file is
malformed, not a reason to allocate. A malformed `id` must never crash a
command, and is never skipped silently. It affects only a command that
reads it, and each command reads only the `id`s it needs: those of the
nodes it restores, exports, prunes, discards or lists, of the breadcrumb
head, of the newest node, and of the parent of a node it adds. A
command that changes the repository and reads it fails, changing nothing;
a reading command that reads it uses nothing from that node up, and
everything below it stays listable, restorable and exportable
(`{concept:honest-prefix}`).

**Present.** A node is present when its directory exists in `snapshots/`.
Every node directory holds a complete node, because a node only ever enters
`snapshots/` by the commit rename of §4.2: in a source from `snapshot` or
`snapshot-import`, and in a mirror from `receive`,
`{concept:mirror-streaming}`; and it leaves only by
a single rename to `pending-deletion/` (§4.2). There is no partly deleted node
directory.

The size of `blob` is deliberately not recorded (design-rationale.md, “Not
recording the blob's size”).

**The largest node.** The tree is defined for node numbers up to
`2^62 − 1` (`tree::max_node`, `src/diffmonger.hpp`), below which `T(k)`
fits in 64 bits. A larger number is not a node: an `id` or a message
holding one is malformed, and a directory in `snapshots/` named by one is
ignored (§5.2). A repository holds nodes up to `2^62 − 2`: the breadcrumb
records one more than its head (§3.4), which must itself be a node number,
so ingestion refuses node `2^62 − 1` (§9.2). `snapshot` would reach it only
after `2^62` snapshots. (Why: design-rationale.md, “Why a repository stops
below the tree's limit”.)

### 3.3 Keys and encryption
Keys, key slots and the encryption of `blob` are defined in
[cryptographic-design.md](cryptographic-design.md), which has the
commands that handle them and what the other commands do with them.
Nothing else in this document depends on how they work. What it needs:
an encrypted repository has its public keys in `keys/public` and its key
slots and tombstones in `keys/`; each node's `id` carries the node's
session key sealed to `keys/public`; and taking a snapshot needs only
`keys/public`, never a passphrase.

### 3.4 The breadcrumb

`breadcrumb/cur`, a 32-byte record and its checksum (§3) (`Breadcrumb`,
`src/Formats.hpp`):

| Field | Type | Meaning |
|---|---|---|
| `untrusted_begin` | u64 | One more than the breadcrumb head `L`. |
| `last_trusted_node_authorised_at` (`A`) | i64 ns | The time from which quarantine counts (§5.1). Never decreases from one breadcrumb to the next. |
| `tag` | bytes[16] | Random, and new at every write (`{concept:breadcrumb-tag}`, below). |

Rules:

- The breadcrumb is **authoritative**. It is the only record of which nodes
  have passed quarantine, and that cannot be reconstructed from the nodes
  themselves (design-rationale.md, “Why the breadcrumb is authoritative”).
- It is replaced **atomically**, and always in the same way, by every command
  that writes it:
  1. remove `breadcrumb/tmp` if it exists, and create it afresh;
  2. write the new breadcrumb to it and make it durable;
  3. rename it to `breadcrumb/cur`, and make the rename durable.

  A reader sees either the old breadcrumb or the new one, never a partial one.
- **`breadcrumb/tmp` is never read.** One left by an interrupted run, or put
  there by anything else, means nothing and is replaced. There is no other
  staging file: no record is kept of a breadcrumb that is "about to be"
  written (design-rationale.md, “Why there is no staged breadcrumb”).
- **Every write draws a new tag** (`{concept:breadcrumb-tag}`): 16 random
  bytes, whichever command writes, and whether or not the head moves. Nothing
  clears a tag, checks that it is fresh, or compares it with another. Its
  one use is in the name of the backend snapshot of the next node made
  (§3.2). The breadcrumb for head `L` is in place from when node `L` is
  finished until the next node is, and its tag says which attempt at that
  node a backend snapshot belongs to. So `snapshot` adopts only a snapshot
  taken while the breadcrumb it reads was in place (§8.1): never one left
  from before a `discard` (§8.16), nor one made under another repository's
  breadcrumb. (Why: design-rationale.md, “Why the breadcrumb holds a tag”.)
- **It never names a head that may be absent.** It is written only once its
  new head is present, durably, with its whole Fenwick path, and nothing is
  ever deleted that would make the head absent while the breadcrumb names it.
  `snapshot` writes it after its one-step deletions, which cannot touch the
  head (§8.1). The pruning routine writes it before its deletions, which may
  include the old head (§6), and so does `discard` (§8.16). So the breadcrumb
  head is always present.
- **Its head moves only forward,** except by `discard`, which moves it back to
  the newest node it keeps (§8.16).
- **Apart from the tag, its content depends on the current time only through
  a cap.** It is
  computed from the previous breadcrumb and the files of the new head node
  (§5.1, §8.1), except that a head timestamp later than the present is
  capped at the present when computing `A`. A run that repeats an
  interrupted write therefore writes the same `untrusted_begin`, an `A`
  that is the same or later, and a tag of its own. Either `A` is safe: any
  `A` between the end of
  the budget used and the present keeps every rule of §5.1, and a later one is
  more cautious. So is either tag: the tag of a write that did not finish was
  never in place, so no backend snapshot carries it.
- It is first written by the first `snapshot` or `snapshot-import` in a
  source, and by the first pruning in a mirror (the first `receive` or
  `trust-all-and-prune`), not by `init` or `init-mirror`.
- It belongs to its repository directory. One repository never reads another's
  breadcrumb.
- **No breadcrumb.** Once written, the breadcrumb is never removed, so a
  repository lacks one only before its first breadcrumb write, in the states
  listed by repository-invariants.md R12: no node at all; a source holding
  node 0 alone, its first `snapshot` interrupted between the commit and the
  breadcrumb write; a mirror holding what its first `receive` or `receive`s
  ingested, interrupted before their pruning wrote the breadcrumb (and the
  destination of an unfinished export, which every command but
  `snapshot-import` refuses, §4.6). With no breadcrumb, every present node is
  trusted: the reading commands and the pruning routine take the highest
  present node as the head, and the pruning routine writes the breadcrumb for
  it (§5.1, §6). Quarantine applies from then on (design-rationale.md, “No
  breadcrumb means everything is trusted”). `snapshot` finishes a lone node 0
  as it finishes any node `L + 1` (§8.1).
- Ingestion never writes the breadcrumb. Ingesting a node is not trusting it
  (§9).
- **Breadcrumb whose head node is not present, or whose `id` cannot be
  read.** diffmonger never leaves this state, so it means something outside
  diffmonger changed the repository, or a copy is incomplete. The pruning
  routine and `snapshot` change nothing and fail. Reading commands still
  work where they do not need the head: they fail only where they would
  have used it, naming the nodes that can be restored (§8).
- **A damaged breadcrumb: a `breadcrumb/cur` that is not the size of its
  record and checksum, whose checksum does not match, or whose
  `untrusted_begin` is 0 (every breadcrumb names a head) or above the
  largest node number (§3.2)**. diffmonger never
  leaves this state either (design-rationale.md, “Why a damaged breadcrumb
  stops every command”). Without the head nothing says which nodes are
  trusted, so every command that opens the repository fails, readers
  included, changing nothing. Its message says that on a copy used only to
  restore from, never on a live mirror, removing `breadcrumb/cur` makes
  every node trusted, the highest taken as the head (above), after which
  the node to restore is named with `node=`.

### 3.5 The mirror configuration

`mirror-config` holds the parameters of `receive`. No other command reads
it, except `show-mirror-config`, which prints it (§8.12). It is the only
file particular to a mirror
(`{concept:mirror-differs-only-by-mirror-config}`). It holds one setting:

| Setting | Meaning |
|---|---|
| `min-duration-between-snapshots` | The quarantine rate (§5.1). There is no default. |

**Format.** The 16-byte identifier of the core's argument grammar (§3.1),
then the arguments as given to `init-mirror` or `set-mirror-config` (for
example `min-duration-between-snapshots=1h`): every element of the command
line after the command's name, unchanged and in order, less those of `R`
and `nolock`, which the parser's filter drops as for `initargs` (§3.1):
`uuid`, then `list(bytes)`
(`MirrorConfig`, `src/Formats.hpp`). There is no driver's grammar:
`init-mirror`'s parameters are the core's.
`receive` parses them with the parameter definitions of `init-mirror`, so
the file accepts exactly what the command accepts. A duration is a
non-negative decimal integer followed by `s`, `m`, `h`, `d` or `w`
(seconds to weeks); one too long for the signed 64-bit count of
nanoseconds in which discovery works (about 292 years) is refused. If the identifier is not
one this build knows, or the arguments do not parse, `receive` fails,
changing nothing.

**Who writes it.** `init-mirror` writes it (§8.7), and `set-mirror-config`
replaces it whole (§8.11). It is not edited by hand: an editor takes no
lock, so `receive` could read a file half-written, and a value cut short
can still parse (`10h` as `1h`).

It belongs to the mirror and not to the source, because one source may feed
several mirrors, and because the rate is the one setting that may need to
change during a repository's life (design-rationale.md, “Choosing the rate”).
The sender cannot reach the file.

### 3.6 `incomplete-repository`

The node `N` that the export runs up to (`u64`), then the name of the
dataset that import receives into (`bytes`) (`IncompleteRepository`,
`src/Formats.hpp`). Written once, by the import
of node 0, before its receive (§8.5). Only `snapshot-import` reads the
content: every other command refuses on the file's existence alone,
whatever it holds, so a partly written file is refused like a complete one
(§4.6). The dataset is there only for the message.

## 4. Rules that apply to every command

### 4.0 Recognising a repository

diffmonger deletes directories. It must never do so anywhere but in a
diffmonger repository, including when it is pointed at the wrong directory by
mistake.

Every command except `init` and `init-mirror` therefore begins by reading
`diffmonger-version`.
If the file is missing, or its content is not exactly a pair this build of
diffmonger knows (a protocol version it knows, then its own driver's
identifier, §3.1), the command refuses and changes nothing. This check comes
before everything else: before the lock is taken, and before any file is
created, read for its meaning, or removed.

The check is on the exact content, not on the file merely existing, so that a
directory which happens to contain a file of that name is still refused. An
unknown UUID is refused in the same way as a missing file: a repository
written by a newer protocol is not something an older diffmonger may touch.
A known protocol with another driver's identifier is the repository of
another build (`{concept:driver-per-build}`, §4.14): the command refuses it
in the same way, naming that build ("a diffmonger-git repository: use
diffmonger-git"), from a table of the drivers' identifiers and names that
every build carries. An identifier in no row is refused as an unknown
driver, or an unknown version of this build's driver.

`init` and `init-mirror` create the file, last (§8.6, §8.7). Each refuses a
directory that is not empty, so neither can turn an existing directory into a
repository.

This is the only test of whether a directory is a repository. The grammar
identifiers inside `initargs` (§3.1) are a different thing, and are checked
later and only by the commands that need the stored arguments.

### 4.1 Locking

Every command that opens a repository takes an exclusive lock for its whole
run, waiting if another command holds it. `init` and `init-mirror`, which
create one, take none (below).

**The lock is `flock(LOCK_EX)` on the repository directory**, opened
read-only (`O_RDONLY | O_DIRECTORY`, close-on-exec), waiting for any holder.
It is released when the processes holding it die, even by `SIGKILL`, and it
belongs to the open file description, not to the process. It needs no write
access and no file of its own, so a repository that can only be read (a
read-only mount, a ZFS snapshot of its filesystem, another user's) is
locked like any other. (Why: design-rationale.md, “Why `flock` on the
repository directory”.)

- `init` and `init-mirror` do not take the lock. They need none: they
  create the repository directory itself with `mkdir`, so two of them
  cannot build the same repository (§8.6), and every other command refuses
  the directory until `diffmonger-version` exists (§4.0).
- Every other command opens the directory for the lock only after the
  protocol version check (§4.0). Taking the lock creates and changes
  nothing.

**A command that has to wait says so.** The lock is asked for without
waiting first (`LOCK_EX | LOCK_NB`). Only when another holds it
(`EWOULDBLOCK`) does the command write one line to standard error, and then
wait (`LOCK_EX`). The line begins with the command's name, names the
repository, and says what can be holding the lock: another diffmonger
command, or a backend command that one left running (below, “Which child
processes hold the lock”). It does not say which process is. A command that
finds the lock free says nothing, so the line always means a wait; when the
holder lets go between the two calls, the wait is over at once. Nothing is
said when the lock is taken, and with `nolock` nothing is asked for or said.
The standard error of the command that starts the other end of a session is
passed through (§8.9), so a `send` kept waiting by a mirror's lock shows the
line of the `receive` that waits for it.
(Why: design-rationale.md, “Why a command that waits for the lock says so”.)

**Which child processes hold the lock.** The lock's descriptor is opened
close-on-exec, so by default no child process inherits it. Every backend
command (for ZFS, every `zfs` command: `zfs snapshot`, `zfs destroy`,
`zfs send`, `zfs receive`, and the lookups `zfs get`, `zfs list` and
`zfs version`) keeps the descriptor across `exec`, so it holds the same
lock; for ZFS that is the command given as the driver's `zfs-cmd`, run in
`zfs`'s place (§4.12). No other child does: not the command given as `cmd=` to
diffmonger `send` or diffmonger `receive` (`ssh`, `sudo`,
`diffmonger … receive`), not the command given as `cmd=` to diffmonger
`export-repository` (normally `diffmonger … snapshot-import`, which locks its
own repository), and not `snapshot-import`'s `after-initial-receive`
(§8.5 step 4).

(Why: design-rationale.md, “Which processes hold the lock”.)

**How a `zfs` command keeps it.** In the child, after the fork and before
`exec`, close-on-exec is cleared on the inherited lock descriptor. The parent
never holds a descriptor for the lock without close-on-exec, so no child can
inherit the lock unless it is started as a backend command: the rule is
enforced where the child is started, not by remembering to close something.
Clearing the flag in the child changes only the child's descriptor table, not
the parent's. A command with no lock descriptor (`init`, `init-mirror`, or any
command run with `nolock`) passes nothing. The flag is cleared with a raw
`fcntl(fd, F_SETFD, 0)` on a descriptor number taken before the fork: the
child runs only raw system calls between the fork and `exec`, since `FdOwner`
methods can throw. If the lock descriptor is one of 0–2, which the child
overwrites, the child keeps a copy of it numbered 3 or above instead; the copy
shares the open file description, and so the lock. (In the code, the lock is
passed as a `RepositoryLock` to each backend driver method that starts a
process, and reaches `systemvp3()` as `std::span<FdOwner const> inherit`.)
diffmonger has no threads, so nothing else can fork
while the child is between the fork and `exec`. More generally, no child
receives any descriptor above 2 except, for backend commands, the lock: the
child marks every descriptor from 3 up close-on-exec (`close_range`) before
clearing the flag on the lock, so even a descriptor diffmonger did not open
itself (one left open by its own parent) reaches no child. diffmonger
therefore needs Linux 5.11 or later (`{concept:linux-specific}`); on an older kernel every command that
runs a child fails.

**Starting children.** A child is started with `fork` and `execvp`; a
failure to `exec` is reported to the parent through a close-on-exec pipe,
as its `errno`, and the command fails. The thread that starts a child
streaming to or from diffmonger (a send, a receive) handles the stream
itself, encrypting or decrypting it, and waits for the child after: so it
closes its end of the pipe before it waits. Nothing kills a child; a
caller that waits while still holding its end hangs. (Why:
design-rationale.md, “Why diffmonger has no threads”, “Why a child is never
killed”.) diffmonger ignores `SIGPIPE`, so that a write to a pipe whose
reader has gone fails with `EPIPE` and is reported, rather than ending the
command unexplained; every child starts with `SIGPIPE` at its default.
When both diffmonger's side of a stream and the child fail, the one that
failed first is reported: the child's if diffmonger's failure is `EPIPE`
(the child had gone), diffmonger's otherwise (the child then failed
because of it).

**What the lock does not protect.** The lock a command holds is the lock of
the repository it opened, and nothing else. A `zfs receive` started by
diffmonger `restore` holds the lock of the repository being read. When that
is a mirror and the target is the source's dataset, the source's `snapshot`
does not take that lock, so nothing stops the two running at once. No lock
protects a dataset against a command on another repository. Keeping a
dataset free of other users during a restore or an export is the user's
responsibility (§10), and a restore or export from a mirror goes to a
separate dataset (§17).

There is one kind of lock, held exclusively by every command, readers
included: commands are not run often enough for shared readers to matter.

The lock only excludes other diffmonger processes on the same machine (on a
cluster filesystem that shares `flock` between machines, such as CephFS or
GFS2, those too). Nothing
else may change the repository while a command runs (§10). A transfer between
two repositories holds both locks for its whole run: `send` holds the
sender's, so no `snapshot` can change the source while it is being sent, and
`receive` holds the mirror's (`{concept:mirror-streaming}`). A `snapshot`
started during a `send` waits for it to finish.

**Running without the lock.** Some storage may refuse the lock (`flock`
fails there, as on a cluster filesystem whose lock service is unreachable),
and backups are restored from exactly the kinds of place where that happens.
So the lock can be turned off, explicitly, with the parameter `nolock` of
each command that takes the lock (§4.14):

| Value | Allowed with | Meaning |
|---|---|---|
| `nolock=true` | Commands that never change the repository: `list-nodes`, `restore`, `export-repository`, `show-init`, `show-mirror-config`, `send`, `verify`, `verify-keyslot`, `list-keyslots`, `dump-keyslot`, `dump-backend-versions` | Take no lock. |
| `nolock=even-when-writing` | Every command | Take no lock, although this command may change the repository. |

```
diffmonger restore R=<repository> nolock=true dataset=<dataset>
```

Whoever uses either is asserting that nothing else is using the repository
meanwhile. Two commands changing a repository at once can destroy it: they
share `temporary-snapshot/`. That is why a command that writes needs the
second, deliberately awkward value, and refuses the first before doing
anything: `nolock=true` copied from a restore procedure into a scheduled
`snapshot` must not quietly work. The refusal is the parameter's own: a
command that may change the repository accepts only `even-when-writing`
as a value of its `nolock`, so the parser refuses `true` before anything
runs. A command run with `nolock=even-when-writing` says so on standard
error every time, when it opens the repository, before it changes
anything.

In normal use nobody needs to know these exist. When a command fails to take
the lock, its message mentions them.

### 4.2 Interruption safety

This is the rule set that makes diffmonger safe against a step failing, and
against the process being killed at any instant.

1. **No cleanup code.** A step that fails ends the command. Nothing is rolled
   back. A failure and a kill therefore leave the same state, and all recovery
   happens at the start of a later run.
2. **One commit point per node.** A node is built in `temporary-snapshot/` and
   enters the repository by a single rename to `snapshots/<node>/`. Before the
   rename the node does not exist; after it, it is complete. This is how
   `snapshot` and `snapshot-import` add a node to a source and how ingestion
   adds one to a mirror.
   A node leaves the repository the same way, by a single rename. To delete
   node `k`: delete any existing `pending-deletion/`; rename `snapshots/<k>/`
   to `pending-deletion/`; make the rename durable (§4.4); then delete
   `pending-deletion/`. Before the rename the node is complete in
   `snapshots/`; after it, it is gone. In a source, `snapshot`, and `discard`
   when it is given the dataset (§8.16), destroy the node's backend snapshot,
   reading its identifier from
   `id`, before the rename; otherwise a run killed after the rename would
   leave a backend snapshot that nothing refers to (§8.1). The destroy is
   durable when it returns (`{concept:durable-backend}`, §4.10), so a power
   loss cannot undo it and keep the rename. Nodes are deleted one at a time,
   so the decreasing order of §6 holds on disk too.
3. **Everything before a commit point is repeatable.** A later run chooses the
   same node number and repeats the same steps, each of which tolerates having
   been done already. Between catching up (§8.1 step 2) and the commit
   point, `snapshot` deletes nothing.
4. **Recovery by ordering, not by bookkeeping.** As far as possible the order
   of steps makes recovery automatic, so that the code neither knows nor cares
   that an earlier run was interrupted. Explicit recognition of an earlier run
   is limited to the cases in §4.3: just enough to avoid a bad outcome, and no
   more.
5. **The newest committed node is restorable at every instant.**
6. **The breadcrumb never names a head that may be absent** (§3.4).
   `snapshot` writes it after its deletions; the pruning routine and
   `discard` before them.
7. **If anything is unexpected, do not mutate.** A repository that is not as
   expected is reported and left exactly as it is.
8. **At most one unfinished node.** In a repository that takes snapshots, the
   newest node is the breadcrumb head `L` or `L + 1`, never further.
   `snapshot` finishes the step for `L + 1` before it creates another node
   (§8.1).

### 4.3 Earlier runs that are recognised explicitly

| What is left behind | How it is recognised | What is done |
|---|---|---|
| A ZFS snapshot from a `snapshot` that ended after `zfs snapshot` but before the commit point | Its name is the derived name for the node about to be created, which holds the breadcrumb's tag (§3.2, `{concept:breadcrumb-tag}`) | It is adopted as that node; a second, fresh snapshot is then taken as the next node (§8.1) |
| `temporary-snapshot/` contents | Fixed name | Discarded, unread, when the next node is started (§8.1 step 5, §9.2), and by the pruning routine and `discard` before they write the breadcrumb (§6 step 2, §8.16 step 5) |
| `temporary-file/` contents | Fixed name | Discarded, unread, before the next file is written through it (§9.2) |
| An export that did not finish, whatever it left (nodes, a backend snapshot with no node, a partial scratch) | `incomplete-repository` | Nothing: every command except `snapshot-import` refuses the repository (§4.6). It is deleted, with import's dataset, and the export is run again (§8.5) |
| `pending-deletion/` | Fixed name | Deleted, unread, before the next node is deleted (§4.2), and by the pruning routine and `discard` before they write the breadcrumb (§6 step 2, §8.16 step 5) |
| A node committed by `snapshot` whose pruning or breadcrumb write did not finish | Node `L + 1` is present, alone above `L`, and its backend snapshot has the derived name (§3.2, `{concept:breadcrumb-tag}`) | `snapshot` finishes that node before doing anything else (§8.1) |
| A prune on a mirror that did not finish | Nothing: leftovers are nodes dead at the breadcrumb head | The next prune deletes them, whether or not HEAD moves (§6) |
| A `receive` that did not finish | Nothing: each node ingested is complete, and the nodes ingested are a prefix of what was being sent | The next `send` starts from the new greatest node (§9.2) |
| A `discard` that did not finish | Nothing: the nodes left are above the breadcrumb head | The next `discard` drops them. Until it runs, on a mirror they wait in quarantine, and a source with them is refused by `snapshot`: even one node left alone above the head carries an earlier tag (§8.16) |
| `breadcrumb/tmp` | Fixed name | Removed, unread, before the next breadcrumb is written |
| A rename that a power loss could undo, its directory not yet synced | Nothing: it looks like any other | The next command that may change the repository syncs the directories first (§4.4) |
| A ZFS snapshot replaced by another with the same name | The GUID stored in `id` differs | Error |
| A restore that ended part-way | The node's ZFS snapshot is already in the dataset with the stored GUID | That node is skipped |
| The clock having gone backwards | The breadcrumb head's timestamp | That timestamp is reused |

### 4.4 Durability

The ordering rules must also hold across power loss. Each ordering that the
protocol relies on is therefore made durable before the next step depends on
it. "Durable" means on disk, so that a power loss cannot undo it; for a
rename that means an `fsync` of the directory holding it, since renames in
different directories need not reach the disk in the order they were made.

- Each entry that `init`, `init-mirror` and a mirror's `receive` create,
  before the next in the order of creation (§4.9,
  `{concept:initiation-order}`); in particular `init`'s and
  `init-mirror`'s other files before `diffmonger-version`, so that a power
  loss cannot keep it and lose them (§4.0).
- A node's files before its commit rename.
- A node's commit rename before any breadcrumb that names it is written.
- The breadcrumb's temporary file before its rename.
- On a mirror, and in `discard`, the breadcrumb's rename before the first
  deletion made on its account. Otherwise a power loss could keep the
  deletions and lose the breadcrumb, whose head may be among them.
- A node's rename to `pending-deletion/` before its files are deleted, and
  so before the next node's rename (§4.2): an `fsync` of `snapshots/` and of
  the repository root. Otherwise a power loss could keep the deletion of the
  files and lose the rename, leaving a partly deleted node in `snapshots/`.
  It also makes the order of deletion (§6) hold on disk.
- In a source, `snapshot`'s deletions (their renames, as above) before the
  breadcrumb write that follows them (§8.1).
- A backend snapshot created or destroyed, before the repository records
  it: before the commit of the node made from it, and before the rename of
  the node whose snapshot was destroyed. The backend does this itself, when
  its command returns (`{concept:durable-backend}`, §4.10).
- On a mirror, each key entry `receive` writes (a new slot, or a tombstone
  replacing a slot), one at a time in increasing order of fingerprint (§9.2
  step 3), each before the next and all before the first node.
- Before `send` reads the nodes to send, `snapshots/` and the repository's
  root, whatever run last changed them (§8.9): so what a mirror has been sent
  is durable at the sender, and no power loss there makes the sender take
  that node again, as another. (A filesystem that is never written, such as
  squashfs, has nothing waiting and refuses the `fsync` with `EINVAL`: where
  the mount is read-only, that is no failure.) (Why: design-rationale.md, “Why `send` syncs before it
  sends”.)
- `set-mirror-config`'s new file, `import-keyslot`'s slot and
  `retire-keyslot`'s tombstone, before its rename into place, and the
  rename (a scratch write, §9.2).
- `incomplete-repository` (the file and its directory entry) before the
  first receive of an export (§8.5). Otherwise a power loss could keep
  nodes, or a received snapshot, and lose the file that marks them as an
  unfinished export.
- The breadcrumb write for an export's last node before the removal of
  `incomplete-repository`.
- Whatever an earlier run renamed, before a command that may change the
  repository builds on what it finds: once it holds the lock, it syncs
  `snapshots/`, `breadcrumb/`, `keys/` and the repository's root, whether or
  not it then has anything to change. A run killed between a rename and the
  `fsync` of its directory leaves a rename that this run sees and that a
  power loss can undo. Each run syncs every rename before its next, so there
  is at most one, and the order of the four does not matter. (Why:
  design-rationale.md, “Why a command that may write syncs what it finds”.)

**How.** A file's content is made durable by an `fsync` of the descriptor
it was written through (or of one sharing its open file description),
before that descriptor is closed, so that an error writing it back is
reported to that `fsync`; a file is never synced by opening its path
again. A directory's entries (a file or directory created, renamed or
removed in it) are made durable by opening the directory and syncing it;
nothing writes a directory through a descriptor. That an `fsync` of a
directory makes its entries, renames included, durable, and reports an
error writing them back, is Linux's behaviour (`{concept:linux-specific}`).

Power loss is in scope: diffmonger does whatever is needed to be robust
against it, `fsync` included.

### 4.5 Exit status

A command exits 0 on success, including "nothing to do" and "waiting on
quarantine", and 1 on failure. A reading command that worked, but stopped
short at a node whose `id` cannot be read, exits 2: `list-nodes` when it
stops (§8.3), `export-repository` when it skips nodes (§8.5)
(`{concept:honest-prefix}`), and `dump-backend-versions` when it stops, or
when a node's text cannot be read (§8.17). There is no other distinction between
statuses: what happened, including what was changed before a failure, is
said on standard error. Nothing was changed by a failure unless stated.

Output that cannot be written to standard output (a full disk, a reader
that has gone) makes the command fail, once it has done everything else.
Running out of memory is a failure like any other. A bug in diffmonger is
not: a failed assertion (in the code, a `std::logic_error`), or any other
exception that is neither a failure nor running out of memory, is reported
on standard error, and the command aborts (`SIGABRT`, which a shell reports
as status 134), leaving what an interruption at that point leaves (§4.2).
A command that ends without giving its status, also a bug, exits 134.

A condition that stops pruning is always reported, because noticing failures
is the user's responsibility and they can only notice what is visible.


### 4.6 An incomplete repository

A repository holding `incomplete-repository` is the destination of an
export that has not finished, or never will (§8.5). Every command except
`snapshot-import` refuses it, changing nothing, with a message giving the
export's `N` and import's dataset, and saying that the repository and the
dataset must be deleted and the export run again. The check comes after
the lock is taken (§4.1), where a repository is opened, so that no command
can slip in between two of an export's imports, each of which takes and
releases the lock. With `nolock`, it is made without the lock, like
everything else.

Reading commands refuse too. (Why: design-rationale.md, “Why
`incomplete-repository` exists”.)

### 4.7 Descriptors 0–2 at start-up

Every command, first of all, before it opens anything or initialises any
library, points each of descriptors 0, 1 and 2 that is closed at
`/dev/null`. Otherwise the next file diffmonger opens takes the lowest free
number: with 1 closed, a node's `blob` or `id` being written by `snapshot`
could become descriptor 1, and anything written to standard output, by
diffmonger or a library, would go into it and corrupt the node. (A closed
standard descriptor is left by a careless wrapper or service manager.) If
`/dev/null` cannot be opened, the command fails, having done nothing, and
says so on standard error if that is open.
`send` and `receive` then move their stream off 0 and 1 (§9.1).

### 4.8 A mirror is filled only by `receive`

A repository holding `mirror-config` gets nodes from `receive` alone
(`{concept:mirror-streaming}`). `snapshot` and `snapshot-import`, the
commands that add a node by other means, refuse it, changing nothing, with a message saying that the repository is a
mirror and that deleting `mirror-config` makes it a source (§17.1). The
check is of the file's existence; nothing is read from it. It comes after
the lock is taken and the check of `incomplete-repository` (§4.6). With
`nolock`, it is made without the lock, like everything else.

Every other command works on a mirror as on any repository: `receive`,
`send` (a mirror may feed another), `trust-all-and-prune`, `discard` (which
takes no dataset there, §8.16),
`set-mirror-config`, `show-mirror-config`, `import-keyslot`, `retire-keyslot`,
and the reading commands. A slot is accepted only with the repository's
signature and is filed under its own fingerprint, so a slot added to a
mirror, or retired there, hides nothing the source sends. (Why:
design-rationale.md, “Why a mirror refuses `snapshot` and
`snapshot-import`”.)

### 4.9 The order of creation

`{concept:initiation-order}`. Every command creates the entries it creates
in the order of this list, leaving out those it does not create, each
durable before the next (§4.4). Where two commands create the same entries,
they therefore create them in the same order. (Why: design-rationale.md,
“Why a mirror is tied to its source first”.)

1. The repository directory, with `mkdir` (`init`, `init-mirror`).
2. `snapshots/`, `user-data/`, `keys/` and `breadcrumb/` (`init`,
   `init-mirror`).
3. `mirror-config` (`init-mirror`).
4. `repository-uuid` (`init`; a mirror's first `receive`). From here a
   mirror is **tied** to its source: nothing from a sender with another
   `repository-uuid` is ever written to it.
5. `keys/public`, when encryption is enabled (`init`; a mirror's first
   `receive`).
6. `initargs` (`init`; a mirror's first `receive`). From here a mirror
   **has a source**: its identity is complete, and it is the source's.
7. Key slots: `init`'s first slot; every `receive`'s, in increasing order
   of fingerprint (§9.2 step 3); `import-keyslot`'s.
8. `diffmonger-version`, last of what `init` and `init-mirror` create
   (§4.0).
9. Nodes, by `receive`'s ingestion (§9.2 step 4).

It is an order within each command, not one timeline: a mirror gets its
`diffmonger-version` from `init-mirror` before its first `receive` writes
`repository-uuid`.

Left out, because they are not part of creating a repository or its
identity: `incomplete-repository`, which an import creates inside a
repository that already exists (§3.6, §8.5); `set-mirror-config`, which
replaces `mirror-config`, and `retire-keyslot` and `receive`, which replace
a slot by its tombstone, since each replaces an entry rather than creating
one; the breadcrumb, which is replaced (§3.4); `snapshot`'s and
`snapshot-import`'s nodes, which are created one at a time by the commit of
§4.2; and the scratch directories.

**How an entry is made visible.** An entry created before
`diffmonger-version` is written directly: no command opens the directory
until that file exists (§4.0), so none can see a partly written one.
`diffmonger-version` itself, and every entry a command creates in a repository
that already exists, are made visible by a single rename (a scratch write,
§9.2, or a node's commit, §4.2), once their content is durable. So a command that finds an entry finds
it complete, and once it has made the rename durable (§4.4) a power loss
cannot take the entry or empty it. The one exception is
`incomplete-repository`, which counts by its existence alone, whatever it
holds (§3.6).

### 4.10 What diffmonger needs of the system

`{concept:linux-specific}`. diffmonger runs on Linux, 5.11 or later, and
relies in places on what Linux does beyond POSIX. Each such place carries
this tag, in this document and in the code, so that a port to another
system (a BSD, say) finds everything to reconsider: `close_range` with
`CLOSE_RANGE_CLOEXEC` (§4.1), what an `fsync` of a directory
guarantees (§4.4), and the `signalfd` of a passphrase prompt
(cryptographic-design.md §3). The lock (§4.1), `flock`, came from BSD and behaves
there as on Linux.

It also needs of the filesystem holding a repository what every local
Linux filesystem gives (ext4, XFS, Btrfs, ZFS): a rename, of a file or of
a directory, that is atomic; an `fsync` that is honoured, of directories
included; and the lock. Storage that lacks any of them, as FUSE mounts of
cloud storage and some network filesystems do, is not supported: a
repository there is not safe against interruption. Such storage holds
replicas (§9.1), made by copying a repository kept on a local filesystem.
The user documentation must say so.

`{concept:durable-backend}`. diffmonger needs of the backend that a command
that creates or destroys a snapshot has made it durable by the time it
returns, as ZFS does (`zfs snapshot`, `zfs receive` and `zfs destroy`
return only once their transaction group is on disk). `snapshot` and
`snapshot-import` record a node in the repository only after its
snapshot is created, and `snapshot` removes a node only after its
snapshot is destroyed (§4.2, §8.1, §8.5); without this, a power loss
could undo the backend's step and keep the repository's. (Why:
design-rationale.md, “Why the backend's changes must be durable”.)

`{concept:requires-sh}`. A command given its `-ssh-args` companion
(§4.15, `{concept:ssh-args}`) needs `ssh` on `PATH`, and on the far side
`sh`, found on the remote account's `PATH`, with a POSIX `printf`, which
decodes the command; and a login shell there of the POSIX, fish or csh
family. No other command needs `sh`. (Why: design-rationale.md, “Why
commands run through `ssh` are sent this way”.)

`{concept:requires-bash}`. `show-init` and `show-mirror-config` quote what
they print with `bash`'s `printf %q`, run as `bash` found on `PATH`
(§8.10, §8.12), so those two commands need `bash` installed; no other
command does. (Why: design-rationale.md, “Why `show-init` quotes with
`bash`”.)

### 4.11 Asking the backend about a snapshot

A question about a backend snapshot has three answers: it exists, with
this identifier; it does not exist; or nothing is known, because the
backend could not be asked. diffmonger acts only on the first two. On the
third the command fails, without acting on that snapshot: taking a snapshot
it could not ask about for absent would leave it orphaned when its node is
deleted (repository-invariants.md S7), or make `restore` receive it again.

Every question is about one snapshot that diffmonger can name. No command
searches a dataset for snapshots that might be its repository's: the only
listing is the one below, which confirms that a named snapshot is absent.

For ZFS, the snapshot is asked about first, with
`zfs get -H -p -o value guid <dataset>@<snapshot>`. If that succeeds, the
snapshot exists, with the GUID given. A failed `zfs get` cannot tell
absence from any other failure (its exit status is the same, and its
message is translated and changes between versions), so its message is
not shown, and the question is asked again of one listing of the
dataset's own snapshots, `zfs list -H -p -t snapshot -d 1 -o name,guid
<dataset>`, in which the snapshot's name is looked up:

- the listing succeeds: the snapshot exists, with the GUID listed, if and
  only if its name is listed;
- it fails: its message is not shown either, and the dataset's parent is
  listed one level deep (its children, not their snapshots), also without
  its message. If that succeeds and the dataset is not among them, the
  dataset does not exist, and so neither does any of its snapshots. If it
  fails, or the dataset is among them, the dataset's snapshots are listed
  again, with zfs's message shown: listing changes nothing, so a second
  listing that succeeds (the first lost a race with something outside
  diffmonger) is the answer, and one that fails leaves nothing known. A
  dataset with no parent, a pool, always exists.

So a snapshot that exists costs one `zfs get`, and only an answer of
"absent" or "nothing known" costs a listing, whose cost grows with the
snapshots of that one dataset (of which diffmonger's own are about
`2·log₂ n`), never with the pool. Whether import's dataset exists (§8.5
step 2) is asked of the listing alone. The questions: whether a snapshot
is present with its stored GUID (`snapshot` steps 1 and 4, `discard`'s check
when it is given a dataset, §8.16, `restore`'s skip,
§8.4, and before any send, receive from, rollback to or destroy of it), whether a
snapshot already exists under a derived name (`discard`'s step 4, and
`snapshot` step 6's adoption, asked only when `zfs snapshot` has failed:
if one exists it is adopted, if none does the failure stands), and a new
snapshot's GUID. In normal use every snapshot asked about exists and
`zfs snapshot` succeeds, so `snapshot` runs no listing.

Every question is asked afresh; no answer is kept for the next. A kept
listing would go stale whenever the command changes the dataset, and
which snapshots a receive destroys depends on ZFS's rules for `-F` and on
the `zfs receive` options the user gave at `init`, which diffmonger does
not parse. A command asks a handful of questions, or about three per node
it restores, so this costs little unless the dataset also holds very many
snapshots of the user's own.

### 4.12 The command run as `zfs`

Every `zfs` command diffmonger runs (§4.1 lists them) goes through the ZFS
driver's `zfs-cmd`: a vector given with each command that uses the backend,
never kept in `initargs` (§3.1), and `zfs`, found on `PATH`, when not
given. What is run is `zfs-cmd`'s elements followed by the arguments `zfs`
would have been given: with `zfs-cmd=sudo =-n =zfs`, a snapshot is taken by
`sudo -n zfs snapshot <dataset>@<name>`; with `zfs-cmd-ssh-args=user@host`
(§4.15, `{concept:ssh-args}`), the backend is on another host. It is run
exactly as `zfs` would be, with the same standard input, output and error,
and it keeps the lock's descriptor across `exec` (§4.1). An empty `zfs-cmd`
is refused before anything is run.

What the command does with these is the user's business, as with
`receive-args`: it must act as `zfs` would on the arguments given, and exit
with its status. diffmonger takes its output (a GUID, a listing, a stream)
as `zfs`'s. The user documentation must say so, and that:

- the lock keeps a rerun from overlapping a backend operation left running
  by a killed diffmonger (design-rationale.md, “Which processes hold the
  lock”) only as long as whatever holds it lives as long as the `zfs` it
  runs. A command that closes the descriptors it inherits (as `sudo` does
  by default) passes the lock no further than itself, and a remote `zfs`
  reached through `ssh` holds none, and can outlive an `ssh` that dies;
- another host is reached with `zfs-cmd-ssh-args`, which runs the command
  there exactly (§4.15, `{concept:ssh-args}`). A plain `zfs-cmd=ssh =<host>
  =zfs` gives the arguments to the remote login shell, which splits them
  again: every argument diffmonger itself gives `zfs` is one word that a
  POSIX shell reads back unchanged (options, and dataset and snapshot
  names, which diffmonger limits to letters, digits and `_-.:/@`), and
  quoting `receive-args` and `initial-receive-args` for that shell is the
  user's.

### 4.13 The ZFS driver's `raw`

`raw` is a parameter of `init` in the ZFS build, declared by the ZFS driver
(`diffmonger-zfs init R=<repository> raw=true`), `false` by default, kept
in `initargs` like the rest and named by the driver's grammar (§3.1): every
`snapshot` of a repository sends alike, and only an export into a new
repository changes it (§8.5). With `raw=true`, every `zfs send` the driver
runs is given `-w`, the full send of node 0 and every incremental one; the
stream as `zfs` stores it is what `blob` holds. Nothing else changes:
`zfs receive` tells a raw stream from its header, so `restore` and
`snapshot-import`'s receive take no option for it. diffmonger itself does
not know that a repository is raw: it is the driver's parameter, and a
driver with no raw form has none. Nor does it check anything about what
the raw stream is: whether the dataset is encrypted, and whether
diffmonger's encryption on top of it makes sense, are the user's business.
(Why: design-rationale.md, “Why `raw` is kept, and is the driver's”.)

The user documentation must say so, and that an export into a repository
with another `raw` sends each node afresh under the new repository's
(§8.5 step 4): from a raw repository into a non-raw one, the received
dataset of a ZFS-encrypted source is locked until its key is loaded, and a
non-raw send needs it loaded, which the user does with `snapshot-import`'s
`after-initial-receive` (for example `zfs load-key`).

### 4.14 Builds and the command line

**`{concept:driver-per-build}`.** diffmonger is built once per backend
driver, chosen when it is compiled: the executable `diffmonger-<driver>`,
`diffmonger-zfs` for ZFS (a second driver, git, is expected). There is no
plain `diffmonger` and no alias. Every command belongs to a build, and a
build serves only repositories of its own driver: it refuses another
driver's at the first check of §4.0, a sender or mirror of another driver
at the stream's first bytes (§9.6), and another driver's export at its
first header (§8.5). `init` and `init-mirror` write the build's driver
into `diffmonger-version` (§3.1), so a repository's driver is never
unknown and never named again in `init`'s arguments. An export between two
drivers stays possible, its two ends being two processes, which can be two
builds; but `snapshot-import`, which receives the backend's own stream, does
not do it (§8.5). (Why: command-line-justifications.md, “Why one build per
driver”.)

The core is built once, without any driver; for each driver, its library
holds the driver and the command line compiled for it, which uses the
driver's definitions directly. A driver provides its name; its identifier
and its grammar's identifier (§3.1); its `init` parameters (for ZFS,
`raw`); its run parameters (§3.1), declared on `snapshot`,
`snapshot-import` and `restore`, and on `discard` those it needs, its
dataset optional (§8.16), as ordinary parameters, from which, with
its `init` parameters, it makes its `BackendDriver`
(`src/BackendDriver.hpp`, the contract every driver implements); and the
one decoder of its snapshot identifiers, which needs no `BackendDriver`,
so that `list-nodes` shows a node's snapshot name without a dataset
(§8.3). What the core needs of these (the driver's identity, the decoder,
and `initargs` parsed with the build's grammars) it declares
(`src/Driver.hpp`), and the driver's library defines. A driver parameter with the name of one of the
command's own is refused when the commands are built, so every run shows
it.

**The program's name.** What diffmonger prints names the build,
`diffmonger-zfs`, a constant, never `argv[0]`: help pages, argument errors,
`show-init`'s line (§8.10) and every other message that names the program.

**The command line** is read by the parser (docs/grammar.md defines
its syntax) in two passes, both its own. The first splits it into a chain
of commands, each with the parameters given to it, looking up each command
word, and fails on one that is not a command of the one before it; it
calls nothing on any command. The second, for each command in turn, sets
its parameters from what was given (refusing a value it cannot take),
refuses those it does not have, and checks that its required ones were
given; then enters the next command, or runs the last. Errors of
structure (an unknown command word) are therefore found before anything
runs; errors of parameters, after the commands before it have been
entered. Nothing outside the parser sees the
passes.

**`R` and `nolock`.** The top level has no parameters. Each command that
opens or creates a repository names it with its own parameter `R`, the
repository's directory: `diffmonger-zfs snapshot R=/srv/repo
dataset=pool/x`. `init` and `init-mirror` declare an `R` of their own,
required, with no default: the directory they create cannot exist
beforehand, so the current directory can never be one. `verify-keyslot`'s
`R` is optional (cryptographic-design.md §3); every other command's is `.`
by default. Each command that takes the lock (§4.1) also has `nolock`. The
commands that open no repository (`create-repository-key`,
`create-keyslot`, `create-retirement-token`, the `util/` commands) have
neither, and the parser refuses them there. `R` and `nolock` say where and
how a run works, not what the repository is, so they are never stored
(§3.1, §3.5). (Why: command-line-justifications.md, “Why `R` and
`nolock` are the commands'”.)

**Help.** `help` is a subcommand of every command, provided by the parser,
not declared by any: `diffmonger-zfs snapshot help` shows `snapshot`'s
page, `diffmonger-zfs help` the top-level page. No command may have a
subcommand or a parameter of that name (refused when the commands are
built). It ends the command line: a chain that ends in `help` shows the
page of the command before it on standard output and exits 0, and nothing
else is done: no parameter is set or checked, no command entered or run, no
repository opened, no lock taken, no file created, whatever `R` says and
whether it exists. So:

- an error of structure is reported, and ends the run, as without `help`;
- errors of parameters are not looked for (`init-mirror help` shows the
  page, its required parameter missing);
- anything after `help`, a parameter or a word, is an argument error
  (`diffmonger-zfs help snapshot` points to `diffmonger-zfs snapshot
  help`).

The page is the command's own (`page()`, a virtual of a documented
command, given the generated page): a model of a man page (the commands
on the way to it, summary, description, its parameters, its commands in
subsections, notes), never formatted text. By default it is
generated from what the command declares: its summary; a synopsis of two
lines, generated from the commands on the way to it, the command line that
runs it (each command with its required parameters, each in its value
form, the rest as `[<parameter>...]`) and the one that shows its page; its
description; and its parameters (the required first, then the rest, each group in alphabetical
order), each with its value form, whether it is required, optional or its
default, and its documentation; a companion (§4.15) has no entry, its
command's entry naming it, and one note describes every companion of the
page. A command may build its page instead; the
top level does, grouping its commands under headings and in an order of its
own choosing, and naming each by its type, from which the page takes the
command's name and one-line summary; it refuses (a logic error) to leave a
command out or name one twice. Showing the page is an action like running a
command: the parser asks the command, which passes the request up to the
top level, which renders and prints the page and sets the exit status.
Only the top level shows pages: a root that parses stored arguments
(`initargs`, `mirror-config`) refuses help, so that there `help` fails as
anything else that does not parse would, and the command fails as on any
corrupt repository.

**`{concept:roff-pages}`.** Pages are written in man(7) roff, and groff
or the system's `man` lays them out: diffmonger fills, wraps and aligns no
text of its own.
The documentation that a command declares (its summary, its description,
each parameter's documentation and what a value form leaves unsaid) is roff
markup, of a type of its own (`Roff`) that only a string literal in the
code or the escaping of data makes; everything the page takes from data (a
command's or a parameter's name, a value form, a default) is escaped where
it enters. A reference to another command is made from the command's
type, whose name is a static member (`commandName`, a convention of the
command line, `CommandLineInterface.cpp`: the parser takes a command's name
as an argument, and knows nothing of it), and a reference to a parameter
from the parameter itself, so that a reference to a command or
parameter that does not exist does not compile. Pages use only the man(7)
macros that both groff and mandoc render, and define none of their own.
When diffmonger is built, a generator linked with each build's command line
writes every page's roff, groff renders each as plain text (`groff -man
-Tascii`, so that every hyphen is the one typed; with no hyphenation, so that
no name is split, and no overstriking or escape sequences), and the text is
compiled into the build: `help` prints it where `man` cannot show the page,
needing nothing installed. A
warning from groff fails the build. The same roff
is installed as man pages (`diffmonger-zfs-snapshot(1)`). Building needs
groff (Debian's and Fedora's `groff-base` suffice); running does not.
(Why: command-line-justifications.md, “Why pages are written in roff”.)

**Showing a page.** When standard output is a terminal, `help` pipes the
page's roff into `man -l /dev/stdin` (`{concept:linux-specific}`), which
shows it as it shows any page: laid out at the terminal's width, in bold,
through the user's pager. While `man` runs, diffmonger ignores SIGINT and
SIGQUIT, which are `man`'s and its pager's to handle. Off a terminal, or if
`man` cannot be started or fails, `help` writes the text compiled in to
standard output, unchanged. (Why: command-line-justifications.md, “Why
pages are written in roff”, “Through man at a terminal”.)

**Argument errors** print `Argument error:` and what is wrong, then a
pointer to the help of the deepest command reached
(`see: diffmonger-zfs snapshot help`), and exit 1 (§4.5). (Why:
command-line-justifications.md, “Why help is a subcommand the parser provides”.)

### 4.15 Commands run through `ssh`

`{concept:ssh-args}`. Every parameter that names a command to run has a
companion, its name with `-ssh-args` added: the ZFS driver's `zfs-cmd`
(§4.12), `export-repository`'s `cmd` and `snapshot-import`'s
`after-initial-receive` (§8.5), `send`'s and `receive`'s `cmd` (§8.9,
§8.2), and the key commands' `cmd` and `[new-]additional-passphrase-cmd`
(cryptographic-design.md §3), so `zfs-cmd-ssh-args`,
`cmd-ssh-args`, `after-initial-receive-ssh-args`, and so on. Given its
companion, the command runs on another host: diffmonger runs `ssh`, found on `PATH`,
with the companion's elements, `ssh`'s options and its destination, and a
remote command that runs there the command's elements, and whatever
diffmonger appends to them (`zfs`'s arguments and `receive-args`, §4.12),
exactly, whatever bytes they hold. Nothing else changes: the command is
run as it would be without the companion, with the same standard input,
output and error, and the same lock as far as it reaches (§4.1; a remote
`zfs` holds none, §4.12). With `zfs-cmd-ssh-args=backup@host`, the ZFS
driver's `zfs-cmd` (by default `zfs`) runs `zfs` on `host`; with
`create-keyslot … cmd-ssh-args=root@source cmd=diffmonger
=import-keyslot =R=<repository>`, the new slot reaches its repository.

**The remote command.** `ssh` sends a remote command as one string, its
arguments joined by spaces, and the remote account's login shell splits
it again. So, after the companion's elements, diffmonger gives `ssh` the
arguments `sh`, `-c`,

    'l=$LC_ALL; LC_ALL=C; for a do b=$(printf "x${a}x"); b=${b#x}; shift; set -- "$@" "${b%x}"; done; LC_ALL=$l; exec "$@"'

and `sh`, and then each element of the command in single quotes, each of
its bytes outside `[A-Za-z0-9 _./:=@,+-]` written as `\ooo` (a backslash
and three octal digits), except `%`, written `%%`. Inside single quotes a
POSIX shell treats only `'` specially, fish only `\\` and `\'`, csh and
tcsh only `!` and a newline: none of them is in the script or in an
element, except a backslash before a digit, so every such login shell
passes these words to `sh` unchanged. `sh`, in the C locale, where every
byte is a character, gives each element to `printf` as its format, which
decodes `\ooo` and `%%` and nothing else the element holds, sets the
decoded elements as its arguments, puts `LC_ALL` back as it was, and
`exec`s them. The far side needs `sh` with a POSIX `printf`, which every
system ZFS runs on has (`{concept:requires-sh}`, §4.10), and a login shell
of the POSIX, fish or csh family. The user documentation must say so, and that the companion
holds only `ssh`'s options and destination: what follows the destination
reaches the login shell unencoded, ahead of the remote command, so
`sudo` and its like go in the command (`zfs-cmd=sudo =-n =zfs`). (Why:
design-rationale.md, “Why commands run through `ssh` are sent this
way”.)

**The companion needs its command.** A companion given without its
command, where the command is optional, is refused before anything is
run. Where the command has a default (the ZFS driver's `zfs-cmd`, `zfs`), the
default is its command. To reach a forced command (§9.4), which ignores
the remote command, a plain `cmd=ssh =<destination>` is given, without a
companion. (Why: design-rationale.md, “Why commands run through `ssh` are
sent this way”.)

**Only `ssh`.** A program other than `ssh` that runs a shell line (`su
-c`, an `ssh` of another name) is given as a plain command, quoted by the
user for that shell. A second hop is `ssh`'s own `-J`.

**A command that fails.** When a command given by one of these parameters
fails (the default `zfs` included), the message shows the command actually
run, each word escaped for display; through `ssh`, that is `ssh`
and the remote command, followed in parentheses by the command as given
and the companion's elements. A failure may be `ssh`'s own (a bad
companion, an unreachable host) or the far side's, and diffmonger does not
say which, since the exit status cannot: it draws nothing from a status
but success (0) or failure, and otherwise only shows it, or, in `send` and
`receive`, exits with it (§8.9). (Why:
design-rationale.md, “Why commands run through `ssh` are sent this
way”.)

In the code, every such command is an `ExternalCommand`, which the
parameters make with their companion: immutable, of one of two kinds, run
as it is or through `ssh`, each a private class behind a static function
that makes it; `argv()` is what is run, `describe()` what a failure
shows, and `extended()` returns a new command of the same kind with words
appended, leaving the first unchanged. No code past the parameters sees the command as a vector.

## 5. Discovery

Discovery computes where HEAD may move. It is a single function, used only by
the pruning routine of §6, which `receive` and `trust-all-and-prune` call. `snapshot` does not need it: in a source the newest node is `L` or
`L + 1`, which `snapshot` checks from its own listing (§8.1,
`{concept:dir-listing-for-snapshotting}`).

**Reading commands do not evaluate quarantine.** `list-nodes`, `restore` and
`export-repository` trust exactly what the breadcrumb records: the breadcrumb
head and the nodes of its alive-after set that are present (with no
breadcrumb, the highest present node is the head, §3.4). Quarantine is
evaluated in one place, the pruning routine, and its verdict is recorded by
moving the breadcrumb. (Why: design-rationale.md, “Why reading commands do not
evaluate quarantine”.)

### 5.1 Quarantine

Quarantine is charged **per node number**. Let the breadcrumb be `(L, A)`
(§3.4), `m` the quarantine rate, `now` the mirror's clock, and `ts(N)` the
timestamp in node `N`'s `id`. The arithmetic saturates instead of
overflowing.

```
E          = max(A, now)                    (effective now)
cutoff(N)  = A + (N − L)·m
passes(N) ⇔ cutoff(N) ≤ E
```

**When HEAD moves to `H > L`** (§5.2), the new breadcrumb is

```
untrusted_begin = H + 1
A_new           = max(cutoff(H), min(ts(H), E))
```

**When HEAD does not move,** the breadcrumb is not written, and `A` stays as
it is.

**With no breadcrumb** (§3.4), HEAD moves to the highest present node `H`,
quarantine is not applied, and `A_new = min(ts(H), now)`.

**The head's `id` is read** by discovery (§5.2 step 2), which so checks that
the breadcrumb head is present, as it always is (§3.4). If it is not, or its
`id` cannot be read, the state is unexpected and nothing is changed.

`m` is the `min-duration-between-snapshots` in `mirror-config` (§3.5);
`trust-all-and-prune` uses zero. Quarantine does not apply to a node that
`snapshot` creates: the breadcrumb `snapshot` writes for its node `n` is the
one above with `m = 0` and `H = n` (§8.1).

The source's timestamp enters only `A_new`, which it cannot push below
`cutoff(H)` or above `E`. A slow source clock weakens quarantine in proportion
to how slow it is; this is accepted, and the user documentation must say so.
(Why: design-rationale.md, “The source's timestamp”, “The budget”, “A slow
source clock”.)

### 5.2 Finding HEAD

Inputs, all passed by value: the breadcrumb, `mindur`, `now`, and the set of
node numbers in `snapshots/`.

1. `H` starts at the breadcrumb head `L`. With no breadcrumb (§3.4), `H` is
   the highest present node; if its `id` cannot be read, discovery fails,
   and if its Fenwick path is not all present (which breaks R7 in every
   state of R12), the repository is corrupt. Otherwise go to step 4.
2. Read the `id` of `L`. If `L` is not present (which breaks R5), the
   repository is corrupt; if its `id` cannot be read, discovery fails
   (§3.4).
3. A node `N > L` is **eligible** when it passes quarantine and its whole
   Fenwick path is present. Take the largest
   eligible `N`. (By R7 every present node has its Fenwick path; the condition
   is checked anyway, so that a repository damaged from outside is never
   pruned on the strength of a node that cannot be restored. Its full
   alive-after set is not required: design-rationale.md, “Why HEAD needs only
   its Fenwick path”.)

   Nodes are tried from the highest down, and the first eligible one is
   taken. Whether a node passes depends only on its number, so a node's `id`
   is read only once it passes and its Fenwick path is present. If an `id`
   that discovery reads is malformed or cannot be read, discovery fails.

   If there is one, `H = N`; but if `ts(N) < ts(L)`, which breaks R11 and so
   only outside interference can cause, discovery fails (the repository is
   corrupt). Otherwise `H = L`.
4. Return `H`, the new breadcrumb (§5.1), and the quarantined nodes.

A corrupt repository is one that breaks an invariant no interruption can
break, so only outside interference or an incomplete copy can have caused
it. Discovery then fails, and the command with it, changing nothing.
diffmonger never tries to recover from corruption (§11, principles 1, 2
and 4).

Properties:

- **Pure.** Discovery changes nothing: not the repository, and not any state
  in memory, including the parameters of the command that called it.
- **The set of node numbers comes from listing `snapshots/`,** read to the
  end, once per command. The listing is an exact record: every entry was put
  there by `snapshot`, `snapshot-import` or `receive`, each by one atomic
  rename, and nothing
  else writes to the directory (`{concept:mirror-streaming}`,
  `{concept:dir-listing-for-mirror}`). Names that are not canonical decimal
  numbers of at most `2^62 − 1` are ignored (§3.2).
- **Cost.** Linear in the number of entries in `snapshots/`. Discovery never
  reads a `blob`. (Why: design-rationale.md, “The cost of listing”.)


## 6. Pruning

This section is the pruning routine of `receive`: the general case, in which
HEAD may move any distance and quarantine applies. It runs on a mirror, after
ingestion (§9). `snapshot` prunes one node at a time by the simpler step of
§8.1. The two share their primitives: how a set of nodes is deleted, how the
breadcrumb is computed (§5.1), and how it is written (§3.4). They differ in
the order in which they call them (design-rationale.md, “What `snapshot` and
`receive` share”).

Let `R` be discovery with the caller's `mindur`: the rate in `mirror-config`
for `receive`, zero for `trust-all-and-prune`.

1. **Find HEAD:** run `R` (§5.2). If it fails, change nothing (below).
2. **Free the scratch, and move the breadcrumb.** Remove
   `temporary-snapshot/` and `pending-deletion/`, with whatever they hold
   (§4.3). Then, if HEAD moves (`R.head > L`, or there is no
   breadcrumb): write the breadcrumb that `R` returned (§5.1), as in §3.4,
   and make it durable.
3. **Delete what is dead at the head.** For the breadcrumb now in place,
   with head `L`, delete every present node directory `k ≤ L` with
   `k ∉ alive-after(L)`, in decreasing order of node number, each as in
   §4.2. Nothing above `L` is touched. (With still no breadcrumb, the
   repository holds no node.) The present nodes are those of discovery's listing
   (`{concept:dir-listing-for-mirror}`).
4. If nodes are waiting in quarantine, say when the next can graduate.
   Exit 0.

If discovery fails because the breadcrumb head is missing or unreadable
(§3.4), the routine changes nothing at all, step 3 included.

(Why: design-rationale.md, “Pruning on a mirror”, and “Why the pruning
routine frees the scratch”.)

**Interruption.** Killed before step 2, the run has changed nothing, and
before the breadcrumb is in place, nothing but the scratch (§2). Killed
after it, the breadcrumb names a head that is present with its whole Fenwick
path, and the nodes still to delete are leftovers, which the next
run's step 3 removes. The rerun need not pass anything through quarantine
again. The durability order of §4.4 ensures the same after a power loss.

(Why: design-rationale.md, “Why the breadcrumb moves first on a mirror”.)

Pruning is offline: it needs no passphrase, no dataset, and never runs a
backend command. Backend snapshots are destroyed only by `snapshot` (§8.1)
and by a `discard` that is given the dataset (§8.16).

Pruning cannot be disabled (§16). Dropping the nodes above a given node is
not pruning; it is `discard` (§8.16).

## 8. Commands

**Reading commands stand alone.** `list-nodes`, `restore` and
`export-repository` never need the source, `mirror-config` or a write in
order to succeed, and their messages never point to `send` or `receive` as
the way forward. Someone recovering usually works on a copy, often because the
source is gone, so recovery from a copy has to be complete on its own.

### 8.1 `snapshot`

**The invariant.** In a source, the newest node is the
breadcrumb head `L` or `L + 1`, never further. `snapshot` keeps this true by
never creating a node while an earlier one is unfinished.

**Finishing a node.** Node `n` is finished by these steps, in this order:

1. For each node in `prune(n)`, in decreasing order of node number: read its
   `id`, destroy its backend snapshot (durable when the backend returns,
   `{concept:durable-backend}`), then delete its directory as in §4.2.
   Make the deletions durable. (The order is the rule of §6. In a one-step prune it
   makes no difference, because no member of `prune(n)` depends on another; it
   is kept so that there is one rule.)
2. Write the breadcrumb as in §3.4. It is the breadcrumb of §5.1 for a move
   to `H = n`, with `m = 0`, since a source has no quarantine rate:

   ```
   (n + 1,  max(cutoff(n), min(ts(n), E)))
   ```

   where, with `m = 0`, `cutoff(n) = A`, and `A` and `E = max(A, now)` are
   from the current breadcrumb and the clock. For the first node of a
   repository there is no breadcrumb, and it is `(1, min(ts(0), now))`.

   A source trusts only nodes it created, so it has no queue to rate-limit;
   hence `m = 0`. `A` is not used on a source, but this value is the one a
   mirror would hold had it ingested node `n` at once, which is the right
   starting point if a copy of the source is ever given a `mirror-config`.

Every part tolerates having been done already, so finishing a node can be
repeated from the start at any time. In particular, a node in `prune(n)`
whose backend snapshot is already gone is one whose deletion was interrupted
before its rename: only the directory remains to be deleted. A node already
renamed to `pending-deletion/` is simply absent from `snapshots/`.

Steps of the command, in order:

| # | Step | Changes |
|---|---|---|
| 1 | Open the repository: check `diffmonger-version` (§4.0), lock, read `initargs`, read `breadcrumb/cur`. List `snapshots/` and check that the repository can be carried on from (below); fail if not (`{concept:dir-listing-for-snapshotting}`). Check that the newest node's backend snapshot is in the dataset and matches its stored identifier (below); fail if not. Ask the backend for its version (`{concept:backend-version}`, below); fail if it cannot say | – |
| 2 | **Catch up.** If node `L + 1` is present (node 0, when there is no breadcrumb), finish it. If it cannot be finished, fail | repository, dataset |
| 3 | Choose node `N = L + 1` (0 for an empty repository) and its timestamp, `max(now, ts(L))`, reading the head's `id`; fail if it cannot be read (`now` for node 0) | – |
| 4 | Check explicitly that the Fenwick parent's backend snapshot exists in the dataset and matches its stored identifier; fail if not, saying that something has destroyed it and what to do (§17.3, “When the dataset has lost a snapshot”) | – |
| 5 | **Empty `temporary-snapshot/`** completely | scratch |
| 6 | Take the backend snapshot under the derived name for `N` (§3.2), durably (`{concept:durable-backend}`). If one already exists under that name, adopt it and remember that it is old | dataset |
| 7 | Build the node in `temporary-snapshot/`: `blob` from the backend's stream (full for node 0, otherwise incremental from the Fenwick parent), encrypted if enabled, and hashed as it is written; then `id`, with the checksum, the backend's version of step 1, encrypted if enabled, and the checksum of the parent's `id` (`{concept:id-chain}`) | scratch |
| 8 | Rename `temporary-snapshot/` to `snapshots/N/` — **commit point** | repository |
| 9 | Finish node `N` | repository, dataset |
| 10 | If step 6 adopted an old snapshot, repeat from step 3 for the next node | – |

Steps 2 and 9 are the same operation.

**Emptying the scratch** removes everything in it, unread. Nothing in the
scratch is ever needed again: a node is built there from the start each
time.

Rules:

- **Pruning comes after the commit point.** Nothing is deleted for a node that
  does not yet exist (design-rationale.md, “Why pruning comes after the
  commit”).
- **The node number needs no search.** After step 2 the newest node is `L`, so
  the next is `L + 1`. The listing of step 1 checks the state; it is not used
  to find the number, and no walk is involved
  (`{concept:dir-listing-for-snapshotting}`).
- **The state checked at step 1** (`{concept:dir-listing-for-snapshotting}`).
  From the listing of `snapshots/`, with breadcrumb head `L`:
  - `L` is present (if not, the repository is corrupt, §3.4);
  - above `L` there is nothing, or node `L + 1` alone, with a backend
    snapshot whose name, in its `id`, is the derived name (§3.2);
  - every node at or below `L` is in `alive-after(L)`: there are no
    leftovers.

  With no breadcrumb, the repository must be empty or hold node 0 alone,
  under its derived name.
  The derived name holds the tag of the breadcrumb in place
  (`{concept:breadcrumb-tag}`), so a node `L + 1` that has it is one that
  `snapshot` committed and did not finish. One that has another is not
  `snapshot`'s unfinished work: an interrupted `discard` left it (§8.16), or
  a sender put it into what was a mirror, whose breadcrumb no sender has
  seen. Finishing it would bring back a node the user had dropped, or trust
  one that has not waited. The name is compared by the backend driver, with
  no backend command; a backend that does not name its snapshots cannot
  compare, and skips this.
  This is invariant S1 asserted (repository-invariants.md). Anything else
  was not produced by `snapshot`, and `snapshot` refuses it and changes
  nothing, with a message that names the nodes concerned and says which
  remedy is for which case: if a `discard` was interrupted, it is run again
  (§8.16); on a copy of a mirror, and only there, `trust-all-and-prune`
  makes it a source (§8.8), which after an interrupted `discard` would
  trust the very nodes that were to be dropped. This is what happens
  when a copy of a mirror with nodes waiting, or with leftovers, is used as a
  source once its `mirror-config` is deleted. With `mirror-config`, `snapshot`
  refuses the repository before this check (§4.8).
  Nodes of `alive-after(L)` that are absent are not checked for: no
  repository needs its full alive-after set (§1).
- **The newest node's backend snapshot must be in the dataset** (step 1), the
  newest being `L`, or `L + 1` if it is present. If it is not, the dataset has
  been put back to before that node, or something has destroyed the snapshot,
  and `snapshot` changes nothing, catching up included. Its message says so,
  and that `discard`, here and on each mirror, lets the repository carry on
  from an older node (§8.16, §17.3). The dataset decides nothing by this: it is asked whether it holds
  what the repository says it should, and a wrong answer is a refusal (§11,
  principle 11). A backend that keeps later snapshots when it goes back
  passes, and `snapshot` carries on, which is right: the new node takes an
  unused number, is made from a parent that was checked, and records what the
  dataset then held. (Why: design-rationale.md, “Why `snapshot` asks for the
  newest node's snapshot”.)
- **The backend's version is asked for once, at step 1,**
  (`{concept:backend-version}`, §3.2) and recorded in every node the run
  makes, a node made from an adopted snapshot included: its `blob` is sent
  by this run's backend. If the backend cannot say, or cannot say
  everything (for ZFS, `zfs --version` fails, or prints nothing),
  `snapshot` fails, having changed nothing, catching up included, and its
  message names the command that failed and
  `ignore-version-failure=true`. With that parameter it goes ahead, with a
  warning, and the text recorded is what was gathered, followed by a line
  of diffmonger's own saying what failed. A text longer than an `id` holds
  is cut to fit, the cut marked by such a line, and is no failure. These
  lines are in the text, the only record there is, in the form
  `[diffmonger: …]`; a backend can print the same words. (Why:
  design-rationale.md, “Why `snapshot` fails when the backend cannot say
  its version”.)
- **The deletions come before the breadcrumb write,** the opposite order to
  the pruning routine (§6). (Why: design-rationale.md, “Why `snapshot` deletes
  before writing the breadcrumb”.)
- **Pruning one step needs no check.** Finishing node `n` deletes exactly
  `prune(n)`, a set known from `n` alone. By property 1 it contains no node on
  the Fenwick path of `n` or of `n − 1`, so both stay restorable whatever else
  is or is not in the repository. It cannot delete the breadcrumb head either:
  a node `k` dies at `k + 3·LSB(k) ≥ k + 3`, and the move is from `n − 1` to
  `n`.
- **`snapshot` refuses to run when it cannot catch up.** If step 2 fails, no
  snapshot is taken and the command fails. With an unconditional one-step
  prune this can only be an I/O error or a backend snapshot that is not as
  recorded, and both are "unexpected, do not mutate". The cost is accepted: a
  damaged repository stops taking backups, visibly, until someone looks.
- **If step 9 fails**, node `N` is already stored and stays. The next run
  finishes it at step 2 and goes on to take `N + 1`. The command fails, and
  its message says that node `N` was stored.
- **The stream passes through diffmonger.** The backend writes to a pipe;
  diffmonger reads it, encrypts it if encryption is enabled, hashes what it
  writes, and writes `blob`. This is true with and without encryption. So the
  checksum costs no second read, and no backend process ever holds `blob`
  open: one that outlives a killed diffmonger loses its pipe and stops.
- **`snapshot` is not rate-limited.** Quarantine limits only how fast a mirror's
  pruning advances; it does not apply to a node `snapshot` created.
- **Encryption needs only `keys/public`** (cryptographic-design.md §5.2).
- **Adoption** stores an older backend snapshot under the time of the rerun.
  The immediate second snapshot (step 10) is what captures the current data.
  What is adopted has the derived name, and so the tag of the breadcrumb in
  place (`{concept:breadcrumb-tag}`): a run of `snapshot` took it at step 6
  and did not commit it, and nothing has written the breadcrumb since.
- **Adoption meets only `snapshot`'s own snapshots**
  (`{concept:import-receives}`). A `snapshot-import` interrupted between its
  receive and its commit leaves a snapshot under its node's derived name.
  `snapshot` never meets it: the repository then holds
  `incomplete-repository`, which `snapshot` refuses (§4.6). Adopting it would
  be wrong for a node above `L + 1`: it would store data older than nodes
  `L + 1 … N − 1` under a current timestamp, silently (`zfs send -i` from
  `N`'s Fenwick parent, at or below `L`, succeeds). Nor does it meet a
  snapshot made under another breadcrumb (`{concept:breadcrumb-tag}`): that of
  a node dropped by `discard`, or of a run interrupted before a `discard`,
  where the `discard` was not given the dataset and left it, having written
  the breadcrumb anew (§8.16); or that of a node which
  a lost repository made, in a dataset that outlived it, when the repository
  carried on from is a copy of a mirror (§17.1), whose breadcrumb `receive`
  or `trust-all-and-prune` wrote. Each has another name than the one asked
  for, and stays in the dataset, harmlessly, until the user destroys it. What
  this does not cover is outside diffmonger's control: a repository's own
  files put back to an earlier state (§10).
- **Destroying a backend snapshot** is hugely destructive and happens only
  when everything is exactly as expected: the node is one being pruned
  legitimately, the name in its `id` has the form of §3.2 with that node's
  number, and the stored GUID matches. (The number keeps an `id` copied from
  another node from directing the destroy at that node's snapshot.) Anything
  else is an error, and nothing is destroyed. A snapshot that is already gone is not an
  error; one the backend cannot be asked about is (§4.11), and the node is
  kept.

What each interruption leaves:

| Interrupted | State | Next run |
|---|---|---|
| Before step 5 | Unchanged (apart from catching up) | Same `N` |
| During 5 | Partial scratch | Same `N` |
| Between 6 and 8 | Backend snapshot for `N`; partial scratch; repository unchanged | Same `N`; adopts the snapshot; then takes `N + 1` |
| Between 8 and the end of 9, or during step 2 | Node `N` present; breadcrumb still at `N − 1`; some of `prune(N)` may remain; possibly a `breadcrumb/tmp` | Step 2 finishes `N`; then creates `N + 1` |
| After 9 | Complete | – |

There are therefore two states a source can be in
between commands: newest node `L`, or newest node `L + 1`. The second is
recognised by the node itself, not by any marker.

A repository that holds nodes above `L + 1`, leftovers, or nodes and no
breadcrumb other than a lone node 0, was not produced by `snapshot` alone;
`snapshot` refuses it (step 1). `snapshot-import`, which creates nodes with
gaps in their numbers, leaves a repository that `snapshot` accepts once the
export has finished; until then, and for ever if it was interrupted, no
command but `snapshot-import` accepts it (§4.6, §8.5).

### 8.2 `receive`

The one command that is run on a mirror. It talks to `send` (§8.9) over a
two-way pipe, reads nodes from it, ingests them, and then prunes. Either end
may start the session (§9.1).

```
diffmonger receive R=<mirror> [cmd=<command> [=<argument> …]]
```

Besides `R` and `nolock` (§4.14), its one parameter is an optional `cmd`,
the command that starts `send` at the other end, which its companion
`cmd-ssh-args` (§4.15, `{concept:ssh-args}`) runs on the source host
without a forced command there, on which the mirror's safety does not
depend (§9.1); without `cmd`, `receive` talks over its own standard input
and output (§9.1). So, where the sender starts the session, the whole of
the forced command is `diffmonger receive R=<mirror>` (§9.4). It fails,
changing nothing, if there is no `mirror-config`.

1. Open the repository (§4.0, §4.1) and read `mirror-config`.
2. List `snapshots/`.
3. **Ingest** from the pipe (§9.2), then close both of the stream's
   descriptors, however ingestion ended.
4. **Prune** (§6).
5. If it started `cmd`, wait for it to exit.

The stream is closed before pruning and before waiting for `cmd`, so that
no session can hang (design-rationale.md, “The stream's encoding”).

Pruning runs whatever the outcome of ingestion: it depends only on what is
already in the repository and on quarantine. In particular a mirror whose
queue is full must still be able to prune, or it could never empty; and a
stream cut off part-way leaves a valid repository to prune.

| Situation | Exit | Changes |
|---|---|---|
| Ingested and pruned, or nothing new | 0 | maybe |
| Waiting on quarantine only | 0 | maybe (nodes ingested) |
| The stream was cut off: it ended before its end marker, or within a node | failure | maybe (nodes ingested, pruning done) |
| A node refused, or the limit reached (§9.2, §9.3) | failure | maybe (nodes ingested, pruning done) |
| The sender is behind the mirror, or has parted from it (§9.2) | failure | maybe (key entries taken, pruning done); no node ingested |
| Breadcrumb head not present, or its `id` unreadable (§3.4) | failure | maybe (nodes ingested); nothing deleted |

A failure names the node concerned and, where relevant, the nodes that are
missing. When ingestion and pruning both fail, both failures are reported.

`receive` is started by the sender, so its exit status and its messages go
to the sender, not to whoever administers the mirror. On the mirror, the
state is seen with `list-nodes` (§8.3; §10).

### 8.3 `list-nodes`

Never changes anything. Does not evaluate quarantine (§5).

- **By default it prints a table for humans,** one row per node in
  `snapshots/`, in increasing order: the node number, its timestamp, its
  backend snapshot name (for ZFS, the name of its ZFS snapshot; in clear in
  `id`, §3.2, so no passphrase is needed), and whether it is `trusted` (the breadcrumb head and its alive-after set),
  `quarantined` (above the breadcrumb), or `left over (to be deleted)`
  (§1). Every node is shown, so recent work
  waiting in quarantine is never hidden from someone looking for a backup.
  The table has the same shape whether or not anything is waiting, so that
  nobody mistakes it for output to feed a script: a header row (`node`,
  `timestamp`, `snapshot`, `status`), then the rows, in aligned columns, the
  timestamp in ISO 8601, UTC, to the second (`2026-11-30T19:27:08Z`). The
  snapshot's name comes from the sender, so every byte of it outside
  printable ASCII is shown escaped as `\xNN`, and a backslash as `\\`, as a
  slot's comment is (cryptographic-design.md §2).
- **It stops at the first node whose `id` cannot be read**
  (`{concept:honest-prefix}`). Every mode reads the `id` of every present
  node, in increasing order. The first that cannot be read, and every node
  above it, are not printed, in the table or by `show=`; warning 4 names it,
  and the exit status is 2.
- **`show=trusted`, `show=quarantined` or `show=all`** prints bare node
  numbers, one per line, for scripts: the present nodes in `alive-after(L)`,
  the present nodes above `L`, or both. Leftovers are never included. With no
  breadcrumb, `L` is the highest present node (§3.4). No other value of
  `show` is accepted. Nodes above the first `id` that cannot be read are
  never included (above).
- **Which printed nodes can be restored.** Every one (R7), unless warning 1
  or 2 below says otherwise, which only outside interference or an
  incomplete copy can cause. No alive-after set decides what is printed:
  every present node above `L` is listed, whatever any node's alive-after set
  says.
- **Warnings** go to stderr. They never change what is printed on stdout,
  and never change the exit status: a listing that works exits 0, and one
  that stops (above) exits 2. Each kind has its own message, naming the
  nodes concerned:
  1. **The trusted set is damaged:** the breadcrumb head is missing or its
     `id` cannot be read. Only outside interference or an incomplete copy can
     cause the first (R5); the second also a forged node that passed
     quarantine. With no breadcrumb, the head is the highest present node
     (§3.4), and the same check applies to its `id`.
  2. **A node cannot be restored:** for a node printed (in the table,
     leftovers included), a member of its Fenwick path is missing. An
     invariant is broken (R7), which only outside interference or an
     incomplete copy can cause. The message names the node and what is
     missing.
  3. *(No warning has this number.)*
  4. **A node's `id` cannot be read:** the listing stops below it (above).
     The message names it, says why, and says that every node above it came
     from the sender after it misbehaved, or, outside the threat model, that
     the disk or a copy is damaged.

  `show=trusted` gives warning 1, and warning 2 for trusted nodes;
  `show=quarantined` gives warning 2 for quarantined nodes; `show=all` and
  the table give both. Every mode gives warning 4. So a script that asks
  only for trusted nodes never sees quarantine warnings, but always learns
  that its list stopped short.

  Nothing is said of a node that is absent and that no present node is
  restored from, whatever alive-after set it belongs to: healthy
  repositories lack such nodes, and a repository keeps no record of the
  nodes it should hold (§9.2, §8.15; design-rationale.md, “Why no command
  reports an incomplete alive-after set”).
- **A compromised source** changes nothing here: its nodes are listed like
  any other. The same holds for `restore` and `export-repository`, which
  must stay fully usable on a mirror whose source has been compromised,
  since they are how it is recovered (§17).

### 8.4 `restore`

Read-only on the repository. Does not evaluate quarantine (§5).

- **With no `node`, and no nodes above the breadcrumb,** restores the
  breadcrumb head. (With no breadcrumb, that is the highest present node,
  §3.4.)
- **With no `node`, and nodes above the breadcrumb,** fails, changing
  nothing, with a message that names those nodes and their timestamps, up
  to the first whose `id` cannot be read, which it names as such
  (`{concept:honest-prefix}`), and offers the two choices:
  - `node=latest`: the highest-numbered node below the first `id` that
    cannot be read (the highest that `list-nodes` lists);
  - `node=trusted`: the breadcrumb head.

  (Why: design-rationale.md, “Why `restore` asks”.)
- **With `node=N`,** restores `N` when `N` is in `alive-after(L)` or `N > L`,
  and its Fenwick path is present (which R7 guarantees); otherwise fails.
  `node` takes `latest`, `trusted` or a node number, and nothing else. A
  node chosen by `latest` or `trusted` is checked in the same way.
  It reads the `id` of no node but those on `N`'s Fenwick path, so a node
  whose `id` cannot be read changes nothing for any `N` whose path avoids
  it (`{concept:honest-prefix}`); one on the path makes `restore` fail,
  naming it, before anything is sent to the backend. So does a node on the
  path that does not belong with its parent (`{concept:id-chain}`).
- **Refuses** a node that the breadcrumb says should have been deleted, and a
  node that depends on one. (By property 3 the second case cannot occur for an
  allowed node; the check on the target is sufficient.)
- **If the breadcrumb head is not present** (§3.4: only through outside
  interference or an incomplete copy), there is no default, and
  `node=trusted` fails. The message names the nodes that can be restored.
  `node=N` works as usual.
- **Leftovers** (§1) are refused, by the rule above, although their Fenwick
  paths are present (R7): they are left over only by accident, and should
  already have been deleted.
- Works on a source, on a mirror, and on a replica copied back to a
  filesystem, with or without `mirror-config` (`{concept:mirror-differs-only-by-mirror-config}`). A replica may have been caught
  part-way through a sync; a node whose files are incomplete there fails to
  restore, and an older node is chosen by naming it. `restore` does not
  compare a `blob` with its checksum; `verify` (§8.15), run on the copy
  first, does, and so finds such a node before anything is sent to the
  backend.
- **It leaves the dataset at `N`,** whatever the dataset held before, newer
  or older (design-rationale.md, “Why `restore` rolls back”). For each node
  on the Fenwick path, in increasing order: skip it if its backend snapshot
  is already in the dataset with the stored identifier; otherwise receive
  it. Each receive first discards every snapshot after its base, and every
  change since it, so once one node is received every later node of the
  path is received too, and the dataset ends at `N`. If nothing was
  received, the whole path is present and the dataset may hold snapshots
  after `N`, or changes since it: `restore` rolls the dataset back to `N`'s
  snapshot. An interrupted restore is continued by running it again.
- **Restoring is destructive to the target dataset:** every snapshot after
  the point it receives from or rolls back to is discarded, whoever made it,
  and so is every change made since that point; for ZFS, a rollback
  discards every later bookmark too. A rollback that would destroy anything
  else (for ZFS, a clone of a later snapshot) fails, destroying nothing.
  The user documentation must say so.
- **Never onto a dataset that `snapshot` uses,** except to go back for good
  (§17.3). Which dataset that is,
  `restore` cannot know in general (another repository may take snapshots
  of it), so keeping a restore off such a dataset is the user's
  responsibility, and the user documentation must say so. A restore onto a
  source's own dataset that discards the backend snapshot of its newest node
  leaves every later `snapshot` failing at its step 1 (§8.1), until
  `discard` is run on the source (§8.16). To look at old data, restore into a
  separate dataset, and copy back what is wanted.
- **It changes nothing in the repository, whatever dataset it is given:** a
  restore onto the source's own dataset is not recorded. (Why:
  design-rationale.md, “Why `restore` leaves the repository alone”.)
- **Nothing else may use the target dataset during a restore:** no other
  diffmonger command, on this or any other repository, and no other program.
  diffmonger does not enforce this (§10); the user documentation must say so
  explicitly. A restore from a mirror goes to a separate dataset, never the
  live one (§17).
- **With encryption,** the repository secret is found before anything is
  sent to the backend, and the command fails if it is not
  (cryptographic-design.md §5.3). The node is chosen and checked first, so
  that a refusal comes before the passphrase is asked for.

### 8.5 `export-repository` and `snapshot-import`

`export-repository` reads a repository's nodes, up to a given node, and for
each one runs a command (normally `snapshot-import` on a new repository)
that receives the node's backend stream into its own dataset and stores the
node afresh. Which node it exports up to is chosen exactly as for `restore`
(§8.4), including failing and asking when nodes are above the breadcrumb.

**What is replayed: the present nodes in `alive-after(N)`,** in increasing
order, where `N` is the node exported up to. Nothing outside `alive-after(N)`
is replayed, whatever is present. (Why: design-rationale.md, “What an export
replays”.)

**A node whose `id` cannot be read** (`{concept:honest-prefix}`). Export
reads the `id` of no node above `N`, so an export to any `N` below the
first such node is complete and exits 0. If one is among the nodes to
replay: on `N`'s Fenwick path, export fails, naming it, before it starts
the command; otherwise export leaves it out, and with it every node to
replay whose Fenwick path contains it, replays the rest, and exits 2,
naming what it left out and saying that `N`, above an `id` that cannot be
read, came from the sender after it misbehaved, unless the disk or a copy
is damaged. What it replays stays closed under Fenwick parents.

If a node to replay does not belong with its parent (`{concept:id-chain}`),
export fails, naming it, before it starts the command.

The result is at most `alive-after(N)`, and usually less (property 6), which
is allowed (repository-invariants.md S3). It is closed under Fenwick parents
(property 3), so `N` and every replayed node keep their whole Fenwick path.
It holds nothing dead at `N`, so the new repository holds no leftovers once
its breadcrumb is at `N`, which `snapshot`'s check requires (§8.1,
`{concept:dir-listing-for-snapshotting}`). In particular no leftover is ever
replayed.

**Import receives; export only reads** (`{concept:import-receives}`). Every backend snapshot of the new repository is
created by its own `snapshot-import`, under its own derived name, so the old
repository's names never appear in the new dataset.

**`export-repository`** never runs the backend, and takes no dataset and no
receive options. For each replayed node `k`, in increasing order, it starts
the command and writes on its standard input:

1. a header: a protocol identifier, the repository's driver's identifier
   (§3.1), then `N`, `k`, `ts(k)` and `k`'s backend identifier from its
   `id`, self-delimiting, so that import knows where the stream begins. It
   is a message as in §9.6, of at most 4 KiB, whose fields are `uuid`,
   `uuid`, `u64`, `u64`, `i64` and `bytes` (`ExportHeader`,
   `src/Formats.hpp`; a new protocol identifier whenever the header
   changes). The protocol identifier names the framing; the driver's names
   what the stream and the backend identifier are, which only the same
   driver can import (`{concept:driver-per-build}`). `N` is in every header because import must know
   which node is the export's last (step 5), and export already knows it,
   as its own `node=`. A parameter to import would make the user repeat it
   in `cmd`, unchecked;
2. `k`'s backend stream, decrypted with the old repository's keys if it is
   encrypted.

It then waits for the command, and stops at the first failure. When both
sides fail, the error reported is the one that explains the other: a
decryption error that cut the stream short is the cause; a write that
fails with `EPIPE` means the command failed first. Since export touches no
dataset, the command may run on another machine (`cmd-ssh-args=host
cmd=diffmonger =snapshot-import …`, §4.15, `{concept:ssh-args}`); the
plain stream then crosses that connection, as with `zfs send | ssh`. The
old passphrase stays in export, which finds the old repository's secret as
`restore` does (§8.4), `keyslot-file=` included (cryptographic-design.md
§5.3), and no key slot is copied: import seals each node to the new
repository's own sealing public key, given to its `init` (§8.6, §17.2).

**`snapshot-import`**, given node `n` and its stream by the export, with the
new repository's `dataset=` and receive options, and optionally
`after-initial-receive` (step 4) and `ignore-version-failure` (step 2) (it
first opens the
repository, and reads the header, refusing a wrong protocol identifier,
another driver's identifier, before it runs anything, or `n > N`). It is the one command that opens a repository holding
`incomplete-repository` (§4.6). Like `snapshot`, it refuses a repository
holding `mirror-config` (§4.8):

1. Refuses, changing nothing, unless:
   - for `n = 0`, the repository holds no node, no breadcrumb and no
     `incomplete-repository`;
   - for `n > 0`, the repository holds `incomplete-repository` with the
     header's `N`, `n` is above every present node, `n`'s Fenwick
     parent is present, and the header's `ts(n)` is not below the timestamp
     of the newest present node (R11).

   Within one export this always holds. It fails for a second export into
   the same repository, and for an import run by hand outside an export.
2. For `n = 0`, checks, changing nothing, that the dataset does not exist
   (an explicit check, not only the backend's refusal), asked as §4.11 says:
   import refuses a dataset that exists, and one about which nothing is
   known. The receive below is also without `-F`, so one created meanwhile is
   refused by the backend.
   So import's dataset is one it created, holding nothing the new
   repository did not put there. This holds even with `-F` in the user's
   `initial-receive-args`; what else those arguments do (`-d`, `-e`
   change the name received into) is the user's business.

   Then, for every `n`, import asks its backend for its version, as
   `snapshot` does at its step 1 and with the same `ignore-version-failure`
   (§8.1, `{concept:backend-version}`): the node records the version of the
   backend that imports it, which sends its `blob` (step 4), not the one
   the exported node records, which stays in the old repository. Nothing
   has been changed or received at this point, so a backend that cannot say
   stops an export at its first node, with nothing to delete; one that
   stops saying partway through fails that import as anything else does.
   (Why: design-rationale.md, “Why an import records its own backend's
   version”.)
3. For `n = 0`, creates `incomplete-repository` (`N` and the dataset,
   §3.6) and makes it durable (§4.4). From here until it is removed (step
   5), every other command refuses the repository, so whatever an
   interruption leaves (nodes, a received snapshot with no node, a partial
   scratch) is never acted on: the repository is deleted, with its dataset,
   and the export run again. Then, for every `n`, import empties
   `temporary-snapshot/` and receives the stream under `n`'s derived name:
   for `n = 0` a full receive without `-F`; otherwise an incremental
   receive with `-F`, started only if the Fenwick parent's backend snapshot
   exists and matches its stored identifier (§4.11; as `snapshot` step 4).
   The `-F` rolls the dataset back to the parent's
   snapshot, destroying this repository's own snapshots of every node
   received after the parent (replaying `alive-after(62)`, 58 is destroyed
   when 60 is received from 56; at the end the dataset holds `N`'s Fenwick
   path). In a complete export that is harmless: none of them is the
   Fenwick parent of a later replayed node (the increasing order of a set
   closed under Fenwick parents guarantees it), the next node after `N` has
   its parent on `N`'s path, a snapshot already gone is not an error when
   pruning, and the blob is the backup. In an interrupted one it is not
   harmless, which is one reason for `incomplete-repository`
   (design-rationale.md, “Why `incomplete-repository` exists”).
   The backend matches the stream's source by GUID, whatever its name: the
   parent was received from the old repository's stream, so it carries the
   old snapshot's GUID under this repository's name (confirmed on real
   ZFS).
4. Builds and commits the node exactly as `snapshot` does in steps 7 and 8,
   from the snapshot just received, keeping the exported timestamp. The
   received snapshot's identifier is the one the backend reports when the
   receive ends: the Controller cannot work it out, since not every backend
   names snapshots in advance. Before the build, import checks that it is
   the snapshot the header promised: the backend computes the expected
   identifier from the header's old identifier and `n`'s derived name,
   and import fails, naming both, if they differ. The stream was then not
   the node its header claims. For ZFS the expected identifier is the old
   snapshot's GUID under `n`'s derived name: a receive keeps the sent
   snapshot's GUID (confirmed on real ZFS). The receive is durable when it
   ends (`{concept:durable-backend}`, §4.10), before the commit records
   it. A backend that cannot
   know the identifier in advance (one whose names are made at creation,
   such as a commit hash) skips the check. The blob is sent afresh from
   this dataset under this repository's parameters (for ZFS, its `raw`,
   §4.13), not copied from the incoming stream.

   For `n = 0`, between the check and the build, import runs
   `after-initial-receive` if it is given: a command, the program first
   and then its arguments, run as given (or through `ssh`, with
   `after-initial-receive-ssh-args`, §4.15, `{concept:ssh-args}`), with
   standard input from `/dev/null` (import's own is the export stream) and
   without the lock (§4.1). If it fails, import fails, and the repository
   is deleted with its dataset and the export run again, as after any
   failure of import. What it does is the user's business: diffmonger
   anticipates nothing about the received dataset, and gives the user this
   one point, between node 0's receive and its send, which nothing else
   can reach. Its use is to make the dataset ready for the sends, such as
   loading the key of a dataset received raw from a ZFS-encrypted source
   into a non-raw repository (§4.13). The export gives every import the
   same command line, and only node 0's runs it. (Why:
   design-rationale.md, “Why import runs a command of the user's after
   node 0's receive”.)
5. Finishes node `n` exactly as `snapshot` does (§8.1, "Finishing a node"),
   with the same primitive. The deletions find nothing present: nothing
   dead at the export's `N ≥ n` is replayed, so nothing in `prune(n)` is
   there. Import therefore never deletes anything itself (the rollback of
   step 3 is the backend's). The breadcrumb written is
   `(n + 1, max(cutoff(n), min(ts(n), E)))` with `m = 0`. For `n = N`,
   import then removes `incomplete-repository`, durably, after the
   breadcrumb write is durable (§4.4). That is the export's last step; the
   repository is now usable.

So the check before destroying a backend snapshot (§8.1: the name in `id`
has the form of §3.2 with that node's number) holds for
imported nodes as for any other. An old repository still run against the
new dataset (a forgotten scheduled `snapshot`) finds none of its snapshots
there, and fails at step 1 without changing anything.

Nothing else may use import's dataset while an export runs; diffmonger does
not enforce this (§10). It is a new dataset in any case (step 2). Nothing
else can use the new repository: `incomplete-repository` refuses every
other command, including between two imports, when the lock is free (§4.6).

**An export into the repository being exported**
(`cmd=diffmonger =snapshot-import =R=<that repository> …`) waits for ever:
export holds the repository's lock while the command runs, and
`snapshot-import` waits for it (§4.1). Nothing is changed, and the import
would be refused in any case (step 1: node 0 is present). diffmonger does
not detect it; the user documentation must say not to do it. (Why:
design-rationale.md, “Why an export into itself is not detected”.)

What an interruption leaves:

| Interrupted | State | Next |
|---|---|---|
| In node 0's import, before `incomplete-repository` is created | Unchanged: the repository is empty, and the dataset was never created | The export can simply be run again |
| Anywhere after that, until the file is removed | `incomplete-repository`, and whatever the export had done | Every command refuses (§4.6). Delete the repository and import's dataset, and export again |
| After the removal | Complete | – |

A run that stopped after the breadcrumb write for `N` but before the
removal is complete in content, but refused like any other. Recognising it
(the breadcrumb at `N + 1`) would be one more rule for a rare case, and a
rerun costs time, not data.

**An interrupted export is not resumed.** Running it again into the same
repository is refused at the first node, changing nothing: the repository
holds `incomplete-repository`, and its dataset exists (steps 1 and 2). The
one exception is the first row above, where nothing was changed. The
recovery is to delete the new repository and its dataset and export again
from the start, with whatever options. Until then the new repository is
unusable by design (§4.6). Exporting is never the only way to reach the
data: `restore` reads the old repository directly.
(Why: design-rationale.md, “Why an interrupted export is not resumed”.)


This is the supported way to obtain a repository with new keys after an attack
in which the passphrase may have become known (§17.2), and to change a
repository's `init` parameters. It carries the backend's snapshots across as
they are: it changes how they are stored (diffmonger's own parameters, and the
form of the backend's send, for ZFS `raw`), and promises nothing about the
dataset's properties. For
example, it is not a way to re-encode existing data under a different ZFS
compression or encryption.

### 8.6 `init`

```
diffmonger init R=<repository> [encryption=false] [<the driver's init parameters>]
```

For example `diffmonger-zfs init R=<repository> encryption=false raw=true`.
The arguments, the core's parameters and the driver's, are stored in
`initargs` as given, less `R`, after the two grammars' identifiers (§3.1);
the driver
is the build's, written into `diffmonger-version` (§4.14).

`init` creates a source. The repository directory must not exist: `init`
creates it with `mkdir`, and fails, changing nothing, if anything already
exists under that name. It creates the directory only, never a missing parent,
since creating parents would also succeed on an existing directory. It then
creates everything else, and writes `diffmonger-version` last. It takes no lock (§4.1).

- **Two `init`s at once** cannot build the same repository: `mkdir` is atomic,
  so exactly one succeeds and the other fails with `EEXIST`.
- **An `init` pointed at the wrong directory** changes nothing there.
- **An interrupted `init`** leaves a directory without `diffmonger-version`.
  That file is the one thing that makes a directory a repository (§4.0), so no
  command will open it, and running `init` again fails because the directory
  exists. Recovery is to delete the directory and run `init` again, which is
  safe because it is not a repository.
- **Cost.** A repository cannot be a directory that already exists, such as
  the root of a dedicated filesystem or a directory prepared with particular
  ownership or permissions; it goes in a subdirectory of one instead. The
  user documentation must say so, with the recipe for a mirror (§8.7).
- The new directory is made durable (an `fsync` of its parent) before
  anything is created in it (§4.4, §4.9).

**Keys.** With encryption enabled, `init` reads the repository key on
standard input, and writes its public keys and first key slot
before `diffmonger-version` (cryptographic-design.md §5.1).

**Order.** `init` creates its entries in the order of §4.9
(`{concept:initiation-order}`).

### 8.7 `init-mirror`

```
diffmonger init-mirror R=<mirror> min-duration-between-snapshots=<duration>
```

Creates an empty mirror. The parameter is required.

1. Create `<mirror>` with `mkdir`, failing if it exists, exactly as `init`
   does (§8.6).
2. Create the empty directories `snapshots/`, `user-data/`, `keys/` and
   `breadcrumb/`, as `init` does, and write
   `mirror-config` with the arguments given (§3.5), in the order of §4.9
   (`{concept:initiation-order}`). Keys are not
   copied here: the first `receive` brings `keys/public`, and every
   `receive` the key slots and tombstones the mirror lacks (§9.2).
3. Write `diffmonger-version`, last.

The user running `init-mirror` (normally the user `receive` runs as) needs
write access to the parent directory. A typical setup: the administrator
creates `/srv/mirrors/` owned by that user, who then runs
`diffmonger init-mirror R=/srv/mirrors/<name> …`.

The mirror has no `repository-uuid`, `initargs`, key slots or nodes yet. The
first `receive` writes the sender's `repository-uuid`, `keys/public` and
`initargs`, in that order, then brings in key slots and nodes (§4.9, §9.2;
`{concept:initiation-order}`).

Creating the mirror and letting a sender run `receive` on it are the
deliberate acts by which the mirror's administrator first trusts a source.
From the first `receive` on, the mirror is tied to that source: it is tied
by the first thing that `receive` writes, and `receive` refuses a sender
whose `repository-uuid` differs (`{concept:mirror-streaming}`). If a first
`receive` from the wrong source is interrupted, the mirror stays tied to
that source; it is deleted and made again with `init-mirror`.

### 8.8 `trust-all-and-prune`

Moves HEAD to the newest node and prunes, ignoring quarantine: the pruning
routine of §6 with `mindur = 0`. Nothing else.

- It is offline, like `receive`'s pruning: no dataset, no passphrase.
- It deletes, and it does not ask. What it will do can be seen beforehand with
  `list-nodes`.
- **It is run only on a repository with no live dataset of its own:** a
  mirror or a copy of one, which never takes a snapshot, or a source whose
  dataset is lost. It runs no backend command, so the backend snapshots of
  the nodes it deletes are left where they are: a mirror's are the
  source's, which the source's own `snapshot` prunes, and a lost dataset's
  are gone with it. On a source with a live dataset whose
  newest node is `L + 1` (a `snapshot` interrupted after its commit), it
  would delete the directories of `prune(L + 1)` and leave their backend
  snapshots in the dataset, referred to by no node (repository-invariants.md
  S7); finishing that node is `snapshot`'s. diffmonger does not check this;
  the user documentation and the command's help must say it.
- In recovery it comes before the restore into a new dataset (§17.1): run
  after it, it could delete nodes whose snapshots the restore has just put
  there.

Its purpose is to let a copy of a mirror become a source
(`{concept:mirror-differs-only-by-mirror-config}`), and to trust everything
in a source whose dataset is lost, its unfinished node `L + 1` included,
before recovering from it. `snapshot` refuses a
repository holding `mirror-config` (§4.8), and one with nodes waiting above
the breadcrumb (§8.1); with `mirror-config` deleted and after
`trust-all-and-prune`, the newest node is the breadcrumb head, and
`snapshot` works once the head has been restored into the dataset. That is
the way to carry on from a copy of a mirror (§17).

The sender must never be able to run it: it bypasses quarantine. That is why
the sender must be able to run exactly `diffmonger receive R=<mirror>` on the
mirror host, and nothing else (§9.4).

### 8.9 `send`

```
diffmonger send R=<repository> [cmd=<command> [=<argument> …]]
```

Streams the repository's nodes to a mirror's `receive`
(`{concept:mirror-streaming}`). `cmd`, if given, is the command that starts
`receive` at the other end, given as a vector, as for `export-repository`.
Without it, `send` talks over its own standard input and output, as when the
mirror starts the session (§9.1). For example:

```
cmd=ssh =backup@mirror-host                              # forced command on the mirror host (§9.4)
cmd=sudo =-u =mirror =diffmonger =receive =R=/srv/mirror
cmd=diffmonger =receive =R=/srv/mirror
```

Its companion `cmd-ssh-args` (§4.15, `{concept:ssh-args}`) runs `receive`
on the mirror host with no forced command there, so the sender is not
confined (§9.4), as when `diffmonger … receive` is run directly: it suits
only testing.

1. Open the repository (§4.0, §4.1). The lock is held to the end, so no
   `snapshot` changes the repository while it is being sent. Make
   `snapshots/` and the repository's root durable (§4.4).
2. Set up the stream (§9.1): start `cmd`, with a pipe to its standard input
   and one from its standard output, its standard error passed through; or,
   without `cmd`, take over the process's own standard input and output.
3. Write the content of `diffmonger-version`; read `receive`'s, and its
   report (§9.2 step 1, §9.6). Fail, sending nothing more, if `receive`'s
   is not this build's or the mirror's `repository-uuid` is not this repository's.
4. Send this repository's `repository-uuid`, `initargs` and `keys/public` (if
   it has one), and which node is its newest (§9.6); every entry of `keys/`
   named by a fingerprint, slot or tombstone, with its fingerprint; every
   present node above the mirror's greatest node, in increasing order of node
   number; and the end marker.
5. Close both of the stream's descriptors, whatever happened; then, if it
   started `cmd`, wait for it to exit.

`send` changes nothing in its own repository, and needs no passphrase and no
dataset. It sends every present node above the mirror's greatest node: in a
source that includes an unfinished node `L + 1`, whose Fenwick path is
present (R7); from a mirror, which may itself send to another, it includes
quarantined nodes.

When the mirror holds a node above this repository's newest, `send` has no
node to send, and sends the rest as always; `receive` takes the key entries
and then refuses (§9.2).

The checks of step 3 only make a misdirected `send` fail early. They are not
security: `receive` makes every check itself.

If `receive` stops reading (it has refused a node), the writes of `send` fail
and it stops sending. Whichever command started the session exits with
failure if anything failed at either end, and otherwise with the other end's
exit status, so that warnings reach the user unchanged. The command that did
not start the session reports only its own outcome.

### 8.10 `show-init`

```
diffmonger show-init R=<repository> [nullsep=true]
```

Prints the arguments stored in `initargs` (§3.1), that is, the arguments
`init` was given. By default they are printed on one line, each quoted for
the shell by `bash` (`{concept:requires-bash}`, §4.10), after
`diffmonger-zfs init R=<repository>` (the build's name, §4.14; the
repository as given on the command line, quoted likewise), so that the line
reads as the command that made the repository. With `nullsep=true`, only the stored
arguments are printed, each followed by a NUL byte, for scripts.

- It never changes anything, so it accepts `nolock=true` (§4.1).
- It prints the arguments as stored and does not parse them. So it makes no
  grammar check (§3.1), and works whatever grammar they are written in.
- Like every command, it refuses a repository holding
  `incomplete-repository` (§4.6).
- On a mirror with no source yet (no `initargs`, §4.9) it fails, changing
  nothing.

### 8.11 `set-mirror-config`

```
diffmonger set-mirror-config R=<mirror> min-duration-between-snapshots=<duration>
```

Replaces `mirror-config` (§3.5) with the arguments given. It takes the
parameters of `init-mirror`, required ones included, and replaces the whole
file: nothing is merged with what was there.

- It opens the repository like every command that writes (§4.0, §4.1,
  §4.6), and checks the arguments before changing anything.
- It writes the file as a scratch write through `temporary-file/` (§9.2),
  durably (§4.4). Before the rename the old file stands; after it, the new
  one.
- It refuses, changing nothing, a repository with no `mirror-config`. A
  mirror is made only by `init-mirror` and its first `receive` (§8.7); this
  command only changes one.
- The next `receive` uses the new rate; nothing else changes.

### 8.12 `show-mirror-config`

```
diffmonger show-mirror-config R=<repository> [nullsep=true]
```

Prints the arguments stored in `mirror-config`, as `show-init` prints
`initargs` (§8.10): by default on one line, each quoted for the shell by
`bash` (`{concept:requires-bash}`), after
`diffmonger-zfs init-mirror R=<repository>` (the build's name, §4.14), so
that the line reads as the
command that made the mirror, or would make one like it, with its current
configuration; with `nullsep=true`, only the stored arguments, each followed
by a NUL byte.

- It never changes anything, so it accepts `nolock=true` (§4.1).
- Like `show-init`, it prints the arguments as stored, without parsing them
  or checking their grammar.
- It fails, changing nothing, if there is no `mirror-config`.

### 8.13 The commands that need a passphrase

`create-repository-key`, `create-keyslot`, `create-retirement-token` and
`verify-keyslot`: cryptographic-design.md §3. They are run on a trusted
machine (§12), and none changes a repository.

### 8.14 Key slots in a repository

`import-keyslot`, `list-keyslots`, `dump-keyslot` and `retire-keyslot`:
cryptographic-design.md §4. None needs a passphrase.

### 8.15 `verify`

```
diffmonger verify R=<repository>
```

Checks, with no key, that the whole repository is as diffmonger leaves it:
that its files hold the bytes that were written, and that it keeps every
invariant of repository-invariants.md §1 that holds of the repository's
state alone, whatever was interrupted. It works on a source, a mirror, or
a replica copied back to a filesystem, encrypted or not. It does not show
that a node can be restored: only a restore does (§8.4).

- It never changes anything, so it accepts `nolock=true` (§4.1). It does
  not evaluate quarantine (§5), and runs no backend command.
- Opening the repository checks `diffmonger-version` (R0), `initargs`'
  checksum and `breadcrumb/cur` (R2), and refuses an unfinished export
  (§4.6), as for every command. Then it checks, in this order:
  1. the layout (§2): `snapshots/`, `keys/` and `breadcrumb/` are
     directories;
  2. the identity: the checksum (§3) of `repository-uuid`, `keys/public`,
     every key slot and tombstone, and `mirror-config`, each decoding;
     `initargs` and `mirror-config` parsing as their commands would parse
     them; with `initargs`, a `repository-uuid` (R13) and a `keys/public`
     exactly when encryption is enabled (R14); without, no node, key slot
     or breadcrumb (R13); and every key slot valid under `keys/public`
     (R14);
  3. with a breadcrumb, that its head is present (R5);
  4. every present node, in increasing order: that its `id` matches its
     checksum, decodes and names its node, and holds a session key exactly
     when encryption is enabled (cryptographic-design.md §2); that every
     node on its Fenwick path is present, and that it belongs with its
     parent (R7, `{concept:id-chain}`); that its timestamp is not
     below the node before it (R11); and that its `blob` matches the
     checksum in its `id`.

  It does not decode the backend's snapshot identifier inside an `id`
  (`{concept:honest-prefix}`): that is the backend's, and a mirror stores
  it as its sender sent it (§9.2). Nor does it check what depends on how
  the repository is used, which a copy cannot tell: a source's invariants
  (repository-invariants.md §2), leftovers (R4), the states without a
  breadcrumb (R12), the mirror's limit (§9.3), or whether any node's
  alive-after set is whole (§9.2). Of a tombstone, only its checksum can be
  checked: the slot it replaced is gone.
- **It shows that what is present is undamaged, not that nothing is
  missing.** A node that no present node is restored from can be absent,
  skipped by a copy or deleted from outside, and nothing in the repository
  says that it was there, so no command reports it (§8.3). Whether a copy
  is complete is found by comparing it with its original: the same output
  of `list-nodes show=all` from both, then `verify` of the copy. Likewise a
  key slot can be missing, or replaced by a made-up tombstone, or a retired
  one put back in place of its tombstone: that is found by comparing the
  output of `list-keyslots` with a mirror's. The user
  documentation must say so. (Why: design-rationale.md, “Why `verify`
  does not look for a missing node”.)
- **It fails at the first problem,** naming the file and what is wrong,
  and exits 1 (§4.5): a repository with any damage is damaged, and which of
  its nodes can still be restored is what `list-nodes` and `restore` say
  (design-rationale.md, “Why `verify` stops at the first problem”). With no
  problem it prints nothing and exits 0.

### 8.16 `discard`

```
diffmonger discard R=<repository> after=<node> [dataset=<dataset>]
```

Drops every node above `after`, so that the repository can carry on from
there: a source whose dataset has been put back, or a mirror whose source has
parted from it (§17). It needs no passphrase. Without a dataset it is the same
on every repository and for every backend, and runs no backend command. Given
a source's dataset, with the driver's parameters (for ZFS, `zfs-cmd`), it also destroys there the
backend snapshots of the nodes it drops. `after` is a node number, and that
node need not be
present: a mirror may have pruned it. Below, `g` is the highest present node
at or below `after`; there is one in any repository that holds a node, since
node 0 is on every Fenwick path and never dies.

1. Open the repository (§4.0, §4.1).
2. List `snapshots/`. If no node above `after` is present, say so, change
   nothing and exit 0.
3. Check, changing nothing, and fail unless:
   - a node at or below `after` is present, and the breadcrumb head, if there
     is a breadcrumb;
   - every node on `g`'s Fenwick path is present, its `id` can be read, and
     it belongs with its parent (`{concept:id-chain}`);
   - with a dataset: the repository holds no `mirror-config`; the dataset
     holds `g`'s backend snapshot, with the stored identifier (§4.11); and
     the `id` of every node above `after` can be read.

   Without a dataset the `id` of no node above `after` is read, so a forged
   node is dropped like any other.
4. With a dataset, if node `L + 1` is absent and above `after`: destroy the
   backend snapshot under the derived name (§3.2), if there is one. It is an
   interrupted `snapshot`'s (repository-invariants.md S7): had that run
   finished, its node would be among those dropped; and the next step ends
   the breadcrumb under which it could be adopted.
5. Remove `temporary-snapshot/` and `pending-deletion/`, as the pruning
   routine does before its breadcrumb write (§6 step 2). Then
   write the breadcrumb `(min(g, L) + 1, A)`, with `A` as it is, as in §3.4,
   and so with a new tag (`{concept:breadcrumb-tag}`). It is written even
   when the head does not move: node `L + 1` may be among the nodes to drop,
   and its number is about to be used again. With no breadcrumb (a mirror
   whose first `receive` was interrupted, repository-invariants.md R12), none
   is written.
6. For each present node above `after`, in decreasing order: with a dataset,
   destroy its backend snapshot, as `snapshot` does that of a node it prunes
   (§8.1, "Destroying"); then delete the node, as in §4.2.

Rules:

- **Whoever administers the repository runs it, never the sender,** which can
  run `receive` alone (§9.4). It deletes, and it does
  not ask; `list-nodes` shows beforehand what will go. The user documentation
  must say that on a mirror it is run only once the node to carry on from
  has been restored and looked at, since the mirror may hold the only good
  copy.
- **Giving the dataset is the user's to remember.** With it, the dataset is
  left holding no backend snapshot of a dropped node, nor an interrupted
  `snapshot`'s. Without it they are left as they are. For ZFS, a dataset that
  was put back to a node's snapshot, by `zfs rollback -r` or by `restore`
  (§8.4), holds no snapshot taken after that one, and so none of theirs; a
  dataset that was not put back, or a backend that keeps later snapshots when
  it goes back (§17.3), holds them until the user destroys them one by one.
  They are harmless: each carries the tag of an earlier breadcrumb, so
  `snapshot` never takes one for its own (§8.1, `{concept:breadcrumb-tag}`),
  and no command looks for them (§4.11). The user documentation must say to
  give the dataset whenever the source has one; that snapshots left take
  space until they are destroyed; and that once the nodes are gone only
  `list-nodes`, run before the `discard`, gave their names (§8.3).
- **It destroys only a snapshot that is exactly the one meant,** as `snapshot`
  does (§8.1): the name in the node's `id` has the form of §3.2 with that
  node's number, and the stored GUID matches. One that is absent is not an
  error; anything else is, and nothing is destroyed. The live data is never
  touched.
- **A mirror has no dataset** (§11, principle 6), so a repository holding
  `mirror-config` is refused one. A copy of a mirror that is to become a
  source is discarded from before its dataset exists (§17.1), so in the
  procedures the `id`s destroyed from are a source's own; and whatever an
  `id` says, the rule above holds.
- **With a dataset it asks what the next `snapshot` will:** whether the
  dataset holds `g`'s backend snapshot. A dataset that is the wrong one, or
  that was put back to before `g`, is refused before anything is dropped.
  Without a dataset it does not ask; the next `snapshot` does (§8.1 step 1),
  and refuses, changing nothing.
- **Its source can carry on into it.** Whatever the source sends next is
  above `g`, and each node on its path at or below `g` is on `g`'s path, so
  it is present; and it is the source's own version whenever `after` is a
  node at which the two had not yet parted.
- **`after` may be too low, at little cost, but not too high.** Too low on a
  mirror, and the next session brings back every node dropped that the source
  holds. Too high, and nodes of the other history remain: the two have parted
  as before (§17), and `discard` is run again.
- **Nodes that were dead are not brought back.** A node at or below `g` that
  had died before the discard, and would be alive at `g`, is gone. No
  repository needs its full alive-after set (§1).
- **Quarantine only becomes stricter:** with `A` unchanged, `cutoff(M)` (§5.1)
  is later the lower the breadcrumb head is.
- **A replica** of the repository must be made so that a node's files are
  replaced when a number is used again (§10).

**Interruption.** Before the breadcrumb is written, nothing in the repository
has changed but the scratch (§2); a snapshot destroyed at step 4 was no node's. After
it, the nodes not yet deleted are above the breadcrumb head, each with its
Fenwick path and, in a dataset, its backend snapshot, and running `discard`
again finishes the work: with the dataset, destroying as it deletes; without,
leaving those snapshots. On a mirror they
are nodes waiting in quarantine, like any others. On a source, `snapshot`
refuses them (§8.1 step 1). That holds when node `g + 1` alone is left, which
would otherwise look like an unfinished `snapshot`: its backend snapshot was
made under an earlier breadcrumb than the one `discard` wrote.

(Why: design-rationale.md, “Why `discard` exists”.)

### 8.17 `dump-backend-versions`

```
diffmonger dump-backend-versions R=<repository>
```

Prints the backend's version that each node records
(`{concept:backend-version}`, §3.2), for every present node, in increasing
order. It is the one command that reads the text.

- It never changes anything, so it accepts `nolock=true` (§4.1). It runs no
  backend command and does not evaluate quarantine (§5): every present node
  is dumped, whatever its category.
- With encryption it finds the repository secret as `restore` does (§8.4;
  cryptographic-design.md §5.3), with the same parameters, before it prints
  anything. Without, it asks for nothing. A mirror with no source yet holds
  no node, and prints nothing.
- **The output**, on standard output, is plain text. For each node:

  ```
  === Node 0 (2026-11-30T19:27:08Z) ===
      zfs-2.3.1-1
      zfs-kmod-2.3.1-1

  === Node 64 (2026-12-02T08:00:00Z) ===
  (same as node 0)
  ```

  a heading at the margin, with the node's number and its timestamp as
  `list-nodes` shows it (§8.3); then the text, each of its lines indented by
  four spaces and escaped as every text from outside is (each byte outside
  printable ASCII as `\xNN`, a backslash as `\\`); and an empty line between
  nodes. The newline that ends a text ends its last line. In the text's
  place, at the margin and in parentheses, diffmonger's own words:
  `(same as node M)`, when the text is byte for byte the one last shown,
  `M` being the node it was shown under; `(empty)`; or
  `(cannot be read: …)`, with why.

  So whatever begins at the margin is diffmonger's, a heading begins with
  `===` (and `grep '^==='` lists them), and whatever is indented is what the
  node records. The text of a node in a mirror is whatever its sender
  wrote: it cannot pass for a heading or for diffmonger's words, and nothing
  of it reaches a terminal raw. “The one last shown” compares each node with
  one text only, so a version that changes and changes back is shown again;
  the command holds one text at a time (§3.2).
- **A text that cannot be read does not stop the dump.** With encryption,
  a text that does not decrypt (it or the node's session key was altered,
  or the key was sealed to other keys than the repository's), or an `id`
  whose session key disagrees with `initargs`, is reported under the node's
  heading; the dump goes on, warns on standard error naming the nodes, and
  exits 2 (§4.5). No other command reads the text, so such a node lists,
  verifies and restores as any other.
- **An `id` that cannot be read stops it** (`{concept:honest-prefix}`):
  nothing is dumped from that node up, with the warning `list-nodes` gives,
  and status 2.

## 9. Mirroring

All of this section is `{concept:mirror-streaming}`.

### 9.1 The arrangement

```
source repository  ──send ══(any two-way pipe)══ receive──▶  mirror repository  ──(any sync)──▶  replica
   on the sender                                               on the mirror host
```

- **Either end starts the pipe,** by running the command given as its `cmd`;
  the other end runs without `cmd` and talks over its standard input and
  output. The protocol is the same either way: each end first sends the
  content of `diffmonger-version`, and then `receive` reports (§9.2, §9.6).

  ```
  # The sender starts. Forced command on the mirror host:
  #   diffmonger receive R=/srv/mirror
  diffmonger send R=/local cmd=ssh =backup@mirror-host

  # The mirror starts (a mirror behind NAT, say). Forced command on the sender:
  #   diffmonger send R=/local
  diffmonger receive R=/srv/mirror cmd=ssh =nas@server
  ```

  For a mirror on the same machine, kept apart from the source by
  permissions, `send cmd=sudo =-u =mirror =diffmonger =receive
  =R=/srv/mirror`. Running `diffmonger … receive` directly gives no protection
  and suits only testing.
- **The sender can do nothing on the mirror host but take part in a
  `receive`.** Where the sender starts the session, it can run exactly
  `diffmonger receive R=<mirror>` there; where the mirror starts it, the
  sender has no access to the mirror host at all. In particular it cannot
  write to the mirror repository. This is the whole of what the mirror's
  security asks of its surroundings.
- **A mirror is fed by one route.** Its source may be a source repository or
  another mirror, but a second sender that is behind the first is refused
  (§9.2).
- **The mirror repository** is written only by the mirror's own diffmonger.
- **A replica** is a copy of the mirror repository on storage that runs
  nothing. Whatever makes that copy must not be controllable from the sender;
  a two-way sync whose account the sender can also log in to would let an
  attacker delete the replica and have the deletions synced back.

Who starts the session changes nothing in what is checked: every check is
made by `receive`. Where the mirror starts it, a forced command of exactly
`diffmonger send R=<source>` on the sender limits what the mirror's key can
do there; the mirror's safety does not depend on it.

**The stream's descriptors.** Whether the stream runs over a child's pipes
or over the process's own standard input and output, `send` and `receive`
use it only through two descriptors of their own. Without `cmd`, the first
thing either command does, before any library is initialised, is to flush
C stdio, copy descriptors 0 and 1 to new close-on-exec descriptors that
carry the stream from then on, and then point descriptor 0 at `/dev/null`
and descriptor 1 at standard error. So nothing else in the process,
diffmonger or a library, can write into the stream or read from it; stray
output becomes a message on standard error. Descriptors 0–2 are never left
closed (§4.7). Messages from
`send` and `receive` always go to standard error. The code uses the
descriptor abstractions of `libs/util` (`FdOwner`, `FdPipePair`,
`PidOwner`, `systemvp3()`) for all of this.

Anything that writes into the stream before `send` or `receive` starts (a
shell startup file on a host reached by `ssh`, say) is read in place of the
content of `diffmonger-version`, and the session fails before anything is
ingested: each end begins with it, and checks the other's before reading
anything else (§9.6). The user
documentation should mention this.

A mirror needs no dataset and no ZFS. A purpose of diffmonger is backup to
plain file storage: the mirror host does the pruning and the storage holds the
replica.

### 9.2 Ingestion

Ingestion is the first half of `receive` (§8.2). Everything that arrives
through the pipe is untrusted input: a length read from it is never trusted
for an allocation, and anything malformed is refused (§3.2).

1. **Report.** `receive` writes the content of `diffmonger-version` (§3.1),
   and then: its
   `repository-uuid`, or that it has none; its greatest node `G`, the
   highest-numbered present node, or that it has none. It then reads the sender's, and refuses unless it is this
   build's, before reading anything else (§9.6).
2. **Identity.** Read the sender's `repository-uuid`, `initargs` and
   `keys/public` (if it sends one), and which node is its newest, if it has
   any, with the checksum that ends that node's `id`; and refuse unless:
   - the sender's `repository-uuid` is the mirror's, if the mirror has one;
   - the sender's `keys/public` is byte for byte the mirror's, if the mirror
     has one;
   - if the mirror has `initargs`, either both have a `keys/public` or
     neither has.

   If the mirror has no `initargs` (no source yet, §4.9), check also that
   the sender's `initargs` parse and that a `keys/public` was sent exactly
   when they enable encryption; then write, each as a scratch write
   (below), those of `repository-uuid` and `keys/public` that the mirror
   lacks, and `initargs` last (`{concept:initiation-order}`). Nothing of
   the identity is ever written twice: what an interrupted first `receive`
   left is the same source's, and is checked like the rest.
3. **Keys.** Read the sender's entries of `keys/`, and check and write
   each as cryptographic-design.md §5.4 says.
4. **Nodes.** If the mirror holds a node, refuse, before reading any, unless
   the sender's newest node is above `G`, or is `G` with the checksum that
   ends the mirror's `id` of `G`. Then read nodes, each as its `id` and the
   length of its `blob`, followed by the `blob` (§9.6). For each:
   - if the mirror already holds *limit* nodes above `L` (every node, with
     no breadcrumb; §9.3), stop;
   - refuse it unless its number is greater than every node in the mirror
     (`G` at first, then the node last committed);
   - refuse it unless its `id` is well formed and names that number;
   - refuse it unless its number is below `2^62 − 1`, the tree's limit, so
     that it has a successor (§3.2);
   - refuse it unless its timestamp is not below that of the newest node in
     the mirror (the same node as above), if there is one (R11). If that
     node's `id` cannot be read, the state is unexpected: refuse;
   - refuse it unless every node on its Fenwick path, other than itself, is
     present, and it belongs with its parent in the mirror
     (`{concept:id-chain}`). If that parent's `id` cannot be read, the state
     is unexpected: refuse;
   - empty `temporary-snapshot/` completely, and write its `blob` into it,
     computing the checksum of
     what is written; refuse it if the stream ends within it or the checksum
     differs from the one in `id`;
   - write `id`, make the files durable, and rename `temporary-snapshot/` to
     `snapshots/<node>/` (the commit point of §4.2), durably (§4.4).

   Stopping at the limit, or a refusal, ends ingestion: nothing more is read,
   what was committed stays, and the command will fail.

   **A scratch write** of a file `F` (`initargs`, `keys/public`,
   `repository-uuid`, or a slot or tombstone `keys/<fingerprint>`): empty
   `temporary-file/` completely; write the content to a
   file in it and make the file durable; rename it to `F`, and make the
   rename durable (§4.4). No other name is used, so nothing outside
   `temporary-file/` is left behind by an interruption. Before the rename,
   `F` is as it was (absent, or the slot a tombstone replaces); after it,
   `F` is complete. A file left in
   `temporary-file/` means nothing, and is removed by the next emptying,
   which precedes every use.
5. **End.** The end marker (§9.6) ends ingestion normally. If the stream ends
   without it, or within a node (the sender was killed, or the connection
   dropped), it was cut off: ingestion ends, what was committed stays, and
   the command will fail.

Rules:

- **Ingesting is not trusting.** An ingested node lies above the breadcrumb,
  so it is quarantined until the pruning routine trusts it. Ingestion never
  writes the breadcrumb and never deletes anything; a key slot is only
  replaced by its tombstone (step 3). (Before a mirror's first
  breadcrumb every node counts as trusted, §3.4: its first prune trusts them
  anyway.)
- **What is committed is a prefix of what was sent.** Nodes are committed in
  the order they arrive, and each `send` starts above the mirror's greatest
  node. After an interruption the next `send` carries on after the last node
  committed. No holes arise, and nothing at or below the mirror's greatest
  node, so nothing at or below the breadcrumb, is ever ingested.
- **Every ingested node has its whole Fenwick path,** because ingestion
  checks it. An honest sender always passes the check: each node on the
  path of a node it sends is in its alive set (property 3), so it is either
  sent earlier in the same stream or at or below `G`; a node at or below
  the breadcrumb that lies on the path of a later node is never deleted
  (property 4, as in §6); and the mirror's version of each is the one it was
  sent. So R7 holds for quarantined nodes too.
- **A sender that has parted from the mirror is refused, when it is, before
  any node is ingested.** Both hold nodes above some node `c`, the last that
  is the same in both (§17), so `G > c`. While the sender's newest is at or
  below `G`, the check that opens step 4 refuses it. Above `G`, the first
  node it sends is refused whenever any would be (design-rationale.md, “Why a
  node names its parent's version”). Its key entries, which do not depend on nodes, are
  taken, so a retired slot is retired on every mirror. The message says that
  the mirror holds nodes this sender does not have; that if the sender was
  recovered from another copy, or put back, `discard` on the mirror (§8.16),
  naming the node it was carried on from, lets it take the sender's nodes;
  and that if neither was done, the mirror's nodes came from elsewhere, and
  the source may have been compromised.
- **Left alone, the mirror takes the sender's nodes again in time.** Let
  `k` be the number in `(c, G]` divisible by the highest power of two. The
  mirror takes the sender's nodes, at the latest, once the sender's newest is
  `k + 2·LSB(k)`: 24 for `c = 5` and `G = 9`, 24,576 when `k` is 8192. The
  nodes of the other history that it still holds then restore, and die in
  their turn.
- **A sender that is merely behind is refused too.** Before a recovered
  source makes a node of its own, it is a repository that is merely behind,
  and nothing tells the two apart (§9.1).
- **After a complete stream from an honest source, the mirror holds every
  node the source holds that is alive at the source's newest node.** A
  source never regains a node, so it held each of them at every earlier
  `send`: each was sent in the session in which the mirror's greatest node
  passed it, or in this stream; and the mirror deletes only what is dead at
  its head, so dead at the source's newest node (property 5). (After a
  `discard` a mirror can lack nodes at or below `g` that were dead at its
  earlier head and are alive at the source's newest node, §8.16.) The newest
  node's alive-after set is therefore as whole in the mirror as in its
  source, and no more: whole when every node of the source came from
  `snapshot`, less when the source was made by an export up to an earlier
  node or carried on from a mirror that held less (§8.5, §17.1;
  repository-invariants.md S3). A mirror also holds less after a stream
  that was cut off, until the next complete one. Nothing relies on the set
  being whole (§1), and no command reports that it is not
  (design-rationale.md, “Why no command reports an incomplete alive-after
  set”).
- **An ingested node is never touched again,** until the mirror's own pruning,
  or its administrator's `discard` (§8.16), deletes it.
- **Interruption.** `receive` killed at any point leaves each node either
  ingested and complete or not ingested, and each of `repository-uuid`,
  `keys/public`, `initargs` and every key entry either as it was or
  complete; the
  scratch in `temporary-snapshot/` and `temporary-file/` is discarded by
  its next use. The possible states are therefore (§4.9): nothing of a
  source; `repository-uuid` alone, or with `keys/public` (a mirror tied to
  its source but with no source yet: the next `receive` from that source
  writes the rest, and one from another is refused); a source and some of
  the sender's key entries (the next `send` sends them all again, and the
  rest are written); and a source, all of the sender's key entries at the
  time, and a prefix of the nodes sent (the next `send` carries on).
  Durability (§4.4) makes the same hold after a power loss.

### 9.3 The limit

One constant, 1,000,000, limits the number of nodes above the breadcrumb in a
mirror, or of all its nodes when it has no breadcrumb. Without it a sender
could feed the mirror rogue nodes for ever, since nothing above HEAD is
deleted. In honest use the number grows only
during a long quarantine or a burst of manual snapshots; the limit is far
beyond that, and is a backstop and not something honest use should meet.

Reaching it is a failure, and is reported. It does not stop pruning (§8.2),
so a mirror that reached it honestly empties its queue as quarantine allows
and then carries on.

It is a constant in the code, not a parameter. Nothing limits the size of a
`blob`: a sender can fill the mirror's disk, which is a denial of service,
not a loss (§12). A full disk does not by itself stop pruning: what the
session that filled it could not finish is removed before the pruning
routine writes (§6 step 2).

### 9.4 What the user must arrange

These are the user's responsibility; diffmonger does not implement or check
them (§10):

1. **The sender can do nothing on the mirror host but run exactly `diffmonger
   receive R=<mirror>`,** or nothing at all where the mirror starts the
   sessions. With `ssh`, a forced command, which ignores the arguments the
   sender asks for, reached with a plain `cmd=ssh =<mirror host>` (not
   `cmd-ssh-args`, which sends a command, §4.15, `{concept:ssh-args}`); with
   `sudo`, a rule that allows exactly that command line. Restricting the
   sender to "diffmonger" in general is nowhere near enough: `discard` would
   let it delete what it likes, `trust-all-and-prune` bypass quarantine
   entirely, and other commands would let it change the mirror in other ways.
   The user documentation must say this prominently.
2. **A session is run after snapshots,** from whichever end starts it, as
   often as the mirror should be up to date. Nodes not yet sent are not
   protected by the mirror. Where the sender starts sessions it chooses when
   `receive` runs, which does no harm: ingestion is bounded by the limit and
   pruning by quarantine.
3. **The quarantine rate matches the source's real snapshot interval**
   (design-rationale.md, “Choosing the rate”).

What the user need **not** arrange, because streaming makes it unnecessary:
that a transfer never overlaps with `snapshot` (the lock excludes it), that a
failed transfer is cleaned up, or that a transfer removes what the source has
removed.

### 9.5 What the mirror does with what it holds

The source deletes nodes soon after creating them (odd nodes after three
snapshots), so a mirror that is not updated after every snapshot will
permanently lack some nodes. That is normal. The mirror moves towards the
source's newest state, as far as quarantine allows, and prunes what is dead
at its head (§6). It does not need the nodes in between.

A node ingested between the breadcrumb and a later HEAD is stale, and is
deleted by the prune that moves past it.

### 9.6 The stream's encoding

The bytes that `send` and `receive` exchange (§9.2), in the types of §3.

**The protocol version and the driver's identifier come first, unframed.**
Each end begins by writing the 32 bytes of `diffmonger-version` (§3.1).
Each reads exactly 32 bytes from the other and refuses unless they are this
build's pair (which is its repository's, §4.0), before it reads anything
else: a sender and a mirror
of two drivers are refused here, before anything is ingested
(`{concept:driver-per-build}`).

**Then messages.** Everything else but a `blob`'s content is a message: a
`bytes` of at most 1 MiB (2^20 bytes), which must decode as the message's
fields exactly, with nothing left over. A length above the bound is refused
before anything is allocated. Messages are written and read by
`ioutil::writeSizePrefixedMessage()` and `ioutil::readSizePrefixedMessage()`
(`libs/util`, `Message.hpp`), which the export header (§8.5) uses too.

`receive` to `send`, once, after `diffmonger-version`'s content:

| Message | Fields |
|---|---|
| Report | `optional(uuid)` its `repository-uuid`; `optional(u64)` its greatest node `G` |

`send` to `receive`, after `diffmonger-version`'s content:

| Message | Fields |
|---|---|
| Identity, once | `uuid` its `repository-uuid`; `bytes` the content of `initargs`; `optional(bytes)` the content of `keys/public`; `list` of its entries of `keys/` named by a fingerprint, in increasing order of fingerprint, each as `bytes[6]` its fingerprint (cryptographic-design.md §2) and `bytes` its content; `optional` of its newest node: `u64` its number, `bytes[16]` the checksum that ends its `id` file |
| Node, once per node, then once more | `optional` of: `bytes` the content of `id`; `u64` the length of `blob`. When present, the message is followed by that many bytes, the content of `blob`. When absent, it is the end marker, and nothing follows |

Each file is sent as its bytes on disk, so its own format (§3) is not
restated here; `receive` checks each as §9.2 says. `send` takes a `blob`'s
length from the open file, and fails if the file ends before that many
bytes have been sent.

A `blob`'s length is a count of bytes to copy into `temporary-snapshot/`,
never an allocation. A list of key entries is refused unless each
fingerprint has its last 3 bits clear and they are strictly increasing. Anything else malformed (a tag other than 0 or 1, a
field that does not decode, bytes left over) is a refusal (§9.2).

Nothing flows back after the report: outcomes travel by exit status and
standard error (§8.9), where each end's messages begin with its name
(`send:`, `receive:`). There is no acknowledgement per node: what was
committed is a prefix of what was sent (§9.2), and the next `send` asks
again. (Why: design-rationale.md, “The stream's encoding”.)

## 10. Outside diffmonger's control

- **Transport.** The pipe that `send`'s command provides, and the
  permissions that confine the sender to running `receive` (§9.4).
- **Concurrent modification of a repository.** Changing a repository's own
  files while a command runs on it. Short of copying everything first, no tool
  can be safe against that.
- **Replicas.** Making them, and keeping the means of making them out of the
  sender's reach. The tool that makes one must notice a file replaced by
  another of the same name and size: `discard` lets a node number be used
  again (§8.16), and the `id`s of two nodes can be the same size. Comparing
  modification times, as `rsync` does by default, is enough; skipping files
  that exist, or comparing sizes alone, is not. The user documentation must
  say so.
- **A repository's files put back to an earlier state,** or a copy of a
  repository used beside the original. Of the copies of a source's
  repository, one alone ever takes snapshots of its dataset again. A copy at
  node `c` holds the tag under which node `c + 1` is made
  (`{concept:breadcrumb-tag}`). If the original went on, and the backend
  snapshots it took for `c` and for `c + 1` are both in the dataset,
  `snapshot` on the copy adopts the second, which nothing tells from the
  snapshot of its own interrupted run, and takes a fresh one after it
  (§8.1). Of `c` and `c + 1` one is odd, and is pruned three nodes later, so
  such a copy is at most three nodes behind; one further behind is refused
  (§8.1 step 1). A mirror that holds the original's later nodes has parted
  from the copy, and `discard` is run on the mirror (§9.2, §17). The user
  documentation must say that only one copy is carried on from.
  Two copies of one mirror, made while its breadcrumb stays as it is, are
  such copies too: each holds the mirror's tag, so the second, carried on
  from after the first on the same dataset, adopts a snapshot the first
  left there (§17.1 step 8).
- **What else uses a dataset during a restore or an export.** The lock belongs to a
  repository, not to a dataset, so it keeps apart only two diffmonger
  commands on the *same* repository (§4.1). Several repositories can act on
  one dataset, and nothing stops them doing so at once. The case that
  matters is `restore` from a mirror onto the source's own dataset: that
  `restore` holds the mirror's lock, while the source's scheduled `snapshot`
  takes the source's, so the two can overlap. The source's `zfs snapshot`
  might then capture the dataset part-way through the restore, or the next
  `zfs receive -F` (which rolls the dataset back to its most recent snapshot)
  might find that snapshot and fail; the exact ZFS behaviour has not been
  checked. Other programs writing to the dataset are a problem for the same
  reason. Only a lock on the dataset itself could prevent this, and
  diffmonger has none. So during a restore nothing else may use the target
  dataset, and the user documentation must say so explicitly (§8.4). The
  same holds for the `snapshot-import` of an export, which receives nodes
  into its dataset with `zfs receive` (§8.5); that dataset is one it created
  (`{concept:import-receives}`). A restore from a mirror goes to a separate
  dataset (§17).
- **Noticing failures.** `receive`'s messages go to the sender. On the
  mirror, someone has to look (`list-nodes`, §8.3).

---

# Part II: Design

## 11. Principles

1. **When in doubt, do not delete.** A repository that stops pruning has lost
   nothing. A wrong deletion is unrecoverable. So every doubtful case resolves
   to "stop and report", and a permanent stop until the user intervenes is an
   acceptable outcome.
2. **If something unexpected happens, do not mutate.**
3. **Be robust by construction, not by enumeration.** There are many ways to
   corrupt a repository. diffmonger does not try to predict or catalogue them;
   it is arranged so that none of them can cause harm. Hence nothing reaches a
   mirror's repository except through `receive`'s own checks
   (`{concept:mirror-streaming}`).
4. **Simplicity over functionality for states that cannot arise.** For a
   condition that only exists if the repository is corrupt, the right
   behaviour is the simplest safe one.
5. **Interruption safety by ordering.** Steps are ordered so that an
   interrupted command is completed correctly by simply running again, without
   the code knowing it was interrupted. Explicit awareness is added only where
   the alternative is a bad outcome (for example, a leftover backend snapshot),
   and then only just enough.
6. **No modes.** A source and a mirror have the same layout, and every
   command behaves the same on every repository. Commands check the state
   they need, never the role: `snapshot` checks that the newest node is `L`
   or `L + 1`; `receive` needs a `mirror-config`. `mirror-config` is only
   the parameters of `receive`, and no other command reads it. Its
   existence is also a state: the repository's nodes come from `receive`
   alone, so `snapshot` and `snapshot-import` refuse it (§4.8), and it has
   no dataset, so `discard` takes none on it (§8.16).
   Reading commands trust the breadcrumb and never evaluate quarantine. So a
   mirror copied elsewhere for a recovery behaves exactly as it did, with or
   without its `mirror-config` (`{concept:mirror-differs-only-by-mirror-config}`).
7. **Separation of concerns.** Transport and access control belong to the
   tools built for them: `send` runs whatever command provides the pipe.
   diffmonger checks what arrives through it.
8. **Failures must be visible.** The user is responsible for noticing them, so
   every condition that stops progress produces a failure status and a message.
9. **No redundant state.** Nothing is recorded that the repository already
   says. A second record has to be kept in step with the first at every
   instant, and after an interruption the two can disagree. The directory is
   the record of which nodes exist; the presence of node `L + 1` is the record
   that a snapshot is unfinished.
10. **Simplicity and robustness before features.** diffmonger must be safe
    against interruption at any instant. Where the operating system or the
    backend makes that impossible, recovery must be as easy and as certain as
    it can be made.
11. **The repository leads; the dataset follows.** Which node comes next, what
    it is made from and what is deleted come from the repository alone. The
    dataset is asked only whether it holds what the repository says it
    should, and a wrong answer is a refusal, never another course. The one
    exception is the adoption of a snapshot that an interrupted run left
    (§4.3).

## 12. Threat model

**The machine taking snapshots may be compromised at any time.** Once it is,
nothing on it can be trusted: not its repository, not its dataset, not the
diffmonger binary. diffmonger makes no attempt to protect a repository against
an attacker who can modify its files. The defence is the mirror.

A user who wants that protection on a single machine can keep a source and a
mirror on it that are isolated from each other by permissions.

**The mirror's defences rest on one assumption:** the sender can at most run
`diffmonger receive R=<mirror>` on the mirror host and can do nothing else
there (`{concept:mirror-streaming}`). Under that assumption an attacker
controlling the sender can:

- run `receive` whenever it likes, where it starts the sessions, and send it
  anything in any session;
- thereby cause the mirror to ingest nodes at any number above its greatest
  node and below the tree's limit (§3.2), in increasing order, with any content and any timestamp not below
  the previous node's, provided each arrives after its Fenwick path, up to
  the limit of §9.3. "Any content" includes a `blob` that cannot be
  restored and, inside an `id` that decodes, a backend snapshot identifier
  that cannot be decoded or names any snapshot: ingestion cannot check
  either, since both are the backend's;

and cannot change or remove anything the mirror has ingested, read or alter
the mirror's configuration or breadcrumb, cause a node to be ingested at or
below the mirror's greatest node, and so at or below its breadcrumb, or add
or retire a key slot without the repository secret (cryptographic-design.md
§2, §5.4).

**What the attacker wants** is for the mirror to delete good snapshots. Nothing
that arrives makes a mirror delete but by pruning, and pruning is driven by new
nodes, so the attack is to flood the mirror with nodes. Such *rogue* nodes need not be
forged: whoever has taken over the source can empty the dataset and run
`snapshot` as often as they like, and every node made is a real one.

**The defence is quarantine** (§5.1; design-rationale.md, “Discovery and
quarantine”). Good snapshots and rogue ones cannot be
told apart, so nothing tries to. New node numbers are treated as a queue, and
the mirror walks it at a fixed rate.

**Forged content stops the reading commands only at the forged node.**
Nothing that ingestion cannot check makes a reading command fail as a
whole: each works up to the lowest node whose `id` cannot be read, and
every node below it is listed, restored and exported in full
(`{concept:honest-prefix}`). A forged `blob` is found when it is restored,
and an older node is named.

**Forged timestamps achieve nothing.** Whether a node passes quarantine
depends only on the breadcrumb, the rate and the mirror's clock (§5.1). The
timestamp a sender writes into a node only sets how far the new `A` lies
between the end of the budget used and the present: an early one gains
nothing, a future one is capped, and one below the previous node's is
refused at ingestion (§9.2).

**The mirror host is trusted.** Whoever controls it controls the mirror and,
through it, the replica. It can be small and locked down, and it holds no
plaintext and no passphrase.

**The mirror host is never administered from the source.** Logging in to
it from a compromised source would give the attacker the mirror host, and
break the assumption the mirror's defences rest on. Whatever is done on the
mirror host by hand (making the mirror, setting its configuration,
deleting `mirror-config` from a copy, `discard`) is done from elsewhere.

**The passphrase is never typed on the source.** Nor on the mirror host.
Every operation that needs a passphrase is done on another machine: a
recovery machine, after an attack, or, to test the backups, an air-gapped
machine. The air gap may be made after the repository has been copied to
it, but once a passphrase has been typed there, the machine is made safe
(wiped) before it is connected to a network again. A user who types the
passphrase on the source takes that risk on themselves; diffmonger is
designed on the assumption that nobody does, and nothing it requires of the
user involves doing so: the commands that need a passphrase change no
repository (§8.13). (Why: design-rationale.md, “Why the passphrase is never
typed on the source”.)

These two rules are stated plainly throughout. What breaking them costs is
said once, in §19.

**Not defended against:** an attacker who can modify the mirror repository;
denial of pruning or of ingestion (an attacker can fill the queue, or send a
forged high node that honest nodes can no longer get above, or fill the
mirror's disk; each stops new nodes being ingested and loses nothing that was
already there, and `discard` on the mirror ends it, §8.16); and the loss of
nodes that had not yet been sent when the sender was compromised.

## 16. Deliberately not provided

- **Disabling pruning.**
- **Listing or cleaning unexpected files.**
- **Any check or rule about transport.**
- **Printing a key slot, or reading one back from typing.** diffmonger reads
  and writes key files as bytes; carrying them between machines (removable
  media, a QR code, typing) is the user's.
- **A throttle on taking snapshots.** It must always be possible to take a
  snapshot sooner than the quarantine rate allows, for instance before doing
  something risky. Quarantine delays trust; it never refuses a node.

## 17. Recovering a source

A source is recovered from a copy of one of its mirrors, which keeps the
source's identity and keys, so its mirrors go on receiving from it. That holds
after a loss (a failed disk, say) and after an attack, unless the passphrase
may have become known: then a new repository is made by export (§17.2). (Why:
design-rationale.md, “When recovery exports, and why”.)

**Parting.** Two repositories of one identity have *parted* when each holds
nodes above some node `c` that the other does not have, `c` being the last
that both had alike. The numbers above `c` then name different nodes in each.
It happens when a source is carried on from `c` while a mirror holds nodes
above it: nodes the lost source had made, nodes an attacker made, or nodes
made before the source was put back. Such a mirror may refuse the source's
sessions (§9.2), though not every one, and `discard after=c` is run on it
(§8.16). A user who does
not know `c` finds it with `list-nodes` on both: it is the highest node with
the same timestamp in each, or any lower one.

### 17.1 After the loss of a source

1. **Copy a mirror.** Which one, when the source had several, is the
   user's choice.
2. **Bring the copy up to date,** if another mirror holds newer nodes: run
   `send` on the mirror that is furthest ahead, with `receive` on the copy at
   the other end, while the copy still has its `mirror-config`. Only the
   nodes the copy lacks are sent. No mirror is then ahead of the copy, and
   the lost source's last snapshots are kept.
3. **To carry on from an older node than the newest,** `discard after=N` on
   the copy (§8.16).
4. **Delete `mirror-config` from the copy,** by hand. It is all that makes
   the copy a mirror (`{concept:mirror-differs-only-by-mirror-config}`),
   and until it is gone `snapshot` refuses the copy (§4.8).
5. **`trust-all-and-prune` on the copy** (§8.8), if nodes are waiting in
   quarantine. Its head `L` is then its newest node.
6. **`restore` the head into a new dataset.** That puts `L`'s Fenwick path
   in it: the newest node's backend snapshot, and with it the Fenwick parent
   of `L + 1` (property 2), which the next `snapshot` needs (§8.1 steps 1
   and 4). The restored snapshots carry the names that the copy's nodes
   record.
7. **Point the scheduled `snapshot` at the copy and the restored dataset**
   (renamed into the lost dataset's place, if wanted: a node's backend
   identifier names no dataset). The mirrors carry on receiving from it, but
   for one that holds nodes above `L`, which was overlooked at step 2 or was
   ahead of the node chosen at step 3: that one has parted from the copy,
   and `discard after=L` is run on it.
8. **Take a snapshot and send it to the mirrors at once.** It tests the
   whole arrangement. And until a mirror holds a node of the recovered
   source, a second copy of that mirror is the same as the first, and would
   take a backend snapshot that the first left in a dataset kept through
   both for its own, storing it under a later time (§10;
   design-rationale.md, “Why the breadcrumb holds a tag”, "What it does not
   cover"). The user documentation must say so.

### 17.2 After an attack

After an attack nothing on the source can be trusted (§12), so recovery starts
from a mirror, or a copy of one, on a machine that is neither.

**First, cut off the source's access to every mirror,** so that nothing more
is ingested.

**Then choose the node `N` to recover to:** the newest node made before the
compromise. `list-nodes` on the mirror shows every node with its timestamp,
and which are trusted (§8.3); knowing when the compromise happened, the user
reads `N` from it.

**If the passphrase cannot have become known,** the source is carried on from
a copy of the mirror. What an attacker without the repository secret can have
added to a mirror is nodes alone: it can make no key slot, and retire none
(§12). So dropping the nodes above `N` removes all of it.

1. On the copy, do steps 3 to 7 of §17.1, with `discard after=N`, on a
   machine the attacker never had.
2. Once `N` has been restored and looked at, and not before, `discard
   after=N` on each mirror: until then they may hold the only good copy.
   They keep every good node they hold, and nothing is sent to them again.

**If it may have become known,** a new repository is made by export, with new
keys. It may have if it was ever typed on the source (§19); or if it could be
guessed, since whoever took over the source has its key slots, and can try
passphrases on them for as long as they like.

1. **Export to a new repository.** If it is to be encrypted, make its keys
   on a trusted machine with `create-repository-key` (§8.13), and `init` the new
   repository with them (its `cmd=` can run `init`), then run
   `export-repository node=N` on the mirror with
   `cmd=diffmonger =snapshot-import =R=<new> =dataset=<new dataset> …`.
   Import creates its dataset and refuses an existing one (§8.5,
   `{concept:import-receives}`). When the export ends, that dataset holds
   `N`'s data and `N`'s Fenwick path, which is what the new repository's next
   `snapshot` needs (§8.1 steps 1 and 4).
2. **Put the new dataset in place of the live one,** while nothing uses
   either, and point the scheduled `snapshot` at the new repository. A
   node's backend snapshot identifier does not name its dataset (for ZFS,
   the GUID and the snapshot name), so the dataset can be renamed into
   place (`zfs rename`) and `snapshot` carries on there.
3. **Discard the old repository.** It is not carried on from: the new one has
   its own identity, repository secret and dataset. Its new
   `repository-uuid` is one that every mirror of the old one refuses (§8.7),
   so its mirrors are made afresh with `init-mirror`.

**If the time of the compromise is not known,** the user finds `N` by
looking at the data: `restore` a candidate node from the mirror into a new
dataset, examine it, and restore the next candidate into the same dataset,
which `restore` moves to it, backwards or forwards (§8.4). `list-nodes`
gives each node's backend snapshot name (§8.3), so the snapshots in a
restored dataset can be matched to nodes. When the source is then carried on
from a copy, that dataset, left at `N`, is the one `snapshot` goes on from.
Before an export it serves only to choose `N`, and is destroyed afterwards.

**Restore and export from a mirror into a new dataset, never into the live
one.** For export this is enforced: import creates its dataset (§8.5). A
restore holds only the mirror's lock, so nothing in diffmonger keeps the
source's scheduled `snapshot`, or anything else, off the live dataset while
it runs (§10); a new dataset that nothing else knows about cannot be in use.
The user documentation must give this as the recommended procedure.

### 17.3 Going back on a source

To look at old data, or bring back part of it, restore into a separate
dataset and copy what is wanted into the live one. Nothing is lost by that,
and nothing here is needed.

To put the whole dataset back to node `N` and carry on from there, giving up
every later node:

1. **Explore first,** by restoring into a separate dataset, on a machine where
   the passphrase may be typed.
2. **Put the source's dataset back to `N`'s backend snapshot.** For ZFS, that
   is `zfs rollback -r`, with the snapshot's name from `list-nodes`.
   `restore` onto the live dataset does the same, but in a repository with
   encryption it needs the passphrase even when it has nothing to receive,
   and the passphrase is never typed on the source (§12).
3. **`discard after=N` on the source,** with its dataset (§8.16). Until then
   `snapshot` refuses, for ZFS (§8.1 step 1).
4. **Resume snapshots, and `discard after=N` on each mirror,** which has
   parted from the source, before the source's next session with it.

The user documentation must say firmly that `discard` comes before snapshots
are resumed. A backend that keeps later snapshots when it goes back lets
`snapshot` run without it. The nodes above `N` are then kept, the next takes
the number after them, and nothing parts: the history says, truly, that the
data went back.

**When the dataset has lost a snapshot** that a later node has to be made
from (destroyed by hand, or by something that thins snapshots), `snapshot`
fails at step 1 or 4, and no node is lost. A backend like ZFS cannot put an
old snapshot back under newer ones. First find out what destroyed it: if that
cannot be explained, it may be an attack (§17.2), and nothing is dropped from
any mirror. Then there are two ways on.

- **Dropping nothing.** `restore` the newest node into a new dataset, copy
  into it what the live one has changed since, and use it in the live one's
  place. It always serves, and the mirrors are not touched.
- **Dropping the newest nodes,** when only their snapshots are gone. Let `N`
  be the newest node whose snapshot the dataset still holds.
  1. `discard after=N` on the source, with its dataset. The live data is not
     touched; the nodes above `N`, usually one, are given up.
  2. `discard after=N` on every mirror, once `N` has been restored from it
     and looked at. This is not optional. The next snapshot takes a dropped
     node's number, so a mirror that keeps the dropped node has parted from
     the source, and refuses it for as long as §9.2 says: a few snapshots for
     most numbers, but 2,048 of them if node 1,024 was the one dropped. All
     that while it takes no new backup.
  3. Take a snapshot, and send it to the mirrors at once.

  It does not serve when `snapshot` fails at step 4: what is missing then is
  the snapshot of an older node, and `N` would lie below it.

## 19. When the rules of §12 are broken

The design assumes that the passphrase is never typed on the source or the
mirror host, and that the mirror host is never administered from the source
(§12). In practice most users will break the second, and many the first;
diffmonger makes neither deliberately hard. What is lost if the machine
concerned is, or later becomes, compromised:

- **A passphrase typed on the source.** The attacker has the repository
  secret. It can decrypt every node of every copy it obtains; and it can
  make valid slots and retirement tokens, so it can add a slot of its own
  and retire every other slot on every mirror. The mirrors' nodes survive,
  but only a copy of a key slot kept outside every repository then opens them
  (`keyslot-file=`, cryptographic-design.md §5.3). Recovery is from a mirror with such a copy, by
  export to a new repository with a new secret (§17.2).
- **The mirror host administered from the source.** The attacker controls
  the mirror host, and with it the mirror and its replica: quarantine no
  longer protects anything there. What remains is what the attacker cannot
  reach from there: other mirrors, replicas it cannot write, and offline
  copies.

A copy of a key slot kept offline survives both: no change to any
repository can destroy it.

