#include "Keys.hpp"

#include <diffmonger/util/Serialisation.hpp>

#include <sodium/core.h>
#include <sodium/crypto_aead_xchacha20poly1305.h>
#include <sodium/crypto_generichash.h>
#include <sodium/crypto_kdf.h>
#include <sodium/crypto_kem_xwing.h>
#include <sodium/crypto_pwhash.h>
#include <sodium/crypto_secretstream_xchacha20poly1305.h>
#include <sodium/crypto_sign.h>
#include <sodium/randombytes.h>

#include <algorithm>
#include <charconv>
#include <cerrno>
#include <limits>
#include <stdexcept>
#include <utility>
#include <vector>

namespace diffmonger::keys {

namespace {

static_assert(RepositorySecret::size == crypto_kdf_KEYBYTES);
static_assert(crypto_kem_xwing_SEEDBYTES == 32 && crypto_sign_SEEDBYTES == 32);
static_assert(crypto_kem_xwing_PUBLICKEYBYTES == std::tuple_size_v<decltype(PublicKeys::seal)>);
static_assert(crypto_sign_PUBLICKEYBYTES == std::tuple_size_v<decltype(PublicKeys::sign)>);
static_assert(crypto_sign_BYTES == 64);
static_assert(crypto_kem_xwing_CIPHERTEXTBYTES == std::tuple_size_v<NodeEntry::SealedSessionKey>);
// The session key is the encapsulation's shared secret, and keys the stream
// of blob as it is (EncryptionUtil.cpp).
static_assert(crypto_kem_xwing_SHAREDSECRETBYTES == crypto_secretstream_xchacha20poly1305_KEYBYTES);
static_assert(crypto_aead_xchacha20poly1305_ietf_KEYBYTES == 32);
static_assert(RepositorySecret::size + crypto_aead_xchacha20poly1305_ietf_ABYTES
              == std::tuple_size_v<decltype(Sheet::encryptedSecret)>);
static_assert(std::tuple_size_v<decltype(Sheet::salt)> == crypto_pwhash_SALTBYTES);
static_assert(memory_byte::min_kib*1024 == crypto_pwhash_argon2id_MEMLIMIT_MIN);
static_assert(memory_byte::max_kib*1024 <= crypto_pwhash_argon2id_MEMLIMIT_MAX);
static_assert(crypto_pwhash_argon2id_OPSLIMIT_MIN <= 1);
static_assert(defaultLimits.opslimit == crypto_pwhash_argon2id_OPSLIMIT_SENSITIVE);
static_assert(memory_byte::kib(defaultLimits.memory)*1024
              == crypto_pwhash_argon2id_MEMLIMIT_SENSITIVE);

constexpr char kdfContext[crypto_kdf_CONTEXTBYTES + 1] = "dmkeys01";
enum Subkey : uint64_t { sealSubkey = 1, signSubkey = 2, retirementSubkey = 3 };

// What is derived from a node's session key (sealSessionKey()).
constexpr char sessionKdfContext[crypto_kdf_CONTEXTBYTES + 1] = "dmnode01";
constexpr uint64_t backendVersionSubkey = 1;
static_assert(crypto_kem_xwing_SHAREDSECRETBYTES == crypto_kdf_KEYBYTES);
static_assert(crypto_aead_xchacha20poly1305_ietf_ABYTES == NodeEntry::backendVersionTagSize);

constexpr std::string_view slotSignatureTag = "diffmonger-slot-signature-v1";
constexpr std::string_view challengeTag = "diffmonger-challenge-v1";
static_assert(slotSignatureTag.size() == 28 && challengeTag.size() == 23);

void initSodium()
{
    if (sodium_init() < 0)
        throw std::runtime_error("Could not initialise libsodium");
}

std::unique_ptr<PasswordBuffer> locked(size_t const size)
{
    return std::make_unique<PasswordBuffer>(size);
}

unsigned char const *u(std::byte const *p) { return reinterpret_cast<unsigned char const *>(p); }
unsigned char *u(std::byte *p) { return reinterpret_cast<unsigned char *>(p); }

std::vector<std::byte> bytesOf(std::string_view const s)
{
    auto const b = std::as_bytes(std::span(s));
    return {b.begin(), b.end()};
}

template <size_t N>
std::array<std::byte, N> blake2b(std::span<std::byte const> const message,
                                 std::span<unsigned char const> const key = {})
{
    initSodium();
    std::array<std::byte, N> out;
    if (crypto_generichash(u(out.data()), N, u(message.data()), message.size(),
                           key.data(), key.size()) != 0)
        throw std::logic_error("crypto_generichash failed");
    return out;
}

/**
 * The 32-byte key Argon2id derives from passphrase, salt and limits. The
 * passphrase is encoded, in locked memory, as two `bytes`.
 */
std::unique_ptr<PasswordBuffer> deriveSheetKey(Passphrase const passphrase,
                                               std::array<std::byte, 16> const &salt,
                                               uint8_t const opslimit, uint8_t const memory)
{
    initSodium();

    for (auto const part: {passphrase.typed, passphrase.additional})
        if (part.size() > std::numeric_limits<uint32_t>::max())
            throw std::runtime_error("Passphrase too long");

    auto input = locked(8 + passphrase.typed.size() + passphrase.additional.size());
    {
        char *p = input->getWritePointer();
        for (auto const part: {passphrase.typed, passphrase.additional})
        {
            auto const length = serialisation::to_bytes(static_cast<uint32_t>(part.size()));
            for (auto const b: length)
                *p++ = static_cast<char>(b);
            for (char const c: part)
                *p++ = c;
        }
    }

    auto key = locked(crypto_aead_xchacha20poly1305_ietf_KEYBYTES);
    if (crypto_pwhash(key->getWriteUPointer(), key->getSize(),
                      input->getPointer(), input->getSize(),
                      u(salt.data()),
                      opslimit, memory_byte::kib(memory)*1024,
                      crypto_pwhash_ALG_ARGON2ID13) != 0)
        throw std::runtime_error(
            "Argon2id failed (out of memory?) with " + std::to_string(opslimit)
            + " passes and " + formatMemlimit(memory_byte::kib(memory)*1024) + " of memory");
    return key;
}

/** The sheet's first three fields: the associated data of its encryption. */
std::array<unsigned char, 3> associatedData(Sheet const &sheet)
{
    return {Sheet::kind, sheet.opslimit, sheet.memory};
}

constexpr std::array<unsigned char, crypto_aead_xchacha20poly1305_ietf_NPUBBYTES> zeroNonce{};

/**
 * What a slot's signature is over: the tag, the sheet's hash, then the
 * envelope's bytes as stored.
 */
std::vector<std::byte> signedMessage(Sheet const &sheet, SlotEnvelope const &envelope)
{
    auto out = bytesOf(slotSignatureTag);
    auto const hash = sheetHash(sheet);
    out.insert(out.end(), hash.begin(), hash.end());
    auto const env = serialisation::encode(envelope);
    out.insert(out.end(), env.begin(), env.end());
    return out;
}

}

RepositorySecret::RepositorySecret(std::unique_ptr<PasswordBuffer> secret)
    : secret(std::move(secret))
{
    if (!this->secret || this->secret->getSize() != size)
        throw std::logic_error("RepositorySecret: not 32 bytes");
}

RepositorySecret RepositorySecret::generate()
{
    initSodium();
    auto secret = locked(size);
    randombytes_buf(secret->getWriteUPointer(), size);
    return RepositorySecret{std::move(secret)};
}

std::span<unsigned char const, RepositorySecret::size> RepositorySecret::bytes() const
{
    return std::span<unsigned char const, size>(secret->getUPointer(), size);
}

namespace {

std::unique_ptr<PasswordBuffer> derive(RepositorySecret const &secret, Subkey const subkey)
{
    initSodium();
    auto out = locked(32);
    if (crypto_kdf_derive_from_key(out->getWriteUPointer(), out->getSize(), subkey,
                                   kdfContext, secret.bytes().data()) != 0)
        throw std::logic_error("crypto_kdf_derive_from_key failed");
    return out;
}

struct SealKeyPair
{
    std::array<std::byte, crypto_kem_xwing_PUBLICKEYBYTES> publicKey;
    std::unique_ptr<PasswordBuffer> secretKey = locked(crypto_kem_xwing_SECRETKEYBYTES);
};

SealKeyPair sealKeyPair(RepositorySecret const &secret)
{
    SealKeyPair out;
    if (crypto_kem_xwing_seed_keypair(u(out.publicKey.data()), out.secretKey->getWriteUPointer(),
                                      derive(secret, sealSubkey)->getUPointer()) != 0)
        throw std::logic_error("crypto_kem_xwing_seed_keypair failed");
    return out;
}

struct SignKeyPair
{
    std::array<std::byte, crypto_sign_PUBLICKEYBYTES> publicKey;
    std::unique_ptr<PasswordBuffer> secretKey = locked(crypto_sign_SECRETKEYBYTES);
};

SignKeyPair signKeyPair(RepositorySecret const &secret)
{
    SignKeyPair out;
    if (crypto_sign_seed_keypair(u(out.publicKey.data()), out.secretKey->getWriteUPointer(),
                                 derive(secret, signSubkey)->getUPointer()) != 0)
        throw std::logic_error("crypto_sign_seed_keypair failed");
    return out;
}

}

PublicKeys RepositorySecret::publicKeys() const
{
    // Two statements, so that the sealing key pair (and its locked secret
    // key) is freed before the sign key pair is made: a temporary lives to
    // the end of its full-expression.
    auto const seal = sealKeyPair(*this).publicKey;
    return PublicKeys{seal, signKeyPair(*this).publicKey};
}

RetirementToken RepositorySecret::retirementToken(Sheet const &sheet) const
{
    auto const key = derive(*this, retirementSubkey);
    return blake2b<16>(sheetHash(sheet),
                       std::span<unsigned char const>(key->getUPointer(), key->getSize()));
}

KeySlot RepositorySecret::makeSlot(Sheet const &sheet, std::string name, std::string comment,
                                   uint32_t const date) const
{
    if (!validNewSlotComment(comment))
        throw std::runtime_error("Invalid key slot comment (at most 255 bytes of "
                                 "printable ASCII)");
    KeySlot slot{
        .sheet = sheet,
        .envelope = {std::move(name), std::move(comment), date,
                     commitment(retirementToken(sheet))},
        .signature = {}};

    auto const message = signedMessage(slot.sheet, slot.envelope);
    if (crypto_sign_detached(u(slot.signature.data()), nullptr,
                             u(message.data()), message.size(),
                             signKeyPair(*this).secretKey->getUPointer()) != 0)
        throw std::logic_error("crypto_sign_detached failed");
    return slot;
}

std::unique_ptr<PasswordBuffer>
RepositorySecret::openSealed(NodeEntry::SealedSessionKey const &sealed) const
{
    auto out = locked(crypto_kem_xwing_SHAREDSECRETBYTES);
    if (crypto_kem_xwing_dec(out->getWriteUPointer(), u(sealed.data()),
                             sealKeyPair(*this).secretKey->getUPointer()) != 0)
        return nullptr;
    return out;
}

namespace {

/** The key that encrypts a node's backend version text (sealSessionKey()). */
std::unique_ptr<PasswordBuffer> backendVersionKey(PasswordBuffer const &sessionKey)
{
    auto out = locked(crypto_aead_xchacha20poly1305_ietf_KEYBYTES);
    if (crypto_kdf_derive_from_key(out->getWriteUPointer(), out->getSize(),
                                   backendVersionSubkey, sessionKdfContext,
                                   sessionKey.getUPointer()) != 0)
        throw std::logic_error("crypto_kdf_derive_from_key failed");
    return out;
}

}

std::optional<std::string>
RepositorySecret::openBackendVersion(NodeEntry::SealedSessionKey const &sealed,
                                     std::span<std::byte const> const encrypted) const
{
    auto const sessionKey = openSealed(sealed);
    if (!sessionKey || encrypted.size() < crypto_aead_xchacha20poly1305_ietf_ABYTES)
        return std::nullopt;

    std::string text(encrypted.size() - crypto_aead_xchacha20poly1305_ietf_ABYTES, '\0');
    if (crypto_aead_xchacha20poly1305_ietf_decrypt(
            reinterpret_cast<unsigned char *>(text.data()), nullptr, nullptr,
            u(encrypted.data()), encrypted.size(), nullptr, 0,
            zeroNonce.data(), backendVersionKey(*sessionKey)->getUPointer()) != 0)
        return std::nullopt;
    return text;
}

SessionKey sealSessionKey(PublicKeys const &publicKeys, std::string_view const backendVersion)
{
    if (backendVersion.size() > NodeEntry::maxBackendVersionSize)
        throw std::logic_error("sealSessionKey(): the backend's version text is cut to "
                               "what an id holds before it is encrypted");

    initSodium();
    SessionKey out{locked(crypto_kem_xwing_SHAREDSECRETBYTES), {}, {}};
    // Fails only on a public key that crypto_kem_xwing_seed_keypair() never
    // makes: an ML-KEM part that is not canonical, or an X25519 part of
    // small order.
    if (crypto_kem_xwing_enc(u(out.sealed.data()), out.key->getWriteUPointer(),
                             u(publicKeys.seal.data())) != 0)
        throw std::runtime_error("The sealing public key is not an X-Wing public key: "
                                 "keys/public was not made by create-repository-key");

    // The one encryption under this key, drawn above: hence the zero nonce.
    out.backendVersion.resize(backendVersion.size() + crypto_aead_xchacha20poly1305_ietf_ABYTES);
    if (crypto_aead_xchacha20poly1305_ietf_encrypt(
            u(out.backendVersion.data()), nullptr,
            reinterpret_cast<unsigned char const *>(backendVersion.data()),
            backendVersion.size(), nullptr, 0, nullptr, zeroNonce.data(),
            backendVersionKey(*out.key)->getUPointer()) != 0)
        throw std::logic_error("crypto_aead_xchacha20poly1305_ietf_encrypt failed");
    return out;
}

Sheet wrapSecret(RepositorySecret const &secret, Limits const limits,
                 std::function<SheetPassphrase(Sheet const &salted)> const &passphraseFor)
{
    if (limits.opslimit == 0)
        throw std::runtime_error("The Argon2id operations limit must be at least 1");
    (void) memory_byte::kib(limits.memory);

    initSodium();
    Sheet sheet{limits.opslimit, limits.memory, {}, {}};
    randombytes_buf(sheet.salt.data(), sheet.salt.size());

    SheetPassphrase const forSheet = passphraseFor(sheet);
    Passphrase const passphrase = forSheet.passphrase;
    if (passphrase.typed.empty() && passphrase.additional.empty())
        throw std::runtime_error(
            "Refusing an empty passphrase: a key slot anyone can open protects nothing");

    auto const key = deriveSheetKey(passphrase, sheet.salt, sheet.opslimit, sheet.memory);
    auto const ad = associatedData(sheet);
    if (crypto_aead_xchacha20poly1305_ietf_encrypt(
            u(sheet.encryptedSecret.data()), nullptr,
            secret.bytes().data(), secret.bytes().size(),
            ad.data(), ad.size(), nullptr, zeroNonce.data(), key->getUPointer()) != 0)
        throw std::logic_error("crypto_aead_xchacha20poly1305_ietf_encrypt failed");
    return sheet;
}

std::optional<RepositorySecret> openSheet(Sheet const &sheet, Passphrase const passphrase)
{
    auto const key = deriveSheetKey(passphrase, sheet.salt, sheet.opslimit, sheet.memory);
    auto const ad = associatedData(sheet);
    auto secret = locked(RepositorySecret::size);
    if (crypto_aead_xchacha20poly1305_ietf_decrypt(
            secret->getWriteUPointer(), nullptr, nullptr,
            u(sheet.encryptedSecret.data()), sheet.encryptedSecret.size(),
            ad.data(), ad.size(), zeroNonce.data(), key->getUPointer()) != 0)
        return std::nullopt;
    return RepositorySecret{std::move(secret)};
}

std::array<std::byte, 32> sheetHash(Sheet const &sheet)
{
    return blake2b<32>(serialisation::encode(sheet));
}

Fingerprint fingerprint(Sheet const &sheet)
{
    auto const hash = sheetHash(sheet);
    Fingerprint out;
    std::copy_n(hash.begin(), out.bytes.size(), out.bytes.begin());
    out.bytes[5] &= std::byte{0xf8};
    return out;
}

std::array<std::byte, 32> challenge(Sheet const &sheet)
{
    auto message = bytesOf(challengeTag);
    message.insert(message.end(), sheet.salt.begin(), sheet.salt.end());
    return blake2b<32>(message);
}

std::array<std::byte, 16> commitment(RetirementToken const &token)
{
    return blake2b<16>(token);
}

bool validSlot(KeySlot const &slot, Fingerprint const &named, PublicKeys const &publicKeys)
{
    if (fingerprint(slot.sheet) != named)
        return false;
    auto const message = signedMessage(slot.sheet, slot.envelope);
    return crypto_sign_verify_detached(u(slot.signature.data()),
                                       u(message.data()), message.size(),
                                       u(publicKeys.sign.data())) == 0;
}

bool validRepositoryKey(RepositoryKey const &key)
{
    return validSlot(key.slot, fingerprint(key.slot.sheet), key.publicKeys);
}

bool retires(RetirementToken const &token, KeySlot const &slot)
{
    return commitment(token) == slot.envelope.commitment;
}

std::string formatMemlimit(uint64_t const bytes)
{
    static constexpr std::string_view suffixes = "KMGT";
    std::string suffix;
    uint64_t value = bytes;
    for (char const c: suffixes)
    {
        if (value == 0 || value%1024 != 0)
            break;
        value /= 1024;
        suffix = c;
    }
    return std::to_string(value) + suffix;
}

uint8_t parseMemlimit(std::string_view const text)
{
    auto const invalid =
        [&] { return std::runtime_error("memlimit=" + std::string(text) + ": not a number of "
                                        "bytes, optionally followed by K, M, G or T"); };

    std::string_view digits = text;
    unsigned shift = 0;
    if (!digits.empty())
        if (auto const i = std::string_view("KMGT").find(digits.back()); i != std::string_view::npos)
        {
            shift = 10*static_cast<unsigned>(i + 1);
            digits.remove_suffix(1);
        }
    if (digits.empty())
        throw invalid();

    // A value too large for 64 bits saturates: above every value the byte
    // can hold, it is refused as one, and the nearest is the largest below.
    constexpr uint64_t max = std::numeric_limits<uint64_t>::max();
    uint64_t value = 0;
    auto const [end, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), value);
    if (end != digits.data() + digits.size()
        || (ec != std::errc{} && ec != std::errc::result_out_of_range))
        throw invalid();
    value = (ec == std::errc::result_out_of_range || value > (max >> shift)) ? max
            : value << shift;

    if (value%1024 == 0)
        if (auto const byte = memory_byte::encode(value/1024))
            return *byte;

    // The nearest values the byte can hold, below and above.
    std::optional<uint64_t> below, above;
    for (unsigned b = 0; b != 256; ++b)
    {
        if (!memory_byte::valid(static_cast<uint8_t>(b)))
            continue;
        uint64_t const v = memory_byte::kib(static_cast<uint8_t>(b))*1024;
        if (v < value && (!below || v > *below))
            below = v;
        if (v > value && (!above || v < *above))
            above = v;
    }

    std::string message = "memlimit=" + std::string(text)
        + " cannot be represented in a key slot and is not rounded. Nearest:";
    if (below)
        message += " " + formatMemlimit(*below) + " below";
    if (below && above)
        message += ",";
    if (above)
        message += " " + formatMemlimit(*above) + " above";
    throw std::runtime_error(message);
}

}
