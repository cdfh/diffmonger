#ifndef DIFFMONGER_FILECHECKSUM_HPP
#define DIFFMONGER_FILECHECKSUM_HPP

#include <array>
#include <cstddef>
#include <span>
#include <vector>

/*
 * The one checksum diffmonger computes: BLAKE2b (libsodium's
 * crypto_generichash), with a 32-byte output for a blob (design.md §3.2)
 * and a 16-byte output for the record every other file holds
 * ({concept:file-checksum}, design.md §3). It guards against accidental
 * damage only: whoever can write a file can compute it.
 */
namespace diffmonger {

template <size_t N>
using Checksum = std::array<std::byte, N>;

/** The size of a file's checksum, which follows its record. */
inline constexpr size_t fileChecksumSize = 16;

/** The checksum that ends the file holding record. */
Checksum<fileChecksumSize> fileChecksum(std::span<std::byte const> record);

/**
 * A file's bytes ({concept:file-checksum}, design.md §3): the record, then
 * its checksum. Every file diffmonger writes but diffmonger-version and blob
 * is written as this.
 */
std::vector<std::byte> withChecksum(std::span<std::byte const> record);

/**
 * The record a file holds: the file's bytes less the checksum that ends
 * them, which is checked. Throws std::runtime_error if the bytes are too
 * few to hold a checksum, or the checksum does not match: the file is then
 * malformed, as one whose record does not decode is (design.md §3). A view
 * of file.
 */
std::span<std::byte const> withoutChecksum(std::span<std::byte const> file);

}

#endif
