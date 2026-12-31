# Case study

This is a case study of using diffmonger.
It assumes the full diffmonger threat model (see [Threat model](security.md#threat-model))
and takes steps to protect against all
described threats,
including
the machine being backed up becoming compromised without the user knowing,
and the remote mirror becoming compromised and storing data for retrospective decryption
in a distant post-quantum future.

The case study involves three machines:

- `source`
  - The machine with the ZFS dataset that is being backed up.
  - Holds the source repository (`/srv/diffmonger/source`)
    and the live ZFS dataset to be backed up (`tank/home`).
  - Configured to run backups and push to the remote mirror every hour.
  - At any point may become compromised:
    could start sniffing passwords or try to trick the
    remote mirror into deleting its backups.
  - For simplicity, commands on `source` are run as `root`.
    This is not required; diffmonger can run as a regular user if
    the ZFS dataset has suitable permissions delegated to that user by means of `zfs allow`.
- `mirror`
  - A remote mirror, pushed to by `source` via SSH.
  - Never sees plaintext data (other than ZFS GUIDs and other very select metadata).
  - Removes old backups at a rate no faster than a configured maximum;
    shall never be tricked by `source` into removing them faster.
  - Allows `source` to run just a single command (enforced by SSH).
- `trusted`
  - An optional dedicated machine for passphrase entry and
    interfacing with a hardware security token,
    so that neither is ever exposed to `source`.
  - Used only during setup and recovery.
  - Needs neither ZFS nor the storage space for a copy of the repository.
  - All commands run from this machine could also be run from `source`
    if a less robust threat model is acceptable.

## Creating the repository

Creating an encrypted diffmonger repository requires a repository key
to already exist.
The repository key is created with the [`create-repository-key`][create-repository-key]
command, the output of which is piped to the
[`init`][init] command in order to create the repository itself.
In this way,
creation of the repository key,
which requires a passphrase,
can be performed on a separate machine to that which creates and holds the repository.
On `trusted`:

```console
user@trusted$ ssh root@source mkdir /srv/diffmonger
user@trusted$ diffmonger-zfs create-repository-key \
              name=passphrase \
  | ssh root@source diffmonger-zfs init R=/srv/diffmonger/source
Passphrase for the new key slot:
Passphrase for the new key slot (again):
```

This creates the repository key and uses it to
create the diffmonger repository `/srv/diffmonger/source` on `source`
([`init`][init] creates the repository's directory itself, but not its parent, hence the `mkdir`).
The secret part of the key is encrypted by `create-repository-key`
so that the [`init`][init] command, and thus the created repository,
never sees it unencrypted.
The repository is configured by the arguments given to
[`init`][init].
Once created, a repository's configuration is immutable;
changing it requires exporting the repository to a new one
(see [`export-repository`][export-repository]).

The above command invoked [`init`][init] remotely via `ssh`.
Care must be taken when executing a remote command in this way,
as the command and its arguments are concatenated by `ssh`
into a single space-separated string, creating an abundance of awkward quoting issues
(see, for example,
[here](https://lists.mindrot.org/pipermail/openssh-unix-dev/2020-January/038113.html),
[here](https://www.chiark.greenend.org.uk/~cjwatson/blog/ssh-quoting.html),
[here](https://lists.mindrot.org/pipermail/openssh-unix-dev/2024-July/041494.html),
[here](https://lists.mindrot.org/pipermail/openssh-unix-dev/2023-May/040778.html),
[here](https://wooledge.org/oldwiki/BashFAQ(2f)096.html),
and [here](https://github.com/anordal/shellharden/blob/master/how_to_do_things_safely_in_bash.md#last-option-string-processing)).
To avoid any risk of such issues,
[`create-repository-key`][create-repository-key]
provides the `cmd` and `cmd-ssh-args` parameters
to invoke `ssh` directly.
Both parameters accept vector values via diffmonger's vector-argument syntax
(see [Grammar](grammar.md)),
in which each additional value is preceded by a `=` character
(these arguments must be enclosed in quotes in the zsh shell).
The following is equivalent to the above command,
but eliminates the risk of `ssh` quoting issues:

```console
user@trusted$ diffmonger-zfs create-repository-key \
              name=passphrase \
              cmd-ssh-args=root@source \
              cmd=diffmonger-zfs "=init" "=R=/srv/diffmonger/source"
Passphrase for the new key slot:
Passphrase for the new key slot (again):
```

### Adding an additional key slot

Thus far, the repository contains a single passphrase-protected key slot.
It may be useful to create an additional key slot,
for example,
one protected by a hardware security token rather than a keyboard-entered passphrase.
Interfacing with an actual hardware security token is device-dependent and
outside the scope of this case study.
Instead, for demonstration purposes,
a hardware security token can be emulated in software as follows:

```console
user@trusted$ cat <<'EOF' >token-hmac
#!/bin/sh
# token-hmac FILE: writes the HMAC-SHA256 of standard input, keyed by the given
# secret file, which can be created by:
#   openssl rand -hex 32 >token-hmac.secret
exec openssl dgst -sha256 -mac HMAC -macopt hexkey:"$(cat "$1")" -binary
EOF
user@trusted$ chmod +x token-hmac
```

This creates a script, `./token-hmac`,
which accepts a secret file as an argument
and some non-secret string given on standard input.
It creates an [HMAC](https://en.wikipedia.org/wiki/HMAC) from the two,
just as a hardware security token would do,
and writes it to standard output.
The following creates a suitable random secret and stores it in `token-hmac.secret`,
emulating the secret contained within a hardware security token:

```console
user@trusted$ openssl rand -hex 32 >token-hmac.secret
```

To then use the emulated hardware security token with diffmonger,
a key slot must be created for it.
Adding an additional key slot to a repository requires having an
existing key slot available.
Since the repository is not stored on `trusted`,
an export is required.
This could have been obtained upon first creating the repository key
by using the `keyslot-copy` parameter of [`create-repository-key`][create-repository-key].
However, it can also be obtained retrospectively with the
[`dump-keyslot`][dump-keyslot] command:

```console
user@trusted$ ssh root@source diffmonger-zfs dump-keyslot \
                                R=/srv/diffmonger/source \
                                name=passphrase >passphrase.keyslot
```

The above creates `passphrase.keyslot`;
it does not require entering the passphrase as the key slot is not decrypted.

Armed now with an export of an existing key slot, a new key slot can be created:

```console
# Add a key slot to diffmonger, protected by the emulated hardware security token.
user@trusted$ diffmonger-zfs create-keyslot \
              from=passphrase.keyslot \
              name=token \
              new-passphrase-fd=file:///dev/null \
              new-additional-passphrase-cmd=./token-hmac "=./token-hmac.secret" \
              cmd-ssh-args=root@source \
              cmd=diffmonger-zfs "=import-keyslot" "=R=/srv/diffmonger/source"
Passphrase for from=passphrase.keyslot:
Imported slot g3kd5431b (token)
```

The new key slot does not read a passphrase from the keyboard
(due to `new-passphrase-fd=file:///dev/null`),
but rather,
runs the command given for `new-additional-passphrase-cmd` to obtain a passphrase
(reading until `EOF`, so that arbitrary binary data, including that containing null bytes,
is accepted).
The command is given a 32-byte challenge
(derived from a public salt that is part of the key slot) on its standard input.

The repository can now be decrypted using
the emulated hardware security token,
bypassing the passphrase first used to create the repository.

It should be noted that the created key slot does not
know how to reproduce the plumbing used to create it,
and it does not know that it does not have a typed passphrase component.
It is the user's responsibility to know these things.
As a convenience, each key slot is permitted a comment string (the `comment` parameter)
to store recovery notes.

## Creating the mirror

A diffmonger mirror repository is created with the [`init-mirror`][init-mirror]
command:

```console
root@mirror# useradd --create-home diffmonger
root@mirror# mkdir /srv/diffmonger && chown diffmonger: /srv/diffmonger
root@mirror# sudo -u diffmonger \
             diffmonger-zfs init-mirror \
                R=/srv/diffmonger/mirror \
                min-duration-between-snapshots=30m
```

The parameter `min-duration-between-snapshots` quantifies
the mirror's maximum node-intake rate.
It should be related to the anticipated snapshot schedule.
Nodes received by the mirror are first quarantined,
with nodes graduating from the quarantine at the rate implied by
`min-duration-between-snapshots`.
This safeguards against an attack whereby `source`,
having been compromised,
floods the mirror with rogue nodes in an effort to trigger mass pruning.
In this case study, snapshots will be taken hourly,
and so `min-duration-between-snapshots` is set such that at most,
one node graduates from quarantine every 30 minutes.
Setting the value to half the anticipated snapshot period
is a trade-off,
accommodating occasional bursts of above-normal snapshot activity
while still providing protection against flooding attacks
(see [Choosing the quarantine rate](mirroring.md#choosing-the-quarantine-rate)).

Once populated, the mirror becomes a full diffmonger repository
that can be used for normal recovery operations.

### Access control

Access control to the mirror is handled by SSH.
The mirror is configured to allow passwordless incoming connections from `source`
(authenticated by public key),
with each such connection restricted to running only a single command:
[`receive`][receive].

From `source`, a passwordless SSH keypair is generated as follows:

```console
root@source# ssh-keygen -t ed25519 -N '' -C source -f /root/.ssh/diffmonger-mirror
```

This key is then authorised on the mirror:

```console
user@trusted$ ssh root@source cat /root/.ssh/diffmonger-mirror.pub | \
 sed 's#^#command="diffmonger-zfs receive R=/srv/diffmonger/mirror",restrict #' | \
 ssh diffmonger@mirror 'mkdir -p ~/.ssh && chmod 700 ~/.ssh && cat >> ~/.ssh/authorized_keys && chmod 600 ~/.ssh/authorized_keys'
```

The above authorises connections from `source`'s key,
but forces a single command to be executed for the connection:
`diffmonger-zfs receive R=/srv/diffmonger/mirror`.
This is the same access-control approach as taken by various popular Linux services,
including
[gitolite](https://gitolite.com/gitolite/index.html),
[git-shell](https://git-scm.com/docs/git-shell),
[BorgBackup](https://borgbackup.readthedocs.io/),
and [rsync](https://github.com/rsync/rsync).
The only access that `source` should have to `mirror` is via the above-authorised
SSH key; it must not have general shell access.
In this way,
an attacker who compromises `source` is only able to interface with the mirror
via the [`receive`][receive] command,
which is designed under the assumption that the sender may be compromised.

## Pushing to the mirror

The first snapshot and the first push are performed by hand,
which also allows SSH to ask for confirmation of the mirror's host key.
The [`snapshot`][snapshot] command creates a ZFS snapshot of the dataset
and stores it as the repository's next node:

```console
root@source# diffmonger-zfs snapshot \
             R=/srv/diffmonger/source \
             dataset=tank/home
```

The created node is sent,
along with any other new repository data (key slots, etc),
to the mirror via the [`send`][send] command:

```console
root@source# diffmonger-zfs send \
             R=/srv/diffmonger/source \
             cmd=ssh "=-i" "=/root/.ssh/diffmonger-mirror" "=diffmonger@mirror"
sending node 0
```

The [`send`][send] command starts a corresponding [`receive`][receive]
endpoint by executing the command specified by the `cmd` parameter,
which should be a [`receive`][receive] command.
In the above,
the `cmd` parameter is given as
`ssh -i /root/.ssh/diffmonger-mirror diffmonger@mirror`,
which connects to the mirror but does not explicitly run [`receive`][receive].
This is intentional: the mirror's `authorized_keys` file forces the [`receive`][receive]
command to be run regardless of which command is requested by the incoming connection,
so specifying [`receive`][receive] explicitly would be redundant.

On the mirror, [`list-nodes`][list-nodes] shows the node that has arrived:

```console
diffmonger@mirror$ diffmonger-zfs list-nodes R=/srv/diffmonger/mirror
node  timestamp             snapshot                                       status
   0  2027-03-01T09:00:00Z  diffmonger-0-c7b6e2fc3f73dace13b184b56ab89730  trusted
```

The ZFS snapshots that diffmonger creates in `tank/home` must be left in place,
because later nodes are stored as differences from them;
diffmonger destroys each one itself when the corresponding node is pruned.

## Scheduling snapshots

Snapshots are taken and pushed to the mirror every hour by cron.
Cron sends by email whatever a job prints,
and `send` reports each node that it sends,
so the job captures the output of both commands and prints it only if one of them fails.
The following is added to root's crontab on `source` by running `crontab -e`:

```
MAILTO=admin@example.org
PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
0 * * * * out="$(diffmonger-zfs snapshot R=/srv/diffmonger/source dataset=tank/home 2>&1 && diffmonger-zfs send R=/srv/diffmonger/source cmd=ssh "=-i" "=/root/.ssh/diffmonger-mirror" "=diffmonger@mirror" 2>&1)" || echo "$out"
```

`PATH` is set because cron's default does not always
include the directory that contains `zfs`.
Diffmonger reports every failure with a non-zero exit status and a message,
which here results in an email.

A failed push is not a cause for alarm.
Nodes that have not been sent remain in the source repository,
and the next successful push sends them.
Suppose that `mirror` is unreachable for three hours,
during which nodes 37, 38 and 39 are created.
Each hour, an email reports that `send` failed.
The push that follows the creation of node 40 then sends nodes 38, 39 and 40
(node 37 having since been pruned from the source, which is fine;
it would also have been pruned by the mirror at the same point),
after which the mirror holds exactly the nodes that it would have held had there been no outage:

```console
diffmonger@mirror$ diffmonger-zfs list-nodes R=/srv/diffmonger/mirror
node  timestamp             snapshot                                        status
   0  2027-03-01T09:00:00Z  diffmonger-0-c7b6e2fc3f73dace13b184b56ab89730   trusted
  16  2027-03-02T01:00:00Z  diffmonger-16-210532058e993bd13143c1c10e2b5814  trusted
  24  2027-03-02T09:00:00Z  diffmonger-24-7a81e8f21c40f31ab7e472465c11160a  trusted
  32  2027-03-02T17:00:00Z  diffmonger-32-0bc5b67bfd449c311c4649bc2cc8c8fe  trusted
  36  2027-03-02T21:00:00Z  diffmonger-36-66ccf0318cc90253ea08d52d37c53713  trusted
  38  2027-03-02T23:00:00Z  diffmonger-38-76cf47e2de475ae7c3cfc7a376f72b1e  trusted
  39  2027-03-03T00:00:00Z  diffmonger-39-47582889c96d1f761e611f7ce78269f4  trusted
  40  2027-03-03T01:00:00Z  diffmonger-40-dbed492d0b3edbd58bf5d671688299c4  trusted
```

At this point,
diffmonger is now fully configured and can be left to take hourly snapshots
until such time as recovery is necessary.
Of course,
it will be wise to perform a test recovery
and to check that the data on the mirror is in some way accessible if all local machines
are lost due to fire, theft, etc.

## Performing a test recovery

A test recovery is made on `source` itself,
restoring the newest node of its repository into a new dataset,
leaving the live dataset unchanged.
The original ZFS snapshot is still in the live dataset,
so the restored dataset can be compared against the original.

Restoring requires the passphrase, which must never be entered on `source`.
The [`restore`][restore] command is therefore run on `trusted`,
which reads the repository from `source`
by means of [sshfs](https://github.com/libfuse/sshfs):

```console
user@trusted$ mkdir source-repository
user@trusted$ sshfs -o ro root@source:/srv/diffmonger/source source-repository
```

The `zfs-cmd-ssh-args` parameter of [`restore`][restore]
allows `zfs` to be run on `source` instead of on `trusted`:

```console
user@trusted$ diffmonger-zfs restore \
              R=source-repository \
              dataset=tank/home-test \
              zfs-cmd-ssh-args=root@source
Passphrase for the repository source-repository:
Opened slot mazd3z0e6 (passphrase)
restoring snapshot: diffmonger-0-c7b6e2fc3f73dace13b184b56ab89730 (guid 2683873954169113639)
restoring snapshot: diffmonger-32-0bc5b67bfd449c311c4649bc2cc8c8fe (guid 4492437998566938180)
restoring snapshot: diffmonger-40-dbed492d0b3edbd58bf5d671688299c4 (guid 3009139020165292873)
user@trusted$ fusermount3 -u source-repository
```

In the above,
each node is read from `source`, decrypted on `trusted`,
and passed back to `source` through `ssh`.
Nothing is stored on `trusted` and the passphrase never leaves it.

The restored dataset is not mounted until asked for.
Once mounted, it can be compared with the original snapshot and then destroyed:

```console
root@source# zfs mount tank/home-test
root@source# diff -r --no-dereference \
             /tank/home/.zfs/snapshot/diffmonger-40-dbed492d0b3edbd58bf5d671688299c4 \
             /tank/home-test >/dev/null && echo "All good" && zfs destroy -r tank/home-test
All good
```

Note that `restore` is destructive to the dataset that it is given
and must never be given a dataset that `snapshot` uses (here, `tank/home`).
Note also that accessing the repository over sshfs
prevents repository locking from working,
and so if enough [`snapshot`][snapshot] commands run
while the restore is in progress (e.g., as a result of cron scheduling),
then a node required by the restore may be pruned by the time restore comes to read it.
This is harmless to the repository, creating no risk of corruption,
but will cause the restore to fail. If the restore is expected to take so long that
three or more scheduled [`snapshot`][snapshot] commands may run while it is in operation,
then the corresponding cron entry should be paused until the restore is complete.

The mirror is tested in the same way,
by mounting `diffmonger@mirror:/srv/diffmonger/mirror` in place of the source repository.

## Restoring from the mirror

Suppose that at 13:20 on 5 March 2027, it is discovered that `source`
has been compromised as of 10:00 of the same day.
Nothing on `source` can be trusted, including its repository.
The mirror, however, can be:
the nodes that it held before the attack are beyond the attacker's reach.

To begin recovery,
`source` is wiped and resumes its existence as `newsource`,
with an empty ZFS pool named `tank`.
The mirror's repository will be copied to `newsource`,
where it will become the new source repository.

The SSH key of `source` is in the attacker's hands,
so a new key needs to be generated and the mirror's `authorized_keys` file
needs updating to replace the old key with the new one.
It is assumed that this step has already been performed.

The repository is then copied to `newsource` by way of `trusted`,
the only machine with access to both.
It remains encrypted throughout, and is not stored on `trusted`:

```console
user@trusted$ ssh diffmonger@mirror tar -C /srv/diffmonger/mirror -c . \
  | ssh root@newsource 'mkdir -p /srv/diffmonger/source &&
                        tar -C /srv/diffmonger/source --no-same-owner -x'
```

As in [Performing a test recovery](#performing-a-test-recovery),
the repository is mounted on `trusted` by means of `sshfs`
so that the [`restore`][restore] command
can be run without entering the passphrase on `newsource`.
This time, the repository can be mounted from `newsource` rather than `mirror`,
which is likely faster
(`newsource` is likely on the local network; `mirror` should be remote):

```console
user@trusted$ mkdir newsource-repository
user@trusted$ sshfs -o ro root@newsource:/srv/diffmonger/source newsource-repository
```

The [`list-nodes`][list-nodes] command is then run to show
which nodes are available to restore from:

```console
user@trusted$ diffmonger-zfs list-nodes R=newsource-repository
node  timestamp             snapshot                                         status
   0  2027-03-01T09:00:00Z  diffmonger-0-c7b6e2fc3f73dace13b184b56ab89730    trusted
  32  2027-03-02T17:00:00Z  diffmonger-32-0bc5b67bfd449c311c4649bc2cc8c8fe   trusted
  64  2027-03-04T01:00:00Z  diffmonger-64-6bfe636718b1cda00b32f4d1c77c8c8d   trusted
  80  2027-03-04T17:00:00Z  diffmonger-80-c890418c20b36f5195d1cfcf9f2a0910   trusted
  88  2027-03-05T01:00:00Z  diffmonger-88-18a22c7789e092ca9cd5d92f92bc5d12   trusted
  92  2027-03-05T05:00:00Z  diffmonger-92-5b876d8a348704793ed7515364939e7d   trusted
  96  2027-03-05T09:00:00Z  diffmonger-96-9c45fa46293c9fca9a3b459fc3a23ad1   trusted
  98  2027-03-05T11:00:00Z  diffmonger-98-0885f065d22dd692f3c04b50eead1b05   trusted
  99  2027-03-05T12:00:00Z  diffmonger-99-2e54ff728cac96e7a36ae050e2e51e97   trusted
 100  2027-03-05T13:00:00Z  diffmonger-100-b706e85d3955b3f4429e5a975f9418b1  trusted
```

The repository has seen 101 snapshots (counting starts at 0),
which are now represented by 10 retained nodes.
Nodes 98, 99 and 100 were created after the attack began.
The newest node that was created before it and is still retained is node 96
(created at 09:00; node 97, created at 10:00, has since been pruned).
It is thus restored from,
creating the dataset `tank/home`:

```console
user@trusted$ diffmonger-zfs restore \
              R=newsource-repository \
              dataset=tank/home \
              node=96 \
              zfs-cmd-ssh-args=root@newsource
Passphrase for the repository newsource-repository:
Opened slot mazd3z0e6 (passphrase)
restoring snapshot: diffmonger-0-c7b6e2fc3f73dace13b184b56ab89730 (guid 2683873954169113639)
restoring snapshot: diffmonger-64-6bfe636718b1cda00b32f4d1c77c8c8d (guid 1061112192901507776)
restoring snapshot: diffmonger-96-9c45fa46293c9fca9a3b459fc3a23ad1 (guid 4355113276453038176)
```

Three nodes were received,
because node 96 is stored as a difference from node 64,
which is in turn stored as a difference from node 0
(see [Tree structure](tree.md)).

It could alternatively have been restored using the hardware security token
in place of the passphrase:

```console
user@trusted$ diffmonger-zfs restore \
              R=newsource-repository \
              dataset=tank/home \
              node=96 \
              zfs-cmd-ssh-args=root@newsource \
              passphrase-fd=file:///dev/null \
              additional-passphrase-cmd=./token-hmac "=./token-hmac.secret"
Opened slot g3kd5431b (token)
restoring snapshot: diffmonger-0-c7b6e2fc3f73dace13b184b56ab89730 (guid 2683873954169113639)
restoring snapshot: diffmonger-64-6bfe636718b1cda00b32f4d1c77c8c8d (guid 1061112192901507776)
restoring snapshot: diffmonger-96-9c45fa46293c9fca9a3b459fc3a23ad1 (guid 4355113276453038176)
```

The dataset `tank/home` on `newsource` now holds the home directory as it was at 09:00.
It is not mounted; `zfs mount tank/home` mounts it for inspection.
Had node 96 also proved to be affected,
then node 92 would be restored next, then node 88,
and so forth until node 0 (which is always retained).
However far back an attack began,
there will always exist a node from before it that is at most twice as far back.

Once a satisfactory node has been restored, the repository is unmounted from `trusted`:

```console
user@trusted$ fusermount3 -u newsource-repository
```

## Resuming snapshots

Snapshots are resumed from node 96, in the repository that was copied to `newsource`.
It is the same repository as before the attack,
so the passphrase, the hardware security token and the mirror all remain in use.
This is safe because the passphrase was only ever typed on `trusted`,
and so is not known to the attacker.
If a passphrase may have become known, or is weak enough to be guessed,
then the history must instead be exported to a new repository, with a new repository key
(see [If it may have become known](recovery.md#if-it-may-have-become-known)).
After a loss that is not an attack, such as a failed disk,
no node is compromised and recovery is simpler
(see [After the loss of a source](recovery.md#after-the-loss-of-a-source)).

Since all nodes from after the attack are compromised,
they must not be allowed to remain in the repository,
lest they accidentally be recovered from in the future.
Thus,
the compromised nodes are removed from the repository,
both on `newsource` and on `mirror` (and in any other place where the repository is held).
The [`discard`][discard] command exists for this purpose.
It is run first on `newsource`:

```console
user@trusted$ ssh root@newsource diffmonger-zfs discard \
                R=/srv/diffmonger/source \
                after=96
```

Being a copy of the mirror's repository,
the repository on `newsource` is itself still a mirror,
and [`snapshot`][snapshot] refuses to run on a mirror.
Deleting its `mirror-config` file turns it into a source repository.
The [`verify`][verify] command then checks every file of the copy,
printing nothing if all is well:

```console
root@newsource# rm /srv/diffmonger/source/mirror-config
root@newsource# diffmonger-zfs verify R=/srv/diffmonger/source
```

(Had [`list-nodes`][list-nodes] shown any of the remaining nodes to be quarantined rather than trusted,
then [`trust-all-and-prune`][trust-all-and-prune] would also be run on `newsource`,
after deleting `mirror-config`.)

The same nodes are then removed from the mirror.
The [`discard`][discard] command cannot be undone and does not ask for confirmation,
and until this point the mirror may have held the only good copy of the data.
It is therefore run on the mirror only now,
once node 96 has been restored and inspected and the copy on `newsource` has been verified:

```console
user@trusted$ ssh diffmonger@mirror diffmonger-zfs discard \
                R=/srv/diffmonger/mirror \
                after=96
```

It is important that [`discard`][discard] is not forgotten on any mirror.
The snapshots taken on `newsource` are numbered from 97 onwards,
whereas a forgotten mirror still holds the attacker's nodes 98, 99 and 100.
If `newsource` continues to push to it without [`discard`][discard] being run,
then initial pushes may fail,
and pushes that succeed will leave compromised nodes intertwined with legitimate nodes.
(This is sadly a current limitation of diffmonger;
the author would prefer a cleaner behaviour if [`discard`][discard] is forgotten on a mirror
and is actively working towards this.)

It is fair to wonder why diffmonger provides no means of propagating the removal
from `newsource` to its mirrors,
rather than requiring [`discard`][discard] to be run by hand on each of them.
The reason is that, other than through pruning, which quarantine limits,
a mirror never deletes a node at the request of its source.
This is one of the strongest guarantees that diffmonger provides:
were a source able to make a mirror delete nodes,
then an attacker who had compromised the source would be able to do the same.
For an encrypted repository,
such a request could in principle be authorised with the passphrase on `trusted`,
as the retirement of a key slot is.
However, encryption is optional,
and an unencrypted repository has no key with which to authorise anything.
Moreover, an attacker who had learned the passphrase, as well as having compromised `source`,
would then be able to empty every mirror, which is otherwise beyond their power.

Snapshots then resume as they began, with a snapshot and a push performed by hand.
The dataset `tank/home`, as restored to node 96, is the dataset that is snapshotted from here on,
and the push uses the new SSH key.
The mirror already holds every node up to node 96, so only the new node is sent:

```console
root@newsource# diffmonger-zfs snapshot \
                R=/srv/diffmonger/source \
                dataset=tank/home
root@newsource# diffmonger-zfs send \
                R=/srv/diffmonger/source \
                cmd=ssh "=-i" "=/root/.ssh/diffmonger-mirror" "=diffmonger@mirror"
sending node 97
```

Finally, the cron entry is added to root's crontab on `newsource`, exactly as it was on `source`.
A few hours later, the mirror holds the old history, continued by the new nodes:

```console
diffmonger@mirror$ diffmonger-zfs list-nodes R=/srv/diffmonger/mirror
node  timestamp             snapshot                                         status
   0  2027-03-01T09:00:00Z  diffmonger-0-c7b6e2fc3f73dace13b184b56ab89730    trusted
  32  2027-03-02T17:00:00Z  diffmonger-32-0bc5b67bfd449c311c4649bc2cc8c8fe   trusted
  64  2027-03-04T01:00:00Z  diffmonger-64-6bfe636718b1cda00b32f4d1c77c8c8d   trusted
  80  2027-03-04T17:00:00Z  diffmonger-80-c890418c20b36f5195d1cfcf9f2a0910   trusted
  88  2027-03-05T01:00:00Z  diffmonger-88-18a22c7789e092ca9cd5d92f92bc5d12   trusted
  92  2027-03-05T05:00:00Z  diffmonger-92-5b876d8a348704793ed7515364939e7d   trusted
  96  2027-03-05T09:00:00Z  diffmonger-96-9c45fa46293c9fca9a3b459fc3a23ad1   trusted
  98  2027-03-05T16:00:00Z  diffmonger-98-7a0e0bd158e59a494ffdfc20be3ffe48   trusted
 100  2027-03-05T18:00:00Z  diffmonger-100-f725bd355168c1487fb0891ca1ffbfa3  trusted
 101  2027-03-05T19:00:00Z  diffmonger-101-349c9f1017a6d47587f14bd5426d3eec  trusted
 102  2027-03-05T20:00:00Z  diffmonger-102-68667a35a036c425b91e73dd6ec61383  trusted
```

Nodes 98 and 100 of this listing are new nodes, created after the recovery, as their timestamps show;
the compromised nodes that previously held those numbers are gone.

## Documentation

Every command has a manual page describing it and its parameters,
which `diffmonger-zfs <command> help` also prints.
The page of [`diffmonger-zfs`](https://cdfh.github.io/diffmonger/man/diffmonger-zfs.html) lists every command.
The remaining documentation is arranged by topic:

- [Repository initialisation](repositories.md): creating a repository and its keys.
- [Snapshots](snapshots.md): taking, listing and restoring snapshots.
- [Mirroring](mirroring.md): mirrors, the quarantine rate, and replicas.
- [Recovering a source](recovery.md): after a loss, after an attack, and going back to an earlier node.
- [Security](security.md): what diffmonger defends against, and how.
- [Tree structure](tree.md): which nodes are retained, and why.
- [Grammar](grammar.md): how a command line is read.
- [Questions and answers](faq.md): what to do when a command waits for the repository lock.

[create-repository-key]: https://cdfh.github.io/diffmonger/man/diffmonger-zfs-create-repository-key.html
[init]: https://cdfh.github.io/diffmonger/man/diffmonger-zfs-init.html
[create-keyslot]: https://cdfh.github.io/diffmonger/man/diffmonger-zfs-create-keyslot.html
[import-keyslot]: https://cdfh.github.io/diffmonger/man/diffmonger-zfs-import-keyslot.html
[dump-keyslot]: https://cdfh.github.io/diffmonger/man/diffmonger-zfs-dump-keyslot.html
[verify-keyslot]: https://cdfh.github.io/diffmonger/man/diffmonger-zfs-verify-keyslot.html
[list-keyslots]: https://cdfh.github.io/diffmonger/man/diffmonger-zfs-list-keyslots.html
[init-mirror]: https://cdfh.github.io/diffmonger/man/diffmonger-zfs-init-mirror.html
[receive]: https://cdfh.github.io/diffmonger/man/diffmonger-zfs-receive.html
[trust-all-and-prune]: https://cdfh.github.io/diffmonger/man/diffmonger-zfs-trust-all-and-prune.html
[snapshot]: https://cdfh.github.io/diffmonger/man/diffmonger-zfs-snapshot.html
[send]: https://cdfh.github.io/diffmonger/man/diffmonger-zfs-send.html
[list-nodes]: https://cdfh.github.io/diffmonger/man/diffmonger-zfs-list-nodes.html
[restore]: https://cdfh.github.io/diffmonger/man/diffmonger-zfs-restore.html
[discard]: https://cdfh.github.io/diffmonger/man/diffmonger-zfs-discard.html
[verify]: https://cdfh.github.io/diffmonger/man/diffmonger-zfs-verify.html
[export-repository]: https://cdfh.github.io/diffmonger/man/diffmonger-zfs-export-repository.html
[snapshot-import]: https://cdfh.github.io/diffmonger/man/diffmonger-zfs-snapshot-import.html
