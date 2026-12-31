#include "ZfsDriver.hpp"
#include "Driver.hpp"
#include "assert.hpp"
#include "zfs.hpp"

#include <diffmonger/util/Serialisation.hpp>
#include <diffmonger/util/Uuid.hpp>

#include <algorithm>
#include <iostream>
#include <optional>
#include <utility>
#include <sstream>
#include <string>
#include <vector>
#include <stdexcept>
#include <sys/types.h>

namespace diffmonger {

using namespace zfs;

namespace {

struct SnapshotIdImpl final : public BackendDriver::SnapshotId
{
    SnapshotGuid guid;
    SnapshotName name;

    template <typename Guid, typename Name>
    SnapshotIdImpl(
        Guid &&guid,
        Name &&name)
        : guid(std::forward<Guid>(guid)),
          name(std::forward<Name>(name))
    {}

    std::string pretty() const override
    {
        return name.str();
    }

    std::string pretty_diagnostics() const override
    {
        return name.str() + " (guid " + guid.str() + ")";
    }

    /*
     * The zfs driver's snapshot identifier (design.md §3.2): bytes, the
     * snapshot's GUID in decimal, then bytes, its name. Its version is the
     * driver's identifier in diffmonger-version (drivers::zfs, Driver.hpp),
     * so a change to it gets a new identifier there.
     */
    Encoded encoded() const override
    {
        std::vector<std::byte> bytes;

        serialisation::Serialiser{bytes}
            .serialise(guid.str())
            .serialise(name.str());

        return Encoded { .bytes = std::move(bytes) };
    }

    // Parses the encoded representation and constructs a SnapshotIdImpl,
    // but does not verify that the snapshot exists in zfs.
    // This method should be used with caution; normally the existence of a SnapshotId
    // instance is meant to imply that the snapshot physically exists.
    static std::unique_ptr<SnapshotIdImpl>
    parseNoVerify(Encoded const &encoded)
    {
        std::string guid;
        std::string name;

        try
        {
            serialisation::Deserialiser{encoded.bytes}
                .deserialise(guid)
                .deserialise(name)
                .finish();
        } catch (std::runtime_error const &e)
        {
            throw std::runtime_error(
                std::string("Malformed ZFS snapshot identifier (") + e.what() + ")");
        }

        return std::make_unique<SnapshotIdImpl>(
            SnapshotGuid{guid},
            SnapshotName{name});
    }
};

// The name of node's snapshot made under the breadcrumb with this tag: the
// derived name (design.md §3.2).
SnapshotName derivedName(Node const node, Uuid const &tag)
{
    return SnapshotName{
        (std::ostringstream{}
           << "diffmonger-"
           << node.value
           << "-"
           << tag.ascii()).str()
    };
}

// Whether name is a derived name of node's, under whatever tag: a name in an
// id cannot be worked out again, the breadcrumb it was made under being gone.
bool isNameOf(Node const node, SnapshotName const &name)
{
    auto const prefix = "diffmonger-" + std::to_string(node.value) + "-";
    auto const &s = name.str();

    return s.size() == prefix.size() + 2*Uuid::size
        && s.starts_with(prefix)
        && s.find_first_not_of("0123456789abcdef", prefix.size()) == std::string::npos;
}

}

// The build's driver (Driver.hpp), for diffmonger-zfs.
DriverIdentity const &driver::identity = drivers::zfs;

std::unique_ptr<BackendDriver::SnapshotId>
driver::snapshotId(BackendDriver::SnapshotId::Encoded const &encoded)
{
    return SnapshotIdImpl::parseNoVerify(encoded);
}

class ZfsBackendDriverImpl : public ZfsBackendDriver
{
    // Whether the dataset exists, asked of its parent: listed one level
    // deep, the parent's children include the dataset if and only if it
    // exists. Throws command_failed if the listing fails, showing nothing of
    // zfs's message (design.md §4.11: the dataset's own listing is the one
    // whose message is shown, when it matters). A dataset with no parent (a
    // pool) always exists.
    bool datasetExists(RepositoryLock const &lock) const
    {
        auto const &name = dataset.str();
        auto const slash = name.rfind('/');

        if (slash == std::string::npos)
            return true;

        std::vector<std::string> const options = { "-d", "1" };
        auto const names =
            zfs_list_names(*zfsCommand, lock, options, name.substr(0, slash), FdOwner{});

        return std::find(names.begin(), names.end(), name) != names.end();
    }

    // The dataset's own snapshots, or nothing if the dataset does not exist
    // (design.md §4.11). A failed listing of the snapshots cannot tell an
    // absent dataset from any other failure, so its message is not shown and
    // the parent is asked. If the dataset exists, or the parent cannot be
    // listed either, the snapshots are listed again, with zfs's message
    // shown: the listing changes nothing, so a second run that succeeds
    // (something outside diffmonger raced the first) is simply the answer,
    // and one that fails leaves nothing known, and this throws. Deliberately
    // not cached: what a receive destroys depends on -F and on the user's
    // receive options, so any kept listing could be stale (design.md §4.11).
    std::optional<std::vector<ListedSnapshot>> snapshots(RepositoryLock const &lock) const
    {
        try
        {
            return zfs_list_snapshots(*zfsCommand, lock, dataset, FdOwner{});
        } catch (command_failed const &)
        {
        }

        bool exists = true;
        try
        {
            exists = datasetExists(lock);
        } catch (command_failed const &)
        {
        }

        if (!exists)
            return std::nullopt;

        try
        {
            return zfs_list_snapshots(*zfsCommand, lock, dataset,
                                      FdOwner::dup_close_on_exec(STDERR_FILENO));
        } catch (command_failed const &e)
        {
            throw std::runtime_error(
                "zfs could not list the snapshots of dataset " + dataset.str()
                + " (its message is above), and diffmonger does not act on a snapshot it "
                "cannot look up: " + e.what());
        }
    }

    // The GUID of the snapshot called name in the dataset, or nothing if
    // there is no such snapshot (design.md §4.11). Throws if zfs cannot tell.
    // The snapshot is asked about first: a zfs get that succeeds can only
    // mean that it exists, with that GUID. One that fails cannot tell
    // absence from any other failure, so the dataset's snapshots are then
    // listed, which can. In normal use every snapshot asked about exists,
    // and no listing is run.
    std::optional<SnapshotGuid> lookup(RepositoryLock const &lock, SnapshotName const &name) const
    {
        try
        {
            return zfs_get_guid(*zfsCommand, lock, DatasetSnapshotName(dataset, name));
        } catch (command_failed const &)
        {
        }

        auto const listed = snapshots(lock);

        if (!listed)
            return std::nullopt;

        auto const full = DatasetSnapshotName(dataset, name).str();
        auto const it = std::find_if(listed->begin(), listed->end(),
                                     [&] (ListedSnapshot const &s) { return s.name == full; });

        if (it == listed->end())
            return std::nullopt;
        return it->guid;
    }

    // The GUID of a snapshot that must exist: one zfs has just made.
    SnapshotGuid lookupMade(RepositoryLock const &lock, SnapshotName const &name) const
    {
        auto const guid = lookup(lock, name);

        if (!guid)
            throw std::runtime_error(
                "zfs reported success, but snapshot "
                + DatasetSnapshotName(dataset, name).str() + " is not listed.");
        return *guid;
    }

    SnapshotIdImpl const &castAndVerify(RepositoryLock const &lock,
                                        SnapshotId const &snapshotId) const
    {
        auto const &snapshotIdImpl = dynamic_cast<SnapshotIdImpl const &>(snapshotId);
        auto const guid = lookup(lock, snapshotIdImpl.name);

        if (!guid)
            throw SnapshotDoesNotExist{snapshotIdImpl};

        if (*guid != snapshotIdImpl.guid)
            throw SnapshotInvalid(snapshotIdImpl,
                                  "Snapshot GUID mismatch; "
                                  "the snapshot has changed since being created "
                                  "(expected guid: " + snapshotIdImpl.guid.str() +
                                  "; actual guid: " + guid->str() + ").");

        return snapshotIdImpl;
    }

    bool exists(RepositoryLock const &lock, SnapshotId const &snapshotId) const override
    {
        try
        {
            castAndVerify(lock, snapshotId);
            return true;
        } catch (SnapshotDoesNotExist const &e)
        {
            return false;
        }
    }

    // What a PendingImport reports once its receive has ended: the snapshot
    // received under name, with the GUID zfs gives it.
    std::function<std::unique_ptr<SnapshotId>()>
    identifyReceived(RepositoryLock const &lock, SnapshotName const &name) const
    {
        return [this, &lock, name] () -> std::unique_ptr<SnapshotId>
        {
            return std::make_unique<SnapshotIdImpl>(lookupMade(lock, name), name);
        };
    }


public:
    std::pair<std::unique_ptr<SnapshotId>, bool> snapshot(
        RepositoryLock const &lock,
        Node const node,
        Uuid const &tag) override
    {
        SnapshotName const name = derivedName(node, tag);

        // Taken first; only if that fails is the derived name asked about
        // (design.md §4.11), so that normal use runs no listing. One already
        // under it is from an interrupted snapshot: adopted, and reported as
        // old (§8.1 step 6). If none is, zfs's failure stands; if zfs cannot
        // tell, lookup() throws.
        try
        {
            zfs_snapshot(*zfsCommand, lock, dataset, name);
        } catch (command_failed const &)
        {
            if (auto left = findDerived(lock, node, tag))
                return std::pair(std::move(left), true);
            throw;
        }
        return std::pair(std::make_unique<SnapshotIdImpl>(lookupMade(lock, name), name), false);
    }

    std::unique_ptr<SnapshotId> findDerived(RepositoryLock const &lock,
                                            Node const node,
                                            Uuid const &tag) const override
    {
        SnapshotName const name = derivedName(node, tag);
        auto const guid = lookup(lock, name);
        return guid ? std::make_unique<SnapshotIdImpl>(*guid, name) : nullptr;
    }

    bool hasDerivedName(SnapshotId const &snapshotId, Node const node,
                        Uuid const &tag) const override
    {
        return dynamic_cast<SnapshotIdImpl const &>(snapshotId).name.str()
            == derivedName(node, tag).str();
    }

    void remove_snapshot(RepositoryLock const &lock,
                         SnapshotId const &snapshotId,
                         Node const node) override
    {
        // The name first, before zfs is asked anything: a GUID is not secret,
        // so an id copied from another node must not direct the destroy at
        // that node's snapshot.
        auto const &snapshotIdImpl = dynamic_cast<SnapshotIdImpl const &>(snapshotId);
        if (!isNameOf(node, snapshotIdImpl.name))
            throw SnapshotInvalid(snapshotIdImpl,
                                  "not a name of node " + std::to_string(node.value)
                                  + "'s snapshot; nothing destroyed");
        zfs_remove_snapshot(*zfsCommand, lock, dataset, castAndVerify(lock, snapshotId).name);
    }

    PidOwner initial(RepositoryLock const &lock, SnapshotId const &snapshotId, FdOwner out) override
    {
        return zfs_send(*zfsCommand, lock, repositoryParams.raw, dataset, std::nullopt,
                        castAndVerify(lock, snapshotId).name, std::move(out));
    }

    PidOwner diff(RepositoryLock const &lock,
                  SnapshotId const &fromSnapshotId,
                  SnapshotId const &toSnapshotId,
                  FdOwner out) override
    {
        // Note: do /not/ use zfs send -I (instead of -i);
        // this would result in diffmonger storing some nodes multiple times.
        // Diffmonger stores redundant nodes beyond the strict Fenwick ancestors.
        // If -I is given, these redundant nodes will be stored in the stream,
        // but that's wasteful, since Diffmonger already directly stores these nodes as their
        // own streams.
        return zfs_send(*zfsCommand,
                        lock,
                        repositoryParams.raw,
                        dataset,
                        castAndVerify(lock, fromSnapshotId).name,
                        castAndVerify(lock, toSnapshotId).name,
                        std::move(out));
    }

    PidOwner restoreInitial(RepositoryLock const &lock,
                            SnapshotId const &snapshotId,
                            FdOwner in) override
    {
        std::vector<std::string> args = { "-F" };
        args.insert(args.end(), receive0_args.begin(), receive0_args.end());

        return zfs_receive(*zfsCommand,
                           lock,
                           dataset,
                           dynamic_cast<SnapshotIdImpl const &>(snapshotId).name,
                           std::move(in),
                           args);
    }

    PidOwner restoreDiff(RepositoryLock const &lock,
                         SnapshotId const &fromSnapshotId,
                         SnapshotId const &toSnapshotId,
                         FdOwner in) override
    {
        castAndVerify(lock, fromSnapshotId);

        std::vector<std::string> args = { "-F" };
        args.insert(args.end(), receiven_args.begin(), receiven_args.end());

        return zfs_receive(*zfsCommand,
                           lock,
                           dataset,
                           dynamic_cast<SnapshotIdImpl const &>(toSnapshotId).name,
                           std::move(in),
                           args);
    }

    // -r destroys the later snapshots and bookmarks; never -R, which would destroy their
    // clones too: with a clone, zfs refuses and destroys nothing.
    void rollback(RepositoryLock const &lock, SnapshotId const &snapshotId) override
    {
        zfs_rollback(*zfsCommand, lock,
                     DatasetSnapshotName(dataset, castAndVerify(lock, snapshotId).name));
    }

    void checkImportableInitial(RepositoryLock const &lock) const override
    {
        // Asked as every question about the dataset is (design.md §4.11):
        // import refuses a dataset that exists, and one it cannot tell about.
        if (snapshots(lock))
            throw std::runtime_error(
                "Dataset " + dataset.str() + " exists; snapshot-import receives "
                "into a dataset it creates. Give the name of a dataset that does "
                "not exist.");
    }

    std::unique_ptr<SnapshotId> expectedImport(SnapshotId const &exported,
                                               Node const node,
                                               Uuid const &tag) const override
    {
        // A receive keeps the sent snapshot's GUID (design.md §8.5 step 3),
        // and names the snapshot as told: so the received snapshot is the
        // exported one's GUID under node's derived name here.
        auto const &exportedImpl = dynamic_cast<SnapshotIdImpl const &>(exported);

        return std::make_unique<SnapshotIdImpl>(exportedImpl.guid, derivedName(node, tag));
    }

    PendingImport importInitial(RepositoryLock const &lock,
                                Node const node,
                                Uuid const &tag,
                                FdOwner in) override
    {
        // No -F of diffmonger's own: the receive must create the dataset.
        std::vector<std::string> const &args = receive0_args;

        auto const name = derivedName(node, tag);
        auto identify = identifyReceived(lock, name);

        return PendingImport{ zfs_receive(*zfsCommand, lock, dataset, name, std::move(in), args),
                              std::move(identify) };
    }

    PendingImport importDiff(RepositoryLock const &lock,
                             SnapshotId const &parent,
                             Node const node,
                             Uuid const &tag,
                             FdOwner in) override
    {
        castAndVerify(lock, parent);

        // -F rolls the dataset back to the parent, destroying this
        // repository's snapshots of nodes received after it (design.md §8.5
        // step 3: harmless).
        std::vector<std::string> args = { "-F" };
        args.insert(args.end(), receiven_args.begin(), receiven_args.end());

        auto const name = derivedName(node, tag);
        auto identify = identifyReceived(lock, name);

        return PendingImport{ zfs_receive(*zfsCommand, lock, dataset, name, std::move(in), args),
                              std::move(identify) };
    }

    std::string pretty() const override
    {
        return dataset.str();
    }

    // The tools' version and the kernel module's, which `zfs --version`
    // prints, a line each. Nothing of the dataset or the pool: the text is
    // asked for before import's dataset exists (design.md §8.5).
    Version version(RepositoryLock const &lock) const override
    {
        // One byte more than an id holds, so that the caller sees a longer
        // text as longer.
        auto info = zfs_version_info(*zfsCommand, lock, NodeEntry::maxBackendVersionSize + 1);
        if (!info.failure && info.output.empty())
            info.failure = zfsCommand->extended("--version")->describe() + ": printed nothing";
        return {.text = std::move(info.output), .failure = std::move(info.failure)};
    }

    ZfsBackendDriverImpl(RepositoryParams repositoryParams, DriverArguments args)
        : repositoryParams(std::move(repositoryParams)),
          zfsCommand(std::move(args.zfsCommand)),
          dataset{std::move(args.datasetName)},
          receive0_args(std::move(args.receive0_args)),
          receiven_args(std::move(args.receiven_args))
    {
        always_assert(zfsCommand != nullptr, "the zfs driver has the command it runs as zfs");
    }

private:
    RepositoryParams repositoryParams; // from initargs (design.md §4.13)
    std::unique_ptr<ExternalCommand> zfsCommand; // never null
    zfs::DatasetName dataset;
    std::vector<std::string> receive0_args;
    std::vector<std::string> receiven_args;
};

std::unique_ptr<BackendDriver> ZfsBackendDriver::create(RepositoryParams repositoryParams,
                                                        DriverArguments driverArguments)
{
    return std::make_unique<ZfsBackendDriverImpl>(std::move(repositoryParams),
                                                  std::move(driverArguments));
}

}
