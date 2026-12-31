# diffmonger: cryptographic justifications

Why the cryptographic design is the way it is.
[cryptographic-design.md](../cryptographic-design.md) states the rules;
this file gives the arguments for them, and cryptographic-design.md points
here, by heading, wherever a rule has one. Section references written §n
are to cryptographic-design.md; those to design.md are written design.md §n.

Like design-rationale.md, this file carries no history, and is kept current
with the rules it argues for.

## Keys

### Why one repository secret

If each node's session key were sealed to the key of every slot that
existed when the node was made, a node could be opened only by those slots.
Node 0 is on every Fenwick path and is never pruned, so every restore, for
the repository's whole life, would need a passphrase as old as node 0, and
adding a passphrase would never let the user forget an old one. Sealing old
nodes again to each new slot cannot fix that: nodes are written once (R1),
an ingested node is never touched again (design.md §9.2), and recovery after an
attack is from a mirror (design.md §17.2), where seals made later on the source never
arrive. Letting a sender rewrite ingested nodes would hand a compromised
source the power to spoil every honest one.

With one secret, wrapped by each slot, every slot opens every node, past and
future, on every copy, and nothing ingested changes. Adding a passphrase
means opening the secret with an existing one, which is why it is done on a
trusted machine (§3). The cost is that retiring a slot cannot stop a
passphrase that once opened the secret: whoever knew it could have kept the
secret. Retiring protects copies against those who obtain them later
(“Retiring a slot”); retiring a passphrase completely is an export to a new
repository, with a new secret, which is also what a compromised passphrase
calls for.

The secret is a seed for derivation, not a key used directly: from 32 bytes
come the sealing key pair, the signing key pair and the retirement key, so a
sheet need carry only those 32 bytes.

### The sheet

The sheet is the part of a key slot that opens the repository, and holds
nothing else: the name, the comment, the date and the signature are the
envelope's. The public keys are in neither: the repository holds them in
`keys/public`, which is never removed. It is kept small because the slot it
is in travels, by QR code perhaps, and is kept (“A copy is a whole slot”).

**The zero nonce.** A nonce must never repeat under one key. The key is
what Argon2id derives from the passphrase and a salt, so it repeats only if
one passphrase and one salt are used twice. The function that encrypts a
secret draws its salt itself and takes none as input, so that cannot
happen, and a stored random nonce would add 24 bytes for nothing more.

**The tag.** Authentication makes a wrong passphrase fail at once wherever a
slot is used, so a mistyped passphrase given to `create-keyslot` can never
yield a slot that looks good and opens nothing. A shorter check value of
our own would save a few bytes; at 4 bytes, enough users would one day file
a useless slot believing it good, and at 8 the saving would not repay a
construction of our own. Comparing the derived public keys with
`keys/public` costs microseconds next to Argon2id, and catches what the tag
cannot: a slot of another repository, whose sheet decrypts perfectly.

### Fingerprints

Only a holder of the secret can make a valid slot, so the fingerprint need
only avoid accidental clashes among the slots made for one repository,
imported or not. A clash is refused by `import-keyslot`, but two slots
imported independently, one on the source and one on a mirror, can clash
unseen until `receive` refuses the source's, every session, until one is
retired. At 45 bits that is about one in 7 billion for a hundred slots:
with everyone using diffmonger, perhaps no one on earth ever meets it. 45
bits is 9 characters of base32 exactly, short enough to read off
`list-keyslots`.

A fingerprint names a slot and nothing secret is computed from it. The
retirement token is computed from the sheet's full hash (“Retiring a
slot”), so a clash of fingerprints can never make one slot's token retire
another.

### The Argon2id limits

Memory is the strong lever: an attacker's cost for each guess grows about
as passes × memory², the user's wait as passes × memory, so a doubling of
memory costs the attacker four times as much and the user twice, and a
doubling of passes costs each twice as much. Passes matter most on the
machine with least memory that will ever open the slot, since a slot must
open wherever a restore may happen. There 255 passes at memory M cost the
attacker about what 4 passes at 8M do, and already make the user wait
minutes on a small machine; more would mean restores taking hours for a
gain that is only linear. So one byte of passes, counted linearly, which
keeps the small values that are commonly chosen (2, 3, 4) apart. Should
that prove short, the kind byte lets a later format widen the field
without affecting existing sheets.

The memory byte is a small floating-point number with three bits of
mantissa, so its steps are evenly spaced within each doubling, and the
largest gap between neighbouring values, which is the most memory a user
can lose by aiming between two, is an eighth. Counting in KiB from 8 KiB
makes the smallest value libsodium's minimum and every value exact, and
the amounts people choose (1.5, 3, 20, 24 GiB) representable. It stops
short of libsodium's maximum, 2³² − 1 KiB, at 3.75 TiB: reaching it would
need a scale with thirds or fifteenths, a rounding rule, and a special top
value, and would lose the round amounts, for 7% at a size not wanted for a
long time.

A `memlimit=` that cannot be represented is refused, not rounded. Memory is
the limit that can make a slot unopenable: rounding up could produce a
slot that fails on the very machine the user sized it for, and rounding
down would weaken it unannounced. The nearest values are suggested instead.

### Names

Names are labels for the user, and `import-keyslot` refuses one that a live
slot already has, so that two slots cannot be confused. Only `dump-keyslot`
acts on one (“A slot given by its name”). One case of letters
makes that refusal mean what it says: "smartcard" and "Smartcard" cannot
both exist. Lower case also matches the fingerprints.

### Comments

A comment is a label, and only printable ASCII is accepted when a slot is
made, so that diffmonger takes on nothing of Unicode (validation,
normalisation, what a terminal shows) for it. What a slot may hold is
wider, any byte but an ASCII control character, and every comment is shown
escaped, so that accepting UTF-8 when slots are made can come later without
a change of format: slots made by such a later version are read by this
one, and shown escaped. Control characters are refused in any slot, so no
comment can carry a newline or a NUL into a listing.

### Dates

A slot records the day it was made, so that the user can work out which
passphrase, key file or smartcard it takes. It is set by the command that
makes the slot and is signed with the name and comment, so it is as
trustworthy as they are and every field of a slot is protected: by the
sheet's tag or by the signature. The day the source imported the slot
would be less useful to remember by, unsigned, and set by the machine
least trusted. A trusted machine kept offline may have a wrong clock, hence
`date=`. Four bytes of days suffice for a label; the time of day would only
add bytes to carry. A tombstone records no date: it identifies the slot it
retires, and when that happened is of no use to the user.

### A copy is a whole slot

What a user keeps outside the repository, and gives to every command that
takes a passphrase, is a whole key slot: the same file as the one in
`keys/`. The alternative is to keep the sheet alone, 67 bytes, which is all
that a restore needs. The slot is the better file to keep:

- **There is one thing to explain.** A key slot unlocks the repository with
  one passphrase; keep a copy of it outside the repository. With two kinds
  of file, each differing from the other only in what it leaves out, a
  reader has to learn which of them each command writes and takes.
- **It says what it is.** The slot's name, comment and date are in it, so a
  file found years later says which passphrase or smartcard it takes.
- **It can be imported.** If the slot that `create-keyslot` emits is lost on
  its way to the source, the copy kept replaces it, with no passphrase asked
  and no second slot made.
- **The slot has to travel anyway.** `import-keyslot` needs the name and the
  signature, so what goes from the trusted machine to the source is the
  whole slot, whatever is kept.

**What it costs is size.** With its checksum, a slot whose name has ten
characters and which has no comment is 179 bytes, and the largest slot 488,
where a sheet would be 83. As a file they are all alike, and as a QR code
nearly so: in base64, which a scanner passes on unchanged, they take 240, 652
and 112 characters, codes of 57, 89 and 41 squares a side at the lowest level
of error correction. Only typing one by hand would tell, and nobody is
expected to. The size depends on Ed25519's short signature (“Why slot
signatures are Ed25519 alone”).

**What it shows** to whoever finds it, beside the sheet, is the slot's name,
comment and date, which every copy of the repository shows already. What the
signature lets its finder do is below.

### What a copy lets its holder do

**With the passphrase,** a copy opens every copy of the repository, past and
future, and whether the slot is live, retired or never imported makes no
difference (§5.3). **Without it,** the holder can guess at the passphrase, at
the price that Argon2id sets, as can whoever holds a copy of the repository.
So much is true of the sheet alone.

**The holder can also import it,** which a sheet alone would not allow. The
signature is all the authority that `import-keyslot` and `receive` ask for,
and it is in the slot. A tombstone refuses the slot for ever, but only where
there is one, and a repository has one only if it held the slot when it was
retired: `receive` ignores a tombstone for a slot that the mirror does not
have, since without the slot's commitment nothing shows that the token is
that slot's, and storing it unchecked would let a sender without the secret
bar any slot from the mirror before it arrives. So a holder of the copy who
can write to a source, or run a mirror's `import-keyslot`, can make live:

- a slot that was never imported; and
- a retired slot, in a mirror that never held it, as one created after the
  slot was retired did not.

It gains the holder nothing: they hold the slot already, and without its
passphrase it opens nothing, retires nothing and changes no node. It costs
the user two things. Copies made of that mirror from then on hold a slot
whose passphrase may have been retired for being weak, for anyone else who
obtains one of them. And each valid slot costs a restore that tries the live
slots one key derivation more, with limits the user once chose. It is undone
as it would be for any slot: `send` from an honest source carries the
tombstone, which the mirror, now holding the slot, can check and applies;
and where the source is not to be trusted, the slot's token retires it on
the mirror itself. A copy of the repository made before the slot was retired
holds the same slot, so the retired slot was within reach of whoever has such
a copy, whatever the user keeps.

Nothing in diffmonger prevents it. What the user must know is that retiring
a slot retires it in repositories alone: its copies are to be destroyed with
it.

### `dump-keyslot`

The copy of a slot is normally kept when the slot is made (`keyslot-copy=`),
on the trusted machine, and any one slot's copy is enough there: every slot
holds the same secret. `dump-keyslot` is for when that copy is missing: the
trusted machine was lost, or another is to have one, or the passphrase of the
copy kept is forgotten and another slot's is known, and `create-keyslot` and
`create-retirement-token` need a slot's file as `from=`.

It writes the slot's file in `keys/`, byte for byte. What it adds to copying
that file is that it finds the slot by its name, and refuses one whose
signature does not verify. Its name may share a word with `import-keyslot`:
what the one writes, the other reads.

### A slot given by its name

`dump-keyslot` takes a slot's name in place of its fingerprint, for the user
who knows a slot as "passphrase" and not as nine characters. It changes
nothing and reveals nothing: whoever can run it can read every file of
`keys/`.

**A name is signed.** It is in the envelope, under the slot's signature, so
nobody without the secret can give a slot a name of their choosing, and
`dump-keyslot` refuses a slot whose signature does not verify whichever way
it was named. What a name gives is therefore always a slot of the
repository's own secret, made by a holder of it under that name.

**A name is not unique, a fingerprint is.** `import-keyslot` refuses the
name of a live slot, but `receive` does not compare names, so a mirror
holds two valid slots of one name when its source and it each imported one,
or between a slot's arrival and the retirement of the one whose name it
took. A name can also be used again once its slot is retired. So where a
fingerprint names one slot for ever, a name names whichever valid slot
carries it. Whoever can write to `keys/` on a compromised source, and kept
a valid slot of that name (a retired one, or one never imported), can put
it in place of the live one: `name=` then writes that slot, whose
signature is good, where the live slot's fingerprint would name nothing.
The slot is the repository's and is under a passphrase the user once
chose, so nothing is disclosed that the attacker did not hold already; the
cost is a kept slot that the passphrase expected may not open. A mirror
that holds the retired slot's tombstone cannot be given the slot back
(“Retiring a slot”). A fingerprint read from `list-keyslots` on the same
repository is no better than the name. The advice is the same for both: a
slot to be relied on is dumped from a mirror, and checked with
`verify-keyslot`, the mirror as `R=` and the copy as `keyslot-file=`
(“The copy for keeping”).

**Every live slot of the name counts, valid or not.** Passing over slots
whose signature does not verify would let `name=` succeed beside a planted
slot of the same name. Refusing is the simpler rule, and the safer: the
command gives a slot only where nothing in `keys/` disputes which slot
the name means, and what a planted slot gains is a refusal, which
`fingerprint=` gets past. A slot that alone has the name and does not
verify is refused like any such slot.

**Only `dump-keyslot`.** `retire-keyslot` is given its slot by the token, and
`fingerprint=` there is a cross-check. `verify-keyslot` tries every live
slot when none is named.

### The copy for keeping

A copy of a slot kept outside the repository is needed to restore only when
no live slot is left: after `retire-keyslot last=true`, or after someone
holding a passphrase has retired every slot. While the slot is live,
`dump-keyslot` can make one at any time, best from a mirror, which checked
the slot's signature on receipt; `verify-keyslot` with the mirror then
confirms it opens and is that repository's. So `keyslot-copy=` is optional:
it gives a copy that never passed through the source, made where a paper
copy would be printed, for those who want one, and everyone else writes no
file.

**When the copy takes its name.** A copy is kept to be relied on years
later, so one found whole at its name must be good. `create-repository-key`
makes a new secret, which no repository has until `init` has read the repository
key: were its copy named before the key was handed over, a run killed between
the two, or whose `cmd` failed, would leave a whole slot, opening under the
user's passphrase, that restores nothing. Running the command again is
refused while the name exists, so the user would look at the file, and
nothing would say that it is useless. Named after the hand-over, such a run
leaves at most the `.partial` file, which is never taken for a slot. With
`cmd`, the hand-over is the command's success, which for `init` is the
repository made; with standard output the command knows only that the key
was written, not that anything read it. The cost is the other order of
failure: the key handed over and the copy not kept, by a kill or a failed
rename. That loses nothing, since the slot is in what was handed over, and
`dump-keyslot` writes it from the repository. `create-keyslot` has no such
case: its slot holds a secret that a repository already has.

### Streams to the source

What a trusted-machine command makes for the source (a repository key, a
slot, a token) goes out on a stream, not to a named file, because its natural
destination is a command on the source: `create-repository-key … | ssh
source diffmonger … init` needs no file to name, carry and delete. A
stream also keeps the one output per command; the copy, which stays on
the trusted side, is the only named file, and an optional one. A file remains possible by
redirection. `cmd=` exists because a shell starts both ends of a pipe at
once: an ssh prompt for a password or a host key would compete with the
passphrase prompt for the terminal. With `cmd=`, the command is started
only once the passphrase has been read and everything computed, and its
failure is reported. It is the same parameter, with the same meaning, as
`send`'s. Nothing secret travels: a repository key travels as public keys and a slot
protected by its passphrase, and the slot is in the
repository anyway. The receiving commands read the whole input and check it
before changing anything, so a stream cut short changes nothing.

### Why slots are signed

A planted slot with absurd Argon2id limits would hold a restore for hours,
since each slot tried costs one derivation with its own limits. Bounding
the limits would take a choice from the user that belongs to them. A
signature by the repository's signing key, which only a holder of the
secret has, lets `receive` refuse a planted slot, so planted slots never
reach a mirror, and lets `restore` skip one on a copy of a compromised
source before any derivation. The signer is the repository's key, not
another slot, so retiring any slot takes nothing from what vouches for the
others, and a mirror's trust in its slots rests on `keys/public`, taken in
its first session (design.md §8.7).

### Against a holder of the secret, nothing is attempted

The signature and the retirement token keep out whoever lacks the secret.
Without it, no slot and no tombstone can reach a mirror: `receive` refuses
a slot whose signature does not verify, and stores a tombstone only in
place of a slot it holds, once the token hashes to that slot's
commitment. So a flood of planted entries can exist only on the source,
which is not defended at all: malware there can simply delete the
repository (design.md §12). A source flooded with tombstones would
overflow the identity message's bound (design.md §9.6), so its sends
fail: a denial, which a compromised source can cause anyway by not
sending.

Whoever has the secret, which on the source means a passphrase typed there
against design.md §12, makes slots and tokens exactly as the user does, and
nothing can tell them apart. It need not flood anything: it can add a slot
of its own and retire every other one, on every mirror. It can also flood
mirrors with valid slots, which only fills their disks, as a flood of
nodes would; or sign a slot whose Argon2id memory limit no machine has,
which stops a `restore` that tries it. No bound on the number of slots or
on their limits would help, since the attacker can retire the slots the
user relies on anyway, and each bound would add a mechanism and take a
choice from the user. The defence is outside the repository: a copy of a slot kept
offline, which `keyslot-file=` opens directly without trying any slot,
and an export to a new repository with a new secret (design.md §17.2,
§19).

### Why slot signatures are Ed25519 alone

A quantum computer forges an Ed25519 signature, but only once the machine
exists: a signature is checked when a slot is read, so nothing is gained by
harvesting, and a copy that is only held has nothing a forgery could do to
it. The forger must also put the slot where it will be read: write into a
repository that is later restored from, or send to a mirror as its source.
A forger lacks the secret, so a forged slot cannot carry it (the derived
public keys are compared with `keys/public`, §5.3) and opens nothing, and
no slot is retired (a token needs the retirement key, which a private key
that Shor recovers does not give: “What a quantum computer does not
threaten”). What a forgery brings back is what signing prevents, the
planted slot (“Why slots are signed”): `receive` would accept one into a
mirror, `restore` would try it, and one whose Argon2id limits no machine
has delays or stops a restore from the live slots. A slot given as
`keyslot-file=` is tried alone, so such a restore is not affected, whether
the file is a copy kept outside the repository, the defence that the design
already names against a holder of the secret (“Against a holder of the
secret, nothing is attempted”), or the user's own slot in `keys/`.

**A post-quantum signature beside Ed25519** would keep forged slots out.
libsodium has two, from release 1.0.23: ML-DSA-44, with a signature of 2420
bytes and a public key of 1312, and SLH-DSA-SHA2-128s, with 7856 and 32. It
is not worth what it costs, which is the size of a slot: about 180 bytes
would become 2,600 or 8,000. A QR code holds at most 2953 bytes, so in
base64 neither fits in one, and a slot could no longer be shown on the
screen of a trusted machine that has no network and photographed from it,
nor its copy be kept on paper (“A copy is a whole slot”). ML-DSA's public key
would also go into `keys/public`, and so into the repository key that `init` reads and
the identity message of every `send`. All that would be bought with it is a
restore that need not be told which slot to open.

Changing the signature later means a new signing public key,
and `keys/public` never changes: for an existing repository, an export to
a new one (design.md §8.5). That can wait for such a machine to be near,
because a signature cannot be harvested.

### What the signature covers

The signed message is the envelope's bytes as stored, not its fields
joined: joined, a name `ab` with comment `c` and a name `a` with comment
`bc` would give the same message, so one signature would vouch for both.
Signing the stored encoding signs each field's delimitation with it,
whatever that encoding is. The tag in front keeps the signing key's
signatures on slots apart from any other use of it; the sheet's full hash,
rather than its 45-bit fingerprint, binds the envelope to exactly one
sheet.

### Retiring a slot

A user retires a passphrase found too weak, or a lost smartcard's slot.
Without diffmonger's help that means deleting the slot on every mirror by
hand, and in practice users would log in to the mirror host from the source
to do it, which gives a compromised source the mirror host (design.md §19). A
tombstone made once on the source reaches every mirror through the ordinary
`send` and `receive`.

A sender must not be able to retire slots at will: with that power a
compromised source could retire every slot on every mirror. So retiring
needs the slot's retirement token, which only a holder of the secret can
compute. That is the same authority as a signature, but the token is 16
bytes to carry back from the trusted machine instead of 64, and checking it
is one hash. It is committed in the slot's signed envelope, so it needs no
key of its own. It is bound to the sheet's full hash, not the name, so
names can be reused (a replacement "smartcard"), and retiring the slot that
a trusted machine holds a copy of needs nothing but that copy and its
passphrase.

It is bound to the full hash, not the fingerprint, because retiring the
wrong slot is a loss: the slot retired may be the only one whose
passphrase someone still remembers. Two sheets with one fingerprint would
share a fingerprint-bound token, so a token made from one would retire the
other. The cost falls on retiring a slot that cannot be opened (a lost
smartcard's): its file must be brought to the trusted machine, not its 9
characters typed. That is rare, and the token goes back by a channel of
the same kind (`cmd=` or a file carried).

Someone who has a passphrase can still retire every slot, after adding one
of their own. The mirrors' nodes survive, and a copy of a slot kept outside every
repository still opens them: that is why `restore` accepts one (§5.3), and
why keeping one offline is the defence design.md §19 points to.

**One rename.** The tombstone replaces the slot's file under the same name,
so a slot is live or retired, never neither or both, whatever is
interrupted. It is kept for ever, so a sender still offering the slot (or
one that kept a copy) cannot put it back, and the fingerprint is never
reused. A tombstone for a slot a repository lacks cannot be checked, since
the commitment is in the slot, so it is ignored rather than stored
unchecked. An honest sender never offers a retired slot, so only a
compromised one can bring such a slot to a mirror that never held it (“What
a copy lets its holder do”).

### Why no command both needs a passphrase and changes a repository

The passphrase must never be typed on the source (design.md §12). If a command that
changes the source asked for one, diffmonger would require the user to
break the rule. So the commands split: those that need a passphrase run on
a trusted machine and make files; those that change a repository take
those files and need none. The rule is then visible in the command set. A
careless user can still run the first kind on the source; nothing is lost
by not inviting it.

### Why `init` takes the public keys

A repository with encryption and no public keys could not take a snapshot,
and nothing would say so until it tried. With the repository key given to `init`, that
state cannot arise. Taking them in a second command instead would make it a
state every command had to handle: `snapshot`, `send`, `receive` and R14.

**Why they are not an argument.** `initargs` records every argument given to
`init`, so that `show-init` can make another repository like it, an
export's destination above all. The key identity is the one thing such a
repository must not share: an export after an attack makes a new secret,
so that no key of the old repository, and no slot added to it, reaches the
new one (design.md §8.5, §17.2). Arriving on standard input, the repository key is
never in `initargs`, without an exception to that rule; `show-init`'s
output, run again, makes a repository only with a new repository key. Holding the
public keys in `initargs` instead, as text, would have given the
destination the old secret whenever that output was run unchanged.

### Key files and smartcards

A key file or a smartcard is what the user has; the typed part is what
they know. Taking either as the additional part of a passphrase gives both
factors in one slot, with no kind of its own: diffmonger needs no support
for any particular card, since a command the user chooses talks to it. A
separate kind, wrapping under a hash keyed with the card's response, would
add a format and no strength: Argon2id over both parts needs both, and
costs a full derivation per guess even when the typed part is known and the
response is weak, where a keyed hash would cost one hash. Each part is
given as `bytes`, so that no split of one string into two gives the same
input. Nothing in a slot says whether it takes an additional part, so an
attacker cannot pick out the slots protected by the typed part alone, and
a failure does not say which part was wrong.

A smartcard answering HMAC challenges needs a challenge that is fixed for
the slot and known before it opens. Each slot's salt is that: random,
unique, public, and fixed for the slot's life; the challenge is derived
from it rather than being a field, so no slot grows. The salt is drawn by
the command that makes the slot (“The sheet”), so the card is asked by a
command that diffmonger starts once the salt exists, and once per slot,
since a restore may try several slots. Challenges are public by design;
the response never leaves diffmonger's memory. The challenge is hashed with
a tag to 32 bytes: FIDO2's `hmac-secret` takes exactly 32, HMAC-SHA1 cards
take up to 64, and the tag keeps diffmonger's challenges apart from any
other use of the same card. The only way an attacker could put a challenge
of their choosing to the card is a planted slot, and `restore` checks a
slot's signature before starting the command (§5.3). A key file is read by
diffmonger itself, once (`additional-passphrase-fd`), rather than through a
command such as `cat` that takes no care of the memory it passes through.

A new slot's command is asked twice because a helper that does not
answer the same way each time (the wrong card slot, a credential without
`hmac-secret`, a script printing a nonce) would make a slot that no later
answer opens, unnoticed until a restore. Checking that a second challenge
gets a different answer is not done: it would refuse commands that
rightly ignore the challenge (a secret fetched from a password manager),
and a helper that ignores it by mistake leaves the slot openable, only
without the protection a card would add.

### Checking the passphrase against another repository

An export copies no key slot (design.md §8.5): the new repository has a new secret,
so no key of the old one, nor any slot an attacker added to a mirror, can
enter it. A user who means to keep their passphrase may type another by
mistake when making the new keys. `check-passphrase-against` (§3)
checks the passphrase against a slot the user chooses, normally the one
they keep or the old repository's slot they use, before anything is made;
nothing is taken from it. Since the check confirms the passphrase, the
confirmation prompt is not needed. After an attack the user may prefer a new
passphrase anyway, and then does not use the check.

## Secrets in memory

(§3.) Every secret diffmonger holds (a passphrase's parts, the Argon2id
input, the repository secret, each key derived from it, a command's
answer) is a `PasswordBuffer`, and each `PasswordBuffer` is an anonymous
mapping of whole pages of its own, `mlock`ed, marked `MADV_DONTDUMP` and
`MADV_DONTFORK`, before anything is written to it.

**A mapping of its own,** not heap memory: memory locked on the heap
would share pages with ordinary allocations, and `MADV_DONTFORK` on heap
pages would break the child's `malloc` between `fork` and `exec`. With a
mapping per buffer, no child (every `zfs` command, every `cmd=`) ever has
a copy of a secret, even before its `exec`, though nothing in diffmonger
reaches a secret there; `MADV_DONTDUMP` is inherited by a `fork` in
any case.

**Never unlocked or unmapped, but kept for reuse.** `munlock` could unlock
pages locked before, by `mlockall()` say. So a freed buffer's mapping is
zeroed whole and kept; a new buffer takes the smallest kept mapping it
fits in, and only if none fits is a new one made. A mapping is at least a
page, and every secret is small (a typed passphrase tens or hundreds of
bytes, key material 16 to 64), so after the first few buffers no system
call is made, and the pages locked are those of the most buffers live at
once, about five (20 KiB, within the usual 64 KiB `RLIMIT_MEMLOCK`). Nor
does it need any bound on what a descriptor or a command may give.

**Not a pool of fixed-size slots,** which would bound every passphrase
part by its slot, nor the standard library's pool resources: whether
`std::pmr::unsynchronized_pool_resource` hands a block back upstream is
unspecified, a large block always goes back, and memory handed back to a
`std::pmr::monotonic_buffer_resource` is never reused, so locked memory
would be wasted or released. **Nor is a kept mapping split** between
buffers, which would cut the pages locked further: an overrun of one
buffer would then reach another's secret.

**If memory cannot be locked or marked,** the command fails, naming the
call, when its first buffer is made, before any secret is read. `mlock`
fails beyond `RLIMIT_MEMLOCK` without `CAP_IPC_LOCK` (as for root in a
container run as Docker does by default), or when that limit is 0.

## A signal at the prompt

(§3.) A command killed at its passphrase prompt would leave the terminal
with echo off, and what the shell does about that differs. Tried through
a pty: after Ctrl-C, bash puts the terminal back and dash does not, so
that nothing typed at the shell shows; after Ctrl-Z, dash again leaves
echo off, and bash, which puts the terminal back for itself, does not
turn echo off again for the command on `fg`, so that the passphrase would
be shown as it is typed. A restore at the console of a machine being
recovered is where a plain `sh` is likeliest.

**Read, not handled.** The signals are blocked and read through a
`signalfd`, waited for together with the terminal. The prompt is then
left by an exception, as on any error, and the destructor that puts echo
back on every other way out puts it back on this one. No code runs in a
signal handler, and a signal cannot fall between a check for it and the
start of the read, as it can with a handler that sets a flag. diffmonger
has no threads (design.md §4.1), so blocking in the one thread holds the
signal for the process; a debugging build checks this at the prompt, as
before a `fork`.

**Raised again,** once echo is on and the signals are no longer blocked:
the command dies of the signal, or stops, as it would have, so that the
shell, or a script's loop, sees what it would have seen. It is not
cleanup of a repository (design.md §4.2 rule 1): none of the commands
that ask has changed one when it asks.

**An ignored signal is not held:** Linux keeps a blocked signal pending
even when it is ignored, so it would be read, and a command under `nohup`
would notice a SIGHUP it was to ignore.

**After a stop, the passphrase is asked for again from the start:** the
terminal discards what was typed when Ctrl-Z is, and the user sees the
prompt again where they resume.

## Encryption of `blob`

### Sealing with X-Wing

(§2.) The sealing public key (`keys/public`) and every sealed session key
(in `id`) are in clear in the repository, and whoever stores a copy is the
adversary encryption is there for: a replica is kept on storage that is
trusted with nothing (docs/security.md, “Zero-trust file storage”). A
copy taken today can be kept for the day a large quantum computer exists
("harvest now, decrypt later"), and nothing done afterwards protects it.
The repository itself is exposed as long as it lives: node 0 is never
pruned, the repository secret never changes, and a new secret means an
export to a new repository (“Why one repository secret”). Sealing to
X25519 alone, as libsodium's `crypto_box_seal` does, would not withstand
that: Shor's algorithm recovers the private key from the public key, or
each sealed key's shared secret from its ephemeral public key, and so
every session key and every `blob`.

X-Wing is a key encapsulation mechanism: anyone with the public key
encapsulates, which gives a fresh 32-byte shared secret and a ciphertext,
and only the holder of the private key decapsulates. So the asymmetry the
design needs is kept exactly: `snapshot` and `snapshot-import` need only
`keys/public` and never a passphrase; `restore` and `export-repository`
derive the private key from the secret. It combines X25519 with
ML-KEM-768: the two shared secrets are hashed together (SHA3-256) with the
X25519 ciphertext and public key. ML-KEM rests on Module-LWE, a lattice
problem with no known efficient quantum attack; X25519's discrete
logarithm falls to Shor. Recovering the shared secret needs both halves
broken.

Without a quantum computer, X-Wing is designed to be no weaker than X25519
alone: it is secure if SHA-3 is, and either X25519 or ML-KEM-768 is (the
Internet-Draft's summary, §6; the proof is Barbosa, Connolly, Duarte,
Kaiser, Schwabe, Varner and Westerbaan, “X-Wing: The Hybrid KEM You've Been
Looking For”, IACR ePrint 2024/039). Against a classical adversary it
stands on X25519 (the strong Diffie–Hellman assumption, with SHA3-256
taken as a random oracle), even if ML-KEM's lattice problem falls: the
combiner hashes the X25519 shared secret with its ciphertext and public
key, and of ML-KEM it needs only that no second ciphertext gives the same
secret, which the hashing inside ML-KEM ensures. So the hybrid adds SHA-3
to what confidentiality rests on, where `crypto_box_seal` rests on X25519
with XSalsa20-Poly1305 and BLAKE2b. SHA-3 is inside ML-KEM too, so it is
the one primitive of X-Wing whose failure neither half hedges. It would
have to fail far beyond the collisions that ended MD5 and SHA-1: the
combiner's secret inputs and its output are never shown, so an attacker
would have to predict a hash of what it does not know, which is what
BLAKE2b, deriving every key from the secret, must already withstand.

The opposite failure, X25519 falling to mathematics, would expose every
repository copied before it, for good. For backups meant to last decades,
the hybrid is the better bet even if quantum computers never come.

What `crypto_box_seal` has over X-Wing is age: over a decade of scrutiny,
where libsodium's ML-KEM and X-Wing, both first released in 1.0.22, have
had very little. For confidentiality the hybrid hedges that too: a flaw
that weakens the ML-KEM half leaves the X25519 half standing. It does not
hedge restorability: both halves must compute alike on the machine that
seals and, perhaps years later and on another architecture, on the one
that opens; and `snapshot`, which holds no private key, cannot check that
what it sealed opens (nor could it with `crypto_box_seal`). A sealing that
does not open is found only at restore, and a round trip in a unit test
seals and opens with one build. Hence the known-answer test
(`test/keys.cpp`): the Internet-Draft's test vectors are the definition, so
a build whose X-Wing differs fails a test instead of writing nodes that
another build cannot open. It checks libsodium against the draft, not the
code against a copy of itself.

The other risks, accepted:

- Kyber implementations have had timing leaks (KyberSlash). Decapsulation
  runs only in `restore` and `export-repository`, on a trusted machine
  (design.md §12), where whoever planted a ciphertext cannot time it;
  encapsulation runs on the source, which holds the plaintext anyway.
- X-Wing is an Internet-Draft (draft-connolly-cfrg-xwing-kem-11, on the
  independent stream), not an RFC. By its change log, what it computes
  last changed in draft-05, and libsodium 1.0.22 gives its test vectors
  byte for byte. If the RFC came to differ, a later libsodium could: the
  vendored copy fixes what diffmonger writes, and the known-answer test
  shows a copy that differs.
- X-Wing is ML-KEM-768 and nothing else: NIST's category 3 of 5 (as hard
  to break as AES-192; the draft aims at 128 bits for the whole), where a
  256-bit symmetric key is category 5. It is the level of OpenSSH's
  default hybrid. libsodium offers no ML-KEM-1024.

The cost is size: a sealed key is 1120 bytes in each node's `id`, and the
sealing public key 1216 in `keys/public`, in the repository key that
`create-repository-key` writes for `init`, and in the identity message of
every `send`, where X25519 alone would take 80 and 32. No command holds
more than a few nodes' `id`s in memory (an export, those of one alive
set). Sealing and opening each take a fraction of a millisecond, against
Argon2id's seconds and the blobs' streaming.

### What a quantum computer does not threaten

| Part | Primitive | Why it holds |
|---|---|---|
| `blob` | `crypto_secretstream_xchacha20poly1305`, 256-bit keys | Grover leaves about 128 bits |
| Sheet | Argon2id, then XChaCha20-Poly1305 | Bounded by the passphrase; memory-hard derivation leaves Grover little |
| Keys from the secret | `crypto_kdf_derive_from_key` (BLAKE2b) | A private key that Shor recovers is a hash of its seed, and the seed a hash of the secret: it gives neither, and so not the retirement key or any token |
| `blob`'s checksum | BLAKE2b, 32 bytes | About 2^85 quantum work for a collision |
| The sheet's hash, which the signature and the token are bound to | BLAKE2b, 32 bytes | About 2^128 Grover steps for another sheet with the same hash |
| Retirement commitment | BLAKE2b, 16 bytes, of a 128-bit token | A preimage takes about 2^64 serial Grover steps, and gives only a forged tombstone; a copy of the slot kept offline restores all the same |
| Forged nodes | none | Never defended by cryptography (quarantine, and the user's choice of node) |

Slot signatures are what it does threaten, besides a sealing by X25519
alone (“Why slot signatures are Ed25519 alone”).

Outside the repository, what a command of the user's carries in clear is
protected by that command alone, and is the user's business: the stream of
a remote `zfs` (design.md §4.12, §4.15), for `snapshot` and
`restore`, and an export replayed into a `snapshot-import` on another host
(design.md §8.5). (OpenSSH's default key exchange is a post-quantum hybrid
from version 9.0.) What `send` gives `receive` is the repository's files
as stored: exposed as the repository is, and no more.

### The session key is the shared secret

Each encapsulation yields a fresh random secret, used here once and for
one key, and libsodium's documentation ("Key encapsulation") uses it so:
its example makes a fresh shared secret for each message and gives it to
`crypto_secretbox` as its key, with nothing between, and it suggests
`crypto_kdf_derive_from_key` only where a protocol needs several keys from
one secret. So `snapshot` draws no key of its own and wraps nothing. A random
session key encrypted under the shared secret would cost 48 bytes more per
node, one more step, and a second zero nonce to argue for, and would keep
one thing: an answer, when a key is opened, that it was not sealed to the
repository's keys.

X-Wing's decapsulation gives no such answer: for a ciphertext made for
another key, or altered, it returns another secret, not an error (ML-KEM
rejects implicitly). It fails only on a ciphertext whose X25519 part is of
small order, which no encapsulation makes. (libsodium's documentation
says the same of its use: a decapsulation that succeeds does not show the
ciphertext to be valid, and the plaintext is to be used only once its
authenticated decryption has succeeded, as each chunk of a `blob` is.) So
a node sealed to another
repository's keys is found as a `blob` that does not decrypt, at its first
chunk, before any of its plaintext is written, and is not told there from
a damaged `blob`. Nothing depends on telling them apart. A node's key is
opened in one place, as its `blob` is about to be decrypted
(`decryptFromFd()`, for `restore` and `export-repository`), so either
fault stops the same command at the same point; `id` has its checksum
against damage, and a forged `blob` is found when it is restored either
way (design.md §12). They can be told apart all the same: `verify` checks
each `blob` against the checksum in its `id`, and a `blob` that passes is
as it was written, so that if it does not decrypt the fault is in its key.

The passphrase's checks are apart from this, and read no `blob`: a wrong
passphrase fails the sheet's tag, and a secret of another repository fails
the comparison of its derived public keys with `keys/public` (§2, §5.3),
as `verify-keyslot` shows.

### Encrypted chunks have no framing

A length before each chunk would say nothing that the chunk's position does
not: the writer fills every plaintext chunk but the last, and libsodium
guarantees that a chunk's ciphertext is its plaintext's length plus
`ABYTES` (the encrypted tag and the authenticator, a fixed 17 bytes; its
documentation of `push` and `pull`). Without one, each chunk is one read
or one write, with no buffering and no offsets to manage. Putting the
final tag on the last data chunk, instead of on an empty chunk after it,
makes the last chunk the only short one, so the reader knows it as the
short read at the end of the file. Truncation is still detected: a read of
nothing at a chunk boundary is too short to decrypt, a chunk cut within, or
extended, fails authentication, and a full chunk carrying the final tag, or
a short one without it, is refused.

### The backend's version has a key of its own

(§2; design.md §3.2, `{concept:backend-version}`.) A version text can say
much about a system, so with encryption it is encrypted. It must be
encrypted by `snapshot`, which has only `keys/public`, so under the node's
session key or something made from it.

**Not as part of `blob`'s stream.** Carrying on the stream, the text as a
last or a first chunk, would make reading a version mean decrypting a
`blob`, or would change what a `blob` is, for the sake of a note beside
it. The text is encrypted in one piece, and `blob` is as it is without it.

**Under a derived key, not the session key itself.** One key under two
ciphers' rules is what key separation exists to avoid: the stream's first
chunk and the text would each have to be argued never to share a nonce.
`crypto_kdf_derive_from_key` (keyed BLAKE2b) gives the text a key that is
independent of the stream's to anyone without the session key, which is
what libsodium suggests where a protocol needs several keys from one
secret (“The session key is the shared secret”, above). The session key
thus keys two things, the stream and the derivation, which are unrelated
primitives (XChaCha20 and BLAKE2b); the same holds of the repository
secret, which is used only to derive.

**A zero nonce, by construction.** A nonce stored with the text would cost
24 bytes a node and guard against one thing: a key that encrypts twice. As
for a sheet (“The sheet”), the function that encrypts makes the key
itself: `keys::sealSessionKey()` encapsulates afresh and encrypts the one
text under what that gives, and takes no key as input, so no caller can
encrypt a second text under it. A node built again after an interruption
is built with a new session key.

**No associated data.** Binding the text to its node's number would guard
against a ciphertext moved to another `id` with its sealed key, which is
the work of whoever can write the repository; and whoever can write nodes
writes whatever version it likes, encrypted properly, since sealing needs
only `keys/public` (§2, “What is not encrypted”). The text is a note for
recovery, not evidence.

**Nothing of the text in clear.** A hash of the text beside it, to show in
`list-nodes` where the version changes, would give the text away: a
backend has few versions, and anyone holding the repository can hash them
all. A salt does not help, since `snapshot` has no secret that a mirror
lacks. So the versions are seen only with a passphrase, all together
(design.md §8.17). The text's length is not hidden, as a `blob`'s is not.

## Mirroring

### Every key entry in every session

`send` sends `keys/public` and every entry of `keys/`, slots and tombstones,
each time, and `receive` writes those it lacks and compares those it has.
The cost grows with the number of entries, which is a few: a kilobyte or
two a session, most of it `keys/public`. In return the mirror needs to report nothing about its
keys, and an entry deleted or retired on either side is no trouble. An
entry the mirror has and the sender lacks stays, where it does no harm.
