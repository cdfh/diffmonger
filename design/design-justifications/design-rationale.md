# diffmonger: design rationale

Why the design is the way it is. [design.md](../design.md) states the rules;
this file gives the arguments for them, and design.md points here, by
heading, wherever a rule has one. Section references (§n) are to design.md.

Like design.md, this file carries no history: it says why the design is as
it is, not how it came to be. It is kept current with design.md: when a rule
changes, its rationale changes with it.

## File formats

### Why `diffmonger-version` is binary

Every other file in a repository is binary, and the other UUIDs it
stores, `repository-uuid` and the grammar identifiers in `initargs`, are 16
raw bytes. Stored the same way, the protocol version and the driver's
identifier have one form everywhere: in the file, at the start of the
stream between `send` and `receive`, and in the code, as `Uuid` constants.
A text form would need a second constant, or a function to write it, kept
in step with the first. The check of §4.0 is on the exact content, so it is
as strong for 32 bytes as for a line of text: a file that merely has the
name is refused either way. Inspecting the file needs `hd` or `od` instead
of `cat`; its name already says what the directory is.

### Why `diffmonger-version` names the driver

(design.md §3.1, §4.0, `{concept:driver-per-build}`.) A build must refuse
another driver's repository before it touches it, so the driver has to be
recorded where §4.0's first check reads, before the lock and before
anything is read for its meaning. `initargs` is read only later, and only
by some commands.

**Two UUIDs, not one per driver.** The core's part of the protocol (the
layout, the formats, the rules) and a driver's part (its encodings) change
independently. With one UUID per driver naming both, every change of the
core would need a new UUID for every driver, and a change of one driver
would read as a change of the whole protocol. With the pair, each changes
without the other.

**It is the version of the driver's encodings.** A build opens only
repositories of its driver, in the version of the driver's part it knows,
so a UUID at the start of each encoded snapshot identifier, naming the
encoding's version, would say nothing that `diffmonger-version` does not
say for the whole repository. Where an encoding travels without the
repository's files, the pair goes with it: at the start of the stream
between `send` and `receive` (§9.6), and in the export header (§8.5), which
carries the backend's own stream and a snapshot identifier in the driver's
encoding, which only the same driver can import. A fixed 16 bytes in each
`id` would also catch damage to themselves; protecting a repository against
bit rot is the user's concern, not diffmonger's.

**Nothing else names the driver.** `init` takes no driver word, since
`diffmonger-version` says it already: a second record could disagree with
the first. A mirror's driver is the build's that runs `init-mirror`, so
there is never a mirror whose driver is not yet known, and a sender of
another driver is refused at the stream's first bytes, before anything is
ingested.

### Why the grammar has identifiers of its own

(design.md §3.1.) The command line changes more often than the
repository's protocol. A change of grammar touches only how the stored
arguments are parsed, so it needs only the old parser kept beside the new,
never a migration of repositories; covered by a protocol identifier, every
change of the command line would be a change of protocol.

**A pair, like `diffmonger-version`.** The core's parameters of `init`
belong to the core, and a driver's to that driver. With one grammar
identifier for both, a parameter added to one driver's `init` would be a
new grammar for every driver; with a driver's `init` parameters covered by
the driver's protocol identifier, a change of its command line would be a
change of its protocol, and so a migration. With a pair, each changes on
its own, and a build neither knows nor needs another driver's grammars.
`mirror-config` has the core's alone, since `init-mirror`'s parameters are
the core's.

## Locking

### Why `flock` on the repository directory

The lock (§4.1) has the two properties the design needs:

- **It is released when the processes holding it die,** even by `SIGKILL`,
  so it can never be left behind. (A lock file that is created exclusively
  and deleted afterwards would be left behind by a crash.) The holders are
  diffmonger and any `zfs` command it has started (§4.1), which shares the
  lock through the descriptor it inherits.
- **It belongs to the open file description, not to the process.** Every
  `RepositoryStructure` takes its own lock, and a second one on the same
  repository in the same process waits for the first. A classic `fcntl` lock
  (`F_SETLKW`) belongs to the process: two instances in one process would
  both "succeed", and closing any descriptor for the file would drop the lock
  for both.

An open-file-description lock (`fcntl` with `F_OFD_SETLKW`) has both too,
but only on a descriptor open for writing: it would need a file of its own
to lock, write access for every command, readers included, and
`nolock=true` for a `restore` from a repository that can only be read (a
read-only mount, a ZFS snapshot of the filesystem holding it, another
user's). `flock` takes an
exclusive lock on a descriptor opened read-only, of a directory too, so the
lock needs neither write access nor a file of its own. Established by test
on Linux 6.18 (test/experiments/flock-safety/README): two opens of the
directory in one process exclude each other; a holder killed by `SIGKILL`
releases it; an `exec`'d child holding the inherited descriptor keeps it
after its parent's `SIGKILL`, until it exits, and a child without it does
not; an ordinary user locks a root-owned `r-xr-xr-x` directory, and is
excluded by another holder; a symlink to the directory, a second bind mount
of it and a read-only bind mount of it all reach the same lock; a waiting
`flock` interrupted by a signal fails with `EINTR`, and is retried.

Which filesystem decides: `flock` calls the filesystem's own lock operation
for a directory if it has one, and otherwise the kernel's, which excludes
every process on the machine (Linux 6.12's `fs/locks.c`). Read from the
sources: the local filesystems, OpenZFS (its snapshot directories
included), overlayfs, NFS, SMB, FUSE and 9p have none for directories, so
the kernel's serves, on the same machine, which is all §4.1 promises; NFS
in particular does not turn it into a lock on the server, as it does for a
regular file, where write access would be needed again. CephFS, GFS2 and
OCFS2 have their own, which excludes across the cluster; none of them asks
for write access. A filesystem whose lock fails is what `nolock` is for.

### Which processes hold the lock

**Why `zfs` commands hold it.** If diffmonger is killed while a `zfs` command
it started is still running, the next diffmonger command waits until that
`zfs` command has exited. A rerun therefore never overlaps a backend
operation left running by an earlier run, and an interruption leaves only
the states analysed in §8.1. The decision is made in one place, the backend
driver, for every command it runs, so no list of subcommands has to be kept
up to date. The `zfs` commands that change nothing gain nothing from the
lock, but lose nothing either: they are short, and `zfs send` fails as soon
as diffmonger dies, because the pipe it writes into breaks. A `zfs` command
hangs only if the pool itself stops responding, and then no backup can run
on that pool in any case. The command given as the ZFS driver's `zfs-cmd` is
run in `zfs`'s place, so it holds the lock as `zfs` would; the guarantee
then lasts only while it lives as long as the `zfs` it starts (design.md
§4.12).

**Why the `cmd=` commands do not.** They change neither this repository nor
its dataset. Holding the lock would only make it outlive diffmonger: a
diffmonger `send` killed on its own (by `kill`, or by the OOM killer) would
leave its `ssh` holding the source's lock, perhaps for hours over a dead
network, and every `snapshot` would wait.

### Why a command that waits for the lock says so

(design.md §4.1.) The lock can be held for hours, by something the user
does not see. A `zfs` command left by a killed run holds it until it ends
(above). A `receive` whose connection died without closing (the other end
lost power, the network path went away) gets neither data nor the end of
its input, and holds the mirror's lock until the transport gives up: with
`ssh` and Linux's defaults for TCP keepalive, over two hours, and for ever
where keepalive is off. Every command on that mirror waits meanwhile,
readers included; the source's next `send` starts a `receive` that waits
too, while `send` holds the source's lock, so the source's `snapshot`s wait
behind it. And a sender can do the same on purpose, by starting a session
and sending nothing. None of it harms what a repository holds, and ending a
dead connection is the transport's business, which the user configures
(§9); but a command that waits in silence looks like one that has hung, and
a scheduled one leaves nothing in its log. One line says what it is doing
and what to look for.

**Only when it waits.** A line printed by every command would be noise in
every log, and would say nothing; one printed after a wait would come too
late. Asking without waiting first costs nothing when the lock is free (one
call) and tells exactly the case to announce: `flock` with
`LOCK_NB` fails with `EWOULDBLOCK` when another open file description holds
the lock, and for nothing else. Nothing is done between the two calls, so
asking twice cannot affect what the lock protects.

**Why the holder is not named.** Linux lists `flock`s in `/proc/locks` with
a process identifier, but it is that of the process that opened the
directory: for a lock kept by a `zfs` command, a diffmonger that may be
gone. And it is Linux alone. The line says instead what kinds of process to
look for.

**Why nothing is said when the lock is taken.** What the command then
prints, or its exit, says it; a second line would add a message to every
wait and a clock to measure it by.

## The system

### Why diffmonger has no threads

(design.md §4.1.) After a `fork` in a process with threads, the child may
call only async-signal-safe functions until it `exec`s, and the state it
inherits is whatever the other threads were midway through: a lock of
`malloc`'s held, a descriptor just opened without close-on-exec, which
then reaches the child. What is safe is hard to state, and every later
`fork` would have to be checked against every thread. With none, nothing
can change between the `fork` and the `exec` but the child's own raw
system calls. No command needs threads: each has one stream at a time,
and the thread that starts the backend's child encrypts or decrypts the
stream itself while the child runs; were two ever needed, `poll()` in one
thread would serve. Debugging builds check, before each `fork`, that the
process has one thread.

A child is started with `fork` and `execvp`, not `posix_spawn()`: portably,
`posix_spawn()` may report a failed `exec` only as the child's exit status
127, which a program that ran can also return, and glibc's reporting of it
has had bugs (29109, 29115). The pipe through which the child writes its
`errno` is never ambiguous: it reaches end of file at a successful `exec`,
being close-on-exec, and otherwise carries the reason.

### Why a child is never killed

(design.md §4.1.) A parent that waits for a child streaming to it while
still holding its own end of the pipe hangs. An owner of the child that
killed it on the way out of an error would hide that bug: a quietly killed
`zfs receive`, and an error message about something else. A hang is loud,
points at the bug, and leaves nothing inconsistent, so the order is the
caller's to get right, and the backend driver's streaming methods say so
where they are declared. `SIGPIPE` is ignored for the same purpose: a
reader that has gone becomes an error diffmonger reports, rather than a
signal that ends it with nothing said, and when both sides of a stream
fail, `EPIPE` says which failed first.

### Why `show-init` quotes with `bash`

(design.md §4.10, `{concept:requires-bash}`.) `show-init` and
`show-mirror-config` print a command line meant to be read back by a shell.
`bash`'s `printf %q` is the quoting that `bash` itself reads back exactly,
for every byte an argument can hold (it writes `$'…'` for bytes that are not
printable, which only `bash` and shells like it read). Quoting with `bash`
means the line is read back as the arguments stored, by construction, with
no second implementation of `bash`'s rules to keep in step. The cost is that
these two commands, which only print, need `bash` installed; no other
command does, so none that a backup, a mirror or a restore depends on.

### Why the `zfs` command is given with each command

(design.md §3.1, §4.12.) Where `zfs` is, and how it is reached (a path,
`sudo`, `ssh`), belongs to the host a command runs on, not to the
repository: a restore on another host, from a copy of a mirror say, may
need another, and a value kept in `initargs` could be changed only by an
export. Nor does it shape what is stored, as the form of a send (`raw`)
does: whichever way `zfs` is reached, what it sends is a `zfs` stream, so
a node stored through one `zfs-cmd` restores through another.

It is `zfs-cmd`, and not `cmd`, because `cmd` names something else on the
other commands: the program at the other end of a pipe (`send`, `receive`,
`export-repository`, the key commands). Under one name, `restore …
cmd-ssh-args=root@source` would read as a restore run on `source`, where
only `zfs` is.

### Why commands run through `ssh` are sent this way

(design.md §4.15, `{concept:ssh-args}`.) `ssh` sends its remote command as
one string, its arguments joined by spaces, and sshd gives that string to
the remote account's login shell (`$SHELL -c`), which splits and expands
it again. Nothing the client sends avoids the login shell; what can be
chosen is a string that every common login shell reads alike, whose only
work is to start something that rebuilds the vector. Only diffmonger
holds the vector before `ssh` flattens it, which is why the companion is a
parameter: a wrapper given as `zfs-cmd` would get the vector only as trailing
arguments, and would need a program of its own on the far side.

**The far side's shell is not known.** A user's login shell is often zsh
(the default on macOS and TrueNAS), sometimes fish or tcsh. No quoting
reads alike in all of them for every byte: inside single quotes, fish
reads `\\` and `\'` as escapes, and csh and tcsh expand `!` and refuse a
newline. Quoting for one family would change such words silently in
another; quoting only what they all read alike would have to refuse those
characters. So diffmonger does not quote the words for the login shell:
it encodes them into characters that every such shell passes through
single quotes unchanged, and `sh` decodes them.

**`sh` and `printf` decode** (`{concept:requires-sh}`). Every system ZFS
runs on has `sh` (POSIX requires it, and `system()` runs it), and its
`printf` decodes a format's octal escapes `\ooo` and its `%%`, both POSIX.
Nothing decodes base64 everywhere (`base64` is not POSIX; `uudecode` is,
but is often not installed), and `perl` is not everywhere `sh` is
(FreeBSD's base system and Alpine's have none). Decoding by a program of diffmonger's on the
far side would need diffmonger there, where the ZFS driver's `zfs-cmd`
otherwise needs only `zfs` (and an appliance makes installing one
awkward), for no gain. `printf`'s `%b`, which decodes an argument rather
than a format, is avoided: C23's `%b` prints binary, and the Austin Group
has discussed giving `printf`'s `%b` C's meaning; a format's escapes have
no such question over them. Each element is a format that diffmonger
wrote, holding no conversion and no escape but these, which is what makes
giving it to `printf` as a format safe.

**The script.** POSIX `sh` has no arrays: its positional parameters are
its one list, so the loop decodes each, appends it, and shifts the
original off, and needs no `eval`. The `x` before the element keeps a
format beginning with `-` from being read as an option (`bash`'s `printf`
takes `-v`); the `x` after it keeps the trailing newlines that `$(…)`
strips. `exec` leaves the command itself running, with the status that
`ssh` returns.

**In the C locale.** `${b#x}` and `${b%x}` take off characters, not bytes.
In another locale the `x` can be read as part of the character before it
(GBK, where an ASCII byte can end one), and in UTF-8 bash returns bytes of
its own memory, with no message, for a word in which a byte that begins a
multibyte character is followed by a backslash. In the C locale every byte
is a character. `LC_ALL` is put back before the command runs, and
assigning a variable that is not in the environment does not put it there,
so the command's environment is the one `sh` was given. Where `LC_ALL`
names a locale the far host lacks, bash repeats on standard error the
warning it gave when it started, and ksh passes `LC_ALL` on empty. One
flaw is not mended: in a GBK locale ksh changes some words that are not
valid GBK in expanding `"$@"` for `exec`, with or without the loop before
it; in UTF-8 it does not
(test/experiments/ssh-quoting-shells/, `decoder-locales.py`).

**A whitelist of bytes.** Every byte outside a fixed set is escaped, rather
than only those some shell treats specially, so that nothing depends on
knowing which those are. The set's characters are literal inside single
quotes in every family and plain characters in a format; they keep
dataset names, options and `compression=lz4` readable where the string
shows (`ssh -v`, and `ps` on the far side while a login shell that does
not `exec` its last command waits). The encoded string, its script
included, passes exactly through sh, dash, bash, ksh, zsh, busybox sh,
fish and tcsh as login shells, and each of those `sh` decodes every byte,
in the C locale and in UTF-8
(test/experiments/ssh-quoting-shells/).

**What it costs.** A forced command that compares the remote command with
a list of the commands it permits sees `sh -c …`, and matches nothing:
any encoding has this cost. Such a forced command, like one that ignores
the remote command, is reached with a plain `cmd=ssh =<destination>`,
quoted by the user.

**Why the companion needs its command.** `ssh` with no remote command
makes sshd start the login shell, which, its standard input not being a
terminal, reads its commands from it: where no forced command is set,
what diffmonger writes to the command (a stream, a key) would be run as
commands. Where one is set, the remote command is ignored, so the
companion has nothing to add to a plain `cmd=ssh =<destination>`.

**Why a failure shows the command run.** It may be `ssh` that failed (a bad
companion, an unreachable host), not the remote command, and the user needs
to see what was run to find out; the command as given, in parentheses,
says what was meant. Diffmonger does not guess which failed. `ssh` exits
255 for a failure of its own, but also for a remote command that exits 255,
and for one killed by a signal, unless the login shell waited for it, which
turns that into 137 or the like: a status other than 0 does not say which
failed.

### Why `raw` is kept, and is the driver's

(design.md §4.13.) A send's form shapes the `blob` that is stored, which
outlives the command that made it. Given with each command, a run without
it (from cron, or through `sudo` with another environment) would store a
node sent otherwise, and nothing would record it; a chain mixing raw and
non-raw incrementals is expected not to receive, which would be found only
at restore. Kept in `initargs`, every node of a repository is sent alike.
A wrapper adding `-w` (on `PATH`, or as the driver's `zfs-cmd`) has the same
flaw as a parameter given with each command. It is the driver's because
not every backend has a raw form: diffmonger needs nothing of it, and a
generic parameter would need every driver to say whether it can honour
it.

What `raw=true` buys, with a ZFS-encrypted dataset and `encryption=false`:
a mirror's host can run a real `restore` into a scratch dataset without
any key, the one test that a repository can be recovered; and the source
avoids the non-raw send path from an encrypted dataset, in which OpenZFS
has fixed corruption bugs (in 2.2.8 and 2.3.3).

### Why the backend's changes must be durable

(design.md §4.10, `{concept:durable-backend}`.) The repository and the
dataset are on different storage, often on different pools or
filesystems, and no `fsync` of the repository orders anything in the
dataset. What keeps them in step across a power loss is the order of the
steps: a node is committed only once its snapshot exists, and renamed away
only once its snapshot is destroyed (§4.2, §8.1, §8.5). That order holds
on disk only if the backend's change is durable before diffmonger's next
step begins, and the backend alone can make it so. Were it not, a power
loss could undo a snapshot whose node is committed, breaking S6 (the next
`snapshot` fails at step 1 or 4, and the node still restores from its `blob`),
or undo a destroy whose node is gone, breaking S7 (an orphaned snapshot,
costing space). Neither loses a backup, but each is a state diffmonger
never leaves.

diffmonger asks this of the backend rather than syncing the pool itself:
ZFS gives it already, since `zfs snapshot`, `zfs receive` and
`zfs destroy` are sync tasks, which wait for their transaction group to
reach the disk before returning (OpenZFS `dsl_sync_task()`), whatever
else is on the pool; and a backend that did not would need its own means
of waiting, which only its driver could know.

### Why a command that may write syncs what it finds

(design.md §4.4.) Within one run each rename is durable before the next step
depends on it. A run killed between a rename and the `fsync` of its directory
leaves a rename that every later run sees, and that a power loss can still
undo. A later run that built on it could then make durable a change that rests
on one that is not:

- **A commit rename.** Catching up, or the pruning routine, writes a
  breadcrumb naming the node. When nothing is pruned (`prune(n)` is empty for
  every odd `n`), nothing else syncs `snapshots/` before that. A power loss
  could keep the breadcrumb and lose its head (R5).
- **A breadcrumb rename.** The pruning routine finds HEAD where the breadcrumb
  is, writes nothing, and deletes what is dead there, the old head first. A
  power loss could keep the deletions and bring back the old breadcrumb, whose
  head is gone (R5). And a backend snapshot taken under the new breadcrumb's
  tag would never be adopted once the old one was back.
- **A rename to `pending-deletion/`.** `snapshot`'s catching up finds the node
  absent and writes the breadcrumb: a power loss could bring back a dead node
  whose backend snapshot is destroyed (S3). Or the next deletion begins by
  removing the files in `pending-deletion/`: the node could come back without
  them (R8).

Reading commands would still work, but every command that writes refuses such
a repository, and none repairs it.

It takes a kill in the moment between two calls, another run, and a power loss
within the seconds a filesystem takes to write a rename back by itself. Of the
filesystems §4.10 names, ext4, XFS and ZFS log changes to directories in
order, so that the later change does not reach the disk without the earlier;
Btrfs need not. §4.4 relies on no such order.

**Once, on opening, rather than where each rename is relied on.** One rule
covers every rename, those of commands not yet written included, and no step
has to know which earlier rename it rests on. The `fsync` of a directory with
nothing waiting costs little, and a command that may write is about to make
several that cost more.

**The directories are enough,** because every entry a command can find was
renamed into place with its content already durable (§4.9),
`diffmonger-version` included. Were `init` to write that one in place, an
`init` killed after writing it and before its `fsync` would leave a file that
every command accepts and that a power loss could still empty, taking with it
a repository that by then held nodes (R0).

**Not the reading commands.** They make nothing that outlives them, so
nothing of theirs rests on what they read. `send` is the exception: what it
sends outlives it, at the mirror (“Why `send` syncs before it sends”).

### Why import runs a command of the user's after node 0's receive

(design.md §8.5 step 4.) Some datasets are not ready for a send once
received: one received raw from a ZFS-encrypted source is locked, and an
export into a non-raw repository sends it afresh, which needs its key. The
gap between node 0's receive and its send lies inside one `snapshot-import`
run, so nothing outside diffmonger can act in it. The key cannot be loaded
beforehand (ZFS loads keys only of datasets that exist, import refuses one
that exists, and a raw-received dataset is its own encryption root, so a
parent's key does not open it), and `export-repository`'s `cmd` runs around
the whole of the import.

diffmonger could act in that gap itself (ask the dataset's key status and
load its key from its `keylocation`), but code that anticipates the
circumstances has edge cases, each a fix of its own. A command of the
user's at that one point costs the user one extra argument and spares
diffmonger anticipating them: whatever a dataset needs, now or in a case
not foreseen, the user does there. So diffmonger knows nothing of keys.

Only after node 0: once is enough for what is made ready to stay ready
for the export's later nodes (a loaded key stays loaded), an interrupted
export is begun again from node 0, and a command run at every node would
have to be one that can be repeated (`zfs load-key` fails on a key already
loaded). Standard input is `/dev/null` because import's is the export
stream. It holds no lock, as no command of the user's does (§4.1): while
it runs the repository holds `incomplete-repository`, which every other
command refuses. A `zfs-cmd` wrapper could do the same only by reading
`zfs`'s arguments to find the first send, which is brittle.

## Discovery and quarantine

### Why reading commands do not evaluate quarantine

Reading commands trust exactly what the breadcrumb records (§5). So reading a
repository does not depend on `mirror-config`, on the quarantine rate, or on
the clock, and a copy of a mirror reads the same on any machine. In steady use
the cost is nothing: `receive` ingests and prunes in the same run, and the
budget per sync (about two numbers) covers the node that has just arrived, so
the breadcrumb already includes it. After a burst of snapshots that outruns
the budget, HEAD moves as far as the budget reaches, to an intermediate node
if need be (§5.2, “Why HEAD needs only its Fenwick path”).

### The source's timestamp

Whether a node passes
depends only on the breadcrumb, `m` and the mirror's clock. The source's
timestamp enters only `A_new`, and is bounded on both sides:

- `cutoff(H) ≤ A_new`. A timestamp made earlier than the truth gains nothing:
  quarantine still counts from the end of the budget used. And since `A`
  never decreases, an old timestamp cannot lower it.
- `A_new ≤ E`. A timestamp in the future is capped at the present. It lets
  no node pass sooner, and only pushes `A`, and so the next cutoff, later.
  The cap also keeps a source clock that once jumped far ahead from stalling
  the mirror until that date, and a source clock a few seconds ahead of the
  mirror's costs nothing.
- `A ≤ A_new`, so `A` never decreases (§3.4).

### The budget

Since HEAD last moved, `(E − A) / m` node numbers have become available. In
each run HEAD moves to the *largest* eligible node (§5.2); it does not step
through the nodes in between. An honest head's timestamp is about the time of
the sync that brought it, so the new `A` is about the later of the end of the
budget used and that time, and whatever budget was left over is gone (“The
budget after a lapse”). A run in which HEAD does not move leaves `A`, and so
the budget, as it was.

### A slow source clock

If the source's clock is slow, `min(ts(H), E)` is too early, unused budget is
not cancelled, and an attacker who arrives later can spend the excess. A clock
stuck near 1970 lets the excess grow by about one number per snapshot without
bound. The mirror cannot detect this: honest nodes that waited in the queue
also have timestamps before the cutoff. So a slow source clock weakens
quarantine in proportion to how slow it is; this is accepted, and the user
documentation must say so (“The budget after a lapse”).

### Per node number, not per file

Quarantine is charged for every node number HEAD advances over, whether or not
a node exists at that number. Otherwise an attacker could leave gaps: a single
forged node at 1,000,000,000 would, once trusted, prune everything but at most
sixty nodes in one step.

### The budget after a lapse

Budget builds up for as long as HEAD does not move: after a lapse in syncing
there is room for many numbers at once. A mirror at node 39 that hears nothing
for years and then receives node 10000 moves to it immediately. The moment
HEAD moves, the budget is spent or lost: the new `A` is the new head's
timestamp, capped at the present, which for an honest source is about when
that sync happened. So a second sync straight afterwards cannot claim "and
9900 more from the same decade". It waits its turn.

**Why budget is allowed to build up.** The alternative, counting only from
when a node reaches the mirror, makes every honest lapse expensive. A source
that takes a snapshot a day and fails to sync for a month would need about a
month to be trusted again, and would probably lapse again in that time.

**What it costs.** After a lapse of `c` times `mindur`, an attacker who has
taken over the source can have `c` rogue nodes pass at once. That is not
grave: `c` is bounded by the length of the lapse, so it stays small for a
well-administered source, and the node distribution of the tree (property 8)
means that honest nodes still survive before the rogue ones begin. More
precisely, if `c ≤ g`, where `g` is the old head, the newest surviving honest
node is at most `c` numbers below `g`: property 8 with `n = g + c` and `d =
2c` puts a node of `alive-after(g + c)` in `[g − c, g]`. (“Choosing the
rate”'s example, `c = 1440 > g = 1000`, falls outside this.) In steady use the
budget is the snapshot interval divided by `mindur`, about two.

So regular syncing gives the best protection, lapses are tolerated, and a
lapse lowers the protection in proportion to its length. A lapse does not
need the source's sync to be broken: a mirror host that is switched off for a
month has the same effect.

**Leaving the budget in place when HEAD does not move** gives an attacker
nothing. The budget is the time since HEAD last moved, whatever arrived in
between, so holding HEAD still for a time `T` and then moving it `T / mindur`
numbers is exactly the fixed rate that quarantine allows.

**Why the source's timestamps are safe to use.** A forger can date a node
far in the past, or spread timestamps back across a quiet period, each a
little later than the last. If the mirror counted the next quarantine from
the timestamp of the node that has just passed, a node dated `T` too early
would, once trusted, give the nodes after it `T` of budget for nothing; and
making the forged node itself wait longer would not help, since every extra
wait only adds to what the next node is given. Once budget is
allowed to build up, that gains nothing: a node passes only if `cutoff(N) ≤
E`, and that is exactly the budget, whatever its timestamp says. The timestamp
enters only the new `A`, which is never earlier than `cutoff(H)` and never
later than the present (§5.1). Both bounds hold whatever the sender writes, so
from the moment of a compromise HEAD can move no faster than the budget then
standing plus one number per `mindur`.

What the timestamp does decide is whether an honest move cancels unused
budget. With an honest, roughly correct source clock it does, as described
above. With a slow source clock it does not, and the excess is available to
a later attacker; that cost is accepted (§5.1).

### Choosing the rate

`min-duration-between-snapshots` should be at most the real interval between
snapshots, and probably about half of it. Longer, and an honest sender outruns
its mirror for good. Much shorter, and a flood is walked through too quickly
to be noticed. With a rate of one minute and a snapshot a day, an attacker
has some 1440 node numbers of allowance at once, which from node 1000 is
enough to leave node 0 as the only genuine node.

For that reason the rate has no default: `init-mirror` requires it. It is the
mirror's setting and not the source's because it is used only on the mirror,
because two mirrors of one source may reasonably differ, and because it is
the one setting that may have to change during a repository's life, when the
source starts taking snapshots more or less often. Whoever changes the
source's schedule must revisit it. The sender cannot reach it
(`{concept:mirror-streaming}`).

### Why the breadcrumb is authoritative

The breadcrumb is not merely a note of where to resume: it is essential to
security.

It is tempting to think that which nodes are trusted could be worked out again
by walking the alive set. It cannot. Nodes are deleted, so there is no way to
know when the nodes now in the alive set passed their own quarantines; and
once a node has been pruned an attacker is free to send a new one under the
same number (it is never ingested, §9.2). A
discovery that trusted "whatever is in the alive set" would be trusting
attacker-controlled files. The record of what has graduated has to be
kept, and the breadcrumb is that record.

Two consequences: the breadcrumb must be replaced atomically, and it must
never name a head that may be absent. On a mirror it is written before the
deletions a move implies, and the dead nodes an interruption leaves below it
are found by the next prune, from the listing (§6).

### Why a damaged breadcrumb stops every command

A `breadcrumb/cur` that is not the size of its record and checksum, whose
checksum does not match, or that names no head, is never
left by diffmonger, killed or powered off at any instant:

1. **One writer.** Only `writeBreadcrumb()` writes `breadcrumb/cur`, and
   only by renaming `breadcrumb/tmp` onto it.
2. **Valid content.** What it writes is always a 16-byte record (asserted)
   with its checksum, and its
   `untrusted_begin` is at least 1: the first breadcrumb is `h + 1`, and
   each later one is larger than the one before (asserted in
   `breadcrumb_for_move()`).
3. **Atomic replacement.** `tmp` is created afresh, written whole, and made
   durable, through the descriptor it was written by, before the rename; the rename is then made durable. A rename
   replaces its target atomically, so after a crash or a power loss at any
   point `cur` is the whole old file or the whole new one. If writing or
   syncing `tmp` fails, the command stops before the rename, and `cur` is
   untouched.

This rests on what §4.10 asks of the system: atomic renames, honoured
`fsync`, and errors reported to it (`{concept:linux-specific}`). A disk
that loses writes while reporting success can damage any file, and the
breadcrumb would be the least of it. So a damaged breadcrumb means the
repository was changed from outside, or copied by a tool that published a
file half-written; and such a tool may have torn a `blob` as well.

Recovering a trusted set from such a repository would be one more state in
every reading command, for a case that rewards luck. Instead every command
refuses, and the message gives the way out for a copy that is only
restored from: without a breadcrumb every node is trusted (below), which
on such a copy costs nothing, since quarantine only ever matters to a
mirror's own pruning. On a live mirror, removing the file would hand the
sender a quarantine-free prune, which is why the message says never there.
No repository is ever left unreadable.

### No breadcrumb means everything is trusted

A repository with nodes but no breadcrumb arises only before its first
breadcrumb write (§3.4, repository-invariants.md R12): a source whose first
`snapshot` was interrupted, holding node 0 alone, or a mirror whose first
`receive` was interrupted before its pruning wrote the breadcrumb. In a
source, every node is `snapshot`'s own. In a mirror, the first prune trusts
the highest node it holds, with no quarantine, since there is no breadcrumb
to count it from; so whatever the mirror holds before that prune is trusted
by it, and treating it as trusted beforehand only says so earlier. A mirror
must trust the first state it is given: it has nothing else to go on.
`init-mirror` is the deliberate act that begins that trust (§8.7).

### The cost of listing

The cost of discovery (§5.2) is linear in the number of entries in
`snapshots/`. In ordinary use that is a few dozen. In a mirror it is at most
the alive set plus the limit on nodes waiting in quarantine (§9.3), so a
mirror with a long queue pays for the whole queue on every run. That is
accepted in preference to keeping a second record of what has been ingested,
which would have to agree with the directory at every instant. Discovery never
reads a `blob`.

## Pruning

### Pruning on a mirror

These explain the pruning routine of §6.

**One step serves every case.** After a move from 39 to 64, step 3 deletes
everything dead at 64, the old head among them. When HEAD has not moved, it
deletes whatever an earlier interrupted run left; in a run after a complete
one it finds nothing.

**HEAD may stop at an intermediate node.** After a burst of snapshots, the
budget may reach only part of the way to the newest node. HEAD then moves to
the largest node within the budget (§5.2), although that node normally lacks
part of its alive-after set: in a mirror at 12 that has received the
source's state at 34, node 16 lacks 14 and 15, which the source had already
deleted. Step 3 deletes what is dead at 16 (4, 10 and 11), which by
property 5 is dead at 34 as well. The next run moves on as the budget allows.

**Why step 3 sweeps, instead of deleting only what the move made dead.**
Because the breadcrumb moves first, a run killed part-way through its
deletions leaves nodes at or below the new breadcrumb that are dead at it:
leftovers (§1). A later run cannot tell which deletions were pending, since a
move can jump (39 to 64) and the old head is not recorded. A rule limited to
what the current move makes dead would never delete them, and every
interruption would add more. Deleting every present `k ≤ L` outside
`alive-after(L)` depends only on `L` and the listing that discovery already
reads; it finishes any number of interrupted runs, and in the same pass
deletes what the current move has just made dead.

**Why step 3 deletes nothing needed.** Take `k ≤ L` with
`k ∉ alive-after(L)`. Nothing in `alive-after(L)` depends on it (property 3).
Nothing above `L` does either: if `N > L` had `k` on its Fenwick path, then
`k ∈ alive-after(N)` (property 3), and since `k ≤ L < N`, `k ∈ alive-after(L)`
(property 4). That holds for forged nodes too. And since only diffmonger
writes to `snapshots/` (`{concept:mirror-streaming}`), such a node is always
one diffmonger has decided to delete, never something unexplained.

**What this gives up.** A directory at or below `L` outside
`alive-after(L)` that something other than diffmonger had put in
`snapshots/` is deleted by step 3. Robustness to such extra files is given
up deliberately, on the strength of R9 (`{concept:mirror-streaming}`): in
return the breadcrumb head is always present, and an interrupted run needs
no recovery of its own.

**Directories are deleted in decreasing order of node number.** This is not
needed for the result, as just shown. It is done so that the nodes being
deleted stay restorable for as long as they last. Every node that depends on
`p` has a larger number than `p`, and is dead whenever `p` is, so deleting
larger numbers first removes a node before anything it depends on. At every
instant, then, every present node has its whole Fenwick path present, even if
the prune is killed part-way (R7).

### Why the breadcrumb moves first on a mirror

If the deletions came first, a move of
three or more numbers could delete the old head before the breadcrumb moved
(39 dies at 42), and an interrupted run would leave a breadcrumb naming a
node that is gone. Reading commands, which do not evaluate quarantine, would
then have no trusted head, and someone recovering from a copy, often with the
source gone, could not use one. Moving the breadcrumb first means the head is
always present. It needs step 3 to look below the breadcrumb, which it can,
because the listing of `snapshots/` is exact (§5.2,
`{concept:dir-listing-for-mirror}`).

### Why the pruning routine frees the scratch

On a mirror the breadcrumb is written before anything is deleted (above),
and the write needs space: `breadcrumb/tmp` is a new file. A mirror whose
filesystem has filled can therefore prune only if something is freed first,
and what filled it is in the scratch: when a `blob` fails for want of space,
the part written stays in `temporary-snapshot/`, which otherwise only the
next ingestion discards (§4.3), as it starts the node that fills the space
again. Each session would then fail twice, in ingestion and in pruning, and
the mirror would stop pruning until someone emptied `temporary-snapshot/` by
hand. A sender can bring that about (§9.3), and the failures go to the
sender, not to whoever administers the mirror (§10). `pending-deletion/` can
hold a whole `blob` too, when a run was killed between a node's rename and
the deletion of its files (§4.2). So step 2 removes both before it writes.

Neither is ever part of the repository's meaning (§2), the lock excludes
every other user of them, and the next use of each would discard it, unread,
anyway. So this is not the cleanup that §4.2 rule 1 forbids, which would
undo a failed step where it failed, and do nothing after a kill: it is a
step of the routine, the same whatever left the scratch as it is.

It comes after discovery, not before. Discovery only reads, so it needs no
space; and a routine whose discovery fails then still changes nothing at
all, as §4.2 rule 7 asks of a repository that is not as expected.

`discard` writes the breadcrumb before it deletes too, and removes the
scratch before that write in the same way (§8.16 step 5). `snapshot` needs
nothing of the kind: it deletes before it writes the breadcrumb (§8.1), and
discards its scratch as it starts each node.

A filesystem with no space even then, every byte held by nodes, stops the
routine at its breadcrumb write, as it stops any repository; freeing space
is then the user's.

### Why HEAD needs only its Fenwick path

HEAD moves to the largest node that passes quarantine and whose Fenwick path
is present (§5.2). That gives everything that matters:

- **The newest trusted node is always restorable.**
- **Nothing can arrive later in a trusted position.** Nothing is ingested at
  or below the mirror's greatest node (§9.2).
- **Pruning to it deletes nothing that is still needed:** nothing a later
  node needs (property 4), and nothing a remaining node needs (§6).

A full alive-after set is needed for none of these, and requiring one would
do harm. A full set is obtainable only for the source's newest node
(property 6): intermediate nodes normally lack part of theirs for good,
because the source deleted it before sending. When quarantine limits how far
HEAD moves in one run, after a burst of snapshots, the intermediate nodes are
where HEAD has to stop, and with that requirement it could stop at none of
them. A mirror at 12 that had received the source's state at 34, with a
budget reaching 20, would stay at 12 although 16 had passed quarantine, and
`node=trusted` would name 12 until the budget reached 34.

A naive implementation would, on seeing node 10000 arrive at a mirror at 39,
prune to `alive-after(10000)` at once. If 10000's Fenwick path were
incomplete, 10000 would be unrestorable and the old nodes gone. Quarantine
bounds how far HEAD can move, and the Fenwick-path condition, enforced at
ingestion (§9.2) and checked again by discovery (§5.2), prevents the rest.

### Why no command reports an incomplete alive-after set

A repository's newest node `N` often lacks part of `alive-after(N)`, and
no command says so (design.md §8.3, §9.2).

**It arises honestly, in several ways.** A source holds the whole set of
its newest node when every node came from `snapshot`, and only then
(property 6). A repository holds less whenever its nodes were last
gathered from a source that was already past `N`, which had by then
deleted nodes it held at `N`:

- a repository made by an export up to a node below the newest, from a
  mirror or from a source (design.md §8.5): from a repository at 100, an
  export up to 96 lacks 94 and 95;
- one made by an export of a mirror's trusted head while newer nodes wait:
  a mirror at 39 sent the state at 64, trusting 48, never held 40, 44, 46
  or 47;
- one made by an export that left out a node whose `id` could not be read
  (`{concept:honest-prefix}`);
- a source carried on from a mirror whose last transfer was cut off
  (§17.1), and that mirror itself until the next complete transfer.

A mirror inherits the state from its source exactly (§9.2), and it ends
only when the last missing node would be dead: after an export up to 8192
from a mirror at 10000, at node 9216.

**A sender can cause it, and gains nothing.** A sender can leave nodes
out of a stream. When the mirror may trust a node depends only on the
node's number, the breadcrumb and the clock, and a move to a nearer head
never brings a later cutoff forward (§5.1); what it deletes depends only
on its head. So nothing sent or left out makes the mirror trust or delete
sooner. Withholding nodes is what a sender can always do, and it can
avoid the state at will by sending the whole set, forged. A report of
the state would neither detect such a sender nor constrain it.

**Nobody can act on it.** The nodes missing exist nowhere. A stream that
was cut off is an error in its own right (§9.2), and the next `send`
carries on without being asked. The one case in which something could be
done, a node skipped by a copy, is found by comparing the copy with its
original, which also finds what no rule on one repository could (“Why
`verify` does not look for a missing node”).

**So a report would be noise on healthy repositories,** for as long as the
state lasts, at every listing and every push, and noise teaches the user
to ignore the warnings that do mean damage (§8.3, warnings 1, 2 and 4).

**It stops nothing either.** Pruning moves only to a head that has passed
quarantine and can be restored, and by property 4 nothing a later node
needs is dead there (“Why HEAD needs only its Fenwick path”). An attacker
cannot stop HEAD by sending a high node with nothing beneath it, since
ingestion refuses a node whose Fenwick path is missing; a forged high
node with a forged path simply waits in quarantine.

### What `snapshot` and `receive` share

Both delete a node in the same way (§4.2), compute the breadcrumb by one
formula (§5.1), and write it in the same way (§3.4); the code has one
implementation of each. They differ in how they decide what to delete, and in
whether the breadcrumb is written before or after the deletions, because their
situations differ:

- `receive` runs on a repository whose contents arrive from elsewhere. HEAD
  may move any distance, and nothing above the breadcrumb is trusted without
  quarantine. A jump can delete the old head, so the
  breadcrumb is written first, and leftovers are found from the listing (§6,
  `{concept:dir-listing-for-mirror}`).
- `snapshot` created the node it is finishing. HEAD moves exactly one number,
  the set to delete is `prune(n)`, and property 1 makes that deletion safe
  with no further check. It cannot delete the head, so the breadcrumb is
  written after. `snapshot` lists `snapshots/` only to check, before changing
  anything, that the repository is one it can carry on from; the listing
  never decides what it deletes (§8.1, `{concept:dir-listing-for-snapshotting}`).

## `snapshot`

### Why `snapshot` deletes before writing the breadcrumb

`snapshot` deletes, then writes the breadcrumb: the opposite order to the
pruning routine (§8.1, §6). A one-step prune cannot delete the head (§8.1,
“Pruning one step needs no check”), so this order already keeps the head
present, and a source never holds leftovers. Moving the breadcrumb first would
gain nothing here, and an interrupted run would leave leftovers, which the
check of step 1 refuses: the listing is a check, and is never used to decide
what to delete.

### Why `snapshot` asks for the newest node's snapshot

(§8.1 step 1.) The Fenwick parent's backend snapshot is all that the next node
is made from, and checking only that would let a ZFS source that has been put
back carry on or not, depending on a number: with 7 the newest and the dataset
put back to 4, node 8 is made from 0 and succeeds; with 9 the newest, node 10
needs 8, which going back destroyed. Asking for the newest node's as well
gives one answer: `snapshot` refuses, and the user says what is meant, by
`discard`.

Nothing depends on the check for safety. Where it passes although the data
went back (a backend that keeps later snapshots), the new node takes a number
never used, so no mirror parts from the source; it is made from a parent that
was checked; and the repository records what the dataset held at each time, as
a git repository does when old content is restored and committed.

The rest of the newest node's Fenwick path is not checked. A snapshot missing
there, destroyed by hand or by something that thins snapshots, harms no node,
and `snapshot` fails, visibly, if a node ever has to be made from it. To
refuse sooner would stop good backups; and the place for a warning is a
command that checks the dataset, not every `snapshot`.

### Why a node records its backend's version

(§3.2, `{concept:backend-version}`.) A repository is meant to be restored
years after its nodes were made, by a backend that has changed meanwhile.
If a version of the backend ever fails to read what an earlier one sent,
the way back is to build a system with the earlier one, and for that the
user must know which it was. Only the moment a node is made can say, and a
node made without the record can never gain it, so the record is part of
the format from the first.

diffmonger does nothing with it. A warning whenever the version changes
would come at every update of the backend, almost always for nothing, and
would teach the user to ignore diffmonger's warnings; and a way to silence
it would be state for the user to manage. Whether an old node restores is
found by restoring it.

**In `id`, one copy in each node.** A node's `id` is already checksummed,
committed with the node, sent to mirrors and deleted with it, so a field
there needs nothing new. Files of their own, shared by the nodes of one
version, would need a place in the stream to a mirror, a rule for when the
last node using one is pruned (a map of users, built before every prune,
which grows with a mirror's queue), and, with encryption, a key that
several nodes share, where every node has its own. What sharing would save
is a few lines of text beside a `blob`.

**A bound, 64 KiB.** The text is the backend's, and a driver may one day
gather more than a version number, so the bound is generous; but an `id`
is read whole, and a mirror may hold a million that a compromised sender
wrote (§9.3). The bound is what keeps a reading command's memory, and a
mirror's disk beside its `blob`s, within reason.

### Why `snapshot` fails when the backend cannot say its version

(§8.1.) Taking the snapshot anyway, with the version recorded as unknown,
puts the backup first; but the node made that way may be one that every
later node is restored through for thousands of snapshots, and the one
whose provenance is then wanted. Asking the version is one short command
that has no reason to fail, so a failure means that something is wrong with
how the backend is run (a `zfs-cmd` that is not allowed `--version`, say),
which is better found at once than at a restore years later. So the
default is to fail, before anything is changed; the user who knows why it
fails and wants the backup regardless says so, with
`ignore-version-failure=true`, and the node records what was gathered and
what failed, in words that say they are diffmonger's.

A text that is too long is another matter: the backend answered. It is cut
and the cut marked.

### Why pruning comes after the commit

Both orders have the same number of steps; they
differ in what an interruption leaves and how likely it is.

- **The long step runs on an untouched repository.** Sending the stream is by
  far the longest step, and so the likeliest to be interrupted. Pruning first
  puts it after the deletions.
- **Nothing is deleted on a promise.** Pruning first deletes, for a node that
  may never exist, nodes the current head still keeps, whenever the snapshot
  then fails, for good if it never succeeds. Pruning afterwards leaves more,
  which the next run removes. (A full alive set is not required of any
  repository, §1; what matters is that a failed snapshot leaves the
  repository as it found it.)

Accepted costs: at peak the repository holds the nodes about to die as well as
the new node, so a nearly full disk can fail where pruning first would have
made room; and the command can store its snapshot and then report that
finishing it failed.

The argument for pruning first was that it leaves less to go wrong after the
commit. What makes pruning afterwards as dependable is the next point.

### Why the breadcrumb is never more than one node behind

If runs could keep committing nodes without finishing them, the breadcrumb
could fall any distance behind. Finding the newest node would then need a
search, by listing the directory or by walking forward from the breadcrumb
(which is wrong, because pruning leaves gaps above it). The eventual prune
would also be a jump, which can delete the breadcrumb's own head node (§6).

Requiring `snapshot` to finish the previous node first removes all of this for
a repository that takes snapshots: the newest node is found by looking at one
number, every prune is one step, and a one-step prune is unconditionally safe.

### Why there is no staged breadcrumb

The next breadcrumb is not prepared before the commit, inside the node or in a
file of its own: none is needed. That node `L + 1` is present already says a
step is unfinished, and it cannot disagree with itself. The breadcrumb for a
node is a function of the previous breadcrumb and that node's `id`, apart from
capping a timestamp in the future at the present (§3.4), so writing it late
gives the same head as writing it early, and the same `A` or a later one,
which is safe. Its tag is drawn when it is written, whenever that is.

### Why the breadcrumb holds a tag

(§3.2, §3.4, §8.1; `{concept:breadcrumb-tag}`.)

**How a node is made.** Say a source's breadcrumb has head 12. To make node
13, `snapshot` does four things in order (§8.1):

1. It takes a backend snapshot named `diffmonger-13-<tag>`, with the tag that
   the breadcrumb holds.
2. It builds node 13 and commits it: the directory for 13 appears.
3. It prunes the nodes that die at 13, with their backend snapshots.
4. It writes the breadcrumb: head 13, and a new tag.

A run that is killed leaves one of two things, and the next run deals with
it before anything else:

- *Killed between 1 and 2:* a backend snapshot for 13, and no node. The next
  run finds it under the name it is about to use, and **adopts** it as node
  13.
- *Killed between 2 and 4:* node 13, with the breadcrumb still at 12: an
  **unfinished node**. The next run does steps 3 and 4 for it.

Whichever is left carries the breadcrumb's tag for as long as it is pending.
Nothing writes the breadcrumb between steps 1 and 4; and step 4, which is
atomic, is also the moment at which nothing is pending any more.

**What looks the same, by the numbers.** Without the tag, each of the two is
recognised by node numbers alone: a snapshot under the next node's number,
or one node alone above the head. Other things look like that.

A backend snapshot under the next node's number can also be:

- the snapshot of a node that `discard` has dropped, in a dataset that was
  not put back, or that keeps later snapshots when it is, where `discard` was
  not given the dataset;
- the snapshot of a run interrupted before such a `discard`;
- the snapshot of a node this repository never held: a source's dataset
  outlived its repository, and the source is carried on from a copy of a
  mirror that was behind.

Adopting any of these stores old data under a new time. After `discard
after=8` a repository is exactly as it was before node 9 was first taken, so
nothing in it, and nothing the backend can be asked about a named snapshot,
tells a discarded node 9's snapshot from an interrupted run's.

A node alone above the head can also be:

- what a killed `discard` left. A source holds nodes 9, 10 and 11 above node
  8, and the user runs `discard after=8`. It writes the breadcrumb, with head
  8, deletes node 11, then node 10, and is killed. Node 9 is alone above the
  head, exactly as if `snapshot` had committed it and been killed. A
  scheduled `snapshot` that ran before `discard` was run again would finish
  it, if the dataset still held its snapshot, and a node the user asked to
  drop would be back, with later snapshots built on it. Had the kill fallen
  one node earlier, with 9 and 10 both left, `snapshot` would have refused:
  the outcome would depend on the instant of the kill;
- one node waiting in quarantine, in a copy of a mirror that is used as a
  source. Finishing it trusts it, without its wait and without
  `trust-all-and-prune`.

**What the tag does.** The breadcrumb for head `L` already is the state "the
next node is being made": it is in place from when `L` is finished until the
next node is. A tag that is new at every write makes each such state its
own, and putting it in the snapshot's name ties a snapshot, and through its
`id` a node, to the state it was made in. So `snapshot` compares the tag
before it adopts a snapshot (step 6) and before it finishes a node (step 1),
and the cases are told apart:

- what `snapshot`'s own killed run left carries the breadcrumb's tag, as
  above;
- what was there before a `discard` carries an earlier one, since `discard`
  writes the breadcrumb, with a new tag, before it deletes anything;
- what a lost repository made, and a node that a sender put into a mirror,
  carry a tag of another repository's breadcrumb. A mirror's own breadcrumb is
  written by `receive`, and no sender has seen it, but for a source carried
  on from a copy of that mirror (below, "Two copies of one mirror").

No write, no file and no backend command is added, and nothing ever clears a
tag or compares two. `discard` needs no rule of its own for it: it writes a
breadcrumb, as every command that writes one does.

**In place of the uuid.** The tag takes the place of the repository's uuid in
the name. What the uuid did there, and what does it without:

- *Two repositories on one dataset do not collide:* sixteen random bytes
  keep them apart as well.
- *An interrupted snapshot is recognised:* the tag does it, and tells it from
  the cases above.
- *A snapshot is destroyed only when it is exactly the one meant* (§8.1): the
  name in the `id` must hold the node's own number, and the GUID must be the
  one stored. The number is what stops an `id` copied from another node from
  directing the destroy at that node's snapshot. Given up: an `id` copied
  from another repository on the same dataset, for the same node number, is
  not caught by its name.
- *A name says whose it is:* given up. Whether a snapshot belongs to a node
  is found by comparing the dataset's snapshots with `list-nodes` of each
  repository that uses it.

**What it does not cover,** each of them accepted:

- *A source's own repository replaced by an older copy of itself,* or a copy
  used beside the original (§10). The copy holds the tag that the original
  went on under, so it can adopt the original's next snapshot. That is
  narrow, since the copy must be within three nodes of the original, and
  mild: what it adopts is a true snapshot of the dataset, taken after the
  copy's newest node, and a fresh one follows. Without the tag, every later
  snapshot would be adopted in turn. Using two copies of one repository is
  not a use diffmonger supports.
- *A backend that does not name its snapshots,* such as one whose identifier
  is a hash of the content. It has nothing to adopt, since nothing is named
  before the node is built; but the name of an unfinished node's snapshot
  cannot be compared, and `snapshot` skips that (§8.1 step 1). Such a
  backend's identifiers are expected to be unique, and that is taken to be
  enough until one is written, when this is to be looked at again.
- *Two copies of one mirror, each carried on from in turn, on one dataset.*
  A copy of a mirror holds the mirror's breadcrumb, tag and all, and no step
  of a recovery need write it (§17.1: `trust-all-and-prune` writes it only
  when the head moves). So two copies made while the mirror's breadcrumb
  stays as it is are the same, byte for byte, and the second takes what the
  first left in the dataset for its own:

  1. A source host has a dataset and, on another disk, its repository. A
     mirror, elsewhere, is at node 5; its breadcrumb holds tag `T`.
  2. The repository's disk fails. The dataset survives, with the live data.
  3. The mirror is copied to the source host and its `mirror-config`
     deleted (§17.1). The copy is the source's repository from here on, and
     holds tag `T`. The dataset is kept, since it survived.
  4. On Monday the scheduled `snapshot` runs on the copy. It takes the
     backend snapshot `diffmonger-6-T` and stores node 6.
  5. Before node 6 is sent to the mirror, the copy is lost too (or deleted,
     to do the recovery again). The dataset holds `diffmonger-6-T`; the
     mirror is at node 5 with tag `T`, as before.
  6. On Thursday the mirror is copied again. The second copy is what the
     first was at step 3.
  7. `snapshot` on the second copy asks for the name `diffmonger-6-T`, finds
     Monday's snapshot under it, and adopts it as its own interrupted run's:
     node 6, with Thursday's timestamp and Monday's data. It then takes node
     7, which holds Thursday's.

  Nothing is lost and the repository is valid: every node restores, and
  Monday's state is kept. One node's timestamp is later than its data, by
  no more than the time from the first recovery to the second. It takes two
  losses in a row, one dataset kept through both, and nothing sent to the
  mirror between them.

  The same tag has a second effect. Had node 6 reached the mirror at step
  5, it would wait there in quarantine under the mirror's own tag, and
  `snapshot` on a second copy whose dataset holds its backend snapshot would
  finish it as its own unfinished node, where it refuses any other waiting
  node until `trust-all-and-prune` is run. The node is the recovered
  source's own first, so in the procedure of §17.1 it is one the user was
  about to trust.

  The first ends once the mirror holds a node of the recovered source: a
  later copy holds it too, and goes on from it under a new tag. The second
  ends once the mirror trusts one, which writes its breadcrumb anew. So the
  user documentation says to take a snapshot and send it to
  the mirrors as soon as a source has been recovered, which also tests the
  whole arrangement. Having `trust-all-and-prune` always write the
  breadcrumb, and the recovery always run it, would give each copy a tag of
  its own; it is not done, for a wrong date in a case this unlikely.

## `restore`

### Why `restore` asks

When nodes are above the breadcrumb and no `node` is given, `restore` fails
and asks (§8.4). Quarantined nodes are normal (a manual snapshot before a
risky change leaves one), and most restores follow an accident, not an attack;
but if the source was attacked, the quarantined nodes are the attacker's.
Either silent default would hide one of those cases, so the user is asked.

### Why `restore` rolls back

A restore is asked for a node, so it leaves the dataset at that node,
whatever the dataset held. Moving a dataset between nodes, backwards as well
as forwards, is what choosing the node to recover to needs (§17.2), and the
usual reason to restore an older node is that the newer data is bad, so a
restore that left newer data in place and exited 0 would be the worst
outcome.

Receiving already rolls back: each receive discards every snapshot after
its base (restoring 21 onto a dataset at 23 receives 21 from 20, discarding
22 and 23). The only case it leaves is the one where nothing is received,
which is when the whole path, the target's own snapshot included, is
present: restoring 20 or 22 onto a dataset at 23. A rule that rolled back in
the first case and refused in the second would follow how a receive works,
not anything the user could predict; so `restore` rolls back in both. The
code has one path, the skips and receives, and a rollback to the
target only when nothing was received, which needs no question to the
backend beyond the check already made for each node: once anything is
received, every later node of the path is received too, and the dataset is
at the target.

Rolling back to the target's own snapshot, which matches its stored
identifier, gives exactly the target's state. Receiving the target again
from its parent instead would prove only that the target's blob decodes,
not its whole path (a restore into a new dataset proves that), and it would
first destroy the one copy of the target known to be good, in favour of one
from a repository that may be a replica caught part-way through a sync.

`restore` does not refuse a rollback that would leave a source unable to
take its next snapshot (one that discards its newest node's backend
snapshot). It cannot know in general whether a dataset is
one that some repository takes snapshots of: a check could protect only the
repository being read from, not, say, a source whose dataset a mirror's
restore is pointed at. So the rule is the user's, as is keeping every other
program off the dataset during a restore (§10); and `snapshot`'s failure at
step 1 says what has happened and what to do.

### Why `restore` leaves the repository alone

(§8.4, §17.3.) A restore of an older node onto a source's own dataset could
be recorded in the repository, by moving the breadcrumb back to that node, so
that `snapshot` would know from the repository alone that `discard` is due.
It is not:

- `restore` cannot tell whether it is given the source's own dataset, and
  most restores are to look at old files in another one; each would stop the
  source's snapshots. It also works on mirrors, and on repositories that can
  only be read.
- `zfs rollback` puts a dataset back without diffmonger, and would not be
  recorded.
- Going back by one node could not be told from an interrupted `snapshot`:
  both are a breadcrumb at `L` with node `L + 1` present (§8.1), and the next
  `snapshot` would finish that node and carry on.

Whether a restore was to look or to return is what the user means by it,
which neither the dataset nor the repository holds. `discard` is how the user
says it, and it is a command of its own because the first restores, to choose
the node, are to look.

## `discard`

### Why `discard` exists

(§8.16.) When a source is carried on from node `c`, whether after a loss, after
an attack or by going back, the nodes above `c` belong to a history that has
been given up, and their numbers are about to be used again. In a source they
stop the next snapshot; in a mirror, everything the source sends. The
alternatives to dropping them are a new repository, by export, whose mirrors
start again from nothing; a second mirror made from the first one's nodes up
to `c`, which needs room for two; or leaving a mirror until the nodes die,
which can take as many snapshots as have been taken already (“Why a node
names its parent's version”).

**What it costs the invariants.** It alone moves the breadcrumb back (R3),
deletes above HEAD (R6), deletes on a mirror for a reason other than
quarantine (M1), and lets a node number be used again (R1). Those rules are
the mirror's defence against its sender, and the sender cannot run it (§9.4);
whoever can, controls the mirror already.

**Why the breadcrumb is written first.** The nodes to drop may include the
head, so deleting first could leave the breadcrumb naming an absent node (R5).
Written first, an interruption leaves nodes above the head, a state every
command already has an answer for. It is the pruning routine's order, for the
pruning routine's reason (“Why the breadcrumb moves first on a mirror”).

**Why it leaves a repository that can carry on.** Every node at or below
`after` keeps its Fenwick path, which lies at or below it, so R7 and R5 hold.
A node at or below `g` that was alive at `L` is alive at `g` (property 4), so
nothing trusted before is dead after. And a source holds nothing dead at `g`,
so S3 holds.

**Why the dataset is optional.** Nothing rests on it. A mirror has no
dataset, and a source's may be lost, so `discard` has to work without one;
and then the backend snapshots it leaves have to be harmless, which the tag
makes them (“Why the breadcrumb holds a tag”). Given the dataset, it tidies:
on ZFS, putting the dataset back has done so already, but a dataset that was
not put back, and a backend whose snapshots outlive going back, keep every
dropped node's snapshot, and once the nodes are gone nothing records their
names. Only `discard` knows them at the moment they become garbage. Printing
them for the user to destroy was considered, and is error-prone to act on.
Requiring the dataset on a source was considered too: a source run without
it, or with a copy of the repository that has none, would leave the snapshots
all the same, so it could only be a reminder. Remembering it is the user's.

**Why, given a dataset, it asks for `g`'s snapshot.** It is what the next
`snapshot` will ask, asked before anything is dropped, and it catches a
dataset named by mistake, in which `discard` would find nothing to destroy
and say nothing.

**Why it destroys an interrupted `snapshot`'s snapshot.** It is the snapshot
of a node above `after`, which `discard` would have dropped had the run
finished. Once the breadcrumb
is written anew, nothing can adopt it and nothing records its name. It is
found as `snapshot` finds it, under the derived name, and destroyed by the
identifier found.

### Why nodes reach a mirror only through `receive`

This is the reasoning behind `{concept:mirror-streaming}`.

**What streaming gives.**

- The assumption becomes "the sender can run one command on the mirror
  host", which `ssh` forced commands and `sudo` provide.
- Each node is written once, by the mirror, as it arrives. Nothing waits
  within the sender's reach.
- Nodes arrive in increasing order, so what is committed is a prefix of what
  was sent; every node can be required to arrive after its Fenwick path; and
  after a complete stream from an honest source the mirror holds every node
  the source holds (§9.2).
- `send` holds the sender's lock, so a transfer never overlaps a `snapshot`.
- The framing tells a complete node or key from a partial one.
- Nothing at or below the mirror's greatest node can be ingested.
- Only diffmonger writes to `snapshots/`, so its listing is exact (R9,
  `{concept:dir-listing-for-mirror}`).

**What it costs.** The two machines must be connected by a pipe while the
transfer runs: a sender cannot leave its nodes in intermediate storage for
the mirror to collect later. Any command that gives a two-way pipe will do
(`ssh`, `sudo -u`, `socat`), and the mirror host runs diffmonger in any
design, so the tie to transport is small.

**Why `send` starts the pipe, and why the pipe is two-way.** The sender has
to learn the mirror's greatest node, or it would send its whole alive set
every time, node 0's full stream included: about a full backup per transfer.
A one-way pipe (`diffmonger send | ssh … receive`) cannot tell it, and with a
forced command the sender has no other way to ask. Starting the command
itself, as `export-repository` does, also lets `send` hold its lock for the
whole session and report the mirror's exit status.

### Why a node names its parent's version

(`{concept:id-chain}`, §3.2; what a mirror does with it, §9.2.) Node numbers
alone do not say what a node was made from, once two copies of a repository
have parted (§17). A mirror that checked only that the Fenwick path was
present would first take nothing, while every session succeeded, and then
ingest nodes made from parents that it held only in the other history's
version. Those cannot be restored, and nothing would say so until a restore
failed.

**Only the Fenwick path of the mirror's greatest node `G` matters.** A node
`m > 0` is on the path of `s` exactly when `m ≤ s < m + LSB(m)`, and node 0
always is. Let `s > G`, and let `m ≤ G` be on its path. Then
`m ≤ G < s < m + LSB(m)`, so `m` is on `G`'s path. Whatever else a mirror
holds, no later node is made from it. (`G` is the greatest node present, not
HEAD: a node waiting in quarantine can be the parent of what comes next.)

**One checksum per node is enough,** because the parent's checksum covers the
parent's own. The sender need not prove anything about `G`'s path, which it
could not always do: an honest source may have pruned part of it since.

**Why the parent, and not the previous node.** A chain through every node in
turn, each `id` holding the checksum of node `N − 1`'s, is the more familiar
shape. It fails because a repository need not hold consecutive nodes.

- *A mirror could not check it.* It holds only what its source still had when
  each session ran, so the previous node may never have reached it. A mirror
  at 8 whose source is now at 12 is sent 10, 11 and 12, because 9 has been
  pruned: it has nothing to compare 10's checksum with, and no way to work it
  out. In the same way `verify` could not check a repository, since pruning
  leaves gaps in every one. The parent is always there (R7): a node is
  ingested only when its parent is held, and no repository deletes a parent
  while it holds a child.
- *What could not be checked would have to be let pass or refused.* Let pass,
  a parted sender gets by wherever there is a gap; refused, so does an honest
  one.
- *It would ask the wrong question.* What a node needs in order to be restored
  is its parent, in the version it was made from, and that one's parent, and
  so on: exactly what the checksum covers. If only node 9 differs between two
  repositories, 10, made from 8, restores in both, and there is no reason to
  refuse it.

So the checksum does not show that two repositories have the same history,
only that a node can be restored from what is held here.

**A session that has parted is refused at its first node.** Let the sender
send a node `t` with a node `m ≤ G` on its path that differs from the
mirror's, and let `s` be the lowest node it sends. Then
`m ≤ G < s ≤ t < m + LSB(m)`, so `m` is on `s`'s path. The parent of `s` is
held by the sender (R7), and is not above `G`, or it would be sent, and is
lower than `s`. So it is one that the mirror must hold and compare, and its
checksum covers `m`. Nothing of the session is ingested.

**An honest sender is never refused.** A mirror holds only what its source
sent, byte for byte, so its versions are the source's, and the source's newest
node is at or above `G`. (“Why `send` syncs before it sends” closes the one
gap.)

**How long a mirror refuses, left alone.** Let `c` be the last node the two
histories share, and `k` the number in `(c, G]` divisible by the highest power
of two. There is one such, and it is on `G`'s path. The nodes above `G` that
are made from the other history lie below `k + LSB(k)`, and the last of them
is dead by `k + 2·LSB(k)`. From there nothing the sender sends needs them. How
long that is depends on where the numbers fall: a parting of one node can last
for two more, or, across a large power of two, for longer than the repository
has existed. So `discard` is the remedy, and waiting is not relied on.

**In the node, not only in the stream.** `send` could give the parent's
checksum beside each node instead, with no field in `id`. The mirror would be
as safe, but the check would exist only at that moment. In the node, `verify`
makes it in any copy, without keys, and R7 says in full that a node can be
restored.

### Why `send` syncs before it sends

(§4.4, §8.9.) `snapshot` can be killed between a node's commit rename and the
`fsync` that makes it durable. A `send` then sees the node and sends it, and a
power loss at the source can undo the rename. The next `snapshot` adopts the
same backend snapshot and makes the node again, with another timestamp and
session key: another `id`. The honest source would first be behind its mirror
and then hold another version of its newest node, and be refused. With the
rename durable before anything is sent, what a mirror holds is never taken
back.

### Why the limit is large

The limit bounds what a mirror holds above its breadcrumb. Nodes above HEAD
are not deleted, so a sender sending a few rogue nodes at a time could
otherwise grow the mirror without end. An honest queue can grow during a long
quarantine or a burst of manual snapshots, so the limit has to be generous.

Ingestion is not all-or-nothing when the limit is met. Partial ingestion has
to be a valid state in any case, since a stream can be cut off between two
nodes, so stopping at the limit adds no new state.

### Why a repository stops below the tree's limit

The breadcrumb records `untrusted_begin`, one more than its head, and the
code holds it as a node number. A head at the tree's limit would need a
successor above it, so a mirror that ingested a node numbered `2^62 − 1`
could never move its breadcrumb there: once that node passed quarantine,
discovery would fail in every run, and pruning would stop for good. Only a
forged node can be there (a source reaches it after `2^62` snapshots), and
a denial of pruning is outside what quarantine defends (design.md §12), but
refusing the node at ingestion costs one comparison, and it is refused as
any malformed node is: ingestion ends there, keeping what came before, and
pruning runs. A directory in `snapshots/` named above the limit can only be
outside interference; it is ignored like any other name that is not a node,
as one too large for 64 bits is, so that it neither stops the reading
commands nor is ever deleted.

### Why a mirror refuses `snapshot` and `snapshot-import`

A mirror's nodes must be its source's: `send` sends the nodes above the
mirror's greatest (§9.2), so a node put into a mirror by other means hides
what the source sends.

- **`snapshot`.** A mirror with nothing waiting and no leftovers passes
  `snapshot`'s check of state (§8.1). Given a dataset holding the Fenwick
  parent's backend snapshot (a mirror on the source's machine given the
  source's dataset by mistake, or a dataset restored from the mirror), it
  would add a node `L + 1` that the source never made. The next `send` would
  start above it, so the source's own `L + 1` would never arrive, and the
  mirror would have parted from its source (§17), and refuse it (§9.2).
- **`snapshot-import`.** A mirror whose first `receive` brought its identity
  and keys but no node would accept an import of node 0, with the same
  result.

Key slots are different. A slot is valid only with the repository's
signature and is filed under its own fingerprint, so a slot added on a
mirror by `import-keyslot` takes no place a source's slot needs, and one
retired there by `retire-keyslot` is retired exactly as a tombstone from the
source would retire it. Both are allowed.

The check is of a state, as §11 principle 6 asks, not of a role: the file's
existence means that `receive` fills the repository. It is what lets
`{concept:mirror-streaming}`'s "nodes enter a mirror's repository in one way
only" be checked rather than assumed. A copy of a mirror with
`mirror-config` deleted is a source and may get nodes and slots of its own
(§17.1), which is right: no `receive` fills it any more. `trust-all-and-prune`
stays allowed: it adds nothing, and an administrator may want to clear the
queue.

### Why a mirror is tied to its source first

`{concept:initiation-order}` (§4.9). A mirror's identity is three files,
written by three renames, so an interrupted first `receive` can leave some
of them. Writing `repository-uuid` first makes that harmless by order
alone (§4.2, principle 4): once it exists, `receive` refuses every sender
with another `repository-uuid`, so whatever an interruption left belongs to
the one source the mirror can ever have. Its next session finds its own
`keys/public`, if it had one, checks it like any later session, and writes
what is missing, with `initargs` last. Nothing of the identity is ever
written twice or removed, and no state needs recognising.

Had another file come first, an interrupted session could leave one
sender's file for another sender's session to meet: a `keys/public` that an
unencrypted sender would neither replace nor be checked against, breaking
R14 once its `repository-uuid` was written.

`initargs` comes last because it is what the reading commands need, so its
existence can mean that the identity is complete ("has a source", R13),
and `keys/public` comes before it so that, when `initargs` enable
encryption, the keys are already there.

The cost: a first `receive` from the wrong source that is interrupted ties
the mirror to that source. The mirror holds nothing else, so it is deleted
and made again with `init-mirror`, which is cheap, and the mistake is rare.

One list for every command that creates these entries (§4.9) makes it a
matter of reading one table to see that `init` and a mirror's first
`receive`, which create the same files, create them in the same order.

### The stream's encoding

**The protocol version first, in both directions.** Text written into the
stream before diffmonger starts (a shell startup file on a host reached by
`ssh`) goes towards whichever end did not start the session. If only
`receive` sent the version, text towards `receive`, when the mirror starts
the session, would be read as a length or a UUID, and refused only if the
bytes happened not to decode. With the version first both ways, each end
checks the other's before reading anything else, so the session fails
before anything is ingested whichever end starts it. Each end writes its
version before reading the other's: both are 32 bytes, so neither write can
block, and no order between the two ends is needed.

**32 bytes, unframed.** The version is read as exactly 32 bytes, not as a
message, so that stray text is never taken for a message's length. It is
the content of `diffmonger-version`, so the stream follows the repository
protocol, and a sender and a mirror of two drivers are refused before
anything else is read: the files it carries (`id`, `keys/public`, the key slots and
tombstones, `initargs`) are sent
as they are on disk, and their formats are part of that protocol. A second
identifier for the stream would have to change whenever they do. (The
export–import header has its own identifier because it is not made of
repository files.)

**Messages with a length.** `Serialisation.hpp` decodes from memory, so a
message is read whole before it is decoded, and its length bounds that
read. One bound, 1 MiB, is far above any honest message (the largest, the
identity, holds a few key slots of at most about 470 bytes each) and
below anything a forged length could make
costly. Requiring the fields to decode exactly, with nothing left over,
means that a message either is what it claims or is refused. Encoding the
stream with the code that encodes the files keeps one small, self-contained
encoder to audit. The cost, two reads per message, is per node and not per
byte: nothing next to the `blob` it precedes.

**The `blob` outside the messages.** A `blob` can be of any size and is
never held in memory: it is copied into `temporary-snapshot/blob` as it
arrives, hashed on the way (§9.2). Its length travels in the node's message,
so `receive` checks the node's `id` (its number, timestamp and Fenwick path)
before reading any of its `blob`.

**The end marker is an absent node.** A node message is an `optional`, so
the end needs no encoding of its own. A stream that ends without it was cut
off (§9.2).

**No acknowledgement per node.** Nothing needs one: what was committed is a
prefix of what was sent, and the next `send` starts above the mirror's
greatest node (§9.2).

**Closing the stream before pruning, or before waiting for `cmd`.** When
`receive` refuses a node it stops reading, but `send` may still be writing a
large `blob`. If `receive` started the session and waited for its `cmd`
while still holding the stream, `send` would block on the full pipe, `cmd`
would never exit, and the session would hang. Closed, the stream makes
`send`'s next write fail at once, and `cmd` exits. Closing before pruning
also means `send` does not wait out the prune. `send` closes its end before
waiting for its `cmd` for the same reason, so that a `receive` still reading
sees the stream end.

### Completeness and integrity

#### What is checked, and when

- **When computing HEAD:** only which nodes are present. No file's contents
  are read except the small `id` of the breadcrumb head and of each
  candidate.
- **When ingesting a node to a mirror:** that the stream held the whole node
  (its framing), and the whole `blob` against the checksum in `id`
  (`{concept:mirror-streaming}`).
- **When reading any file but `blob`:** its own checksum
  (`{concept:file-checksum}`, design.md §3), by whatever reads it.
- **When restoring:** with encryption, the stream's own authentication detects
  truncation and alteration. `restore` does not compare the checksum as well
  (design.md §8.4).
- **By `verify`,** with no key: every file's checksum, every `blob` against
  its `id`, and every invariant a copy can show (design.md §8.15).

#### Partial transfers

A stream can be cut off at any point. Every node and key slot in it is
prefixed with its length, so `receive` knows whether it has the whole of one
before committing it; a partial one is discarded with the scratch, and the
next `send` sends it again (`{concept:mirror-streaming}`). Nothing has to be
cleaned up.

#### Not recording the blob's size

The size of `blob` is not recorded in `id`. The stream carries each length in
its framing (“Partial transfers”), and on disk the size of the file is the
size.

#### The checksum

Discovery never reads a blob: its cost would become proportional to the data
stored. The checksum is read
against the blob once per node, at the one point where every byte is being
copied anyway. Under `{concept:mirror-streaming}` the framing already tells a
complete node from a partial one, so the checksum is a further check (§3.2).
It is written from the start nonetheless, so that `id` has one format.

It is not a defence against forgery. Whoever forges a node writes a matching
checksum. It tells bytes as written from bytes damaged since, in a copy
or at rest, and nothing more.

#### Why every file carries a checksum

The bytes a repository holds are kept safe first by where it is kept: a
filesystem that checksums its data, storage that scrubs, a transfer that
verifies. diffmonger does not replace those. It checksums its files for
two reasons of its own.

- **Damage is reported as damage.** Without a checksum, damage shows as
  something else, or not at all: a damaged key slot as a wrong passphrase
  (both fail the sheet's tag) or as one planted without
  the secret (both fail the signature), a damaged timestamp or snapshot
  identifier in an `id` not at all until something acts on it. A checksum
  turns each into a refusal that names the file.
- **A copy can be checked without a key** (`verify`, design.md §8.15).
  `blob` alone would leave the `id`s unchecked, and every node descending
  from one needs it to be restored.

Sixteen bytes, where `blob`'s checksum has 32: a damaged file passes its
check with a chance of one in 2¹²⁸, and nothing else is asked of it.

Every file, not a chosen few, because one rule, written once where files
are read and written, is simpler than a list, and no record carries it as
a field. The exceptions are those a checksum adds nothing to:
`diffmonger-version`, which is recognised before anything else and whose
format must outlast every other, and whose content is compared with
128-bit identifiers; and `blob`, checksummed in its `id`.

Everything is checksummed unless there is a strong reason not to. The
messages between two diffmonger processes, the stream and an export, are
the one exception, for two reasons together: they exist only in a pipe
between the two, never kept as they are, whose integrity is the
transport's (ssh authenticates every byte); and the command at the far end
stores each record under a checksum of its own, after checking the one
thing a pipe could corrupt unseen, a `blob`, against its `id`. What the key
commands write is different: keys, a slot and a token are made on a
trusted machine and carried to the source, often by hand, and a copy of a
slot is kept, often for years, on whatever medium is at hand. So they
are files wherever written, standard output included.

A checksum over a whole slot says that it is damaged, not where: finding
the line mistyped in a slot typed back stays a separate tool's
(design.md §16).

#### What `verify` checks

The whole repository, not a part of it: every file's bytes, and every
invariant that a copy of the repository can show to hold, which are those
of repository-invariants.md §1 that hold at every instant whatever was
interrupted. None of them can be broken except from outside, so a
repository that fails one is damaged, never merely unlucky. What a copy
cannot show is left out: whether the repository is a source or a mirror
(a copy of a mirror without `mirror-config` is a source), so a source's
invariants and the leftovers allowed on a mirror are not checked; and the
backend's identifier inside an `id`, which a mirror stores unchecked, so
that a mirror under attack is not called damaged storage.

#### Why `verify` stops at the first problem

A bad `id` loses its node and every node descending from it, which, for the
largest power of two at or below the newest node, or for node 0, is every
node above it; a bad `blob` loses the same. Once anything is damaged, the
copy is damaged, and the remedy does not depend on how much: another copy,
or a node chosen by restoring. Which nodes can still be restored is what
`list-nodes` and `restore` already say. Checking on after a problem would
need a count, a summary and a second exit status, for no decision the user
could take differently. Corruption is not expected at all on storage that
checks its own data, so time saved in finding it is not worth code
either: one pass, in increasing order, so that node 0 is
checked first.

#### Why `verify` does not look for a missing node

A repository keeps no record of the nodes it should hold: the nodes are
the record (R9). The breadcrumb's head must be there (R5), and every node
that a present node is restored from (R7); `verify` checks both. Of any
other node, absence says nothing, because healthy repositories lack nodes
of their alive-after sets: a source made by an export up to an earlier
node, a mirror whose transfer was cut off, a mirror whose HEAD stopped
inside a jump (repository-invariants.md §4). No rule on the state alone
can call a hole damage without calling those repositories damaged.

A record of the trusted set in the breadcrumb would tell a hole from a
node never held. It is not kept: it would be state whose only use is to
detect one kind of damage from outside, and that damage costs one restore
point, every other node restoring as before. Against that it would add a
rule to every command that writes the breadcrumb, and a reason for
`snapshot` to refuse a repository, which stops the backups to report the
loss of an old one.

Whether a copy is complete is a question about two repositories, and the
original is the record of what the copy should hold. Comparing the two
(`list-nodes show=all` of each, then `verify` of the copy) also covers
what a record in the breadcrumb could not: the nodes above it.

## Export and import

### What an export replays

An export at `N` replays only the present nodes in `alive-after(N)` (§8.5):

- In a source only `alive-after(L)` should exist, and for `N ≤ L` every
  present node up to `N` is alive at `N` (it is alive at `L`, so
  `T(k) > L ≥ N`). The rule excludes something only when `N = L + 1` is
  unfinished: what remains of `prune(L + 1)`, which `snapshot` was about to
  delete.
- On a mirror, exporting at `N` is the user saying that `N` is trusted. Had
  the mirror trusted `N`, its pruning routine would have deleted every node
  dead at `N`: leftovers, and stale nodes above `L` (§1, §6). So the user
  has no reason to expect them in the export.

### Why `incomplete-repository` exists

Every command but `snapshot-import` refuses a repository holding
`incomplete-repository` (§4.6), reading commands included: the repository is a
truncated copy of the old one, and the old one is still there to restore from.
Two things could go wrong without the file.

**An interrupted export can leave the dataset without a snapshot that the
next `snapshot` needs.** A node `n` is received from its Fenwick parent with
`zfs receive -F`, which destroys every snapshot newer than the parent's. In
an export that runs to its end that is harmless (§8.5 step 3). But take an
export up to node 50, which replays 0, 16, 32, 40, 44, 46, 48, 49 and 50,
interrupted once 48 has been received and before it is committed. The last
node of the new repository is 46, so its next `snapshot` makes node 47, from
46. Node 48 was received from 32, which destroyed the snapshots of 40, 44
and 46, so the snapshot that 47 needs is gone, and the repository can never
take another. Interrupted after the receive of 32, it is node 17 that cannot
be made; after any other receive of that export, `snapshot` could carry on.
In general, where `p` is the last node committed and `n` the one received,
it can carry on exactly when `parent(p + 1) ≤ parent(n)`: always if
`n = p + 1` or `parent(n) = p`, and otherwise as the numbers fall. An
outcome that depends on that is one nobody could predict, and even where
`snapshot` works, it adds to a truncated copy of the history that was to be
moved. So there is one outcome wherever the export was cut: the repository
is refused, and the export is run again.

**Another command can run between two imports.** Each `snapshot-import` is a
process of its own, which holds the new repository's lock only while it
runs. In the same export, a `snapshot` run on the new repository just before
the import of 32 would make node 17 from the half-built dataset. The receive
of 32 would then destroy 17's snapshot, the export would go on and succeed,
and the new repository would hold a node that the old one never had, with
nothing to say so. The file is there from before the first receive until
after the last breadcrumb write, and every other command checks for it once
it has the lock, so none runs in between. (Holding the lock for the whole
export would do the same, but needs one import process for all of it.)

### Why an export into itself is not detected

There is never a reason to export a repository into itself, so detecting it
would be code only to tolerate a mistake that changes nothing (the export
waits; the import would be refused at step 1). Detecting it would mean, for
example, giving the import a descriptor of the exporting repository's
directory to compare with its own, which adds code and a complication when
the import runs on another machine through `ssh`.

### When recovery exports, and why

After the loss of a source, and after an attack in which the passphrase
cannot have become known, the source is carried on from a copy of a mirror
(§17.1, §17.2): the passphrases stay as they were, and the mirrors keep what
they hold and go on receiving from the same identity. Deleting
`mirror-config` is all it takes to make the copy a source's repository
(`{concept:mirror-differs-only-by-mirror-config}`).

**Why that is enough after an attack.** A mirror's defences mean the attacker
can have added to it only what `receive` accepts (§12). Without the repository
secret, that is nodes alone: every key slot is signed, and a tombstone needs
the slot's token (cryptographic-design.md §2). The attacker's nodes are those
above the last good one, and `discard` drops them, from the copy and from each
mirror (§8.16). A mirror on which it has not been run refuses the recovered
source, so nothing of the attacker's is ever built upon (§9.2).

**Why an exposed passphrase needs an export.** An attacker that had the
passphrase (§19) holds the repository secret, and may have added slots of its
own, validly signed, that cannot be told from honest ones. A repository
carried on from the mirror would keep that secret, and seal every later node
to a key the attacker holds. An export makes a new secret (§8.13, §17.2) and
copies no slot: it decrypts with the old repository's secret, and import seals
each node to the new repository's sealing public key (§8.5). A new secret
means a new identity, and mirrors made afresh. A passphrase that could be
guessed counts as exposed: whoever took over the source has its key slots, and
nothing limits how long they may try.

**No separate restore.** Export already restores what it replays: import
receives each node into its own dataset, in increasing order, ending at `N`
(§8.5). That dataset is the one the new repository must go on from, since
`snapshot` checks for its newest node's snapshot and the Fenwick parent's in
it (§8.1 steps 1 and 4). A dataset restored separately could not serve: it
holds the old repository's snapshots, under the old names, and no node of the
new repository names them (`{concept:import-receives}`). So before an export,
restoring is needed only to choose `N`, when the time of the compromise is not
known.

### Why an import records its own backend's version

(§8.5, `{concept:backend-version}`.) An import does not copy the exported
node's `blob`: it receives the stream into its dataset and sends it afresh
(`{concept:import-receives}`). The `blob` it stores is therefore the work
of the importing backend, and that is the version a later reader of the
`blob` needs. The versions that made the exported nodes stay in the old
repository, where `dump-backend-versions` shows them.

**It asks before it receives.** A failed import cannot be resumed (below):
the new repository and its dataset are deleted and the export run again.
Asked before anything is changed, a backend that cannot say its version
stops the export at its first node, at no cost. This is possible because
the text does not depend on the dataset, which does not exist before node
0's receive. A driver whose text did depend on it (the dataset's
properties, say, or the features its pool has enabled) could be asked only
after that receive, which may take hours, and a failure then would cost a
rerun of the whole export, unless `ignore-version-failure=true` had been
given. That is unsolved, and is why `BackendDriver::version()` makes no
promise that the dataset exists.

### Why an interrupted export is not resumed

A rerun can check which nodes are already present, but not
that it uses the same driver options. For example, `initial-receive-args`
would silently not apply, since node 0 is not received again, and a changed
`receive-args` would apply only to the nodes received on the rerun. Detecting
that needs state recording the first run (a marker file holding the command,
or a record of its options), state that is useless once the export
completes, and a step to remove it. Export is a rare recovery operation, and
a failed one costs time, not data.

## Threat model

### Why reading commands stop at the first unreadable `id`

`{concept:honest-prefix}` (design.md §1). A forged node may carry anything
in the two parts of it that belong to the backend: its `blob`, and the
backend's snapshot identifier inside its `id` (§12). Ingestion could decode
the identifier, and even check that it names the derived snapshot, but
that would only make a forged node look valid: its `blob` could still be
garbage, and nothing short of restoring it can tell. A check that covers
one of the two and not the other defends against nothing, since an
attacker turned away by it changes the other instead, and an honest sender
never needs it. The one defence that covers both is for the reading
commands, which are how a mirror is recovered, to work node by node, so
that a bad node costs only itself and what depends on it.

Ingestion still decodes the rest of the `id`, because it runs on what it
decodes: the number orders the nodes and drives quarantine, the timestamp
keeps R11, the checksum is compared with the `blob`. Refusing an `id` that
does not decode costs nothing more.

Where to stop follows from the order of ingestion. Nodes enter a mirror in
increasing order, each session above the last node committed, and an
honest sender never sends an `id` that cannot be read. So the lowest such
node marks the point from which the sender misbehaved, and every node above
it came later. Some of those may well restore, when their Fenwick paths
avoid the bad node, but they are not to be trusted, so `list-nodes` lists
none of them. Its exit status 2 says that the list stopped short, so that a
script restoring every node it lists cannot mistake a partial list for a
whole one. Warnings alone would not do: they never change the status.

A node named explicitly is still restored or exported, above the bad node
or not: the user chose it, and outside the threat model (a failing disk, an
incomplete copy) a bad `id` can be honest damage, below which, and beside
which, the data is good. `restore` reads no `id` off its target's Fenwick
path, so it does not even look; export reads those of the nodes it replays,
and leaves out a bad one, and what depends on it, rather than give up the
rest.

The commands that change a repository keep failing on an `id` they cannot
read: if anything is unexpected, they do not mutate (§4.2, principle 7). On
a mirror none of them decodes a backend identifier, so forged content never
stops pruning.

### Why the passphrase is never typed on the source

The backup passphrase is the one secret the user cannot look up: it is what
they use to recover from the loss of every other piece of their digital
data, their password list included. Its compromise is about as bad as
anything can be, so diffmonger treats it as the most sensitive thing it
touches. The source is the machine assumed to be compromised at any time
(§12), and a passphrase typed there could be captured; the mirror host must
hold no passphrase, so that whoever controls it gains no plaintext. So no
step diffmonger asks of the user may need the passphrase on either.

Taking snapshots needs only public keys (§3.3), so the source never needs
the passphrase in normal use. Decryption happens on a recovery machine
after an attack, which is then assumed trusted, and from time to time to
test the backups and to keep the passphrase remembered. A test is done on a
machine that is air-gapped while the passphrase is in it, and wiped before
it returns to a network, so that a passphrase typed for a test cannot leak
later. This asks a lot of a casual user, who may well type the passphrase
on the source anyway; that is their risk to take, not something the design
may depend on or require.


### Why the mirror host is never administered from the source

The mirror's defences rest on the sender being able to run only `receive`
on the mirror host (§12). A login from the source breaks that assumption
whatever it is for: an attacker on the source can capture it and act on the
mirror host as the user. So the rule holds with or without key slots: no
design can let a compromised source administer the mirror host and still
protect the mirror. diffmonger keeps the occasions few: retiring a slot,
the commonest reason to touch every mirror, travels through `send` instead
(cryptographic-justifications.md, “Retiring a slot”).

### Why the cost of breaking the rules is stated once

Most users will administer the mirror from the source, and many will type
the passphrase there; diffmonger does not make either deliberately hard.
Qualifying each rule wherever it is stated would make the design tiring to
read, so the rules are stated plainly, and §19 says once what is lost when
they are broken.
