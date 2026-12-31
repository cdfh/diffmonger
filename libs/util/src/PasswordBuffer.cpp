#include <diffmonger/util/PasswordBuffer.hpp>
#include <diffmonger/util/FdOwner.hpp>
#include <diffmonger/util/ioutil.hpp>
#include <diffmonger/util/sysutil.hpp>

#include <termios.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/signalfd.h>
#include <cstring>
#include <string_view>
#include <cerrno>
#include <memory>
#include <span>
#include <algorithm>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <system_error>
#include <cstdint>

namespace diffmonger {

namespace {

size_t pageSize()
{
    static size_t const size = [] {
        long const x = sysconf(_SC_PAGESIZE);
        if (x == -1)
            throw std::system_error(errno, std::system_category(), "sysconf: _SC_PAGESIZE");
        return static_cast<size_t>(x);
    }();
    return size;
}

struct Mapping
{
    char *base;
    size_t size;
};

struct BySize
{
    using is_transparent = void;
    bool operator()(Mapping const &a, Mapping const &b) const { return a.size < b.size; }
    bool operator()(Mapping const &a, size_t const b) const { return a.size < b; }
    bool operator()(size_t const a, Mapping const &b) const { return a < b.size; }
};

/**
 * The mappings of freed buffers, zeroed, locked, and kept for reuse (see
 * PasswordBuffer). Never destroyed, so that a buffer freed during static
 * destruction still has somewhere to go.
 */
class KeptMappings
{
    std::mutex mutex;
    std::multiset<Mapping, BySize> kept;

public:
    // The smallest kept mapping of at least size bytes, removed from those
    // kept, or nothing if none is that large.
    std::optional<Mapping> take(size_t const size)
    {
        std::lock_guard const guard(mutex);
        auto const it = kept.lower_bound(size);
        if (it == kept.end())
            return std::nullopt;
        Mapping const m = *it;
        kept.erase(it);
        return m;
    }

    // Zeroes the whole of m and keeps it. Out of memory for the set
    // (std::bad_alloc) is not recovered from: from a destructor it ends the
    // process, after the zeroing.
    void give(Mapping const m)
    {
        ::explicit_bzero(m.base, m.size);
        std::lock_guard const guard(mutex);
        kept.insert(m);
    }
};

KeptMappings &keptMappings()
{
    static KeptMappings *const k = new KeptMappings;
    return *k;
}

// A new mapping of size bytes (a multiple of the page size), locked and
// marked before any secret is written to it.
Mapping newMapping(size_t const size)
{
    void *const p = ::mmap(nullptr, size, PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED)
        throw std::system_error(errno, std::system_category(), "mmap");

    auto fail = [&] (char const *what)
    {
        int const e = errno;
        ::munmap(p, size);
        throw std::system_error(e, std::system_category(), what);
    };
    if (::madvise(p, size, MADV_DONTDUMP) != 0)
        fail("madvise(MADV_DONTDUMP)");
    if (::madvise(p, size, MADV_DONTFORK) != 0)
        fail("madvise(MADV_DONTFORK)");
    if (::mlock(p, size) != 0)
        fail("mlock");
    return Mapping{static_cast<char *>(p), size};
}

}


PasswordBuffer::PasswordBuffer(size_t const length)
    : length(length)
{
    size_t const page = pageSize();
    // + 1 for the null terminator (see capacity).
    if (length > SIZE_MAX - page)
        throw std::runtime_error("PasswordBuffer: too large");
    size_t const needed = (length + 1 + page - 1)/page*page;

    std::optional<Mapping> const kept = keptMappings().take(needed);
    Mapping const mapping = kept ? *kept : newMapping(needed);
    password = mapping.base;
    capacity = mapping.size;
}

PasswordBuffer::~PasswordBuffer()
{
    keptMappings().give(Mapping{password, capacity});
}

void PasswordBuffer::write(FdOwner const &fd) const
{
    ioutil::write_secure(fd, std::as_bytes(std::span(password, length)));
}

std::unique_ptr<PasswordBuffer>
PasswordBuffer::readuntil(FdOwner fd,
                          std::span<char const> const sentinel,
                          size_t const limit,
                          std::function<void()> const &beforeRead)
{
    // A whole page (less the byte for the terminator), which nearly every
    // secret fits in, so that it is rarely grown and copied.
    size_t const size0 = std::min<size_t>(pageSize() - 1, limit);

    std::unique_ptr<PasswordBuffer> buffer =
        std::make_unique<PasswordBuffer>(size0);

    size_t password_length = 0;
    bool done = false;
    while (!done)
    {
        if (password_length == buffer->getSize())
        {
            if (buffer->getSize() >= limit)
                break;
            buffer = buffer->resizedTo(std::min(buffer->getSize()*2 + 1, limit));
        }

        if (beforeRead)
            beforeRead();
        ssize_t const nread =
            ::read(fd.get(),
                   const_cast<char *>(buffer->password) + password_length,
                   buffer->getSize() - password_length);

        if (nread < 0)
        {
            if (errno == EINTR)
                continue;
            throw std::system_error(errno, std::system_category(), "read() failed");
        } else if (nread == 0)
        { // EOF
            done = true;
        } else if (sentinel.empty())
        {
            password_length += nread;
        } else
        {
            auto const *search_begin = buffer->password + password_length;
            auto const *search_end = search_begin + nread;
            auto const it = std::search(search_begin, search_end,
                                        sentinel.begin(), sentinel.end());
            done = it != search_end;
            password_length = it - buffer->password;
        }
    }

    buffer->shrinkTo(password_length);
    return buffer;
}

void PasswordBuffer::shrinkTo(size_t const newlen) noexcept
{
    // What was read beyond newlen (after a sentinel, say) is zeroed, with
    // the old terminator; the byte at newlen becomes the new one.
    ::explicit_bzero(password + newlen, length - newlen + 1);
    length = newlen;
}

namespace {

// Thrown out of a passphrase prompt by a signal that arrived during it.
struct Signalled
{
    int signal;
};

/**
 * The signals that end or stop a command at its terminal, held back while
 * a passphrase is typed, so that none takes effect while echo is off
 * (cryptographic-design.md §3). Not handled: blocked, and read like input
 * through a signalfd ({concept:linux-specific}), so that the prompt is
 * left as by any exception and the terminal is put back by a destructor.
 * Those ignored are left alone: Linux keeps a blocked signal pending even
 * when it is ignored, and it would be read here.
 */
class SignalsHeld
{
    sigset_t held, before;
    FdOwner signals;

public:
    SignalsHeld()
    {
#ifndef NDEBUG
        // The mask is the calling thread's: another thread would still
        // take the signal.
        ensure_single_threaded();
#endif
        sigemptyset(&held);
        for (int const signal: {SIGHUP, SIGINT, SIGQUIT, SIGTERM, SIGTSTP})
        {
            struct sigaction action{};
            if (::sigaction(signal, nullptr, &action) != 0)
                throw std::system_error(errno, std::system_category(), "sigaction");
            if (action.sa_handler != SIG_IGN)
                sigaddset(&held, signal);
        }
        signals = FdOwner::from_syscall(::signalfd(-1, &held, SFD_CLOEXEC), "signalfd");
        if (::sigprocmask(SIG_BLOCK, &held, &before) != 0)
            throw std::system_error(errno, std::system_category(), "sigprocmask");
    }

    ~SignalsHeld() { ::sigprocmask(SIG_SETMASK, &before, nullptr); }

    // Returns when input can be read; throws Signalled if a signal comes
    // first.
    void awaitInput(int const input) const
    {
        pollfd fds[] = {{signals.get(), POLLIN, 0}, {input, POLLIN, 0}};
        while (::poll(fds, 2, -1) < 0)
            if (errno != EINTR)
                throw std::system_error(errno, std::system_category(), "poll");
        if (fds[0].revents == 0)
            return;
        signalfd_siginfo info;
        if (::read(signals.get(), &info, sizeof info) != sizeof info)
            throw std::system_error(errno, std::system_category(), "read from a signalfd");
        throw Signalled{static_cast<int>(info.ssi_signo)};
    }
};

// Echo off on the terminal, from construction to destruction.
class EchoDisabled
{
    FdOwner tty;
    termios attr_orig;

public:
    // Opened for writing too: the prompt and the newline after the
    // passphrase go to the terminal itself, never to standard output,
    // which may be carrying data (a key, say).
    EchoDisabled(std::filesystem::path const &ttypath)
        : tty(FdOwner::from_syscall(
                  open(ttypath.c_str(), O_RDWR | O_CLOEXEC | O_NOCTTY),
                  "Failed to open given tty for reading password",
                  ttypath.native()))
    {
        if (tcgetattr(tty.get(), &attr_orig) != 0)
            throw std::system_error(errno, std::system_category(), "tcgetattr");

        termios attr = attr_orig;
        // Disable echo.
        attr.c_lflag &= ~ECHO;
        // Enable canonical mode (newline flushes input).
        attr.c_lflag |= ICANON;

        if (tcsetattr(tty.get(), TCSANOW, &attr) != 0)
            throw std::system_error(errno, std::system_category(), "tcsetattr");
    }

    int fd() const { return tty.get(); }

    auto duptty() const { return tty.dup_close_on_exec(); }

    void say(std::string_view const text) const
    {
        ioutil::write(tty, std::as_bytes(std::span(text)));
    }

    ~EchoDisabled()
    {
        tcsetattr(tty.get(), TCSANOW, &attr_orig);
        try { say("\n"); } catch (...) {}
    }
};

}

std::unique_ptr<PasswordBuffer>
PasswordBuffer::readPasswordFromTty(
        std::string_view const prompt,
        std::filesystem::path const tty)
{
    // See also: getpass(3) on Linux (unistd.h), but this is deprecated.
    for (;;)
    {
        try
        {
            // In this order: the signals are held before echo goes off and
            // until it is back.
            SignalsHeld const signals;
            EchoDisabled const echoDisabled{tty};

            echoDisabled.say(prompt);

            // Read the password.
            // Do not use buffered IO (fgets(), etc);
            // we do not want the password stored (even if only transiently) in additional buffers!
            std::string_view const newline = "\n";
            return readuntil(echoDisabled.duptty(), {newline}, SIZE_MAX,
                             [&] { signals.awaitInput(echoDisabled.fd()); });
        } catch (Signalled const &s)
        {
            // The terminal is as it was found and the signal is no longer
            // held: it now does what it would have done. It ends the
            // command here, unless it stops it (Ctrl-Z): then the
            // passphrase is asked for again once the command is continued.
            ::raise(s.signal);
        }
    }
}


std::unique_ptr<PasswordBuffer> PasswordBuffer::clone() const
{
    return resizedTo(length);
}

std::unique_ptr<PasswordBuffer> PasswordBuffer::resizedTo(size_t const newlen) const
{
    auto out = std::make_unique<PasswordBuffer>(newlen);
    size_t const n = std::min(newlen, length);
    for (size_t i=0; i != n; ++i)
        out->password[i] = password[i];
    out->password[n] = 0;
    return out;
}

}
