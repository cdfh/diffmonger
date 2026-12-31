// Checks the format of an encrypted blob (cryptographic-design.md §2) against its
// definition, and that decryption refuses a blob cut short or extended.
//
// For plaintexts of several lengths around the chunk size (8192 bytes), the
// blob written by encryptToBlob() must be exactly the 24-byte header plus,
// per chunk, its plaintext and 17 bytes: every chunk but the last holds 8192
// bytes and the last fewer, possibly none, so a plaintext of P bytes makes
// P/8192 + 1 chunks and a blob of 24 + P + 17*(P/8192 + 1) bytes. The
// blob must decrypt to the plaintext. A blob cut at a chunk boundary, cut
// within a chunk, cut to its header, or extended by a byte, must be refused
// with std::runtime_error. So must a blob whose sealed key is opened with
// another repository's secret, with nothing written: the key opens as
// another key, and the first chunk does not decrypt.
//
// Shown to fail against a format that prefixes each chunk with its length as
// a u32: every size check fails (a plaintext of 0 bytes makes a blob of 45
// bytes, not 41). The check that nothing is written under another
// repository's secret was shown to fail on a copy of this test that
// decrypts with the right secret there.
//
// Built by CMake as encryption-test.

#include "EncryptionUtil.hpp"

#include <diffmonger/util/FdOwner.hpp>
#include <diffmonger/util/PasswordBuffer.hpp>
#include <diffmonger/util/ioutil.hpp>

#include <sodium.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include <fcntl.h>

using namespace diffmonger;

namespace {

int failures = 0;

void check(bool const ok, std::string const &what)
{
    if (!ok)
    {
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
        ++failures;
    }
}

constexpr size_t headerSize = crypto_secretstream_xchacha20poly1305_HEADERBYTES;
constexpr size_t chunkSize = 8192;
constexpr size_t overhead = crypto_secretstream_xchacha20poly1305_ABYTES;

static_assert(headerSize == 24 && overhead == 17);

FdOwner openFile(std::filesystem::path const &path, int const flags)
{
    return FdOwner::from_syscall(open(path.c_str(), flags | O_CLOEXEC, 0600),
                                 "open", path.native());
}

std::vector<std::byte> randomBytes(size_t const n)
{
    std::vector<std::byte> out(n);
    if (n != 0)     // an empty vector's data() may be null, which randombytes_buf() must not get
        randombytes_buf(out.data(), out.size());
    return out;
}

// Decrypts the blob at path; true if and only if it threw std::runtime_error.
bool refused(keys::RepositorySecret const &key,
             NodeEntry::SealedSessionKey const &sessionKeys,
             std::filesystem::path const &blob, std::filesystem::path const &out)
{
    try
    {
        decryptFromFd(key, sessionKeys, openFile(blob, O_RDONLY),
                      openFile(out, O_WRONLY | O_CREAT | O_TRUNC));
        return false;
    } catch (std::runtime_error const &)
    {
        return true;
    }
}

}

int main()
{
    if (sodium_init() < 0)
        return 2;

    char dirTemplate[] = "/tmp/encryption-test.XXXXXX";
    if (!mkdtemp(dirTemplate))
        return 2;
    std::filesystem::path const dir = dirTemplate;

    auto const key = keys::RepositorySecret::generate();
    auto const publicKeys = key.publicKeys();
    auto const otherKey = keys::RepositorySecret::generate();

    auto const plainPath = dir/"plain";
    auto const blobPath = dir/"blob";
    auto const outPath = dir/"out";

    for (size_t const p : {size_t{0}, size_t{1}, chunkSize - 1, chunkSize, chunkSize + 1,
                           2*chunkSize, 2*chunkSize + 100, size_t{50000}})
    {
        auto const what = "plaintext of " + std::to_string(p) + " bytes: ";
        auto const plain = randomBytes(p);
        ioutil::writefile(plainPath, plain, 0600);

        BlobWriter writer(openFile(blobPath, O_WRONLY | O_CREAT | O_TRUNC));
        auto const session = keys::sealSessionKey(publicKeys, "");
        auto const &sessionKeys = session.sealed;
        encryptToBlob(session, openFile(plainPath, O_RDONLY), writer);
        (void)writer.checksum();

        auto const blob = ioutil::readfile(blobPath);
        size_t const expected = headerSize + p + overhead*(p/chunkSize + 1);
        check(blob.size() == expected,
              what + "blob of " + std::to_string(blob.size()) + " bytes, expected "
              + std::to_string(expected));

        check(!refused(key, sessionKeys, blobPath, outPath), what + "refused");
        check(ioutil::readfile(outPath) == plain, what + "decrypts to something else");
        // Another secret opens the sealed key as another key
        // (cryptographic-design.md §2): the blob's first chunk does not
        // decrypt, and nothing is written.
        check(refused(otherKey, sessionKeys, blobPath, outPath),
              what + "decrypted with another repository's secret");
        check(ioutil::readfile(outPath).empty(),
              what + "plaintext written under another repository's secret");

        // Damaged copies. Only the plaintext with three chunks is damaged at
        // every place; the others are cut and extended at the end.
        auto const damaged = [&](size_t const keep, bool const extend, char const *how)
        {
            std::vector<std::byte> copy(blob.begin(), blob.begin() + keep);
            if (extend)
                copy.push_back(std::byte{0});
            ioutil::writefile(dir/"damaged", copy, 0600);
            check(refused(key, sessionKeys, dir/"damaged", outPath),
                  what + "not refused, " + how);
        };
        damaged(blob.size() - 1, false, "cut by one byte");
        damaged(blob.size(), true, "extended by one byte");
        damaged(headerSize, false, "cut to its header");
        if (p == 2*chunkSize + 100)
        {
            damaged(headerSize + (chunkSize + overhead), false, "cut after a chunk");
            damaged(headerSize + 2*(chunkSize + overhead), false, "cut after two chunks");
            damaged(headerSize + 100, false, "cut within the first chunk");
        }
    }

    std::filesystem::remove_all(dir);

    if (failures)
    {
        std::fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    std::fprintf(stderr, "PASS\n");
    return 0;
}
