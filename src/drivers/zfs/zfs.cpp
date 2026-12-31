#include "zfs.hpp"
#include "Formats.hpp"
#include "sysutil-extra.hpp"

#include <diffmonger/util/ioutil.hpp>
#include <diffmonger/util/misc.hpp>

#include <regex>
#include <algorithm>
#include <array>
#include <charconv>


namespace diffmonger {
namespace zfs {

namespace {

// The descriptors every zfs command keeps across exec: the repository lock
// (design.md §4.1; empty when there is none).
std::span<FdOwner const> inherited(RepositoryLock const &lock)
{
    return { &lock.fd, 1 };
}

// zfs list's output, as its lines, each of which must end in a newline.
std::vector<std::string_view> lines(std::string const &str)
{
    std::vector<std::string_view> out;
    for (auto it = str.begin(); it != str.end(); )
    {
        auto const it_newline = std::find(it, str.end(), '\n');
        if (it_newline == str.end())
            throw std::runtime_error("zfs list: output malformed; no trailing newline");
        out.emplace_back(it, it_newline);
        it = std::next(it_newline);
    }
    return out;
}
}


/*
 * Names and GUIDs come from outside the code (the command line, zfs's
 * output, a node's id, which a sender chooses: design.md §12), so a bad one
 * is a std::runtime_error, never a std::logic_error, and is shown escaped.
 * What they allow is read back unchanged by a POSIX shell, which a zfs-cmd
 * through ssh relies on (design.md §4.12).
 */

DatasetName::DatasetName(std::string const &str) : dataset(str)
{
    // Not beginning with '-': the name is passed to zfs as an argument of its
    // own, where one beginning with '-' would be read as an option.
    static const std::regex regex(R"(^[a-zA-Z0-9_\.][a-zA-Z0-9_\-\.]*(/[a-zA-Z0-9_\-\.]+)*$)");

    if (!std::regex_match(dataset, regex))
        throw std::runtime_error("Invalid dataset name: " + escapedForDisplay(dataset));
}

SnapshotName::SnapshotName(std::string const &str) : snapshot(str)
{
    // Names that zfs lists are never parsed as a SnapshotName (ListedSnapshot),
    // so a snapshot of the user's own, whatever its name, never refuses one.
    static const std::regex regex(R"(^[a-zA-Z][a-zA-Z0-9_\-\.:]{0,254}$)");

    if (!std::regex_match(snapshot, regex))
        throw std::runtime_error("Invalid snapshot name: " + escapedForDisplay(snapshot));
}

// A GUID in canonical decimal: no sign, no leading zero, within a u64, and
// not 0 (no reason it cannot be, but it is astronomically unlikely, so a 0
// means something is wrong). So str() gives back exactly what was given.
SnapshotGuid::SnapshotGuid(std::string const &guid)
    : guid(
        [&guid]
        {
            uint64_t out = 0;
            auto const [end, ec] = std::from_chars(guid.data(), guid.data() + guid.size(), out);
            if (guid.empty() || guid.front() == '0' || ec != std::errc{}
                || end != guid.data() + guid.size())
                throw std::runtime_error("Invalid guid: " + escapedForDisplay(guid));
            return out;
        }())
{
}

std::string DatasetSnapshotName::str(DatasetName const &dataset,
                                     SnapshotName const &snapshot)
{
    return concat(dataset.str(), "@", snapshot.str());
}

std::vector<std::string> zfs_list_names(ExternalCommand const &zfsCommand,
                                        RepositoryLock const &lock,
                                        std::span<std::string const> const options,
                                        std::string const &target,
                                        FdOwner stderr)
{
    auto const command =
        zfsCommand.extended("list", "-H", "-o", "name")->extended(options)->extended(target);
    auto const str = systemvp_str(*command, std::move(stderr), inherited(lock));

    auto const listed = lines(str);
    return {listed.begin(), listed.end()};
}

void zfs_snapshot(ExternalCommand const &zfsCommand,
                  RepositoryLock const &lock,
                  DatasetName const &dataset,
                  SnapshotName const &snapshot)
{
    systemvp_throw_on_failure(
        *zfsCommand.extended("snapshot", DatasetSnapshotName(dataset, snapshot).str()),
        inherited(lock));
}

std::vector<ListedSnapshot> zfs_list_snapshots(ExternalCommand const &zfsCommand,
                                               RepositoryLock const &lock,
                                               DatasetName const &dataset,
                                               FdOwner stderr)
{
    auto const str =
        systemvp_str(*zfsCommand.extended("list", "-H", "-p", "-t", "snapshot", "-d", "1",
                                          "-o", "name,guid", dataset.str()),
                     std::move(stderr), inherited(lock));

    std::vector<ListedSnapshot> out;

    for (std::string_view const line: lines(str))
    {
        // -H separates the columns with a tab.
        auto const it_tab = std::find(line.begin(), line.end(), '\t');

        if (it_tab == line.end() || it_tab == line.begin())
            throw std::runtime_error(
                "zfs list: output malformed: " + escapedForDisplay(std::string(line)));

        out.push_back(ListedSnapshot{ std::string(line.begin(), it_tab),
                                      SnapshotGuid{std::string(std::next(it_tab), line.end())} });
    }

    return out;
}

SnapshotGuid zfs_get_guid(ExternalCommand const &zfsCommand,
                          RepositoryLock const &lock,
                          DatasetSnapshotName const &snapshot)
{
    // zfs's standard error goes to /dev/null (an empty FdOwner): a failure
    // here is not reported, only asked about again by listing.
    return SnapshotGuid{
        systemvp_strchomp(*zfsCommand.extended("get", "-H", "-p", "-o", "value", "guid",
                                               snapshot.str()),
                          FdOwner{}, inherited(lock))};
}

PidOwner zfs_send(ExternalCommand const &zfsCommand,
                  RepositoryLock const &lock,
                  bool const raw,
                  DatasetName const &dataset,
                  std::optional<SnapshotName> const &base,
                  SnapshotName const &snapshot,
                  FdOwner out)
{
    std::vector<std::string> args{"send"};
    if (raw)
        args.push_back("-w");
    if (base)
        args.insert(args.end(), {"-i", "@" + base->str()});
    args.push_back(DatasetSnapshotName(dataset, snapshot).str());

    return systemvp3(*zfsCommand.extended(args), FdOwner{}, std::move(out),
                     FdOwner::dup_close_on_exec(STDERR_FILENO), inherited(lock));
}

PidOwner zfs_receive(ExternalCommand const &zfsCommand,
                     RepositoryLock const &lock,
                     DatasetName const &dataset,
                     SnapshotName const &snapshot,
                     FdOwner in,
                     std::span<std::string const> args)
{
    auto const command = zfsCommand.extended("receive")->extended(args)
        ->extended(DatasetSnapshotName(dataset, snapshot).str());

    return systemvp3(*command, std::move(in), FdOwner::dup_close_on_exec(STDOUT_FILENO),
                     FdOwner::dup_close_on_exec(STDERR_FILENO), inherited(lock));
}

void zfs_remove_snapshot(ExternalCommand const &zfsCommand,
                         RepositoryLock const &lock,
                         DatasetName const &dataset,
                         SnapshotName const &snapshot)
{
    systemvp_throw_on_failure(
        *zfsCommand.extended("destroy", DatasetSnapshotName(dataset, snapshot).str()),
        inherited(lock));
}

void zfs_rollback(ExternalCommand const &zfsCommand,
                  RepositoryLock const &lock,
                  DatasetSnapshotName const &datasetSnapshot)
{
    systemvp_throw_on_failure(*zfsCommand.extended("rollback", "-r", datasetSnapshot.str()),
                              inherited(lock));
}

ZfsVersionInfo zfs_version_info(ExternalCommand const &zfsCommand, RepositoryLock const &lock,
                                size_t const max)
{
    ZfsVersionInfo out;

    // Declared before the pipe pair, so that on any exit the pipe's ends are
    // closed before the child is waited on (BackendDriver::initial()).
    PidOwner child;
    {
        auto pipe = FdPipePair::create();
        child = systemvp3(*zfsCommand.extended("--version"), FdOwner{},
                          std::move(pipe.write_end),
                          FdOwner::dup_close_on_exec(STDERR_FILENO), inherited(lock));

        out.output.resize(max);
        out.output.resize(
            ioutil::readBytes(pipe.read_end, std::as_writable_bytes(std::span(out.output))));
        std::array<std::byte, 4096> rest;
        ioutil::consume(pipe.read_end, rest, [] (std::span<std::byte const>) {});
    }

    try
    {
        child.wait_or_throw();
    } catch (command_failed const &e)
    {
        out.failure = e.what();
    }
    return out;
}

}}
