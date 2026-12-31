# diffmonger: cryptographic design

How diffmonger encrypts a repository and manages its keys: the repository
secret and what is derived from it, sheets, key slots and tombstones, the
commands that handle them, and what the other commands do with them. It is
part of the specification, with [design.md](design.md), which covers
everything else; nothing there depends on how the keys work beyond what
design.md §3.3 states. The arguments for these rules are in
[cryptographic-justifications.md](design-justifications/cryptographic-justifications.md),
which this file points to by heading.

Section references written §n are to this file; those to design.md are
written design.md §n.

## 1. Summary

### 1.1 Files

| What | Where | Written by | Content |
|---|---|---|---|
| Public keys | `keys/public` in a repository | `init`; in a mirror, its first `receive` | The sealing public key and the signing public key: 1248 bytes (§2). |
| Key slot | `keys/<fingerprint>` in a repository | `init`, `import-keyslot`; in a mirror, `receive` | The repository secret protected by one passphrase (the sheet), followed by a signed envelope: name, comment, date, commitment, signature (§2). |
| Tombstone | `keys/<fingerprint>` in a repository, in place of the slot | `retire-keyslot`; in a mirror, `receive` | The byte 3 and the slot's retirement token (§2). |
| Copy of a key slot | outside any repository | `create-repository-key`, `create-keyslot`, `dump-keyslot` | The slot, byte for byte its file in `keys/`: with its passphrase, all a restore needs besides the repository (§5.3). |
| Repository key | standard output of `create-repository-key`, standard input of `init` | `create-repository-key` | `keys/public` followed by the first slot (§5.1). |
| Slot | standard output of `create-keyslot`, standard input of `import-keyslot` | `create-keyslot` | A slot (§4). |
| Retirement token | standard output of `create-retirement-token`, standard input of `retire-keyslot` | `create-retirement-token` | 16 bytes (§4). |

Everything in this table, written to a file or to standard output, holds
its record followed by its checksum (design.md §3,
`{concept:file-checksum}`); the sizes given here are the records'. So the
slot that `create-keyslot` writes is a slot file, which can be kept and
given as one, and a repository key or a token carried by hand from the
trusted machine is checked when it arrives.

### 1.2 Commands

On a trusted machine (§3): these need a passphrase and change no
repository. What goes to the source (marked →, with the command that reads
it) is written to standard output, or with `cmd=` to that command's
standard input; with `keyslot-copy=`, a copy of the new slot, for keeping,
goes to that file.

| Command | Does |
|---|---|
| `create-repository-key name= [comment=] [date=] [keyslot-copy=] [opslimit=] [memlimit=] [check-passphrase-against=] [cmd=]` | Makes a new repository key (§2); writes it → `init`, and with `keyslot-copy=` a copy of the first slot. |
| `create-keyslot from= name= [comment=] [date=] [keyslot-copy=] [opslimit=] [memlimit=] [check-passphrase-against=] [cmd=]` | Makes a new slot for the same secret under a new passphrase; writes the slot → `import-keyslot`, and with `keyslot-copy=` a copy of it. |
| `create-retirement-token from= [retire=] [cmd=]` | Writes the token that retires a slot → `retire-keyslot`. |
| `verify-keyslot [R=] [keyslot-file=] [fingerprint=]` | Says which slots a passphrase opens; reads a repository if given one. |

On a repository (§4): these need no passphrase.

| Command | Does |
|---|---|
| `import-keyslot` | Adds a slot made by `create-keyslot`, read on standard input. |
| `list-keyslots [nullsep=true]` | Lists the live slots and the tombstones. |
| `dump-keyslot fingerprint=` or `name=` | Writes a copy of a live slot to standard output. |
| `retire-keyslot [fingerprint=] [last=true]` | Replaces a slot by its tombstone; the token is read on standard input. |

### 1.3 Keys in the other commands

| Command | Uses |
|---|---|
| `init` | Reads the repository key on standard input when encryption is enabled; writes `keys/public` and the first slot (§5.1). |
| `snapshot`, `snapshot-import` | Seal each node's session key to `keys/public`, and encrypt the backend's version under a key derived from it; no passphrase (§5.2). |
| `restore`, `export-repository`, `dump-backend-versions` | Ask for a passphrase and find the secret, from `keyslot-file=` or the live slots (§5.3). |
| `send`, `receive` | Carry `keys/public`, every slot and every tombstone to the mirror, which checks each (§5.4; design.md §9.2). |
| `list-nodes`, `init-mirror`, `trust-all-and-prune`, the mirror configuration | Nothing. |

## 2. Keys and encryption

**The repository secret.** An encrypted repository has one secret: 32
random bytes, made once by `create-repository-key` (§3) and never used
directly. Three keys are derived from it with libsodium's
`crypto_kdf_derive_from_key`, each under its own subkey number and the
context `dmkeys01`:

- a **sealing key pair** (X-Wing, which combines X25519 with ML-KEM-768;
  `crypto_kem_xwing_seed_keypair`), to whose public key each node's session
  key is sealed;
- a **signing key pair** (Ed25519, `crypto_sign_seed_keypair`), which signs
  key slots;
- a **retirement key** (32 bytes), from which each slot's retirement token
  is computed.

Their subkey numbers are 1, 2 and 3, in that order.

**The repository key** is the secret together with the public keys of the two
pairs: what `create-repository-key` makes and `init` reads (§5.1). What is
written of it is never the secret in clear: it is `keys/public`, then a key
slot, which holds the secret under a passphrase. To the user, a repository
has one repository key, and its key slots each hold the secret part; the
user documentation says "repository secret" only of the secret part.

The secret is in clear only in the memory of a command that has been given
a passphrase, on a trusted machine (design.md §12). No file holds it in clear.

**`keys/public`** holds the sealing public key (`bytes[1216]`, in design.md
§3's types, which all formats here use), then the signing public key
(`bytes[32]`): 1248 bytes. The formats of this section are encoded by `src/Formats.hpp`
(`PublicKeys`, `Sheet`, `SlotEnvelope`, `KeySlot`, `Tombstone`,
`RepositoryKey`),
and their cryptography is `src/Keys.hpp`. It exists exactly when `initargs` enable encryption, except in a
mirror with no source yet (design.md §4.9). It is written by `init`, from the
repository key that `create-repository-key` made (§5.1), and in a mirror by its
first `receive` (design.md §9.2); it never changes. Taking a snapshot needs nothing
else.

**A sheet** is the repository secret protected by one passphrase, the part
of a key slot that opens the repository. It is never a file of its own, and
only these documents and the code speak of it: to the user there are key
slots and copies of them. (Why: cryptographic-justifications.md, “A copy is
a whole slot”.) 67 bytes:

| Field | Type |
|---|---|
| Kind: 1, the only kind | `u8` |
| Argon2id operations limit (passes), 1 to 255 | `u8` |
| Argon2id memory limit, `mmmeeeee`: (8 + m) × 2ᵉ KiB | `u8` |
| Salt | `bytes[16]` |
| The secret, encrypted (32 bytes and the 16-byte tag) | `bytes[48]` |

The first byte says what the sheet is. Kind 1 is the only kind; any
other first byte is refused, so a later format can be told apart. A key
file or a smartcard protects a sheet as part of its passphrase, not as a
kind of its own (below). (Why: cryptographic-justifications.md, “Key files
and smartcards”.)

The memory byte's top three bits are m and its bottom five e, so memory
runs from 8 KiB, libsodium's minimum, in steps of at most an eighth: every
value has one encoding and is a whole number of KiB. A value above
libsodium's maximum, 2³² − 1 KiB, is refused, so the largest is
15 × 2²⁸ KiB (3.75 TiB). The limits of a passphrase sheet are chosen with
`opslimit=` and `memlimit=` when it is made (§3). `memlimit=` is a number
of bytes, optionally followed by `K`, `M`, `G` or `T` (powers of 1024); a
value the byte cannot represent is refused, with the nearest values below
and above it on standard error, and is never rounded. (Why:
cryptographic-justifications.md, “The Argon2id limits”.)

**The passphrase** has two parts: the *typed part*, and the *additional
part*, which is empty unless one is given (§3). The additional part is
static (a key file, say) or a smartcard's response to the sheet's
*challenge*: the BLAKE2b hash (32-byte output) of the 23 bytes of the tag
`diffmonger-challenge-v1` followed by the salt. The challenge depends only
on the sheet, so every sheet has one, whether or not anything answers it.
Argon2id is given the two parts as `bytes` each, the typed part first.

The secret is encrypted with `crypto_aead_xchacha20poly1305_ietf` under the
32 bytes that Argon2id (`crypto_pwhash`, `ARGON2ID13`) derives from the
passphrase, the salt and the limits, with an all-zero nonce and the first three fields as
associated data. A zero nonce is safe because each derived key encrypts
once: the one function that encrypts a secret draws a fresh salt itself and
takes none as input. A sheet altered by accident fails its slot's checksum, and
is refused as damaged; a wrong passphrase fails the tag. A sheet of another repository opens cleanly, so wherever a
repository is at hand the public keys derived from the secret are compared
with `keys/public`. (Why: cryptographic-justifications.md, “The sheet”.)

**The sheet's hash** is its BLAKE2b hash (`crypto_generichash`, 32-byte
output) of its 67 bytes. **The fingerprint** of a sheet is the first 45
bits of that hash, written as 9 characters of Crockford's base32 in lower
case, most significant bit first. As bytes (in the identity message,
design.md §9.6) it is the first 6 bytes of the hash with the last 3 bits
cleared. A fingerprint given to a command is accepted in either case; any
character outside Crockford's 32 symbols (`I`, `L`, `O` and `U` among them)
is refused, with none mapped to another. Its random salt makes it unique;
a fingerprint already in `keys/` is refused (§4). It names a slot and
nothing more: nothing secret is computed from it. (Why:
cryptographic-justifications.md, “Fingerprints”.)

**A key slot**, `keys/<fingerprint>`, is a sheet followed by an envelope:

| Field | Content |
|---|---|
| Name | `bytes<u8>`: 1 to 64 bytes of `a–z 0–9 . _ -`, a label for the user |
| Comment | `bytes<u8>`: at most 255 bytes, none of them an ASCII control character (0x00–0x1F, 0x7F). A command that makes a slot accepts only printable ASCII (0x20–0x7E); every command shows a comment with each byte outside printable ASCII escaped as `\xNN` |
| Date | `u32`: the day the slot was made, in days since 1970-01-01 (UTC) |
| Commitment | `bytes[16]`: the BLAKE2b hash, 16-byte output, of the slot's retirement token |
| Signature | `bytes[64]`: Ed25519, by the signing key, of the 28 bytes of the tag `diffmonger-slot-signature-v1`, then the sheet's full 32-byte hash, then the envelope's bytes as stored from the name to the commitment, so that every field's delimitation is signed with it |

The retirement token is a MAC of the sheet's hash under the retirement
key: BLAKE2b, 16-byte output, keyed with the retirement key, of the
sheet's 32-byte hash. The hash is public, the key is not: only a holder
of the secret can compute the token, and only for that one sheet, so no
two slots share a token. The commitment, an unkeyed hash of the token, is
public, and does not give the token. A slot is **valid** when it parses, its file is named by its
sheet's fingerprint, and its signature verifies under `keys/public`'s
signing key. The date is set by the command that makes the slot, from the
clock or from `date=` (§3), and is there to help the user remember which
passphrase or key the slot takes. Names and dates are labels: nothing
depends on them, but that `dump-keyslot` can be given a slot's name in place
of its fingerprint (§4); `import-keyslot`
refuses a name a live slot already has, for the user's sake (§4; why:
cryptographic-justifications.md, “Names”, “Dates”). A copy of a slot kept
outside any repository opens it just as well (§5.3).

**A tombstone** marks a slot retired. It is the byte 3 (`u8`), which no
sheet begins with, then the slot's retirement token (`bytes[16]`): 17 bytes. So an entry of
`keys/` is a slot or a tombstone by its first byte. It replaces the slot's file under the
same name, by one rename (§4, §5.4), so `keys/<fingerprint>` is a slot or
its tombstone, never neither or both. Before replacing, the token is checked
to hash to the slot's commitment. A tombstone is never removed or replaced,
so a retired slot cannot come back. The *live slots* are the slots in
`keys/` that are not tombstones. (Why: cryptographic-justifications.md, “Retiring a
slot”.)

**Reading `keys/`.** `keys/` is listed, to the end; names other than
`public` and 9-character fingerprints, in lower case as they are written,
are ignored (`RepositoryStructure::listKeyEntries()`). An entry larger than
any slot is refused unread.

**`blob`, when encryption is enabled.** Each node has its own session key,
sealed to the sealing public key: an X-Wing encapsulation to that key
(`crypto_kem_xwing_enc`), made for the node, gives a random shared secret
(32 bytes), which is the session key, and a ciphertext (1120 bytes), which
is the sealed key. The sealed key is stored in the node's `id`, as
`optional(bytes[1120])`, present exactly when encryption is enabled
(design.md §3.2): so `id` decodes without reading `initargs`, and a command
that needs the key refuses an `id` whose field disagrees with `initargs`.
A holder of the secret opens it by decapsulation (`crypto_kem_xwing_dec`)
with the sealing private key. Decapsulation does not say whether a sealed
key was made for the key pair: for one sealed to other keys, or altered, it
gives another session key and no error (it refuses only a sealed key whose
X25519 part is of small order, which no sealing makes). So a node sealed to
other keys than the repository's is found as a `blob` that does not
decrypt, at its first chunk, before any of its plaintext is written.
`verify` tells that from a damaged `blob`, which fails the checksum in its
`id` (design.md §8.15). (Why: cryptographic-justifications.md, “Sealing with X-Wing”, “The
session key is the shared secret”.)

The stream is a
`crypto_secretstream_xchacha20poly1305` header (24 bytes) followed by
chunks, with no framing. Every chunk but the last holds exactly 8192 bytes
of plaintext and carries no tag; the last holds fewer (possibly none) and
carries the final tag. Each chunk's ciphertext is its plaintext plus 17
bytes (`crypto_secretstream_xchacha20poly1305_ABYTES`), so the chunks follow
from their positions: a reader takes 8192 + 17 bytes at a time, and the
short read at the end of the file is the last chunk. A blob cut short, at a
chunk boundary or within a chunk, or extended, fails to decrypt on restore
(cryptographic-justifications.md, “Encrypted chunks have no framing”).

**The backend's version, when encryption is enabled.** The text that each
`id` holds of its backend's version (design.md §3.2,
`{concept:backend-version}`) is encrypted in one piece, with
`crypto_aead_xchacha20poly1305_ietf`, an all-zero nonce and no associated
data, under a key of its own: the 32 bytes that
`crypto_kdf_derive_from_key` derives from the node's session key under
subkey number 1 and the context `dmnode01`. The `id` holds the ciphertext:
the text's length and the 16-byte tag. So `blob`'s stream is exactly as it
is without the text; the text is read without reading `blob`; and neither
ciphertext opens as the other. A holder of the secret opens the sealed
session key, derives the same key and decrypts; a text altered, or a
session key altered or sealed to other keys, fails the tag, and only
`dump-backend-versions` ever finds that (design.md §8.17). A zero nonce is
safe because each derived key encrypts once: the one function that
encrypts a version text makes the node's session key itself, by a fresh
encapsulation, and takes none as input
(`keys::sealSessionKey()`, `src/Keys.hpp`). The length of the text is not
hidden. (Why: cryptographic-justifications.md, “The backend's version has
a key of its own”.)

Taking a snapshot needs only `keys/public`, never a passphrase. Restoring
needs one slot (a live one, or a copy kept elsewhere) and its passphrase.

**What is not encrypted.** Only the content of `blob`, each node's
backend's version and the repository secret are encrypted. Everything a command needs without a passphrase is in
clear: each node's number, timestamp, backend snapshot identifier (for ZFS,
the GUID and the name) and the checksum of
`blob`; each slot's name and comment; as well as `repository-uuid`,
`initargs`, `keys/public` and the size of every file. Someone holding both
the repository and the dataset can therefore tell that they belong
together.

Encryption gives confidentiality. It does not give authenticity against
whoever stores the repository: the public keys are in the repository, so
anyone who can create files there can produce a node that decrypts cleanly.
Protection against forged nodes comes from quarantine and from the user
choosing which node to restore, not from encryption. Key slots are
different: only a holder of the secret can sign one, so a slot planted
without it is refused by `receive` and skipped by `restore` (§5.3, §5.4).
Against a holder of the secret nothing is attempted: it makes slots and
tokens as the user does, and the defence is a copy of a slot kept offline (design.md
§19; why: cryptographic-justifications.md, “Against a holder of the secret,
nothing is attempted”).

**Against a quantum computer.** Confidentiality is meant to hold against
whoever copies a repository today and has a large quantum computer later:
a sealed session key gives its key only if X25519 and ML-KEM-768 are both
broken, and everything else confidentiality rests on is symmetric or a
hash. Slot signatures are not protected: they are Ed25519, which such a
computer forges, so with one a slot can be planted without the secret,
wherever the forger can write. A planted slot opens nothing and retires
nothing; it can delay or stop a restore that tries the live slots, and not
one given a slot's file (`keyslot-file=`, §5.3).
(Why: cryptographic-justifications.md, “What a quantum computer does not
threaten”, “Why slot signatures are Ed25519 alone”.)

## 3. The commands that need a passphrase

`create-repository-key`, `create-keyslot`, `create-retirement-token` and
`verify-keyslot` work with the repository secret. None writes to a
repository, and none takes a repository but `verify-keyslot`, which only
reads one. They are run on a trusted machine (design.md §12). These
commands are `src/KeyCommands.cpp`.
No command that changes a repository asks for a passphrase. (Why:
cryptographic-justifications.md, “Why no command both needs a passphrase and changes a
repository”.)

**Passphrases.** Every command that takes a passphrase takes the same
parameters for it. Those without a prefix give the passphrase of the slot
the command reads (`keyslot-file=`, a live slot, or `from=`); those with
the prefix `new-` give the passphrase of the slot being made, and the one
`check-passphrase-against` checks:

| Parameter | Gives |
|---|---|
| `passphrase-fd=<fd or file>` | The typed part, read instead of typed. |
| `additional-passphrase-fd=<fd or file>` | A static additional part. |
| `additional-passphrase-cmd=<command> [=<argument> …]` | An additional part per slot: the command is given the slot's challenge (§2) on standard input, and its standard output is the additional part; with `additional-passphrase-cmd-ssh-args`, run on another host (design.md §4.15, `{concept:ssh-args}`). |

What a descriptor or a command gives is taken byte for byte, with no
processing (a trailing newline is part of it), into memory that is never
swapped out, left out of core dumps, and not copied into child processes
(Why: cryptographic-justifications.md, “Secrets in memory”). Without `passphrase-fd`, the typed part is typed at the
terminal, whose prompts go to the terminal itself, never to standard
output; a new one twice, except with `check-passphrase-against`. The
terminal does not echo while it is typed, and a signal at the prompt that
would end the command (SIGHUP, SIGINT, SIGQUIT, SIGTERM) or stop it
(SIGTSTP, Ctrl-Z) takes effect only once echo is back on; a command that
was stopped asks again from the start, with echo off, when it is
continued. None of these is handled: for the time of the prompt they are
blocked and read through a `signalfd` (`{concept:linux-specific}`,
design.md §4.10), except one that is ignored, which is left alone; the
prompt is then left as by any error, and the signal raised again. SIGKILL
and SIGSTOP cannot be held: after one, echo stays off until the user
types `stty echo`. (Why: cryptographic-justifications.md, “A signal at
the prompt”.) The typed part and a
static additional part are read once per command and used for every slot
it tries. The command is started for each slot, as `send` starts its
`cmd` (design.md §8.9), with its standard error passed through (so a
smartcard can ask to be touched); the command it is part of fails if it
fails or writes more than 64 KiB. For a new slot, the command is
started twice with the same challenge, and the answers must be equal, as a
new typed part must be typed the same twice; with
`check-passphrase-against`, the answer that opens that slot is the check,
and the command is started once more for the new slot. Giving both
`additional-passphrase-fd` and `additional-passphrase-cmd` is refused. A new passphrase whose two
parts are both empty is refused: a slot anyone can open protects nothing.
A passphrase that opens an existing slot is taken as given. A new slot's limits are
`opslimit=` and `memlimit=`, by default libsodium's `SENSITIVE` limits
(4 passes, 1 GiB); the commands that make a slot take them (§2), and
`date=<YYYY-MM-DD>` for the slot's date, by default today's (UTC), for a
machine whose clock is wrong.

**What they make goes to the source on a stream.** The repository key, the
slot or the token is written to standard output, or, with
`cmd=<command> [=<argument> …]`, to the standard input of that command,
started as `send` starts its `cmd` (design.md §8.9) once everything has
been computed and any copy written; the command's standard output and
error are passed through (so `cmd=tee =<file>`, with standard output sent
to `/dev/null`, keeps a copy in a file). Typically it is the receiving command on the
source over ssh, run there by its companion `cmd-ssh-args` (design.md
§4.15, `{concept:ssh-args}`), for example
`cmd-ssh-args=<source> cmd=diffmonger =import-keyslot =R=<repository>`; or the
user pipes standard output to that command, or redirects it to a file to
carry and gives the file to that command as its standard input. The
command refuses, before asking for any passphrase, when standard output is
a terminal and there is no `cmd`. With `cmd`, it exits with failure when
the command does, and says that what it made has not reached the
repository, and, for `create-repository-key`, that no copy was kept; for
`create-keyslot`, it names the copy kept, which can still be imported.
(Why: cryptographic-justifications.md, “Streams to the source”.)

**The copy** of the new slot, for keeping outside any repository, is
written only if `keyslot-copy=` is given. It is the slot, with its checksum,
as `keys/` holds it. It is written to `<name>.partial-<random UUID>` beside the
name, mode 0600, made durable, then renamed to the name without replacing
a file there (`renameat2(2)` with `RENAME_NOREPLACE`, so an existing name
is refused), and the directory made durable. So the name holds no file or
a whole slot: a partial one must never be mistaken for one kept to
restore from. An interrupted run can leave the `.partial` file; a run that
fails removes it.

`create-repository-key` renames its copy only once the repository key is
handed over: written to standard output, or, with `cmd`, when the command has
exited 0. Its secret is new, and a slot of a secret that no repository has
is useless; so a run that fails or is killed before then leaves no copy at
the name, and a whole copy there is one whose repository key was handed over. If
the rename then fails, the key is handed over and no copy is kept, and
the message says that `dump-keyslot` writes it. `create-keyslot` renames its
copy before it emits the slot: the slot holds the repository's own secret,
so the copy opens the repository whether or not the slot is ever imported,
and can be imported if what was emitted is lost.

Without `keyslot-copy=`, the copy can be made later with
`dump-keyslot`, preferably from a mirror, and checked with
`verify-keyslot R=<mirror> keyslot-file=<copy>` (§4). (Why:
cryptographic-justifications.md, “The copy for keeping”.)

```
diffmonger create-repository-key name=<name> [comment=<text>] [date=<date>] [keyslot-copy=<file>] [opslimit=<passes>] [memlimit=<bytes>] [check-passphrase-against=<slot file>] [cmd=<command> [=<argument> …]]
```

Makes a new repository key (§2): a new secret, its public keys and, under a
new passphrase, its first slot. Writes it for `init` (§5.1), `keys/public`
followed by that slot, and
a copy of the slot to `keyslot-copy=` if given, which takes its name once
the repository key is handed over (above). With `check-passphrase-against`, the passphrase is entered once,
without the confirmation prompt, and must open that slot before anything
is written; nothing is taken from it but the check. Here it serves to
keep a passphrase across an export that changes a repository's parameters
(design.md §8.5). (Why: cryptographic-justifications.md, “Checking
the passphrase against another repository”.)

```
diffmonger create-keyslot from=<slot file> name=<name> [comment=<text>] [date=<date>] [keyslot-copy=<file>] [opslimit=<passes>] [memlimit=<bytes>] [check-passphrase-against=<slot file>] [cmd=<command> [=<argument> …]]
```

Asks for the passphrase of `from`, which must open it, then for a new
passphrase. Makes a new slot for the same secret, and writes a copy of it to
`keyslot-copy=` if given, then the slot, with its checksum, for `import-keyslot` (§4). A mistyped passphrase for
`from` fails, writing nothing. With `check-passphrase-against`, the new
passphrase is entered once and must open that slot, as for
`create-repository-key`: so a passphrase already used elsewhere, for
another repository say, can be given to this one without a typing mistake.

```
diffmonger create-retirement-token from=<slot file> [retire=<slot file>] [cmd=<command> [=<argument> …]]
```

Asks for the passphrase of `from`, which must open it, and writes the
retirement token (16 bytes, §2) of the slot whose file is
given as `retire`, or, without it, of `from`'s own slot, for
`retire-keyslot` (§4). `retire` is not opened, only hashed: it is how a
slot that cannot be opened (a lost smartcard's, a forgotten passphrase's)
is retired, its file copied from `keys/` (as `list-keyslots` names it) or
from `dump-keyslot` on any repository holding it.

```
diffmonger verify-keyslot [R=<repository>] [keyslot-file=<slot file>] [fingerprint=<fingerprint>]
```

Asks for a passphrase and says which slots it opens: the one given by
`keyslot-file`; or, with `R`, the live slot named by `fingerprint`, or
else every live slot, signature first, as `restore` tries them (§5.3).
With `R`, it also says, for each slot opened, whether its secret is that
repository's (its derived public keys equal `keys/public`). It exits 0 if
the passphrase opens every slot named, or, with none named, at least one.
It opens the repository as a reading command does (design.md §4.0, §4.1, §4.6),
changes nothing, and accepts `nolock=true`. It lets the user make sure a
slot they depend on is not the one they retire.

## 4. Key slots in a repository

`import-keyslot`, `list-keyslots`, `dump-keyslot` and `retire-keyslot` need no
passphrase. Each opens the repository like every other command (design.md §4.0,
§4.1, §4.6), refuses one without `keys/public`, and works on a mirror as on
a source (design.md §4.8). The two that read standard input,
`import-keyslot` and `retire-keyslot`, refuse a terminal there, read it
before opening the repository, so that no lock is held while it is
waited for, and refuse more than a slot or a token without reading it all.
These commands are `src/KeyCommands.cpp`.

```
diffmonger import-keyslot R=<repository>
```

Adds a slot made by `create-keyslot`, read on standard input. Refuses, changing nothing, unless the
slot is valid under `keys/public` (§2), its fingerprint names no entry of
`keys/` (slot or tombstone, or a file that is neither), and its name is not
that of a live slot. It also refuses a mirror with no source yet (no
`initargs`, design.md §4.9), so that key slots come only after a mirror's
identity is complete, as for `receive` (R13). Writes the slot to `keys/<fingerprint>` as a
scratch write through `temporary-file/` (design.md §9.2), durably
(design.md §4.4), and prints its fingerprint and name.

```
diffmonger list-keyslots R=<repository> [nullsep=true]
```

Lists each live slot, in increasing order of fingerprint, with its
fingerprint, its path (`R` joined with `keys/<fingerprint>`, so relative
when `R` is, ready to copy as `create-retirement-token`'s `retire=`), name,
comment (escaped, §2), date (`YYYY-MM-DD`) and Argon2id limits (as
`opslimit=` and `memlimit=` take them), and whether its signature
verifies; then the fingerprint of each tombstone. An entry that parses as
neither is skipped, with a warning. It changes
nothing, and accepts `nolock=true`. With `nullsep=true`, the fields are each
followed by a NUL byte, for scripts, and each record begins with its kind:
`slot`, then the fingerprint, path, name, comment, date, passes, memory,
and `verifies`; or `tombstone`, then the fingerprint. A slot whose
signature does not verify is then skipped, with a warning on standard
error, so that a script never has to filter out slots planted without the
secret, however many there are.

```
diffmonger dump-keyslot R=<repository> fingerprint=<fingerprint>
diffmonger dump-keyslot R=<repository> name=<name>
```

Writes one live slot to standard output, for keeping outside any
repository: its file in `keys/`, byte for byte. The slot is the one
with that fingerprint, or the one with that name; exactly one of the two is
given. It refuses when standard output is a terminal, and a slot
whose signature does not verify (planted without the secret, R14), so
that such a slot is never kept as the repository's. It changes
nothing, and accepts `nolock=true`. Its output is read by the commands that
take a passphrase (`keyslot-file=`, `from=`, `check-passphrase-against=`),
and by `import-keyslot` on a copy of the repository that lacks the slot.

With `name=`, every live slot's name is compared, whether or not its
signature verifies, and the command refuses unless exactly one has the
name, giving the fingerprints of those that do. So a slot planted under
the name of a real one stops the command, and is never passed over;
`fingerprint=` then names the slot wanted. Two valid slots can share a name
in a mirror, since `receive` does not compare names (§5.4). (Why:
cryptographic-justifications.md, “`dump-keyslot`”, “A slot given by its
name”.)

```
diffmonger retire-keyslot R=<repository> [fingerprint=<fingerprint>] [last=true]
```

Retires the live slot whose commitment the token, read on standard input,
hashes to. Only slots whose signature verifies count, as the slot retired
and as the live slots that remain: a commitment is public, so a slot
planted without the secret could carry another's, and it opens nothing.
Refuses,
changing nothing, if there is none; if `fingerprint` is given and names
another; if standard input is not exactly 16 bytes and their checksum; and if it is the last
live slot, unless `last=true` (only a copy kept elsewhere then opens it,
§2). Otherwise it replaces the slot by its
tombstone, as a scratch write through `temporary-file/` whose rename is
onto the slot's file (design.md §9.2), durably (design.md §4.4), and prints the name and comment
(escaped, §2) of the slot retired. Every `send` then carries the tombstone to the
mirrors, which retire the slot in turn (§5.4). Retiring removes copies of a
slot from repositories only: a copy of it kept elsewhere still opens the
secret, and can still be imported where the tombstone is not (§5.4), so it
is retired by destroying it. (Why: cryptographic-justifications.md, “What a
copy lets its holder do”.)

## 5. Keys in the other commands

### 5.1 `init`

With encryption enabled, `init` reads the repository key on standard input: what
`create-repository-key` made on a trusted machine (§3), the 1248 bytes of
`keys/public` followed by the repository's first key slot, and their
checksum (§1.1). It refuses when standard input is a terminal. It reads to
the end, and refuses one whose checksum does not match, that does not parse,
or whose slot is not valid under its public keys (§2), before
creating anything; then it writes `keys/public` and the slot before
`diffmonger-version`. Without encryption it does not read standard input.
The repository key is not an argument, so `initargs`, which holds every argument
(design.md §3.1), never holds a repository's key identity, and the output of
`show-init` makes a repository only with a new repository key. No passphrase is ever
typed on the source, and an encrypted repository always has its public
keys. (Why: cryptographic-justifications.md, “Why `init` takes the public
keys”.)

### 5.2 `snapshot` and `snapshot-import`

Encryption, of `blob` and of the backend's version alike (§2), needs only
`keys/public`. `init` refuses to make an
encrypted repository without it (§5.1), so a repository with encryption
enabled and no `keys/public` is corrupt, and `snapshot` refuses it.
Live key slots are not needed: a repository with none, its slots' copies
all kept elsewhere, takes snapshots as well (§2).

### 5.3 `restore` and `export-repository`

With encryption, `restore` finds the repository secret before anything is
sent to the backend, and the command fails if it is not:

- with `keyslot-file=<file>` (a copy of a slot kept outside the
  repository, §2, or a slot's file in `keys/`), the passphrase must open that
  slot, whose signature is not checked: the secret that it gives is, below;
- otherwise the passphrase is tried on each live slot in increasing order
  of fingerprint. A slot whose signature does not verify under
  `keys/public` is skipped, with a warning, before any key derivation and
  before any `additional-passphrase-cmd` is given its challenge, so a slot
  planted without the secret costs nothing and puts no challenge of an
  attacker's choosing to a smartcard. An entry that parses as neither a
  slot nor a tombstone is skipped in the same way.

Either way, the secret's derived public keys must equal `keys/public`.
Tombstones play no part: a copy of a slot opens the repository whether or
not the slot was retired.

`export-repository` finds the old repository's secret in the same way
(design.md §8.5), and so does `dump-backend-versions`, before it prints
anything (design.md §8.17). All three take the passphrase parameters of §3
without the prefix (`src/KeyCommands.cpp`, `findRepositorySecret()`).

### 5.4 `receive`

This is step 3 of ingestion (design.md §9.2), after the identity, which
brings `keys/public` in a mirror's first session, and before the nodes.

`receive` reads the sender's entries of `keys/`, each with its
fingerprint, in increasing order of fingerprint. A repository without
`keys/public` refuses any. For each:

- **a slot** is refused unless it is valid (§2): it parses, the
  fingerprint sent is its sheet's, and its signature verifies under the
  mirror's `keys/public`. If the mirror has that slot, it must be byte
  for byte the same; if it has its tombstone, the tombstone's token must
  hash to the slot's commitment (the slot is retired: nothing is
  written); otherwise the slot is written to `keys/<fingerprint>` as a
  scratch write (design.md §9.2). Anything else is refused;
- **a tombstone** is refused unless it parses. If the mirror has the
  slot it names, the token must hash to the slot's commitment, and the
  tombstone then replaces the slot, as a scratch write whose rename is
  onto the slot's file. If the mirror has that tombstone, it must be
  byte for byte the same. If the mirror has neither, the tombstone is
  ignored: it cannot be checked.

An entry the mirror has and the sender does not is kept. A slot planted
by a sender without the secret is refused; a slot is retired only with
its token, which only a holder of the secret can compute. (Why:
cryptographic-justifications.md, “Every key entry in every session”, “Retiring a
slot”, “What a copy lets its holder do”.)
