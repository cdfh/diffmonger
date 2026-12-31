// Checks the key formats and their cryptography (cryptographic-design.md
// §2; src/Keys.hpp and the key records of src/Formats.hpp), against the
// definitions there:
//
//   - the secret's derivations: the public keys are those of the sealing
//     and signing key pairs under subkeys 1 and 2 of context dmkeys01, and
//     work (a key sealed to the sealing key opens, as X-Wing's shared
//     secret; a signature verifies);
//   - the backend's version text of a node: encrypted as defined, under a
//     key derived from the session key; opens with the secret and the
//     node's sealed key and with nothing else;
//   - libsodium's X-Wing, against the three test vectors of its
//     specification (the known-answer test, below): what a build seals,
//     every other build must open;
//   - the sheet: 67 bytes, encrypted as defined; opens with its passphrase and with nothing else
//     (the other part, a split moved between the parts, any byte of the
//     sheet changed); a fresh salt each time; an empty passphrase, a kind
//     other than 1, no passes and a memory byte above the largest refused;
//   - the challenge and the 45-bit fingerprint as defined, the
//     fingerprint's text (Crockford's base32, either case accepted, nothing
//     mapped);
//   - the slot: valid under its keys and file name only; any byte changed
//     breaks it; names refused as §2 says; comments printable ASCII when
//     made, any byte but a control when read, shown escaped;
//   - the retirement token (a MAC of the sheet's full hash) and the
//     commitment; the tombstone; a keys/ entry
//     told by its first byte; the repository key;
//   - the memory byte (every byte, one encoding each, gaps at most an
//     eighth) and memlimit= (refused, never rounded, with the neighbours).
//
// Shown to fail, each on a copy of the library:
// with the passphrase's two parts concatenated without their lengths, both
// "split moved between the parts" checks fail; with the associated data
// left out (on both sides), only "sheet: as defined" fails, since a changed
// limit changes the derived key anyway; with the sheet's hash left out of
// the signed message, only "signed message: sheet hash" fails (both checks
// against the definition); with the slot's file name not compared, "slot
// under another name" fails; with the kind not checked, "sheet of kind 2"
// fails; with memory_byte::encode() refusing a mantissa of 15, "memory
// byte: one encoding" fails; with the
// token computed from the fingerprint, "token: MAC of the sheet's hash"
// fails; with the fingerprint's last 3 bits not cleared, "fingerprint:
// first 45 bits of the hash" fails; with bytes above 0x7e refused when a
// slot is read, the test aborts on the held comment; with backslashes not
// escaped, "comment escaped" fails.
//
// The known-answer test checks libsodium, not diffmonger's code: for each
// vector, the key pair from the seed, the deterministic encapsulation from
// the encapsulation seed, and the decapsulation of its ciphertext. The
// vectors are those of draft-connolly-cfrg-xwing-kem-11, Appendix C
// (spec/test-vectors.json of github.com/dconnolly/draft-connolly-cfrg-xwing-kem
// at commit 984c2f7; x-wing-vectors.py, beside this file, prints the table
// below from it). The public key (1216
// bytes) and the ciphertext (1120) are compared by their BLAKE2b-256, the
// shared secret itself. Shown to fail (libsodium
// 1.0.22): with one digit of vector 0's expected shared secret changed,
// "X-Wing vector 0: shared secret" and "X-Wing vector 0: decapsulation"
// fail; with one digit of vector 1's public-key hash changed, "X-Wing
// vector 1: public key" fails. Shown to fail on a copy of the
// library: with openSealed() decapsulating under subkey 2 in place of
// subkey 1, "a sealed key opens as its session key" fails.
//
// Uses 1 pass and 8 KiB so that it runs in a moment. Built by CMake as
// keys-test.

#include "Keys.hpp"

#include <diffmonger/util/Serialisation.hpp>

#include <sodium/crypto_aead_xchacha20poly1305.h>
#include <sodium/crypto_generichash.h>
#include <sodium/crypto_kdf.h>
#include <sodium/crypto_kem_xwing.h>
#include <sodium/crypto_pwhash.h>
#include <sodium/crypto_sign.h>
#include <sodium/utils.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace diffmonger;
using namespace diffmonger::keys;
using namespace diffmonger::serialisation;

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

template <typename F>
bool throws(F &&f)
{
    try { f(); } catch (std::runtime_error const &) { return true; }
    return false;
}

template <typename T>
bool refused(std::vector<std::byte> const &bytes)
{
    return throws([&] { (void) decodeExactly<T>(bytes); });
}

std::span<char const> sv(char const *s) { return {s, std::strlen(s)}; }

Limits const fast{1, 0};

Sheet wrap(RepositorySecret const &secret, Passphrase const pp, Limits const limits)
{
    return wrapSecret(secret, limits, [&] (Sheet const &) { return SheetPassphrase{pp, nullptr}; });
}

std::vector<std::byte> bytes_of(std::string_view const s)
{
    auto const b = std::as_bytes(std::span(s));
    return {b.begin(), b.end()};
}

template <size_t N>
std::array<std::byte, N> hash(std::vector<std::byte> const &m)
{
    std::array<std::byte, N> out;
    crypto_generichash(reinterpret_cast<unsigned char *>(out.data()), N,
                       reinterpret_cast<unsigned char const *>(m.data()), m.size(), nullptr, 0);
    return out;
}

template <size_t N>
std::array<unsigned char, N> unhex(char const *const hex)
{
    std::array<unsigned char, N> out;
    size_t got = 0;
    if (sodium_hex2bin(out.data(), N, hex, std::strlen(hex), nullptr, &got, nullptr) != 0
        || got != N)
        std::abort();
    return out;
}

// As x-wing-vectors.py prints them.
struct XWingVector
{
    char const *seed, *encapsulationSeed, *publicKeyHash, *ciphertextHash, *sharedSecret;
};

constexpr XWingVector xwingVectors[] = {
    { /* vector 0 */
      "7f9c2ba4e88f827d616045507605853ed73b8093f6efbc88eb1a6eacfa66ef26",   /* seed */
      "3cb1eea988004b93103cfb0aeefd2a686e01fa4a58e8a3639ca8a1e3f9ae57e2"
      "35b8cc873c23dc62b8d260169afa2f75ab916a58d974918835d25e6a435085b2",   /* eseed */
      "fcc7abfa947960e2b9e5ee0e0e230505bd844eab649c2e15380c31bd93181e0a",   /* BLAKE2b-256(pk) */
      "ab9d58937cb0acb17c5781ed601ac0b80cad838af4eb86d4f56f6582976543bd",   /* BLAKE2b-256(ct) */
      "d2df0522128f09dd8e2c92b1e905c793d8f57a54c3da25861f10bf4ca613e384",   /* ss */
    },
    { /* vector 1 */
      "badfd6dfaac359a5efbb7bcc4b59d538df9a04302e10c8bc1cbf1a0b3a5120ea",   /* seed */
      "17cda7cfad765f5623474d368ccca8af0007cd9f5e4c849f167a580b14aabdef"
      "aee7eef47cb0fca9767be1fda69419dfb927e9df07348b196691abaeb580b32d",   /* eseed */
      "8bdf25f4d6f5adf4c1d269413f8135af85ff9d83cbd3f73b648c98ad068a5223",   /* BLAKE2b-256(pk) */
      "138ed757af1226f1b8fe39ed1b7203d07c4df9e30f3e18484e131e328240ed48",   /* BLAKE2b-256(ct) */
      "f2e86241c64d60f6649fbc6c5b7d17180b780a3f34355e64a85749949c45f150",   /* ss */
    },
    { /* vector 2 */
      "ef58538b8d23f87732ea63b02b4fa0f4873360e2841928cd60dd4cee8cc0d4c9",   /* seed */
      "22a96188d032675c8ac850933c7aff1533b94c834adbb69c6115bad4692d8619"
      "f90b0cdf8a7b9c264029ac185b70b83f2801f2f4b3f70c593ea3aeeb613a7f1b",   /* eseed */
      "20fd0e81f7f6868feae9e80e9e4c3bcb0278c87d9b5cb5f24f43fe66af112dd3",   /* BLAKE2b-256(pk) */
      "5adc3816af660762983249ca4de012430e019a07e41d538e11908fd006a49352",   /* BLAKE2b-256(ct) */
      "953f7f4e8c5b5049bdc771d1dffada0dd961477d1a2ae0988baa7ea6898d893f",   /* ss */
    },
};

}

int main()
{
    // libsodium's X-Wing, against its specification's test vectors.
    for (size_t i = 0; i != std::size(xwingVectors); ++i)
    {
        XWingVector const &v = xwingVectors[i];
        std::string const name = "X-Wing vector " + std::to_string(i) + ": ";
        auto const hashIs = [] (std::span<unsigned char const> const data, char const *const hex)
        {
            std::array<unsigned char, 32> h;
            crypto_generichash(h.data(), h.size(), data.data(), data.size(), nullptr, 0);
            return h == unhex<32>(hex);
        };
        auto const expected = unhex<crypto_kem_xwing_SHAREDSECRETBYTES>(v.sharedSecret);

        std::array<unsigned char, crypto_kem_xwing_PUBLICKEYBYTES> pk;
        std::array<unsigned char, crypto_kem_xwing_SECRETKEYBYTES> sk;
        std::array<unsigned char, crypto_kem_xwing_CIPHERTEXTBYTES> ct;
        std::array<unsigned char, crypto_kem_xwing_SHAREDSECRETBYTES> ss, opened;
        check(crypto_kem_xwing_seed_keypair(
                  pk.data(), sk.data(), unhex<crypto_kem_xwing_SEEDBYTES>(v.seed).data()) == 0
              && hashIs(pk, v.publicKeyHash),
              name + "public key");
        bool const encapsulated =
            crypto_kem_xwing_enc_deterministic(
                ct.data(), ss.data(), pk.data(), unhex<64>(v.encapsulationSeed).data()) == 0;
        check(encapsulated && hashIs(ct, v.ciphertextHash), name + "ciphertext");
        check(encapsulated && ss == expected, name + "shared secret");
        check(crypto_kem_xwing_dec(opened.data(), ct.data(), sk.data()) == 0 && opened == expected,
              name + "decapsulation");
    }

    auto const secret = RepositorySecret::generate();
    auto const pub = secret.publicKeys();

    // Derivations, against the definition.
    {
        auto const seed = [&] (uint64_t const id)
        {
            std::array<unsigned char, 32> out;
            crypto_kdf_derive_from_key(out.data(), 32, id, "dmkeys01", secret.bytes().data());
            return out;
        };
        std::array<std::byte, crypto_kem_xwing_PUBLICKEYBYTES> sealPk;
        std::array<unsigned char, crypto_kem_xwing_SECRETKEYBYTES> sealSk;
        std::array<std::byte, 32> signPk;
        std::array<unsigned char, 64> signSk;
        crypto_kem_xwing_seed_keypair(reinterpret_cast<unsigned char *>(sealPk.data()),
                                      sealSk.data(), seed(1).data());
        crypto_sign_seed_keypair(reinterpret_cast<unsigned char *>(signPk.data()), signSk.data(),
                                 seed(2).data());
        check(pub.seal == sealPk, "sealing public key: subkey 1");
        check(pub.sign == signPk, "signing public key: subkey 2");
        check(pub == secret.publicKeys(), "public keys deterministic");
        check(pub != RepositorySecret::generate().publicKeys(), "another secret, other keys");

        // Sealing is X-Wing's encapsulation: by the definition, the session
        // key is what its decapsulation gives under subkey 1's key pair.
        auto const session = sealSessionKey(pub, "");
        std::array<unsigned char, crypto_kem_xwing_SHAREDSECRETBYTES> shared;
        bool const decapsulated =
            crypto_kem_xwing_dec(shared.data(),
                                 reinterpret_cast<unsigned char const *>(session.sealed.data()),
                                 sealSk.data()) == 0;
        check(decapsulated && session.key->getSize() == shared.size()
              && std::memcmp(session.key->getPointer(), shared.data(), shared.size()) == 0,
              "the session key is the encapsulation's shared secret");
        auto const opened = secret.openSealed(session.sealed);
        check(opened && opened->getSize() == shared.size()
              && std::memcmp(opened->getPointer(), shared.data(), shared.size()) == 0,
              "a sealed key opens as its session key");
        auto const again = sealSessionKey(pub, "");
        check(again.sealed != session.sealed
              && std::memcmp(again.key->getPointer(), shared.data(), shared.size()) != 0,
              "each sealing makes another key");
        // Decapsulation rejects implicitly: another secret gets another key,
        // not a refusal (cryptographic-design.md §2).
        auto const other = RepositorySecret::generate().openSealed(session.sealed);
        check(other && std::memcmp(other->getPointer(), shared.data(), shared.size()) != 0,
              "another secret opens it as another key");
        // The backend's version text (cryptographic-design.md §2): by the
        // definition, encrypted in one piece under subkey 1, context
        // dmnode01, of the session key, with a zero nonce and no associated
        // data; so not under the session key itself, which keys blob.
        for (std::string const &text: {std::string{}, std::string{"zfs-2.3.1-1\nzfs-kmod-2.3.1-1\n"},
                                       std::string(NodeEntry::maxBackendVersionSize, 'v')})
        {
            auto const what = "version text of " + std::to_string(text.size()) + " bytes: ";
            auto const s = sealSessionKey(pub, text);
            std::array<unsigned char, 32> versionKey;
            crypto_kdf_derive_from_key(versionKey.data(), versionKey.size(), 1, "dmnode01",
                                       s.key->getUPointer());
            std::vector<std::byte> expected(text.size() + 16);
            std::array<unsigned char, 24> const nonce{};
            crypto_aead_xchacha20poly1305_ietf_encrypt(
                reinterpret_cast<unsigned char *>(expected.data()), nullptr,
                reinterpret_cast<unsigned char const *>(text.data()), text.size(),
                nullptr, 0, nullptr, nonce.data(), versionKey.data());
            check(s.backendVersion == expected, what + "encrypted as defined");
            check(secret.openBackendVersion(s.sealed, s.backendVersion) == text, what + "opens");
            auto changed = s.backendVersion;
            changed.back() ^= std::byte{1};
            check(!secret.openBackendVersion(s.sealed, changed), what + "altered, refused");
            changed = s.backendVersion;
            changed.front() ^= std::byte{1};
            check(!secret.openBackendVersion(s.sealed, changed),
                  what + "its first byte altered, refused");
            check(!secret.openBackendVersion(sealSessionKey(pub, text).sealed, s.backendVersion),
                  what + "refused under another node's session key");
            check(!RepositorySecret::generate().openBackendVersion(s.sealed, s.backendVersion),
                  what + "refused under another secret");
            check(!secret.openBackendVersion(
                      s.sealed, std::span(s.backendVersion).first(s.backendVersion.size() - 1)),
                  what + "cut short, refused");
        }

        // A sealing public key that no key pair has is refused: here, an
        // X25519 part (the last 32 bytes) of small order.
        auto bad = pub;
        std::fill(bad.seal.end() - 32, bad.seal.end(), std::byte{0});
        check(throws([&] { (void) sealSessionKey(bad, ""); }),
              "a sealing public key of small order refused");

        check(decodeExactly<PublicKeys>(encode(pub)) == pub
              && encode(pub).size() == PublicKeys::encodedSize && PublicKeys::encodedSize == 1248,
              "keys/public: 1248 bytes");
    }

    // The sheet.
    Passphrase const pp{sv("typed"), sv("extra")};
    Sheet const sheet = wrap(secret, pp, fast);
    {
        auto const bytes = encode(sheet);
        check(bytes.size() == Sheet::encodedSize, "sheet: 67 bytes");
        check(bytes[0] == std::byte{1} && bytes[1] == std::byte{1} && bytes[2] == std::byte{0},
              "sheet: kind, passes, memory first");
        check(decodeExactly<Sheet>(bytes) == sheet, "sheet: round trip");

        auto const opened = openSheet(sheet, pp);
        check(opened && std::memcmp(opened->bytes().data(), secret.bytes().data(), 32) == 0,
              "sheet opens with its passphrase");
        // As defined: Argon2id over the two parts as `bytes`, the first three
        // bytes as associated data, a zero nonce.
        {
            std::string const input = std::string("\5\0\0\0typed\5\0\0\0extra", 18);
            std::array<unsigned char, 32> key;
            bool const derived =
                crypto_pwhash(key.data(), 32, input.data(), input.size(),
                              reinterpret_cast<unsigned char const *>(sheet.salt.data()),
                              1, 8192, crypto_pwhash_ALG_ARGON2ID13) == 0;
            std::array<unsigned char, 32> plain;
            std::array<unsigned char, 24> const nonce{};
            check(derived && crypto_aead_xchacha20poly1305_ietf_decrypt(
                      plain.data(), nullptr, nullptr,
                      reinterpret_cast<unsigned char const *>(sheet.encryptedSecret.data()), 48,
                      reinterpret_cast<unsigned char const *>(bytes.data()), 3,
                      nonce.data(), key.data()) == 0
                  && std::memcmp(plain.data(), secret.bytes().data(), 32) == 0,
                  "sheet: as defined");
        }
        check(!openSheet(sheet, {sv("typed"), sv("")}), "not without the additional part");
        check(!openSheet(sheet, {sv("typo"), sv("extra")}), "not with another typed part");
        check(!openSheet(sheet, {sv("typede"), sv("xtra")}), "split moved between the parts");
        check(!openSheet(wrap(secret, {sv("ab"), sv("")}, fast), {sv("a"), sv("b")}),
              "split moved between the parts, the other way");
        check(openSheet(wrap(secret, {sv(""), sv("card")}, fast), {sv(""), sv("card")})
              .has_value(), "an additional part alone");

        for (size_t i = 0; i != bytes.size(); ++i)
        {
            auto changed = bytes;
            changed[i] ^= std::byte{1};
            check(refused<Sheet>(changed) || !openSheet(decodeExactly<Sheet>(changed), pp),
                  "sheet byte " + std::to_string(i) + " changed");
        }

        check(wrap(secret, pp, fast).salt != sheet.salt, "a fresh salt each time");
        {
            std::optional<Sheet> given;
            Sheet const made = wrapSecret(secret, fast, [&] (Sheet const &salted)
                                          { given = salted; return SheetPassphrase{pp, nullptr}; });
            check(given && given->salt == made.salt && challenge(*given) == challenge(made)
                  && given->opslimit == 1 && given->memory == 0,
                  "the passphrase asked for with the sheet's salt and limits");
        }
        check(throws([&] { wrap(secret, {sv(""), sv("")}, fast); }),
              "empty passphrase refused");
        check(throws([&] { wrap(secret, pp, {0, 0}); }), "no passes refused");
        check(throws([&] { wrap(secret, pp, {1, 29}); }), "memory above the largest refused");

        auto other = bytes;
        other[0] = std::byte{2};
        check(refused<Sheet>(other), "sheet of kind 2");
        other = bytes;
        other[1] = std::byte{0};
        check(refused<Sheet>(other), "sheet with 0 passes");
        other = bytes;
        other[2] = std::byte{29};
        check(refused<Sheet>(other), "sheet with memory byte e = 29");
        other = bytes;
        other[2] = std::byte{0xfc};          // m = 7, e = 28: the largest
        check(!refused<Sheet>(other), "sheet with the largest memory");
    }

    // Challenge and fingerprint, against their definitions.
    {
        auto m = bytes_of("diffmonger-challenge-v1");
        m.insert(m.end(), sheet.salt.begin(), sheet.salt.end());
        check(challenge(sheet) == hash<32>(m), "challenge: tag then salt");

        auto const h = hash<32>(encode(sheet));
        check(sheetHash(sheet) == h, "sheet hash");
        auto const f0 = fingerprint(sheet);
        check(std::memcmp(f0.bytes.data(), h.data(), 5) == 0
              && f0.bytes[5] == (h[5] & std::byte{0xf8}) && f0.canonical(),
              "fingerprint: first 45 bits of the hash");

        Fingerprint const f{{std::byte{0x08}, std::byte{0x86}, std::byte{0x42},
                             std::byte{0x98}, std::byte{0xe8}, std::byte{0x48}}};
        check(f.text() == "123456789", "fingerprint text");
        check(Fingerprint{}.text() == "000000000", "fingerprint text: zero");
        Fingerprint ff;
        ff.bytes.fill(std::byte{0xff});
        ff.bytes[5] = std::byte{0xf8};
        check(ff.text() == "zzzzzzzzz", "fingerprint text: all ones");
        check(Fingerprint::parse("123456789") == f, "fingerprint parse");
        check(Fingerprint::parse("ZZZZZZZZZ") == ff && Fingerprint::parse("zZzZzZzZz") == ff,
              "fingerprint parse: either case");
        check(!Fingerprint{{std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0},
                            std::byte{0}, std::byte{1}}}.canonical(),
              "fingerprint with a low bit set");
        std::string const all = "0123456789abcdefghjkmnpqrstvwxyz";
        for (size_t i = 0; i != all.size(); ++i)
            for (size_t pos: {size_t{0}, size_t{8}})
            {
                std::string t(9, '0');
                t[pos] = all[i];
                check(Fingerprint::parse(t).text() == t && Fingerprint::parse(t).canonical(),
                      "fingerprint symbol " + t);
            }
        for (char const *bad: {"12345678", "1234567890", "12345678i", "12345678L", "o23456789",
                               "U23456789", "12345678-", "12345678 ", ""})
            check(throws([&] { Fingerprint::parse(bad); }),
                  std::string("fingerprint refused: \"") + bad + "\"");
    }

    // The slot.
    KeySlot const slot = secret.makeSlot(sheet, "laptop", "Alice's laptop \\ 2026", 20422);
    Fingerprint const fp = fingerprint(sheet);
    {
        auto const bytes = encode(slot);
        check(decodeExactly<KeySlot>(bytes) == slot, "slot: round trip");
        check(validSlot(slot, fp, pub), "slot valid");
        check(!validSlot(slot, Fingerprint{}, pub), "slot under another name");
        check(!validSlot(slot, fp, RepositorySecret::generate().publicKeys()),
              "slot under another repository's keys");
        for (size_t i = 0; i != bytes.size(); ++i)
        {
            auto changed = bytes;
            changed[i] ^= std::byte{1};
            check(refused<KeySlot>(changed)
                  || !validSlot(decodeExactly<KeySlot>(changed), fp, pub),
                  "slot byte " + std::to_string(i) + " changed");
        }

        auto m = bytes_of("diffmonger-slot-signature-v1");
        auto const h = sheetHash(sheet);
        m.insert(m.end(), h.begin(), h.end());
        auto const env = encode(slot.envelope);
        m.insert(m.end(), env.begin(), env.end());
        check(crypto_sign_verify_detached(
                  reinterpret_cast<unsigned char const *>(slot.signature.data()),
                  reinterpret_cast<unsigned char const *>(m.data()), m.size(),
                  reinterpret_cast<unsigned char const *>(pub.sign.data())) == 0,
              "signed message: sheet hash");
        check(env.size() == 1 + 6 + 1 + slot.envelope.comment.size() + 4 + 16
              && env[0] == std::byte{6}, "envelope: u8 lengths");

        check(secret.makeSlot(sheet, std::string(64, 'a'), std::string(255, 'x'), 0)
              .envelope.name.size() == 64, "64-byte name, 255-byte comment");
        for (std::string const &bad: std::vector<std::string>{
                 "", std::string(65, 'a'), "Laptop", "lap top", "lap/top", "été"})
            check(throws([&] { secret.makeSlot(sheet, bad, "", 0); }), "name refused: " + bad);
        // Made: printable ASCII only. Held: any byte but a control.
        for (std::string const &bad: {std::string(256, 'x'), std::string("tab\there"),
                                     std::string("nul\0", 4), std::string("del\x7f"),
                                     std::string("\xc3\xa9t\xc3\xa9"), std::string("\x80"),
                                     std::string("\xff")})
            check(throws([&] { secret.makeSlot(sheet, "n", bad, 0); }),
                  "comment refused when made, " + std::to_string(bad.size()) + " bytes");
        {
            auto held = slot;
            held.envelope.comment = "\xc3\xa9t\xc3\xa9 \xff\x80";
            check(decodeExactly<KeySlot>(encode(held)) == held,
                  "comment with bytes above 0x7f held");
            // (A length above 255 cannot be written: the length is a u8.)
            for (std::string const &bad: {std::string("a\nb"),
                                         std::string("\0", 1), std::string("\x7f"),
                                         std::string("\x1b[2J")})
            {
                // Encoded with a placeholder of the same length, then the
                // bytes put in place, since encoding refuses them too.
                held.envelope.comment = std::string(bad.size(), 'x');
                auto enc = encode(held);
                auto const at = Sheet::encodedSize + 1 + held.envelope.name.size() + 1;
                auto const b = std::as_bytes(std::span(bad));
                std::copy(b.begin(), b.end(), enc.begin() + static_cast<std::ptrdiff_t>(at));
                check(refused<KeySlot>(enc),
                      "comment refused when read, " + std::to_string(bad.size()) + " bytes");
            }
        }
        check(escapedForDisplay("a\\b \xc3\xa9\x7f~") == "a\\\\b \\xc3\\xa9\\x7f~",
              "comment escaped");

        auto bad = bytes;
        bad[Sheet::encodedSize] = std::byte{0};            // name length 0
        check(refused<KeySlot>(bad), "slot with an empty name");
    }

    // Retirement.
    {
        auto const token = secret.retirementToken(sheet);
        {
            std::array<unsigned char, 32> key;
            crypto_kdf_derive_from_key(key.data(), 32, 3, "dmkeys01", secret.bytes().data());
            auto const h = sheetHash(sheet);
            std::array<std::byte, 16> mac;
            crypto_generichash(reinterpret_cast<unsigned char *>(mac.data()), 16,
                               reinterpret_cast<unsigned char const *>(h.data()), 32,
                               key.data(), 32);
            check(token == mac, "token: MAC of the sheet's hash under subkey 3");
        }
        check(token == secret.retirementToken(sheet), "token deterministic");
        check(token != secret.retirementToken(wrap(secret, pp, fast)),
              "another sheet of the same secret, another token");
        check(token != RepositorySecret::generate().retirementToken(sheet),
              "token bound to the secret");
        check(retires(token, slot), "token hashes to the commitment");
        check(slot.envelope.commitment == hash<16>({token.begin(), token.end()}),
              "commitment: 16-byte hash of the token");
        check(!retires(RepositorySecret::generate().retirementToken(sheet), slot),
              "another secret's token retires nothing");

        Tombstone const t{token};
        auto const bytes = encode(t);
        check(bytes.size() == 17 && bytes[0] == std::byte{3}, "tombstone: 17 bytes, byte 3");
        check(decodeExactly<Tombstone>(bytes) == t, "tombstone: round trip");
        check(std::get<Tombstone>(decodeExactly<KeyEntry>(bytes)) == t, "entry: tombstone");
        check(std::get<KeySlot>(decodeExactly<KeyEntry>(encode(slot))) == slot, "entry: slot");
        auto two = bytes;
        two[0] = std::byte{2};
        check(refused<KeyEntry>(two), "entry beginning with 2");
        check(refused<KeyEntry>({}), "empty entry");
        auto longer = bytes;
        longer.push_back(std::byte{0});
        check(refused<KeyEntry>(longer), "tombstone with a byte left over");
    }

    // The repository key.
    {
        RepositoryKey const k{pub, slot};
        auto const bytes = encode(k);
        check(decodeExactly<RepositoryKey>(bytes) == k, "repository key: round trip");
        check(std::equal(bytes.begin(), bytes.begin() + PublicKeys::encodedSize, encode(pub).begin()),
              "repository key: keys/public first");
        check(validRepositoryKey(k), "repository key valid");
        check(!validRepositoryKey(RepositoryKey{RepositorySecret::generate().publicKeys(), slot}),
              "repository key whose slot another repository signed");
    }

    // The memory byte, every value.
    {
        std::vector<uint64_t> values;
        for (unsigned b = 0; b != 256; ++b)
        {
            auto const byte = static_cast<uint8_t>(b);
            if (!memory_byte::valid(byte))
            {
                check((b & 31) > 28, "memory byte valid up to e = 28");
                continue;
            }
            uint64_t const kib = memory_byte::kib(byte);
            check(kib == (8 + (b >> 5)) << (b & 31), "memory byte: every value");
            check(memory_byte::encode(kib) == byte, "memory byte: one encoding");
            values.push_back(kib);
        }
        std::sort(values.begin(), values.end());
        check(values.size() == 29*8 && values.front() == 8
              && values.back() == uint64_t{15} << 28, "memory: 8 KiB to 15 × 2^28 KiB");
        for (size_t i = 1; i != values.size(); ++i)
            check(values[i] > values[i - 1] && (values[i] - values[i - 1])*8 <= values[i - 1],
                  "memory: steps of at most an eighth");
        check(!memory_byte::encode(17) && !memory_byte::encode(7) && !memory_byte::encode(0),
              "memory: 17, 7 and 0 KiB not encoded");
    }

    // memlimit=.
    {
        check(parseMemlimit("1G") == defaultLimits.memory, "memlimit 1G");
        check(parseMemlimit("1073741824") == defaultLimits.memory, "memlimit in bytes");
        check(parseMemlimit("1048576K") == defaultLimits.memory, "memlimit in K");
        check(parseMemlimit("8K") == 0 && parseMemlimit("8192") == 0, "memlimit 8K");
        check(memory_byte::kib(parseMemlimit("1536M")) == 1536*1024, "memlimit 1536M");
        check(memory_byte::kib(parseMemlimit("3840G")) == uint64_t{15} << 28, "memlimit 3840G");

        auto const message = [] (char const *v)
        {
            try { parseMemlimit(v); } catch (std::runtime_error const &e) { return std::string(e.what()); }
            return std::string("accepted");
        };
        check(message("17K").find("16K below, 18K above") != std::string::npos, "memlimit 17K");
        check(message("8191").find("8K above") != std::string::npos
              && message("8191").find("below") == std::string::npos, "memlimit 8191");
        check(message("4T").find("3840G below") != std::string::npos
              && message("4T").find("above") == std::string::npos, "memlimit 4T");
        check(message("99999999999999999999T").find("3840G below") != std::string::npos,
              "memlimit beyond 64 bits");
        check(message("1025").find("1K") == std::string::npos
              && message("1025").find("8K above") != std::string::npos, "memlimit 1025");
        for (char const *bad: {"", "K", "1X", "1k", "1KK", "-1", "1.5G", " 1G", "1G "})
            check(message(bad).find("not a number") != std::string::npos,
                  std::string("memlimit refused: \"") + bad + "\"");
        check(formatMemlimit(1536ull << 20) == "1536M" && formatMemlimit(1000) == "1000"
              && formatMemlimit(0) == "0", "formatMemlimit");
    }

    if (failures)
    {
        std::fprintf(stderr, "%d failure(s)\n", failures);
        return EXIT_FAILURE;
    }
    std::puts("PASS");
}
