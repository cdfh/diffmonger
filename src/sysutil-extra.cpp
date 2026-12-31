#include "sysutil-extra.hpp"

#include <diffmonger/util/sysutil.hpp>
#include <diffmonger/util/FdOwner.hpp>
#include <diffmonger/util/ioutil.hpp>
#include <diffmonger/util/PidOwner.hpp>

#include <cassert>
#include <ctime>
#include <cerrno>

#include <string>
#include <vector>

#include <err.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/statvfs.h>
#include <sys/wait.h>

namespace diffmonger {

PidOwner systemvp3(ExternalCommand const &command, FdOwner stdin, FdOwner stdout, FdOwner stderr,
                   std::span<FdOwner const> const inherit)
{
    auto const words = command.argv();
    std::vector<char const *> argv;
    for (auto const &word: words)
        argv.push_back(word.c_str());
    argv.push_back(nullptr);

    return systemvp3(argv[0], argv.data(), std::move(stdin), std::move(stdout), std::move(stderr),
                     inherit, command.describe());
}

void systemvp_throw_on_failure(ExternalCommand const &command,
                               std::span<FdOwner const> const inherit)
{
    systemvp3(command, FdOwner{}, FdOwner::dup_close_on_exec(STDOUT_FILENO),
              FdOwner::dup_close_on_exec(STDERR_FILENO), inherit).wait_or_throw();
}

std::string systemvp_str(ExternalCommand const &command, FdOwner stderr,
                         std::span<FdOwner const> const inherit)
{
    auto pipe = FdPipePair::create();

    PidOwner child = systemvp3(command, FdOwner{}, std::move(pipe.write_end),
                               std::move(stderr), inherit);

    auto const bytes =
        ioutil::read2(std::move(pipe.read_end));

    child.wait_or_throw();

    return std::string(reinterpret_cast<char const *>(bytes.data()),
                       bytes.size());
}

std::string systemvp_strchomp(ExternalCommand const &command, FdOwner stderr,
                              std::span<FdOwner const> const inherit)
{
    auto out = systemvp_str(command, std::move(stderr), inherit);

    if (!out.empty() && (out.back() == '\n'))
        out.pop_back();

    return out;
}


std::string concat_interspersed(char const *const *argv, char const *const separator)
{
    if (!argv || !*argv)
        throw std::invalid_argument("args_to_string: argv empty");

    std::string out = *argv++;

    while (*argv)
        out.append(separator).append(*argv++);

    return out;
}

void fsyncFile(FdOwner const &fd, std::string const &what)
{
    if (::fsync(fd.get()) != 0)
        throw std::system_error(errno, std::system_category(), "fsync " + what);
}

void fsyncDirectory(std::filesystem::path const &directory)
{
    auto const fd = FdOwner::from_syscall(
        open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC),
        "open", directory.native());
    fsyncFile(fd, directory.native());
}

void fsyncDirectoryPerhapsReadOnly(std::filesystem::path const &directory)
{
    try
    {
        fsyncDirectory(directory);
    } catch (std::system_error const &e)
    {
        // Asked of the kernel only now: a read-only mount of a filesystem
        // that is written through another is synced like any.
        struct statvfs filesystem;
        if ((e.code() == std::errc::invalid_argument
             || e.code() == std::errc::read_only_file_system)
            && ::statvfs(directory.c_str(), &filesystem) == 0
            && (filesystem.f_flag & ST_RDONLY))
            return;
        throw;
    }
}

void renameDurably(std::filesystem::path const &from, std::filesystem::path const &to)
{
    std::filesystem::rename(from, to);
    fsyncDirectory(to.parent_path());
    if (from.parent_path() != to.parent_path())
        fsyncDirectory(from.parent_path());
}

void writeNewFileDurably(std::filesystem::path const &path,
                         std::span<std::byte const> const bytes)
{
    auto const fd = FdOwner::from_syscall(
        open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, newFileMode),
        "open", path.native());
    ioutil::write(fd, bytes);
    fsyncFile(fd, path.native());
}

void createFileDurably(std::filesystem::path const &path,
                       std::span<std::byte const> const bytes)
{
    writeNewFileDurably(path, bytes);
    fsyncDirectory(path.parent_path().empty() ? "." : path.parent_path());
}

}
