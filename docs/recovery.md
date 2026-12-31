# Recovering a source

## After the loss of a source

After a loss that is not an attack (a failed disk, say),
the source carries on from a copy of a mirror, keeping its identity and keys:

1. Copy a mirror.
2. If another mirror holds newer nodes, bring the copy up to date from it, while the copy is still a mirror:
   on the mirror that is furthest ahead, run `send` with `receive` on the copy at the other end
   (`diffmonger-zfs send R="$mirror" cmd=diffmonger-zfs "=receive" "=R=$copy"`).
   No mirror is then ahead of the copy, and the lost source's last snapshots are kept.
3. Delete `mirror-config` from the copy, by hand: it is all that makes the copy a mirror.
4. Run `trust-all-and-prune` on the copy, if nodes are waiting in quarantine.
   It trusts every node, ignoring quarantine, and prunes.
   It is run only on a repository with no live dataset of its own
   (a mirror, a copy of one, or a source whose dataset is lost),
   and before the restore of the next step.
5. `restore` the newest node into a new dataset.
6. Point the scheduled `snapshot` at the copy and the restored dataset
   (renamed into the lost dataset's place, if wanted).
   The mirrors carry on receiving from it.
7. Take a snapshot and send it to the mirrors at once.
   It tests the whole arrangement,
   and from then on the mirrors hold something that only the recovered source has made.

**Only one copy is ever carried on from.**
Two repositories that both take snapshots as the same source
give the same numbers to different nodes,
and a second copy can mistake a snapshot that the first left in the dataset for its own.
If a recovery is begun again, begin from a new copy *and* a new dataset.

A mirror that holds nodes the recovered source does not have
(it was overlooked in step 2, say)
needs `discard` run on it, after the node that the source was carried on from.
Until then it may refuse the source's sessions, saying why, but it is not guaranteed to.
See [When a mirror stops moving](mirroring.md#when-a-mirror-stops-moving).

## After an attack

After an attack, nothing on the source can be trusted:
recovery starts from a mirror, or a copy of one,
on a machine that is neither the source nor the mirror host.

First, cut off the source's access to every mirror, so that nothing more is received.
Then choose the node to recover to, `$node`: the newest node made before the compromise.
`list-nodes` on the mirror shows every node with its timestamp.
If the time of the compromise is not known,
restore candidate nodes from the mirror into a new dataset and examine them.

What comes next depends on the passphrase.

### If the passphrase cannot have become known

An attacker without the passphrase can have added nodes to a mirror, and nothing else.
So the source carries on from a copy of the mirror, without the nodes made since,
keeping its identity and keys:

1. Copy the mirror, to a machine that the attacker never had.
2. Drop the later nodes from the copy:

   ```bash
   diffmonger-zfs discard R="$copy" after="$node"
   ```

3. Follow steps 3 to 6 of [After the loss of a source](#after-the-loss-of-a-source).
4. Only once `$node` has been restored and looked at, run the same `discard` on each mirror:
   until then, a mirror may hold the only good copy.
   It keeps every node up to `$node`, and nothing has to be sent to it again.
5. Give the recovered source access to the mirrors again, and take a snapshot and send it.

`discard` cannot be undone, and does not ask.
It is run by whoever administers the repository, never by the source.

### If it may have become known

It may have, if it was ever typed on the source.
It may also have been guessed:
whoever took over the source has its key slots,
and can try passphrases on them for as long as they like.
If in doubt, assume that it is known.

The history up to `$node` is then exported to a new repository, with a new repository key.
(A dataset restored to choose the node has served its purpose, and is destroyed.)

1. Export, up to that node, into a new repository,
   whose repository key is made as for any new repository
   (`create-repository-key`'s `check-passphrase-against=` keeps the old passphrase,
   if it is known to be safe):

   ```bash
   diffmonger-zfs create-repository-key name=laptop keyslot-copy=new.keyslot \
       | diffmonger-zfs init R="$destination_repository"
   diffmonger-zfs export-repository R="$mirror_copy" node="$node" \
                        cmd=diffmonger-zfs \
                           "=snapshot-import" \
                           "=R=$destination_repository" \
                           "=dataset=$new_dataset"
   ```

   `export-repository` only reads the source repository, and needs no dataset;
   `snapshot-import` receives each node into `$new_dataset`,
   which it creates (it must not exist beforehand),
   and stores it afresh under the destination repository's own snapshot names.
   Because `export-repository` touches no dataset, `cmd` may run
   `snapshot-import` on another machine
   (with `cmd-ssh-args`; see
   [Running a command on another host](snapshots.md#running-a-command-on-another-host)).
   Until the export completes, the destination repository is marked incomplete,
   and every command but `snapshot-import` refuses it.
   If the export fails or is interrupted, delete the destination repository
   and `$new_dataset`, then run the export again.
   Nothing else may use `$new_dataset` meanwhile.
   Never export into the repository being exported:
   the export would wait for ever.
2. Put the new dataset in place of the live one (`zfs rename`), while nothing uses either,
   and point the scheduled `snapshot` at the new repository.
3. Delete the old repository, and make the new one's mirrors afresh with `init-mirror`:
   the new repository has its own identity, which every mirror of the old one refuses.

An export up to a node below the mirror's newest cannot bring back the nodes that were pruned after it:
every exported node is whole,
but for a while the new repository holds fewer of the most recent ones
than a repository that had reached that node by itself.

An export into a repository with another `raw` sends each node afresh under the new one's.
From a raw repository into a non-raw one,
the dataset received from a ZFS-encrypted source is locked until its key is loaded,
and a non-raw send needs it loaded.
`snapshot-import`'s `after-initial-receive` is a command it runs
once the first node is received, before it is stored,
and is the place to load the key.
For example, with the source dataset's key in a file:

```bash
diffmonger-zfs export-repository R="$mirror_copy" node="$node" \
                     cmd=diffmonger-zfs \
                        "=snapshot-import" \
                        "=R=$destination_repository" \
                        "=dataset=$new_dataset" \
                        "=after-initial-receive=zfs" \
                        "==load-key" \
                        "==-L" "==file:///root/old-dataset.key" \
                        "==$new_dataset"
```

The key stays loaded for the rest of the export.
The command's standard input is `/dev/null`, so it cannot prompt there;
a command that asks for a passphrase reads it from the terminal itself
(`"=after-initial-receive=sh" "==-c" "==zfs load-key -L prompt $new_dataset < /dev/tty"`).

Making a new repository in this way is a heavyweight operation:
the source repository's available snapshot history, up to the given node,
is replayed on the new dataset,
with each received snapshot being stored afresh in the destination repository.
However, provided the mirror was set up as described,
it cleanly recreates the repository as it existed before the attack,
resulting in a fresh, untainted repository that is safe for resumed regular usage.

## Going back to an earlier node

To look at old data, or to bring back part of it,
restore into a separate dataset and copy what is wanted into the live one
(see [Recovering from a snapshot](snapshots.md#recovering-from-a-snapshot)).
Nothing is lost by that, and nothing here is needed.

To put the whole of the live dataset back to an earlier node and carry on from there,
giving up everything since:

1. Restore the node into a separate dataset and look at it,
   on a machine where the passphrase may be typed.
2. While nothing uses the live dataset, put it back to that node's ZFS snapshot,
   whose name `list-nodes` gives:

   ```bash
   zfs rollback -r "$zfs_dataset@$snapshot"
   ```

3. **Before the next `snapshot`,** drop the later nodes from the source's repository:

   ```bash
   diffmonger-zfs discard R="$path" after="$node" dataset="$zfs_dataset"
   ```

   Until this is done `snapshot` refuses to run, and changes nothing.
4. Run `discard R="$mirror" after="$node"` on each mirror,
   before the source's next session with it,
   and resume the scheduled `snapshot`.
   A mirror on which this is forgotten may refuse the source's sessions,
   but it is not guaranteed to
   (see [When a mirror stops moving](mirroring.md#when-a-mirror-stops-moving)).

`discard` without `dataset` leaves the dataset alone,
so give it whenever the repository has one:
any ZFS snapshots left of the dropped nodes are harmless, but take space,
and once the nodes are gone nothing records their names.
(A dataset that was put back as above has none left.
One that was not put back may have.)

## When a ZFS snapshot has been destroyed

`snapshot` fails if a ZFS snapshot that it needs is not in the dataset,
because it was destroyed by hand, say.
No node is lost by that.
First find out what destroyed it:
if there is no explanation, suspect [an attack](#after-an-attack),
and delete nothing from any mirror.

The way on that always works, and gives up nothing, is to
restore the newest node into a new dataset,
copy into it what has changed since in the live one, and use it in the live one's place.

If only the ZFS snapshot of the newest node is missing, there is a quicker way,
which gives up that node and leaves the live data alone.
With `$node` the newest node whose ZFS snapshot is still in the dataset
(usually the one before the newest):

1. Drop what is above it from the source's repository:

   ```bash
   diffmonger-zfs discard R="$path" after="$node" dataset="$zfs_dataset"
   ```

2. **Do the same on every mirror:** restore `$node` from the mirror and look at it,
   then run `discard R="$mirror" after="$node"` there.
   The next snapshot takes the dropped node's number,
   and a mirror that still holds the old one may refuse the source,
   for as many as thousands of snapshots, during which the mirror receives no backup;
   a session that it accepts leaves the old node among the source's new ones.
3. Take a snapshot, and send it to the mirrors at once.
