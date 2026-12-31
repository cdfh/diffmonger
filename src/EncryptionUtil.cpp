#include "EncryptionUtil.hpp"
#include "assert.hpp"

#include <diffmonger/util/FdOwner.hpp>
#include <diffmonger/util/PidOwner.hpp>
#include <diffmonger/util/PasswordBuffer.hpp>
#include <diffmonger/util/ioutil.hpp>
#include <diffmonger/util/finally.hpp>
#include <diffmonger/util/Serialisation.hpp>

#include <err.h>

#include <sodium.h>
#include <vector>
#include <cstring>
#include <stdexcept>
#include <span>
#include <array>

namespace diffmonger {

// Note: data is sent to the driver via a pipe. While there is a benefit
// in increasing chunk size to reduce the number of syscalls,
// be aware that pipes have a finite underlying buffer (65,536 bytes on Linux),
// and so increasing chunk size beyond this value is unlikely to produce
// meaningful gains in performance. Further, there may be a benefit to
// staying below half the buffer size to reduce blocking and the corresponding
// context switching. It's interesting to investigate the dependence of
// rate on chunk size by using
//   dd bs=$bs if=/dev/zero of=/dev/null
// as a convenient tool.
// On an Intel Xeon E5-1630 running Linux 6.17.0-19, I found that the bottleneck
// shifts from syscalls to processing around between bs=4096 and bs=8192.
//
// The blob is a secretstream header, then chunks with no framing (cryptographic-design.md
// §2): every chunk but the last holds exactly plaintextChunkSize bytes of
// plaintext, and only the last, which is shorter (possibly empty), carries
// the final tag. libsodium guarantees that a chunk's ciphertext is its
// plaintext's length plus ABYTES (its documentation of push and pull), so a
// chunk's boundaries follow from its position, and the reader knows the last
// chunk as the short read at the end of the file.
static constexpr size_t plaintextChunkSize = 8192;
static constexpr size_t ciphertextChunkSize =
    plaintextChunkSize + crypto_secretstream_xchacha20poly1305_ABYTES;

// The blob format (cryptographic-design.md §2) states these sizes. libsodium fixes them
// as part of the construction, so they cannot change without breaking every
// stream ever written with it; if a libsodium were built where they differed,
// the build fails here instead of writing blobs in another format.
static_assert(crypto_secretstream_xchacha20poly1305_HEADERBYTES == 24);
static_assert(crypto_secretstream_xchacha20poly1305_ABYTES == 17);

static_assert(std::tuple_size_v<NodeEntry::BlobChecksum>
              == crypto_generichash_BYTES);

BlobWriter::BlobWriter(FdOwner fd)
    : fd(std::move(fd))
{}

void BlobWriter::write(std::span<std::byte const> const data)
{
    // Hashed before it is written: a failed write throws, and the checksum is
    // then never asked for.
    checksummer.update(data);
    ioutil::write(fd, data);
}

NodeEntry::BlobChecksum BlobWriter::checksum()
{
    return checksummer.checksum();
}

void encryptToBlob(keys::SessionKey const &session, FdOwner fromfd, BlobWriter &out)
{
    if (sodium_init() < 0)
        throw std::runtime_error("libsodium init failed");

    PasswordBuffer const &symKey = *session.key;
    always_assert(symKey.getSize() == crypto_secretstream_xchacha20poly1305_KEYBYTES,
                  "encryptToBlob: the session key is the stream's key");

    // Init secret stream
    crypto_secretstream_xchacha20poly1305_state state{};

    // Output encryption header to begin encryption.
    {
        std::array<unsigned char, crypto_secretstream_xchacha20poly1305_HEADERBYTES> header{};
        if (crypto_secretstream_xchacha20poly1305_init_push(
                &state, header.data(), symKey.getUPointer()) != 0)
           throw std::runtime_error("Failed to init secret stream");
        out.write(std::as_bytes(std::span(header)));
    }

    std::vector<std::byte> buffer_in(plaintextChunkSize);
    std::vector<uint8_t> buffer_out(ciphertextChunkSize);

    // readBytes() fills the buffer unless the input ends, so a short chunk
    // is the last, and takes the final tag. Input whose length is a multiple
    // of the chunk size ends with an empty final chunk.
    for (unsigned char tag = 0; tag != crypto_secretstream_xchacha20poly1305_TAG_FINAL; )
    {
        size_t const nread = ioutil::readBytes(fromfd, buffer_in);
        if (nread != buffer_in.size())
            tag = crypto_secretstream_xchacha20poly1305_TAG_FINAL;

        crypto_secretstream_xchacha20poly1305_push(
            &state, buffer_out.data(), nullptr,
            reinterpret_cast<unsigned char const *>(buffer_in.data()), nread,
            nullptr, 0, tag);

        out.write(std::as_bytes(std::span(
            buffer_out.data(), nread + crypto_secretstream_xchacha20poly1305_ABYTES)));
    }
}

void decryptFromFd(keys::RepositorySecret const &secret,
                   NodeEntry::SealedSessionKey const &sealedSessionKey,
                   FdOwner fromfd, FdOwner tofd)
{
    if (sodium_init() < 0)
        throw std::runtime_error("libsodium init failed");

    auto const symKeyPtr = secret.openSealed(sealedSessionKey);
    if (!symKeyPtr)
        throw std::runtime_error(
            "The node's session key does not open with the repository secret");
    PasswordBuffer const &symKey = *symKeyPtr;
    always_assert(symKey.getSize() == crypto_secretstream_xchacha20poly1305_KEYBYTES,
                  "decryptFromFd: the session key is the stream's key");

    crypto_secretstream_xchacha20poly1305_state state{};

    {
        std::array<unsigned char, crypto_secretstream_xchacha20poly1305_HEADERBYTES> header{};

        ioutil::readBytesExact(fromfd, std::as_writable_bytes(std::span(header)));

        if (crypto_secretstream_xchacha20poly1305_init_pull(
                &state, header.data(), symKey.getUPointer()) != 0)
            throw std::runtime_error("Failed to init secret stream");
    }

    std::vector<uint8_t> buffer_in(ciphertextChunkSize);
    std::vector<uint8_t> buffer_out(plaintextChunkSize);

    // A full chunk must carry no tag, and the short one at the end of the
    // file the final tag (cryptographic-design.md §2). A blob cut at a chunk boundary
    // ends with a read of nothing, which does not decrypt; one cut within a
    // chunk, or extended, fails authentication. So does the first chunk
    // under a wrong key, which is what a key sealed to other keys than the
    // repository's opens as (keys::RepositorySecret::openSealed()).
    for (bool first = true, last = false; !last; first = false)
    {
        size_t const nread =
            ioutil::readBytes(fromfd, std::as_writable_bytes(std::span(buffer_in)));
        last = nread != buffer_in.size();

        unsigned char tag = 0;
        if (crypto_secretstream_xchacha20poly1305_pull(
                &state, buffer_out.data(), nullptr, &tag,
                buffer_in.data(), nread,
                nullptr, 0) != 0)
            throw std::runtime_error(
                first ? "Failed to decrypt data: the blob is corrupt or incomplete, or the node's "
                        "session key was sealed to other keys than the repository's (a blob "
                        "that verify accepts is as it was written)"
                      : "Failed to decrypt data: the blob is corrupt or incomplete");

        if (tag != (last ? crypto_secretstream_xchacha20poly1305_TAG_FINAL : 0))
            throw std::runtime_error("Invalid data (tag) while decrypting");

        ioutil::write(tofd, std::as_bytes(std::span(
            buffer_out.data(), nread - crypto_secretstream_xchacha20poly1305_ABYTES)));
    }
}

}
