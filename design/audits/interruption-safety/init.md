# Interruption audit: `init`

The code: `Init::execute()` in `src/CommandLineInterface.cpp`;
`createRepository()`, `beginCreation()` and `finishCreation()` in
`src/RepositoryStructure.cpp`; `createFileDurably()` and `fsyncDirectory()`
in `src/sysutil-extra.cpp`. The design: design.md §8.6, §4.0, §4.4, §4.9;
cryptographic-design.md §5.1.

## 1. The points

An encrypted repository (31 points; 23 unencrypted, without the two
entries in `keys/`). The repository key is read from standard input before
anything is created.

| k | Change | §4.9 |
|---|---|---|
| 1 | `mkdir` the repository | 1 |
| 2 | `fsync` its parent | 1, durable |
| 3–6 | `mkdir snapshots`, `user-data`, `keys`, `breadcrumb` | 2 |
| 7 | `fsync` the repository | 2, durable |
| 8–11 | `open`, `write`, `fsync repository-uuid`; `fsync` the repository | 4 |
| 12–15 | the same, `keys/public` (`fsync keys`) | 5 |
| 16–19 | the same, `initargs` | 6 |
| 20–23 | the same, the first key slot `keys/<fingerprint>` | 7 |
| 24–31 | `mkdir temporary-file`; `open`, `write`, `fsync` `diffmonger-version` in it; `fsync temporary-file`; `rename` it into place; `fsync` the repository; `fsync temporary-file` | 8, a scratch write (§9.2) |

Every entry but the last is written directly; `diffmonger-version` is renamed
into place (§4.9, "How an entry is made visible"). Each is durable before the
next is begun.

## 2. A kill, a power loss, errors

`sweep-snapshot.sh` kills `init` at each point and makes each change fail
with `EIO`. After each point either `verify` passes, with only `fsync`s of
directories (points 30 and 31) left, or every command refuses the
directory as no repository (`list-nodes` is checked); then the directory
is deleted and `init` succeeds.

Before the rename, point 29, `diffmonger-version` is absent, so after a
kill or a power loss the directory holds no version (§4.0) and every
command refuses it, changing nothing; `init` refuses it too, since it exists.
Recovery is the one design.md §8.6 gives: delete the directory and run
`init` again. A power loss cannot keep `diffmonger-version` and lose an
entry before it, since each was durable before it was begun (§4.4). Killed
at point 30, `init` leaves a whole repository whose `diffmonger-version`,
its content durable, a power loss can still take away; the first command that
may change the repository makes its rename durable before anything else (§4.4),
so nothing is ever added to a repository that then stops being one. Once
point 30 has returned, the repository is whole, with R0, R13 and R14
holding, and no breadcrumb and no node (R12).

`init` takes no lock and runs no child; two `init`s on one path are kept
apart by the `mkdir` (§8.6). Nothing is read after the repository key, so no read
can fail partway.

## 3. Findings

No invariant is broken by a kill, a power loss or an error at any point
of `init`.
