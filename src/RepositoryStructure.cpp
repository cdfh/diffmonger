#include "RepositoryStructure.hpp"
#include "Driver.hpp"
#include "sysutil-extra.hpp"
#include "Keys.hpp"
#include "assert.hpp"
#include "CorruptRepository.hpp"
#include "FileChecksum.hpp"

#include <diffmonger/util/Serialisation.hpp>
#include <diffmonger/util/array.hpp>
#include <diffmonger/util/parser/Syntax.hpp>
#include <diffmonger/util/ioutil.hpp>

#include <filesystem>
#include <string>
#include <vector>
#include <memory>
#include <cstdio>
#include <algorithm>
#include <charconv>
#include <optional>
#include <span>
#include <array>
#include <sys/file.h>
#include <sys/stat.h>

#include <fcntl.h>
#include <unistd.h>

namespace diffmonger {

namespace {
inline std::filesystem::path snapshotsDirName() { return "snapshots"; }
inline std::filesystem::path temporarySnapshotDirName() { return "temporary-snapshot"; }
inline std::filesystem::path pendingDeletionDirName() { return "pending-deletion"; }
inline std::filesystem::path temporaryFileDirName() { return "temporary-file"; }
inline std::filesystem::path payloadFileName() { return "blob"; }
inline std::filesystem::path idFileName() { return "id"; }
inline std::filesystem::path incompleteRepositoryFileName() { return "incomplete-repository"; }
inline std::filesystem::path mirrorConfigFileName() { return "mirror-config"; }
inline std::filesystem::path initArgsFileName() { return "initargs"; }
inline std::filesystem::path keysDirName() { return "keys"; }
inline std::filesystem::path userDataDirName() { return "user-data"; }
// design.md §3.4: the breadcrumb is breadcrumb/cur, replaced through
// breadcrumb/tmp, which is never read.
inline std::filesystem::path breadcrumbDirName() { return "breadcrumb"; }
inline std::filesystem::path breadcrumbCurrentFileName() { return breadcrumbDirName()/"cur"; }
inline std::filesystem::path breadcrumbScratchFileName() { return breadcrumbDirName()/"tmp"; }

inline std::filesystem::path uuidFileName() { return "repository-uuid"; }
inline std::filesystem::path protocolVersionFileName() { return "diffmonger-version"; }

/**
 * design.md §4.0: refuses, by throwing, unless repository/diffmonger-version
 * holds exactly protocolVersion and this build's driver's identifier.
 * Called before anything else is done to the repository, the lock included,
 * so it creates, changes and removes nothing, and reads nothing else. It
 * runs before the lock, so it can meet an init part-way
 * (CorruptRepository.hpp): init writes diffmonger-version last, so the file
 * is then missing, and the command is refused. The read is
 * bounded by the buffer: a longer file is not a version.
 */
void checkRepositoryVersion(std::filesystem::path const &repository)
{
    auto const path = repository/protocolVersionFileName();

    auto const refuse = [&](std::string const &why)
    {
        return std::runtime_error(
            "Refusing " + repository.native() + ": " + why + ", so it is not a "
            "repository " + programName() + " can use (design.md §4.0). Nothing was "
            "changed.");
    };

    int const fd_ = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd_ < 0 && errno == ENOENT)
        throw refuse(path.native() + " does not exist");
    auto const fd = FdOwner::from_syscall(fd_, "open", path.native());

    std::array<std::byte, RepositoryVersion::size + 1> buffer;
    auto const n = ioutil::readBytes(fd, buffer);
    if (n != RepositoryVersion::size)
        throw refuse(path.native() + " does not hold a version this diffmonger knows");
    auto const version =
        serialisation::decodeExactly<RepositoryVersion>(std::span(buffer).first(n));
    if (version.protocol != protocolVersion)
        throw refuse(path.native() + " does not hold a protocol version this diffmonger knows");
    if (version.driver == driver::identity.identifier)
        return;
    if (DriverIdentity const *const other = drivers::find(version.driver))
        throw refuse("it is a diffmonger-" + std::string(other->name) + " repository (use "
                     "diffmonger-" + std::string(other->name) + ")");
    throw refuse(path.native() + " names a driver this diffmonger does not know, or a "
                 "version of the " + std::string(driver::identity.name) + " driver it does not "
                 "know");
}

/**
 * A scratch write (design.md §9.2) of content to relative, a path within
 * repository: temporary-file/ is emptied completely, content written to a
 * file in it and made durable, then renamed to relative, and the rename made
 * durable (§4.4). Nothing outside temporary-file/ is left by an
 * interruption, and whatever it leaves there is removed by the next emptying.
 */
void writeThroughScratch(std::filesystem::path const &repository,
                         std::filesystem::path const &relative,
                         std::span<std::byte const> const content)
{
    auto const scratchDir = repository/temporaryFileDirName();
    auto const scratch = scratchDir/relative.filename();

    std::filesystem::remove_all(scratchDir);
    std::filesystem::create_directory(scratchDir);
    createFileDurably(scratch, content);
    renameDurably(scratch, repository/relative);
}

// The node a directory name in snapshots/ denotes: canonical decimal (no sign,
// no leading zeros), at most tree::max_node (design.md §2, §5.2). Anything
// else is not a node, and is ignored, as is a number too large for 64 bits.
std::optional<Node> nodeOfDirectoryName(std::string const &name)
{
    Node::value_t value;
    auto const r = std::from_chars(name.data(), name.data() + name.size(), value);

    if (r.ec != std::errc{} || r.ptr != name.data() + name.size()
        || std::to_string(value) != name || value > tree::max_node)
        return std::nullopt;

    return Node{value};
}



}


void RepositoryStructure::commit(Scratch scratch, NodeEntry const &nodeEntry)
{
    auto const dir = repository/temporarySnapshotDirName();
    auto const rename_to = pathForNode(nodeEntry.node);

    // The node's files, and their entries in the scratch, are durable before
    // the commit rename, and the rename itself before anything that names the
    // node is written (design.md §4.4).
    fsyncFile(scratch.blobFd, (dir/payloadFileName()).native());
    createFileDurably(dir/idFileName(), withChecksum(serialisation::encode(nodeEntry)));

    try
    {
        renameDurably(dir, rename_to);
    } catch (std::filesystem::filesystem_error const &e)
    {
        // The rename's own failure, which is the only one of this type, and
        // only when a directory under the node's name made it fail. Not
        // asked of the filesystem afterwards: the node is there too once the
        // rename has succeeded and its fsync failed, and that failure is
        // then the one to report.
        if (e.code() == std::errc::directory_not_empty || e.code() == std::errc::file_exists)
            throw std::runtime_error(
                "Node " + std::to_string(nodeEntry.node.value)
                + " already exists in repository; this is unexpected");
        throw;
    }
}

NodeEntry::IdChecksum idChecksum(NodeEntry const &entry)
{
    return fileChecksum(serialisation::encode(entry));
}

bool RepositoryStructure::belongsWithParent(NodeEntry const &entry) const
{
    auto const parent = entry.node.fenwick_maybe_parent();
    return !parent || entry.parentIdChecksum == idChecksum(readNodeEntry(*parent));
}

NodeEntry RepositoryStructure::readNodeEntry(Node const node) const
{
    auto const bytes = ioutil::readfile(pathForNode(node)/idFileName(),
                                        repositoryFileMaxSize + fileChecksumSize);

    // A malformed id (design.md §3.2) is reported by throwing
    // std::runtime_error: one whose checksum does not match, that cannot be
    // parsed (a length larger than the file included), that has bytes left
    // over, or that names another node.
    NodeEntry out;
    try
    {
        out = serialisation::decodeExactly<NodeEntry>(withoutChecksum(bytes));
    } catch (std::runtime_error const &e)
    {
        throw std::runtime_error(
            "Node " + std::to_string(node.value)
            + ": its id is malformed (" + e.what()
            + "): repository in invalid state");
    }

    if (out.node != node)
        throw std::runtime_error("Node mismatch in repository: repository in invalid state");

    return out;
}

namespace {

/**
 * path's bytes, or none if it does not exist: a record of at most max bytes
 * and its checksum ({concept:file-checksum}), which the caller checks with
 * withoutChecksum() where it decodes the record. A longer file, which no
 * file of its kind is, is refused unread (ioutil::tryReadFile()).
 */
std::optional<std::vector<std::byte>> readIfPresent(std::filesystem::path const &path,
                                                    size_t const max)
{
    auto bytes = ioutil::tryReadFile(path, max + fileChecksumSize);
    if (bytes)
        return std::move(*bytes);
    if (bytes.error().code() == std::errc::no_such_file_or_directory)
        return std::nullopt;
    throw bytes.error();
}

}

std::optional<PublicKeys> RepositoryStructure::readPublicKeys() const
{
    auto const path = repository/keysDirName()/"public";
    auto const bytes = readIfPresent(path, PublicKeys::encodedSize);
    if (!bytes)
        return std::nullopt;
    try
    {
        return serialisation::decodeExactly<PublicKeys>(withoutChecksum(*bytes));
    } catch (std::runtime_error const &e)
    {
        throw CorruptRepository(path.native() + " is not " + std::to_string(PublicKeys::encodedSize)
                                + " bytes of public keys and their checksum (" + e.what() + ")");
    }
}

PublicKeys RepositoryStructure::requirePublicKeys() const
{
    if (auto keys = readPublicKeys())
        return *keys;
    throw CorruptRepository(
        "Encryption is enabled but " + (repository/keysDirName()/"public").native()
        + " is missing");
}

std::vector<Fingerprint> RepositoryStructure::listKeyEntries() const
{
    std::vector<Fingerprint> out;
    for (auto const &entry: std::filesystem::directory_iterator(repository/keysDirName()))
    {
        auto const name = entry.path().filename().native();
        try
        {
            auto const fingerprint = Fingerprint::parse(name);
            if (fingerprint.text() == name)
                out.push_back(fingerprint);
        } catch (std::runtime_error const &)
        {
            // Not a fingerprint: ignored.
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

KeyEntry RepositoryStructure::readKeyEntry(Fingerprint const &fingerprint) const
{
    // The largest entry is the largest slot.
    auto const path = keyEntryPath(fingerprint);
    auto const read = readIfPresent(path, KeySlot::maxEncodedSize);
    if (!read)
        throw std::runtime_error(path.native() + " has gone");
    auto const &bytes = *read;
    try
    {
        return serialisation::decodeExactly<KeyEntry>(withoutChecksum(bytes));
    } catch (std::runtime_error const &e)
    {
        throw std::runtime_error(path.native() + " is neither a key slot nor a tombstone ("
                                 + e.what() + ")");
    }
}

std::filesystem::path RepositoryStructure::keyEntryPath(Fingerprint const &fingerprint) const
{
    return repository/keysDirName()/fingerprint.text();
}

bool RepositoryStructure::keyEntryExists(Fingerprint const &fingerprint) const
{
    return std::filesystem::exists(std::filesystem::symlink_status(keyEntryPath(fingerprint)));
}

void RepositoryStructure::writeKeyEntry(Fingerprint const &fingerprint, KeyEntry const &entry)
{
    scratchWrite(keysDirName()/fingerprint.text(), serialisation::encode(entry));
}

void RepositoryStructure::scratchWrite(std::filesystem::path const &relative,
                                       std::span<std::byte const> const record)
{
    writeThroughScratch(repository, relative, withChecksum(record));
}

InitArgs const &RepositoryStructure::getInitArgs() const
{
    if (!initArgs)
        throw std::runtime_error(
            repository.native() + " is a mirror with no source yet (it has no "
            "initargs: its first receive has not finished). Nothing was changed.");
    return *initArgs;
}

void RepositoryStructure::adoptSource(InitArgs const &newInitArgs,
                                      std::optional<PublicKeys> const &publicKeys,
                                      Uuid const &repositoryUuid)
{
    always_assert(!hasSource(), "adoptSource(): a mirror with no source yet");

    // {concept:initiation-order} (design.md §4.9): repository-uuid first,
    // which ties the mirror to this source, so that whatever an
    // interruption leaves is this source's; initargs last, which completes
    // the identity. Each is written only if missing, never twice.
    if (!hasRepositoryUuid())
        scratchWrite(uuidFileName(), repositoryUuid.serialised());
    if (publicKeys && !readPublicKeys())
        scratchWrite(keysDirName()/"public", serialisation::encode(*publicKeys));
    scratchWrite(initArgsFileName(), serialisation::encode(newInitArgs));
    initArgs = newInitArgs;
}

bool RepositoryStructure::hasMirrorConfig() const
{
    return std::filesystem::exists(
        std::filesystem::symlink_status(repository/mirrorConfigFileName()));
}

MirrorConfig RepositoryStructure::readMirrorConfig() const
{
    auto const path = repository/mirrorConfigFileName();
    auto const bytes = readIfPresent(path, repositoryFileMaxSize);
    if (!bytes)
        throw std::runtime_error(repository.native() + " has no mirror-config: it is "
                                 "not a mirror. Nothing was changed.");

    try
    {
        return serialisation::decodeExactly<MirrorConfig>(withoutChecksum(*bytes));
    } catch (std::runtime_error const &e)
    {
        throw std::runtime_error(
            "Cannot read " + path.native() + ": it is malformed (" + e.what() + ")");
    }
}

void RepositoryStructure::writeMirrorConfig(MirrorConfig const &mirrorConfig)
{
    scratchWrite(mirrorConfigFileName(), serialisation::encode(mirrorConfig));
}

NodeSet RepositoryStructure::listNodeDirectories() const
{
    NodeSet out;
    for (auto const &entry: std::filesystem::directory_iterator(repository/snapshotsDirName()))
        if (auto const node = nodeOfDirectoryName(entry.path().filename().native()))
            out.insert(*node);
    return out;
}

RepositoryStructure::Scratch RepositoryStructure::emptyTemporarySnapshot()
{
    auto const dir = repository/temporarySnapshotDirName();

    std::filesystem::remove_all(dir);
    std::filesystem::create_directory(dir);

    auto const blob = dir/payloadFileName();
    return Scratch{FdOwner::from_syscall(
        open(blob.c_str(), O_CREAT | O_WRONLY | O_CLOEXEC | O_EXCL, newFileMode),
        "Could not open file", blob.native())};
}

void RepositoryStructure::discardScratch()
{
    std::filesystem::remove_all(repository/temporarySnapshotDirName());
    std::filesystem::remove_all(repository/pendingDeletionDirName());
}

void RepositoryStructure::createIncompleteRepository(
    IncompleteRepository const &incompleteRepository)
{
    auto const path = repository/incompleteRepositoryFileName();

    // O_EXCL: it must not exist. Durable before the first receive of the
    // export (design.md §4.4): the file's content, then its directory entry.
    createFileDurably(path, withChecksum(serialisation::encode(incompleteRepository)));
}

std::optional<IncompleteRepository>
RepositoryStructure::tryReadIncompleteRepository() const
{
    auto const path = repository/incompleteRepositoryFileName();
    auto const bytes = readIfPresent(path, repositoryFileMaxSize);
    if (!bytes)
        return std::nullopt;

    try
    {
        return serialisation::decodeExactly<IncompleteRepository>(withoutChecksum(*bytes));
    } catch (std::runtime_error const &e)
    {
        throw std::runtime_error(
            "Cannot read " + path.native() + ": it is malformed (" + e.what() + ")");
    }
}

void RepositoryStructure::removeIncompleteRepository()
{
    auto const path = repository/incompleteRepositoryFileName();

    if (unlink(path.c_str()) != 0)
        throw std::system_error(errno, std::system_category(), "unlink " + path.native());
    fsyncDirectory(repository);
}

bool RepositoryStructure::nodeExists(Node const node) const
{
    return std::filesystem::exists(pathForNode(node));
}

FdOwner RepositoryStructure::createPayloadFdForReading(Node const node) const
{
    auto const path = pathForNode(node)/payloadFileName();

    return FdOwner::from_syscall(open(path.c_str(), O_RDONLY | O_CLOEXEC), "open", path.c_str());
}


namespace {

/*
 * What init and init-mirror share before their own files (design.md §8.6,
 * §8.7). One mkdir, never of a missing parent: it fails if anything at all
 * exists under the name, so neither turns an existing directory into a
 * repository, and of two on one path exactly one succeeds. Neither takes a
 * lock; this is what keeps them from racing.
 */
void beginCreation(std::filesystem::path const &repository_path)
{
    if (mkdir(repository_path.c_str(), 0777) != 0)
        throw std::system_error(
            errno, std::system_category(),
            "Cannot create the repository directory " + repository_path.native()
            + " (it must not exist, and its parent must)");
    // Its entry in its parent durable before anything is created in it
    // (design.md §4.4, §4.9 step 1).
    fsyncDirectory(repository_path/"..");

    std::filesystem::create_directory(repository_path/snapshotsDirName());
    std::filesystem::create_directory(repository_path/userDataDirName());
    std::filesystem::create_directory(repository_path/keysDirName());
    std::filesystem::create_directory(repository_path/breadcrumbDirName());
    // Durable before the first file (§4.9 step 2 before step 3 or 4).
    fsyncDirectory(repository_path);
}

/*
 * diffmonger-version last (design.md §4.0, §8.6, §8.7): until it exists no
 * command opens the directory, so an interrupted init or init-mirror leaves
 * nothing any command acts on. Everything written before was made durable
 * as it was created, each entry before the next (design.md §4.4), so a
 * power loss cannot keep this file and lose the rest; and it is durable
 * itself before the command reports success.
 *
 * Unlike them, it is renamed into place, by a scratch write: from the moment
 * it exists commands open the repository, and an init killed before the fsync
 * of a file written in place would leave them building on one that a power
 * loss can empty.
 */
void finishCreation(std::filesystem::path const &repository_path)
{
    writeThroughScratch(repository_path, protocolVersionFileName(),
                        serialisation::encode(RepositoryVersion{protocolVersion,
                                                                driver::identity.identifier}));
}

}

void RepositoryStructure::createRepository(
    std::filesystem::path const &repository_path,
    InitArgs const &initArgs,
    RepositoryKey const *const key)
{
    // In the order of creation ({concept:initiation-order}, design.md §4.9),
    // each durable before the next. Written directly, not renamed: nothing
    // opens the directory before diffmonger-version (finishCreation()).
    beginCreation(repository_path);

    createFileDurably(repository_path/uuidFileName(),
                      withChecksum(Uuid::random().serialised()));

    if (key)
        createFileDurably(repository_path/keysDirName()/"public",
                          withChecksum(serialisation::encode(key->publicKeys)));

    createFileDurably(repository_path/initArgsFileName(),
                      withChecksum(serialisation::encode(initArgs)));

    if (key)
        createFileDurably(repository_path/keysDirName()/keys::fingerprint(key->slot.sheet).text(),
                          withChecksum(serialisation::encode(key->slot)));

    finishCreation(repository_path);
}

void RepositoryStructure::createMirror(std::filesystem::path const &repository_path,
                                       MirrorConfig const &mirrorConfig)
{
    // In the order of creation ({concept:initiation-order}, design.md §4.9).
    beginCreation(repository_path);
    // No repository-uuid, initargs or keys: the first receive brings them
    // (design.md §8.7, §9.2).
    createFileDurably(repository_path/mirrorConfigFileName(),
                      withChecksum(serialisation::encode(mirrorConfig)));
    finishCreation(repository_path);
}

/*
 * design.md §4.2: a node leaves the repository by a single rename, to
 * pending-deletion/, which is deleted, unread, first if it exists. Before the
 * rename the node is complete in snapshots/; after it, it is gone, so no node
 * directory is ever partly deleted (R8). The rename is durable (both
 * directories synced) before the files are deleted, and so before the next
 * node's rename (§4.4).
 */
void RepositoryStructure::deleteNode(Node const node)
{
    auto const pending = repository/pendingDeletionDirName();

    std::filesystem::remove_all(pending);
    renameDurably(pathForNode(node), pending);
    std::filesystem::remove_all(pending);
}

Uuid RepositoryStructure::getRepositoryUuid() const
{
    auto const path = repository/uuidFileName();
    auto const bytes = readIfPresent(path, Uuid::size);
    if (!bytes)
        throw std::runtime_error(path.native() + " does not exist");
    // Exactly 16 bytes and their checksum (design.md §3). It is written
    // once, durably: by init before diffmonger-version, so an interrupted
    // init leaves no repository; by receive through a scratch write (§4.4,
    // §9.2). No interruption leaves it short, long or unmatched: only
    // outside interference does.
    try
    {
        return serialisation::decodeExactly<Uuid>(withoutChecksum(*bytes));
    } catch (std::runtime_error const &e)
    {
        throw CorruptRepository(path.native() + " is not 16 bytes and their checksum ("
                                + e.what() + "): the repository is corrupt");
    }
}


bool RepositoryStructure::hasSource() const
{
    return initArgs.has_value();
}

void RepositoryStructure::checkLayout() const
{
    for (auto const &dir: {snapshotsDirName(), keysDirName(), breadcrumbDirName()})
        if (!std::filesystem::is_directory(std::filesystem::symlink_status(repository/dir)))
            throw CorruptRepository((repository/dir).native() + " is not a directory, as "
                                    "every repository has (design.md §2)");
}

bool RepositoryStructure::hasRepositoryUuid() const
{
    return std::filesystem::exists(std::filesystem::symlink_status(repository/uuidFileName()));
}

std::optional<Breadcrumb> const &RepositoryStructure::getBreadcrumb() const
{
    return breadcrumb;
}

/*
 * The one way the breadcrumb is ever written (design.md §3.4): breadcrumb/tmp
 * is removed if it exists, whatever it holds (it is never read), created
 * afresh with the new breadcrumb and made durable, then renamed to
 * breadcrumb/cur and the rename made durable. A reader sees the old
 * breadcrumb or the new one, never a partial one, across a crash or a power
 * loss at any instant; and once this returns, the new one survives a power
 * loss (§4.4). Whatever the breadcrumb depends on being durable first (its
 * head with its Fenwick path) is the caller's to have made so.
 */
void RepositoryStructure::writeBreadcrumb(Breadcrumb const &breadcrumb)
{
    auto const tag = Uuid::random();
    auto const record = serialisation::encode(TaggedBreadcrumb{breadcrumb, tag});
    always_assert(record.size() == TaggedBreadcrumb::encodedSize, "writeBreadcrumb: 32 bytes");

    auto const scratch = repository/breadcrumbScratchFileName();
    std::filesystem::remove(scratch);
    writeNewFileDurably(scratch, withChecksum(record));
    renameDurably(scratch, repository/breadcrumbCurrentFileName());

    this->breadcrumb = breadcrumb;
    breadcrumbTag = tag;
}

Uuid RepositoryStructure::nextNodeTag() const
{
    return breadcrumbTag ? *breadcrumbTag : getRepositoryUuid();
}

RepositoryLock const &RepositoryStructure::getLock() const
{
    return lock;
}

std::filesystem::path const &RepositoryStructure::getRepository() const { return repository; }

void RepositoryStructure::syncDirectories() const
{
    for (auto const &dir: {snapshotsDirName(), breadcrumbDirName(), keysDirName()})
        fsyncDirectory(repository/dir);
    fsyncDirectory(repository);
}

void RepositoryStructure::syncNodes() const
{
    fsyncDirectoryPerhapsReadOnly(repository/snapshotsDirName());
    fsyncDirectoryPerhapsReadOnly(repository);
}

RepositoryStructure::RepositoryStructure(std::filesystem::path const &repository,
                                         Access const access,
                                         OpenFor const openFor,
                                         Locking const locking,
                                         std::function<void()> const &sayWaiting)
    : lock{
            [&]
            {
                // First of all, before the lock (design.md §4.0). It also
                // refuses a repository directory that does not exist.
                checkRepositoryVersion(repository);

                if (locking == Locking::nolock)
                    return FdOwner{};

                // Whatever stops the lock being taken (storage with no lock
                // support, a directory that cannot be read), the message
                // mentions both values of nolock (design.md §4.1).
                auto const cannotLock = [&](int const error, std::string const &call)
                {
                    return std::runtime_error(
                        "Cannot take the lock of " + repository.native() + " (" + call
                        + ": " + std::system_category().message(error) + "). Nothing was "
                        "changed. The lock can be turned off, on storage that cannot be "
                        "locked, by the command's parameter "
                        "nolock, which asserts that nothing else uses the repository "
                        "meanwhile (design.md §4.1): " + parser::assigned("nolock", "true")
                        + " for a command that never changes the repository (list-nodes, "
                        "restore, export-repository, …), as in " + programName()
                        + " list-nodes " + parser::assigned("R", "<repository>") + " "
                        + parser::assigned("nolock", "true") + "; "
                        + parser::assigned("nolock", "even-when-writing") + " for any other.");
                };

                // The repository directory itself, read-only: flock needs no
                // write access, so reading commands work on a read-only
                // repository, and no lock file exists (design.md §4.1).
                // O_CLOEXEC: only the backend's commands keep the lock across
                // exec, by clearing the flag in their child (design.md §4.1;
                // RepositoryLock, systemvp3()).
                int const fd = open(repository.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
                if (int const error = errno; fd < 0)
                    throw cannotLock(error, "open " + repository.native());
                FdOwner out{fd};

                // An exclusive flock, which belongs to the open file
                // description: two opens exclude each other even within one
                // process, and the lock lasts while any descriptor of it is
                // open, a backend command's included. Asked for without
                // waiting first: only if another holds it (EWOULDBLOCK, which
                // nothing else gives) is the wait announced, and then the
                // call blocks, waiting for any holder. The holder may let go
                // between the two calls; the second then returns at once.
                for (int operation = LOCK_EX | LOCK_NB; ::flock(out.get(), operation) != 0;)
                {
                    int const error = errno;
                    if (error == EWOULDBLOCK && operation != LOCK_EX)
                    {
                        sayWaiting();
                        operation = LOCK_EX;
                    }
                    else if (error != EINTR)
                        throw cannotLock(error, "flock " + repository.native());
                }
                return out;
            }()},
      repository(repository)
{
    // After the lock (design.md §4.6), so that no command can run between two
    // of an export's imports, and before anything else is read: whatever an
    // interrupted export left is never acted on. A file that exists refuses
    // the repository whatever it holds; its content is read only for the
    // message. Any entry under the name counts, a dangling symlink included
    // (symlink_status, not status).
    if (openFor != OpenFor::snapshotImport
        && std::filesystem::exists(
            std::filesystem::symlink_status(repository/incompleteRepositoryFileName())))
    {
        std::string what = "an export, ";
        try
        {
            if (auto const incomplete = tryReadIncompleteRepository())
                what = "an export up to node " + std::to_string(incomplete->last.value)
                    + ", into dataset " + incomplete->dataset + ", ";
        } catch (std::runtime_error const &e)
        {
            what = std::string("an export (the file cannot be read: ") + e.what() + "), ";
        }

        throw std::runtime_error(
            "Repository " + repository.native() + " is incomplete: it holds "
            "incomplete-repository, so it is the destination of " + what
            + "which has not finished or was interrupted. Nothing was changed. Delete "
            "the repository and the dataset the export was receiving into, and run "
            "the export again.");
    }

    // design.md §4.8: a mirror gets nodes from receive alone. After the
    // lock and the check of incomplete-repository; only the file's
    // existence counts, and nothing is read from it.
    if (openFor != OpenFor::ordinaryCommand && hasMirrorConfig())
        throw std::runtime_error(
            "Refusing " + repository.native() + ": it holds mirror-config, so it is a "
            "mirror, which gets nodes from receive alone (design.md §4.8). Nothing was "
            "changed. Deleting mirror-config makes a mirror, or a copy of one, a source "
            "(design.md §17.1).");

    // Before anything found here is built on (design.md §4.4).
    if (access == Access::writing)
        syncDirectories();

    // A mirror with no source yet has no initargs (R13): receive writes
    // them last of its identity ({concept:initiation-order}, design.md
    // §4.9), by a rename, so that if they exist they are complete.
    // init's arguments may be none: init with every default.
    if (auto const bytes = readIfPresent(repository/initArgsFileName(), repositoryFileMaxSize))
    {
        try
        {
            initArgs = serialisation::decodeExactly<InitArgs>(withoutChecksum(*bytes));
        } catch (std::runtime_error const &e)
        {
            throw CorruptRepository((repository/initArgsFileName()).native()
                                    + " is malformed (" + e.what() + ")");
        }
    }

    // A damaged breadcrumb stops every command (design.md §3.4;
    // design-rationale.md, "Why a damaged breadcrumb stops every command").
    // The way out, on a copy that is only restored from, is the state of no
    // breadcrumb, in which every node is trusted; on a live mirror that would
    // bypass quarantine.
    auto const breadcrumbPath = repository/breadcrumbCurrentFileName();
    auto const damaged = [&] (std::string const &what)
    {
        return CorruptRepository(
            breadcrumbPath.native() + " " + what + ": the repository is corrupt "
            "(design.md §3.4), and no command uses it. Nothing was changed. On a "
            "copy used only to restore from, never on a live mirror, removing "
            "breadcrumb/cur makes every node trusted, the highest taken as the "
            "head; then name the node to restore with node=.");
    };
    // breadcrumb/cur is only ever replaced whole (writeBreadcrumb()), so no
    // interruption leaves it any other size, or with a checksum that does
    // not match: only corruption does (CorruptRepository.hpp).
    auto constexpr fileSize = TaggedBreadcrumb::encodedSize + fileChecksumSize;
    auto const bytes = ioutil::tryReadFile(breadcrumbPath, fileSize);
    if (!bytes)
    {
        if (bytes.error().code() == std::errc::no_such_file_or_directory)
            return;
        if (bytes.error().code() == std::errc::file_too_large)
            throw damaged("is longer than " + std::to_string(fileSize) + " bytes");
        throw bytes.error();
    }
    if (bytes->size() != fileSize)
        throw damaged("is " + std::to_string(bytes->size()) + " bytes long, not "
                      + std::to_string(fileSize));
    // A record that does not decode (a node number above the largest,
    // design.md §3.2) is damaged as one whose checksum does not match is:
    // no breadcrumb that was written reads so.
    TaggedBreadcrumb read;
    try
    {
        read = serialisation::decodeExactly<TaggedBreadcrumb>(withoutChecksum(*bytes));
    } catch (std::runtime_error const &e)
    {
        throw damaged(std::string("is damaged (") + e.what() + ")");
    }
    // Every breadcrumb written names a head (untrusted_begin ≥ 1).
    if (read.breadcrumb.untrusted_begin == Node::initial_value())
        throw damaged("has untrusted_begin 0, which names no head");
    breadcrumb = read.breadcrumb;
    breadcrumbTag = read.tag;
}


RepositoryStructure::~RepositoryStructure() {}


std::filesystem::path RepositoryStructure::pathForNode(Node const node) const
{
    return repository/snapshotsDirName()/std::to_string(node.value);
}

}
