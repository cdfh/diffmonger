#ifndef DIFFMONGER_CHECKSUMMER_HPP
#define DIFFMONGER_CHECKSUMMER_HPP

#include "FileChecksum.hpp"

#include <sodium.h>

#include <span>

namespace diffmonger {

/**
 * A checksum, of N bytes, of bytes given in any number of pieces
 * (FileChecksum.hpp). Apart from it, since it holds libsodium's state, and
 * only the core is built with libsodium's headers.
 */
template <size_t N>
class Checksummer
{
public:
    Checksummer();

    void update(std::span<std::byte const> data);

    /** The checksum of everything given. Once only, after the last update. */
    Checksum<N> checksum();

private:
    crypto_generichash_state state;
    bool finished = false;
};

}

#endif
