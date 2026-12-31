# Interruption audit: the commands that change no repository

The commands: `list-nodes`, `dump-backend-versions`, `show-init`,
`show-mirror-config`, `verify`, `verify-keyslot`, `list-keyslots`,
`dump-keyslot` and the `util/` commands, which only read; and `send`, `restore` and `export-repository`, which read
their repository and act elsewhere (restore.md, export-repository.md, and
for `send`, below). Each opens its repository for reading (`Access::reading`
in `src/CommandLineInterface.cpp`, so it accepts `nolock=true`, design.md
§4.1), takes the lock unless told not to, and writes nothing to it: the `fsync`s
with which a command that may write begins (design.md §4.4) are not made,
but for two of them by `send` (below).

## 1. What they change

A counting run of `list-nodes`, `dump-backend-versions`, `show-init`,
`verify`, `list-keyslots`, `verify-keyslot`, `dump-keyslot`, `restore`,
`export-repository` and `send`,
with `test/interrupt.c` preloaded and an encrypted source and its slot's copy
under the directory watched, made no change there: no file created,
written, renamed or removed. Only `send` synced anything: `snapshots/` and
the repository, before it started its command. `show-mirror-config` is
`show-init`'s code on another file, read the same way. Each child is
counted: `show-init` and `show-mirror-config` run `bash` to quote what
they print (`{concept:requires-bash}`); `send` runs its `cmd`; `restore`
and `export-repository` run theirs (`zfs`, and the import command). None
of these children is given the lock (§4.1) or writes to the repository.
(`util/` commands open no repository at all.)

So a kill, a power loss or an error at any instant of one of them leaves
the repository exactly as it was: every invariant holds because nothing
changed. What each writes to standard output (`dump-keyslot`'s slot, say)
is a stream the user directs.

## 2. `send`

`send` first syncs `snapshots/` and the repository (`syncNodes()`, §4.4,
§8.9 step 1), which changes nothing that any command sees and makes durable
the renames that an earlier run, killed before its own `fsync`, left: a
node's commit, or a node's move to `pending-deletion/`. Only then does it
list the nodes. So a power loss at any later instant leaves the sender every
node that it has sent (acceptance-scenarios.md 41): none was committed after
the sync, since the lock is held. If a sync fails, nothing has been sent.
(With `nolock=true` the user asserts that nothing else changes the repository
meanwhile, and the same holds.)

`send` reads its repository's identity, key entries and the nodes above
the mirror's greatest, and streams them; it holds its repository's lock
for the whole session, so no `snapshot` changes the source meanwhile
(§4.1). Killed, it leaves its repository untouched, and the mirror's
`receive` sees a cut-off stream (receive.md §4.1). A node deleted between
the mirror's report and its sending cannot happen: the lock excludes
`snapshot`. A `blob` that ends before the length `send` took from it
fails the session (design.md §9.6), which only outside interference can
cause.

## 3. Findings

None: no reading command makes any change to a repository, at any point.
