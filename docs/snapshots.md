# Snapshots

## Taking snapshots

Once a repository has been created
(see [Repository initialisation](repositories.md)),
it is ready for creating and storing snapshots:

```bash
diffmonger-zfs snapshot R="$path" dataset="$zfs_dataset"
```

This command creates a zfs snapshot of the given dataset,
stores it as the next node by means of `zfs send`,
and prunes, destroying the snapshots of the nodes it deletes.
The snapshots it creates must remain in the dataset and should never be deleted by the user.
A typical configuration is for a cronjob to run the `snapshot` command at a regular interval;
a snapshot can always be taken sooner, before doing something risky, say.

### Running zfs through another command

Every `zfs` command is run through the driver's `zfs-cmd`, `zfs` by default:
with `zfs-cmd=sudo "=-n" "=zfs"`, a snapshot is taken by `sudo -n zfs snapshot …`;
with `zfs-cmd-ssh-args=user@host`, the dataset is on another host
(see [Running a command on another host](#running-a-command-on-another-host)).
What the command does is the user's business:
it must act as `zfs` would on the arguments given, and exit with its status,
and diffmonger takes its output as `zfs`'s. Note that:

- The repository's lock keeps a rerun from overlapping a `zfs` left running by a
  killed diffmonger only while whatever holds the lock lives as long as that `zfs`.
  A command that closes the descriptors it inherits (as `sudo` does by default)
  passes the lock no further than itself,
  and a remote `zfs` reached through `ssh` holds none, and can outlive an `ssh` that dies.
- With `ssh` given as the command itself (`zfs-cmd=ssh "=user@host" "=zfs"`),
  `ssh` joins the arguments into one line for the remote user's shell, which splits it again.
  Every argument diffmonger itself gives `zfs` is read back unchanged;
  quoting `receive-args` and `initial-receive-args` for that shell is the user's.

### Running a command on another host

Every parameter that names a command to run has a companion,
its name followed by `-ssh-args`,
which runs the command on another host through `ssh`:
with `zfs-cmd-ssh-args=root@source`, `zfs-cmd` is run on `source`, as root.
The companion is a list of the options of `ssh` and its destination
(`zfs-cmd-ssh-args=-p "=2222" "=root@source"`), and nothing else:
`sudo`, for example, belongs in the command (`zfs-cmd=sudo "=-n" "=zfs"`).
The command receives its arguments on the other host exactly as they were given,
whatever characters they contain; nothing need be quoted for the shell there.

The other host needs `sh` with a POSIX `printf`, which every system that runs ZFS has,
and the login shell of the user there must be of the POSIX, fish or csh family.

A forced command, such as the one that [protects a mirror](mirroring.md),
ignores the command that it is sent.
It is reached without a companion, by giving `ssh` as the command: `cmd=ssh "=diffmonger@mirror-host"`.

## Listing nodes

```bash
diffmonger-zfs list-nodes R="$path"
```

prints a table of the nodes, with each one's timestamp,
the name of its ZFS snapshot, and whether it is trusted,
waiting in quarantine, or left over to be deleted
(on a mirror, see [Mirroring](mirroring.md)).
With `show=trusted`, `show=quarantined` or `show=all`
it prints bare node numbers instead, for scripts.

## Recovering from a snapshot

At any point,
a snapshot from the repository can be restored into a dataset:

```bash
diffmonger-zfs restore R="$path" dataset="$new_dataset"
```

Left unspecified, the node restored is the newest trusted node.
If newer nodes are waiting in quarantine (on a mirror), the command fails,
naming them, and `node=latest` (the newest node) or `node=trusted`
(the newest trusted node) says which is meant.
`node=<number>` restores that node.
With encryption, `restore` needs a passphrase,
so it is run on a machine that is neither the source nor the mirror host,
from a copy of the repository if need be.

**Restoration is destructive** to the target dataset:
every snapshot after the point it receives from or rolls back to is discarded,
whoever made it, and so is every change made since that point;
a rollback discards every later bookmark too.
A rollback that would destroy anything else (a clone of a later snapshot)
fails, destroying nothing.
Therefore:

- **Never restore onto a dataset that `snapshot` uses.**
  diffmonger cannot know which dataset that is, so this is the user's responsibility.
  A restore onto a source's own dataset that discards the snapshot
  the next `snapshot` needs leaves every later `snapshot` failing.
  (To put a live dataset back on purpose, see
  [Going back to an earlier node](recovery.md#going-back-to-an-earlier-node).)
- **Nothing else may use the target dataset during a restore:**
  no other diffmonger command, on this or any other repository, and no other program.
  diffmonger does not enforce this.
- **Restore from a mirror into a new dataset, never into the live one.**

For restoring from ordinary disk failures or for reviewing individual files
at historic nodes,
it is overwhelmingly preferred to restore into a separate dataset
and use `rsync`, `tar`, or other tooling
to copy what is wanted into the live dataset.
Successive nodes can be restored onto the same separate dataset,
which `restore` moves to each, backwards or forwards:

```bash
diffmonger-zfs list-nodes R="$path" show=trusted \
    | while read node ; do
          diffmonger-zfs restore R="$path" node="$node" dataset="$new_dataset"
      done
```
