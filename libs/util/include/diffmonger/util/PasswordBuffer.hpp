#ifndef DIFFMONGER_UTIL_PASSWORDBUFFER_HPP
#define DIFFMONGER_UTIL_PASSWORDBUFFER_HPP

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string_view>
#include <memory>
#include <filesystem>

// TODO: See libsodium's docs on sodium_malloc():
//   https://libsodium.gitbook.io/doc/memory_management
// In particular, sodium puts guard pages before and after the allocated memory;
// attempts to read data from the guard pages result in a fault.
// This reduces risk of sensitive data being copied by reading off the end of
// buffers. Obviously, this isn't useful in the current application,
// because diffmonger has no buffer overruns!
//
// TODO: A call to std::abort() elsewhere in the code will bypass the destructor
// and risk leaving the password in memory. This is very low risk given that
// the password won't be in swapspace (as we disallow it).
// A mitigation would be to have a global list of
// instances and override the terminate handler to delete said instances.
// However, other ways the program could abort (e.g., segfault) still
// bypass any such safety. Possibly a better mitigation is to encrypt
// the password. While this provides zero theoretical security advantage,
// it offers a practical advantage in substantially increasing the practical
// difficulty of recovering both the ciphertext and the key from memory.


namespace diffmonger {

class FdOwner;

/**
 * A secret in memory that is locked (never swapped out), excluded from core
 * dumps, and not copied into child processes (cryptographic-design.md §3).
 *
 * Each buffer's storage is a mapping of whole pages of its own, which
 * makes MADV_DONTFORK possible (on heap memory it would break a child's
 * malloc between fork and exec). A freed buffer's mapping is zeroed, the
 * whole of it, and kept for reuse, never unlocked or unmapped: unlocking could unlock pages
 * locked before the allocation (by mlockall(), say), and memory once
 * locked is kept for every later buffer that fits in it. A new buffer takes
 * the smallest kept mapping it fits in, and maps a new one only if none
 * does; since a mapping is at least a page and nearly every secret is
 * smaller, after the first few buffers no system call is made. The kept
 * mappings are shared by all threads, under a mutex.
 */
class PasswordBuffer
{
public:
    explicit PasswordBuffer(size_t length);


    /**
     * Delete all other constructors, including default and move constructors.
     * These would not be hard to write,
     * but deleting them in favour of client code using std::unique_ptr in their place
     * reduces the surface area for bugs without any drawbacks,
     * which is particularly beneficial given the sensitivity of storing passwords.
     */
    PasswordBuffer() = delete;
    PasswordBuffer(PasswordBuffer &&) = delete;
    PasswordBuffer &operator=(PasswordBuffer &&) = delete;

    std::unique_ptr<PasswordBuffer> clone() const;


    /**
     * Reads until the first occurrence of sentinel, or until EOF if
     * sentinel is empty, or until limit bytes have been read, whichever
     * comes first. The buffer starts as a whole page and doubles as it
     * fills, up to limit, so that only about twice what is read is ever
     * locked: a caller that refuses more than n bytes passes n + 1, and
     * refuses a result longer than n, without reading or locking the rest.
     * The result is the buffer read into, shortened in place to what was
     * read. May read beyond the sentinel, in which case the extra bytes
     * are discarded (zeroed). beforeRead, if given, is called before each
     * read; what it throws leaves no buffer behind.
     */
    static std::unique_ptr<PasswordBuffer> readuntil(
        FdOwner fd,
        std::span<char const> sentinel = {},
        size_t limit = SIZE_MAX,
        std::function<void()> const &beforeRead = {});

    /**
     * Asks at the terminal, with echo off, and returns the line typed,
     * without its newline. A signal that would end the command (SIGHUP,
     * SIGINT, SIGQUIT, SIGTERM) or stop it (SIGTSTP) takes effect only
     * once echo is back on; after a stop, the passphrase is asked for
     * again from the start (cryptographic-design.md §3).
     */
    // TODO: Use pinentry(1) for this.
    static std::unique_ptr<PasswordBuffer> readPasswordFromTty(
        std::string_view prompt,
        std::filesystem::path tty = "/dev/tty");

    void write(FdOwner const &fd) const;

    size_t getSize() const { return length; }

    char const *getPointer() const { return password; }
    char *getWritePointer() { return password; }

    std::span<char const> getSpan() const { return std::span(getPointer(), getSize()); }

    // For libsodium... The reinterpret_cast is safe here; the standard allows it.
    unsigned char const *getUPointer() const
    { return reinterpret_cast<unsigned char const *>(getPointer()); }
    unsigned char *getWriteUPointer()
    { return reinterpret_cast<unsigned char*>(getWritePointer()); }

    ~PasswordBuffer();

protected:
    std::unique_ptr<PasswordBuffer> resizedTo(size_t const newlen) const;

    /** Shortens the buffer to newlen <= getSize(), in place. */
    void shrinkTo(size_t newlen) noexcept;

private:
    /**
     * Start of this buffer's mapping, page-aligned, of capacity bytes
     * (a multiple of the page size, at least length + 1, the byte after the
     * password being room for a null terminator, which is not secret).
     * The password can contain arbitrary data; it is not null terminated.
     */
    char *password;
    size_t capacity;
    /**
     * Password length.
     */
    size_t length;
};

}

#endif
