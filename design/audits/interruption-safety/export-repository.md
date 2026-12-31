# Interruption audit: `export-repository`

The code: `export_repository()` in `src/Controller.cpp`, and
`src/ExportProtocol.cpp`. The design: design.md §8.5, §8 ("Reading
commands stand alone").

`export-repository` changes nothing in the repository it reads: it takes
its lock (or none, with `nolock=true`), reads the breadcrumb and the `id`s
of the nodes it replays, and streams their `blob`s, decrypted if need be,
to its command, one node at a time. It creates no file there and runs no
backend command; the code holds the repository only as a
`RepositoryStructure const &`, whose writing methods it cannot call. So no
kill, power loss or error of its own can leave that
repository in any state but the one it found; the sweep checks this
indirectly, since the source it exports from is never put back between
points and every point's export starts from it.

Every change an export makes is to the new repository, made by the
`snapshot-import`s it runs; they are audited in snapshot-import.md, which
also covers an export killed mid-stream (the import fails, leaving
`incomplete-repository`).

## Findings

No invariant of the repository read is touched, at any point.
