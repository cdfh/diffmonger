# Design justifications

Why the design is the way it is. [design.md](../design.md) and
[cryptographic-design.md](../cryptographic-design.md) state the rules; the
files here give the arguments for them, under headings that the rules point
to, as "design-rationale.md, “Heading”". They carry no history: when a rule
changes, its justification changes with it.

- [design-rationale.md](design-rationale.md): the rules of design.md, by
  topic: file formats, locking, discovery and quarantine, pruning,
  `snapshot`, `restore`, `discard`, mirroring, and export and import.
- [command-line-justifications.md](command-line-justifications.md): the
  command line (design.md §4.14): one build per driver, `help`, `R` and
  `nolock`, and the pages.
- [cryptographic-justifications.md](cryptographic-justifications.md):
  cryptographic-design.md.
