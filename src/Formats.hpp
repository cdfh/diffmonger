#ifndef DIFFMONGER_FORMATS_HPP
#define DIFFMONGER_FORMATS_HPP

/*
 * Every encoding diffmonger defines (design.md §3, "Where a format is
 * defined"): each record's type, its codec, and a comment giving its fields
 * in design.md §3's types. The codec defines the bytes; design.md keeps what
 * each field means, its bounds and what is refused.
 *
 * Free of I/O and of cryptography. Each record is read whole, with
 * serialisation::decodeExactly(), which refuses anything left over; nothing
 * here trusts a length it has read for an allocation (Serialisation.hpp).
 * An encoding private to a backend driver (for ZFS, the snapshot identifier)
 * is the driver's, and is carried here as opaque bytes.
 */

#include "FileChecksum.hpp"
#include "Node.hpp"

#include <diffmonger/util/Serialisation.hpp>
#include <diffmonger/util/Uuid.hpp>
#include <diffmonger/util/array.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <stdexcept>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>
#include <vector>

namespace diffmonger {

/**
 * A node's timestamp, and the breadcrumb's A: nanoseconds since the Unix
 * epoch, an i64 (design.md §3.2, §3.4). The epoch of sys_time is defined by
 * the standard ([time.clock.system.overview]: Unix time), so it is not
 * implementation defined.
 */
using timestamp_t = std::chrono::sys_time<std::chrono::nanoseconds>;
static_assert(std::is_same_v<timestamp_t::rep, int64_t>);

/**
 * How a timestamp is shown to people (list-nodes, messages), never read
 * back: ISO 8601 in UTC, to the second, as 2026-11-30T19:27:08Z.
 */
inline std::string show_timestamp(timestamp_t const t)
{
    return std::format("{:%Y-%m-%dT%H:%M:%SZ}",
                       std::chrono::floor<std::chrono::seconds>(t));
}

/**
 * The protocol this build follows (design.md §3.1),
 * 7f322153-359e-40e3-a973-424d52197d12, first in diffmonger-version. A
 * change to the protocol gets a new UUID. Nothing else is accepted.
 */
constexpr Uuid protocolVersion{
    make_array_cast<std::byte>(0x7f,0x32,0x21,0x53,0x35,0x9e,0x40,0xe3,
                               0xa9,0x73,0x42,0x4d,0x52,0x19,0x7d,0x12)};

/**
 * `diffmonger-version` (design.md §3.1, §4.0), 32 bytes, which are also the
 * first bytes of each end of the stream between send and receive (§9.6):
 *
 *   uuid  the protocol version, protocolVersion in this build
 *   uuid  the backend driver's identifier (DriverIdentity, Driver.hpp)
 */
struct RepositoryVersion
{
    static constexpr size_t size = 2*Uuid::size;

    Uuid protocol;
    Uuid driver;

    bool operator==(RepositoryVersion const &) const = default;
};

/**
 * A backend's snapshot identifier, in the driver's own encoding
 * (BackendDriver::SnapshotId::encoded()). Opaque here.
 */
struct EncodedSnapshotId
{
    std::vector<std::byte> bytes;
    auto operator<=>(EncodedSnapshotId const &) const = default;
};

/**
 * `snapshots/<node>/id` (design.md §3.2):
 *
 *   u64       node
 *   i64       timestamp, ts(node)
 *   bytes     the backend's snapshot identifier
 *   bytes     the backend's version text ({concept:backend-version}), what
 *             the backend said of itself when the node was made: at most
 *             maxBackendVersionSize bytes of text, as they are without
 *             encryption; with it, encrypted in one piece, the text and then
 *             a tag of backendVersionTagSize bytes (keys::sealSessionKey(),
 *             Keys.hpp). Longer, or with encryption shorter than its tag,
 *             is refused
 *   optional(bytes[1120])
 *             the node's session key sealed to the sealing public key,
 *             present exactly when encryption is enabled
 *             (cryptographic-design.md §2); so id decodes without initargs,
 *             and a command that needs the key refuses an id that disagrees
 *             with them
 *   bytes[32] the checksum of blob
 *   optional(bytes[16])
 *             the checksum that ends the id of the node's Fenwick parent, the
 *             version of it this node was made from ({concept:id-chain}):
 *             present exactly when node is not node 0, or refused
 *
 * Whether node is the number of its directory is the reader's check
 * (RepositoryStructure), since the bytes alone cannot say.
 */
struct NodeEntry
{
    /**
     * The ciphertext of the X-Wing encapsulation whose shared secret is the
     * 32-byte session key (keys::sealSessionKey(), Keys.hpp): 1120 bytes.
     */
    using SealedSessionKey = std::array<std::byte, 1120>;

    /**
     * BLAKE2b, 32 bytes, of blob exactly as stored, so of the ciphertext
     * with encryption (design.md §3.2). Computed as the blob is written
     * (BlobWriter).
     */
    using BlobChecksum = std::array<std::byte, 32>;

    /** The checksum that ends an id file ({concept:file-checksum}). */
    using IdChecksum = Checksum<fileChecksumSize>;

    /**
     * The most a backend's version text may hold, 64 KiB (design.md §3.2):
     * ample for what a backend says of itself, and small beside a message of
     * the stream, which carries the whole id (streamMessageMaxSize). A
     * mirror may hold a million ids that a compromised sender wrote (§9.3),
     * so no reading command keeps the text of more than one node at a time.
     */
    static constexpr size_t maxBackendVersionSize = 1 << 16;

    /** What encryption adds to the text: its tag (Keys.cpp asserts it). */
    static constexpr size_t backendVersionTagSize = 16;

    Node node;
    timestamp_t timestamp;
    EncodedSnapshotId snapshotId;
    std::vector<std::byte> backendVersion;
    std::optional<SealedSessionKey> sealedSessionKey;
    BlobChecksum checksum;
    std::optional<IdChecksum> parentIdChecksum;

    auto operator<=>(NodeEntry const &) const = default;
};

/**
 * `initargs` (design.md §3.1):
 *
 *   uuid         the core's argument grammar's identifier
 *   uuid         the driver's argument grammar's identifier
 *   list(bytes)  the arguments given to init, as on the command line
 */
struct InitArgs
{
    Uuid grammar;
    Uuid driverGrammar;
    std::vector<std::string> arguments;

    bool operator==(InitArgs const &) const = default;
};

/**
 * `mirror-config` (design.md §3.5):
 *
 *   uuid         the core's argument grammar's identifier
 *   list(bytes)  the arguments given to init-mirror or set-mirror-config,
 *                as on the command line
 */
struct MirrorConfig
{
    Uuid grammar;
    std::vector<std::string> arguments;

    bool operator==(MirrorConfig const &) const = default;
};

/**
 * What the breadcrumb says of the nodes (design.md §3.4), as discovery reads
 * and computes it. `breadcrumb/cur` holds it with a tag: TaggedBreadcrumb.
 */
struct Breadcrumb
{
    /**
     * One more than the breadcrumb head L.
     *
     * The head L is the newest trusted node (design.md §1): the trusted
     * nodes are L and its alive-after set, and L is always present with its
     * whole Fenwick path (invariant R5). It is not always the largest node
     * present: nodes above it may be present but not yet trusted (on a
     * mirror, any number waiting in quarantine; in a source, L + 1 between
     * a snapshot's commit and its breadcrumb write, §8.1).
     *
     * untrusted_begin is the lowest node number that is not trusted. In a
     * source it is also the number of the next node snapshot creates,
     * unless an interrupted snapshot has already committed that node.
     */
    Node untrusted_begin;
    /**
     * A: the time from which quarantine counts (design.md §5.1).
     * Never decreases from one breadcrumb to the next (invariant R3).
     */
    timestamp_t last_trusted_node_authorised_at;

    /**
     * The breadcrumb head L = untrusted_begin - 1. With untrusted_begin 0,
     * Node's constructor refuses the result, which wraps to 2^64 − 1.
     */
    Node head() const { return Node{untrusted_begin.value - 1}; }

    bool operator==(Breadcrumb const &) const = default;
};

/**
 * `breadcrumb/cur` (design.md §3.4), 32 bytes:
 *
 *   u64        untrusted_begin, one more than the breadcrumb head L
 *   i64        A, the time from which quarantine counts (§5.1)
 *   bytes[16]  the tag, random and new at every write
 *              ({concept:breadcrumb-tag}), which the next node's backend
 *              snapshot carries in its name (§3.2)
 *
 * An untrusted_begin of 0 decodes, and names no head (head() refuses it,
 * since 0 − 1 is no Node); the repository's reader treats it as corruption.
 */
struct TaggedBreadcrumb
{
    static constexpr size_t encodedSize = 32;

    Breadcrumb breadcrumb;
    Uuid tag;

    bool operator==(TaggedBreadcrumb const &) const = default;
};

/**
 * The node after the breadcrumb head: L + 1, or node 0 with no breadcrumb,
 * as a source counts before its first node is finished (design.md §8.1)
 * and a mirror counts the nodes waiting against its limit (§9.3).
 */
inline Node node_after_head(std::optional<Breadcrumb> const &breadcrumb)
{
    return breadcrumb ? breadcrumb->untrusted_begin : Node::initial_value();
}

/**
 * `incomplete-repository` (design.md §3.6):
 *
 *   u64    the node N the export runs up to
 *   bytes  the dataset import receives into, there only for messages
 */
struct IncompleteRepository
{
    Node last;
    std::string dataset;

    bool operator==(IncompleteRepository const &) const = default;
};

/**
 * The export header (design.md §8.5, {concept:import-receives}), a message
 * of at most maxSize bytes, one before each node's backend stream:
 *
 *   uuid   the export protocol's identifier, protocol
 *   uuid   the exporting repository's driver's identifier (design.md §8.5)
 *   u64    the node N the export runs up to
 *   u64    the node
 *   i64    its timestamp
 *   bytes  its backend identifier, from its id in the exporting repository
 *
 * Refused: another protocol identifier (so that different versions at the
 * two ends fail at the first node; a new identifier whenever the header
 * changes, and a copy-based import, streaming something else, gets its own),
 * and a node above N. The driver's identifier is the importer's to check:
 * only its own driver's stream and identifier can be imported.
 */
struct ExportHeader
{
    // c3a7b8d3-695f-4c9a-a5b2-7512132188d4.
    static constexpr Uuid protocol{
        make_array_cast<std::byte>(0xc3,0xa7,0xb8,0xd3,0x69,0x5f,0x4c,0x9a,
                                   0xa5,0xb2,0x75,0x12,0x13,0x21,0x88,0xd4)};

    /**
     * Larger than any header (an encoded ZFS identifier is about 100
     * bytes); a length above it is garbage.
     */
    static constexpr serialisation::DefaultSize maxSize = 4096;

    /**
     * The exporting repository's driver (DriverIdentity::identifier), which
     * names what the stream and snapshotId are.
     */
    Uuid driver;

    /**
     * The node the export runs up to (its N). Import of node 0 records it in
     * incomplete-repository, later imports check it against the file, and the
     * import of N removes the file (design.md §8.5).
     */
    Node last;

    Node node;
    timestamp_t timestamp;

    /**
     * The node's backend identifier in the exporting repository. Import gives
     * it to the backend to compute the identifier the receive will produce
     * (BackendDriver::expectedImport()). Unverified: it names a snapshot in
     * the exporting repository's dataset.
     */
    EncodedSnapshotId snapshotId;

    bool operator==(ExportHeader const &) const = default;
};

/*
 * Keys (cryptographic-design.md §2). The records only; what is hashed,
 * signed and encrypted, and how, is src/Keys.hpp's.
 */

/**
 * `keys/public`, 1248 bytes:
 *
 *   bytes[1216]  the sealing public key (X-Wing)
 *   bytes[32]    the signing public key (Ed25519)
 */
struct PublicKeys
{
    static constexpr size_t encodedSize = 1216 + 32;

    std::array<std::byte, 1216> seal;
    std::array<std::byte, 32> sign;

    bool operator==(PublicKeys const &) const = default;
};

/**
 * Argon2id's memory limit as a sheet stores it, in one byte `mmmeeeee`:
 * (8 + m) × 2^e KiB, m the top three bits and e the bottom five. Every
 * value has one encoding and is a whole number of KiB, from 8 KiB to
 * 15 × 2^28 KiB; a byte with e > 28, which would exceed libsodium's
 * maximum of 2^32 − 1 KiB, is refused (cryptographic-design.md §2).
 */
namespace memory_byte {

constexpr uint8_t max_exponent = 28;
constexpr uint64_t min_kib = 8;
constexpr uint64_t max_kib = uint64_t{15} << max_exponent;

constexpr bool valid(uint8_t const byte) { return (byte & 0x1f) <= max_exponent; }

/** The memory, in KiB, that a valid byte stands for. */
constexpr uint64_t kib(uint8_t const byte)
{
    if (!valid(byte))
        throw std::runtime_error("Argon2id memory byte " + std::to_string(byte)
                                 + " is above the largest, 15 × 2^28 KiB");
    return (8 + uint64_t{byte}/32) << (byte & 0x1f);
}

/** The byte for exactly kibs KiB, if there is one. */
constexpr std::optional<uint8_t> encode(uint64_t const kibs)
{
    for (uint8_t e = 0; e <= max_exponent; ++e)
        if (kibs >> e >= 8 && kibs >> e <= 15 && (kibs >> e) << e == kibs)
            return static_cast<uint8_t>(((kibs >> e) - 8)*32 + e);
    return std::nullopt;
}

}

/**
 * A sheet (cryptographic-design.md §2), 67 bytes: the repository secret
 * protected by one passphrase, the part of a key slot that opens a
 * repository. It is never a file of its own.
 *
 *   u8         kind: 1, the only kind; any other is refused
 *   u8         Argon2id operations limit, 1 to 255
 *   u8         Argon2id memory limit (memory_byte)
 *   bytes[16]  salt
 *   bytes[48]  the secret, encrypted, with its tag
 *
 * The first three fields are the associated data of the encryption.
 */
struct Sheet
{
    static constexpr uint8_t kind = 1;
    static constexpr size_t encodedSize = 67;

    uint8_t opslimit;
    uint8_t memory;
    std::array<std::byte, 16> salt;
    std::array<std::byte, 48> encryptedSecret;

    bool operator==(Sheet const &) const = default;
};

/**
 * The 45-bit fingerprint of a sheet: the first 45 bits of its hash
 * (Keys.hpp), held as the first 6 bytes with the last 3 bits clear.
 * Written as 9 characters of Crockford's base32 in lower case, most
 * significant bit first; it names the sheet's slot in keys/. Nothing secret
 * is computed from it (cryptographic-design.md §2).
 */
struct Fingerprint
{
    std::array<std::byte, 6> bytes;

    /** Crockford's base32, in lower case. */
    static constexpr std::string_view alphabet = "0123456789abcdefghjkmnpqrstvwxyz";

    auto operator<=>(Fingerprint const &) const = default;

    /** Whether the last 3 bits, which are not part of it, are clear. */
    bool canonical() const { return (std::to_integer<unsigned>(bytes[5]) & 7) == 0; }

    std::string text() const
    {
        uint64_t v = 0;
        for (auto const b: bytes)
            v = v << 8 | std::to_integer<uint64_t>(b);
        v >>= 3;
        std::string out(9, '0');
        for (int i = 8; i >= 0; --i, v >>= 5)
            out[i] = alphabet[v & 31];
        return out;
    }

    /**
     * Either case is accepted. Anything but 9 of Crockford's 32 symbols is
     * refused; none is mapped to another (I, L, O and U are refused).
     */
    static Fingerprint parse(std::string_view const text)
    {
        auto const refuse =
            [&] { return std::runtime_error("Not a fingerprint (9 characters of "
                                            "Crockford's base32): " + std::string(text)); };
        if (text.size() != 9)
            throw refuse();
        uint64_t v = 0;
        for (char const c: text)
        {
            char const lower = c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
            auto const i = alphabet.find(lower);
            if (i == std::string_view::npos)
                throw refuse();
            v = v << 5 | i;
        }
        v <<= 3;
        Fingerprint out;
        for (int i = 5; i >= 0; --i, v >>= 8)
            out.bytes[i] = static_cast<std::byte>(v & 0xff);
        return out;
    }
};

/**
 * A slot's name: 1 to 64 bytes of a–z 0–9 . _ - (cryptographic-design.md
 * §2).
 */
inline bool validSlotName(std::string_view const name)
{
    if (name.empty() || name.size() > 64)
        return false;
    for (char const c: name)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')
              || c == '.' || c == '_' || c == '-'))
            return false;
    return true;
}

/**
 * A slot's comment as a slot may hold it: at most 255 bytes, none an ASCII
 * control character (0x00–0x1F, 0x7F). Wider than validNewSlotComment(), so
 * that accepting more when a slot is made needs no change of format
 * (cryptographic-design.md §2).
 */
inline bool validSlotComment(std::string_view const comment)
{
    if (comment.size() > 255)
        return false;
    for (char const c: comment)
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f)
            return false;
    return true;
}

/** A comment as a command that makes a slot accepts it: printable ASCII. */
inline bool validNewSlotComment(std::string_view const comment)
{
    if (!validSlotComment(comment))
        return false;
    for (char const c: comment)
        if (static_cast<unsigned char>(c) > 0x7e)
            return false;
    return true;
}

/**
 * Text that came from outside, as every command shows it (a slot's
 * comment, a node's snapshot name): each byte outside printable ASCII as
 * \xNN, and a backslash as \\, so that nothing reaches a terminal raw and
 * the escaping cannot be mistaken for the bytes.
 */
inline std::string escapedForDisplay(std::string_view const comment)
{
    static constexpr char hex[] = "0123456789abcdef";
    std::string out;
    for (char const c: comment)
    {
        auto const b = static_cast<unsigned char>(c);
        if (c == '\\')
            out += "\\\\";
        else if (b >= 0x20 && b <= 0x7e)
            out += c;
        else
            out += {'\\', 'x', hex[b >> 4], hex[b & 15]};
    }
    return out;
}

/**
 * A slot's envelope, without its signature (cryptographic-design.md §2):
 *
 *   bytes<u8>  name (validSlotName)
 *   bytes<u8>  comment (validSlotComment; validNewSlotComment when made)
 *   u32        date: the day the slot was made, in days since 1970-01-01
 *   bytes[16]  commitment: the hash of the slot's retirement token
 *
 * Its bytes as encoded here are what the signature covers, after a tag and
 * the sheet's hash (Keys.hpp).
 */
struct SlotEnvelope
{
    std::string name;
    std::string comment;
    uint32_t date;
    std::array<std::byte, 16> commitment;

    bool operator==(SlotEnvelope const &) const = default;
};

/**
 * A key slot, `keys/<fingerprint>` (cryptographic-design.md §2):
 *
 *   Sheet
 *   SlotEnvelope
 *   bytes[64]  the signature (Ed25519)
 *
 * Decoding checks the form only; whether the slot is valid (named by its
 * fingerprint, its signature verifying) is Keys.hpp's.
 */
struct KeySlot
{
    /** The largest slot: a 64-byte name and a 255-byte comment. */
    static constexpr size_t maxEncodedSize = Sheet::encodedSize + 1 + 64 + 1 + 255 + 4 + 16 + 64;

    Sheet sheet;
    SlotEnvelope envelope;
    std::array<std::byte, 64> signature;

    bool operator==(KeySlot const &) const = default;
};

/**
 * A slot's retirement token (Keys.hpp), 16 bytes; also a file of its own,
 * as create-retirement-token writes it and retire-keyslot reads it.
 */
using RetirementToken = std::array<std::byte, 16>;

/**
 * A tombstone, `keys/<fingerprint>` in place of the slot it retired
 * (cryptographic-design.md §2), 17 bytes:
 *
 *   u8         3, which no sheet begins with
 *   bytes[16]  the slot's retirement token
 */
struct Tombstone
{
    static constexpr uint8_t tag = 3;

    RetirementToken token;

    bool operator==(Tombstone const &) const = default;
};

/**
 * An entry of keys/ named by a fingerprint: a slot or a tombstone, told
 * apart by the first byte.
 */
using KeyEntry = std::variant<KeySlot, Tombstone>;

/**
 * The repository key, as create-repository-key writes it and init reads it
 * (cryptographic-design.md §5.1):
 *
 *   PublicKeys
 *   KeySlot    the repository's first slot, which holds the secret
 */
struct RepositoryKey
{
    PublicKeys publicKeys;
    KeySlot slot;

    bool operator==(RepositoryKey const &) const = default;
};

/*
 * The stream between send and receive (design.md §9.6). After the protocol
 * version, unframed, everything but a blob's content is a message of at
 * most streamMessageMaxSize bytes (ioutil::writeSizePrefixedMessage()).
 * Each file is carried as its bytes on disk; receive checks each as
 * design.md §9.2 says.
 */

/** The bound on a message of the stream: 1 MiB. */
constexpr serialisation::DefaultSize streamMessageMaxSize = 1 << 20;

/**
 * The most an id, initargs, mirror-config or incomplete-repository may hold,
 * a larger one being refused unread (design.md §3): a message of the stream.
 * An id or initargs reaches a mirror in one message (§9.6), so none larger
 * can be sent; mirror-config has initargs' format, and incomplete-repository
 * holds a node number and a dataset's name.
 */
constexpr size_t repositoryFileMaxSize = streamMessageMaxSize;

/**
 * receive to send, once, after the protocol version (design.md §9.2 step 1):
 *
 *   optional(uuid)  the mirror's repository-uuid
 *   optional(u64)   its greatest node G, the highest-numbered present node
 */
struct MirrorReport
{
    std::optional<Uuid> repositoryUuid;
    std::optional<Node> greatest;

    bool operator==(MirrorReport const &) const = default;
};

/**
 * An entry of keys/ named by a fingerprint, as send sends it: `bytes[6]`
 * the fingerprint (its last 3 bits clear), then `bytes` the file's
 * content.
 */
struct SentKeyEntry
{
    Fingerprint fingerprint;
    std::vector<std::byte> content;

    bool operator==(SentKeyEntry const &) const = default;
};

/**
 * A node, and which version of it: u64 its number, bytes[16] the checksum
 * that ends its id file, which vouches for its whole Fenwick path
 * ({concept:id-chain}, design.md §3.2).
 */
struct NodeVersion
{
    Node node;
    NodeEntry::IdChecksum idChecksum;

    bool operator==(NodeVersion const &) const = default;
};

/**
 * send to receive, once, after the protocol version (design.md §9.2 steps
 * 2 and 3):
 *
 *   uuid                the sender's repository-uuid
 *   bytes               the content of initargs
 *   optional(bytes)     the content of keys/public
 *   list(SentKeyEntry)  its entries of keys/ named by a fingerprint, in
 *                       strictly increasing order of fingerprint
 *   optional(NodeVersion)
 *                       its newest node, by which the mirror tells a sender
 *                       that is behind it, or has parted from it
 *
 * Refused: a fingerprint that is not 6 bytes with its last 3 bits clear, and
 * fingerprints out of order or repeated.
 */
struct SenderIdentity
{
    Uuid repositoryUuid;
    std::vector<std::byte> initargs;
    std::optional<std::vector<std::byte>> publicKeys;
    std::vector<SentKeyEntry> keyEntries;
    std::optional<NodeVersion> newest;

    bool operator==(SenderIdentity const &) const = default;
};

/**
 * send to receive, once per node and then once more, the end marker
 * (design.md §9.2 steps 4 and 5): `optional` of this, absent for the end
 * marker.
 *
 *   bytes  the content of the node's id
 *   u64    the length of its blob, whose content follows the message
 */
struct SentNode
{
    std::vector<std::byte> id;
    uint64_t blobLength;

    bool operator==(SentNode const &) const = default;
};

namespace serialisation {

template <>
struct Codec<Node>
{
    static void serialise(Serialiser &s, Node const node) { s.serialise(node.value); }
    static Node deserialise(Deserialiser &d) { return Node{d.deserialise<Node::value_t>()}; }
};

template <>
struct Codec<EncodedSnapshotId>
{
    static void serialise(Serialiser &s, EncodedSnapshotId const &x) { s.serialise(x.bytes); }
    static EncodedSnapshotId deserialise(Deserialiser &d)
    { return {d.deserialise<std::vector<std::byte>>()}; }
};

template <>
struct Codec<NodeEntry>
{
    static void serialise(Serialiser &s, NodeEntry const &x)
    {
        s.serialise(x.node)
         .serialise(x.timestamp)
         .serialise(x.snapshotId)
         .serialise(x.backendVersion)
         .serialise(x.sealedSessionKey)
         .serialise(x.checksum)
         .serialise(x.parentIdChecksum);
    }

    static NodeEntry deserialise(Deserialiser &d)
    {
        NodeEntry x;
        d.deserialise(x.node)
         .deserialise(x.timestamp)
         .deserialise(x.snapshotId)
         .deserialise(x.backendVersion)
         .deserialise(x.sealedSessionKey)
         .deserialise(x.checksum)
         .deserialise(x.parentIdChecksum);
        // Whether the text is encrypted follows from the session key, which
        // comes after it, as whether blob is: no field says so again.
        size_t const tag = x.sealedSessionKey ? NodeEntry::backendVersionTagSize : 0;
        if (x.backendVersion.size() < tag)
            throw std::runtime_error("an encrypted backend version shorter than its tag");
        if (x.backendVersion.size() - tag > NodeEntry::maxBackendVersionSize)
            throw std::runtime_error(
                "a backend version of more than "
                + std::to_string(NodeEntry::maxBackendVersionSize) + " bytes");
        if (x.parentIdChecksum.has_value() == x.node.isRoot())
            throw std::runtime_error(
                x.node.isRoot() ? "node 0 with the checksum of a parent's id"
                                : "a node other than 0 with no checksum of its parent's id");
        return x;
    }
};

template <>
struct Codec<RepositoryVersion>
{
    static void serialise(Serialiser &s, RepositoryVersion const &x)
    {
        s.serialise(x.protocol).serialise(x.driver);
    }

    static RepositoryVersion deserialise(Deserialiser &d)
    {
        RepositoryVersion x;
        d.deserialise(x.protocol).deserialise(x.driver);
        return x;
    }
};

template <>
struct Codec<InitArgs>
{
    static void serialise(Serialiser &s, InitArgs const &x)
    {
        s.serialise(x.grammar).serialise(x.driverGrammar).serialise(x.arguments);
    }

    static InitArgs deserialise(Deserialiser &d)
    {
        InitArgs x;
        d.deserialise(x.grammar).deserialise(x.driverGrammar).deserialise(x.arguments);
        return x;
    }
};

template <>
struct Codec<MirrorConfig>
{
    static void serialise(Serialiser &s, MirrorConfig const &x)
    {
        s.serialise(x.grammar).serialise(x.arguments);
    }

    static MirrorConfig deserialise(Deserialiser &d)
    {
        MirrorConfig x;
        d.deserialise(x.grammar).deserialise(x.arguments);
        return x;
    }
};

template <>
struct Codec<TaggedBreadcrumb>
{
    static void serialise(Serialiser &s, TaggedBreadcrumb const &x)
    {
        s.serialise(x.breadcrumb.untrusted_begin)
            .serialise(x.breadcrumb.last_trusted_node_authorised_at)
            .serialise(x.tag);
    }

    static TaggedBreadcrumb deserialise(Deserialiser &d)
    {
        TaggedBreadcrumb x;
        d.deserialise(x.breadcrumb.untrusted_begin)
            .deserialise(x.breadcrumb.last_trusted_node_authorised_at)
            .deserialise(x.tag);
        return x;
    }
};

template <>
struct Codec<IncompleteRepository>
{
    static void serialise(Serialiser &s, IncompleteRepository const &x)
    {
        s.serialise(x.last).serialise(x.dataset);
    }

    static IncompleteRepository deserialise(Deserialiser &d)
    {
        IncompleteRepository x;
        d.deserialise(x.last).deserialise(x.dataset);
        return x;
    }
};

template <>
struct Codec<ExportHeader>
{
    static void serialise(Serialiser &s, ExportHeader const &x)
    {
        s.serialise(ExportHeader::protocol)
         .serialise(x.driver)
         .serialise(x.last)
         .serialise(x.node)
         .serialise(x.timestamp)
         .serialise(x.snapshotId);
    }

    static ExportHeader deserialise(Deserialiser &d)
    {
        if (d.deserialise<Uuid>() != ExportHeader::protocol)
            throw std::runtime_error(
                "unknown export protocol; the two ends must run the same "
                "version of diffmonger");

        ExportHeader x;
        d.deserialise(x.driver)
         .deserialise(x.last)
         .deserialise(x.node)
         .deserialise(x.timestamp)
         .deserialise(x.snapshotId);

        if (x.node > x.last)
            throw std::runtime_error(
                "node " + std::to_string(x.node.value)
                + " is above the export's last node " + std::to_string(x.last.value));
        return x;
    }
};


template <>
struct Codec<PublicKeys>
{
    static void serialise(Serialiser &s, PublicKeys const &x) { s.serialise(x.seal).serialise(x.sign); }
    static PublicKeys deserialise(Deserialiser &d)
    {
        PublicKeys x;
        d.deserialise(x.seal).deserialise(x.sign);
        return x;
    }
};

template <>
struct Codec<Sheet>
{
    static void serialise(Serialiser &s, Sheet const &x)
    {
        s.serialise(Sheet::kind)
         .serialise(x.opslimit)
         .serialise(x.memory)
         .serialise(x.salt)
         .serialise(x.encryptedSecret);
    }

    static Sheet deserialise(Deserialiser &d)
    {
        if (auto const kind = d.deserialise<uint8_t>(); kind != Sheet::kind)
            throw std::runtime_error("Not a key slot (kind " + std::to_string(kind) + ")");
        Sheet x;
        d.deserialise(x.opslimit).deserialise(x.memory);
        if (x.opslimit == 0)
            throw std::runtime_error("Key slot with an Argon2id operations limit of 0");
        (void) memory_byte::kib(x.memory);
        d.deserialise(x.salt).deserialise(x.encryptedSecret);
        return x;
    }
};

template <>
struct Codec<SlotEnvelope>
{
    static void serialise(Serialiser &s, SlotEnvelope const &x)
    {
        check(x);
        s.serialise<std::string, uint8_t>(x.name)
         .serialise<std::string, uint8_t>(x.comment)
         .serialise(x.date)
         .serialise(x.commitment);
    }

    static SlotEnvelope deserialise(Deserialiser &d)
    {
        SlotEnvelope x;
        d.deserialise<std::string, uint8_t>(x.name)
         .deserialise<std::string, uint8_t>(x.comment)
         .deserialise(x.date)
         .deserialise(x.commitment);
        check(x);
        return x;
    }

    static void check(SlotEnvelope const &x)
    {
        if (!validSlotName(x.name))
            throw std::runtime_error("Invalid key slot name (1 to 64 bytes of a-z 0-9 . _ -)");
        if (!validSlotComment(x.comment))
            throw std::runtime_error("Invalid key slot comment (at most 255 bytes, "
                                     "with no control characters)");
    }
};

template <>
struct Codec<KeySlot>
{
    static void serialise(Serialiser &s, KeySlot const &x)
    {
        s.serialise(x.sheet).serialise(x.envelope).serialise(x.signature);
    }

    static KeySlot deserialise(Deserialiser &d)
    {
        KeySlot x;
        d.deserialise(x.sheet).deserialise(x.envelope).deserialise(x.signature);
        return x;
    }
};

template <>
struct Codec<Tombstone>
{
    static void serialise(Serialiser &s, Tombstone const &x)
    {
        s.serialise(Tombstone::tag).serialise(x.token);
    }

    static Tombstone deserialise(Deserialiser &d)
    {
        if (d.deserialise<uint8_t>() != Tombstone::tag)
            throw std::runtime_error("Not a tombstone");
        return Tombstone{d.deserialise<RetirementToken>()};
    }
};

template <>
struct Codec<KeyEntry>
{
    static void serialise(Serialiser &s, KeyEntry const &x)
    {
        std::visit([&] (auto const &entry) { s.serialise(entry); }, x);
    }

    static KeyEntry deserialise(Deserialiser &d)
    {
        // Peeked, not consumed: each codec reads and checks its own first byte.
        Deserialiser peek = d;
        if (peek.deserialise<uint8_t>() == Tombstone::tag)
            return d.deserialise<Tombstone>();
        return d.deserialise<KeySlot>();
    }
};

template <>
struct Codec<MirrorReport>
{
    static void serialise(Serialiser &s, MirrorReport const &x)
    {
        s.serialise(x.repositoryUuid).serialise(x.greatest);
    }

    static MirrorReport deserialise(Deserialiser &d)
    {
        MirrorReport x;
        d.deserialise(x.repositoryUuid).deserialise(x.greatest);
        return x;
    }
};

template <>
struct Codec<SentKeyEntry>
{
    static void serialise(Serialiser &s, SentKeyEntry const &x)
    {
        s.serialise(x.fingerprint.bytes).serialise(x.content);
    }

    static SentKeyEntry deserialise(Deserialiser &d)
    {
        Fingerprint const fingerprint{d.deserialise<std::array<std::byte, 6>>()};
        if (!fingerprint.canonical())
            throw std::runtime_error("A key entry's fingerprint whose last 3 bits are not clear");
        return SentKeyEntry{fingerprint, d.deserialise<std::vector<std::byte>>()};
    }
};

template <>
struct Codec<NodeVersion>
{
    static void serialise(Serialiser &s, NodeVersion const &x)
    {
        s.serialise(x.node).serialise(x.idChecksum);
    }

    static NodeVersion deserialise(Deserialiser &d)
    {
        NodeVersion x;
        d.deserialise(x.node).deserialise(x.idChecksum);
        return x;
    }
};

template <>
struct Codec<SenderIdentity>
{
    static void serialise(Serialiser &s, SenderIdentity const &x)
    {
        s.serialise(x.repositoryUuid)
         .serialise(x.initargs)
         .serialise(x.publicKeys)
         .serialise(x.keyEntries)
         .serialise(x.newest);
    }

    static SenderIdentity deserialise(Deserialiser &d)
    {
        SenderIdentity x;
        d.deserialise(x.repositoryUuid)
         .deserialise(x.initargs)
         .deserialise(x.publicKeys)
         .deserialise(x.keyEntries)
         .deserialise(x.newest);
        for (size_t i = 1; i < x.keyEntries.size(); ++i)
            if (!(x.keyEntries[i - 1].fingerprint < x.keyEntries[i].fingerprint))
                throw std::runtime_error(
                    "Key entries not in strictly increasing order of fingerprint ("
                    + x.keyEntries[i].fingerprint.text() + " after "
                    + x.keyEntries[i - 1].fingerprint.text() + ")");
        return x;
    }
};

template <>
struct Codec<SentNode>
{
    static void serialise(Serialiser &s, SentNode const &x)
    {
        s.serialise(x.id).serialise(x.blobLength);
    }

    static SentNode deserialise(Deserialiser &d)
    {
        SentNode x;
        d.deserialise(x.id).deserialise(x.blobLength);
        return x;
    }
};

template <>
struct Codec<RepositoryKey>
{
    static void serialise(Serialiser &s, RepositoryKey const &x)
    {
        s.serialise(x.publicKeys).serialise(x.slot);
    }
    static RepositoryKey deserialise(Deserialiser &d)
    {
        RepositoryKey x;
        d.deserialise(x.publicKeys).deserialise(x.slot);
        return x;
    }
};

}

}

#endif
