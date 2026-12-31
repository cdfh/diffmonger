#include "Controller.hpp"
#include "Driver.hpp"
#include "BackendDriver.hpp"
#include "CorruptRepository.hpp"
#include "Discovery.hpp"
#include "EncryptionUtil.hpp"
#include "ExportProtocol.hpp"
#include "RepositoryParams.hpp"
#include "RepositoryStructure.hpp"
#include "Keys.hpp"
#include "NodeUtil.hpp"
#include "sysutil-extra.hpp"
#include "assert.hpp"

#include <diffmonger/util/PidOwner.hpp>
#include <diffmonger/util/misc.hpp>
#include <diffmonger/util/parser/Syntax.hpp>
#include <diffmonger/util/Serialisation.hpp>
#include <diffmonger/util/ioutil.hpp>

#include <algorithm>
#include <filesystem>
#include <functional>
#include <map>
#include <vector>
#include <ranges>
#include <iostream>
#include <span>
#include <tuple>
#include <array>
#include <expected>
#include <format>

#include <unistd.h>
#include <error.h>


namespace diffmonger {

namespace {

using Snapshot = BackendDriver::SnapshotId::Encoded;

/**
 * Waits for child, which was streaming to or from diffmonger, and throws the
 * error that best explains a failure. streamError is the exception thrown by
 * diffmonger's own side of the stream (encryption, decryption or writing), or
 * null if it succeeded.
 *
 *   - Only the child failed: throw the child's command_failed.
 *   - Only diffmonger's side failed: throw its exception.
 *   - Both failed: if diffmonger's error is EPIPE, the child died first, so
 *     throw the child's failure; otherwise diffmonger's error caused the child's
 *     (SIGPIPE, or a truncated stream), so throw diffmonger's.
 *
 * The caller must already have closed its end of the pipe (see the warnings on
 * BackendDriver::initial()).
 */
void wait_and_report(PidOwner &child, std::exception_ptr const streamError)
{
    std::exception_ptr childError;

    try
    {
        child.wait_or_throw();
    } catch (command_failed const &)
    {
        childError = std::current_exception();
    }

    if (!streamError)
    {
        if (childError)
            std::rethrow_exception(childError);
        return;
    }

    if (childError)
    {
        try
        {
            std::rethrow_exception(streamError);
        } catch (std::system_error const &e)
        {
            if (e.code() == std::errc::broken_pipe)
                std::rethrow_exception(childError);
        } catch (...)
        {
        }
    }

    std::rethrow_exception(streamError);
}

/*
 * The id's session key is present exactly when encryption is enabled
 * (cryptographic-design.md §2); an id that disagrees is corrupt, and is never
 * streamed as it stands (ciphertext passed on as plaintext, or plaintext
 * "decrypted"). Checked by restore and export for every id they will stream,
 * before anything is sent (design.md §8.4, §8.5).
 */
void check_session_key(NodeEntry const &nodeEntry, bool const encryption,
                       std::string const &refused)
{
    if (encryption != nodeEntry.sealedSessionKey.has_value())
        throw CorruptRepository(
            refused + ": the id of node " + std::to_string(nodeEntry.node.value)
            + (encryption ? " holds no session key, but encryption is enabled"
                          : " holds a session key, but encryption is disabled")
            + " (cryptographic-design.md §2): the repository is corrupt.");
}

/*
 * That a node belongs with its Fenwick parent ({concept:id-chain}, design.md
 * §3.2, R7): made from another version of it, it does not restore, and is
 * never used. Its parent must be present.
 */
void check_belongs(RepositoryStructure const &repositoryStructure, NodeEntry const &nodeEntry,
                   std::string const &refused)
{
    if (!repositoryStructure.belongsWithParent(nodeEntry))
        throw CorruptRepository(
            refused + ": node " + std::to_string(nodeEntry.node.value) + " does not belong "
            "with its Fenwick parent, node "
            + std::to_string(nodeEntry.node.fenwick_parent().value) + ": it was made from "
            "another version of it (invariant R7). Only outside interference can cause this, "
            "such as mixing the files of two copies of a repository.");
}

/*
 * Streams node's payload, decrypted if secret is given and preceded
 * by prefix, into a child started by start(), then waits for it and reports
 * the error that best explains a failure (wait_and_report()). Used by restore
 * (into the backend) and export (into the import command).
 */
void stream_node(RepositoryStructure const &repositoryStructure,
                 keys::RepositorySecret const *const secret,
                 NodeEntry const &nodeEntry,
                 std::span<std::byte const> const prefix,
                 std::function<PidOwner(FdOwner)> const &start)
{
    // Checked by the caller before anything was sent (check_session_key()).
    always_assert(bool(secret) == nodeEntry.sealedSessionKey.has_value(),
                  "stream_node: the id's session key agrees with the secret");

    auto input = repositoryStructure.createPayloadFdForReading(nodeEntry.node);

    if (!secret && prefix.empty())
    {
        start(std::move(input)).wait_or_throw();
        return;
    }

    // Declared before the pipe pair so that, on any exit from this scope, the
    // pipe ends are closed before the child is waited on (see the warnings on
    // BackendDriver::initial()).
    PidOwner child;
    auto pipePair = FdPipePair::create(O_CLOEXEC);

    child = start(std::move(pipePair.read_end));

    // diffmonger writes until EOF itself; the write end is closed when this
    // block is left, normally or not. If writing fails partway, the child gets
    // a truncated stream and fails, and diffmonger's error is reported as the
    // cause; if the child exits early, the write fails with EPIPE (SIGPIPE is
    // ignored) and the child's failure is reported.
    std::exception_ptr streamError;
    try
    {
        FdOwner out = std::move(pipePair.write_end);

        if (!prefix.empty())
            ioutil::write(out, prefix);

        if (secret)
            decryptFromFd(*secret,
                          *nodeEntry.sealedSessionKey,
                          std::move(input),
                          std::move(out));
        else
        {
            std::array<std::byte, 1 << 16> buffer;
            ioutil::consume2(std::move(input), buffer,
                             [&] (std::span<std::byte const> const data)
                             { ioutil::write(out, data); });
        }
    } catch (...)
    {
        streamError = std::current_exception();
    }

    wait_and_report(child, streamError);
}

// Builds node in scratch, from the backend's stream of snapshotId, and
// commits it (design.md §8.1 steps 7 and 8).
void store_snapshot(RepositoryStructure &repositoryStructure,
                    RepositoryStructure::Scratch scratch,
                    Node const node,
                    RepositoryStructure::timestamp_t timestamp,
                    BackendDriver::SnapshotId const &snapshotId,
                    BackendDriver::SnapshotId const *maybeParentSnapshotId,
                    std::optional<PublicKeys> const &publicKeys,
                    std::string const &backendVersion,
                    BackendDriver &backendDriver)
{
    // A node with no Fenwick parent is a base image, sent whole; every other
    // is sent as a diff from its parent's snapshot, as restore and import
    // receive it.
    always_assert(bool(maybeParentSnapshotId) == node.fenwick_maybe_parent().has_value(),
                  "store_snapshot(): given its parent's snapshot exactly when it has one");

    // Starts the backend's child writing the stream to out, and returns it
    // without waiting.
    auto const startSnapshotOrDiff =
        [&] (FdOwner out) -> PidOwner
        {
            if (maybeParentSnapshotId)
                return backendDriver.diff(repositoryStructure.getLock(),
                                          *maybeParentSnapshotId,
                                          snapshotId,
                                          std::move(out));
            else
                return backendDriver.initial(repositoryStructure.getLock(),
                                             snapshotId,
                                             std::move(out));
        };

    // Everything that can throw comes before the child is started, this read
    // among it: the version of its parent the node is made from
    // ({concept:id-chain}).
    auto const parentIdChecksum = node.fenwick_maybe_parent().transform(
        [&] (Node const parent) { return idChecksum(repositoryStructure.readNodeEntry(parent)); });

    // The node's session key, with encryption, and under it the backend's
    // version text ({concept:backend-version}; cryptographic-design.md §2).
    auto const session = publicKeys.transform(
        [&] (PublicKeys const &keys) { return keys::sealSessionKey(keys, backendVersion); });

    // A copy of the blob's descriptor: commit() makes what it wrote durable
    // through the same open file description.
    BlobWriter blob{scratch.blob().dup_close_on_exec()};

    // The stream passes through diffmonger, with or without encryption
    // (design.md §8.1): the backend writes to a pipe, and diffmonger reads
    // it, encrypts it if enabled, and writes blob, hashing what it writes. So
    // the checksum costs no second read, and no backend process ever holds
    // blob open: one that outlives a killed diffmonger loses its pipe.
    {
        // Declared before the pipe pair so that, on any exit from this scope,
        // the pipe ends are closed before the child is waited on
        // (see the warnings on BackendDriver::initial()).
        PidOwner child;
        auto pipePair = FdPipePair::create(O_CLOEXEC);

        child = startSnapshotOrDiff(std::move(pipePair.write_end));

        // diffmonger reads until EOF itself; the read end is closed when this
        // block is left, normally or not.
        std::exception_ptr streamError;
        try
        {
            FdOwner in = std::move(pipePair.read_end);

            if (session)
                encryptToBlob(*session, std::move(in), blob);
            else
            {
                std::array<std::byte, 1 << 16> buffer;
                ioutil::consume2(std::move(in), buffer,
                                 [&] (std::span<std::byte const> const data)
                                 { blob.write(data); });
            }
        } catch (...)
        {
            streamError = std::current_exception();
        }

        wait_and_report(child, streamError);
    }
    // Only once the backend has succeeded: the stream is then whole.
    auto const blobChecksum = blob.checksum();
    auto const plain = std::as_bytes(std::span(backendVersion));

    repositoryStructure.commit(std::move(scratch),
                               NodeEntry{.node = node,
                                         .timestamp = timestamp,
                                         .snapshotId = snapshotId.encoded(),
                                         .backendVersion =
                                             session ? session->backendVersion
                                                     : std::vector<std::byte>(plain.begin(),
                                                                              plain.end()),
                                         .sealedSessionKey = session.transform(
                                             [] (keys::SessionKey const &k) { return k.sealed; }),
                                         .checksum = blobChecksum,
                                         .parentIdChecksum = parentIdChecksum});
}

/*
 * The backend's version text for the nodes this run makes
 * ({concept:backend-version}, design.md §3.2, §8.1): asked of the backend
 * once, before the run changes anything, and fitted to what an id holds.
 *
 * A backend that cannot say, or not everything, fails the command, so that
 * no node is made without its record unnoticed; with ignoreFailure, the
 * text is what was collected, followed by a note of what failed. A text too
 * long is cut, the cut marked: the backend's own words are never a reason
 * to take no snapshot. The notes are diffmonger's and in the text, which is
 * all the record there is; a backend can write the same words, as it can
 * write anything.
 */
std::string backend_version(RepositoryStructure const &repositoryStructure,
                            BackendDriver const &backendDriver,
                            bool const ignoreFailure)
{
    constexpr size_t max = NodeEntry::maxBackendVersionSize;
    auto [text, failure] = backendDriver.version(repositoryStructure.getLock());

    if (!failure && text.size() <= max)
        return text;

    auto const note = [] (std::string const &what) { return "[diffmonger: " + what + "]\n"; };
    std::string notes;
    if (failure)
    {
        if (!ignoreFailure)
            throw std::runtime_error(
                "The backend's version, which every node records, could not be had: "
                + *failure + ". Nothing was changed. "
                + parser::assigned("ignore-version-failure", "true") + " goes ahead "
                "regardless: the node then records what was collected, and this failure.");
        std::cerr << "Warning: the backend's version could not be had (" << *failure
                  << "); each node made records that in its place.\n";
        // A command line can be long: the note keeps its beginning.
        notes = note("incomplete: " + failure->substr(0, 1024));
    }

    // The notes follow the text on lines of their own.
    auto const ended = [] (std::string const &t)
    { return t.empty() || t.back() == '\n' ? t : t + '\n'; };
    if (ended(text).size() + notes.size() > max)
    {
        notes = note("cut here: the backend's text is longer than the "
                     + std::to_string(max) + " bytes a node records") + notes;
        text.resize(max - notes.size() - 1);
    }
    auto out = ended(text) + notes;
    always_assert(out.size() <= max, "backend_version(): the text fits an id");
    return out;
}

std::unique_ptr<BackendDriver::SnapshotId>
nodeToSnapshotId(RepositoryStructure const &repositoryStructure, Node const node)
{
    return driver::snapshotId(repositoryStructure.readNodeEntry(node).snapshotId);
}

/** A node's id, read and decoded, with the name of its backend snapshot. */
struct ReadId
{
    NodeEntry entry;
    std::string snapshotName;
};

/*
 * Reads node's id and decodes the backend identifier in it, with no driver
 * arguments (driver::snapshotId()). Throws std::runtime_error if
 * the id cannot be read ({concept:honest-prefix}, design.md §1): it does not
 * decode, names another node, or holds a backend identifier the driver
 * cannot decode; or it cannot be read at all.
 */
ReadId read_id(RepositoryStructure const &repositoryStructure, Node const node)
{
    auto entry = repositoryStructure.readNodeEntry(node);
    auto name = driver::snapshotId(entry.snapshotId)->pretty();
    return {std::move(entry), std::move(name)};
}

/** A node whose id cannot be read, and why. */
struct Unreadable
{
    Node node;
    std::string why;
};

/*
 * {concept:honest-prefix}: the ids of present (in increasing order) read in
 * increasing order, up to the first that cannot be read, which is stop.
 * Nodes are ingested in increasing order and an honest sender sends no such
 * id, so every node from stop up came from the sender after it misbehaved,
 * and no reading command uses anything from there up: readable is what
 * list-nodes prints, and its last node is node=latest (design.md §8.3,
 * §8.4).
 */
struct HonestPrefix
{
    /**
     * What is kept of each id: not the id itself, which holds up to 64 KiB
     * of backend version text, where a mirror may hold a million ids that a
     * compromised sender wrote (NodeEntry::maxBackendVersionSize).
     */
    struct Readable
    {
        Node node;
        timestamp_t timestamp;
        std::string snapshotName;
    };

    std::vector<Readable> readable;
    std::optional<Unreadable> stop;
};

HonestPrefix read_honest_prefix(RepositoryStructure const &repositoryStructure,
                                NodeSet const &present)
{
    HonestPrefix out;
    for (Node const k: present)
        try
        {
            auto id = read_id(repositoryStructure, k);
            out.readable.push_back({id.entry.node, id.entry.timestamp,
                                    std::move(id.snapshotName)});
        } catch (std::runtime_error const &e)
        {
            out.stop = Unreadable{k, e.what()};
            break;
        }
    return out;
}

/** A node's category for a reading command (design.md §1). */
enum class Category { trusted, quarantined, leftover };

/*
 * The category of each node for a reading command, relative to the head L
 * (with no breadcrumb, the highest present node, §3.4). Reading commands
 * trust exactly what the breadcrumb records, and never evaluate quarantine
 * (design.md §5): L and its alive-after set are trusted, every node above L
 * is quarantined, and the rest is left over, dead at L, and should already
 * have been deleted (§1).
 */
class Categories
{
public:
    explicit Categories(Node const L) : head(L)
    {
        L.alive_after([&] (Node const k) { alive.insert(k); });
    }

    Category operator()(Node const k) const
    {
        if (head < k)
            return Category::quarantined;
        return alive.contains(k) ? Category::trusted : Category::leftover;
    }

private:
    Node head;
    NodeSet alive;
};

// What a reading command says of the first id that cannot be read (design.md
// §8.3 warning 4): done is what it does not do from there up.
std::string unreadable_message(Unreadable const &stop, std::string const &done)
{
    return "the id of node " + std::to_string(stop.node.value) + " cannot be read ("
        + stop.why + "), so nothing from it up is " + done + ": every node above it "
        "came from the sender after it misbehaved, unless the disk or a copy of this "
        "repository is damaged";
}

// Destroys the backend snapshot of node, about to be deleted, durably
// ({concept:durable-backend}). One already gone is not an error: an earlier
// run was interrupted between the destroy and the deletion.
void destroy_snapshot(BackendDriver &backendDriver, RepositoryLock const &lock,
                      BackendDriver::SnapshotId const &snapshotId, Node const node)
{
    try
    {
        backendDriver.remove_snapshot(lock, snapshotId, node);
    } catch (BackendDriver::SnapshotDoesNotExist const &)
    {
    }
}

/*
 * Finishing node n (design.md §8.1, "Finishing a node"): snapshot's steps 2
 * and 9, and snapshot-import's step 5 (§8.5).
 *
 * 1. Each present node of prune(n), in decreasing order (the rule of §6; in
 *    a one-step prune no member depends on another): read its id, destroy
 *    its backend snapshot, then delete its directory (§4.2), durably. The
 *    destroy comes first, or a run killed after the rename would orphan the
 *    snapshot. A member already absent finished its deletion; one whose
 *    snapshot is already gone was interrupted between the two.
 * 2. Then, never before (§8.1: a one-step prune cannot reach the head,
 *    and writing first would leave leftovers, which snapshot refuses), the
 *    breadcrumb for a move to n with m = 0, durably.
 *
 * Every part tolerates having been done already, so it can be repeated from
 * the start at any time.
 */
void finish_node(RepositoryStructure &repositoryStructure,
                 BackendDriver &backendDriver,
                 Node const n)
{
    // Read first: an unreadable id of n fails before anything is deleted.
    auto const ts_n = repositoryStructure.readNodeEntry(n).timestamp;

    // prune() gives its nodes in decreasing order (diffmonger.hpp).
    n.prune([&] (Node const k)
    {
        if (!repositoryStructure.nodeExists(k))
            return;

        destroy_snapshot(backendDriver, repositoryStructure.getLock(),
                         *nodeToSnapshotId(repositoryStructure, k), k);
        repositoryStructure.deleteNode(k);
    });

    auto const now = RepositoryStructure::timestamp_t::clock::now();
    auto const &breadcrumb = repositoryStructure.getBreadcrumb();
    repositoryStructure.writeBreadcrumb(
        breadcrumb
        ? discovery::breadcrumb_for_move(*breadcrumb, discovery::duration_t{0}, now, n, ts_n)
        : discovery::first_breadcrumb(n, ts_n, now));
}

/*
 * snapshot's step 1 (design.md §8.1, {concept:dir-listing-for-snapshotting}):
 * from one listing of snapshots/, before anything is changed, refuses a
 * repository snapshot did not leave (invariants S1, S3): above the head L
 * there must be nothing or L + 1 alone, its backend snapshot named under the
 * breadcrumb in place ({concept:breadcrumb-tag}), and nothing at or below L
 * may be dead at L; with no breadcrumb, nothing but node 0, named likewise.
 * Node L + 1 under any other name is no unfinished work of snapshot's:
 * finishing it would trust a node that has not waited. A missing head breaks
 * R5, which no interruption can, so the repository is corrupt (§3.4).
 *
 * Then asks the dataset for the newest node's backend snapshot (S6). Without
 * it the dataset has been put back to before that node, or something has
 * destroyed the snapshot, and only the user can say what is meant: whether
 * the next node could be made would otherwise depend on its number
 * (design-rationale.md, “Why `snapshot` asks for the newest node's
 * snapshot”).
 */
void check_can_carry_on(RepositoryStructure const &repositoryStructure,
                        BackendDriver const &backendDriver)
{
    auto const present = repositoryStructure.listNodeDirectories();
    auto const &breadcrumb = repositoryStructure.getBreadcrumb();

    Node const next = node_after_head(breadcrumb);
    NodeSet above(present.lower_bound(next), present.end());
    NodeSet leftover;

    if (above == NodeSet{next}
        && backendDriver.hasDerivedName(*nodeToSnapshotId(repositoryStructure, next), next,
                                        repositoryStructure.nextNodeTag()))
        above.clear();

    if (breadcrumb)
    {
        Node const head = breadcrumb->head();

        if (!present.contains(head))
            throw CorruptRepository(
                "The breadcrumb names node " + std::to_string(head.value)
                + ", which is not present: the repository is corrupt (design.md §3.4). "
                "Nothing was changed.");

        leftover = dead_at(head, present);
    }

    if (above.empty() && leftover.empty())
    {
        if (present.empty())
            return;
        Node const newest = *present.rbegin();
        auto const snapshotId = nodeToSnapshotId(repositoryStructure, newest);
        if (!backendDriver.exists(repositoryStructure.getLock(), *snapshotId))
            throw BackendDriver::SnapshotDoesNotExist(
                "Refusing to take a snapshot: the dataset does not hold the backend snapshot "
                "of node " + std::to_string(newest.value) + " (" + snapshotId->pretty()
                + "), the repository's newest. The dataset has been put back to before that "
                "node, or something has destroyed the snapshot, or it is another dataset. "
                "Nothing was changed. If it was put back, discard drops the nodes above the "
                "one it was put back to, so that the repository can carry on from there; run it "
                "on each mirror too, which refuses this repository until then. If the snapshot "
                "was destroyed, find out by what; then discard can drop the nodes above the "
                "newest one whose snapshot the dataset holds, in the same way, or, to drop none, "
                "restore the newest node into a new dataset and use that (design.md §8.16, "
                "§17.3).");
        return;
    }

    throw std::runtime_error(
        "Refusing to take a snapshot: snapshot did not leave this repository as it is"
        + (above.empty() ? std::string{}
           : (breadcrumb ? "; nodes waiting above the breadcrumb: " : "; nodes and no breadcrumb: ")
             + node_list(above))
        + (leftover.empty() ? std::string{}
           : "; nodes left over, dead at the breadcrumb: " + node_list(leftover))
        + ". Nothing was changed. If a discard was interrupted, run it again (design.md "
        "§8.16). On a copy of a mirror, and only there, trust-all-and-prune makes it a "
        "source (§8.8): after an interrupted discard it would trust the nodes that were to "
        "be dropped. Or export it into a new repository (§8.5).");
}

/*
 * finish_node() for snapshot's steps 2 and 9, saying on failure that node n
 * is left unfinished, which may follow some of its deletions (design.md
 * §4.5: what a failure changed is said). Running out of memory is a failure
 * like any other; a bug (std::logic_error) is not caught, so that it aborts
 * where it was thrown.
 */
void finish_node_saying(RepositoryStructure &repositoryStructure,
                        BackendDriver &backendDriver,
                        Node const n,
                        char const *const left)
{
    auto const say = [&] { std::cerr << "Node " << n.value << " " << left << ".\n"; };
    try
    {
        finish_node(repositoryStructure, backendDriver, n);
    } catch (std::runtime_error const &)
    {
        say();
        throw;
    } catch (std::bad_alloc const &)
    {
        say();
        throw;
    }
}

} // <-- anonymous namespace

namespace {
// snapshot's steps 3 to 9 (design.md §8.1), once the newest node is L.
// Returns false if step 6 adopted an old backend snapshot (step 10).
bool take_snapshot(RepositoryStructure &repositoryStructure,
                   std::optional<PublicKeys> const &publicKeys,
                   std::string const &backendVersion,
                   BackendDriver &backendDriver)
{
    // Step 3: the node number needs no search, and timestamps never decrease
    // (R11): the clock going backwards reuses the head's.
    auto const &breadcrumb = repositoryStructure.getBreadcrumb();
    auto const now = RepositoryStructure::timestamp_t::clock::now();
    Node const node = node_after_head(breadcrumb);
    auto const timestamp =
        breadcrumb
        ? std::max(now, repositoryStructure.readNodeEntry(breadcrumb->head()).timestamp)
        : now;

    // Step 4.
    auto const maybeParentSnapshotId =
        node.fenwick_maybe_parent()
        .and_then(
            [&] (Node const parent)
            {
                auto parentSnapshotId =
                    nodeToSnapshotId(repositoryStructure, parent);
                // The newest node's is there (step 1), so the dataset was not
                // put back: this one was destroyed alone.
                if (!backendDriver.exists(repositoryStructure.getLock(), *parentSnapshotId))
                    throw
                        BackendDriver::SnapshotDoesNotExist(
                            "Node " + std::to_string(node.value) + " cannot be taken: the "
                            "backend snapshot of its Fenwick parent, node "
                            + std::to_string(parent.value) + " (" + parentSnapshotId->pretty()
                            + "), is not in the dataset, though the newest node's is: "
                            "something has destroyed it. No node is lost. To carry on, restore "
                            "the newest node into a new dataset, copy into it what has changed "
                            "since in this one, and use it in this one's place (design.md "
                            "§17.3).");
                return std::optional{std::move(parentSnapshotId)}; })
        .value_or(nullptr);

    // Step 5. A repository an interrupted snapshot-import left is never
    // opened here: it holds incomplete-repository (design.md §4.6).
    auto scratch = repositoryStructure.emptyTemporarySnapshot();

    // Step 6.
    auto const [snapshot, already_old] =
        backendDriver.snapshot(repositoryStructure.getLock(),
                               node,
                               repositoryStructure.nextNodeTag());

    // Steps 7 and 8: the commit point, once the snapshot is durable
    // ({concept:durable-backend}). Nothing has been deleted since catching
    // up (S4): pruning comes after the commit.
    store_snapshot(repositoryStructure,
                   std::move(scratch),
                   node,
                   timestamp,
                   *snapshot,
                   maybeParentSnapshotId.get(),
                   publicKeys,
                   backendVersion,
                   backendDriver);

    // Step 9. If it fails, the node stays; the next run finishes it at step 2.
    finish_node_saying(repositoryStructure, backendDriver, node,
                       "was stored, but not finished; the next snapshot finishes it");

    if (already_old)
        std::cerr << "Node " << node.value << " is a backend snapshot left by an "
            "interrupted run, so it may hold older data; taking another.\n";
    return !already_old;
}}


void snapshot(RepositoryStructure &repositoryStructure,
              RepositoryParams const &repositoryParams,
              BackendDriver &backendDriver,
              bool const ignoreVersionFailure)
{
    // An encrypted repository without keys/public is corrupt, and refused
    // before anything is done (cryptographic-design.md §5.2). Encryption
    // needs nothing else.
    std::optional<PublicKeys> const publicKeys =
        repositoryParams.encryption ? std::optional(repositoryStructure.requirePublicKeys())
                                    : std::nullopt;

    // Step 1.
    check_can_carry_on(repositoryStructure, backendDriver);

    // Still step 1, nothing being changed yet: what the backend says of
    // itself, for every node this run makes. An adopted snapshot's node gets
    // it too, rightly: its blob is sent by this run's backend.
    auto const backendVersion =
        backend_version(repositoryStructure, backendDriver, ignoreVersionFailure);

    // Step 2: catch up. If node L + 1 (node 0 with no breadcrumb) is present,
    // step 1 found that an earlier run committed it and did not finish it.
    // Finish it before creating another (design.md §4.2 rule 8). If that
    // fails, nothing is taken.
    if (Node const unfinished = node_after_head(repositoryStructure.getBreadcrumb());
        repositoryStructure.nodeExists(unfinished))
        finish_node_saying(repositoryStructure, backendDriver, unfinished,
                           "was stored by an earlier run and could not be finished, so no "
                           "snapshot was taken; the next snapshot tries again");

    // Steps 3 to 10.
    while (!take_snapshot(repositoryStructure, publicKeys, backendVersion, backendDriver))
        ;
}


void discard(RepositoryStructure &repositoryStructure,
             Node const after,
             BackendDriver *const backendDriver)
{
    auto const &lock = repositoryStructure.getLock();
    std::string const AFTER = std::to_string(after.value);

    // Step 2: from one listing, the nodes to drop and those to keep.
    auto const present = repositoryStructure.listNodeDirectories();
    NodeSet const kept(present.begin(), present.upper_bound(after));
    NodeSet const dropped(present.upper_bound(after), present.end());
    if (dropped.empty())
    {
        std::cerr << "discard: no node above " << AFTER << " is present; nothing was changed.\n";
        return;
    }

    // Step 3, changing nothing: what is kept can be carried on from. A copy:
    // step 5 replaces the breadcrumb in place.
    auto const breadcrumb = repositoryStructure.getBreadcrumb();
    if (breadcrumb && !present.contains(breadcrumb->head()))
        throw CorruptRepository(
            "The breadcrumb names node " + std::to_string(breadcrumb->head().value)
            + ", which is not present: the repository is corrupt (design.md §3.4). "
            "Nothing was changed.");
    if (kept.empty())
        throw CorruptRepository(
            "No node at or below " + AFTER + " is present, though node 0 never dies: the "
            "repository is corrupt (invariant R7). Nothing was changed.");
    Node const newest = *kept.rbegin();
    std::string const NEWEST = std::to_string(newest.value);
    if (auto const missing = missing_from_fenwick_path(newest, present); !missing.empty())
        throw CorruptRepository(
            "Node " + NEWEST + ", the newest that would be kept, cannot be carried on from: "
            "its Fenwick path lacks " + node_list(missing) + " (only outside interference or "
            "an incomplete copy can cause this). Nothing was changed.");
    newest.fenwick_path_inc_root([&] (Node const k)
    {
        try
        {
            read_id(repositoryStructure, k);
        } catch (std::runtime_error const &e)
        {
            throw std::runtime_error(
                "Node " + NEWEST + ", the newest that would be kept, cannot be carried on "
                "from: the id of node " + std::to_string(k.value)
                + (k == newest ? "" : ", on its Fenwick path,") + " cannot be read ("
                + e.what() + "). Nothing was changed. Choose an older node than "
                + std::to_string(k.value) + ".");
        }
    });
    newest.fenwick_path_inc_root([&] (Node const k)
    {
        check_belongs(repositoryStructure, repositoryStructure.readNodeEntry(k),
                      "Node " + NEWEST + ", the newest that would be kept, cannot be carried "
                      "on from, and nothing was changed");
    });

    // With a dataset, what each dropped node's id says of its snapshot is
    // read before anything is changed. Without one, no id above after is, so
    // that a forged node is dropped like any other.
    std::map<Node, std::unique_ptr<BackendDriver::SnapshotId>> snapshotIds;
    if (backendDriver)
    {
        if (repositoryStructure.hasMirrorConfig())
            throw std::runtime_error(
                repositoryStructure.getRepository().native() + " is a mirror (it has "
                "mirror-config), and a mirror has no dataset: its nodes' backend snapshots "
                "are its source's. Nothing was changed.");
        if (auto const snapshotId = nodeToSnapshotId(repositoryStructure, newest);
            !backendDriver->exists(lock, *snapshotId))
            throw BackendDriver::SnapshotDoesNotExist(
                "The dataset does not hold the backend snapshot of node " + NEWEST + " ("
                + snapshotId->pretty() + "), the newest node that would be kept: it is "
                "another dataset, or it was put back to before that node, or something has "
                "destroyed the snapshot. Nothing was changed.");
        for (Node const k: dropped)
            try
            {
                snapshotIds.emplace(k, nodeToSnapshotId(repositoryStructure, k));
            } catch (std::runtime_error const &e)
            {
                throw std::runtime_error(
                    "The id of node " + std::to_string(k.value) + ", to be dropped, cannot be "
                    "read (" + e.what() + "), so its backend snapshot cannot be destroyed. "
                    "Nothing was changed. Without a dataset, discard does not read it.");
            }

        // Step 4: the snapshot of a run interrupted before it committed node
        // L + 1, had it finished one of those to drop. Nothing could adopt it,
        // or name it, once the breadcrumb is written.
        if (Node const next = node_after_head(breadcrumb);
            after < next && !present.contains(next))
            if (auto const left =
                    backendDriver->findDerived(lock, next, repositoryStructure.nextNodeTag()))
                backendDriver->remove_snapshot(lock, *left, next);
    }

    // Step 5: the breadcrumb, before anything is deleted, since the head may
    // be among the nodes to drop (R5); and also when it is not, for the new
    // tag, since the number of node L + 1 is about to be used again. A is
    // unchanged, so quarantine only becomes stricter. None is written where
    // there is none, in a mirror whose first session was interrupted (R12).
    // The scratch is freed first, as the pruning routine frees it (§6), so
    // that on a full filesystem it does not keep the space the write needs.
    repositoryStructure.discardScratch();
    if (breadcrumb)
        repositoryStructure.writeBreadcrumb(
            {std::min(newest, breadcrumb->head()).next(),
             breadcrumb->last_trusted_node_authorised_at});

    // Step 6: in decreasing order, so that no node is left without its Fenwick
    // path; each node's backend snapshot destroyed before the node, which
    // names it, is deleted, as when pruning (finish_node()).
    auto const say = [&]
    {
        std::cerr << "discard: not every node above " << AFTER << " was dropped; running it "
            "again finishes.\n";
    };
    try
    {
        for (Node const k: dropped | std::views::reverse)
        {
            if (backendDriver)
                destroy_snapshot(*backendDriver, lock, *snapshotIds.at(k), k);
            repositoryStructure.deleteNode(k);
        }
    } catch (std::runtime_error const &)
    {
        say();
        throw;
    } catch (std::bad_alloc const &)
    {
        say();
        throw;
    }
}


// Counterpart to export_repository(); design.md §8.5,
// {concept:import-receives}. Receives the node into this repository's
// dataset, under its own derived name, then stores it as snapshot does. The
// one command that opens a repository holding incomplete-repository (the CLI
// opens it with RepositoryStructure::OpenFor::snapshotImport; design.md §4.6).
void snapshot_import(RepositoryStructure &repositoryStructure,
                     RepositoryParams const &repositoryParams,
                     BackendDriver &backendDriver,
                     ExternalCommand const *const afterInitialReceive,
                     bool const ignoreVersionFailure)
{
    // As snapshot (cryptographic-design.md §5.2).
    std::optional<PublicKeys> const publicKeys =
        repositoryParams.encryption ? std::optional(repositoryStructure.requirePublicKeys())
                                    : std::nullopt;

    auto const stdinFd = FdOwner::dup_close_on_exec(STDIN_FILENO);
    auto const header = readExportHeader(stdinFd);   // refuses node > last
    // Only this build's driver's stream and identifier can be imported
    // ({concept:driver-per-build}, design.md §8.5), so another's is refused
    // before anything is run.
    if (header.driver != driver::identity.identifier)
    {
        DriverIdentity const *const d = drivers::find(header.driver);
        std::string const other = d
            ? "the " + std::string(d->name) + " driver"
            : "a driver, or a version of the " + std::string(driver::identity.name)
              + " driver, that this build does not know";
        throw std::runtime_error(
            "Cannot import node " + std::to_string(header.node.value) + ": the export is of "
            "a repository of " + other + ", and this is a "
            + programName() + " repository. Nothing was "
            "changed.");
    }
    Node const node = header.node;
    Node const last = header.last;
    auto const tag = repositoryStructure.nextNodeTag();
    auto const &lock = repositoryStructure.getLock();

    // Step 1: refuses, changing nothing, unless
    //   - node 0: the repository is empty (no node, no breadcrumb) and holds
    //     no incomplete-repository;
    //   - node n > 0: it holds incomplete-repository with the header's N, n is
    //     above every present node, n's Fenwick parent is present, and the
    //     header's ts(n) is not below the newest present node's (R11).
    // Every node directory counts, not only those the breadcrumb reaches.
    {
        auto const present = repositoryStructure.listNodeDirectories();
        auto const incomplete = repositoryStructure.tryReadIncompleteRepository();

        if (node == Node::initial_value())
        {
            if (incomplete)
                throw std::runtime_error(
                    "Cannot import node 0: the repository holds incomplete-repository, "
                    "left by an export up to node " + std::to_string(incomplete->last.value)
                    + " into dataset " + incomplete->dataset + " that has not finished or "
                    "was interrupted. Nothing was changed. Delete the repository and that "
                    "dataset, and run the export again.");
        } else
        {
            if (!incomplete)
                throw std::runtime_error(
                    "Cannot import node " + std::to_string(node.value) + ": the repository "
                    "holds no incomplete-repository, so no export into it is under way "
                    "(the import of node 0 creates it). Nothing was changed.");

            if (incomplete->last != last)
                throw std::runtime_error(
                    "Cannot import node " + std::to_string(node.value) + ": this export runs "
                    "up to node " + std::to_string(last.value) + ", but the repository's "
                    "incomplete-repository is from an export up to node "
                    + std::to_string(incomplete->last.value) + ". Nothing was changed.");
        }

        if (!present.empty() && !(*present.rbegin() < node))
            throw std::runtime_error(
                "Cannot import node " + std::to_string(node.value) + ": node "
                + std::to_string(present.rbegin()->value) + " is present. "
                "Export into a new repository.");

        if (auto const parent = node.fenwick_maybe_parent();
            parent && !repositoryStructure.nodeExists(*parent))
            throw std::runtime_error(
                "Cannot import node " + std::to_string(node.value)
                + ": its Fenwick parent " + std::to_string(parent->value)
                + " is not present.");

        // R11, which no other step would keep: the timestamp is the header's,
        // stored as it is. An export from a repository where R11 holds never
        // sends one below, so this is a hand-made or damaged header, or a
        // source broken from outside. The newest node's id was readable when
        // it was committed; if it is not now, the state is unexpected.
        if (!present.empty())
            if (auto const newest = repositoryStructure.readNodeEntry(*present.rbegin());
                header.timestamp < newest.timestamp)
                throw std::runtime_error(
                    "Cannot import node " + std::to_string(node.value) + ": its timestamp, "
                    + show_timestamp(header.timestamp) + ", is below that of node "
                    + std::to_string(newest.node.value) + ", " + show_timestamp(newest.timestamp)
                    + ", and timestamps never decrease (invariant R11). Nothing was changed. "
                    "The exported repository breaks R11, or the export's header was not "
                    "written by export-repository. The repository is incomplete and every "
                    "command but snapshot-import refuses it: delete it and the dataset "
                    + backendDriver.pretty() + ".");

        // A breadcrumb whose head is absent breaks R5 (for node 0, with no
        // node present, R12 too). No command leaves that: the breadcrumb is
        // written only once its head is committed, and a head is never
        // deleted. Only outside interference makes one, so this is
        // corruption, refused as snapshot refuses it (check_can_carry_on()).
        // Without the check, finish_node() would meet it only after the
        // commit: for node 0 as an assertion, for a later node not at all,
        // moving the breadcrumb past the missing node.
        if (auto const &breadcrumb = repositoryStructure.getBreadcrumb();
            breadcrumb && !present.contains(breadcrumb->head()))
            throw CorruptRepository(
                "Cannot import node " + std::to_string(node.value) + ": the breadcrumb "
                "names node " + std::to_string(breadcrumb->head().value) + ", which is "
                "not present: the repository is corrupt (design.md §3.4). Nothing was "
                "changed. Export into a new repository.");
    }

    auto const maybeParentSnapshotId =
        node.fenwick_maybe_parent()
        .transform(
            [&] (Node const parent)
            {
                return nodeToSnapshotId(repositoryStructure, parent);
            })
        .value_or(nullptr);

    // Step 2, changing nothing.
    if (node == Node::initial_value())
        backendDriver.checkImportableInitial(lock);

    // The snapshot the receive will produce, if the backend can know it in
    // advance: the exported snapshot's identity under this repository's name.
    auto const exported = driver::snapshotId(header.snapshotId);
    auto const expected = backendDriver.expectedImport(*exported, node, tag);

    // The backend's version, as this import's backend gives it: the blob is
    // sent afresh by it (step 4), whatever made the exported node. Asked
    // before anything is changed or received, so that a backend that cannot
    // say stops the export at its first node, with nothing to delete.
    auto const backendVersion =
        backend_version(repositoryStructure, backendDriver, ignoreVersionFailure);

    // Step 3: for node 0, mark the repository as the destination of an
    // unfinished export, durably, before anything is received. From here
    // until the import of N removes it, every other command refuses the
    // repository, so nothing an interruption leaves is ever acted on.
    if (node == Node::initial_value())
        repositoryStructure.createIncompleteRepository(
            { .last = last, .dataset = backendDriver.pretty() });

    auto scratch = repositoryStructure.emptyTemporarySnapshot();

    // No pipe in diffmonger: the receive reads standard input directly, from
    // just past the header (a dup shares the offset).
    auto pending =
        maybeParentSnapshotId
        ? backendDriver.importDiff(lock, *maybeParentSnapshotId, node, tag,
                                   FdOwner::dup_close_on_exec(STDIN_FILENO))
        : backendDriver.importInitial(lock, node, tag,
                                      FdOwner::dup_close_on_exec(STDIN_FILENO));
    auto const snapshotId = pending.finish();

    // Step 4: the stream must have been the node its header claims. If not,
    // incomplete-repository stays, and the repository is refused until it is
    // deleted. A backend that cannot know the identifier in advance skips this.
    if (expected && !(*snapshotId == *expected))
        throw std::runtime_error(
            "Imported node " + std::to_string(node.value) + ": the snapshot received is "
            + snapshotId->pretty_diagnostics() + ", but export's header named "
            + exported->pretty_diagnostics() + ", so " + expected->pretty_diagnostics()
            + " was expected. The stream is not the node its header claims. The "
            "repository is incomplete and every command but snapshot-import refuses it: "
            "delete it and the dataset " + backendDriver.pretty() + ", and run "
            "the export again.");

    // Step 4, for node 0: the user's command, between the receive and the
    // send that the build makes. Standard input from /dev/null (an empty
    // FdOwner): import's own is the export stream. Not given the lock
    // (design.md §4.1).
    if (node == Node::initial_value() && afterInitialReceive)
        try
        {
            systemvp_throw_on_failure(*afterInitialReceive);
        } catch (command_failed const &e)
        {
            throw std::runtime_error(
                "Imported node 0, but after-initial-receive failed: "
                + std::string(e.what()) + ". The repository is incomplete and "
                "every command but snapshot-import refuses it: delete it and the "
                "dataset " + backendDriver.pretty() + ", and run the export again.");
        }

    // Step 4: build and commit the node from the snapshot just received,
    // durable once its receive has ended ({concept:durable-backend}), with
    // the exported timestamp.
    store_snapshot(repositoryStructure,
                   std::move(scratch),
                   node,
                   header.timestamp,
                   *snapshotId,
                   maybeParentSnapshotId.get(),
                   publicKeys,
                   backendVersion,
                   backendDriver);

    // Step 5: finish it as snapshot does. Its deletions find nothing: the
    // export replays only nodes alive at its last node. For N, the removal of
    // incomplete-repository is the export's last step, after the breadcrumb
    // write is durable (design.md §4.4).
    finish_node(repositoryStructure, backendDriver, node);
    if (node == last)
        repositoryStructure.removeIncompleteRepository();
}


Node choose_node(RepositoryStructure const &repositoryStructure,
                 std::optional<NodeChoice> const choice)
{
    // The one listing (design.md §5.2), and the head L: with no breadcrumb,
    // the highest present node (§3.4). Reading commands trust exactly what
    // the breadcrumb records, and never evaluate quarantine (§5).
    auto const present = repositoryStructure.listNodeDirectories();
    auto const &breadcrumb = repositoryStructure.getBreadcrumb();
    if (!breadcrumb && present.empty())
        throw std::runtime_error("The repository holds no node. Nothing was changed.");
    Node const head = breadcrumb ? breadcrumb->head() : *present.rbegin();
    std::string const L = std::to_string(head.value);

    Categories const category(head);

    // R5 broken: only outside interference or an incomplete copy leaves the
    // head absent (design.md §3.4). Then there is no default.
    auto const refuse_without_head = [&]
    {
        NodeSet restorable;
        for (Node const k: present)
            if (category(k) != Category::leftover && fenwick_path_present(k, present))
                restorable.insert(k);
        return CorruptRepository(
            "The breadcrumb's head, node " + L + ", is absent (only outside interference "
            "or an incomplete copy can cause this), so there is no default and node=trusted "
            "cannot be used. "
            + (restorable.empty() ? std::string("No node can be restored.")
               : "Nodes that can be restored, to name with node=: " + node_list(restorable)
                 + ".")
            + " Nothing was changed.");
    };

    Node const chosen =
        [&]
        {
            // node=latest, and nodes waiting with no node=, read as list-nodes
            // reads ({concept:honest-prefix}).
            if (choice)
                switch (choice->kind)
                {
                case NodeChoice::Kind::number:
                    return choice->number;
                case NodeChoice::Kind::trusted:
                    if (!present.contains(head))
                        throw refuse_without_head();
                    return head;
                case NodeChoice::Kind::latest:
                    if (auto const prefix = read_honest_prefix(repositoryStructure, present);
                        !prefix.readable.empty())
                        return prefix.readable.back().node;
                    else if (!prefix.stop)
                        // No node is present, and so (refused above without
                        // one) a breadcrumb names an absent head: R5 broken.
                        throw refuse_without_head();
                    else
                        throw std::runtime_error(
                            "There is no latest node: " + unreadable_message(*prefix.stop, "used")
                            + ". Nothing was changed.");
                }

            // No node=: L, unless nodes are waiting above it.
            if (!present.contains(head))
                throw refuse_without_head();
            if (*present.rbegin() <= head)
                return head;

            // design.md §8.4: fail and ask (design-rationale.md, "Why restore asks").
            auto const prefix = read_honest_prefix(repositoryStructure, present);
            std::string message = "Nodes are waiting above the breadcrumb's head, node " + L
                + ", not yet trusted:";
            for (auto const &r: prefix.readable)
                if (head < r.node)
                    message += "\n  node " + std::to_string(r.node.value) + ", "
                        + show_timestamp(r.timestamp);
            if (prefix.stop)
                message += "\n  " + unreadable_message(*prefix.stop, "offered");
            message += "\nChoose one: ";
            if (!prefix.readable.empty())
                message += "node=latest for node "
                    + std::to_string(prefix.readable.back().node.value)
                    + ", the newest that list-nodes lists, or ";
            message += "node=trusted for node " + L + ", the breadcrumb's head. "
                "Nothing was changed.";
            throw std::runtime_error(message);
        }();

    std::string const N = std::to_string(chosen.value);
    if (!present.contains(chosen))
        throw std::runtime_error("Node " + N + " is not present: it has been deleted, or "
                                 "never existed. Nothing was changed.");
    // design.md §8.4: refused although its Fenwick path is present (R7).
    if (category(chosen) == Category::leftover)
        throw std::runtime_error(
            "Node " + N + " is left over: it is dead at the breadcrumb's head, node " + L
            + ", and should already have been deleted, so it is not used. Nothing was changed.");
    // R7 broken, which only outside interference or an incomplete copy can do.
    if (auto const missing = missing_from_fenwick_path(chosen, present); !missing.empty())
        throw CorruptRepository(
            "Node " + N + " cannot be restored: its Fenwick path lacks " + node_list(missing)
            + " (only outside interference or an incomplete copy can cause this). Nothing "
            "was changed.");
    return chosen;
}


void restore(RepositoryStructure &repositoryStructure,
             BackendDriver &backendDriver,
             RestoreParams const &params)
{
    auto const &lock = repositoryStructure.getLock();
    Node const target = params.node;

    // The Fenwick path in increasing order: each node comes right after its
    // Fenwick parent.
    NodeSet path;
    target.fenwick_path_inc_root([&] (Node const k) { path.insert(k); });

    // Every id on the path, and no other, is read before anything reaches
    // the backend: one that cannot be read fails the restore, naming it,
    // having sent nothing (design.md §8.4, {concept:honest-prefix}).
    struct Step
    {
        NodeEntry entry;
        std::unique_ptr<BackendDriver::SnapshotId> snapshotId;
    };
    std::vector<Step> steps;
    for (Node const k: path)
        try
        {
            auto entry = repositoryStructure.readNodeEntry(k);
            auto snapshotId = driver::snapshotId(entry.snapshotId);
            steps.push_back({std::move(entry), std::move(snapshotId)});
        } catch (std::runtime_error const &e)
        {
            throw std::runtime_error(
                "Cannot restore node " + std::to_string(target.value) + ": the id of node "
                + std::to_string(k.value) + (k == target ? "" : ", on its Fenwick path,")
                + " cannot be read (" + e.what() + "). Nothing was sent to the backend.");
        }
    for (auto const &step: steps)
    {
        std::string const cannot = "Cannot restore node " + std::to_string(target.value)
            + ", and nothing was sent to the backend";
        check_session_key(step.entry, params.secret != nullptr, cannot);
        check_belongs(repositoryStructure, step.entry, cannot);
    }

    bool received = false;

    for (size_t i = 0; i != steps.size(); ++i)
    {
        auto const &[entry, snapshotId] = steps[i];

        std::cerr << "restoring snapshot: " + snapshotId->pretty_diagnostics() << std::endl;
        // An interrupted restore is continued by running it again (§8.4).
        if (backendDriver.exists(lock, *snapshotId))
        {
            std::cerr << "(skipped)\n";
            continue;
        }
        received = true;
        stream_node(
            repositoryStructure,
            params.secret,
            entry,
            {},
            [&] (FdOwner in) -> PidOwner
            {
                return i == 0
                    ? backendDriver.restoreInitial(lock, *snapshotId, std::move(in))
                    // The step before is the Fenwick parent.
                    : backendDriver.restoreDiff(lock, *steps[i - 1].snapshotId,
                                                *snapshotId, std::move(in));
            });
    }

    // design.md §8.4: once anything is received, the dataset ends at the
    // target, since each receive discards every later snapshot, and so every
    // later node of the path is received too. If nothing was, the whole path
    // is present and the dataset may be anywhere after the target: roll back
    // to it.
    if (!received)
    {
        std::cerr << "rolling back to snapshot: " << steps.back().snapshotId->pretty_diagnostics()
                  << " (every later snapshot, and every change since it, is discarded)"
                  << std::endl;
        backendDriver.rollback(lock, *steps.back().snapshotId);
    }
}


// design.md §8.5, {concept:import-receives}: export only reads. It runs no
// backend and touches no dataset; snapshot-import receives each node itself.
ExitStatus export_repository(RepositoryStructure const &repositoryStructure,
                             ExportParams const &exportParams)
{
    always_assert(exportParams.importCommand != nullptr, "export: the command to run");

    Node const last = exportParams.node;

    // The replayed nodes: the present nodes of alive-after(N), in increasing
    // order. Nothing dead at N is exported (design.md §8.5). alive-after(N) is
    // closed under Fenwick parents; its present nodes must be too, or the
    // export would fail part-way, so that is checked before anything starts.
    NodeSet nodes;
    last.alive_after(
        [&] (Node const node)
        {
            if (repositoryStructure.nodeExists(node))
                nodes.emplace(node);
        });

    // A present node whose Fenwick parent is absent breaks R7: pruning
    // deletes in decreasing order, so no interruption leaves a node without
    // its parent, and only outside interference does. (alive-after(N) holds
    // the parent, so a present parent is in nodes.)
    for (Node const node: nodes)
        if (auto const parent = node.fenwick_maybe_parent();
            parent && !nodes.contains(*parent))
            throw CorruptRepository(
                "Cannot export: node " + std::to_string(node.value)
                + " is present but its Fenwick parent " + std::to_string(parent->value)
                + " is not: the repository is corrupt (invariant R7). Nothing was started.");

    // Every id to replay is read before any command is started; export
    // reads none above N ({concept:honest-prefix}, design.md §8.5). One that
    // cannot be read on N's Fenwick path fails the export; one off it is
    // left out, with every node to replay whose Fenwick path contains it, so
    // that what is replayed stays closed under Fenwick parents.
    NodeSet path;
    last.fenwick_path_inc_root([&] (Node const k) { path.insert(k); });
    std::vector<NodeEntry> entries;
    std::vector<Unreadable> unreadable;
    NodeSet leftOut;
    for (Node const node: nodes)
    {
        // A parent comes before its children, in increasing order.
        if (auto const parent = node.fenwick_maybe_parent();
            parent && leftOut.contains(*parent))
        {
            // The parent of a node on N's path is on it, and would have failed.
            always_assert(!path.contains(node), "export: a node left out is off N's path");
            leftOut.insert(node);
            continue;
        }
        try
        {
            entries.push_back(read_id(repositoryStructure, node).entry);
        } catch (std::runtime_error const &e)
        {
            if (path.contains(node))
                throw std::runtime_error(
                    "Cannot export up to node " + std::to_string(last.value) + ": the id of "
                    "node " + std::to_string(node.value)
                    + (node == last ? "" : ", on its Fenwick path,") + " cannot be read ("
                    + e.what() + "). Nothing was started.");
            unreadable.push_back({node, e.what()});
            leftOut.insert(node);
        }
    }
    // Before any command is started: a node sealed, with no secret given,
    // would pass ciphertext on; and one that does not belong with its parent
    // could not be received.
    for (auto const &nodeEntry: entries)
    {
        std::string const cannot = "Cannot export up to node " + std::to_string(last.value)
            + ", and nothing was started";
        check_session_key(nodeEntry, exportParams.secret != nullptr, cannot);
        check_belongs(repositoryStructure, nodeEntry, cannot);
    }

    for (auto const &nodeEntry: entries)
    {
        Node const node = nodeEntry.node;

        // Serialised before the import command is started, so that nothing
        // can throw between starting it and writing to it.
        auto const header = serialiseExportHeader(
            ExportHeader{ .driver = driver::identity.identifier,
                          .last = last,
                          .node = node,
                          .timestamp = nodeEntry.timestamp,
                          .snapshotId = nodeEntry.snapshotId });

        std::cerr << "exporting node " << node.value << "\n";

        try
        {
            stream_node(repositoryStructure, exportParams.secret, nodeEntry, header,
                        [&] (FdOwner in)
                        {
                            // Not given the repository lock (design.md §4.1):
                            // only zfs commands keep it.
                            return systemvp3(*exportParams.importCommand, std::move(in));
                        });
        } catch (command_failed const &e)
        {
            throw std::runtime_error("Snapshot command failed: " + std::string(e.what()));
        }
    }

    if (leftOut.empty())
        return ExitStatus::SUCCESS;

    std::string message = "export-repository: warning: nodes left out of the export: "
        + node_list(leftOut) + ". ";
    for (auto const &u: unreadable)
        message += "The id of node " + std::to_string(u.node.value) + " cannot be read ("
            + u.why + "). ";
    if (leftOut.size() != unreadable.size())
        message += "The others' Fenwick paths contain such a node. ";
    message += "Node " + std::to_string(last.value) + " is above an id that cannot be "
        "read, so it came from the sender after it misbehaved, unless the disk or a copy of "
        "this repository is damaged. Every other node was exported.\n";
    std::cerr << message;
    return ExitStatus::PARTIAL_FUNCTIONALITY;
}

namespace {

/*
 * show-init and show-mirror-config (design.md §8.10, §8.12): the arguments
 * as stored, unparsed. By default on one line, each quoted for the shell,
 * after prefix (quoted likewise); with nullsep, the stored arguments alone,
 * each followed by a NUL byte.
 *
 * {concept:requires-bash}: the quoting is bash's own printf %q, so that
 * bash reads the line back as exactly the arguments stored (design.md
 * §4.10). The only place diffmonger runs bash.
 */
void print_arguments(std::vector<std::string> const &prefix,
                     std::vector<std::string> const &arguments,
                     bool const nullsep)
{
    if (nullsep)
    {
        for (auto const &argument: arguments)
            printf("%s%c", argument.c_str(), '\0');
    } else
    {
        std::vector<std::string> command = {
            "bash",
            "-c",
            "printf '%q' \"$0\"; "
            "printf ' %q' \"$@\"; "
            "printf '\n'" };
        for (auto const *const part: {&prefix, &arguments})
            command.insert(command.end(), part->begin(), part->end());

        systemvp_throw_on_failure(*ExternalCommand::local(std::move(command)));
    }
}

}

void show_init(RepositoryStructure const &repositoryStructure,
               ShowInitParams const &showInitParams)
{
    // The repository as given on the command line (design.md §8.10).
    print_arguments({programName(), "init",
                     parser::assigned("R", repositoryStructure.getRepository().native())},
                    repositoryStructure.getInitArgs().arguments, showInitParams.nullsep);
}

void show_mirror_config(RepositoryStructure const &repositoryStructure, bool const nullsep)
{
    // The repository as given on the command line (design.md §8.12).
    print_arguments({programName(), "init-mirror",
                     parser::assigned("R", repositoryStructure.getRepository().native())},
                    repositoryStructure.readMirrorConfig().arguments, nullsep);
}

void set_mirror_config(RepositoryStructure &repositoryStructure, MirrorConfig const &mirrorConfig)
{
    // A mirror is made only by init-mirror and its first receive; this
    // command only changes one (design.md §8.11).
    if (!repositoryStructure.hasMirrorConfig())
        throw std::runtime_error(
            repositoryStructure.getRepository().native() + " has no mirror-config: it is "
            "not a mirror, and set-mirror-config only changes one (a mirror is made by "
            "init-mirror). Nothing was changed.");
    repositoryStructure.writeMirrorConfig(mirrorConfig);
}

namespace {

/** A node that list-nodes prints: what it shows of its id, and its category. */
struct Listed
{
    HonestPrefix::Readable id;
    Category category;
};

/*
 * Whether list-nodes prints the nodes of a category (design.md §8.3): the
 * table, without show=, prints every node; show= prints the trusted nodes,
 * the quarantined, or both, and never a leftover.
 */
bool prints(std::optional<ListNodesShow> const show, Category const category)
{
    if (!show)
        return true;
    if (category == Category::trusted)
        return *show != ListNodesShow::quarantined;
    if (category == Category::quarantined)
        return *show != ListNodesShow::trusted;
    return false;
}

std::string category_name(Category const category)
{
    if (category == Category::trusted)
        return "trusted";
    if (category == Category::quarantined)
        return "quarantined";
    return "left over (to be deleted)";
}

/*
 * What list-nodes prints on standard output (design.md §8.3): with show=,
 * the bare node numbers, one per line; without, the table, a header row
 * and then a row per node, in aligned columns.
 */
void print_listing(std::optional<ListNodesShow> const show, std::vector<Listed> const &listed)
{
    if (show)
    {
        for (auto const &l: listed)
            std::cout << l.id.node.value << "\n";
        return;
    }

    struct Row { std::string node, timestamp, snapshot, status; };
    std::vector<Row> rows{{"node", "timestamp", "snapshot", "status"}};
    for (auto const &l: listed)
        rows.push_back({std::to_string(l.id.node.value),
                        show_timestamp(l.id.timestamp),
                        escapedForDisplay(l.id.snapshotName),
                        category_name(l.category)});
    // Every column but the last is padded to its widest entry.
    auto const width = [&] (std::string Row::*const column)
    {
        std::size_t w = 0;
        for (auto const &row: rows)
            w = std::max(w, (row.*column).size());
        return w;
    };
    std::size_t const nodeWidth = width(&Row::node);
    std::size_t const timestampWidth = width(&Row::timestamp);
    std::size_t const snapshotWidth = width(&Row::snapshot);
    for (auto const &row: rows)
        std::cout << std::format("{:>{}}  {:<{}}  {:<{}}  {}\n",
                                 row.node, nodeWidth, row.timestamp, timestampWidth,
                                 row.snapshot, snapshotWidth, row.status);
}

}

ExitStatus list_nodes(RepositoryStructure const &repositoryStructure,
                      std::optional<ListNodesShow> const show)
{
    // The one listing, an exact record of the nodes present (design.md
    // §5.2), and the id of each, read in increasing order up to the first
    // that cannot be read ({concept:honest-prefix}): an honest sender never
    // sends one, and ingestion carries the backend's identifier unchecked,
    // so every node from there up came from the sender after it misbehaved,
    // and none is printed. Nothing else decides what is printed: every
    // present node above L is listed, whatever any alive-after set says
    // (§8.3).
    auto const present = repositoryStructure.listNodeDirectories();
    auto const [readable, stop] = read_honest_prefix(repositoryStructure, present);

    // The head L: with no breadcrumb, the highest present node (§3.4). With
    // neither, there is no node: nothing to list or warn of.
    auto const &breadcrumb = repositoryStructure.getBreadcrumb();
    if (!breadcrumb && present.empty())
    {
        print_listing(show, {});
        return ExitStatus::SUCCESS;
    }
    Node const head = breadcrumb ? breadcrumb->head() : *present.rbegin();
    Categories const category(head);

    std::vector<Listed> listed;
    for (auto const &id: readable)
        if (Category const c = category(id.node); prints(show, c))
            listed.push_back({id, c});
    print_listing(show, listed);

    // The warnings (§8.3), each given only with the kind of node it
    // concerns, so that a script that asks only for trusted nodes never sees
    // quarantine's; but every mode learns that its list stopped short.
    std::vector<std::string> warnings;

    // 1. The trusted set is damaged: the head absent, which only outside
    // interference or an incomplete copy can cause (R5), or its id
    // unreadable, which a forged node that passed quarantine can cause too.
    if (prints(show, Category::trusted))
    {
        if (!present.contains(head))
            warnings.push_back(
                "the trusted set is damaged: node " + std::to_string(head.value)
                + ", the breadcrumb's head, is absent (only outside interference or an "
                "incomplete copy can cause this)");
        else if (stop && stop->node == head)
            warnings.push_back(
                "the trusted set is damaged: the id of node " + std::to_string(head.value)
                + ", the breadcrumb's head, cannot be read");
    }

    // 2. A printed node cannot be restored: R7 broken.
    for (auto const &l: listed)
        if (auto const missing = missing_from_fenwick_path(l.id.node, present);
            !missing.empty())
            warnings.push_back(
                "node " + std::to_string(l.id.node.value) + " cannot be restored: its "
                "Fenwick path lacks " + node_list(missing) + " (only outside interference or an "
                "incomplete copy can cause this)");

    // 4. The listing stopped.
    if (stop)
        warnings.push_back(unreadable_message(*stop, "listed"));

    std::cout.flush();
    for (auto const &warning: warnings)
        std::cerr << "list-nodes: warning: " << warning << "\n";
    return stop ? ExitStatus::PARTIAL_FUNCTIONALITY : ExitStatus::SUCCESS;
}

namespace {

/*
 * A node's backend version text out of its id, decrypted if the repository
 * is encrypted (secret given exactly then); or why it cannot be had, which
 * dump-backend-versions says in the text's place.
 */
std::expected<std::string, std::string>
read_backend_version(NodeEntry const &entry, keys::RepositorySecret const *const secret)
{
    if (bool(secret) != entry.sealedSessionKey.has_value())
        return std::unexpected(secret ? "the id holds no session key, but encryption is enabled"
                                      : "the id holds a session key, but encryption is disabled");
    if (!secret)
        return std::string(reinterpret_cast<char const *>(entry.backendVersion.data()),
                           entry.backendVersion.size());
    if (auto text = secret->openBackendVersion(*entry.sealedSessionKey, entry.backendVersion))
        return std::move(*text);
    return std::unexpected("it does not decrypt: it or the node's session key was altered, or "
                           "the session key was sealed to other keys than the repository's");
}

}

ExitStatus dump_backend_versions(RepositoryStructure const &repositoryStructure,
                                 keys::RepositorySecret const *const secret)
{
    // Read as list-nodes reads, one id at a time: nothing is kept of a node
    // but the last text shown, for the next to be compared with.
    struct Shown { Node node; std::string text; };
    std::optional<Shown> shown;
    NodeSet withoutText;
    std::optional<Unreadable> stop;
    bool first = true;

    for (Node const node: repositoryStructure.listNodeDirectories())
    {
        std::optional<NodeEntry> entry;
        try
        {
            entry = read_id(repositoryStructure, node).entry;
        } catch (std::runtime_error const &e)
        {
            stop = Unreadable{node, e.what()};
            break;
        }

        // Whatever begins at the margin is diffmonger's, and a heading
        // begins with ===; whatever is indented is the text recorded, a line
        // to a line, escaped as every text from outside is: a text cannot
        // pass for a heading, or for diffmonger's words.
        std::cout << (first ? "" : "\n") << "=== Node " << node.value << " ("
                  << show_timestamp(entry->timestamp) << ") ===\n";
        first = false;

        auto const text = read_backend_version(*entry, secret);
        if (!text)
        {
            std::cout << "(cannot be read: " << text.error() << ")\n";
            withoutText.insert(node);
        } else if (shown && shown->text == *text)
            std::cout << "(same as node " << shown->node.value << ")\n";
        else
        {
            if (text->empty())
                std::cout << "(empty)\n";
            else
            {
                // The newline that ends the text ends its last line.
                std::string_view rest = *text;
                rest.remove_suffix(rest.ends_with('\n'));
                for (size_t at = 0; at <= rest.size(); )
                {
                    size_t const end = std::min(rest.find('\n', at), rest.size());
                    std::cout << "    " << escapedForDisplay(rest.substr(at, end - at)) << "\n";
                    at = end + 1;
                }
            }
            shown = Shown{node, *text};
        }
    }

    std::cout.flush();
    if (!withoutText.empty())
        std::cerr << "dump-backend-versions: warning: the backend version of "
                  << (withoutText.size() == 1 ? "node " : "nodes ") << node_list(withoutText)
                  << " cannot be read\n";
    if (stop)
        std::cerr << "dump-backend-versions: warning: " << unreadable_message(*stop, "dumped")
                  << "\n";
    return stop || !withoutText.empty() ? ExitStatus::PARTIAL_FUNCTIONALITY : ExitStatus::SUCCESS;
}

/*
 * verify (design.md §8.15). Every problem is a CorruptRepository: none of
 * them is a state an interruption leaves (CorruptRepository.hpp), since
 * every file reaches its place whole, by a rename or before
 * diffmonger-version (§4.2, §4.9), and every invariant checked holds at
 * every instant (repository-invariants.md). Opening the repository has
 * already checked diffmonger-version (R0), initargs' checksum, and the
 * breadcrumb (R2), and refused an unfinished export (§4.6).
 */
void verify(RepositoryStructure const &repositoryStructure,
            std::function<void(MirrorConfig const &)> const &parseMirrorConfig)
{
    auto const corrupt = [] (std::string const &what) { return CorruptRepository(what); };

    // 1. The layout (design.md §2).
    repositoryStructure.checkLayout();

    // 2. The identity, each file read with its checksum and decoded by its
    // one reader ({concept:file-checksum}), initargs and mirror-config
    // parsed: R13 and R14.
    auto const present = repositoryStructure.listNodeDirectories();
    auto const fingerprints = repositoryStructure.listKeyEntries();
    auto const &breadcrumb = repositoryStructure.getBreadcrumb();
    if (repositoryStructure.hasRepositoryUuid())
        (void) repositoryStructure.getRepositoryUuid();
    auto const publicKeys = repositoryStructure.readPublicKeys();
    std::optional<bool> encryption;
    if (repositoryStructure.hasSource())
    {
        if (!repositoryStructure.hasRepositoryUuid())
            throw corrupt("It has initargs but no repository-uuid (R13)");
        encryption = repositoryParams(repositoryStructure.getInitArgs()).encryption;
        if (*encryption != publicKeys.has_value())
            throw corrupt(*encryption ? "Its initargs enable encryption, but it has no "
                                        "keys/public (R14)"
                                      : "Its initargs disable encryption, but it has "
                                        "keys/public (R14)");
    } else if (!present.empty() || !fingerprints.empty() || breadcrumb)
        throw corrupt("It has no initargs, as a mirror with no source yet, but holds nodes, "
                      "key slots or a breadcrumb, which such a mirror never does (R13)");
    for (auto const &fingerprint: fingerprints)
    {
        auto const entry = repositoryStructure.readKeyEntry(fingerprint);
        if (auto const *const slot = std::get_if<KeySlot>(&entry);
            slot && !(publicKeys && keys::validSlot(*slot, fingerprint, *publicKeys)))
            throw corrupt("The key slot " + fingerprint.text() + " is not valid under "
                          "keys/public: it is not named by its fingerprint, or its "
                          "signature does not verify (R14)");
    }
    if (repositoryStructure.hasMirrorConfig())
        parseMirrorConfig(repositoryStructure.readMirrorConfig());

    // 3. R5.
    if (breadcrumb && !present.contains(breadcrumb->head()))
        throw corrupt("The breadcrumb's head, node " + std::to_string(breadcrumb->head().value)
                      + ", is not present (R5)");

    // 4. Every node, in increasing order, so that node 0, on which every
    // other depends, comes first. readNodeEntry() checks the id's checksum,
    // that it decodes and that it names its node, and leaves the backend's
    // identifier in it undecoded: that is the backend's, and a mirror stores
    // it as its sender sent it. A node is present only with initargs (R13),
    // so encryption is known.
    std::vector<std::byte> buffer(1 << 20);
    std::optional<timestamp_t> previous;
    for (Node const node: present)
    {
        auto const entry = repositoryStructure.readNodeEntry(node);
        auto const N = std::to_string(node.value);

        check_session_key(entry, *encryption, "Node " + N);

        if (auto const missing = missing_from_fenwick_path(node, present); !missing.empty())
            throw corrupt("Node " + N + " cannot be restored: its Fenwick path lacks "
                          + node_list(missing) + " (R7)");
        check_belongs(repositoryStructure, entry, "Node " + N + " cannot be restored");

        if (previous && entry.timestamp < *previous)
            throw corrupt("Node " + N + "'s timestamp is below that of the node before it "
                          "(R11)");
        previous = entry.timestamp;

        auto const blob = repositoryStructure.createPayloadFdForReading(node);
        Checksummer<std::tuple_size_v<NodeEntry::BlobChecksum>> checksummer;
        while (size_t const n = ioutil::readBytes(blob, buffer))
            checksummer.update(std::span(buffer).first(n));
        if (checksummer.checksum() != entry.checksum)
            throw corrupt("Node " + N + ": its blob does not match the checksum in its id: "
                          "it is damaged");
    }
}

}
