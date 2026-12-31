#include "Mirroring.hpp"
#include "Driver.hpp"

#include "EncryptionUtil.hpp"
#include "Formats.hpp"
#include "Keys.hpp"
#include "NodeUtil.hpp"
#include "RepositoryParams.hpp"
#include "assert.hpp"
#include "sysutil-extra.hpp"

#include <diffmonger/util/Message.hpp>
#include <diffmonger/util/Serialisation.hpp>
#include <diffmonger/util/ioutil.hpp>
#include <diffmonger/util/sysutil.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <iostream>
#include <optional>
#include <ranges>
#include <string>
#include <system_error>
#include <variant>

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace diffmonger {

namespace {

/**
 * design.md §9.3: the most nodes a mirror holds above its breadcrumb, or
 * in all with no breadcrumb. A backstop against a sender feeding rogue
 * nodes for ever; honest use is far below it.
 */
constexpr uint64_t ingestionLimit = 1'000'000;

std::string describe(Node const node) { return "node " + std::to_string(node.value); }


/*
 * The stream's encoding (design.md §9.6): the content of diffmonger-version
 * first, unframed, then messages of at most streamMessageMaxSize bytes, each
 * of which must decode exactly.
 */

// This build's pair, which is its repository's (design.md §4.0).
RepositoryVersion version()
{
    return {protocolVersion, driver::identity.identifier};
}

void writeVersion(FdOwner const &out)
{
    ioutil::write(out, serialisation::encode(version()));
}

// Exactly 32 bytes, refused unless this build's, before anything else is
// read: a sender and a mirror of two drivers are refused here
// ({concept:driver-per-build}).
void readVersion(FdOwner const &in)
{
    std::array<std::byte, RepositoryVersion::size> bytes;
    if (ioutil::readBytes(in, bytes) != bytes.size()
        || serialisation::decodeExactly<RepositoryVersion>(bytes) != version())
        throw std::runtime_error(
            "the other end did not begin with this build's protocol version and driver ("
            + protocolVersion.ascii() + ", " + driver::identity.identifier.ascii()
            + "): it runs another version of diffmonger, or another driver's build, it "
            "failed before it began, or something wrote into the stream before it (a "
            "shell startup file, say)");
}

template <typename T>
void writeMessage(FdOwner const &out, T const &message)
{
    ioutil::writeSizePrefixedMessage(out, serialisation::encode(message));
}

template <typename T>
T readMessage(FdOwner const &in, std::string const &what)
{
    auto const bytes = ioutil::readSizePrefixedMessage(in, streamMessageMaxSize);
    try
    {
        return serialisation::decodeExactly<T>(bytes);
    } catch (std::runtime_error const &e)
    {
        throw std::runtime_error("malformed " + what + " (" + e.what() + ")");
    }
}

/**
 * Copies exactly n bytes from in to sink, a chunk at a time; throws, with
 * cutOff, if in ends first. n is a count, never an allocation.
 */
template <typename Sink>
void copyExactly(FdOwner const &in, uint64_t n, Sink const &sink, std::string const &cutOff)
{
    std::array<std::byte, 1 << 16> buffer;
    while (n != 0)
    {
        auto const chunk = std::span(buffer).first(std::min<uint64_t>(n, buffer.size()));
        auto const got = ioutil::readBytes(in, chunk);
        if (got != 0)
            sink(chunk.first(got));
        if (got != chunk.size())
            throw std::runtime_error(cutOff);
        n -= got;
    }
}

/**
 * readMessage() of what the stream must still hold: a failure to read it
 * means the stream was cut off (design.md §9.2 step 5).
 */
template <typename T>
T readExpected(FdOwner const &in, std::string const &what)
{
    try
    {
        return readMessage<T>(in, what);
    } catch (std::runtime_error const &e)
    {
        throw std::runtime_error("the stream was cut off, or is not send's, where "
                                 + what + " was expected (" + e.what() + ")");
    }
}

/*
 * send (design.md §8.9 steps 3 and 4).
 */
void sendSession(RepositoryStructure const &repository, FdOwner const &in, FdOwner const &out)
{
    writeVersion(out);
    readVersion(in);
    auto const report = readMessage<MirrorReport>(in, "report");

    // Only so that a misdirected send fails early; receive makes every
    // check itself (design.md §8.9).
    auto const uuid = repository.getRepositoryUuid();
    if (report.repositoryUuid && *report.repositoryUuid != uuid)
        throw std::runtime_error(
            "the mirror's repository-uuid is " + report.repositoryUuid->ascii()
            + ", not this repository's " + uuid.ascii() + ": it mirrors another repository. "
            "Nothing was sent.");

    // In a source, an unfinished L + 1 included, and in a mirror, its
    // quarantined nodes (design.md §8.9).
    auto const present = repository.listNodeDirectories();

    // Each file as its bytes on disk (design.md §9.6): each is read whole
    // and checked, so its encoding is exactly what was read.
    SenderIdentity identity{
        .repositoryUuid = uuid,
        .initargs = serialisation::encode(repository.getInitArgs()),
        .publicKeys = {},
        .keyEntries = {},
        .newest = {}};
    if (auto const publicKeys = repository.readPublicKeys())
        identity.publicKeys = serialisation::encode(*publicKeys);
    for (auto const &fingerprint: repository.listKeyEntries())
        identity.keyEntries.push_back(
            {fingerprint, serialisation::encode(repository.readKeyEntry(fingerprint))});
    if (!present.empty())
        identity.newest = NodeVersion{*present.rbegin(),
                                      idChecksum(repository.readNodeEntry(*present.rbegin()))};
    writeMessage(out, identity);

    // Every present node above the mirror's greatest, in increasing order. If
    // there is none, whether the mirror is level with this repository or has
    // nodes it lacks is receive's to say (design.md §9.2 step 4).
    for (Node const node: present)
    {
        if (report.greatest && !(*report.greatest < node))
            continue;

        auto const id = serialisation::encode(repository.readNodeEntry(node));
        auto const blob = repository.createPayloadFdForReading(node);
        struct stat st;
        if (fstat(blob.get(), &st) != 0)
            throw std::system_error(errno, std::system_category(),
                                    "fstat of the blob of " + describe(node));

        std::cerr << "sending " << describe(node) << "\n";
        writeMessage(out, std::optional<SentNode>{SentNode{id, static_cast<uint64_t>(st.st_size)}});
        copyExactly(blob, static_cast<uint64_t>(st.st_size),
                    [&] (std::span<std::byte const> const data) { ioutil::write(out, data); },
                    "the blob of " + describe(node) + " ended before its length");
    }

    writeMessage(out, std::optional<SentNode>{});
}

/*
 * receive's ingestion (design.md §9.2). Each refusal throws, ending
 * ingestion: nothing more is read, and what was committed stays.
 */

std::runtime_error refused(std::string const &why)
{
    return std::runtime_error("refused: " + why);
}

// The refusal of a sender that has parted from this mirror, or is behind it
// (design.md §9.2, §17), why saying how it shows. The mirror cannot tell a
// source put back or recovered from one that was compromised, so the message
// gives the remedy of the first and the warning of the second.
std::runtime_error parted(std::string const &why)
{
    return refused(
        why + ". This mirror holds nodes that this sender does not have. If the sender was "
        "recovered from another copy of the repository, or put back to an older node, run "
        "discard on this mirror, after the node the sender was carried on from (design.md "
        "§8.16, §17): it then takes the sender's nodes. If neither was done, this mirror's "
        "nodes came from elsewhere, and the source may have been compromised");
}

// Step 2: the identity.
void takeIdentity(RepositoryStructure &repository, SenderIdentity const &identity)
{
    std::optional<PublicKeys> sentKeys;
    if (identity.publicKeys)
        try
        {
            sentKeys = serialisation::decodeExactly<PublicKeys>(*identity.publicKeys);
        } catch (std::runtime_error const &e)
        {
            throw refused("the keys/public sent is not " + std::to_string(PublicKeys::encodedSize)
                          + " bytes of public keys ("
                          + e.what() + ")");
        }

    // What the mirror has must be what is sent, whatever the mirror's state
    // ({concept:initiation-order}, design.md §4.9): once repository-uuid
    // exists, whatever an interrupted first session left is this source's.
    if (repository.hasRepositoryUuid())
    {
        auto const uuid = repository.getRepositoryUuid();
        if (identity.repositoryUuid != uuid)
            throw refused("the sender's repository-uuid is " + identity.repositoryUuid.ascii()
                          + ", not this mirror's " + uuid.ascii()
                          + ": it is another repository");
    }
    auto const myKeys = repository.readPublicKeys();
    if (myKeys && sentKeys != myKeys)
        throw refused("the sender's keys/public is not this mirror's");

    if (repository.hasSource())
    {
        if (sentKeys.has_value() != myKeys.has_value())
            throw refused(myKeys ? "the sender sent no keys/public, but this mirror has one"
                                 : "the sender sent a keys/public, but this mirror has none");
        return;
    }

    // No source yet (R13): the sender's files complete the identity.
    InitArgs initArgs;
    try
    {
        initArgs = serialisation::decodeExactly<InitArgs>(identity.initargs);
    } catch (std::runtime_error const &e)
    {
        throw refused(std::string("the sender's initargs do not decode (") + e.what() + ")");
    }
    bool encryption;
    try
    {
        // Its messages begin with "initargs".
        encryption = repositoryParams(initArgs).encryption;
    } catch (std::runtime_error const &e)
    {
        throw refused(std::string("the sender's ") + e.what());
    }
    if (encryption != sentKeys.has_value())
        throw refused(encryption ? "the sender's initargs enable encryption, but it sent no "
                                   "keys/public"
                                 : "the sender sent a keys/public, but its initargs disable "
                                   "encryption");
    repository.adoptSource(initArgs, sentKeys, identity.repositoryUuid);
}

// Step 3: one key entry (cryptographic-design.md §5.4).
void takeKeyEntry(RepositoryStructure &repository, PublicKeys const &publicKeys,
                  SentKeyEntry const &sent)
{
    auto const &fingerprint = sent.fingerprint;
    auto const name = "key entry " + fingerprint.text();

    KeyEntry entry;
    try
    {
        entry = serialisation::decodeExactly<KeyEntry>(sent.content);
    } catch (std::runtime_error const &e)
    {
        throw refused(name + " is neither a key slot nor a tombstone (" + e.what() + ")");
    }

    // The mirror's own entry, if it has one; one that does not parse is
    // unexpected, and refuses (readKeyEntry() throws).
    std::optional<KeyEntry> const mine =
        repository.keyEntryExists(fingerprint)
        ? std::optional(repository.readKeyEntry(fingerprint)) : std::nullopt;

    if (auto const *const slot = std::get_if<KeySlot>(&entry))
    {
        if (!keys::validSlot(*slot, fingerprint, publicKeys))
            throw refused("the slot " + fingerprint.text() + " sent is not valid under this "
                          "mirror's keys/public");
        if (!mine)
            repository.writeKeyEntry(fingerprint, *slot);
        else if (auto const *const mySlot = std::get_if<KeySlot>(&*mine))
        {
            if (!(*mySlot == *slot))
                throw refused("the slot " + fingerprint.text() + " sent differs from this "
                              "mirror's");
        } else if (!keys::retires(std::get<Tombstone>(*mine).token, *slot))
            throw refused("this mirror's tombstone " + fingerprint.text() + " does not retire "
                          "the slot sent");
        // Otherwise the slot is retired here: nothing is written.
        return;
    }

    auto const &tombstone = std::get<Tombstone>(entry);
    if (!mine)
        return;   // Cannot be checked, and nothing needs it.
    if (auto const *const mySlot = std::get_if<KeySlot>(&*mine))
    {
        if (!keys::retires(tombstone.token, *mySlot))
            throw refused("the tombstone " + fingerprint.text() + " sent does not retire this "
                          "mirror's slot");
        repository.writeKeyEntry(fingerprint, tombstone);
    } else if (!(std::get<Tombstone>(*mine) == tombstone))
        throw refused("the tombstone " + fingerprint.text() + " sent differs from this "
                      "mirror's");
}

// Step 4, before any node is read: that the sender has this mirror's greatest
// node, or newer ones. One that has newer ones and has parted from this
// mirror below is refused at the first node it sends (takeNodes()).
void checkNotBehind(RepositoryStructure const &repository, NodeSet const &present,
                    std::optional<NodeVersion> const &newest)
{
    if (present.empty())
        return;
    Node const greatest = *present.rbegin();
    std::string const mine = "this mirror's greatest node is " + std::to_string(greatest.value);

    if (!newest)
        throw parted(mine + ", and the sender has none");
    if (newest->node < greatest)
        throw parted(mine + ", and the sender's newest is "
                     + std::to_string(newest->node.value));
    if (newest->node == greatest
        && newest->idChecksum != idChecksum(repository.readNodeEntry(greatest)))
        throw parted(mine + ", which is also the sender's newest, but another version of it");
}

// Step 4: the nodes, until the end marker. present is the listing of
// snapshots/ (step 2 of design.md §8.2).
void takeNodes(RepositoryStructure &repository, FdOwner const &in, NodeSet present)
{
    uint64_t waiting = std::ranges::distance(
        present.lower_bound(node_after_head(repository.getBreadcrumb())), present.end());

    // The newest node's timestamp, for R11: read once, then that of each
    // node committed. Its id was readable when it was committed; if it is
    // not now, the state is unexpected, and the first node is refused.
    std::optional<timestamp_t> newestTimestamp;

    while (auto const sent = readExpected<std::optional<SentNode>>(in, "a node or the end marker"))
    {
        if (waiting >= ingestionLimit)
            throw std::runtime_error(
                "this mirror holds " + std::to_string(waiting) + " nodes above its breadcrumb, "
                "the limit (design.md §9.3): nothing more is ingested until pruning shortens "
                "the queue");

        NodeEntry entry;
        try
        {
            entry = serialisation::decodeExactly<NodeEntry>(sent->id);
        } catch (std::runtime_error const &e)
        {
            throw refused(std::string("a node's id is malformed (") + e.what() + ")");
        }
        Node const node = entry.node;

        // The id's codec refuses a number above tree::max_node; max_node
        // itself is refused here, so that every node held has a successor,
        // as untrusted_begin, one more than the breadcrumb's head, must be
        // a Node (design.md §9.2). Otherwise a forged node max_node, once
        // it passed quarantine, would stop discovery, and so pruning, in
        // every run.
        if (node.value >= tree::max_node)
            throw refused(describe(node) + " is above the largest node a repository may "
                          "hold, " + std::to_string(tree::max_node - 1));

        if (!present.empty())
        {
            Node const newest = *present.rbegin();
            if (!(newest < node))
                throw refused(describe(node) + " is not above this mirror's greatest node, "
                              + std::to_string(newest.value));

            // R11.
            if (!newestTimestamp)
                newestTimestamp = repository.readNodeEntry(newest).timestamp;
            if (entry.timestamp < *newestTimestamp)
                throw refused("the timestamp of " + describe(node) + " is below that of "
                              "this mirror's newest node, " + std::to_string(newest.value));
        }

        // Its Fenwick path without itself is its parent's.
        if (!node.isRoot())
        {
            if (auto const missing = missing_from_fenwick_path(node.fenwick_parent(), present);
                !missing.empty())
                throw refused(describe(node) + " lacks nodes of its Fenwick path: "
                              + node_list(missing));
            // The parent's checksum vouches for the whole path
            // ({concept:id-chain}).
            if (!repository.belongsWithParent(entry))
                throw parted(describe(node) + " was made from another version of its Fenwick "
                             "parent, " + describe(node.fenwick_parent())
                             + ", than this mirror holds");
        }

        auto scratch = repository.emptyTemporarySnapshot();
        BlobWriter blob{scratch.blob().dup_close_on_exec()};
        copyExactly(in, sent->blobLength,
                    [&] (std::span<std::byte const> const data) { blob.write(data); },
                    "the stream was cut off within " + describe(node));
        if (blob.checksum() != entry.checksum)
            throw refused("the blob of " + describe(node) + " does not match the checksum "
                          "in its id");

        // The id as sent: it decoded exactly, so it is its own encoding.
        repository.commit(std::move(scratch), entry);
        present.insert(node);
        newestTimestamp = entry.timestamp;
        ++waiting;
    }
}

void receiveSession(RepositoryStructure &repository, FdOwner const &in, FdOwner const &out)
{
    auto const present = repository.listNodeDirectories();

    // Step 1: the report, then the sender's protocol version and driver.
    writeVersion(out);
    writeMessage(out, MirrorReport{
        .repositoryUuid = repository.hasRepositoryUuid()
                          ? std::optional(repository.getRepositoryUuid()) : std::nullopt,
        .greatest = present.empty() ? std::nullopt : std::optional(*present.rbegin())});
    readVersion(in);

    // Step 2: the identity, which, in a mirror's first session, brings its
    // keys/public.
    auto const identity = readExpected<SenderIdentity>(in, "the identity");
    takeIdentity(repository, identity);

    // Step 3: every key entry, checked against the mirror's own keys/public,
    // as it now stands. A repository without one takes none.
    if (!identity.keyEntries.empty())
    {
        auto const publicKeys = repository.readPublicKeys();
        if (!publicKeys)
            throw refused("this mirror has no keys/public, so it takes no key entries, and "
                          "the sender sent " + std::to_string(identity.keyEntries.size()));
        for (auto const &entry: identity.keyEntries)
            takeKeyEntry(repository, *publicKeys, entry);
    }

    // Step 4: the nodes, to the end marker (step 5).
    checkNotBehind(repository, present, identity.newest);
    takeNodes(repository, in, present);
}

}

Stream::Stream(std::string who, std::unique_ptr<ExternalCommand> cmd)
    : who(std::move(who)), cmd(std::move(cmd))
{
    if (this->cmd)
        return;

    // Whatever was buffered for standard output goes out before it is
    // repointed, not into the stream later.
    std::fflush(stdout);
    std::cout.flush();
    input = FdOwner::dup_close_on_exec(STDIN_FILENO);
    output = FdOwner::dup_close_on_exec(STDOUT_FILENO);
    FdOwner::from_syscall(open("/dev/null", O_RDONLY | O_CLOEXEC), "open", "/dev/null")
        .dup2(STDIN_FILENO);
    FdOwner::dup_close_on_exec(STDERR_FILENO).dup2(STDOUT_FILENO);
}

void Stream::start()
{
    if (!cmd)
        return;

    auto toChild = FdPipePair::create(O_CLOEXEC);
    auto fromChild = FdPipePair::create(O_CLOEXEC);
    // Not given the repository lock (design.md §4.1): only backend commands
    // keep it.
    child = systemvp3(*cmd, std::move(toChild.read_end), std::move(fromChild.write_end));
    output = std::move(toChild.write_end);
    input = std::move(fromChild.read_end);
}

void Stream::close()
{
    input.reset();
    output.reset();
}

int Stream::finish(std::exception_ptr const failure)
{
    close();

    int const wstatus = child.isEmpty() ? 0 : child.wait();
    std::string const ended =
        wstatus == 0 ? ""
        : cmd->describe()
          + (WIFEXITED(wstatus) ? " exited with status " + std::to_string(WEXITSTATUS(wstatus))
                                : " was killed by signal " + std::to_string(WTERMSIG(wstatus)));

    if (failure)
        try
        {
            std::rethrow_exception(failure);
        } catch (std::runtime_error const &e)
        {
            throw std::runtime_error(who + ": " + e.what() + (ended.empty() ? "" : "; " + ended));
        }

    if (wstatus == 0)
        return 0;
    if (!WIFEXITED(wstatus))
        throw std::runtime_error(who + ": " + ended);
    std::cerr << who << ": " << ended << "\n";
    return WEXITSTATUS(wstatus);
}

int send(RepositoryStructure const &repository, Stream &stream)
{
    std::exception_ptr failure;
    try
    {
        repository.syncNodes();
        stream.start();
        sendSession(repository, stream.in(), stream.out());
    } catch (std::system_error const &e)
    {
        failure = e.code() == std::errc::broken_pipe
            ? std::make_exception_ptr(std::runtime_error(
                  "the other end stopped reading: it refused something or failed (its "
                  "message says which)"))
            : std::current_exception();
    } catch (std::runtime_error const &)
    {
        failure = std::current_exception();
    }
    return stream.finish(failure);
}

int receive(RepositoryStructure &repository, Stream &stream, discovery::duration_t const mindur)
{
    std::exception_ptr failure;
    try
    {
        stream.start();
        receiveSession(repository, stream.in(), stream.out());
    } catch (std::runtime_error const &)
    {
        failure = std::current_exception();
    }
    // The stream is closed before pruning (design.md §8.2 step 3), so that
    // no session can hang.
    stream.close();

    // Step 4, whatever ingestion's outcome: pruning depends only on what the
    // repository holds and on quarantine, so a mirror whose queue is full
    // can still empty it, and a stream cut off part-way leaves a valid
    // repository to prune (§8.2). A failure of both is reported whole.
    try
    {
        prune(repository, mindur, "receive");
    } catch (std::runtime_error const &e)
    {
        std::string ingestion;
        if (failure)
            try
            {
                std::rethrow_exception(failure);
            } catch (std::runtime_error const &f)
            {
                ingestion = std::string(f.what()) + "; and ";
            }
        failure = std::make_exception_ptr(
            std::runtime_error(ingestion + "pruning failed: " + e.what()));
    }
    return stream.finish(failure);
}

void prune(RepositoryStructure &repository, discovery::duration_t const mindur,
           std::string const &who)
{
    // The one listing of this run, an exact record of the nodes present
    // ({concept:dir-listing-for-mirror}).
    auto const present = repository.listNodeDirectories();

    // Step 1. Discovery reads the breadcrumb head's id, which is safe because
    // the head is always present (see discover()); if it fails, nothing has
    // been changed, and nothing is (design.md §6).
    auto const found = discovery::discover(
        repository.getBreadcrumb(), mindur, std::chrono::system_clock::now(), present,
        [&] (Node const n) { return repository.readNodeEntry(n).timestamp; });

    // Step 2 begins by freeing what the scratch holds: on a full
    // filesystem, what ingestion left of the blob it could not finish would
    // keep the space the breadcrumb needs, and with it every deletion
    // (design.md §6). Only now, once discovery has found the repository as
    // it should be: until then nothing at all is changed.
    repository.discardScratch();
    if (!found.head)
        return;   // No breadcrumb and no node: nothing to trust, delete or report.

    // The breadcrumb is written before anything is deleted, the
    // opposite order to snapshot's (design.md §8.1). A jump can delete the
    // old head, and the breadcrumb must never name a head that may be
    // absent, since reading commands must always have a trusted head
    // (§3.4). writeBreadcrumb() makes it durable before the first deletion
    // made on its account (§4.4). Discovery has checked that the new head is
    // present with its whole Fenwick path (R5, R7).
    if (found.breadcrumb_to_write)
        repository.writeBreadcrumb(*found.breadcrumb_to_write);
    Node const head = repository.getBreadcrumb()->head();
    always_assert(head == *found.head, "prune: the breadcrumb names HEAD");

    // Step 3 sweeps: it deletes every present node at or below the head that
    // is outside its alive-after set, not only what this move made dead, so
    // as to finish the leftovers of interrupted runs. The breadcrumb moves
    // before the deletions, and the old head is not recorded, so a later run
    // cannot tell which deletions were pending (design.md §6). In decreasing
    // order, each node by one rename (§4.2), durably before the next.
    for (Node const k: dead_at(head, present) | std::views::reverse)
    {
        always_assert(k < head, "prune: nothing at or above the head is deleted (R5)");
        repository.deleteNode(k);
    }

    // Step 4. Whether a node passes depends only on its number, so the lowest
    // waiting node is the next to pass, at its cutoff under the breadcrumb
    // now in place (design.md §5.1).
    if (!found.quarantined.empty())
    {
        Node const next = *found.quarantined.begin();
        auto const at = discovery::cutoff(*repository.getBreadcrumb(), mindur, next);
        std::cerr << who << ": " << found.quarantined.size() << " node"
                  << (found.quarantined.size() == 1 ? " is" : "s are")
                  << " waiting in quarantine above " << describe(head)
                  << "; the next, " << describe(next) << ", can be trusted by a run at or after "
                  << show_timestamp(at) << ".\n";
    }
}

}
