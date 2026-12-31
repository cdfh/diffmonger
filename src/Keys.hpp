#ifndef DIFFMONGER_KEYS_HPP
#define DIFFMONGER_KEYS_HPP

/*
 * The cryptography of keys (cryptographic-design.md §2), as pure code: no
 * file, no terminal, no repository. The records it reads and makes are in
 * Formats.hpp; the commands that use it (§3–§5) bring the I/O.
 *
 * Secret material (the repository secret, what is derived from it, the
 * passphrase as given to Argon2id) is held only in PasswordBuffers: locked
 * in memory, kept out of core dumps, zeroed when freed.
 */

#include "Formats.hpp"

#include <diffmonger/util/PasswordBuffer.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace diffmonger::keys {

/**
 * A passphrase (cryptographic-design.md §2): the typed part and the
 * additional part, empty unless one is given. Argon2id is given each as
 * `bytes`, the typed part first, so that no split of one string into two
 * gives the same input.
 */
struct Passphrase
{
    std::span<char const> typed;
    std::span<char const> additional;
};

/**
 * A passphrase for one sheet, holding what was asked for that sheet alone
 * (an additional-passphrase-cmd's answer to its challenge), so that the
 * spans stay valid as long as this lives. Parts read once per command are
 * held by whoever read them.
 */
struct SheetPassphrase
{
    Passphrase passphrase;
    std::unique_ptr<PasswordBuffer> held;
};

/** Argon2id's limits for a new sheet: passes, and the memory byte. */
struct Limits
{
    uint8_t opslimit;
    uint8_t memory;
};

/** libsodium's SENSITIVE limits: 4 passes, 1 GiB. */
constexpr Limits defaultLimits{4, *memory_byte::encode(uint64_t{1} << 20)};

/**
 * The repository secret: 32 random bytes, never used directly. Three keys
 * are derived from it with crypto_kdf_derive_from_key under the context
 * `dmkeys01`: the sealing key pair (subkey 1), the signing key pair (2) and
 * the retirement key (3).
 */
class RepositorySecret
{
public:
    static constexpr size_t size = 32;

    /** A new secret, from libsodium's random generator. */
    static RepositorySecret generate();

    /**
     * The sealing public key and the signing public key derived from the
     * secret: what keys/public holds.
     */
    PublicKeys publicKeys() const;

    /**
     * The retirement token of sheet's slot: a MAC of the sheet's hash under
     * the retirement key (BLAKE2b, 16 bytes, keyed). sheet need not hold
     * this secret, nor be opened: it is only hashed.
     */
    RetirementToken retirementToken(Sheet const &sheet) const;

    /**
     * A slot for sheet, which must hold this secret: its envelope, with the
     * commitment to its retirement token, signed with the signing key.
     * Refuses a name that is not valid, and a comment that is not printable
     * ASCII (validNewSlotComment(), Formats.hpp).
     */
    KeySlot makeSlot(Sheet const &sheet, std::string name, std::string comment,
                     uint32_t date) const;

    /**
     * Opens a session key sealed by sealSessionKey(), as a node's id holds
     * it: the 32-byte key that X-Wing's decapsulation gives
     * (crypto_kem_xwing_dec). Decapsulation does not say whether sealed was
     * made for this secret's key pair: for one sealed to other keys, or
     * altered, this returns another key, which decrypts nothing
     * (cryptographic-design.md §2). It returns nothing only for a sealed key
     * that no sealing makes (an X25519 part of small order).
     */
    std::unique_ptr<PasswordBuffer> openSealed(NodeEntry::SealedSessionKey const &sealed) const;

    /**
     * The backend's version text that a node's id holds encrypted
     * (sealSessionKey()), under the session key that sealed opens as; or
     * nothing if it does not decrypt: it was altered, or sealed was, or
     * sealed was made for other keys than this secret's.
     */
    std::optional<std::string>
    openBackendVersion(NodeEntry::SealedSessionKey const &sealed,
                       std::span<std::byte const> encrypted) const;

    std::span<unsigned char const, size> bytes() const;

    RepositorySecret(RepositorySecret &&) = default;
    RepositorySecret &operator=(RepositorySecret &&) = default;

private:
    explicit RepositorySecret(std::unique_ptr<PasswordBuffer> secret);
    friend std::optional<RepositorySecret> openSheet(Sheet const &, Passphrase);

    std::unique_ptr<PasswordBuffer> secret;
};

/**
 * A node's session key, which keys the stream of its blob, and what its id
 * holds of it: the key sealed, and the backend's version text encrypted.
 */
struct SessionKey
{
    std::unique_ptr<PasswordBuffer> key;
    NodeEntry::SealedSessionKey sealed;
    std::vector<std::byte> backendVersion;
};

/**
 * A new session key, sealed to publicKeys' sealing key
 * (cryptographic-design.md §2): one X-Wing encapsulation
 * (crypto_kem_xwing_enc), whose shared secret is the key and whose
 * ciphertext is the sealed key. It needs no secret. Throws if the sealing
 * public key is one that no key pair has.
 *
 * With it, backendVersion (at most NodeEntry::maxBackendVersionSize bytes)
 * encrypted in one piece, crypto_aead_xchacha20poly1305_ietf, under a key
 * of its own: the one that crypto_kdf_derive_from_key derives from the
 * session key under subkey 1 and the context `dmnode01`. So blob's stream
 * is as it would be without the text, neither ciphertext opens as the
 * other, and the text is read without reading blob. The nonce is zero, and
 * safe because the derived key encrypts once: this function, which alone
 * encrypts a version text, draws the session key itself and takes none as
 * input.
 */
SessionKey sealSessionKey(PublicKeys const &publicKeys, std::string_view backendVersion);

/**
 * Protects secret by passphrase: a new sheet, under a salt this function
 * draws itself, so that no salt, and so no derived key, is ever used twice
 * (the nonce is zero). passphraseFor is given the sheet with its limits and
 * salt, so that it can put the sheet's challenge to an
 * additional-passphrase-cmd, and returns the passphrase. Refuses a
 * passphrase whose two parts are both empty, and limits a sheet cannot
 * hold.
 */
Sheet wrapSecret(RepositorySecret const &secret, Limits limits,
                 std::function<SheetPassphrase(Sheet const &salted)> const &passphraseFor);

/**
 * The secret in sheet, or nothing if passphrase does not open it (a wrong
 * passphrase, or a sheet altered). Throws only if Argon2id itself fails (out
 * of memory). A sheet of another repository opens: compare publicKeys()
 * with keys/public wherever a repository is at hand.
 */
std::optional<RepositorySecret> openSheet(Sheet const &sheet, Passphrase passphrase);

/** The sheet's BLAKE2b hash, 32 bytes, of its 67 bytes. */
std::array<std::byte, 32> sheetHash(Sheet const &sheet);

/** The first 45 bits of sheetHash() (Formats.hpp). */
Fingerprint fingerprint(Sheet const &sheet);

/**
 * The sheet's challenge, put to an additional-passphrase-cmd: BLAKE2b, 32
 * bytes, of the tag `diffmonger-challenge-v1` followed by the salt.
 */
std::array<std::byte, 32> challenge(Sheet const &sheet);

/** A retirement token's commitment: BLAKE2b, 16 bytes, of the token. */
std::array<std::byte, 16> commitment(RetirementToken const &token);

/**
 * Whether slot is valid under publicKeys, as the file named by named
 * (cryptographic-design.md §2): named is its sheet's fingerprint, and its
 * signature verifies under the signing key. (That it parses is its
 * decoding's.)
 */
bool validSlot(KeySlot const &slot, Fingerprint const &named, PublicKeys const &publicKeys);

/** Whether key's slot is valid under its public keys (init's check). */
bool validRepositoryKey(RepositoryKey const &key);

/** Whether token retires slot: it hashes to the slot's commitment. */
bool retires(RetirementToken const &token, KeySlot const &slot);

/**
 * The memory byte for `memlimit=`: a number of bytes, optionally followed
 * by K, M, G or T (powers of 1024). A value the byte cannot represent is
 * refused, never rounded, the message giving the nearest values below and
 * above it.
 */
uint8_t parseMemlimit(std::string_view value);

/**
 * A number of bytes as parseMemlimit() reads it, in the largest unit
 * that divides it (1536M, 3840G).
 */
std::string formatMemlimit(uint64_t bytes);

}

#endif
