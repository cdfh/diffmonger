#include <diffmonger/util/ioutil.hpp>
#include <diffmonger/util/FdOwner.hpp>

#include <unistd.h>
#include <fcntl.h>

#include <cassert>


namespace diffmonger {
namespace ioutil {


// Writes full data; async-signal-safe.
// Returns true on success, false on error.
// If an error occurs, errno is preserved.
bool writeall(int const fd, std::byte const *ptr, size_t const nbytes) noexcept
{
    auto const end = ptr + nbytes;
    while (ptr != end)
    {
        ssize_t const nwritten = ::write(fd, ptr, end - ptr);

        if (nwritten < 0)
        {
            if (errno == EINTR)
                continue;
            return false;
        } else
            ptr += nwritten;
    }
    return true;
}

void write_secure(FdOwner const &fd, std::span<std::byte const> const data)
{
    if (!writeall(fd.get(), data.data(), data.size()))
        throw std::system_error(errno, std::system_category(), "write() failed");
}

void write_secure2(FdOwner fd, std::span<std::byte const> const data)
{
    return write_secure(fd, data);
}

void write(FdOwner const &fd, std::span<std::byte const> const data)
{
    return write_secure(fd, data);
}

void write2(FdOwner fd, std::span<std::byte const> const data)
{
    write(fd, data);
}

std::vector<std::byte> read(FdOwner const &fd, size_t const bufsize)
{
    std::vector<std::byte> out;
    std::vector<std::byte> buf(bufsize);
    consume(fd, buf,
            [&out] (std::span<std::byte> bytes)
            {
                out.insert(out.end(), bytes.begin(), bytes.end());
            });
    return out;
}

std::vector<std::byte> read2(FdOwner fd)
{
    return read(fd);
}

[[nodiscard]] size_t readBytes(FdOwner const &fd, std::span<std::byte> const buffer)
{
    std::byte *ptr = buffer.data();
    std::byte *const end = ptr + buffer.size();

    while (ptr != end)
    {
        assert(ptr < end);

        ssize_t const nread = ::read(fd.get(), ptr, end - ptr);

        if (nread < 0)
        {
            if (errno == EINTR)
                continue;
            throw std::system_error(errno, std::system_category(), "read() failed");
        } else if (nread == 0)
        { // EOF
            return ptr - buffer.data();
        } else
        {
            ptr += nread;
        }
    }

    return ptr - buffer.data();
}

void readBytesExact(FdOwner const &fd,
                    std::span<std::byte> buffer,
                    std::string_view const what)
{
    size_t const nbytes = readBytes(fd, buffer);
    if (nbytes != buffer.size())
        throw std::runtime_error(std::string(what));
}

std::expected<std::vector<std::byte>, std::system_error>
tryReadFile(std::filesystem::path const &path, size_t const max)
{
    std::string const what = "Could not read file (" + path.native() + ")";
    int const fd = open(path.native().c_str(), O_RDONLY | O_CLOEXEC);
    if (fd == -1)
        return std::unexpected{std::system_error(errno, std::system_category(), what)};
    FdOwner const owner{fd};

    if (max == SIZE_MAX)
        return read(owner);

    std::vector<std::byte> bytes(max + 1);
    bytes.resize(readBytes(owner, bytes));
    if (bytes.size() > max)
        return std::unexpected{std::system_error(
            EFBIG, std::system_category(),
            what + ": it holds more than " + std::to_string(max) + " bytes")};
    return bytes;
}

std::vector<std::byte> readfile(std::filesystem::path const &path, size_t const max)
{
    auto bytes = tryReadFile(path, max);
    if (!bytes)
        throw bytes.error();
    return std::move(*bytes);
}

void writefile(std::filesystem::path const &path,
               std::span<std::byte const> const bytes,
               int mode,
               bool must_create)
{
    int const flags = O_WRONLY | O_CREAT | O_CLOEXEC |
        (must_create ? O_EXCL : O_TRUNC);

    FdOwner fd = FdOwner::from_syscall(open(path.native().c_str(), flags, mode),
                                       "open",
                                       path.native());

    write(std::move(fd), bytes);
}

}}
