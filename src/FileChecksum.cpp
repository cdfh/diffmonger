#include "FileChecksum.hpp"
#include "Checksummer.hpp"
#include "assert.hpp"

#include <algorithm>
#include <stdexcept>

namespace diffmonger {

namespace {
unsigned char const *u(std::byte const *p) { return reinterpret_cast<unsigned char const *>(p); }
unsigned char *u(std::byte *p) { return reinterpret_cast<unsigned char *>(p); }
}

template <size_t N>
Checksummer<N>::Checksummer()
{
    if (sodium_init() < 0)
        throw std::runtime_error("libsodium init failed");
    if (crypto_generichash_init(&state, nullptr, 0, N) != 0)
        throw std::runtime_error("crypto_generichash_init failed");
}

template <size_t N>
void Checksummer<N>::update(std::span<std::byte const> const data)
{
    always_assert(!finished, "Checksummer::update() after checksum()");
    if (crypto_generichash_update(&state, u(data.data()), data.size()) != 0)
        throw std::runtime_error("crypto_generichash_update failed");
}

template <size_t N>
Checksum<N> Checksummer<N>::checksum()
{
    always_assert(!finished, "Checksummer::checksum() called twice");
    finished = true;
    Checksum<N> out;
    if (crypto_generichash_final(&state, u(out.data()), out.size()) != 0)
        throw std::runtime_error("crypto_generichash_final failed");
    return out;
}

// The two sizes diffmonger uses (FileChecksum.hpp), each within libsodium's
// bounds on BLAKE2b's output.
static_assert(crypto_generichash_BYTES_MIN <= fileChecksumSize);
template class Checksummer<fileChecksumSize>;
template class Checksummer<32>;

Checksum<fileChecksumSize> fileChecksum(std::span<std::byte const> const record)
{
    Checksummer<fileChecksumSize> checksummer;
    checksummer.update(record);
    return checksummer.checksum();
}

std::vector<std::byte> withChecksum(std::span<std::byte const> const record)
{
    auto const checksum = fileChecksum(record);
    std::vector<std::byte> out(record.begin(), record.end());
    out.insert(out.end(), checksum.begin(), checksum.end());
    return out;
}

std::span<std::byte const> withoutChecksum(std::span<std::byte const> const file)
{
    if (file.size() < fileChecksumSize)
        throw std::runtime_error("it is too short to hold its checksum");
    auto const record = file.first(file.size() - fileChecksumSize);
    auto const stored = file.last(fileChecksumSize);
    auto const computed = fileChecksum(record);
    if (!std::ranges::equal(stored, computed))
        throw std::runtime_error("its checksum does not match its content");
    return record;
}

}
