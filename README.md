# Diffmonger

Diffmonger is a user-space incremental backup tool for Linux that creates
ZFS snapshots and
stores them in a repository as encrypted incremental differences.
It was designed for backing up ZFS filesystems to
untrusted cloud file storage and for providing resilience against ransomware attacks.

## Premise

Diffmonger is run periodically (e.g., by cron)
to create and store snapshots of an underlying ZFS dataset.
Each created snapshot is stored as a node in a diffmonger repository.
Nodes are identified by integer node numbers,
starting at zero and increasing consecutively thereafter.

Any held node can be recovered from a diffmonger repository.
However, diffmonger does not hold nodes indefinitely:
it prunes the repository so that the number of held nodes grows logarithmically
with the number of snapshots taken,
with the spacing between retained nodes increasing approximately
geometrically with distance from the most recent node.
Diffmonger guarantees that for any target node in the past,
either that node exists or there exists a retained
node between it and the midpoint between it and the most recently created node
(see [Tree structure](docs/tree.md)).

As an example,
after the creation of node 1000, the repository contains the following nodes:
1000,
999,
998,
996,
992,
984,
976,
960,
928,
896,
832,
768,
640,
512,
256,
and 0.
Suppose it is desired to restore from a node $`d`$ snapshots in the past.
While the node $`1000 - d`$ may not exist,
diffmonger guarantees that a node in the interval
$`[1000 - d, 1000 - \lfloor d/2 \rfloor]`$ shall.
For instance, while node 845, which is $`d = 155`$ nodes in the past,
no longer exists,
node 896 does, a mere 51 nodes later,
despite only 16 nodes existing to represent a history spanning 1001 nodes.

In the modern age,
it is as important to protect against malware as it is to protect against drive failure.
Diffmonger seeks to make this as easy as possible
by providing commands to replicate a diffmonger repository to
another—presumably remote—mirror repository.
These commands act as a firewall, safeguarding the mirror repository,
so that even if the source repository becomes compromised,
the data already on the mirror repository is safe.

Just like an ordinary repository, a mirror repository undergoes pruning.
Without protection,
a compromised source could create millions of rogue nodes
that do not contain useful data and use them to flood the mirror,
forcing pruning of legitimate nodes.
To guard against such an attack,
every diffmonger mirror is configured with a maximum node intake rate.
All incoming nodes are placed in quarantine by the mirror,
with nodes graduating from the quarantine no faster than the maximum intake rate.
Only when a node graduates does it trigger pruning.

Updates reach a diffmonger mirror either by the source pushing them
or by the mirror pulling them.
In both cases, the transport method is unspecified,
although SSH is typical.

A diffmonger repository can be encrypted,
with support for hardware security tokens (smartcards) implementing HMAC protocols.
Decryption is only required during recovery operations.
Neither taking snapshots nor running mirroring commands
requires entering a passphrase.
Further, a diffmonger repository can be configured with multiple key slots,
corresponding to different passphrases or different hardware security tokens.
Each key slot holds the repository's secret in encrypted form,
and is optionally stored with the repository.
A new key slot can be added to the repository at any time,
although to do so requires authorisation by an existing key slot.
The mirroring commands are aware of stored key slots,
so that newly-added key slots are replicated on the mirror,
providing they carry proof of authorisation
(a cryptographic signature).
Key slots can also be retired,
again, with proof of authorisation,
whereupon mirror repositories delete them.

A diffmonger repository is a directory containing ordinary files.
All files, save for several small exceptions,
are immutable: they never change, other than if deleted by pruning.
This makes syncing a diffmonger repository over a network bandwidth-efficient:
only new files ever need to be sent,
even when the repository is encrypted.



## A tree of differences


The most direct approach to incremental backups is to
compute differences between consecutive snapshot points,
producing a chain of differences from which any snapshot can be reconstructed.
This results in a chain that grows linearly with number of snapshots taken,
which is undesirable as it implies linearly increasing recovery times and storage space.
These costs can be capped by periodically restarting the chain from a full image.
However, restarting in this way discards all earlier snapshot history.

Diffmonger takes a different approach.
It organises snapshots as nodes in a tree structure
(a [Fenwick tree](https://en.wikipedia.org/wiki/Fenwick_tree)),
where each snapshot is stored as a difference relative to its parent,
forming a chain of differences anchored at the tree's root—the initial snapshot.
The depth of the tree, and thus the maximum length of any chain,
grows logarithmically with the number of snapshots taken,
avoiding the need to break chains to prevent linear growth.

To bound storage space as well, diffmonger applies a pruning strategy.
As new nodes are added, existing nodes are pruned so that the number retained
is at most twice the depth of the unpruned tree,
with spacing between retained nodes increasing roughly geometrically with distance from
the most recent node.
This results in there always being at least one retained snapshot
within a factor of two of any historical distance into the past.

For example, after 1,000,001 snapshots have been taken, only 27 nodes are stored:

```
$ diffmonger-zfs util/alive-after node=1000000
1000000
999999
999998
999996
999992
999984
999968
999936
999872
999808
999680
999424
998912
998400
997376
995328
991232
983040
966656
950272
917504
851968
786432
655360
524288
262144
0
```

To demonstrate the benefit of this density structure,
suppose that after taking the snapshot corresponding to node 1,000,000,
it is discovered that ransomware has been silently encrypting files for an unknown length of time.
The immediate instinct is to restore to the previous node, i.e., node 999,999.
However, upon doing so, it is discovered that the snapshot at this node is also affected.
Walking further back in snapshot history, it becomes apparent that the ransomware had been
silently doing damage for a prolonged period, evading detection.
Perhaps investigation reveals that the system became compromised 241 snapshots ago,
i.e., corresponding to node 999,759.
Unfortunately, this node no longer exists at the time of the ransomware being discovered (node 1,000,000),
however,
two nodes are nearby: nodes 999,680 and 999,808.
Despite only 27 nodes being stored, spanning a history of 1,000,001 snapshots,
it was possible to find a stored node only 79 snapshots prior to the target node.

The tree, its mathematical structure and its efficiency are described in
[Tree structure](docs/tree.md).


## Security

Diffmonger's threat model,
and its defences against ransomware, untrusted file storage and brute-force attacks,
are set out in [Security](docs/security.md).


# Usage

Diffmonger is built once for each backend driver (see [Driver model](#driver-model)),
and every command is run by the build of the repository's driver:
`diffmonger-zfs` for ZFS.
`diffmonger-zfs help` lists the commands, and `diffmonger-zfs <command> help`
shows a command's page, which says everything it does and every parameter it takes;
the same pages are installed as man pages (`man diffmonger-zfs-snapshot`),
and can be read [online](https://cdfh.github.io/diffmonger/man/diffmonger-zfs.html).

The use of diffmonger is described in:

- [Case study](docs/case-study.md)
- [Repository initialisation](docs/repositories.md)
- [Snapshots](docs/snapshots.md)
- [Mirroring](docs/mirroring.md)
- [Recovering a source](docs/recovery.md)
- [Security](docs/security.md)
- [Tree structure](docs/tree.md)
- [Grammar](docs/grammar.md)
- [Questions and answers](docs/faq.md)

## Caveats

### Storage of dependent datasets and snapshots

Diffmonger stores only the zfs snapshots that it itself creates;
it does not store any zfs snapshots that were created outside of diffmonger.
Additionally, it does not store children/dependants of its given datasets.

### Non-goals and limitations

Diffmonger does not replace storage that protects its own data.
There are existing widely available solutions for preventing
and/or detecting corruption at a memory level (e.g., ECC memory),
a filesystem level (e.g., zfs, btrfs),
and at a file transfer level (e.g., rsync),
and these should be used to keep a repository and its replicas intact.
Nevertheless, every file diffmonger writes carries a checksum,
so that damage is reported as damage,
and `diffmonger-zfs verify` checks a whole repository offline (i.e., without decryption),
its files and the rules its structure must keep,
on a source, a mirror, or a replica copied back to a local filesystem.
It shows that the files present are undamaged, not that none is missing:
a copy is checked against its original (see [Mirroring](docs/mirroring.md)).
It stops at the first damage it finds;
which nodes can still be restored is then for `list-nodes` and `restore` to show.
A checksum guards against accidental damage only:
an attacker can compute one as easily as diffmonger.


# Driver model

Diffmonger separates its business logic from the filesystem's
by means of a backend driver interface.
A driver is chosen when diffmonger is compiled:
each is built as an executable of its own, `diffmonger-<driver>`,
and serves only repositories of its own driver.
A repository records its driver when it is created,
and every other build refuses it, naming the build to use.
The driver's parameters (for zfs, `dataset`, `zfs-cmd`, `receive-args`
and `initial-receive-args`, and `raw` for `init`)
are ordinary parameters of the commands that use the backend,
and are documented on their pages.

A driver exists only for zfs, built as `diffmonger-zfs`;
diffmonger has been designed with btrfs and git support in mind.
(Paired with git, diffmonger serves a different use case:
creating secure git vaults that persist by means of encrypted git bundles.)

# Summary/Highlights

- Logarithmic snapshot retention and reconstruction complexity
- Efficient space utilisation and quantified write amplification
- Sparse Fenwick history structure
- Strong encryption (XChaCha20-Poly1305 + Argon2id)
- Hardware-token and key-file support for multi-factor security
- Mirrors that check what they receive and prune themselves,
  without passphrase or dataset, quarantined against floods of rogue snapshots
- Replicas on plain cloud storage, which runs nothing
- Filesystem-agnostic driver architecture
- Novel CLI grammar

# Status

Diffmonger is a work in progress.
It is functional for its intended use cases,
but is not production ready, and until its first release,
the repository format may change without warning.
While this message is present,
it is not safe to use a repository with any version of diffmonger
other than the one that created it.
