#include <diffmonger/util/FdOwner.hpp>

#include <unistd.h>
#include <fcntl.h>

namespace diffmonger {

/**
 * Creates a pipe pair, with both fds having the given flags set.
 * Note that O_CLOEXEC does not persist following a dup() or dup2().
 */
FdPipePair FdPipePair::create(int const flags)
{
    int fds[2];

    int const r = pipe2(fds, flags);
    if (r == -1)
        throw std::system_error(errno, std::system_category(), "pipe() failed");

    return { .read_end = FdOwner{ fds[0] }, .write_end = FdOwner{ fds[1] } };
}


FdOwner FdOwner::from_syscall(int const fd, char const * const what)
{
    if (fd == -1)
        throw std::system_error(errno,
                                std::system_category(),
                                what);
    return FdOwner{fd};
}


FdOwner FdOwner::dup(int const fd)
{
    return from_syscall(::dup(fd),
                        "dup() failed for given fd",
                        std::to_string(fd));
}

FdOwner FdOwner::dup() const
{
    ensureNotEmpty("dup");
    return FdOwner::dup(fd);
}

FdOwner FdOwner::dup_close_on_exec(int const fd)
{
    auto const fd2 = fcntl(fd, F_DUPFD_CLOEXEC, 0);

    if (fd2 == -1)
        throw std::system_error(
            errno, std::system_category(),
            "FdOwner::dup_close_on_exec: fcntl(fd, F_DUPFD_CLOEXEC, 0) failed");

    return FdOwner{fd2};
}

FdOwner FdOwner::dup_close_on_exec() const
{
    ensureNotEmpty("dup_close_on_exec");

    return FdOwner::dup_close_on_exec(fd);
}

bool FdOwner::is_close_on_exec() const
{
    int const flags = fcntl(fd, F_GETFD);
    if (flags == -1)
        throw std::system_error(errno, std::system_category(),
                                "fcntl");
    return flags&FD_CLOEXEC;
}


void FdOwner::reset()
{
    if (isEmpty())
        return;

    int const r = ::close(fd);

    if ((r == 0) || ((r == -1) && (errno == EINTR)))
    {
        // Failure due to EINTR is fine;
        // Linus says not to re-try close() if it fails due to EINTR
        // because the fd will nevertheless be closed:
        // http://lkml.indiana.edu/hypermail/linux/kernel/0509.1/0877.html
        fd = empty_fd;
    } else // Do /not/ reset fd to empty if close() failed!
    {
        if (errno == EBADF)
            // Presumably this object was constructed from an invalid fd
            // (i.e., one that was already close()ed or that had never been open()ed).
            // This is a logic error.
            throw std::logic_error(std::string("FdOwner::reset(): fd (")
                                   .append(std::to_string(fd))
                                   .append(") is invalid"));
        // If close() fails for another reason, do not throw;
        // it's possibly a failing in the OS or fs rather than an issue related to
        // the calling code.
    }
}

void FdOwner::mov2(int const target_fd)
{
    ensureNotEmpty("mov2");

    if (fd == target_fd)
        // The actual dup2() will be a no-op, but we need to maintain two invariants:
        //   1) {this} is empty upon returning, with the associated fd close()ed.
        //   2) If {this} was non-empty prior to the call,
        //      then upon returning, target_fd must be valid and open.
        // Calling release() satisfies both. Without doing so, the second invariant
        // will be invalidated upon calling reset() prior to returning.
        release();

    dup2(target_fd);

    reset();
}

void FdOwner::dup2(int const target_fd) const
{
    ensureNotEmpty("dup2");

    if (::dup2(fd, target_fd) == -1)
        throw std::system_error(errno, std::system_category(), "dup2");
}

void FdOwner::ensureNotEmpty(char const * const method) const
{
    if (isEmpty())
        throw std::logic_error(
            std::string("FdOwner::")
            .append(method).append("(): called on empty FdOwner"));
}


}
