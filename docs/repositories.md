# Repository initialisation

To use diffmonger to back up a target dataset, first a repository must be created.
`init` creates the repository's directory itself, and refuses one that already exists,
so a repository cannot be the root of a dedicated filesystem,
nor a directory prepared beforehand with particular ownership or permissions:
it goes in a subdirectory of one
(for a mirror, see [Mirroring](mirroring.md)).
An `init` that is interrupted leaves a directory that no command will open:
delete it and run `init` again.

## Keys

Encryption is enabled by default, although it can be disabled by setting
`encryption=false`. With encryption, the repository key is made first,
on a trusted machine, by `create-repository-key`, which asks for
a passphrase; `init` reads it on its standard input. No passphrase is
ever typed on the machine that takes snapshots:

```bash
diffmonger-zfs create-repository-key name=laptop keyslot-copy=laptop.keyslot \
    | ssh source diffmonger-zfs init R="$path"
```

The repository key is a secret and the public keys made from it.
The secret is stored in the repository under the passphrase, in a *key
slot* named `laptop`, and `laptop.keyslot` is a copy of that key slot.
Keep it somewhere safe outside the repository: with it and the passphrase,
any copy of the repository can be restored
(`restore`'s `keyslot-file=laptop.keyslot`), even if every key slot in the
repository has been retired.

More slots, each under its own passphrase, are made from the copy on the
trusted machine and imported; a slot is retired with a token made there
too. Neither needs a passphrase on the machine that takes snapshots, and
mirrors receive the new slots and tombstones with the next nodes:

```bash
diffmonger-zfs create-keyslot from=laptop.keyslot name=backup keyslot-copy=backup.keyslot \
    | ssh source diffmonger-zfs import-keyslot R="$path"
diffmonger-zfs list-keyslots R="$path"
diffmonger-zfs create-retirement-token from=backup.keyslot retire=laptop.keyslot \
    | ssh source diffmonger-zfs retire-keyslot R="$path"
```

A key slot cannot be changed once made, not even its name or comment:
to change one, make another and retire the old one.

Without encryption:

```bash
diffmonger-zfs init R="$path" encryption=false
```

## Raw sends

With `raw=true` given to `init`, every `zfs send` is raw (`-w`):
the nodes of a ZFS-encrypted dataset are stored as ZFS encrypted them,
and a node can be restored, still locked, where its key is not available
(on a mirror host, to check that the backups restore).
That is what it is for, with a ZFS-encrypted dataset and `encryption=false`.

## Immutable initialisation

A repository is initialised only once,
at which point its initialisation parameters become immutable;
`show-init` prints the `init` command line that made it.
If it is later desired to change initialisation parameters
(e.g., to enable or disable encryption),
then the repository must be exported with the `export-repository` command
(see [If it may have become known](recovery.md#if-it-may-have-become-known) for how).
