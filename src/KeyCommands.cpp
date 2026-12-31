#include "KeyCommands.hpp"

#include "sysutil-extra.hpp"
#include "FileChecksum.hpp"
#include "assert.hpp"

#include <diffmonger/util/PasswordBuffer.hpp>
#include <diffmonger/util/PidOwner.hpp>
#include <diffmonger/util/Serialisation.hpp>
#include <diffmonger/util/Uuid.hpp>
#include <diffmonger/util/ioutil.hpp>
#include <diffmonger/util/sysutil.hpp>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <chrono>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <system_error>
#include <tuple>
#include <utility>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace diffmonger {

namespace {

using keys::Passphrase;
using keys::RepositorySecret;

/** The most an additional-passphrase-cmd may write (cryptographic-design.md §3). */
constexpr size_t maxAnswer = 64*1024;

/**
 * The sheet of the key slot in a file given as from=, retire=,
 * keyslot-file= or check-passphrase-against=: a copy of a slot, its record
 * followed by its checksum ({concept:file-checksum}). Nothing else of the
 * slot is used, its signature included: the sheet opens the repository
 * whether or not it verifies.
 */
Sheet readKeyslotFile(std::filesystem::path const &path)
{
    auto const bytes = ioutil::readfile(path, KeySlot::maxEncodedSize + fileChecksumSize);
    try
    {
        auto const entry = serialisation::decodeExactly<KeyEntry>(withoutChecksum(bytes));
        if (std::holds_alternative<Tombstone>(entry))
            throw std::runtime_error("it is a tombstone, which no passphrase opens");
        return std::get<KeySlot>(entry).sheet;
    } catch (std::runtime_error const &e)
    {
        throw std::runtime_error(path.native() + " is not a key slot ("
                                 + e.what() + ")");
    }
}

/**
 * Starts cmd with challenge on its standard input, its standard error passed
 * through, and returns what it writes on standard output, read straight into
 * locked memory. Fails if it fails or writes more than maxAnswer bytes.
 */
std::unique_ptr<PasswordBuffer> askCommand(ExternalCommand const &cmd,
                                           std::array<std::byte, 32> const &challenge)
{
    auto in = FdPipePair::create();
    auto out = FdPipePair::create();

    PidOwner child = systemvp3(cmd, std::move(in.read_end), std::move(out.write_end));

    // 32 bytes fit in any pipe's buffer, so this cannot block on the child.
    // A child that exits without reading makes it fail with EPIPE (SIGPIPE
    // is ignored); its exit status then says why.
    try { ioutil::write(in.write_end, challenge); } catch (std::system_error const &) {}
    in.write_end = FdOwner{};

    // Read into a buffer that grows with the answer (a smartcard's is tens
    // of bytes), so that only about what it holds is locked in memory: a
    // buffer of the whole maximum would be 17 locked pages, more than a
    // 64 KiB RLIMIT_MEMLOCK allows. One byte more than the maximum is read,
    // so that a longer answer is refused without reading it all. The read
    // end is closed when this returns.
    auto answer = PasswordBuffer::readuntil(std::move(out.read_end), {}, maxAnswer + 1);

    try { child.wait_or_throw(); }
    catch (command_failed const &e)
    {
        throw std::runtime_error(std::string("additional-passphrase-cmd failed: ") + e.what());
    }
    if (answer->getSize() > maxAnswer)
        throw std::runtime_error("additional-passphrase-cmd wrote more than 64 KiB: "
                                 + cmd.describe());
    return answer;
}

/**
 * One passphrase's parts, read as cryptographic-design.md §3 says: the
 * typed part and a static additional part once per command, when the
 * reader is made; a command's answer once per sheet (twice for a new one),
 * by forSheet().
 */
class PassphraseReader
{
public:
    /**
     * How a passphrase is entered: once (to open a sheet, or a new one
     * checked by check-passphrase-against), or twice (a new one: typed
     * twice at the terminal, and a command asked twice for each sheet, and
     * refused unless the two agree).
     */
    enum class Entry { once, twice };

    /**
     * Reads the typed part and a static additional part. what: what the
     * passphrase is for, in prompts and messages.
     */
    PassphraseReader(PassphraseSource source, std::string what, Entry const entry)
        : label(std::move(what)), entry(entry)
    {
        if (source.typedFd)
            typed = PasswordBuffer::readuntil(std::move(*source.typedFd));
        else
        {
            typed = PasswordBuffer::readPasswordFromTty("Passphrase for " + label + ": ");
            if (entry == Entry::twice)
            {
                auto const again = PasswordBuffer::readPasswordFromTty(
                    "Passphrase for " + label + " (again): ");
                if (std::string_view(typed->getSpan()) != std::string_view(again->getSpan()))
                    throw std::runtime_error("The two passphrases typed differ");
            }
        }
        if (auto *const fd = std::get_if<FdOwner>(&source.additional))
            staticPart = PasswordBuffer::readuntil(std::move(*fd));
        else if (auto *const cmd =
                     std::get_if<std::unique_ptr<ExternalCommand>>(&source.additional))
            command = std::move(*cmd);
    }

    /**
     * The passphrase for sheet. A command, if any, is put the sheet's
     * challenge (twice with Entry::twice), and its answer is held by the
     * result, so that each result is independent of every other.
     */
    keys::SheetPassphrase forSheet(Sheet const &sheet) const
    {
        if (!command)
            return {{typed->getSpan(),
                     staticPart ? staticPart->getSpan() : std::span<char const>{}},
                    nullptr};

        auto const challenge = keys::challenge(sheet);
        auto answer = askCommand(*command, challenge);
        if (entry == Entry::twice)
        {
            auto const again = askCommand(*command, challenge);
            if (std::string_view(answer->getSpan()) != std::string_view(again->getSpan()))
                throw std::runtime_error(
                    "additional-passphrase-cmd answered the same challenge differently "
                    "twice; no later answer might open the key slot");
        }
        auto const additional = answer->getSpan();
        return {{typed->getSpan(), additional}, std::move(answer)};
    }

    std::string const &what() const { return label; }

private:
    std::string label;
    Entry entry;
    /** Never null. */
    std::unique_ptr<PasswordBuffer> typed;
    /** additional-passphrase-fd's part, if given. */
    std::unique_ptr<PasswordBuffer> staticPart;
    /** additional-passphrase-cmd, if given. */
    std::unique_ptr<ExternalCommand> command;
};

RepositorySecret openWith(PassphraseReader const &reader, Sheet const &sheet)
{
    auto secret = keys::openSheet(sheet, reader.forSheet(sheet).passphrase);
    if (!secret)
        throw std::runtime_error("The passphrase does not open " + reader.what());
    return std::move(*secret);
}

/**
 * Reads source's passphrase (for what, in prompts and messages) and opens
 * sheet with it. The passphrase's parts
 * are freed on return, so that they are not held while the caller goes on
 * (asking for another passphrase, say).
 */
RepositorySecret openFrom(Sheet const &sheet, PassphraseSource source, std::string what)
{
    PassphraseReader const reader{std::move(source), std::move(what),
                                  PassphraseReader::Entry::once};
    return openWith(reader, sheet);
}

/**
 * Refuses, before any passphrase is asked for, when what is made would go
 * to a terminal.
 */
void checkOutput(ExternalCommand const *const cmd)
{
    if (!cmd && ::isatty(STDOUT_FILENO))
        throw std::runtime_error(
            "Standard output is a terminal: redirect it, pipe it to the command that "
            "reads it, or give cmd=");
}

/**
 * Writes bytes to standard output, or, with cmd, to its standard input, its
 * own standard output and error passed through. notReached: what to say if
 * cmd fails.
 */
void emit(std::span<std::byte const> const bytes, ExternalCommand const *const cmd,
          std::string const &notReached)
{
    if (!cmd)
    {
        ioutil::write(FdOwner::dup_close_on_exec(STDOUT_FILENO), bytes);
        return;
    }

    auto pipe = FdPipePair::create();
    PidOwner child = systemvp3(*cmd, std::move(pipe.read_end));

    std::optional<std::system_error> writeError;
    try { ioutil::write(pipe.write_end, bytes); }
    catch (std::system_error const &e) { writeError = e; }
    pipe.write_end = FdOwner{};

    try { child.wait_or_throw(); }
    catch (command_failed const &e)
    {
        throw std::runtime_error(std::string("cmd failed: ") + e.what() + ": " + notReached);
    }
    if (writeError)
        throw std::runtime_error("Could not write to cmd, " + cmd->describe() + ": "
                                 + writeError->what() + ": " + notReached);
}

/**
 * The copy of a new slot, on its way to keyslot-copy=
 * (cryptographic-design.md §3): the slot's own file, written whole to
 * "<name>.partial-<random UUID>" beside the name, mode 0600 (it is the
 * secret under one passphrase, kept outside any repository: unlike a
 * repository's files, design.md §3), and made durable.
 * It takes the name only when its maker says so, by keep(): renamed without
 * replacing anything there (RENAME_NOREPLACE), and the directory made
 * durable. So the name holds no file, or a whole copy that its maker chose
 * to keep. Dropped without keep(), as when the command fails, the .partial
 * file is removed; a kill can leave it.
 */
class KeyslotCopy
{
public:
    KeyslotCopy(std::filesystem::path name, KeySlot const &slot)
        : name(std::move(name)),
          partial(this->name.native() + ".partial-" + Uuid::random().ascii())
    {
        FdOwner const fd = FdOwner::from_syscall(
            ::open(partial.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600),
            "Could not create", partial);
        try
        {
            ioutil::write(fd, withChecksum(serialisation::encode(slot)));
            fsyncFile(fd, partial);
        } catch (...)
        {
            ::unlink(partial.c_str());
            throw;
        }
    }

    KeyslotCopy(KeyslotCopy &&other) noexcept
        : name(std::move(other.name)), partial(std::exchange(other.partial, {}))
    {}

    ~KeyslotCopy()
    {
        if (!partial.empty())
            ::unlink(partial.c_str());
    }

    void keep()
    {
        always_assert(!partial.empty(), "KeyslotCopy: kept once, and not after a move");
        if (::renameat2(AT_FDCWD, partial.c_str(), AT_FDCWD, name.c_str(), RENAME_NOREPLACE) != 0)
            throw std::system_error(errno, std::system_category(),
                                    "Could not create " + name.native());
        partial.clear();
        fsyncDirectory(name.parent_path().empty() ? "." : name.parent_path());
    }

private:
    std::filesystem::path name;
    /** Empty once the file has the name, or has gone with a move. */
    std::string partial;
};

/** What can be checked of a new slot's parameters before any passphrase. */
void checkNewSlot(NewSlotParams const &params)
{
    if (!validSlotName(params.name))
        throw std::runtime_error("name=" + params.name
                                 + ": a name is 1 to 64 bytes of a-z 0-9 . _ -");
    if (!validNewSlotComment(params.comment))
        throw std::runtime_error("comment=: a comment is at most 255 bytes of printable ASCII");
    if (params.copy && std::filesystem::exists(std::filesystem::symlink_status(*params.copy)))
        throw std::runtime_error("keyslot-copy=" + params.copy->native() + " exists");
    if (params.checkPassphraseAgainst)
        (void) readKeyslotFile(*params.checkPassphraseAgainst);
}

/**
 * The new slot's sheet for secret, under the new passphrase: with
 * check-passphrase-against, the passphrase is entered once and must open
 * that sheet; otherwise a typed one is typed twice and a command asked
 * twice.
 */
Sheet newSheet(RepositorySecret const &secret, NewSlotParams &params)
{
    using Entry = PassphraseReader::Entry;
    PassphraseReader const reader{std::move(params.passphrase), "the new key slot",
                                  params.checkPassphraseAgainst ? Entry::once : Entry::twice};

    if (params.checkPassphraseAgainst)
    {
        Sheet const check = readKeyslotFile(*params.checkPassphraseAgainst);
        if (!keys::openSheet(check, reader.forSheet(check).passphrase))
            throw std::runtime_error("The new passphrase does not open "
                                     + params.checkPassphraseAgainst->native()
                                     + "; nothing was written");
    }
    return keys::wrapSecret(secret, params.limits,
                            [&] (Sheet const &salted) { return reader.forSheet(salted); });
}

/**
 * A new slot for secret, under the new passphrase, and, with keyslot-copy=,
 * its copy, written and not yet kept: when it takes its name is each
 * command's to say.
 */
struct NewSlot
{
    KeySlot slot;
    std::optional<KeyslotCopy> copy;
};

NewSlot newSlot(RepositorySecret const &secret, NewSlotParams &params)
{
    Sheet const sheet = newSheet(secret, params);
    NewSlot made{secret.makeSlot(sheet, params.name, params.comment, params.date), std::nullopt};
    if (params.copy)
        made.copy.emplace(*params.copy, made.slot);
    return made;
}

}

void create_repository_key(NewSlotParams params, ExternalCommand const *const cmd)
{
    checkOutput(cmd);
    checkNewSlot(params);

    auto const secret = RepositorySecret::generate();
    NewSlot made = newSlot(secret, params);
    RepositoryKey const key{secret.publicKeys(), std::move(made.slot)};

    // Everything a key command writes is a file ({concept:file-checksum}).
    emit(withChecksum(serialisation::encode(key)), cmd,
         "the repository key has not reached the repository"
         + (made.copy ? ", and no copy of the key slot was kept" : std::string()));

    // The copy takes its name only now, the key handed over
    // (cryptographic-design.md §3): the secret is new, so until a repository
    // has it the copy is useless, and one found whole at its name would be
    // believed good. A run that fails or is killed before this leaves no
    // copy there.
    if (made.copy)
        try
        {
            made.copy->keep();
        } catch (std::system_error const &e)
        {
            throw std::runtime_error(
                std::string(e.what()) + ". The repository key was handed over, but keeping the "
                "copy of its key slot failed: dump-keyslot writes it, from the repository made "
                "with it.");
        }
}

void create_keyslot(std::filesystem::path const &from, PassphraseSource fromPassphrase,
                    NewSlotParams params, ExternalCommand const *const cmd)
{
    checkOutput(cmd);
    checkNewSlot(params);
    Sheet const fromSheet = readKeyslotFile(from);
    auto const secret = openFrom(fromSheet, std::move(fromPassphrase), "from=" + from.native());

    // The copy is kept first: it holds the repository's own secret, so it
    // opens the repository whether or not the slot is ever imported, and can
    // be imported if what follows fails (cryptographic-design.md §3).
    NewSlot made = newSlot(secret, params);
    if (made.copy)
        made.copy->keep();

    // A file ({concept:file-checksum}), so that what import-keyslot reads
    // can also be kept as a copy of the slot.
    emit(withChecksum(serialisation::encode(made.slot)), cmd,
         "the slot has not reached the repository"
         + (params.copy ? "; import-keyslot takes its copy, " + params.copy->native()
                        : std::string()));
}

void create_retirement_token(std::filesystem::path const &from,
                             PassphraseSource fromPassphrase,
                             std::optional<std::filesystem::path> const &retire,
                             ExternalCommand const *const cmd)
{
    checkOutput(cmd);
    Sheet const fromSheet = readKeyslotFile(from);
    Sheet const target = retire ? readKeyslotFile(*retire) : fromSheet;
    auto const secret = openFrom(fromSheet, std::move(fromPassphrase), "from=" + from.native());

    emit(withChecksum(secret.retirementToken(target)), cmd,
         "the token has not reached the repository");
}

namespace {

/** A live slot of repository, and whether it is valid under keys/public. */
struct LiveSlot
{
    Fingerprint fingerprint;
    KeySlot slot;
    bool valid;
};

/**
 * Calls f with each entry of keys/ named by a fingerprint, in increasing
 * order of fingerprint, until f returns true; returns whether one did.
 * Entries are read one at a time, so that a keys/ flooded with entries (by
 * ransomware, say) costs only their names in memory. An entry that does not
 * parse is skipped, with a warning.
 */
template <typename F>
bool forEachKeyEntry(RepositoryStructure const &repository, F &&f)
{
    for (auto const &fingerprint: repository.listKeyEntries())
    {
        KeyEntry entry;
        try
        {
            entry = repository.readKeyEntry(fingerprint);
        } catch (std::runtime_error const &e)
        {
            std::cerr << "Warning: skipping " << e.what() << "\n";
            continue;
        }
        if (f(fingerprint, entry))
            return true;
    }
    return false;
}

/**
 * As forEachKeyEntry(), for the live slots alone, each with whether it is
 * valid under publicKeys; tombstones are skipped silently. count, if
 * given, is the number of live slots seen.
 */
template <typename F>
bool forEachLiveSlot(RepositoryStructure const &repository, PublicKeys const &publicKeys,
                     F &&f, size_t *const count = nullptr)
{
    return forEachKeyEntry(repository, [&] (Fingerprint const &fingerprint, KeyEntry const &entry)
    {
        auto const *slot = std::get_if<KeySlot>(&entry);
        if (!slot)
            return false;
        if (count)
            ++*count;
        return bool(f(LiveSlot{fingerprint, *slot,
                               keys::validSlot(*slot, fingerprint, publicKeys)}));
    });
}

/**
 * keys/public, which every command of cryptographic-design.md §4 needs: a
 * repository without it has no key slots.
 */
PublicKeys publicKeysForSlots(RepositoryStructure const &repository)
{
    if (auto keys = repository.readPublicKeys())
        return *keys;
    throw std::runtime_error(
        repository.getRepository().native() + " has no keys/public, and so no key slots: it "
        "is not encrypted, or is a mirror with no source yet. Nothing was changed.");
}

std::string describe(LiveSlot const &live)
{
    return "slot " + live.fingerprint.text() + " (" + live.slot.envelope.name + ")";
}

}

keys::RepositorySecret findRepositorySecret(RepositoryStructure const &repository,
                                            std::optional<std::filesystem::path> const &keyslotFile,
                                            PassphraseSource passphrase)
{
    PublicKeys const publicKeys = repository.requirePublicKeys();

    if (keyslotFile)
    {
        Sheet const sheet = readKeyslotFile(*keyslotFile);
        auto secret = openFrom(sheet, std::move(passphrase),
                               "keyslot-file=" + keyslotFile->native());
        if (secret.publicKeys() != publicKeys)
            throw std::runtime_error(
                "The passphrase opens " + keyslotFile->native() + ", but its secret is not "
                "this repository's: it is a key slot of another repository");
        return secret;
    }

    PassphraseReader const reader{std::move(passphrase),
                                  "the repository " + repository.getRepository().native(),
                                  PassphraseReader::Entry::once};

    std::optional<keys::RepositorySecret> found;
    size_t count = 0;
    forEachLiveSlot(repository, publicKeys, [&] (LiveSlot const &live)
    {
        if (!live.valid)
        {
            std::cerr << "Warning: skipping " << describe(live)
                      << ": its signature does not verify under keys/public\n";
            return false;
        }
        auto secret = keys::openSheet(live.slot.sheet, reader.forSheet(live.slot.sheet).passphrase);
        if (!secret)
            return false;
        if (secret->publicKeys() != publicKeys)
        {
            std::cerr << "Warning: the passphrase opens " << describe(live)
                      << ", but its secret is not this repository's\n";
            return false;
        }
        std::cerr << "Opened " << describe(live) << "\n";
        found = std::move(*secret);
        return true;
    }, &count);

    if (!found)
        throw std::runtime_error(
            "The passphrase opens no live key slot of " + repository.getRepository().native()
            + (count == 0 ? " (it has none: give keyslot-file=)" : ""));
    return std::move(*found);
}

ExitStatus verify_keyslot(RepositoryStructure const *const repository,
                          std::optional<std::filesystem::path> const &keyslotFile,
                          std::optional<Fingerprint> const &fingerprint,
                          PassphraseSource passphrase)
{
    if (!keyslotFile && !repository)
        throw std::runtime_error("verify-keyslot needs keyslot-file= or R=");
    if (keyslotFile && fingerprint)
        throw std::runtime_error("Give keyslot-file= or fingerprint=, not both");
    if (fingerprint && !repository)
        throw std::runtime_error("fingerprint= names a slot of a repository: give R=");

    std::optional<PublicKeys> const publicKeys =
        repository ? std::optional(repository->requirePublicKeys()) : std::nullopt;
    std::optional<Sheet> const fileSheet =
        keyslotFile ? std::optional(readKeyslotFile(*keyslotFile)) : std::nullopt;
    if (fingerprint)
    {
        auto const names = repository->listKeyEntries();
        if (std::find(names.begin(), names.end(), *fingerprint) == names.end())
            throw std::runtime_error("No key slot " + fingerprint->text() + " in "
                                     + repository->getRepository().native());
    }

    PassphraseReader const reader{std::move(passphrase),
                                  keyslotFile ? keyslotFile->native()
                                  : fingerprint ? "slot " + fingerprint->text()
                                  : "the repository " + repository->getRepository().native(),
                                  PassphraseReader::Entry::once};

    size_t tried = 0, opened = 0;
    auto const tryOne = [&] (std::string const &label, Sheet const &sheet, bool const valid)
    {
        ++tried;
        std::cout << label << ": ";
        if (!valid)
        {
            std::cout << "not tried, its signature does not verify under keys/public\n";
            return;
        }
        auto const secret = keys::openSheet(sheet, reader.forSheet(sheet).passphrase);
        if (!secret)
        {
            std::cout << "does not open\n";
            return;
        }
        ++opened;
        std::cout << "opens";
        if (publicKeys)
            std::cout << (secret->publicKeys() == *publicKeys
                          ? "; its secret is this repository's"
                          : "; its secret is NOT this repository's");
        std::cout << "\n";
    };

    if (fileSheet)
        tryOne(keyslotFile->native() + " (" + keys::fingerprint(*fileSheet).text() + ")",
               *fileSheet, true);
    else
        forEachLiveSlot(*repository, *publicKeys, [&] (LiveSlot const &live)
        {
            if (!fingerprint || live.fingerprint == *fingerprint)
                tryOne(describe(live), live.slot.sheet, live.valid);
            return false;
        });

    if (fingerprint && tried == 0)
        throw std::runtime_error("Key slot " + fingerprint->text() + " is retired or unreadable, in "
                                 + repository->getRepository().native());

    bool const named = keyslotFile || fingerprint;
    return (named ? opened == tried : opened != 0) ? ExitStatus::SUCCESS : ExitStatus::FAILURE;
}

std::vector<std::byte> readStandardInput(size_t const max, std::string const &onTerminal,
                                         std::string const &onTooLarge)
{
    if (::isatty(STDIN_FILENO))
        throw std::runtime_error(onTerminal);
    // One byte more than max is read, so that anything larger is refused
    // without reading it all.
    std::vector<std::byte> bytes(max + 1);
    bytes.resize(ioutil::readBytes(FdOwner::dup_close_on_exec(STDIN_FILENO), bytes));
    if (bytes.size() > max)
        throw std::runtime_error(onTooLarge);
    return bytes;
}

void import_keyslot(std::function<RepositoryStructure()> const &open)
{
    auto const input = readStandardInput(
        KeySlot::maxEncodedSize + fileChecksumSize,
        "import-keyslot: standard input is a terminal: give it the slot made by "
        "create-keyslot",
        "import-keyslot: standard input holds more than any key slot; nothing was changed");

    RepositoryStructure repository = open();
    auto const &where = repository.getRepository().native();
    PublicKeys const publicKeys = publicKeysForSlots(repository);
    // Key slots come only once a mirror's identity is complete, as for
    // receive (cryptographic-design.md §4; R13).
    if (!repository.hasSource())
        throw std::runtime_error(where + " is a mirror with no source yet: its first "
                                 "receive has not finished. Nothing was changed.");

    KeySlot slot;
    try
    {
        slot = serialisation::decodeExactly<KeySlot>(withoutChecksum(input));
    } catch (std::runtime_error const &e)
    {
        throw std::runtime_error(std::string("import-keyslot: standard input does not hold a "
                                             "slot made by create-keyslot (") + e.what()
                                 + "); nothing was changed");
    }
    Fingerprint const fingerprint = keys::fingerprint(slot.sheet);
    std::string const described = "slot " + fingerprint.text() + " (" + slot.envelope.name + ")";

    if (!keys::validSlot(slot, fingerprint, publicKeys))
        throw std::runtime_error("The " + described + " is not valid under " + where
                                 + "/keys/public: it was not made with this repository's "
                                 "secret. Nothing was changed.");
    if (repository.keyEntryExists(fingerprint))
        throw std::runtime_error(repository.keyEntryPath(fingerprint).native()
                                 + " exists already (the slot, or its tombstone). Nothing was "
                                 "changed.");
    forEachLiveSlot(repository, publicKeys, [&] (LiveSlot const &live)
    {
        if (live.slot.envelope.name == slot.envelope.name)
            throw std::runtime_error("The live " + describe(live) + " has the name "
                                     + slot.envelope.name + " already: make the slot again "
                                     "under another name. Nothing was changed.");
        return false;
    });

    repository.writeKeyEntry(fingerprint, slot);
    std::cout << "Imported " << described << "\n";
}

void list_keyslots(RepositoryStructure const &repository, bool const nullsep)
{
    PublicKeys const publicKeys = publicKeysForSlots(repository);

    auto const limits = [] (Sheet const &sheet)
    {
        return std::pair{std::to_string(sheet.opslimit),
                         keys::formatMemlimit(memory_byte::kib(sheet.memory)*1024)};
    };
    auto const field = [] (std::string_view const value) { std::cout << value << '\0'; };

    // Each slot is printed as it is read, and only the tombstones' names are
    // kept, to print after the slots: a keys/ flooded with entries costs no
    // more than its listing (forEachKeyEntry()).
    std::vector<Fingerprint> tombstones;
    size_t printed = 0;
    if (!nullsep)
        std::cout << "Live slots:\n";
    forEachKeyEntry(repository, [&] (Fingerprint const &fingerprint, KeyEntry const &entry)
    {
        auto const *slot = std::get_if<KeySlot>(&entry);
        if (!slot)
        {
            tombstones.push_back(fingerprint);
            return false;
        }
        bool const valid = keys::validSlot(*slot, fingerprint, publicKeys);
        auto const [ops, memory] = limits(slot->sheet);
        auto const &envelope = slot->envelope;
        if (nullsep)
        {
            // A script is given only the slots it can use: one planted
            // without the secret (R14), by the billion perhaps, is skipped,
            // with a warning, so that it never has to be filtered out.
            if (!valid)
            {
                std::cerr << "Warning: skipping slot " << fingerprint.text()
                          << ": its signature does not verify under keys/public\n";
                return false;
            }
            // A record per entry, its first field its kind, so that a
            // script can tell slots from tombstones.
            for (auto const &value: {std::string("slot"), fingerprint.text(),
                                     repository.keyEntryPath(fingerprint).native(),
                                     envelope.name, escapedForDisplay(envelope.comment),
                                     formatDate(envelope.date), ops, memory,
                                     std::string("verifies")})
                field(value);
        } else
            std::cout << "  " << fingerprint.text() << "  "
                      << repository.keyEntryPath(fingerprint).native() << "\n"
                      << "    name:      " << envelope.name << "\n"
                      << "    comment:   " << escapedForDisplay(envelope.comment) << "\n"
                      << "    date:      " << formatDate(envelope.date) << "\n"
                      << "    limits:    opslimit=" << ops << " memlimit=" << memory << "\n"
                      << "    signature: "
                      << (valid ? "verifies" : "DOES NOT VERIFY under keys/public") << "\n";
        ++printed;
        return false;
    });

    if (nullsep)
    {
        for (auto const &fingerprint: tombstones)
        {
            field("tombstone");
            field(fingerprint.text());
        }
        return;
    }
    if (printed == 0)
        std::cout << "  (none)\n";
    std::cout << "Tombstones (retired slots):\n";
    if (tombstones.empty())
        std::cout << "  (none)\n";
    for (auto const &fingerprint: tombstones)
        std::cout << "  " << fingerprint.text() << "\n";
}

namespace {

/**
 * The fingerprint of the one live slot of repository named name
 * (cryptographic-design.md §4). Every live slot counts, whether or not its
 * signature verifies: a slot planted under a real slot's name (R14) is a
 * clash, never passed over, so that a name gives its slot only where
 * nothing disputes it.
 */
Fingerprint liveSlotNamed(RepositoryStructure const &repository, std::string const &name)
{
    auto const &where = repository.getRepository().native();
    // Only the fingerprints are kept, which the listing holds already
    // (forEachKeyEntry()).
    std::vector<Fingerprint> found;
    forEachKeyEntry(repository, [&] (Fingerprint const &fingerprint, KeyEntry const &entry)
    {
        auto const *slot = std::get_if<KeySlot>(&entry);
        if (slot && slot->envelope.name == name)
            found.push_back(fingerprint);
        return false;
    });

    if (found.empty())
        throw std::runtime_error("No live key slot named " + name + " in " + where);
    if (found.size() > 1)
    {
        std::string all;
        for (auto const &fingerprint: found)
            all += (all.empty() ? "" : ", ") + fingerprint.text();
        throw std::runtime_error(std::to_string(found.size()) + " live key slots of " + where
                                 + " have the name " + name + ": " + all + ". Give "
                                 "fingerprint= instead; list-keyslots shows each.");
    }
    return found.front();
}

}

void dump_keyslot(RepositoryStructure const &repository,
                  std::optional<Fingerprint> const &givenFingerprint,
                  std::optional<std::string> const &name)
{
    if (bool(givenFingerprint) == bool(name))
        throw std::runtime_error("dump-keyslot needs fingerprint= or name=, and not both");
    if (name && !validSlotName(*name))
        throw std::runtime_error("name=" + *name + ": a name is 1 to 64 bytes of a-z 0-9 . _ -");
    if (::isatty(STDOUT_FILENO))
        throw std::runtime_error("Standard output is a terminal: redirect it to the file that "
                                 "is to keep the key slot");

    auto const &where = repository.getRepository().native();
    PublicKeys const publicKeys = publicKeysForSlots(repository);

    Fingerprint const fingerprint =
        givenFingerprint ? *givenFingerprint : liveSlotNamed(repository, *name);
    if (!repository.keyEntryExists(fingerprint))
        throw std::runtime_error("No key slot " + fingerprint.text() + " in " + where);
    auto const entry = repository.readKeyEntry(fingerprint);
    auto const *slot = std::get_if<KeySlot>(&entry);
    if (!slot)
        throw std::runtime_error("Key slot " + fingerprint.text() + " of " + where
                                 + " is retired: only its tombstone is left");
    // A slot planted without the secret (R14) is not dumped, so that it is
    // never kept as though it were the repository's.
    if (!keys::validSlot(*slot, fingerprint, publicKeys))
        throw std::runtime_error("Key slot " + fingerprint.text() + " of " + where
                                 + " is not valid under keys/public: its signature does not "
                                 "verify, so it is not the repository's");

    // The slot's own file, with its checksum ({concept:file-checksum}).
    ioutil::write(FdOwner::dup_close_on_exec(STDOUT_FILENO),
                  withChecksum(serialisation::encode(*slot)));
}

void retire_keyslot(std::function<RepositoryStructure()> const &open,
                    std::optional<Fingerprint> const &fingerprint, bool const last)
{
    auto const input = readStandardInput(
        std::tuple_size_v<RetirementToken> + fileChecksumSize,
        "retire-keyslot: standard input is a terminal: give it the token made by "
        "create-retirement-token",
        "retire-keyslot: standard input holds more than a retirement token (16 bytes and "
        "their checksum); nothing was changed");

    RepositoryStructure repository = open();
    auto const &where = repository.getRepository().native();
    PublicKeys const publicKeys = publicKeysForSlots(repository);

    auto const notToken = [] (std::string const &why)
    {
        return std::runtime_error("retire-keyslot: standard input does not hold a retirement "
                                  "token (16 bytes and their checksum) made by "
                                  "create-retirement-token (" + why + "); nothing was "
                                  "changed");
    };
    std::span<std::byte const> record;
    try
    {
        record = withoutChecksum(input);
    } catch (std::runtime_error const &e)
    {
        throw notToken(e.what());
    }
    if (record.size() != std::tuple_size_v<RetirementToken>)
        throw notToken(std::to_string(record.size()) + " bytes");
    RetirementToken token;
    std::copy(record.begin(), record.end(), token.begin());

    // Only slots that are valid count, as targets and as the live slots that
    // remain: a commitment is public, so a slot planted without the secret
    // (R14) could carry another slot's, and it opens nothing.
    std::optional<LiveSlot> target;
    size_t valid = 0;
    forEachLiveSlot(repository, publicKeys, [&] (LiveSlot const &live)
    {
        if (!live.valid)
            return false;
        ++valid;
        if (keys::retires(token, live.slot))
            target = live;
        return false;
    });

    if (!target)
        throw std::runtime_error("The token retires no live slot of " + where
                                 + " (whose signature verifies). Nothing was changed.");
    if (fingerprint && *fingerprint != target->fingerprint)
        throw std::runtime_error("The token retires " + describe(*target) + ", not "
                                 + fingerprint->text() + " as fingerprint= says. Nothing was "
                                 "changed.");
    if (valid == 1 && !last)
        throw std::runtime_error(
            "The token retires " + describe(*target) + ", the last live slot of " + where
            + ": with it retired, only a copy of a key slot kept elsewhere opens the "
            "repository. Give "
            "last=true if that is so. Nothing was changed.");

    repository.writeKeyEntry(target->fingerprint, Tombstone{token});
    std::cout << "Retired " << describe(*target) << ": "
              << escapedForDisplay(target->slot.envelope.comment) << "\n";
}

uint32_t parseDate(std::string_view const text)
{
    auto const invalid = [&] { return std::runtime_error("date=" + std::string(text)
                                                         + ": not a date YYYY-MM-DD from 1970"); };
    if (text.size() != 10 || text[4] != '-' || text[7] != '-')
        throw invalid();
    auto const number = [&] (size_t const at, size_t const n)
    {
        unsigned v = 0;
        for (size_t i = at; i != at + n; ++i)
        {
            if (text[i] < '0' || text[i] > '9')
                throw invalid();
            v = v*10 + static_cast<unsigned>(text[i] - '0');
        }
        return v;
    };
    std::chrono::year_month_day const ymd{
        std::chrono::year{static_cast<int>(number(0, 4))},
        std::chrono::month{number(5, 2)}, std::chrono::day{number(8, 2)}};
    if (!ymd.ok() || ymd.year() < std::chrono::year{1970})
        throw invalid();
    return static_cast<uint32_t>(std::chrono::sys_days{ymd}.time_since_epoch().count());
}

std::string formatDate(uint32_t const days)
{
    std::chrono::year_month_day const ymd{std::chrono::sys_days{std::chrono::days{days}}};
    char out[16];
    std::snprintf(out, sizeof out, "%04d-%02u-%02u", static_cast<int>(ymd.year()),
                  static_cast<unsigned>(ymd.month()), static_cast<unsigned>(ymd.day()));
    return out;
}

uint32_t today()
{
    return static_cast<uint32_t>(
        std::chrono::floor<std::chrono::days>(std::chrono::system_clock::now())
        .time_since_epoch().count());
}

}
