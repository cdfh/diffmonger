# Interruption audit: `init-mirror`

The code: `InitMirror::execute()` in `src/CommandLineInterface.cpp`;
`createMirror()`, `beginCreation()` and `finishCreation()` in
`src/RepositoryStructure.cpp`. The design: design.md §8.7, §4.0, §4.4,
§4.9.

## 1. The points

19 points:

| k | Change | §4.9 |
|---|---|---|
| 1, 2 | `mkdir` the mirror; `fsync` its parent | 1 |
| 3–7 | `mkdir snapshots`, `user-data`, `keys`, `breadcrumb`; `fsync` the mirror | 2 |
| 8–11 | `open`, `write`, `fsync mirror-config`; `fsync` the mirror | 3 |
| 12–19 | `mkdir temporary-file`; `open`, `write`, `fsync` `diffmonger-version` in it; `fsync temporary-file`; `rename` it into place; `fsync` the mirror; `fsync temporary-file` | 8, a scratch write (§9.2) |

These are `init`'s (init.md), with `mirror-config` in place of the
identity and keys, which the first `receive` brings (receive.md).

## 2. A kill, a power loss, errors

`sweep-mirror.sh` section 1 kills `init-mirror` at each point and makes
each change fail with `EIO`, and checks what init.md §2 describes for
`init`: `verify` passes, or every command refuses the directory, which is
deleted and made again. The argument is init.md's: `diffmonger-version`
comes last, after every other entry is durable, so a kill or power loss
before the rename, point 17, leaves no repository, and after it a mirror
with no source yet (R13), no node and no breadcrumb (R12).

## 3. Findings

No invariant is broken by a kill, a power loss or an error at any point
of `init-mirror`.
