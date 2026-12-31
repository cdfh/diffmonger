# diffmonger: command-line justifications

Why the command line is the way it is: one build per driver, the parser's
`help`, where `R` and `nolock` belong, and the pages.
[design.md](../design.md) §4.14 states the rules; this file gives the
arguments for them, and design.md points here, by heading, wherever a rule
has one. Section references (§n) are to design.md.

Like design-rationale.md, this file carries no history, and is kept current
with the rules it argues for.

### Why one build per driver

(design.md §4.14, `{concept:driver-per-build}`.) With the driver read at
run time from a repository's `initargs`, a driver's parameters would exist
only once a repository was open: they could be neither documented nor
checked without one, and adding them to a command at parse time is
machinery of its own. Fixed when diffmonger is compiled, every command's
parameters are known before anything runs: declared, checked and
documented like any other, and a clash of names shows at every start.

**Every command belongs to its build.** Commands that never run a backend
(`send`, `receive`, `list-nodes`, the key commands) could work on every
repository whatever the build, but then the user would have to remember
which commands are generic and which are not. The one case that needs two
drivers at once, an export from one into another, does not need generic
commands: its two ends are two processes, which can be two builds.

**One executable per driver, from one build of the source.** A developer
debugging one driver can build that one alone; nobody has to choose a
driver to get a working build.

**The program's name is the build's, not `argv[0]`.** `argv[0]` is
whatever path ran the program (`./build/diffmonger-zfs`, a symlink); the
build's name says which build a message or a page belongs to, and which
build to run instead (§4.0's refusal names it).

### Why help is a subcommand the parser provides

(design.md §4.14.) Help is wanted most when a command line is half
written, so it must not depend on the rest of it being right: it opens no
repository, takes no lock, and is not refused for a missing required
parameter (`init-mirror help`).

**A subcommand, not a parameter.** `diffmonger-zfs snapshot help` reads as
asking about `snapshot`, with one form everywhere, the top level included;
as a parameter it would need a second form, a subcommand, for the top level.
It is a word reserved on every command, which no command needs
for anything else.

**The parser's, not the commands'.** Whether to set, check and run
anything depends on whether help was asked for, so it must be known before
the parser's second pass begins. Within that pass it would come too late:
the parser checks each command's parameters as it sets them, and acts on
the commands before the last, before it reaches the last one's words. So
the parser, which reads the whole command line in its first pass, decides,
and the commands hold no flag and no code for it. Reading the passes from
outside the parser instead would make the command line depend on the
parser's state between them.

**The page is the command's.** A generated page keeps names, value forms,
defaults and requirements aligned with what is parsed; a page built by
hand gives freedom of grouping, order and prose. Each command chooses: the
default is generated, and the top level builds its own, naming its
commands by their types and taking their names and summaries from them,
and checking that it names each exactly once, so the two cannot drift
apart.

**A model, not text.** Laying out a list in columns needs the whole list
(the column is set by the widest term, in plain text as in groff's `.TP`
or a table), so no command can format its own row of the top-level list,
and a page that a command wrote as text would have to be rewritten for
every output format. A command therefore gives a model of its page; its
rows are data (a name, a summary) in groups that the renderer sees whole,
so that one column serves every group. Groups belong to the page, not to
the parser: they mean nothing to parsing, and how the top level groups its
commands is an editorial choice, written where its page is built.

**Only at the end.** Help documents the command before it; after it,
nothing has a meaning, so anything there is refused, pointing to the page
probably meant, rather than guessed.

**Stored arguments refuse it.** `initargs` and `mirror-config` are not
for the user to edit, so `help` in them is corruption, and fails like any
other: the root that parses them refuses help (the default), and only the
command line's top level shows pages. Failing matters: a parse that showed
a page instead would return without setting anything, and the defaults
would be read as the stored values. No flag on the parser is needed for
it.

### Why `R` and `nolock` are the commands'

(design.md §4.14.) On the top level they would be accepted where they mean
nothing (`util/prune R=/x` would ignore `R`); on each command that uses them,
the parser refuses them everywhere else, and each command's page shows
them where they apply. With a page per command, declaring them on each
costs nothing.

**Not stored, and dropped by the parser.** They describe the run, not the
repository. What `init` stores is what was typed, less them, so that
`show-init` prints the command as it was given; no canonical form is made
and turned back. Which elements of the command line are `R`'s is the
grammar's to say, so the parser drops them, reading the command line as it
does to parse it, and given the parameters by their path; matching the
text of elements (`R=`, `R:`) would be a second, partial parser.

**`init`'s `R` has no default.** `init` and `init-mirror` create the
directory, which must not exist, so the current directory, which always
does, can never be the repository; required, the parser says so before
anything runs, and the page shows it.

**The `nolock=true` refusal is the parameter's.** A command that may write
has a `nolock` whose only value is `even-when-writing`, so the refusal is
checked where the value is read, and nothing outside the parameter needs to
know which commands write.

### Why pages are written in roff

(design.md §4.14, `{concept:roff-pages}`.) Filling, wrapping, hanging
indents, columns and tables are what roff does, and a renderer of
diffmonger's own would do them worse and need keeping; groff is part of
nearly every system that has manual pages. Written for roff, the
documentation can also format references to commands and parameters.

**Rendered when built.** Help is wanted most on the machine where things
went wrong, perhaps a rescue system or a minimal container, which often
has no groff. Rendered at run time, help would need groff installed, or a
fallback for when it is not, which would be the second renderer that roff
was chosen to avoid, on a path almost never taken. A generator is needed
anyway to install man pages, so rendering its output to text and
compiling it in costs little, and help then needs nothing installed and
prints the same text wherever `man` does not show the page. The text is rendered with the ASCII device so that
a command copied from a page is the command: some builds of groff print a
plain `-` as a typographic hyphen on a UTF-8 terminal. Hyphenation is
off for the same reason: a parameter's name broken across two lines is
not the name. A warning from groff fails the build, since it means a page
that does not say what was written.

**Through man at a terminal.** Text rendered when building has its line
length fixed then, and no bold. At a terminal a reader expects what `man`
gives: the page laid out to the terminal's width, emphasis shown, the pager
they chose; and `man` does all of that, as it does for git, whose help runs
`man`. diffmonger gives it the roff, which the binary writes itself, rather
than naming an installed page, so that the page shown is always this
build's and nothing need be installed. This is not the run-time rendering
rejected above: where `man` cannot show the page, the reader gets the text
compiled in, which is groff's output from the build, not a second renderer.
That text is written plainly, without a pager: a system without a working
`man` (a rescue system, BusyBox, whose `man` has no `-l`) is rare, and its
reader can pipe the page into a pager. `man` reads the page from
`/dev/stdin` because man-db and mandoc both accept that file name, while
mandoc refuses `-`. A `man` that
fails is passed over without a word of diffmonger's: the reader asked for
the page, and the text compiled in is the page. Off a terminal (a pipe, a
file, a test) the text is written unchanged, so that scripts and tests read
exactly what was rendered.

**Markup and data kept apart.** Text written for roff and text taken from
data are both strings, and data put into roff unescaped is misread (a
leading `.`, a backslash, a `-` that a name needs). So markup has a type
of its own, made only from a literal or by escaping data, and nothing
else becomes markup.

**References from declarations.** A command named in prose by a string
outlives a renaming; named by its type, whose name is declared once, the
reference cannot go stale, and one that names nothing does not compile.

**man(7), in the subset mandoc renders.** mdoc(7) is more semantic, man(7)
simpler and better known; keeping to the macros both groff and mandoc
render, and defining none, lets the installed pages be read on systems
that ship mandoc instead of groff.
