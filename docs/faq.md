# Questions and answers

## A command says that it is waiting for the lock, and goes on waiting

Every command locks its repository for as long as it runs.
A command that finds the lock held says so, and waits:

```
list-nodes: waiting for the lock of /srv/mirrors/laptop. Another diffmonger-zfs command holds it, or a backend command that one left running.
```

Usually the holder is a snapshot or a session at work, and the wait ends when it does.
A wait that goes on has one of three causes.

**A `zfs` command that a killed diffmonger left running.**
It keeps the lock until it ends, so that nothing overlaps it.
`ps` shows it.

**A session whose connection died without closing.**
When the other end loses power, or the network between the two goes away,
nothing tells `receive` that its sender is gone:
it waits for more, holding the mirror's lock, until ssh gives up.
As ssh and Linux are set by default, that takes more than two hours,
and where TCP keepalive is turned off it never happens.
Meanwhile every command on the mirror waits, `list-nodes` and `restore` included.
The source's next `send` waits for the mirror too, holding the source's lock,
so the source's snapshots wait behind it.
Nothing is lost: when ssh gives up, the old `receive` ends,
and the next session sends what the mirror lacks.

So make ssh notice a dead peer, at both ends.
On the host whose `sshd` runs the forced command, in `sshd_config`:

```
ClientAliveInterval 30
ClientAliveCountMax 4
```

On the host that runs `ssh`, in the `~/.ssh/config` of the user who runs it:

```
Host mirror-host
    ServerAliveInterval 30
    ServerAliveCountMax 4
```

Each end then asks the other for a sign of life after 30 seconds of silence,
and closes the connection when four in a row go unanswered: after two minutes.
Each end's command then fails, saying that the stream was cut off, and releases its lock.

**A sender that keeps a session open on purpose.**
Whoever can start `receive` can start it and send nothing, for as long as they like,
and no setting of ssh ends that, since the other end answers.
It harms nothing that the mirror holds, but nothing can be read from the mirror meanwhile.
This is why recovery [after an attack](recovery.md#after-an-attack)
begins by cutting off the source's access to every mirror;
a `receive` that is still running on the mirror host is then ended with `kill`.
An interrupted `receive` leaves every node that the mirror holds whole.
