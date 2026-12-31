#ifndef DIFFMONGER_ZFS_HPP
#define DIFFMONGER_ZFS_HPP

#include <diffmonger/util/FdOwner.hpp>
#include <diffmonger/util/PidOwner.hpp>

#include "ExternalCommand.hpp"
#include "RepositoryLock.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <span>
#include <cstdint>

namespace diffmonger {
namespace zfs {

/**
 * A dataset's name, as diffmonger gives it to zfs: only the user's dataset=
 * (the command line) makes one. Never one read from zfs's output, which
 * stays text (ListedSnapshot, zfs_list_names()): zfs allows names this
 * refuses, and a dataset that is not diffmonger's must never fail a
 * command. Explicit, so that each construction is visible.
 */
class DatasetName
{
public:
    DatasetName() = delete;
    explicit DatasetName(std::string const &str);

    std::string const &str() const
    {
        return dataset;
    }

    bool operator==(DatasetName const &other) const
    {
        return dataset == other.dataset;
    }
private:
    std::string dataset;
};

/**
 * A snapshot's name, as diffmonger gives it to zfs: derived by diffmonger
 * (derivedName(), design.md §3.2), or read from a node's id. Never one read
 * from zfs's output (as DatasetName).
 */
class SnapshotName
{
public:
    SnapshotName() = delete;
    explicit SnapshotName(std::string const &str);

    std::string const &str() const
    {
        return snapshot;
    }
private:
    std::string snapshot;
};

class SnapshotGuid
{
public:
    SnapshotGuid() = delete;
    SnapshotGuid(std::string const &guid);

    std::string str() const
    {
        return std::to_string(guid);
    }

    auto operator<=>(SnapshotGuid const &) const = default;
private:
    uint64_t guid;
};

/**
 * A line of zfs_list_snapshots(): the snapshot's full name
 * (`dataset@snapshot`), kept as text because it need not be one diffmonger
 * would create (SnapshotName refuses names that zfs allows, such as one
 * beginning with a digit), and its GUID, which every snapshot has.
 */
struct ListedSnapshot
{
    std::string name;
    SnapshotGuid guid;
};

struct DatasetSnapshotName
{
    DatasetSnapshotName(DatasetName const &dataset, SnapshotName const &snapshot)
        : dataset(dataset),
          snapshot(snapshot)
    {}

    static std::string str(DatasetName const &dataset, SnapshotName const &snapshot);

    std::string str() const
    {
        return str(dataset, snapshot);
    }

    DatasetName dataset;
    SnapshotName snapshot;
};

/*
 * Every zfs_* function runs zfs, which keeps the given repository lock across
 * exec (design.md §4.1): zfsCommand, the command run as zfs (design.md
 * §4.12), with zfs's arguments appended.
 */

/**
 * Runs `zfs list -H -p -t snapshot -d 1 -o name,guid <dataset>`: the
 * dataset's own snapshots (not its children's). zfs's standard error goes
 * to stderr (an empty FdOwner: /dev/null). Throws command_failed if zfs
 * fails, which it does if the dataset does not exist, and std::runtime_error
 * if its output is malformed. How a failed zfs_get_guid() is told apart
 * from a snapshot that does not exist (design.md §4.11).
 */
std::vector<ListedSnapshot> zfs_list_snapshots(ExternalCommand const &zfsCommand,
                                               RepositoryLock const &lock,
                                               DatasetName const &dataset,
                                               FdOwner stderr);

/**
 * Runs `zfs get -H -p -o value guid <dataset>@<snapshot>`: the snapshot's
 * GUID. Throws command_failed if zfs fails, which cannot tell a snapshot
 * that does not exist from any other failure (design.md §4.11), and so
 * shows nothing of zfs's message: the caller asks again by listing.
 * Throws std::runtime_error if the output is not a GUID.
 */
SnapshotGuid zfs_get_guid(ExternalCommand const &zfsCommand,
                          RepositoryLock const &lock,
                          DatasetSnapshotName const &snapshot);

/**
 * Runs `zfs list -H -o name <options…> <target>` and returns its lines, raw
 * (not parsed as dataset or snapshot names, which need not be ones diffmonger
 * would create). zfs's standard error goes to stderr (an empty FdOwner:
 * /dev/null). Throws command_failed if zfs fails.
 */
std::vector<std::string> zfs_list_names(ExternalCommand const &zfsCommand,
                                        RepositoryLock const &lock,
                                        std::span<std::string const> options,
                                        std::string const &target,
                                        FdOwner stderr);

void zfs_snapshot(ExternalCommand const &zfsCommand,
                  RepositoryLock const &lock,
                  DatasetName const &dataset,
                  SnapshotName const &snapshot);

/**
 * The two streaming functions (zfs_send, zfs_receive) start zfs and return
 * without waiting for it; see the warnings on BackendDriver::initial() and
 * its siblings.
 */

/**
 * Runs `zfs send [-w] [-i @<base>] <dataset>@<snapshot>` into out: raw
 * (-w) if the repository is (design.md §4.13); incremental from base if
 * given, else full.
 */
[[nodiscard]] PidOwner zfs_send(ExternalCommand const &zfsCommand,
                                RepositoryLock const &lock,
                                bool raw,
                                DatasetName const &dataset,
                                std::optional<SnapshotName> const &base,
                                SnapshotName const &snapshot,
                                FdOwner out);

[[nodiscard]] PidOwner zfs_receive(ExternalCommand const &zfsCommand,
                                   RepositoryLock const &lock,
                                   DatasetName const &dataset,
                                   SnapshotName const &snapshot,
                                   FdOwner in,
                                   std::span<std::string const> args = {});

void zfs_remove_snapshot(ExternalCommand const &zfsCommand,
                         RepositoryLock const &lock,
                         DatasetName const &dataset,
                         SnapshotName const &snapshot);

void zfs_rollback(ExternalCommand const &zfsCommand,
                  RepositoryLock const &lock,
                  DatasetSnapshotName const &datasetSnapshot);

/** What `zfs --version` wrote, and how it failed, if it did. */
struct ZfsVersionInfo
{
    std::string output;
    std::optional<std::string> failure;
};

/**
 * Runs `zfs --version`, its standard error passed through, and returns at
 * most max bytes of what it writes on standard output; the rest is read and
 * dropped, so that the command ends as it would. A command that fails is
 * not thrown, but reported, with what it wrote before it failed.
 */
ZfsVersionInfo zfs_version_info(ExternalCommand const &zfsCommand, RepositoryLock const &lock,
                                size_t max);

}}


#endif
