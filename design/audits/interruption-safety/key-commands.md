# Interruption audit: the key commands

The commands: `import-keyslot` and `retire-keyslot`, which change a
repository; `create-repository-key` and `create-keyslot`, which write a
copy of the new slot outside any repository when given `keyslot-copy=`; and
`create-retirement-token`, which writes only to its output. The code:
`src/KeyCommands.cpp` (`KeyslotCopy`, `emit()`, and each command), with
`writeKeyEntry()` and `scratchWrite()` in `src/RepositoryStructure.cpp`.
The design: cryptographic-design.md §3 and §4, design.md §9.2 (the
scratch write) and §4.4.

## 1. `import-keyslot` and `retire-keyslot`

Each is the four `fsync`s that every command that may write makes on opening
(design.md §4.4) and one scratch write (13 points, `sweep-keys.sh`
sections 2 and 3): empty `temporary-file/`; create, write and sync the
entry there; sync `temporary-file/`; rename it into `keys/` (for
`retire-keyslot`, onto the slot it retires); sync `keys/`, then
`temporary-file/`. Everything the
command checks (the slot's signature, the token's hash) is checked before
the scratch write.

The sweep kills each at every point and makes each change fail with
`EIO`: after each, `verify` passes, and the slot is there or not (live or
a tombstone), and the command run again completes it. Before the rename
the entry is as it was; after it, whole (R1's one replacement of a slot,
R14); a power loss before `keys/` is synced may undo the rename, the
state of a kill before it. `temporary-file/` may hold a part file, never
read. Both work on a mirror as on a source (design.md §4.8), under its
lock, so no `receive` meets a half-done one.

## 2. A slot's copy, written by `create-repository-key` and `create-keyslot`

`KeyslotCopy` (`sweep-keys.sh` section 1; `create-keyslot`'s is the same
class, not swept again): create `<copy>.partial-<UUID>` with mode 0600,
write it, sync it; then, by `keep()`, rename it to `<copy>` with
`RENAME_NOREPLACE`, and sync the directory. A kill leaves no file, the
`.partial` file, or the whole copy; a power loss before the directory is
synced may undo the rename, leaving the `.partial` file. The name holds
nothing or a whole slot, as cryptographic-design.md §3 asks. On an error
the code removes the `.partial` file; a kill leaves it, and the user
removes it.

`create-repository-key` hands the repository key over between the two halves (6
points, the key given to `init` by `cmd=`: the three of the `.partial`
file, the fork of `cmd`, the rename, the directory's sync). Its secret is
new, so a slot of it is good only once a repository has the key:

- **Killed, or `cmd` failing, at points 1–4,** or while `cmd` runs: no copy
  at the name. With a kill, the `.partial` file is left, and `cmd`, if
  started, may yet finish: the repository then has its slot and no copy
  is kept, which `dump-keyslot` writes.
- **At point 5,** `cmd` has exited 0: the key was handed over, and no
  copy is at the name. A failure of the rename says so, and that
  `dump-keyslot` writes it.
- **At point 6,** or by a power loss before it has returned: the copy is
  at its name, or, the rename undone, under its `.partial` name.

So a whole copy at the name is one whose repository key was handed over, which the
sweep checks after each point: the copy opens, and its secret is that of
the repository `init` made. With standard output in place of `cmd`, the
hand-over is the write of the key: the command cannot know whether
anything read it.

`create-keyslot` keeps its copy before it emits the slot. That order is
harmless: the slot holds the repository's own secret, so the copy opens the
repository whether or not the slot is ever imported, and can be imported if
what was emitted is lost.

## 3. The output

`emit()` writes the repository key, slot or token to standard output, or to `cmd`
through a pipe, and waits for `cmd`. Nothing is written to a repository,
so an interruption changes no repository: the receiving command (`init`,
`import-keyslot`, `retire-keyslot`) reads its whole input and checks it
before changing anything, so a stream cut short changes nothing there
(cryptographic-justifications.md, “Streams to the source”). Whether a
file the user redirected the output to survives a power loss is the
user's: the output is a stream, not a file diffmonger writes.

## 4. Findings

None. No invariant of any repository is broken by a kill, a power loss or
an error at any point of the key commands.
