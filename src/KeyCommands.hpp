#ifndef DIFFMONGER_KEY_COMMANDS_HPP
#define DIFFMONGER_KEY_COMMANDS_HPP

/*
 * The commands of keys (cryptographic-design.md §3, §4): those that need a
 * passphrase, create-repository-key, create-keyslot,
 * create-retirement-token and verify-keyslot, none of which writes to a
 * repository; those that handle the key slots of a repository and need no
 * passphrase, import-keyslot, list-keyslots, dump-keyslot and retire-keyslot;
 * and how restore and export-repository find the repository secret (§5.3).
 */

#include "ExitStatus.hpp"
#include "ExternalCommand.hpp"
#include "Keys.hpp"
#include "RepositoryStructure.hpp"

#include <functional>
#include <diffmonger/util/FdOwner.hpp>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace diffmonger {

/**
 * Where a passphrase comes from (cryptographic-design.md §3): the parameters
 * passphrase-fd, additional-passphrase-fd and additional-passphrase-cmd, with
 * or without the prefix new-.
 */
struct PassphraseSource
{
    /** The typed part, read from this; without it, typed at the terminal. */
    std::optional<FdOwner> typedFd;
    /**
     * The additional part: none; a static one, read from a descriptor; or one
     * per slot, from a command, never null. The type admits at most one of
     * the two parameters.
     */
    std::variant<std::monostate, FdOwner, std::unique_ptr<ExternalCommand>> additional;
};

/** The limits and labels of a new slot (cryptographic-design.md §2, §3). */
struct NewSlotParams
{
    std::string name;
    std::string comment;
    /** Days since 1970-01-01 (UTC). */
    uint32_t date;
    keys::Limits limits;
    /** Where to keep a copy of the new slot, if anywhere. */
    std::optional<std::filesystem::path> copy;
    std::optional<std::filesystem::path> checkPassphraseAgainst;
    PassphraseSource passphrase;
};

/*
 * cmd, in the three below: the command that what is made is given to, on its
 * standard input; null, and it goes to standard output.
 */

void create_repository_key(NewSlotParams params, ExternalCommand const *cmd);

void create_keyslot(std::filesystem::path const &from, PassphraseSource fromPassphrase,
                    NewSlotParams params, ExternalCommand const *cmd);

void create_retirement_token(std::filesystem::path const &from,
                             PassphraseSource fromPassphrase,
                             std::optional<std::filesystem::path> const &retire,
                             ExternalCommand const *cmd);

/**
 * verify-keyslot: whether the passphrase opens the slot named (keyslotFile,
 * or in repository the live slot fingerprint), or, with none named, at least
 * one live slot of repository; with repository, also whether each secret is
 * its own. Prints a line per slot tried. FAILURE if it does not, without
 * throwing: every line has been printed.
 */
[[nodiscard]] ExitStatus verify_keyslot(RepositoryStructure const *repository,
                                        std::optional<std::filesystem::path> const &keyslotFile,
                                        std::optional<Fingerprint> const &fingerprint,
                                        PassphraseSource passphrase);

/**
 * The repository secret, for restore and export-repository
 * (cryptographic-design.md §5.3): the passphrase must open keyslotFile, or
 * else is tried on each live slot of repository in increasing order of
 * fingerprint, a slot whose signature does not verify under keys/public
 * skipped, with a warning, before any key derivation and before any command
 * is asked. Either way the secret's public keys must be keys/public. Throws
 * if no slot gives it.
 */
keys::RepositorySecret findRepositorySecret(RepositoryStructure const &repository,
                                            std::optional<std::filesystem::path> const &keyslotFile,
                                            PassphraseSource passphrase);

/**
 * import-keyslot (cryptographic-design.md §4): the slot on standard input,
 * written to keys/<fingerprint> unless it is not valid under keys/public,
 * its fingerprint names an entry of keys/, or its name is a live slot's.
 * Standard input is read, refusing a terminal, before the repository is
 * opened (by open, as every command opens it: with the lock unless nolock,
 * design.md §4.1), so that no lock is held while it is waited for.
 */
void import_keyslot(std::function<RepositoryStructure()> const &open);

/**
 * list-keyslots: each live slot, then each tombstone; with nullsep, each
 * field followed by a NUL byte.
 */
void list_keyslots(RepositoryStructure const &repository, bool nullsep);

/**
 * dump-keyslot: one live slot, byte for byte its file in keys/, on standard
 * output, which must not be a terminal. The slot is the one fingerprint names, or the one
 * named name, exactly one of the two being given; a name that several live
 * slots have, valid or not, is refused.
 */
void dump_keyslot(RepositoryStructure const &repository,
                  std::optional<Fingerprint> const &fingerprint,
                  std::optional<std::string> const &name);

/**
 * retire-keyslot: replaces the live slot that the token on standard input
 * retires by its tombstone, unless fingerprint names another or it is the
 * last live slot and not last. Standard input is read as for
 * import_keyslot().
 */
void retire_keyslot(std::function<RepositoryStructure()> const &open,
                    std::optional<Fingerprint> const &fingerprint, bool last);

/**
 * Standard input, read to the end: at most max bytes, more being refused
 * with onTooLarge, without reading them all. Refuses a terminal, with
 * onTerminal, before reading anything.
 */
std::vector<std::byte> readStandardInput(size_t max, std::string const &onTerminal,
                                         std::string const &onTooLarge);

/** date=: YYYY-MM-DD, as days since 1970-01-01, which it must not precede. */
uint32_t parseDate(std::string_view text);

/** Days since 1970-01-01 as YYYY-MM-DD, as parseDate() reads them. */
std::string formatDate(uint32_t days);

/** Today (UTC), as days since 1970-01-01. */
uint32_t today();

}

#endif
