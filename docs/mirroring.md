# Mirroring

A mirror is a repository that receives a source's nodes,
quarantines them, and prunes itself
(see [Resilience to ransomware](security.md#resilience-to-ransomware)).
It needs no dataset, no ZFS, and no passphrase.
It is made once, on the mirror host,
by the user that `receive` runs as.
`init-mirror` creates the mirror's directory itself, so the administrator first creates
a directory owned by that user, who then makes the mirror in it:

```bash
# On the mirror host, as root:
mkdir /srv/mirrors && chown diffmonger: /srv/mirrors
# As diffmonger:
diffmonger-zfs init-mirror R=/srv/mirrors/laptop min-duration-between-snapshots=30m
```

**The source must be able to do nothing on the mirror host
except run exactly `diffmonger-zfs receive R=<mirror>`.**
With ssh, that is a forced command, which ignores whatever command the source asks for,
in the mirror user's `~/.ssh/authorized_keys`:

```
command="diffmonger-zfs receive R=/srv/mirrors/laptop",restrict ssh-ed25519 AAAA... laptop
```

(Note: restricting to allow any `diffmonger-zfs` command would be nowhere near enough:
`trust-all-and-prune` would bypass quarantine entirely,
`discard` would delete the mirror's nodes,
and other commands would change the mirror in other ways,
all of which would undermine diffmonger's protections against malware.)

Then, on the source, after each snapshot:

```bash
diffmonger-zfs send R="$path" cmd=ssh "=diffmonger@mirror-host"
```

Either end can start the session.
A mirror behind NAT, say, can start it instead,
with a forced command of exactly `diffmonger-zfs send R=<source>` on the source:

```bash
diffmonger-zfs receive R=/srv/mirrors/laptop cmd=ssh "=laptop-backup@laptop"
```

For a mirror on the same machine, kept apart from the source by permissions:
`diffmonger-zfs send R="$path" cmd=sudo "=-u" "=diffmonger" "=diffmonger-zfs" "=receive" "=R=/srv/mirrors/laptop"`,
with a sudo rule allowing exactly that command line.

- From its first session, a mirror is tied to its source,
  and refuses any other.
- Run a session after snapshots, as often as the mirror should be up to date:
  nodes not yet sent are not protected by the mirror.
  The source deletes most nodes soon after creating them,
  so a mirror that is not updated after every snapshot never holds some nodes.
  That is normal.
- Anything written into the session before diffmonger starts
  (a shell startup file on the remote host that prints something, say)
  makes it fail at once, before anything is received.
- When the source starts the session, `receive`'s messages go to it.
  On the mirror host, someone has to look: `list-nodes` shows what waits in quarantine.
- **Replicas.** A replica is a copy of the mirror on storage that runs nothing,
  cloud storage say.
  Whatever makes that copy must not be controllable from the source:
  a two-way sync whose account the source can also log in to
  would let an attacker delete the replica and have the deletions synced back.
  It must also notice a file replaced by another of the same name and size,
  since after a `discard` a node's number is used again:
  comparing modification times, as `rsync` does by default, is enough;
  skipping files that exist, or comparing sizes alone, is not.
  A replica can be listed and restored from like the mirror itself.
- **Checking a copy.** `verify` shows that the files a copy holds are undamaged,
  not that none is missing:
  a node that no other node is restored from can be absent, and nothing says that it was there.
  So a copy of a repository, a replica or any other, is compared with its original as well,
  before the original changes again:

  ```bash
  diff <(diffmonger-zfs list-nodes R="$original" show=all) \
       <(diffmonger-zfs list-nodes R="$copy" show=all)
  diffmonger-zfs verify R="$copy"
  ```

## Choosing the quarantine rate

`min-duration-between-snapshots` should be at most the real interval between snapshots,
and probably about half of it.
Longer, and an honest source outruns its mirror for good.
Much shorter, and a flood is walked through too quickly to be noticed:
with a rate of one minute and a snapshot a day,
an attacker has some 1440 node numbers of allowance at once.
For that reason it has no default.
Whoever changes the source's schedule must revisit it,
with `set-mirror-config` on the mirror host
(which, like everything done there by hand, is never done from the source).

## When a mirror stops moving

- **Nodes waiting in quarantine** are normal:
  `receive` says how many, and when the next can be trusted.
- **If nodes wait longer and longer**, the rate is longer than the source's real interval:
  shorten it with `set-mirror-config`.
- **If `receive` refuses the source because the mirror holds nodes that it does not have**,
  the two have parted: beyond some node, the mirror's are not the source's.
  - If the source was [recovered from another copy](recovery.md#after-the-loss-of-a-source)
    or [put back to an earlier node](recovery.md#going-back-to-an-earlier-node),
    or a node was dropped from it
    [because its ZFS snapshot was destroyed](recovery.md#when-a-zfs-snapshot-has-been-destroyed),
    that is why.
    Restore the node that the source was carried on from, and look at it;
    then run `diffmonger-zfs discard R=/srv/mirrors/laptop after=<that node>` on the mirror host.
    The next session brings the source's nodes.
    If the number is not known, compare `list-nodes` on both:
    it is the highest node with the same timestamp in each, and any lower one will also do.
  - If neither was done, the source has most probably been compromised.
    Discard nothing, and recover as in [After an attack](recovery.md#after-an-attack).
- **A mirror that has parted from its source is not guaranteed to refuse it.**
  Some sessions may be refused and later ones accepted,
  and a session that is accepted leaves the nodes that the source does not have
  (after an attack, the attacker's) intertwined with the source's new ones,
  listed like any other node, until they are pruned.
  So whenever a source is carried on from an earlier node,
  run `discard` on every mirror, without waiting for a refusal.
  (This is sadly a current limitation of diffmonger;
  the author would prefer a cleaner behaviour if `discard` is forgotten on a mirror
  and is actively working towards this.)
- **If `receive` reports the limit** (a million nodes waiting above the trusted ones),
  the source has most probably been compromised.
  Nothing the mirror already held is lost:
  recover from the mirror as in [After an attack](recovery.md#after-an-attack).
- **If every command refuses the mirror** because its breadcrumb is damaged,
  which only outside interference or a faulty copy can do,
  the message says how a copy that is only restored from can still be read.
  Never do that on a live mirror: it would let the source's next nodes in without quarantine.
