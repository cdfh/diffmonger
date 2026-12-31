#ifndef DIFFMONGER_ENCRYPTIONUTIL_HPP
#define DIFFMONGER_ENCRYPTIONUTIL_HPP

#include "Formats.hpp"
#include "Keys.hpp"
#include "Checksummer.hpp"

#include <diffmonger/util/PidOwner.hpp>
#include <diffmonger/util/PasswordBuffer.hpp>
#include <diffmonger/util/FdOwner.hpp>

#include <sodium.h>

#include <span>
#include <memory>


namespace diffmonger {

/**
 * Where a node's blob is written: every byte goes to fd and is hashed on the
 * way (design.md §3.2, §8.1), so the checksum is of exactly the bytes
 * stored, and costs no second read.
 */
class BlobWriter
{
public:
    explicit BlobWriter(FdOwner fd);

    void write(std::span<std::byte const> data);

    /** The checksum of everything written. Once only, after the last write. */
    NodeEntry::BlobChecksum checksum();

private:
    FdOwner fd;
    Checksummer<std::tuple_size_v<NodeEntry::BlobChecksum>> checksummer;
};

/**
 * Encrypts everything read from fromfd into out, under session's key, made
 * for the node (keys::sealSessionKey(); cryptographic-design.md §2). The
 * stream's header is random, so a key would encrypt two streams safely; a
 * node has one.
 */
void encryptToBlob(keys::SessionKey const &session, FdOwner fromfd, BlobWriter &out);

/**
 * Decrypts a blob read from fromfd into tofd, its session key opened with
 * secret. Throws if the blob does not decrypt. A key sealed to other keys
 * than secret's opens as another key (keys::RepositorySecret::openSealed()),
 * so such a node is found as a blob whose first chunk does not decrypt,
 * before anything is written to tofd.
 */
void decryptFromFd(keys::RepositorySecret const &secret,
                   NodeEntry::SealedSessionKey const &sealedSessionKey,
                   FdOwner fromfd, FdOwner tofd);

}

#endif
