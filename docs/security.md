# Security

## Threat model

Diffmonger is designed against the following threat model:

- The machine that takes snapshots may be compromised at any time,
  by ransomware or another attacker,
  who will then try to make the backups useless:
  by deleting them,
  or by flooding them with rogue snapshots in the hope that legitimate ones are pruned
  (see [Resilience to ransomware](#resilience-to-ransomware)).
- Copies of the repository may be kept on storage that is not trusted
  (see [Zero-trust file storage](#zero-trust-file-storage)),
  and may reach people who try to brute-force the passphrase,
  perhaps in the distant future with technology not available today
  (see [Resilience to brute-force attacks](#resilience-to-brute-force-attacks)
  and [Resilience to quantum computers](#resilience-to-quantum-computers)).

Two machines are trusted:

- The *mirror host* is trusted to keep what it holds:
  whoever controls it controls the mirror, and can delete it.
  It is not trusted with what the backups contain:
  it holds no plaintext and no passphrase.
- The *trusted machine* is where passphrases are typed
  and hardware security tokens (smartcards) are connected.
  Whoever controls it while a passphrase is in it
  can open every copy of the repository that they obtain.
  At its strictest it has no network at such a time:
  a machine used to test that the backups restore, for instance,
  can be cut off once a copy of the repository is on it,
  and wiped before it is connected again.

## Resilience to ransomware

Once the machine taking snapshots is compromised,
nothing on it can be trusted, its repository included.
The defence is a *mirror*:
a second repository, on a host that the source cannot control,
which receives each new node through diffmonger's own protocol
(`send` on the source, `receive` on the mirror host)
and checks it before keeping it.
A mirror never accepts a change to a node it holds,
nor a node at or below its greatest one,
and it prunes itself, needing neither the passphrase nor the dataset.

Pruning is driven by new nodes,
so a compromised source could try to make the mirror delete legitimate nodes
by sending it many rogue ones.
Against this, the mirror *quarantines* what it receives:
it trusts new node numbers no faster than one per `min-duration-between-snapshots`,
a rate set on the mirror and measured by the mirror's own clock,
and only trusted nodes cause pruning.
Rogue and legitimate nodes cannot be told apart, and nothing tries to:
new node numbers are a queue, walked at a fixed rate.
The timestamps a sender writes achieve nothing:
an early one gains nothing, a future one is capped at the present,
and one earlier than the previous node's is refused.
(A source whose clock runs slow weakens quarantine in proportion to how slow it is.)

The mirror's protection rests on one assumption:
**the source can do nothing on the mirror host
but run exactly `diffmonger-zfs receive R=<mirror>`**
(see [Mirroring](mirroring.md)).
A compromised source can still deny service:
fill the mirror's queue, send a forged high node that legitimate nodes can no longer get above,
or fill the mirror's disk.
Each stops new nodes from being ingested, and loses nothing the mirror already holds.
Nodes not yet sent when the source was compromised are not protected.

Two rules complete the model:
**no passphrase is ever typed on the source** (nor on the mirror host),
and **the mirror host is never administered from the source**.
Everything that needs a passphrase (restoring, exporting) is done on another machine,
and changes no repository.
What breaking either rule costs is set out in [When a rule is broken](#when-a-rule-is-broken).

### When a rule is broken

Either rule may be given up where a less robust threat model is acceptable.
This is what is then lost if the machine concerned is, or later becomes, compromised:

- **A passphrase typed on the source.**
  The attacker has the repository's secret.
  It can decrypt every node of every copy that it obtains.
  It can also give proof of authorisation,
  so it can add a key slot of its own and retire every other one, on every mirror.
  The mirrors' nodes survive,
  but only a copy of a key slot kept outside every repository then opens them
  (`restore`'s `keyslot-file=`).
  Recovery is from a mirror, with such a copy,
  by export to a new repository with a new repository key
  (see [If it may have become known](recovery.md#if-it-may-have-become-known)).
- **The mirror host administered from the source.**
  The attacker controls the mirror host, and with it the mirror and its replicas:
  quarantine protects nothing there.
  What remains is what cannot be reached from the mirror host:
  other mirrors, replicas that it cannot write, and offline copies.

A copy of a key slot kept offline survives both:
no change to any repository can destroy it.

## Zero-trust file storage

Diffmonger runs locally and opens no network connections of its own.
To protect confidentiality, it encrypts repository data
with the [libsodium](https://libsodium.org) library (encryption is on by default).
Each node is encrypted under a key of its own
([XChaCha20-Poly1305](https://en.wikipedia.org/wiki/ChaCha20-Poly1305)),
which is sealed to the repository's public key,
so taking a snapshot needs only the public key, and never a passphrase.
The repository's secret is kept in key slots,
each protected by a passphrase through the memory-hard Argon2id key derivation function.

While all payload data is encrypted,
some limited metadata is not: each node's number and timestamp,
the checksums of its stored data and of its parent's metadata,
and its ZFS snapshot's GUID and name (`diffmonger-<node>-<32 random hex digits>`).
Nor are each key slot's name, comment and date,
the repository's identifier, the parameters it was created with and its public keys,
or the size of any file.
So an attacker with access to both the repository and the ZFS dataset
will be able to verify that the repository relates to the dataset.

Encryption keeps a copy from being read; it does not show who made a node.
The repository's public key is in the repository,
so anyone who can create files in a copy can add a node that decrypts cleanly.
Protection against such nodes comes from the mirror,
which quarantines what it receives on a host that the attacker cannot control,
and from the user's choice of the node to restore.

A repository must be kept on a local filesystem (ext4, XFS, Btrfs, ZFS):
diffmonger relies on atomic renames, on `fsync` being honoured, and on file locks.
FUSE mounts of cloud storage, and some network filesystems, lack these,
and a repository kept there is not safe against interruption.
Such storage holds *replicas*:
copies of a repository (normally a mirror, below) that is kept on a local filesystem.
This concerns where a repository is kept and written to.
Commands that only read a repository (`list-nodes`, `restore`, `verify` and the like)
change nothing in it, so they may be run on one reached through such a mount, sshfs included,
as the [case study](case-study.md) does.
A lock taken through the mount may not reach the machine that holds the repository, however,
so a command that changes the repository there meanwhile can cause the read to fail.

## Resilience to brute-force attacks

To provide defence against brute-force attacks, diffmonger:

i) uses a memory-hard key derivation function, Argon2id,
   whose cost is chosen for each key slot (`opslimit=`, `memlimit=`),
ii) supports several key slots, each under its own passphrase,
   added and retired without a passphrase being typed on the source, and
iii) lets a passphrase have an additional part beside the typed one:
   a hardware security token's answer
   (see [Hardware security tokens](#hardware-security-tokens))
   or a key file
   (see [Key files](#key-files)).

A key slot is part of every copy of the repository,
so whoever holds a copy can try passphrases on it for as long as they like.
Retiring a key slot removes it from the repository and from its mirrors,
and not from a copy of the repository that someone already has:
if a passphrase may have become known,
the history is exported to a new repository with a new repository key
(see [If it may have become known](recovery.md#if-it-may-have-become-known)).
Nor does retiring a key slot affect copies of the key slot itself, kept outside the repository.
With its passphrase, such a copy still opens the repository;
and even without it, whoever finds the copy can import it into a mirror
that never held the key slot, such as one created after it was retired.
The copies should therefore be destroyed when the key slot is retired.

### Hardware security tokens

With `additional-passphrase-cmd=<command> [=<argument> ...]`,
the command is given the key slot's challenge on its standard input
(a hash of the slot's salt, different for every slot),
and what it writes on its standard output is the passphrase's additional part.
A command that asks a hardware [security token](https://en.wikipedia.org/wiki/Security_token)
for an [HMAC](https://en.wikipedia.org/wiki/HMAC) of the challenge
makes the token a second factor:
without it the slot cannot be opened, even with the passphrase,
and every guess at the passphrase needs the token.
The typed part can also be read rather than typed, with `passphrase-fd=<descriptor or file>`.

### Key files

Where a hardware security token is not available,
a key file may be created and stored on an external information storage device
(USB stick, QR code, pen and paper, etc)
and given as the additional part with `additional-passphrase-fd=<descriptor or file>`.
Argon2id is given both parts, the typed one first.
Without the key file,
the slot cannot be opened.
However, unlike with a hardware security token,
if the attacker gains access to the key file, then they are able to perform an offline
brute force attack on the passphrase without being forced through the bottleneck of
a security token.
Therefore, use of a hardware security token is preferred if at all possible.

## Resilience to quantum computers

Confidentiality is meant to hold against someone who copies a repository today
and has a large quantum computer later.
Each node's key is sealed to the repository's public key with X-Wing,
which combines X25519 with the post-quantum ML-KEM-768,
and gives up the key only if both are broken;
everything else that confidentiality rests on is symmetric encryption or a hash.

The proof of authorisation that a key slot carries is not protected in this way:
it is an Ed25519 signature, which such a computer could forge.
A key slot planted with a forged signature opens nothing and retires nothing.
It can delay or stop a restore that tries the repository's own key slots,
and not one that is given a key slot's file (`restore`'s `keyslot-file=`).
Nothing is gained by collecting signatures in advance.
