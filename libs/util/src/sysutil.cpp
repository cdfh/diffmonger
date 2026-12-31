#include "sysutil.hpp"

#include <diffmonger/util/FdOwner.hpp>
#include <diffmonger/util/ioutil.hpp>
#include <diffmonger/util/PidOwner.hpp>
#include <diffmonger/util/parser/Parser.hpp>

#include <cstddef>
#include <span>
#include <vector>
#include <cstring>
#include <cerrno>
#include <csignal>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <string>

#include <unistd.h>
#include <fcntl.h>
#include <sys/wait.h>

namespace diffmonger {

#ifndef NDEBUG
void ensure_single_threaded()
{
    std::ifstream status("/proc/self/status");
    if (!status)
        throw std::logic_error("ensure_single_threaded(): cannot read /proc/self/status");

    std::string const prefix = "Threads:";
    for (std::string line; std::getline(status, line); )
    {
        if (line.starts_with(prefix))
        {
            long threads = 0;
            std::istringstream(line.substr(prefix.size())) >> threads;
            if (threads != 1)
                throw std::logic_error(
                    "Bug: about to fork() with " + std::to_string(threads)
                    + " threads; diffmonger must be single-threaded");
            return;
        }
    }

    throw std::logic_error("ensure_single_threaded(): no Threads: line in /proc/self/status");
}
#endif

namespace {

/**
 * The child's side of systemvp3(), between fork() and exec().
 *
 * Only raw system calls (all async-signal-safe, see signal-safety(7)):
 * no FdOwner methods (they can throw), no stdio, no allocation.
 * Never returns.
 */
[[noreturn]] void exec_in_child(char const *path,
                                char const *const *argv,
                                int errno_fd,
                                int (&sources)[3],
                                std::span<int> const inherit_fds) noexcept
{
    // An ignored disposition would be carried across exec().
    // (sigaction(), not signal(): only the former is async-signal-safe.)
    struct sigaction sa{};
    sa.sa_handler = SIG_DFL;
    bool ok = ::sigaction(SIGPIPE, &sa, nullptr) == 0;

    // Move every source that is itself one of 0-2 above 2 first, so that no
    // dup2() below overwrites a source not yet used. Like every source, the
    // copies are closed at exec() (close_range() below).
    for (int &source: sources)
        if (ok && (source < 3))
        {
            source = ::fcntl(source, F_DUPFD_CLOEXEC, 3);
            ok = source != -1;
        }

    // Likewise the errno pipe, so that it survives until exec() and is still the
    // pipe if exec() fails. This copy keeps close-on-exec.
    if (ok && (errno_fd < 3))
    {
        int const moved = ::fcntl(errno_fd, F_DUPFD_CLOEXEC, 3);
        ok = moved != -1;
        if (ok)
            errno_fd = moved;
    }

    // Likewise every descriptor to keep across exec() that is one of 0-2. Its
    // close-on-exec flag is cleared below, after close_range().
    for (int &inherit_fd: inherit_fds)
        if (ok && (inherit_fd < 3))
        {
            inherit_fd = ::fcntl(inherit_fd, F_DUPFD_CLOEXEC, 3);
            ok = inherit_fd != -1;
        }

    for (int target = 0; ok && (target != 3); ++target)
        ok = ::dup2(sources[target], target) != -1;

    // Nothing above 2 survives exec() except the descriptors to inherit: mark
    // every descriptor from 3 up close-on-exec (the sources, now all above 2,
    // and any diffmonger did not open itself, such as one inherited from its
    // own parent), then clear the flag on those to inherit. The errno pipe stays usable until exec().
    // Needs Linux 5.11; on an older kernel this fails and the child reports it
    // through the errno pipe, so the command fails.
    // {concept:linux-specific}: CLOSE_RANGE_CLOEXEC, Linux 5.11 (design.md
    // §4.1, §4.10).
    ok = ok && (::close_range(3, ~0U, CLOSE_RANGE_CLOEXEC) == 0);

    for (int const inherit_fd: inherit_fds)
        ok = ok && (::fcntl(inherit_fd, F_SETFD, 0) != -1);

    if (ok)
        ::execvp(path, const_cast<char *const *>(argv));

    // Something went wrong. Tell the parent.
    int const errno_value = errno;
    std::byte bytes[sizeof(errno_value)];
    ::memcpy(bytes, &errno_value, sizeof(errno_value));
    ioutil::writeall(errno_fd, bytes, sizeof(bytes));

    ::_exit(127);
}

std::string describe(char const *const *argv)
{
    std::ostringstream ss;
    char const separator = ' ';
    char const quote = '"';
    char const escape = '\\';

    bool first = true;
    for (char const * const *arg = argv; *arg; ++arg)
    {
        if (!first)
            ss.put(separator);
        else
            first = false;

        // Use std::quoted for proper quoting and escaping
        ss << std::quoted(*arg, quote, escape);
    }

    return ss.str();
}

}

PidOwner systemvp3(char const *path,
                   char const *const * const argv,
                   FdOwner stdin,
                   FdOwner stdout,
                   FdOwner stderr,
                   std::span<FdOwner const> const inherit,
                   std::string name)
{
    // Everything that can throw or allocate happens here, before the fork.
    if (name.empty())
        name = describe(argv);
#ifndef NDEBUG
    ensure_single_threaded();
#endif

    // Pipe to communicate errno from the child to the parent in case of failure.
    // Important: parent must close() the write end before reading,
    // otherwise EOF will never be received.
    // (Note: no reason for the child to close() the read end.)
    auto pipepair = FdPipePair::create(O_CLOEXEC);

    FdOwner devnull;

    auto const fdOrDevNull =
        [&devnull] (FdOwner const &fdOwner)
        {
            if (fdOwner.isEmpty())
            {
                if (devnull.isEmpty())
                    devnull = FdOwner::from_syscall(open("/dev/null", O_RDWR | O_CLOEXEC),
                                                    "open",
                                                    "/dev/null");
                return devnull.get();
            } else
                return fdOwner.get();
        };

    int sources[3] = { fdOrDevNull(stdin), fdOrDevNull(stdout), fdOrDevNull(stderr) };

    // Plain numbers for the child, which may not use FdOwner methods
    // (nor allocate). Empty FdOwners are skipped.
    std::vector<int> inherit_fds;
    for (FdOwner const &fdOwner: inherit)
        if (!fdOwner.isEmpty())
            inherit_fds.push_back(fdOwner.get());

    auto child = PidOwner::runInChild(
        [write_end=pipepair.write_end.get(), path, argv, &sources,
         inherit_fds=std::span<int>(inherit_fds)] () noexcept
        {
            exec_in_child(path, argv, write_end, sources, inherit_fds);
        },
        name);

    // Parent. Close all fds except the read end of the pipe;
    // they are for the child and not for the parent.
    stdin.reset();
    stdout.reset();
    stderr.reset();
    devnull.reset();

    // Note: if execvp() succeeded, then child's write_end was close()ed due to O_CLOEXEC,
    // so we'll get an immediate EOF.
    pipepair.write_end.reset();

    if (auto const pipedata = ioutil::read2(std::move(pipepair.read_end)); !pipedata.empty())
    {
        if (pipedata.size() != sizeof(int))
            throw std::logic_error("systemvp3(): malformed errno from child running " + name);

        // The child has exited (with status 127); reap it.
        child.wait();

        int errno_value;
        memcpy(&errno_value, pipedata.data(), sizeof(errno_value));
        throw std::system_error(errno_value, std::system_category(),
                                "Failed to run " + name);
    }

    return child;
}

}
