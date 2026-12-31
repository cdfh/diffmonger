#ifndef DIFFMONGER_REPOSITORY_STRUCTURE_HPP
#define DIFFMONGER_REPOSITORY_STRUCTURE_HPP

#include "Formats.hpp"
#include "RepositoryLock.hpp"
#include "Node.hpp"
#include "NodeUtil.hpp"
#include "BackendDriver.hpp"

#include <diffmonger/util/FdOwner.hpp>
#include <diffmonger/util/Uuid.hpp>

#include <array>
#include <filesystem>
#include <string>
#include <vector>
#include <memory>
#include <optional>
#include <span>
#include <expected>
#include <functional>
#include <utility>

namespace diffmonger {


/**
 * The checksum that ends the id file of entry ({concept:file-checksum}),
 * which its children hold ({concept:id-chain}). Every id read has decoded
 * exactly, so its record is its encoding.
 */
NodeEntry::IdChecksum idChecksum(NodeEntry const &entry);

/**
 * Abstraction around the diffmonger repository directory.
 *
 * The diffmonger repository must satisfy the following constraint:
 *
 *   - The Fenwick path (including the root) for the most recent trusted node
 *     (as represented in the current breadcrumb) must exist.
 */
class RepositoryStructure
{
public:

    /** A node's timestamp (Formats.hpp). */
    using timestamp_t = diffmonger::timestamp_t;

    /**
     * A node being built in temporary-snapshot/ (design.md §4.2): its blob,
     * created empty and open for writing. Only emptyTemporarySnapshot()
     * makes one, so a node is always built in a scratch emptied first, and
     * only commit() takes one. Nothing is cleaned up if it is dropped: the
     * next emptying discards whatever is left, after a failure as after a
     * power loss.
     */
    class Scratch
    {
    public:
        FdOwner const &blob() const { return blobFd; }

    private:
        friend class RepositoryStructure;
        explicit Scratch(FdOwner blob) : blobFd(std::move(blob)) {}
        FdOwner blobFd;
    };

    /**
     * Writes nodeEntry as the node's id and commits the node by renaming
     * temporary-snapshot/ to snapshots/<node>/, durably (design.md §4.2,
     * §4.4): the commit point. The blob is made durable through scratch's
     * descriptor first, so whatever was written through it, or through a
     * copy of it, is. Nothing else: the breadcrumb is written when the node
     * is finished (§8.1). Interrupted before the rename, it leaves only
     * scratch, which the next use discards. The timestamp must not be below
     * the newest node's (invariant R11).
     */
    void commit(Scratch scratch, NodeEntry const &nodeEntry);

    /**
     * Node's id, read and decoded. Throws std::runtime_error if it cannot
     * be read, does not decode, or names another node (design.md §3.2).
     */
    NodeEntry readNodeEntry(Node node) const;

    /**
     * Whether entry, of a node here or about to be, belongs with its Fenwick
     * parent here ({concept:id-chain}, design.md §3.2): whether the parent's
     * id, which must be present, ends with the checksum entry holds. True of
     * node 0. Throws as readNodeEntry() does if the parent's id cannot be
     * read.
     */
    bool belongsWithParent(NodeEntry const &entry) const;

    /**
     * keys/public (cryptographic-design.md §2), or none if the repository has
     * none. Throws CorruptRepository unless it is exactly its 1248 bytes.
     */
    std::optional<PublicKeys> readPublicKeys() const;

    /**
     * keys/public, which a repository with encryption enabled must have:
     * without it the repository is corrupt (cryptographic-design.md §5.2),
     * and CorruptRepository is thrown.
     */
    PublicKeys requirePublicKeys() const;

    /**
     * The fingerprints naming entries of keys/, in increasing order. keys/ is
     * listed to the end; names other than public and a fingerprint's text (9
     * characters, lower case) are ignored (cryptographic-design.md §2).
     */
    std::vector<Fingerprint> listKeyEntries() const;

    /**
     * The entry keys/<fingerprint>, a slot or a tombstone. Throws
     * std::runtime_error if it does not parse; what that means is the
     * caller's (restore skips it, with a warning).
     */
    KeyEntry readKeyEntry(Fingerprint const &fingerprint) const;

    /**
     * keys/<fingerprint>, joined to the repository's path as given (so
     * relative when it is).
     */
    std::filesystem::path keyEntryPath(Fingerprint const &fingerprint) const;

    /** Whether keys/<fingerprint> exists, whatever it holds. */
    bool keyEntryExists(Fingerprint const &fingerprint) const;

    /**
     * Writes entry to keys/<fingerprint> by a scratch write through
     * temporary-file/ (design.md §9.2), durably (§4.4): a new slot, or a
     * tombstone whose rename replaces its slot. Before the rename the file
     * is as it was; after it, complete. Whether the entry may be written is
     * the caller's to have checked (cryptographic-design.md §4).
     */
    void writeKeyEntry(Fingerprint const &fingerprint, KeyEntry const &entry);

    /**
     * The repository's initargs: the grammar identifier and the arguments,
     * guaranteed non-empty. Throws std::runtime_error on a mirror with no
     * source yet (no initargs, R13), which has none of its own.
     */
    InitArgs const &getInitArgs() const;

    /**
     * A mirror's receive completing its identity (design.md §9.2 step 2),
     * each file by a scratch write, durably, in the order of creation
     * ({concept:initiation-order}, §4.9): repository-uuid and keys/public
     * (if given), each only if the mirror lacks it, then initargs. The
     * mirror must have no source yet. The caller has checked that
     * repositoryUuid and publicKeys are the mirror's where it has them,
     * that initargs parse, and that publicKeys is given exactly when they
     * enable encryption.
     */
    void adoptSource(InitArgs const &initArgs, std::optional<PublicKeys> const &publicKeys,
                     Uuid const &repositoryUuid);

    /** Whether mirror-config exists, whatever it holds (design.md §3.5). */
    bool hasMirrorConfig() const;

    /**
     * The content of mirror-config: the grammar identifier and the stored
     * arguments, unparsed (design.md §3.5). Throws std::runtime_error if it
     * does not exist or is malformed.
     */
    MirrorConfig readMirrorConfig() const;

    /**
     * Replaces mirror-config whole by a scratch write through
     * temporary-file/ (design.md §8.11, §9.2), durably (§4.4). The caller
     * has checked the arguments, and that the file exists.
     */
    void writeMirrorConfig(MirrorConfig const &mirrorConfig);


    /**
     * The content of breadcrumb/cur, or nothing before the first breadcrumb
     * write (design.md §3.4, R12). The breadcrumb records which nodes are
     * trusted, its head (untrusted_begin - 1) and the head's alive-after
     * set, and the time from which quarantine counts (§5.1). snapshot writes
     * it as it finishes each node (§8.1); on a mirror the pruning routine
     * writes it when HEAD moves (§6). It cannot be worked out again from
     * snapshots/: once a node is pruned, a sender may offer a forged node
     * under its number (design-rationale.md, "Why the breadcrumb is
     * authoritative").
     */
    std::optional<Breadcrumb> const &getBreadcrumb() const;

    /**
     * Writes breadcrumb/cur, durably (design.md §3.4). The caller must already
     * have made durable whatever the new breadcrumb depends on: its head,
     * present with its whole Fenwick path (§4.4). Draws the new tag
     * ({concept:breadcrumb-tag}) here, so that no caller can choose one, or
     * forget it.
     */
    void writeBreadcrumb(Breadcrumb const &breadcrumb);

    /**
     * The tag that the backend snapshot of the next node made carries in its
     * name (design.md §3.2, {concept:breadcrumb-tag}): that of the breadcrumb
     * in place, or, before there is one, the repository's uuid. A snapshot
     * or a node under it was made since the breadcrumb was written, so by
     * this repository, and by a run that did not finish (§8.1).
     */
    Uuid nextNodeTag() const;

    bool nodeExists(Node const node) const;

    /**
     * Every node directory in snapshots/, whatever the breadcrumb says.
     * Entries whose names are not canonical decimal, or are above
     * tree::max_node, are ignored (design.md §2, §5.2).
     */
    NodeSet listNodeDirectories() const;

    /**
     * Empties temporary-snapshot/ completely (creating it if absent; design.md
     * §2, §8.1 step 5), and starts a node there: its blob, created empty.
     */
    Scratch emptyTemporarySnapshot();

    /**
     * Removes temporary-snapshot/ and pending-deletion/, with whatever they
     * hold: neither is ever part of the repository's meaning, and the next
     * use of each discards it, unread, anyway (design.md §4.3). For what
     * writes the breadcrumb before it deletes, the pruning routine (§6) and
     * discard (§8.16), before that write: what an ingestion that ran out of
     * space left of a blob, or a killed deletion of a node, would otherwise
     * keep, on a full filesystem, the space that the breadcrumb needs, and
     * nothing could be deleted to free any.
     */
    void discardScratch();

    /**
     * Creates incomplete-repository, which must not exist (O_EXCL), and makes
     * it durable: the file, then the repository root's entry for it
     * (design.md §4.4). Only snapshot-import of node 0 calls this.
     */
    void createIncompleteRepository(IncompleteRepository const &incompleteRepository);

    /**
     * The content of incomplete-repository, or nullopt if it does not exist.
     * Throws if it exists but cannot be read or parsed.
     */
    std::optional<IncompleteRepository> tryReadIncompleteRepository() const;

    /**
     * Removes incomplete-repository, durably (an fsync of the repository
     * root). Only snapshot-import of the export's last node calls this.
     */
    void removeIncompleteRepository();

    FdOwner createPayloadFdForReading(Node node) const;

    /**
     * Deletes node, which must be present, by one rename to pending-deletion/
     * (design.md §4.2), durably. Nothing else: destroying a source's backend
     * snapshot first is the caller's (§8.1).
     */
    void deleteNode(Node node);

    /**
     * The content of repository-uuid (design.md §3.1). It ties a mirror to
     * its source (§4.9, §8.9), and is node 0's tag (nextNodeTag()).
     */
    Uuid getRepositoryUuid() const;

    /**
     * Whether repository-uuid exists: in a mirror, whether it is tied to
     * its source (design.md §4.9).
     */
    bool hasRepositoryUuid() const;

    /**
     * Makes durable every node's arrival and departure, whatever run made it:
     * an fsync of snapshots/ and of the repository. For send, before it reads
     * the nodes: what a mirror has been sent, no power loss may take from
     * its sender (design.md §4.4, §8.9). Changes nothing, and is allowed on a
     * repository that can only be read.
     */
    void syncNodes() const;

    /**
     * Throws CorruptRepository unless what init and init-mirror create for
     * every repository is there (design.md §2): the directories snapshots/,
     * keys/ and breadcrumb/. For
     * verify (§8.15); every other command meets their absence where it
     * needs them, one that may write as it opens the repository
     * (syncDirectories()).
     */
    void checkLayout() const;

    /**
     * Whether initargs exist: in a mirror, whether it has a source, its
     * identity complete (design.md §4.9, R13).
     */
    bool hasSource() const;

    /**
     * The repository lock, held for this instance's lifetime (empty with
     * Locking::nolock). Passed to the
     * BackendDriver methods that start processes, which alone keep it across
     * exec (design.md §4.1).
     */
    RepositoryLock const &getLock() const;

    // Conflicted about exposing this.
    // It should never be used to by-pass RepositoryStructure,
    // but it's useful for printing debugging messages, etc.
    std::filesystem::path const &getRepository() const;

    RepositoryStructure() = delete;
    RepositoryStructure(RepositoryStructure const &) = delete;
    RepositoryStructure(RepositoryStructure &&) = default;

    /**
     * Who is opening the repository. Every command refuses a repository
     * holding incomplete-repository except snapshot-import (design.md §4.6);
     * snapshot and snapshot-import, which add nodes by other means than
     * receive, refuse one holding mirror-config (§4.8).
     */
    enum class OpenFor { ordinaryCommand, snapshot, snapshotImport };

    /**
     * How a command may use the repository it opens (design.md §4.1): reading
     * if it never changes it, writing if it may.
     */
    enum class Access { reading, writing };

    /**
     * Whether the repository is locked (design.md §4.1). nolock is the
     * user's assertion, given as nolock=true or nolock=even-when-writing,
     * that nothing else uses the repository meanwhile; the caller sees to
     * which value a command accepts.
     */
    enum class Locking { lock, nolock };

    /**
     * Constructor.
     * Only a single RepositoryStructure instance should exist at any point in time
     * for a given repository.
     * First of all, refuses a directory whose diffmonger-version is missing or
     * does not hold this build's protocol version, before taking the lock or
     * touching anything (design.md §4.0). Then, unless locking is
     * Locking::nolock, takes the lock, an exclusive flock on the repository
     * directory opened read-only (§4.1), waiting for any holder, and calling
     * sayWaiting first, once, if there is one, never otherwise; with
     * Locking::nolock, nothing is locked.
     * Then refuses a repository holding incomplete-repository
     * unless openFor is OpenFor::snapshotImport (design.md §4.6); then, for
     * snapshot and snapshot-import, one holding mirror-config (§4.8). Then,
     * for Access::writing, makes durable whatever a run killed before its
     * fsync renamed (syncDirectories()), so that the command can build on all
     * that it finds. Reads initargs if the file exists (in a mirror with no
     * source yet it does not, R13), and the breadcrumb.
     */
    RepositoryStructure(std::filesystem::path const &repository,
                        Access access,
                        OpenFor openFor,
                        Locking locking,
                        std::function<void()> const &sayWaiting);

    RepositoryStructure &operator=(RepositoryStructure const &) = delete;
    RepositoryStructure &operator=(RepositoryStructure &&) = default;

    ~RepositoryStructure();

    /**
     * init (design.md §8.6): diffmonger-version records this build's protocol
     * version and driver (§3.1). With key (encryption enabled;
     * checked valid by the caller), writes keys/public and the first slot
     * before diffmonger-version (cryptographic-design.md §5.1).
     */
    static void createRepository(std::filesystem::path const &repository_path,
                                 InitArgs const &initArgs,
                                 RepositoryKey const *key);

    /**
     * init-mirror (design.md §8.7): the layout init makes, without
     * repository-uuid, initargs or keys, and with mirror-config, whose
     * arguments the caller has checked.
     */
    static void createMirror(std::filesystem::path const &repository_path,
                             MirrorConfig const &mirrorConfig);

protected:
    std::filesystem::path pathForNode(Node const node) const;

    /**
     * A scratch write (design.md §9.2) of a record, with its checksum
     * ({concept:file-checksum}), to relative, a path within the repository.
     */
    void scratchWrite(std::filesystem::path const &relative, std::span<std::byte const> record);
private:
    /**
     * Makes durable every rename by which an entry of the repository has come
     * or gone (design.md §4.4): an fsync of each directory that such renames
     * change. A run killed between a rename and its fsync leaves one that the
     * next run sees and a power loss can undo. Every run syncs each of its
     * renames before the next, so there is at most one, and the order of these
     * fsyncs does not matter.
     */
    void syncDirectories() const;

    /**
     * The repository directory, opened read-only, on which an exclusive
     * flock is held (design.md §4.1), for as long as the fd is open; empty
     * with Locking::nolock. The lock is exclusive, readers included:
     * overlapping readers would add complexity for an exceedingly rare use.
     */
    RepositoryLock lock;
    std::filesystem::path repository;
    /**
     * None in a mirror with no source yet (R13). Read whenever the file
     * exists, which it does only complete (design.md §4.9).
     */
    std::optional<InitArgs> initArgs;
    std::optional<Breadcrumb> breadcrumb;
    std::optional<Uuid> breadcrumbTag; // present exactly when breadcrumb is
};



}

#endif
