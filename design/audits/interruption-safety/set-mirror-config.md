# Interruption audit: `set-mirror-config`

The code: `SetMirrorConfig::execute()` in `src/CommandLineInterface.cpp`;
`writeMirrorConfig()` and `scratchWrite()` in
`src/RepositoryStructure.cpp`. The design: design.md §8.11, §9.2 (the
scratch write), §4.4.

## 1. The points

13 points, the `fsync`s on opening and one scratch write:

| k | Change |
|---|---|
| 1–4 | `fsync snapshots`, `breadcrumb`, `keys`, the mirror (§4.4) |
| 5, 6 | `remove temporary-file`; `mkdir temporary-file` |
| 7–10 | `open`, `write`, `fsync temporary-file/mirror-config`; `fsync temporary-file` |
| 11 | `rename temporary-file/mirror-config → mirror-config` |
| 12, 13 | `fsync` the mirror; `fsync temporary-file` |

The arguments are checked, and the lock taken, before point 1.

## 2. A kill, a power loss, errors

`sweep-mirror.sh` section 4 kills the command at each point and makes
each change fail with `EIO`: after each, `verify` passes and
`show-mirror-config` shows the old rate or the new one; set again, it
shows the new one.

Before the rename `mirror-config` is the old file, whole; after it, the
new one. A power loss before point 12 has returned may undo the rename,
leaving the old file, as a kill before point 11 would. `temporary-file/`
may hold a part file, never read, removed by the next scratch write.
`mirror-config` is read only by `receive` (its rate), under the lock, so
nothing sees the file change during a run.

## 3. Findings

No invariant is broken by a kill, a power loss or an error at any point
of `set-mirror-config`.
