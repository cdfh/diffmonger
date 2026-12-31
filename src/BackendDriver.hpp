#ifndef DIFFMONGER_BACKEND_DRIVER_HPP
#define DIFFMONGER_BACKEND_DRIVER_HPP

#include "Formats.hpp"
#include "Node.hpp"

#include <diffmonger/util/FdOwner.hpp>
#include <diffmonger/util/PidOwner.hpp>

#include "RepositoryLock.hpp"

#include <optional>
#include <string>
#include <vector>
#include <memory>
#include <span>
#include <chrono>
#include <tuple>
#include <cassert>
#include <functional>

namespace diffmonger {

class Uuid;

// Backends: zfs, btrfs, git
class BackendDriver
{
public:
    /**
     * Identifies a snapshot.
     * Some implementations encode integrity-checking information within the SnapshotId,
     * and so to ensure consistent usage, this type is made opaque.
     */
    class SnapshotId
    {
    public:
        /**
         * Serialised representation of a SnapshotId (Formats.hpp). The
         * BackendDriver must be able to verify that it was created by a
         * version of itself that it is compatible with.
         */
        using Encoded = EncodedSnapshotId;

        /**
         * A pretty representation for human interpretation.
         */
        virtual std::string pretty() const = 0;

        /**
         * Like pretty(), but with extra diagnostic information, if available.
         * This is used when there's a runtime error that the user may need to investigate.
         */
        virtual std::string pretty_diagnostics() const { return pretty(); }

        /**
         * A low-level binary representation from which a SnapshotId can be reconstructed via
         * driver::snapshotId() (Driver.hpp).
         */
        virtual Encoded encoded() const = 0;

        /**
         * Equality operator.
         * Any two SnapshotIds are considered equal if and only if their encoded forms
         * are bytewise-equal.
         */
        bool operator==(SnapshotId const &other) const
        {
            return encoded() == other.encoded();
        }

        virtual ~SnapshotId() = default;
    };

    struct SnapshotDoesNotExist : std::runtime_error
    {
        explicit SnapshotDoesNotExist(SnapshotId const &snapshotId)
            : std::runtime_error("Snapshot does not exist: " + snapshotId.pretty())
        {}

        explicit SnapshotDoesNotExist(std::string const &what) : std::runtime_error(what) {}
    };

    /**
     * Thrown if the given snapshot does exist, but is in some way invalid.
     */
    struct SnapshotInvalid : std::runtime_error
    {
        SnapshotInvalid(SnapshotId const &snapshotId, std::string_view const what)
            : std::runtime_error(std::string("Snapshot invalid (")
                                 .append(snapshotId.pretty())
                                 .append("): ")
                                 .append(what))
        {}
    };

    /**
     * A receive started by importInitial() or importDiff(): a handle richer
     * than the bare PidOwner the streaming methods return, since the
     * snapshot's identifier is known only once the receive has finished.
     * finish() waits for the receive and
     * returns the identifier of the snapshot it created, as the backend
     * reports it.
     *
     * It holds the child as a bare PidOwner would, with the same warnings
     * (see the streaming methods below): if the receive reads from a pipe,
     * the caller must close its own end before calling finish() or
     * destroying the handle, or the process HANGS.
     */
    class PendingImport
    {
    public:
        PendingImport(PidOwner child,
                      std::function<std::unique_ptr<SnapshotId>()> identify) noexcept
            : child(std::move(child)), identify(std::move(identify))
        {}

        /**
         * Waits for the receive (throwing command_failed if it failed), then
         * returns the created snapshot's identifier. Call at most once.
         */
        [[nodiscard]] std::unique_ptr<SnapshotId> finish()
        {
            child.wait_or_throw();
            return identify();
        }

    private:
        PidOwner child;
        std::function<std::unique_ptr<SnapshotId>()> identify;
    };

    /*
     * Every method that starts a process takes the repository lock
     * (RepositoryLock, held by the caller's RepositoryStructure). The driver
     * must have every process it starts keep the lock across exec (for zfs:
     * systemvp3()'s inherit), so that the repository stays locked until the
     * backend's commands have exited, even if diffmonger is killed
     * (design.md §4.1). The driver does not keep the lock beyond the call.
     *
     * {concept:durable-backend} (design.md §4.10): a snapshot that
     * snapshot() creates, that remove_snapshot() destroys, or that an
     * import's receive creates, is durable once the method (for an import,
     * finish()) has returned, since the caller then records it in the
     * repository. For zfs, every such command is a sync task, which returns
     * only once its transaction group is on disk.
     */

    /**
     * Take a snapshot and return a corresponding SnapshotId instance,
     * along with a boolean which, if true, indicates the snapshot is already
     * old and another should be taken.
     *
     * On a backend that names its snapshots (zfs, btrfs), the name holds the
     * node and the tag: the derived name (design.md §3.2). The tag is that of
     * the breadcrumb in place ({concept:breadcrumb-tag}), so a snapshot
     * already under that name was taken by a run that ended before it
     * committed the node, and nothing has written the breadcrumb since. It
     * is adopted (§8.1 step 6): its SnapshotId is returned, with true, since
     * it is as good to build the node from but may hold older data. What
     * else can bring one about is outside diffmonger's control: the
     * repository's files put back to an earlier state (§10).
     *
     * On a backend that names a snapshot by its content (git), none can
     * already exist, and the boolean is always false.
     *
     * The resulting instance must only be used with the current BackendDriver instance.
     */
    virtual std::pair<std::unique_ptr<SnapshotId>, bool> snapshot(
        RepositoryLock const &lock,
        Node node,
        Uuid const &tag) = 0;

    /**
     * Whether snapshotId, as recorded in node's id, has the name that
     * snapshot() gives node under tag: whether node was made under the
     * breadcrumb with that tag (design.md §8.1 step 1). Asks the backend
     * nothing. A backend that does not name its snapshots cannot tell, and
     * returns true.
     */
    virtual bool hasDerivedName(SnapshotId const &snapshotId, Node node,
                                Uuid const &tag) const = 0;

    /**
     * The snapshot in the dataset under the name that snapshot() gives node
     * under tag, or null if there is none: with the tag of the breadcrumb in
     * place and the node after its head, what an interrupted snapshot left
     * (design.md §8.16 step 4). Throws if the backend cannot tell (§4.11). A
     * backend that does not name its snapshots cannot find one by its name,
     * and returns null.
     */
    virtual std::unique_ptr<SnapshotId> findDerived(RepositoryLock const &lock,
                                                    Node node,
                                                    Uuid const &tag) const = 0;

    /**
     * Returns true if the given snapshot exists and is valid,
     * returns false if it does not exist, and throws SnapshotInvalid
     * (deriving from std::runtime_error) if it exists but is not valid
     * (i.e., does not match the snapshot represented by the given SnapshotId).
     */
    virtual bool exists(RepositoryLock const &lock, SnapshotId const &snapshotId) const = 0;

    /**
     * Destroys the backend snapshot of node, a node being pruned or dropped,
     * as recorded in its id (design.md §8.1, §8.16). Only when everything is exactly as
     * expected: where the backend names its snapshots (ZFS), snapshotId's name
     * must have the form of §3.2 with node's number, whatever its tag, and
     * the snapshot must match snapshotId; otherwise SnapshotInvalid is thrown
     * and nothing is destroyed. Throws SnapshotDoesNotExist if it is already
     * gone, which the caller tolerates.
     */
    virtual void remove_snapshot(RepositoryLock const &lock,
                                 SnapshotId const &snapshotId,
                                 Node node) = 0;

    /*
     * The four streaming methods below, initial(), diff(), restoreInitial() and
     * restoreDiff(), do not block. Each starts the backend's child process,
     * streaming to (out) or from (in) the given fd, and returns it.
     *
     *   - The returned child has NOT been waited on: the caller must wait on it
     *     (normally with wait_or_throw()).
     *   - The given fd is closed in the parent before the method returns,
     *     whether or not it throws.
     *   - WARNING: the caller must close its own end of the pipe (if the fd is
     *     one end of a pipe) BEFORE waiting on or destroying the returned
     *     PidOwner. Otherwise the process HANGS: the child blocks on the pipe
     *     while diffmonger blocks in waitpid(). The PidOwner does not kill its
     *     child on destruction; a hang is loud and leaves nothing inconsistent,
     *     where a quietly killed child would hide the bug.
     *     The simplest way to get this right is to declare the (empty) PidOwner
     *     before the pipe pair, so that the pipe ends are destroyed first.
     *   - Checks the method makes before starting the child (such as verifying
     *     a SnapshotId) are synchronous and may throw; no child exists then.
     */
    [[nodiscard]] virtual PidOwner initial(RepositoryLock const &lock,
                                           SnapshotId const &snapshotId,
                                           FdOwner out) = 0;
    [[nodiscard]] virtual PidOwner diff(RepositoryLock const &lock,
                                        SnapshotId const &fromSnapshotId,
                                        SnapshotId const &toSnapshotId,
                                        FdOwner out) = 0;
    /*
     * restore (design.md §8.4) relies on what these two discard: once one
     * receives, the dataset holds nothing after the received snapshot.
     * restoreInitial() replaces the whole dataset; restoreDiff() first
     * discards every snapshot after fromSnapshotId, and every change since
     * it.
     */
    [[nodiscard]] virtual PidOwner restoreInitial(RepositoryLock const &lock,
                                                  SnapshotId const &snapshotId,
                                                  FdOwner in) = 0;
    [[nodiscard]] virtual PidOwner restoreDiff(RepositoryLock const &lock,
                                               SnapshotId const &fromSnapshotId,
                                               SnapshotId const &toSnapshotId,
                                               FdOwner in) = 0;

    /**
     * Rolls the dataset back to snapshotId (restore, design.md §8.4):
     * discards every later snapshot, whoever made it, and every change made
     * since (for ZFS, every later bookmark too). Throws SnapshotDoesNotExist
     * or SnapshotInvalid, changing nothing, if the snapshot is absent or not
     * the one recorded; and fails, destroying nothing, where rolling back
     * would destroy anything else (for ZFS, a clone of a later snapshot).
     */
    virtual void rollback(RepositoryLock const &lock, SnapshotId const &snapshotId) = 0;


    /*
     * snapshot-import (design.md §8.5, {concept:import-receives}). Import
     * receives each node itself, under the node's derived name, then stores
     * it as snapshot does. In order:
     *
     *   1. for node 0, checkImportableInitial(), which changes nothing;
     *   2. expectedImport(), from the identifier in export's header;
     *   3. importInitial() or importDiff(), then finish() on the handle,
     *      which returns the received snapshot's identifier; the caller
     *      checks it against the expected one, if there is one.
     *
     * Nothing is cleaned up after an interrupted import: the repository holds
     * incomplete-repository, every other command refuses it, and it is
     * deleted with its dataset (design.md §4.6, §8.5).
     */

    /**
     * Throws, changing nothing, unless importInitial() can receive: the
     * dataset must not exist (checked explicitly, not left to the receive;
     * design.md §8.5 step 2).
     */
    virtual void checkImportableInitial(RepositoryLock const &lock) const = 0;

    /**
     * The identifier of the snapshot that receiving exported's stream as node
     * under tag will produce, or null if the backend
     * cannot know it before the receive (design.md §8.5 step 3). exported is
     * the identifier from export's header: decoded, not verified, and naming
     * a snapshot of the exporting repository.
     *
     * It serves only the check after the receive (design.md §8.5 step 4):
     * null (from a backend whose names are made at creation, such as a commit
     * hash) skips that check.
     */
    virtual std::unique_ptr<SnapshotId> expectedImport(SnapshotId const &exported,
                                                       Node node,
                                                       Uuid const &tag) const = 0;

    /*
     * importInitial() and importDiff() are streaming methods, like the four
     * above (initial(), diff(), …), with the same warnings: they do not block;
     * the returned receive has NOT been waited on (PendingImport::finish()
     * does that); the given fd is closed in the parent before return, whether
     * or not they throw; if the fd is one end of a pipe, the caller must close
     * its own end BEFORE calling finish() or destroying the returned
     * PendingImport, or the process HANGS.
     *
     * importInitial(): a full receive under node's derived name, never
     * forcing (for zfs: no -F of its own; the initial receive arguments are
     * the user's).
     * importDiff(): an incremental receive under node's derived name from
     * parent, which must exist and match (checked before the receive is
     * started), rolling the dataset back to parent if needed (for zfs: -F).
     */
    [[nodiscard]] virtual PendingImport importInitial(RepositoryLock const &lock,
                                                      Node node,
                                                      Uuid const &tag,
                                                      FdOwner in) = 0;
    [[nodiscard]] virtual PendingImport importDiff(RepositoryLock const &lock,
                                                   SnapshotId const &parent,
                                                   Node node,
                                                   Uuid const &tag,
                                                   FdOwner in) = 0;

    /**
     * A pretty representation, for human interpretation, of what this driver
     * snapshots, restores and receives into (for zfs, the dataset), in a form
     * the user will recognise; like SnapshotId::pretty(). For messages only:
     * no code may parse it or use it to find anything. snapshot-import records
     * it in incomplete-repository so that the refusal can name it (design.md
     * §3.6, §4.6).
     */
    virtual std::string pretty() const = 0;

    /**
     * What the backend says of itself, as a node records it
     * ({concept:backend-version}, design.md §3.2).
     */
    struct Version
    {
        /**
         * The text: for people, and opaque to everything but the driver,
         * which alone decides what goes into it (for zfs, the output of
         * `zfs --version`: the tools' version and the kernel module's).
         * The caller cuts it to what an id holds, so a driver need not
         * collect more than NodeEntry::maxBackendVersionSize + 1 bytes, and
         * must not collect without bound.
         */
        std::string text;

        /**
         * Absent if everything was collected. Otherwise text holds what
         * was, and this says, for the user and for the record, which
         * command failed and how.
         */
        std::optional<std::string> failure;
    };

    /**
     * Asks the backend for its version. Changes nothing, and does not
     * throw because a command of the backend's fails: that is a failure in
     * the result, which the caller refuses or records (design.md §8.1).
     *
     * It may be called before the dataset exists (snapshot-import asks
     * before it receives anything, §8.5), so the text cannot depend on the
     * dataset.
     */
    virtual Version version(RepositoryLock const &lock) const = 0;

    virtual ~BackendDriver() = default;
};

}

#endif
