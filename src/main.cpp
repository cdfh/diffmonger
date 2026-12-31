#include "CommandLineInterface.hpp"
#include "Driver.hpp"

#include <diffmonger/util/parser/Parser.hpp>

#include <iostream>
#include <new>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include <cerrno>
#include <fcntl.h>
#include <unistd.h>

namespace
{

/**
 * Points each of descriptors 0, 1 and 2 that is closed at /dev/null
 * (design.md §4.7), so that no file diffmonger opens later takes a standard
 * number, where whatever is written to standard output or error would go
 * into it. Taken in increasing order, so each open() returns the number
 * just found closed (the lowest free). Returns false, having said why if it
 * can, if /dev/null cannot be opened: nothing else has been done.
 */
bool open_closed_standard_descriptors()
{
    for (int fd = 0; fd <= 2; ++fd)
    {
        if (::fcntl(fd, F_GETFD) != -1 || errno != EBADF)
            continue;
        // Not O_CLOEXEC: a child inherits standard descriptors as they are.
        int const opened = ::open("/dev/null", O_RDWR);
        if (opened == fd)
            continue;
        std::string const why = opened < 0 ? std::strerror(errno) : "it took another number";
        std::string const message = diffmonger::programName()
            + ": descriptor " + std::to_string(fd)
            + " is closed, and /dev/null cannot be opened in its place (" + why
            + "); nothing was done (design.md §4.7)\n";
        if (::fcntl(STDERR_FILENO, F_GETFD) != -1)
            (void) !::write(STDERR_FILENO, message.data(), message.size());
        return false;
    }
    return true;
}

/**
 * Whether everything written to standard output, through std::cout or C
 * stdio, has reached it: both are flushed and their errors checked, and if
 * any write failed, it is said on standard error. A write that failed while
 * the command ran (a full disk; a reader that has gone, SIGPIPE being
 * ignored) is found only here, when the command ends (design.md §4.5).
 */
bool standard_output_written()
{
    // std::cout writes through C stdio's stdout (it is synchronised with
    // stdio), so stdout is flushed first, while its errno says why it failed.
    errno = 0;
    bool const flushed = std::fflush(stdout) == 0;
    int const error = errno;
    std::cout.flush();
    if (flushed && std::cout && !std::ferror(stdout))
        return true;
    std::cerr << "Could not write standard output"
              << (error ? std::string(": ") + std::strerror(error) : std::string()) << "\n";
    return false;
}

}

int main(int argc, char *argv[])
{
    // First of all, before anything is opened or any library initialised
    // (design.md §4.7).
    if (!open_closed_standard_descriptors())
        return 1;

    // A write to a pipe whose reader has gone fails with EPIPE instead of killing
    // diffmonger, so that the failure can be reported (for example, which of
    // diffmonger and a zfs command failed first). Children get the default
    // disposition back (systemvp3()).
    std::signal(SIGPIPE, SIG_IGN);

    // A failure is a std::runtime_error, or running out of memory, which is
    // the machine's condition and not a bug: each is reported, and the command
    // exits 1 (design.md §4.5). Nothing else is caught. A std::logic_error (a
    // failed assertion) or any other exception is a bug in diffmonger, and
    // ends in std::terminate(), which reports it and aborts; since no handler
    // matches, the stack is not unwound first, so a core dump shows where it
    // was thrown.
    try
    {
        int const status = diffmonger::cli_interface::run(argc, argv);
        return standard_output_written() ? status : 1;
    } catch (std::runtime_error const &e)
    {
        std::cerr << e.what() << "\n";
        return 1;
    } catch (std::bad_alloc const &)
    {
        std::cerr << "Out of memory\n";
        return 1;
    }
}
