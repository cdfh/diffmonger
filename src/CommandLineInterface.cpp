#include "CommandLineInterface.hpp"
#include "Pages.hpp"

#include "CommandParameter.hpp"
#include "Controller.hpp"
#include "ExternalCommand.hpp"
#include "KeyCommands.hpp"
#include "Mirroring.hpp"
#include "Driver.hpp"

// The build's driver's parameters (design.md §4.14): this file is compiled
// once per driver, into libdiffmonger-<driver>.
#if defined(DIFFMONGER_BACKEND_IS_ZFS)
#include "drivers/zfs/Parameters.hpp"
#else
#error "No backend driver: compile with DIFFMONGER_BACKEND_IS_<driver> defined"
#endif
#include "RepositoryStructure.hpp"
#include "FileChecksum.hpp"
#include "Node.hpp"
#include "assert.hpp"
#include "sysutil-extra.hpp"

#include <diffmonger/util/ioutil.hpp>
#include <diffmonger/util/sysutil.hpp>
#include <diffmonger/util/Serialisation.hpp>
#include <diffmonger/util/PasswordBuffer.hpp>
#include <diffmonger/util/parser/Documenter.hpp>
#include <diffmonger/util/array.hpp>


#include <optional>
#include <string>
#include <span>
#include <vector>
#include <functional>
#include <charconv>
#include <iostream>
#include <algorithm>
#include <ranges>
#include <chrono>
#include <csignal>
#include <cstdlib>

#include <sys/wait.h>
#include <unistd.h>
#include <limits>

namespace diffmonger {

namespace {

using documenter::Roff;
using documenter::param;
using documenter::bold;
using documenter::italic;

/*
 * Each processor of this file is followed by its value form, valueForm(),
 * and any explanation of it, valueExplanation(), for the pages of its
 * parameters: a documented parameter finds them there (Documenter.hpp).
 */

/*
 * Each command of this command line names itself by a static member of its
 * class, commandName, so that its name is written once and is known from
 * its type (design.md §4.14). That is this file's convention, not the
 * parser's: the parser takes a command's name as an argument, so that a
 * program may make its commands at run time. The three helpers below are
 * all that read it.
 */

/** Adds the subcommand T to self, named T::commandName. */
template <typename T, typename Self, typename ...Params>
T &emplace(Self &self, Params && ...params)
{
    return Command::emplaceSubCommand<T>(self, std::string(T::commandName),
                                         std::forward<Params>(params)...);
}

/** A reference to the command C, from its name, set in bold. */
template <typename C>
Roff ref() { return documenter::commandRef(C::commandName); }

/** The commands C under heading, named by their types. */
template <typename ...C>
documenter::CommandGroup group(std::string heading)
{
    return {std::move(heading), {C::commandName...}};
}

/**
 * The core's argument grammar (design.md §3.1), stored first in initargs and
 * mirror-config: the syntax of the command line, and the core's parameters
 * of init (CoreInitParameters) and of init-mirror (MirrorConfigParameters).
 * It is not the repository's protocol version (protocolVersion, Formats.hpp),
 * nor the driver's grammar (driver::grammar): each changes on its own. A
 * change gets a new identifier here, and the parameters of the earlier
 * grammar are kept, to read what it wrote (parseInitArgs(),
 * quarantineRate()). 8d76c74f-606f-7add-0a29-efd4c28669c1.
 */
constexpr Uuid grammar{
    make_array_cast<std::byte>(0x8d,0x76,0xc7,0x4f,0x60,0x6f,0x7a,0xdd,
                               0x0a,0x29,0xef,0xd4,0xc2,0x86,0x69,0xc1)};

using BooleanParameter = parameter::DocumentedParameterHelper<Parameter::Defaulted,
                                                    bool,
                                                    parameter::Scalar,
                                                    parameter::Boolean>;
using RequiredBooleanParameter = parameter::DocumentedParameterHelper<Parameter::Required,
                                                            bool,
                                                            parameter::Scalar,
                                                            parameter::Boolean>;

/**
 * restore's and export-repository's node= (design.md §8.4): latest, trusted,
 * or a node number.
 */
struct NodeChoiceParser
{
    NodeChoice process(std::string_view const x) const
    {
        if (x == "latest")
            return { NodeChoice::Kind::latest };
        if (x == "trusted")
            return { NodeChoice::Kind::trusted };
        return { NodeChoice::Kind::number, Node{parameter::Integer<uint64_t>{}.process(x)} };
    }
};

std::string valueForm(NodeChoiceParser const &) { return "latest|trusted|<node>"; }

/**
 * A value whose parsing throws std::runtime_error, its check made an
 * argument error: refused, pointing to the page, before anything runs
 * (design.md §4.14).
 */
template <typename F>
auto asArgument(F &&parse)
{
    try
    {
        return parse();
    } catch (argument_error const &)
    {
        throw;
    } catch (std::runtime_error const &e)
    {
        throw argument_error(e.what());
    }
}

/** list-nodes' show= (design.md §8.3). */
struct ShowParser
{
    ListNodesShow process(std::string_view const x) const
    {
        if (x == "trusted")
            return ListNodesShow::trusted;
        if (x == "quarantined")
            return ListNodesShow::quarantined;
        if (x == "all")
            return ListNodesShow::all;
        throw argument_error("show must be trusted, quarantined or all, not " + std::string(x));
    }
};

std::string valueForm(ShowParser const &) { return "trusted|quarantined|all"; }

/** A slot's fingerprint (cryptographic-design.md §2). */
struct FingerprintParser
{
    Fingerprint process(std::string_view const x) const
    { return asArgument([&] { return Fingerprint::parse(x); }); }
};

std::string valueForm(FingerprintParser const &) { return "<fingerprint>"; }

/** opslimit=, after Integer: Argon2id's passes, 1 to 255 (cryptographic-design.md §2). */
struct Passes
{
    uint8_t process(uint64_t const x) const
    {
        if (x < 1 || x > 255)
            throw argument_error("opslimit=" + std::to_string(x) + ": passes are 1 to 255");
        return static_cast<uint8_t>(x);
    }
};

std::string valueForm(Passes const &) { return "<number>"; }

/** memlimit=: as a sheet's memory byte (keys::parseMemlimit()). */
struct Memlimit
{
    uint8_t process(std::string_view const x) const
    { return asArgument([&] { return keys::parseMemlimit(x); }); }
};

std::string valueForm(Memlimit const &) { return "<bytes>"; }

/** date=: YYYY-MM-DD, as days since 1970-01-01 (parseDate()). */
struct Date
{
    uint32_t process(std::string_view const x) const
    { return asArgument([&] { return parseDate(x); }); }
};

std::string valueForm(Date const &) { return "<YYYY-MM-DD>"; }

/**
 * A descriptor number or a file (cryptographic-design.md §3). A number is
 * copied, close-on-exec, when the command line is parsed, not adopted: one
 * that is not open is refused there, the caller's descriptor is left as it
 * was, and the copy cannot be a descriptor that diffmonger opens later (the
 * repository's lock, say).
 */
struct FdOrFile
{
    FdOwner process(std::string_view scalar) const
    {
        std::string_view const prefix = "file://";
        int fd;
        auto const r = std::from_chars(scalar.begin(), scalar.end(), fd);
        if ((r.ec == std::errc{}) && (r.ptr == scalar.end()))
            try
            {
                return FdOwner::dup_close_on_exec(fd);
            } catch (std::system_error const &e)
            {
                throw argument_error("descriptor " + std::string(scalar) + " is not open ("
                                     + e.code().message() + ")");
            }
        else if (scalar.starts_with(prefix))
        {
            std::filesystem::path const path(scalar.substr(prefix.length()));
            return FdOwner::from_syscall(open(path.native().c_str(), O_RDONLY | O_CLOEXEC),
                                         "open", path.native().c_str());
        } else
            throw argument_error(std::string(scalar) + " is neither a descriptor's number nor "
                                 "file://<path>");
    }
};

std::string valueForm(FdOrFile const &) { return "<fd>|file://<path>"; }

using OptionalFdOrFile = parameter::DocumentedParameterHelper<Parameter::Optional,
                                                    FdOwner,
                                                    parameter::Scalar,
                                                    FdOrFile>;

/** A node number, of the util/ commands. */
using RequiredNode = parameter::DocumentedParameterHelper<Parameter::Required,
                                                uint64_t,
                                                parameter::Scalar,
                                                parameter::Integer<uint64_t>>;

using OptionalFingerprint = parameter::DocumentedParameterHelper<Parameter::Optional, Fingerprint,
                                                       parameter::Scalar, FingerprintParser>;

using OptionalNodeParameter = parameter::DocumentedParameterHelper<Parameter::Optional,
                                                         NodeChoice,
                                                         parameter::Scalar,
                                                         NodeChoiceParser>;

using OptionalExistingFileParameter = parameter::DocumentedParameterHelper<Parameter::Optional,
                                                                 std::filesystem::path,
                                                                 parameter::Scalar,
                                                                 parameter::ExistingFile>;

using RequiredExistingFileParameter = parameter::DocumentedParameterHelper<Parameter::Required,
                                                                 std::filesystem::path,
                                                                 parameter::Scalar,
                                                                 parameter::ExistingFile>;

using OptionalPathParameter = parameter::DocumentedParameterHelper<Parameter::Optional,
                                                         std::filesystem::path,
                                                         parameter::Scalar,
                                                         parameter::Path>;

using OptionalStringParameter = parameter::DocumentedParameterHelper<Parameter::Optional,
                                                           std::string,
                                                           parameter::Scalar>;

/** A command to run, given or not (cmd=, additional-passphrase-cmd=, …). */
using OptionalCommandParameter = CommandParameter<Parameter::Optional>;

/**
 * How a command may use the repository it opens (design.md §4.1): reading
 * takes nolock=true or nolock=even-when-writing, writing only the second.
 */
using Access = RepositoryStructure::Access;

/** The values of nolock= (design.md §4.1). */
enum class NoLock
{
    reading,         // nolock=true: only a command that never changes the repository
    evenWhenWriting  // nolock=even-when-writing: any command, saying so
};

/**
 * nolock='s values for a command of the access given: on one that may
 * change the repository, true is refused here, before anything runs, so
 * that nolock=true copied from a restore procedure into a scheduled
 * snapshot never quietly works (design.md §4.1).
 */
struct NoLockParser
{
    Access access;
    std::string command;

    NoLock process(std::string_view const x) const
    {
        if (x == "even-when-writing")
            return NoLock::evenWhenWriting;
        if (x == "true" && access == Access::reading)
            return NoLock::reading;
        if (x == "true")
            throw argument_error(parser::assigned("nolock", "true") + " is only for the commands "
                                 "that never change the repository, and " + command + " may "
                                 "change it: that takes "
                                 + parser::assigned("nolock", "even-when-writing")
                                 + ". Nothing was changed.");
        throw argument_error(std::string("nolock must be ")
                             + (access == Access::reading ? "true or even-when-writing"
                                                          : "even-when-writing")
                             + ", not \"" + std::string(x) + "\"");
    }
};

std::string valueForm(NoLockParser const &parser)
{
    return parser.access == Access::reading ? "true|even-when-writing" : "even-when-writing";
}

using OptionalNoLockParameter = parameter::DocumentedParameterHelper<Parameter::Optional,
                                                           NoLock,
                                                           parameter::Scalar,
                                                           NoLockParser>;

/**
 * The parameters that give a passphrase (cryptographic-design.md §3), with
 * the prefix "" (the slot the command reads) or "new-" (the slot it makes,
 * and the one check-passphrase-against checks).
 */
struct PassphraseParameters
{
    std::string prefix;
    OptionalFdOrFile &typedFd;
    OptionalFdOrFile &additionalFd;
    OptionalCommandParameter additionalCmd;

    PassphraseParameters(Command &command, std::string const &prefix, Roff const &of)
        : prefix(prefix),
          typedFd(command.emplaceParameter<OptionalFdOrFile>(
              prefix + "passphrase-fd",
              "The typed part of the passphrase of " + of + ", read from this fd or file, "
              "byte for byte (a trailing newline is part of it), instead of typed.")),
          additionalFd(command.emplaceParameter<OptionalFdOrFile>(
              prefix + "additional-passphrase-fd",
              "A static additional part of the passphrase of " + of + " (a key file, "
              "say), read from this fd or file, byte for byte.")),
          additionalCmd(
              command, prefix + "additional-passphrase-cmd",
              "A command giving the additional part of the passphrase of " + of + ", "
              "for example from a smartcard: it is given the key slot's 32-byte challenge "
              "on standard input, and its standard output (at most 64 KiB) is the "
              "additional part. Its standard error is passed through. Not with "
              + param(additionalFd) + ".")
    {}

    /** Refuses both additional parts, which PassphraseSource cannot hold. */
    PassphraseSource get()
    {
        PassphraseSource out{.typedFd = std::move(typedFd.get()), .additional = {}};
        auto &fd = additionalFd.get();
        auto cmd = additionalCmd.get();
        if (fd && cmd)
            throw std::runtime_error("Give " + prefix + "additional-passphrase-fd or "
                                     + prefix + "additional-passphrase-cmd, not both");
        if (fd)
            out.additional = std::move(*fd);
        else if (cmd)
            out.additional = std::move(cmd);
        return out;
    }
};

/** The parameters of a command that makes a slot (cryptographic-design.md §3). */
struct NewSlotParameters
{
    using RequiredString = parameter::DocumentedParameterHelper<Parameter::Required, std::string,
                                                      parameter::Scalar>;
    using DefaultedString = parameter::DocumentedParameterHelper<Parameter::Defaulted, std::string,
                                                       parameter::Scalar>;
    using OptionalDate = parameter::DocumentedParameterHelper<Parameter::Optional, uint32_t,
                                                    parameter::Scalar, Date>;
    using Opslimit = parameter::DocumentedParameterHelper<Parameter::Defaulted, uint8_t,
                                                parameter::Scalar,
                                                parameter::Integer<uint64_t>, Passes>;
    using MemlimitParameter = parameter::DocumentedParameterHelper<Parameter::Defaulted, uint8_t,
                                                         parameter::Scalar, Memlimit>;

    RequiredString &name;
    DefaultedString &comment;
    OptionalDate &date;
    OptionalPathParameter &copy;
    Opslimit &opslimit;
    MemlimitParameter &memlimit;
    OptionalExistingFileParameter &checkPassphraseAgainst;
    PassphraseParameters passphrase;

    explicit NewSlotParameters(Command &command)
        : name(command.emplaceParameter<RequiredString>(
              "name", "The new slot's name: 1 to 64 bytes of a-z 0-9 . _ -, a label.")),
          comment(command.emplaceParameter<DefaultedString>(
              Parameter::Defaulted{{""}}, "comment",
              "The new slot's comment: at most 255 bytes of printable ASCII.")),
          date(command.emplaceParameter<OptionalDate>(
              "date", "The day the slot is made, YYYY-MM-DD; by default today (UTC).")),
          copy(command.emplaceParameter<OptionalPathParameter>(
              "keyslot-copy", "A file to write a copy of the new slot to, for keeping "
              "outside any repository: with its passphrase, it opens every copy of the "
              "repository (given as " + bold("restore") + "'s " + bold("keyslot\\-file")
              + "). It must not exist.")),
          opslimit(command.emplaceParameter<Opslimit>(
              Parameter::Defaulted{{std::to_string(keys::defaultLimits.opslimit)}},
              "opslimit", "Argon2id's passes for the new slot, 1 to 255.")),
          memlimit(command.emplaceParameter<MemlimitParameter>(
              Parameter::Defaulted{{"1G"}}, "memlimit",
              "Argon2id's memory for the new slot, in bytes, optionally followed by K, M, "
              "G or T (powers of 1024). A value a slot cannot hold is refused, with the "
              "nearest values.")),
          checkPassphraseAgainst(command.emplaceParameter<OptionalExistingFileParameter>(
              "check-passphrase-against",
              "A key slot file that the new passphrase must open; it is then entered "
              "once. Nothing else is taken from it.")),
          passphrase(command, "new-", "the new slot")
    {}

    NewSlotParams get()
    {
        return NewSlotParams{
            .name = name.get(),
            .comment = comment.get(),
            .date = date.get().value_or(today()),
            .limits = {opslimit.get(), memlimit.get()},
            .copy = copy.get(),
            .checkPassphraseAgainst = checkPassphraseAgainst.get(),
            .passphrase = passphrase.get()};
    }
};

/**
 * How restore and export-repository find the repository secret
 * (cryptographic-design.md §5.3): keyslot-file=, and the passphrase.
 */
struct SecretParameters
{
    OptionalExistingFileParameter &keyslotFile;
    PassphraseParameters passphrase;

    explicit SecretParameters(Command &command)
        : keyslotFile(command.emplaceParameter<OptionalExistingFileParameter>(
              "keyslot-file",
              "A key slot file, kept outside the repository, that the passphrase "
              "opens. By default the passphrase is tried on each live slot.")),
          passphrase(command, "", "the key slot")
    {}

    /** The secret, with encryption; none, and nothing asked, without. */
    std::optional<keys::RepositorySecret> find(RepositoryStructure const &repository,
                                               RepositoryParams const &params)
    {
        if (!params.encryption)
            return std::nullopt;
        return findRepositorySecret(repository, keyslotFile.get(), passphrase.get());
    }
};

/**
 * The repository key on init's standard input (cryptographic-design.md
 * §5.1): read to the end, and refused, before anything is created, if it
 * does not parse or its slot is not valid under its public keys. Refuses a
 * terminal.
 */
RepositoryKey readRepositoryKey()
{
    // The largest: the public keys, then the largest slot, and the checksum
    // ({concept:file-checksum}).
    auto const bytes = readStandardInput(
        PublicKeys::encodedSize + KeySlot::maxEncodedSize + fileChecksumSize,
        "init: encryption is enabled, and standard input is a terminal: give it the "
        "repository key made by create-repository-key (or init with encryption=false)",
        "init: standard input holds more than any repository key");

    RepositoryKey key;
    try
    {
        key = serialisation::decodeExactly<RepositoryKey>(withoutChecksum(bytes));
    } catch (std::runtime_error const &e)
    {
        throw std::runtime_error(
            std::string("init: standard input does not hold a repository key made by "
                        "create-repository-key (") + e.what() + "); nothing was created");
    }
    if (!keys::validRepositoryKey(key))
        throw std::runtime_error("init: the repository key's slot is not valid under its public "
                                 "keys; nothing was created");
    return key;
}

/**
 * A duration: a non-negative decimal integer and a unit, s, m, h, d or w
 * (design.md §3.5). Refused, rather than overflowing, if it does not fit in
 * the signed 64-bit count of nanoseconds that discovery works in (about 292
 * years).
 */
struct Duration
{
    std::chrono::nanoseconds process(std::string_view const x) const
    {
        auto const refuse = [&](std::string const &why)
        {
            return argument_error("invalid duration \"" + std::string(x) + "\": " + why);
        };

        if (x.empty())
            throw refuse("empty");

        int64_t seconds_per_unit;
        switch (x.back())
        {
        case 's': seconds_per_unit = 1; break;
        case 'm': seconds_per_unit = 60; break;
        case 'h': seconds_per_unit = 60*60; break;
        case 'd': seconds_per_unit = 60*60*24; break;
        case 'w': seconds_per_unit = 60*60*24*7; break;
        default: throw refuse("it does not end in s, m, h, d or w");
        }

        auto const digits = x.substr(0, x.size() - 1);
        uint64_t value;
        auto const r = std::from_chars(digits.data(), digits.data() + digits.size(), value);
        if (digits.empty() || r.ec != std::errc{} || r.ptr != digits.data() + digits.size())
            throw refuse("its number is not a non-negative decimal integer");

        using ns = std::chrono::nanoseconds;
        auto const per_unit = ns(std::chrono::seconds(seconds_per_unit)).count();
        if (value > static_cast<uint64_t>(std::numeric_limits<ns::rep>::max()/per_unit))
            throw refuse("it is longer than about 292 years");

        return ns(static_cast<ns::rep>(value)*per_unit);
    }
};

std::string valueForm(Duration const &) { return "<duration>"; }

Roff valueExplanation(Duration const &)
{
    return "A duration is a non-negative integer followed by s, m, h, d or w "
        "(seconds, minutes, hours, days or weeks), at most about 292 years.";
}

/**
 * The parameters of init-mirror, which set-mirror-config takes too, and with
 * which receive parses mirror-config (design.md §3.5, §8.7, §8.11).
 */
struct MirrorConfigParameters
{
    using RequiredDuration = parameter::DocumentedParameterHelper<Parameter::Required,
                                                        std::chrono::nanoseconds,
                                                        parameter::Scalar,
                                                        Duration>;
    RequiredDuration &minDurationBetweenSnapshots;

    explicit MirrorConfigParameters(Command &command)
        : minDurationBetweenSnapshots(command.emplaceParameter<RequiredDuration>(
              "min-duration-between-snapshots",
              "The quarantine rate: the mirror trusts the nodes it receives no faster than "
              "one node number per this duration, so that a compromised source cannot "
              "hasten the pruning of older nodes by sending many. At most the real "
              "interval between snapshots. No default."))
    {}
};

/**
 * The quarantine rate in mirror-config (design.md §3.5): its arguments
 * parsed with init-mirror's parameter definitions, so the file accepts
 * exactly what the command accepts. Throws, naming the file, if the grammar
 * identifier is not this build's or the arguments do not parse.
 */
std::chrono::nanoseconds quarantineRate(MirrorConfig const &mirrorConfig)
{
    struct InitMirrorArguments final : RootCommand
    {
        MirrorConfigParameters parameters{*this};
        InitMirrorArguments() : RootCommand("init-mirror") {}
        void execute() override {}
    };

    // Only the current grammar has parameters for mirror-config: an older
    // one would keep its own.
    if (mirrorConfig.grammar != grammar)
        throw std::runtime_error("mirror-config is written in an argument grammar this "
                                 "diffmonger does not know. Nothing was changed.");
    InitMirrorArguments command;
    try
    {
        Parser::parse(&command,
                      std::vector<std::string_view>(mirrorConfig.arguments.begin(),
                                                    mirrorConfig.arguments.end()));
    } catch (std::runtime_error const &e)
    {
        throw std::runtime_error(std::string("mirror-config does not parse (") + e.what()
                                 + "). Nothing was changed.");
    }
    return command.parameters.minDurationBetweenSnapshots.get();
}

/** The core's parameters of init, of grammar (design.md §3.1). */
struct CoreInitParameters
{
    BooleanParameter &encryption;

    // Defined after Main, whose commands its documentation names.
    explicit CoreInitParameters(Command &command);

    RepositoryParams get() const { return {.encryption = encryption.get()}; }
};

/**
 * init's parameters (design.md §3.1, §8.6): the core's and the build's
 * driver's, declared together on init, and on the command that parses
 * initargs, so that both accept exactly the same arguments. A name in both
 * throws when the command is built.
 */
struct InitParameters
{
    CoreInitParameters core;
    driver::InitParameters driver;

    explicit InitParameters(Command &command) : core(command), driver(command) {}
};

/** What initargs give: the core's parameters, and the driver's. */
struct InitValues
{
    RepositoryParams core;
    driver::InitParams driver;
};

/**
 * initargs parsed (design.md §3.1): as if given to init, with the
 * parameters of the grammars they name, so they depend on init's
 * parameters alone; R, which init does not store, is not among them. Only the
 * current grammars have parameters; when one changes, its earlier
 * parameters are kept and chosen here by its identifier. Throws
 * std::runtime_error if either grammar is not one this build knows, or the
 * arguments do not parse.
 */
InitValues parseInitArgs(InitArgs const &initArgs)
{
    if (initArgs.grammar != grammar)
        throw std::runtime_error("initargs are written in an argument grammar this "
                                 "diffmonger does not know");
    if (initArgs.driverGrammar != driver::grammar)
        throw std::runtime_error("initargs are written in a grammar of the "
                                 + std::string(driver::identity.name)
                                 + " driver's parameters that this diffmonger does not know");

    struct InitArguments final : RootCommand
    {
        InitParameters parameters{*this};
        InitArguments() : RootCommand("init") {}
        void execute() override {}
    } command;
    // What does not parse is the repository's, not the command line's: not
    // an argument error, whose message would point to the command's help.
    try
    {
        Parser::parse(&command,
                      std::vector<std::string_view>(initArgs.arguments.begin(),
                                                    initArgs.arguments.end()));
    } catch (std::runtime_error const &e)
    {
        throw std::runtime_error(std::string("initargs do not parse (") + e.what() + ")");
    }
    return {command.parameters.core.get(), command.parameters.driver.get()};
}

OptionalCommandParameter outputCommand(Command &command, Roff const &what, Roff const &reader)
{
    return {command, "cmd",
            "A command to give " + what + " to on its standard input, in place of standard "
            "output: typically " + reader + " on the source. Its standard output and error "
            "are passed through."};
}


/**
 * nolock= of a command that takes the repository's lock, and the opening
 * of the repository with it (design.md §4.1, §4.14).
 */
struct LockParameter
{
    OptionalNoLockParameter &nolock;
    std::string command;
    Access access;

    LockParameter(Command &command, Access const access)
        : nolock(command.emplaceParameter<OptionalNoLockParameter>(
              Parameter::Optional{}, "nolock",
              "Take no lock on the repository, for one on storage where the lock fails "
              "(a repository that can only be read is locked like any other). It asserts "
              "that nothing "
              "else uses the repository meanwhile: two commands changing it at once can "
              "destroy it. "
              + (access == Access::reading
                 ? bold("true") + " or " + bold("even\\-when\\-writing") + ": this command never "
                   "changes the repository."
                 : bold("even\\-when\\-writing") + " only, since this command may change the "
                   "repository; it then says so on standard error."),
              std::tuple{parameter::Scalar{}, NoLockParser{access, command.name}})),
          command(command.name),
          access(access)
    {}

    /**
     * Opens the repository at path, taking its lock unless nolock was given
     * (design.md §4.1); with nolock=even-when-writing, says so first. A
     * command that has to wait for the lock says so, and only then.
     */
    RepositoryStructure open(
        std::filesystem::path const &path,
        RepositoryStructure::OpenFor const openFor = RepositoryStructure::OpenFor::ordinaryCommand)
        const
    {
        auto const &value = nolock.get();
        if (value == NoLock::evenWhenWriting)
            std::cerr << command << ": warning: running without the repository's lock ("
                      << parser::assigned("nolock", "even-when-writing") << "); nothing else "
                      "may use the repository meanwhile, or it can be destroyed\n";
        return RepositoryStructure(
            path, access, openFor,
            value ? RepositoryStructure::Locking::nolock : RepositoryStructure::Locking::lock,
            [&]
            {
                std::cerr << command << ": waiting for the lock of " << path.native()
                          << ". Another " << programName() << " command holds it, or a "
                          "backend command that one left running.\n";
            });
    }
};

using RepositoryPath = parameter::DocumentedParameterHelper<Parameter::Defaulted, std::filesystem::path,
                                                  parameter::Scalar, parameter::Path>;
using NewRepositoryPath = parameter::DocumentedParameterHelper<Parameter::Required, std::filesystem::path,
                                                     parameter::Scalar, parameter::Path>;

/**
 * R= and nolock= of a command that opens an existing repository (design.md
 * §4.14): R the current directory by default.
 */
struct RepositoryParameters
{
    RepositoryPath &path;
    LockParameter lock;

    // Defined after Main, whose commands its documentation names.
    RepositoryParameters(Command &command, Access access);

    RepositoryStructure open(
        RepositoryStructure::OpenFor const openFor = RepositoryStructure::OpenFor::ordinaryCommand)
        const
    {
        return lock.open(path.get(), openFor);
    }
};

/**
 * Shows a page's roff through man (design.md §4.14): man -l /dev/stdin, the
 * roff on its standard input, lays it out at the terminal's width, in bold
 * where the roff says, and shows it through the user's pager. Returns whether
 * man succeeded; false too if it cannot be started. While it runs, SIGINT
 * and SIGQUIT are ignored: an interrupt typed at the terminal is man's and
 * its pager's to handle, not a reason for diffmonger to die under them, as
 * system(3) does; man is started with the dispositions as they were. man's
 * not reading the whole page is no failure.
 */
bool showThroughMan(std::string_view const roff)
{
    // Declared before the pipe, so that on any exit the pipe's ends are closed
    // before man is waited for.
    PidOwner man;
    auto pipe = FdPipePair::create(O_CLOEXEC);
    try
    {
        man = systemvp3(*ExternalCommand::local({"man", "-l", "/dev/stdin"}),
                        std::move(pipe.read_end));
    } catch (std::system_error const &)
    {
        return false;
    }

    struct sigaction ignore{}, oldInt{}, oldQuit{};
    ignore.sa_handler = SIG_IGN;
    ::sigemptyset(&ignore.sa_mask);
    ::sigaction(SIGINT, &ignore, &oldInt);
    ::sigaction(SIGQUIT, &ignore, &oldQuit);
    struct Restore
    {
        struct sigaction const &oldInt, &oldQuit;
        ~Restore()
        {
            ::sigaction(SIGINT, &oldInt, nullptr);
            ::sigaction(SIGQUIT, &oldQuit, nullptr);
        }
    } const restore{oldInt, oldQuit};

    try
    {
        ioutil::write(pipe.write_end, std::as_bytes(std::span(roff)));
    } catch (std::system_error const &e)
    {
        if (e.code() != std::errc::broken_pipe)
            throw;
    }
    pipe.write_end.reset();
    int const status = man.wait();
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

/**
 * ignore-version-failure= of snapshot and snapshot-import (design.md §8.1,
 * {concept:backend-version}).
 */
struct IgnoreVersionFailure
{
    BooleanParameter &parameter;

    explicit IgnoreVersionFailure(Command &command)
        : parameter(command.emplaceParameter<BooleanParameter>(
              Parameter::Defaulted{{"false"}}, "ignore-version-failure",
              "Each node records what the backend says of its own version, asked before "
              "anything is changed. If true, a backend that cannot say does not stop the "
              "command: the node records what was collected, and the failure."))
    {}

    bool get() const { return parameter.get(); }
};

struct Main : DocumentedRootCommand
{
    /**
     * The status run() returns and main() exits with (design.md §4.5). Every
     * command that ends without throwing sets it; a failure is thrown, and
     * main() exits 1 instead. It starts as the status of an abort, so that a
     * command that returns without setting it shows as the bug it is.
     */
    int exitStatus = 128 + SIGABRT;

    void setExitStatus(ExitStatus const status) { exitStatus = static_cast<int>(status); }
    void setExitStatus(int const status) { exitStatus = status; }

    // Help, asked of any command, ends here (design.md §4.14): at a terminal,
    // the page's roff through man; off a terminal, or if man fails, the page
    // as rendered when building, on standard output; and success. The roots
    // that parse initargs and mirror-config keep the default, which refuses
    // it.
    void showHelp(Command const &asked) override
    {
        auto const page = documenter::page(asked);
        std::string_view const text = pages::rendered(documenter::pageName(page));
        always_assert(!text.empty(), "showHelp(): every page is rendered when building");
        if (!::isatty(STDOUT_FILENO) || !showThroughMan(documenter::renderMan(page)))
            std::cout << text;
        setExitStatus(ExitStatus::SUCCESS);
    }

    Roff getSelfDocumentation() const override
    {
        return "Keeps snapshots of a dataset as the nodes of a repository, mirrors them to "
            "other repositories, which trust what they receive no faster than a rate they "
            "set, and restores them. A command is required.";
    }

    Roff getSummary() const override { return Roff::escape(driver::summary); }

    // The top-level page (design.md §4.14): the generated one, with the
    // commands in groups of its own, named by their types.
    documenter::Page page(documenter::Page generated) const override
    {
        generated.commands = documenter::commandList(*this, {
            group<Init, Snapshot, ListNodes, Restore, ShowInit, Verify, DumpBackendVersions,
                  ExportRepository, SnapshotImport, TrustAllAndPrune, Discard>("the repository"),
            group<InitMirror, Send, Receive, SetMirrorConfig, ShowMirrorConfig>("mirroring"),
            group<CreateRepositoryKey, CreateKeyslot, CreateRetirementToken, ImportKeyslot,
                  ListKeyslots, VerifyKeyslot, DumpKeyslot, RetireKeyslot>("keys"),
            group<AliveAfter, FenwickPath, Prune, TimeOfDemise>("utilities")});
        return generated;
    }

    /** The whole command line, argv[0] included. */
    std::vector<std::string> const commandLine;

    /**
     * The arguments that command, run, was given, as typed, less those of
     * the parameters given, which the parser's filter drops (design.md
     * §3.1, §3.5).
     */
    std::vector<std::string> argumentsOf(Command const &command,
                                         std::initializer_list<Parameter const *> drop) const
    {
        std::vector<std::vector<std::string_view>> paths;
        for (auto const *const parameter: drop)
        {
            paths.push_back(command.path());
            paths.back().push_back(parameter->name);
        }
        std::vector<std::string_view> const args(commandLine.begin() + 1, commandLine.end());
        auto out = Parser::filter(*this, args, paths);
        // The top level has no parameters: the command's name comes first.
        always_assert(!out.empty() && out.front() == command.name,
                      "argumentsOf(): the command line begins with the command run");
        out.erase(out.begin());
        return out;
    }

    struct Init final : DocumentedSubCommand<Main>
    {
        static constexpr std::string_view commandName = "init";

        using DocumentedSubCommand::DocumentedSubCommand;

        NewRepositoryPath &repositoryPath = emplaceParameter<NewRepositoryPath>(
            "R", "The repository to make: a directory that must not exist, in one that does.");
        InitParameters parameters{*this};

        void execute() override
        {
            Main &main = getParent();

            // Before anything is created (cryptographic-design.md §5.1).
            std::optional<RepositoryKey> const key = parameters.core.encryption.get()
                ? readRepositoryKey() : std::optional<RepositoryKey>{};

            // The arguments given to init, and nothing before them, after
            // the grammars they are written in (design.md §3.1); the driver
            // is the build's, recorded in diffmonger-version (§4.14).
            RepositoryStructure::createRepository(
                repositoryPath.get(),
                InitArgs{grammar, driver::grammar, main.argumentsOf(*this, {&repositoryPath})},
                key ? &*key : nullptr);
            main.setExitStatus(ExitStatus::SUCCESS);
        }

        Roff getSelfDocumentation() const override
        {
            return "Create a repository at " + param(repositoryPath) + ", which must "
                "not exist: " + ref<Init>() + " makes the directory itself, and its parent "
                "must exist. The arguments given are kept in " + italic("initargs") + " for "
                "the repository's lifetime; " + ref<ShowInit>() + " prints them. To change "
                "them, export into a new repository (" + ref<ExportRepository>() + "). With "
                + param(parameters.core.encryption) + ", " + ref<Init>() + " reads on standard "
                "input the repository key that " + ref<CreateRepositoryKey>() + " wrote.";
        }

        Roff getSummary() const override
        { return "create a repository, a source, at " + param(repositoryPath); }
    };

    struct ShowInit final : DocumentedSubCommand<Main>
    {
        static constexpr std::string_view commandName = "show-init";

        RepositoryParameters repositoryParameters{*this, Access::reading};
        BooleanParameter &nullsep = emplaceParameter<BooleanParameter>(
            Parameter::Defaulted{{"false"}},
            "nullsep",
            "If true, print only the arguments, each followed by a NUL byte, for scripts. "
            "If false, print the command line that made the repository, each argument "
            "quoted for bash.");

        void execute() override
        {
            ShowInitParams params = {
                .nullsep = nullsep.get()
            };

            diffmonger::show_init(repositoryParameters.open(), params);
            getParent().setExitStatus(ExitStatus::SUCCESS);
        }

        Roff getSelfDocumentation() const override
        {
            return "Print the arguments that " + ref<Init>() + " was given, as "
                + italic("initargs") + " keeps them, without parsing them: by default as the "
                "command line that made the repository. Changes nothing. Needs bash, which "
                "quotes them.";
        }

        Roff getSummary() const override
        { return "print the " + ref<Init>() + " command that made the repository"; }

        using DocumentedSubCommand::DocumentedSubCommand;
    };


    struct InitMirror final : DocumentedSubCommand<Main>
    {
        static constexpr std::string_view commandName = "init-mirror";

        using DocumentedSubCommand::DocumentedSubCommand;

        NewRepositoryPath &repositoryPath = emplaceParameter<NewRepositoryPath>(
            "R", "The mirror to make: a directory that must not exist, in one that does.");
        MirrorConfigParameters mirrorConfig{*this};

        void execute() override
        {
            // The arguments, checked by parsing, are stored as given, less R
            // (design.md §3.5, §8.7).
            RepositoryStructure::createMirror(
                repositoryPath.get(),
                MirrorConfig{grammar, getParent().argumentsOf(*this, {&repositoryPath})});
            getParent().setExitStatus(ExitStatus::SUCCESS);
        }

        Roff getSelfDocumentation() const override
        {
            return "Create an empty mirror at " + param(repositoryPath) + ", which "
                "must not exist. It is filled by " + ref<Receive>() + ", and is tied to the "
                "source its first " + ref<Receive>() + " comes from. Its parameters are kept in "
                + italic("mirror\\-config") + ", which " + ref<SetMirrorConfig>()
                + " replaces.";
        }

        Roff getSummary() const override
        { return "create an empty mirror at " + param(repositoryPath); }
    };

    struct SetMirrorConfig final : DocumentedSubCommand<Main>
    {
        static constexpr std::string_view commandName = "set-mirror-config";

        using DocumentedSubCommand::DocumentedSubCommand;

        RepositoryParameters repositoryParameters{*this, Access::writing};
        MirrorConfigParameters mirrorConfig{*this};

        void execute() override
        {
            RepositoryStructure repository = repositoryParameters.open();
            // As given, less R and nolock (design.md §3.5).
            set_mirror_config(repository,
                              MirrorConfig{grammar, getParent().argumentsOf(
                                  *this, {&repositoryParameters.path,
                                          &repositoryParameters.lock.nolock})});
            getParent().setExitStatus(ExitStatus::SUCCESS);
        }

        Roff getSelfDocumentation() const override
        {
            return "Replace a mirror's configuration with the parameters given, which are "
                + ref<InitMirror>() + "'s; nothing is kept from the old one. The next "
                + ref<Receive>() + " uses it.";
        }

        Roff getSummary() const override
        { return "replace a mirror's configuration"; }
    };

    struct ShowMirrorConfig final : DocumentedSubCommand<Main>
    {
        static constexpr std::string_view commandName = "show-mirror-config";

        RepositoryParameters repositoryParameters{*this, Access::reading};
        using DocumentedSubCommand::DocumentedSubCommand;

        BooleanParameter &nullsep = emplaceParameter<BooleanParameter>(
            Parameter::Defaulted{{"false"}},
            "nullsep",
            "If true, print only the arguments, each followed by a NUL byte, for scripts. "
            "If false, print the " + ref<InitMirror>() + " command line that would make a "
            "mirror like this one, each argument quoted for bash.");

        void execute() override
        {
            show_mirror_config(repositoryParameters.open(), nullsep.get());
            getParent().setExitStatus(ExitStatus::SUCCESS);
        }

        Roff getSelfDocumentation() const override
        {
            return "Print a mirror's configuration, as kept in " + italic("mirror\\-config")
                + ", without parsing it: by default as the " + ref<InitMirror>() + " command "
                "that would make a mirror like it. Changes nothing. Needs bash, which quotes "
                "it.";
        }

        Roff getSummary() const override
        { return "print a mirror's configuration"; }
    };

    struct CreateRepositoryKey final : DocumentedSubCommand<Main>
    {
        static constexpr std::string_view commandName = "create-repository-key";

        using DocumentedSubCommand::DocumentedSubCommand;

        NewSlotParameters newSlot{*this};
        OptionalCommandParameter cmd = outputCommand(*this, "the repository key", ref<Init>());

        void execute() override
        {
            create_repository_key(newSlot.get(), cmd.get().get());
            getParent().setExitStatus(ExitStatus::SUCCESS);
        }

        Roff getSelfDocumentation() const override
        {
            return "Make a new repository key, which is the repository secret and the public "
                "keys made from it, and write it, for " + ref<Init>() + ", to standard output "
                "or to " + param(cmd) + ". The secret is written encrypted, in the "
                "repository's first key slot, under a new passphrase. Run it on a trusted "
                "machine; it changes no repository. The passphrase is never typed on the machine "
                "that takes snapshots.";
        }

        Roff getSummary() const override
        { return "make a repository key, for " + ref<Init>(); }
    };

    struct CreateKeyslot final : DocumentedSubCommand<Main>
    {
        static constexpr std::string_view commandName = "create-keyslot";

        using DocumentedSubCommand::DocumentedSubCommand;

        RequiredExistingFileParameter &from = emplaceParameter<RequiredExistingFileParameter>(
            "from", "A key slot file of the repository, which the passphrase opens ("
            + ref<ListKeyslots>() + " shows each live slot's path).");
        PassphraseParameters fromPassphrase{*this, "", param(from)};
        NewSlotParameters newSlot{*this};
        OptionalCommandParameter cmd = outputCommand(*this, "the slot", ref<ImportKeyslot>());

        void execute() override
        {
            create_keyslot(from.get(), fromPassphrase.get(), newSlot.get(),
                           cmd.get().get());
            getParent().setExitStatus(ExitStatus::SUCCESS);
        }

        Roff getSelfDocumentation() const override
        {
            return "Make a new key slot for the repository secret in " + param(from) + ", under "
                "a new passphrase, and write it, for " + ref<ImportKeyslot>() + ", to standard "
                "output or to " + param(cmd) + ". The copy that " + param(newSlot.copy)
                + " keeps is the same file: with its passphrase it opens the repository "
                "whether or not the slot is ever imported. A key slot cannot be changed once "
                "made. Run it on a trusted machine; it changes no repository.";
        }

        Roff getSummary() const override
        { return "make another key slot for a repository secret"; }
    };

    struct CreateRetirementToken final : DocumentedSubCommand<Main>
    {
        static constexpr std::string_view commandName = "create-retirement-token";

        using DocumentedSubCommand::DocumentedSubCommand;

        RequiredExistingFileParameter &from = emplaceParameter<RequiredExistingFileParameter>(
            "from", "A key slot file of the repository, which the passphrase opens ("
            + ref<ListKeyslots>() + " shows each live slot's path).");
        OptionalExistingFileParameter &retire = emplaceParameter<OptionalExistingFileParameter>(
            "retire", "The key slot file of the slot to retire (from " + italic("keys/")
            + ", or from " + ref<DumpKeyslot>() + "), which is only hashed, not opened; by "
            "default " + param(from) + "'s own.");
        PassphraseParameters fromPassphrase{*this, "", param(from)};
        OptionalCommandParameter cmd = outputCommand(*this, "the token", ref<RetireKeyslot>());

        void execute() override
        {
            create_retirement_token(from.get(), fromPassphrase.get(), retire.get(),
                                    cmd.get().get());
            getParent().setExitStatus(ExitStatus::SUCCESS);
        }

        Roff getSelfDocumentation() const override
        {
            return "Write the 16-byte token that retires a key slot, for "
                + ref<RetireKeyslot>() + ", to standard output or to " + param(cmd) + ". Run it "
                "on a trusted machine; it changes no repository.";
        }

        Roff getSummary() const override
        { return "make the token that retires a key slot"; }
    };

    struct VerifyKeyslot final : DocumentedSubCommand<Main>
    {
        static constexpr std::string_view commandName = "verify-keyslot";

        using DocumentedSubCommand::DocumentedSubCommand;

        OptionalPathParameter &repositoryPath = emplaceParameter<OptionalPathParameter>(
            "R", "A repository, whose live slots are tried, and against which each secret is "
            "checked.");
        LockParameter lock{*this, Access::reading};
        OptionalExistingFileParameter &keyslotFile =
            emplaceParameter<OptionalExistingFileParameter>(
                "keyslot-file", "A key slot file to try the passphrase on.");
        OptionalFingerprint &fingerprint = emplaceParameter<OptionalFingerprint>(
            "fingerprint", "With " + param(repositoryPath) + ", the live slot to "
            "try the passphrase on; by default every live slot, as " + ref<Restore>()
            + " tries them.");
        PassphraseParameters passphrase{*this, "", "the slots tried"};

        void execute() override
        {
            // With R given, the repository is opened as a reading command
            // opens it (cryptographic-design.md §3).
            std::optional<RepositoryStructure> repository;
            if (repositoryPath.get())
                repository.emplace(lock.open(*repositoryPath.get()));

            getParent().setExitStatus(
                verify_keyslot(repository ? &*repository : nullptr, keyslotFile.get(),
                               fingerprint.get(), passphrase.get()));
        }

        Roff getSelfDocumentation() const override
        {
            Roff const r = param(repositoryPath);
            return "Say which key slots a passphrase opens: " + param(keyslotFile) + ", or, with "
                + r + ", the live slot " + param(fingerprint) + " names or every live slot; "
                "with " + r + ", also whether each secret is that repository's. Exits 0 if "
                "it opens every slot named, or, with none named, at least one. Changes "
                "nothing.";
        }

        Roff getSummary() const override
        { return "say which key slots a passphrase opens"; }
    };

    struct ImportKeyslot final : DocumentedSubCommand<Main>
    {
        static constexpr std::string_view commandName = "import-keyslot";

        RepositoryParameters repositoryParameters{*this, Access::writing};
        using DocumentedSubCommand::DocumentedSubCommand;

        void execute() override
        {
            import_keyslot([&] { return repositoryParameters.open(); });
            getParent().setExitStatus(ExitStatus::SUCCESS);
        }

        Roff getSelfDocumentation() const override
        {
            return "Add the key slot that " + ref<CreateKeyslot>() + " made, read on standard "
                "input, to the repository. Refused unless it is valid under "
                + italic("keys/public") + ", its fingerprint names no entry of "
                + italic("keys/") + ", and no live slot has its name. A key slot cannot "
                "be changed once made: its name, comment and date are signed.";
        }

        Roff getSummary() const override
        { return "add a key slot made by " + ref<CreateKeyslot>(); }
    };

    struct ListKeyslots final : DocumentedSubCommand<Main>
    {
        static constexpr std::string_view commandName = "list-keyslots";

        RepositoryParameters repositoryParameters{*this, Access::reading};
        using DocumentedSubCommand::DocumentedSubCommand;

        BooleanParameter &nullsep = emplaceParameter<BooleanParameter>(
            Parameter::Defaulted{{"false"}}, "nullsep",
            "If true, then each field is followed by a NUL byte, each record beginning with "
            "its kind (slot or tombstone), for scripts.");

        void execute() override
        {
            list_keyslots(repositoryParameters.open(), nullsep.get());
            getParent().setExitStatus(ExitStatus::SUCCESS);
        }

        Roff getSelfDocumentation() const override
        {
            return "List the live key slots, each with its fingerprint, path, name, comment, "
                "date, Argon2id limits and whether its signature verifies; then the "
                "tombstones. Changes nothing.";
        }

        Roff getSummary() const override
        { return "list the key slots and tombstones"; }
    };

    struct DumpKeyslot final : DocumentedSubCommand<Main>
    {
        static constexpr std::string_view commandName = "dump-keyslot";

        RepositoryParameters repositoryParameters{*this, Access::reading};
        using DocumentedSubCommand::DocumentedSubCommand;

        OptionalFingerprint &fingerprint = emplaceParameter<OptionalFingerprint>(
            "fingerprint", "The live slot to write, by its fingerprint ("
            + ref<ListKeyslots>() + " shows each slot's).");
        OptionalStringParameter &slotName = emplaceParameter<OptionalStringParameter>(
            "name", "The live slot to write, by its name. Refused if another "
            "live slot has that name, whether or not its signature verifies.");

        void execute() override
        {
            dump_keyslot(repositoryParameters.open(), fingerprint.get(), slotName.get());
            getParent().setExitStatus(ExitStatus::SUCCESS);
        }

        Roff getSelfDocumentation() const override
        {
            return "Write a copy of a live key slot to standard output, which must not be a "
                "terminal, for keeping outside any repository. The slot is given by "
                + param(fingerprint) + " or by " + param(slotName) + ": exactly one of them. "
                "Refuses a slot whose signature does not verify. Changes nothing.";
        }

        Roff getSummary() const override
        { return "write a copy of a live key slot to standard output"; }
    };

    struct RetireKeyslot final : DocumentedSubCommand<Main>
    {
        static constexpr std::string_view commandName = "retire-keyslot";

        RepositoryParameters repositoryParameters{*this, Access::writing};
        using DocumentedSubCommand::DocumentedSubCommand;

        OptionalFingerprint &fingerprint = emplaceParameter<OptionalFingerprint>(
            "fingerprint", "The slot the token must retire; refused if it retires another.");
        BooleanParameter &last = emplaceParameter<BooleanParameter>(
            Parameter::Defaulted{{"false"}}, "last",
            "If true, then the last live slot may be retired: the repository then opens "
            "only with a copy of a key slot kept elsewhere.");

        void execute() override
        {
            retire_keyslot([&] { return repositoryParameters.open(); },
                           fingerprint.get(),
                           last.get());
            getParent().setExitStatus(ExitStatus::SUCCESS);
        }

        Roff getSelfDocumentation() const override
        {
            return "Retire the live key slot that the token made by "
                + ref<CreateRetirementToken>() + ", read on standard input, retires, replacing "
                "the slot by its tombstone. Copies of the slot kept elsewhere are not retired "
                "and still open the repository: destroy them too. Refuses the last live slot "
                "unless " + param(last, "true") + ".";
        }

        Roff getSummary() const override
        { return "retire a key slot, replacing it by its tombstone"; }
    };

    struct Snapshot final : DocumentedSubCommand<Main>
    {
        static constexpr std::string_view commandName = "snapshot";

        RepositoryParameters repositoryParameters{*this, Access::writing};
        using DocumentedSubCommand::DocumentedSubCommand;

        driver::RunParameters driverParameters{*this};
        IgnoreVersionFailure ignoreVersionFailure{*this};

        void execute() override
        {
            // design.md §4.8: snapshot refuses a mirror.
            RepositoryStructure repository =
                repositoryParameters.open(RepositoryStructure::OpenFor::snapshot);
            auto const init = parseInitArgs(repository.getInitArgs());
            snapshot(repository, init.core, *driverParameters.create(init.driver),
                     ignoreVersionFailure.get());
            getParent().setExitStatus(ExitStatus::SUCCESS);
        }

        Roff getSelfDocumentation() const override
        {
            return "Take a snapshot of the dataset and store it as the repository's next node, "
                "then delete the nodes it makes dead. A snapshot that an interrupted run "
                "left is finished first. Refuses a mirror: a mirror gets nodes from "
                + ref<Receive>() + " alone.";
        }

        Roff getSummary() const override
        { return "store a snapshot of the dataset as the next node"; }
    };


    struct SnapshotImport final : DocumentedSubCommand<Main>
    {
        static constexpr std::string_view commandName = "snapshot-import";

        RepositoryParameters repositoryParameters{*this, Access::writing};
        using DocumentedSubCommand::DocumentedSubCommand;

        driver::RunParameters driverParameters{*this};

        OptionalCommandParameter afterInitialReceive{
            *this, "after-initial-receive",
            "Command to run once the first node is received, before it is stored: for "
            "example, to load the key that a dataset received raw needs before it can be "
            "sent otherwise. Run only by the import of the first node, with standard input "
            "from /dev/null; if it fails, the import fails. What it does is the user's."};

        IgnoreVersionFailure ignoreVersionFailure{*this};

        void execute() override
        {
            // design.md §4.6, §4.8: the one command that opens a repository
            // holding incomplete-repository; it refuses a mirror.
            RepositoryStructure repository =
                repositoryParameters.open(RepositoryStructure::OpenFor::snapshotImport);
            auto const init = parseInitArgs(repository.getInitArgs());
            snapshot_import(repository, init.core, *driverParameters.create(init.driver),
                            afterInitialReceive.get().get(), ignoreVersionFailure.get());
            getParent().setExitStatus(ExitStatus::SUCCESS);
        }

        Roff getSelfDocumentation() const override
        {
            return "Import one node that " + ref<ExportRepository>() + " sends on standard "
                "input: receive it into the dataset, under this repository's own snapshot "
                "name, and store it. The first node is received into a dataset that must not "
                "exist. Run by " + ref<ExportRepository>() + "'s " + bold("cmd") + ", never by "
                "hand.";
        }

        Roff getSummary() const override
        {
            return "import one node from " + ref<ExportRepository>() + "; run by its "
                + bold("cmd");
        }
    };


    struct Restore final : DocumentedSubCommand<Main>
    {
        static constexpr std::string_view commandName = "restore";

        RepositoryParameters repositoryParameters{*this, Access::reading};
        using DocumentedSubCommand::DocumentedSubCommand;

        driver::RunParameters driverParameters{*this};
        SecretParameters secretParameters{*this};

        OptionalNodeParameter &nodeParameter = emplaceParameter<OptionalNodeParameter>(
            "node",
            "Which node to restore: " + bold("latest") + ", the newest node that "
            + ref<ListNodes>() + " lists; " + bold("trusted") + ", the breadcrumb's head; or "
            "a node number. Without it, the breadcrumb's head, unless nodes are waiting "
            "above it: " + ref<Restore>() + " then fails, naming them, and asks for "
            + documenter::assigned("node", "latest") + " or "
            + documenter::assigned("node", "trusted") + ".");

        void execute() override
        {
            RepositoryStructure repository = repositoryParameters.open();
            auto const init = parseInitArgs(repository.getInitArgs());
            // Before the passphrase is asked for, so that a refusal comes
            // first (design.md §8.4): the node, and the driver's arguments.
            Node const node = choose_node(repository, nodeParameter.get());
            auto const backendDriver = driverParameters.create(init.driver);
            auto const secret = secretParameters.find(repository, init.core);
            RestoreParams const restoreParams = {
                .secret = secret ? &*secret : nullptr,
                .node = node
            };
            restore(repository, *backendDriver, restoreParams);
            getParent().setExitStatus(ExitStatus::SUCCESS);
        }

        Roff getSelfDocumentation() const override
        {
            return "Leave the dataset at the node chosen: each node of its Fenwick path, in "
                "increasing order, is skipped if the dataset holds its snapshot with the "
                "GUID recorded, and received otherwise; if nothing was received, the "
                "dataset is rolled back to the node. So an interrupted restore is continued "
                "by running it again. Destructive: every snapshot after the point received "
                "from or rolled back to is discarded, whoever made it, and so is every "
                "change since. Never restore onto a dataset that " + ref<Snapshot>() + " uses, "
                "and nothing else may use the dataset meanwhile; a restore from a mirror goes "
                "to a separate dataset.";
        }

        Roff getSummary() const override
        { return "restore a node into the dataset, destructively"; }
    };


    struct ExportRepository final : DocumentedSubCommand<Main>
    {
        static constexpr std::string_view commandName = "export-repository";

        RepositoryParameters repositoryParameters{*this, Access::reading};
        using DocumentedSubCommand::DocumentedSubCommand;

        CommandParameter<Parameter::Required> snapshotImportCommand{
            *this, "cmd",
            "Command to run, once per exported node, to import it. It must run "
            + ref<SnapshotImport>() + " on the new repository, which reads a header and the "
            "node's stream on standard input. The command must not read standard input "
            "itself, and must let " + ref<SnapshotImport>() + " inherit it. The dataset and "
            "receive options are " + ref<SnapshotImport>() + "'s; " + ref<ExportRepository>()
            + " touches no dataset."};

        OptionalNodeParameter &nodeParameter = emplaceParameter<OptionalNodeParameter>(
            "node",
            "The node exported up to, chosen as " + ref<Restore>() + "'s " + bold("node")
            + " is: " + bold("latest") + ", " + bold("trusted") + " or a node number; "
            "without it, the breadcrumb's head, unless nodes are waiting above it.");

        SecretParameters secretParameters{*this};

        void execute() override
        {
            RepositoryStructure const repositoryStructure = repositoryParameters.open();
            auto const params = parseInitArgs(repositoryStructure.getInitArgs()).core;

            // Before the passphrase is asked for.
            Node const node = choose_node(repositoryStructure, nodeParameter.get());
            auto const secret = secretParameters.find(repositoryStructure, params);
            ExportParams const exportParams = {
                .secret = secret ? &*secret : nullptr,
                .importCommand = snapshotImportCommand.get(),
                .node = node
            };

            getParent().setExitStatus(
                export_repository(repositoryStructure, exportParams));
        }

        Roff getSelfDocumentation() const override
        {
            return "Rebuild this repository's nodes in a new repository: for each node alive "
                "at the node exported up to, in increasing order, run "
                + param(snapshotImportCommand) + " and write the node's header and its stream, "
                "decrypted, on its standard input. Only reads this repository, and runs no "
                "backend command.";
        }

        Roff getSummary() const override
        {
            return "replay the nodes into a new repository, through "
                + param(snapshotImportCommand);
        }
    };


    struct Send final : DocumentedSubCommand<Main>
    {
        static constexpr std::string_view commandName = "send";

        RepositoryParameters repositoryParameters{*this, Access::reading};
        using DocumentedSubCommand::DocumentedSubCommand;

        OptionalCommandParameter cmd{
            *this, "cmd",
            "The command that starts " + ref<Receive>() + " at the other end (typically ssh "
            "to the mirror host, whose forced command runs " + ref<Receive>() + " on the "
            "mirror), given as a vector. Its standard input and output carry the stream; its "
            "standard error is passed through. Without it, " + ref<Send>() + " talks over its "
            "own standard input and output, as the forced command of a mirror that starts "
            "the session."};

        void execute() override
        {
            // First of all, before anything else can write to standard
            // output (design.md §9.1).
            Stream stream{"send", cmd.get()};
            RepositoryStructure const repository = repositoryParameters.open();
            getParent().setExitStatus(send(repository, stream));
        }

        Roff getSelfDocumentation() const override
        {
            return "Send this repository's nodes to a mirror's " + ref<Receive>() + ": its "
                "identity and key entries, then every node above the mirror's greatest. "
                "Changes nothing here.";
        }

        Roff getSummary() const override
        { return "send new nodes to a mirror's " + ref<Receive>(); }
    };

    struct Receive final : DocumentedSubCommand<Main>
    {
        static constexpr std::string_view commandName = "receive";

        RepositoryParameters repositoryParameters{*this, Access::writing};
        using DocumentedSubCommand::DocumentedSubCommand;

        OptionalCommandParameter cmd{
            *this, "cmd",
            "The command that starts " + ref<Send>() + " at the other end (typically ssh to "
            "the source host, whose forced command runs " + ref<Send>() + " on the source), "
            "given as a vector. Its standard input and output carry the stream; its standard "
            "error is passed through. Without it, " + ref<Receive>() + " talks over its own "
            "standard input and output, as the forced command of a source that starts the "
            "session."};

        void execute() override
        {
            // First of all, before anything else can write to standard
            // output (design.md §9.1).
            Stream stream{"receive", cmd.get()};
            RepositoryStructure repository = repositoryParameters.open();
            // Read and checked before anything is changed (design.md §3.5,
            // §8.2 step 1); the rate is pruning's.
            auto const mindur = quarantineRate(repository.readMirrorConfig());
            getParent().setExitStatus(receive(repository, stream, mindur));
        }

        Roff getSelfDocumentation() const override
        {
            return "Ingest the nodes that a source's " + ref<Send>() + " sends into this "
                "mirror, then trust and prune them as quarantine allows. The one command that "
                "a sender may run on the mirror's host. A source that was carried on from an "
                "older node than this mirror holds may be refused, but is not guaranteed to be, "
                "and a session that is not refused leaves this mirror's later nodes among the "
                "source's new ones: run " + ref<Discard>() + " on this mirror, after the node "
                "the source was carried on from, before its next session.";
        }

        Roff getSummary() const override
        { return "ingest a source's new nodes, then trust and prune"; }
    };

    struct TrustAllAndPrune final : DocumentedSubCommand<Main>
    {
        static constexpr std::string_view commandName = "trust-all-and-prune";

        RepositoryParameters repositoryParameters{*this, Access::writing};
        using DocumentedSubCommand::DocumentedSubCommand;

        // design.md §8.8: the pruning routine with no quarantine. It runs no
        // backend command, so it is for a repository with no live dataset of
        // its own; that is the user's to see to, as its help says.
        void execute() override
        {
            RepositoryStructure repository = repositoryParameters.open();
            prune(repository, discovery::duration_t{0}, "trust-all-and-prune");
            getParent().setExitStatus(ExitStatus::SUCCESS);
        }

        Roff getSelfDocumentation() const override
        {
            return "Trust every node, ignoring quarantine, and delete what is then dead: "
                + ref<Receive>() + "'s pruning with no rate. Run it only on a repository with "
                "no live "
                "dataset of its own: a mirror, a copy of one (to make it a source, before "
                "restoring into a new dataset), or a source whose dataset is lost. On a "
                "source whose dataset is in use it can leave backend snapshots that no node "
                "refers to. Needs no dataset and no passphrase, and deletes without asking: "
                + ref<ListNodes>() + " shows beforehand what it will trust.";
        }

        Roff getSummary() const override
        { return "trust every node, ignoring quarantine, and prune"; }
    };

    struct Discard final : DocumentedSubCommand<Main>
    {
        static constexpr std::string_view commandName = "discard";

        RepositoryParameters repositoryParameters{*this, Access::writing};
        using DocumentedSubCommand::DocumentedSubCommand;

        RequiredNode &after = emplaceParameter<RequiredNode>(
            "after",
            "The node to carry on from: every node above it is dropped. It need not be "
            "present, since a mirror may have pruned it.");
        driver::OptionalRunParameters driverParameters{
            *this,
            "A source's dataset, to destroy there the backend snapshots of the nodes dropped, "
            "and one that an interrupted " + ref<Snapshot>() + " left. It must hold that of "
            "the newest node kept. Give it whenever the source has one: snapshots left "
            "behind are harmless, but take space, and once the nodes are gone nothing "
            "names them. Refused on a mirror, which has none."};

        void execute() override
        {
            RepositoryStructure repository = repositoryParameters.open();
            auto const backendDriver =
                driverParameters.given()
                ? driverParameters.create(parseInitArgs(repository.getInitArgs()).driver)
                : nullptr;
            discard(repository, Node{after.get()}, backendDriver.get());
            getParent().setExitStatus(ExitStatus::SUCCESS);
        }

        Roff getSelfDocumentation() const override
        {
            return "Drop every node above " + param(after) + ", so that the repository can "
                "carry on from there: a source whose dataset has been put back to an older "
                "node, or a mirror whose source has been carried on from an older one. It "
                "cannot be undone, and does not ask: " + ref<ListNodes>() + " shows beforehand "
                "what will go. A mirror may hold the only good copy, so run it there only "
                "once the node to carry on from has been restored and looked at. Changes no "
                "live data, and needs no passphrase. If it is interrupted, run it again.";
        }

        Roff getSummary() const override
        { return "drop every node above " + param(after) + ", to carry on from there"; }
    };

    struct ListNodes final : DocumentedSubCommand<Main>
    {
        static constexpr std::string_view commandName = "list-nodes";

        RepositoryParameters repositoryParameters{*this, Access::reading};
        using OptionalShow = parameter::DocumentedParameterHelper<Parameter::Optional, ListNodesShow,
                                                        parameter::Scalar, ShowParser>;
        OptionalShow &show = emplaceParameter<OptionalShow>(
            "show",
            bold("trusted") + ", " + bold("quarantined") + " or " + bold("all") + ": print "
            "bare node numbers, one per line, for "
            "scripts: the trusted nodes, those above the breadcrumb, or both. Left-over "
            "nodes are never included. Without it, a table for humans of every node.");

        void execute() override
        {
            RepositoryStructure const repositoryStructure = repositoryParameters.open();
            getParent().setExitStatus(list_nodes(repositoryStructure, show.get()));
        }

        Roff getSelfDocumentation() const override
        {
            return "List every node: its number, timestamp, backend snapshot name, and whether "
                "it is trusted, quarantined (above the breadcrumb) or left over (to be "
                "deleted). Changes nothing, and does not evaluate quarantine.";
        }

        Roff getSummary() const override
        { return "list the nodes, and which are trusted"; }

        using DocumentedSubCommand::DocumentedSubCommand;
    };

    struct DumpBackendVersions final : DocumentedSubCommand<Main>
    {
        static constexpr std::string_view commandName = "dump-backend-versions";

        RepositoryParameters repositoryParameters{*this, Access::reading};
        using DocumentedSubCommand::DocumentedSubCommand;

        SecretParameters secretParameters{*this};

        void execute() override
        {
            RepositoryStructure const repository = repositoryParameters.open();
            // A mirror with no source yet holds no node, and no initargs to
            // say whether there is a passphrase to ask for.
            std::optional<keys::RepositorySecret> secret;
            if (repository.hasSource())
                secret = secretParameters.find(
                    repository, parseInitArgs(repository.getInitArgs()).core);
            getParent().setExitStatus(
                dump_backend_versions(repository, secret ? &*secret : nullptr));
        }

        Roff getSelfDocumentation() const override
        {
            return "Print, for every node, what its backend said of its own version when the "
                "node was made (" + Roff::escape(driver::backendVersionText) + "), so that a node which "
                "a later version cannot restore says which version made it. Each node has a "
                "heading at the margin, === Node <node> (<timestamp>) ===, followed by the "
                "text, indented and with every byte outside printable ASCII escaped; or, at "
                "the margin, by (same as node <node>), naming the last node whose text is "
                "shown, or by why the text cannot be read. With encryption the text is "
                "encrypted, and the passphrase is asked for. Changes nothing.";
        }

        Roff getSummary() const override
        { return "print the backend's version recorded with each node"; }
    };

    struct Verify final : DocumentedSubCommand<Main>
    {
        static constexpr std::string_view commandName = "verify";

        RepositoryParameters repositoryParameters{*this, Access::reading};

        void execute() override
        {
            RepositoryStructure const repositoryStructure = repositoryParameters.open();
            diffmonger::verify(repositoryStructure, [] (MirrorConfig const &mirrorConfig)
                               { (void) quarantineRate(mirrorConfig); });
            getParent().setExitStatus(ExitStatus::SUCCESS);
        }

        Roff getSelfDocumentation() const override
        {
            return "Check, with no passphrase, that the repository's files hold the bytes "
                "that were written: the checksum that every file carries, that the "
                "breadcrumb's head is present, and for each node, in increasing order, its "
                "id, that every node it is restored from is present and is the version it was "
                "made from, and its blob against the checksum in its id. Fails at the first problem, naming it; prints "
                "nothing when there is none. Works on a source, a mirror or a copy of one, "
                "encrypted or not. It shows that the files present are undamaged, not that "
                "none is missing: a node that no other node is restored from can be absent "
                "unnoticed, so a copy is also compared with its original (the output of "
                + ref<ListNodes>() + " show=all for each). Nor does it show that a node can "
                "be restored: only " + ref<Restore>() + " does. Each key slot's signature "
                "is checked too. A key slot that is missing, or wrongly retired or restored, "
                "is not noticed: compare the output of " + ref<ListKeyslots>() + " with a "
                "mirror's. Changes nothing, and does not evaluate quarantine.";
        }

        Roff getSummary() const override
        { return "check that the repository's files are undamaged"; }

        using DocumentedSubCommand::DocumentedSubCommand;
    };

    struct AliveAfter final : DocumentedSubCommand<Main>
    {
        static constexpr std::string_view commandName = "util/alive-after";

        RequiredNode &n = emplaceParameter<RequiredNode>("node", "A node number.");
        void execute() override
        {
            Node{n.get()}.alive_after([] (Node const i) { std::cout << i.value << "\n"; });
            getParent().setExitStatus(ExitStatus::SUCCESS);
        }

        Roff getSelfDocumentation() const override
        {
            return "Print, one per line, from the node given down to 0, the nodes that exist "
                "once the node given has been created.";
        }

        Roff getSummary() const override
        { return "print alive\\-after(node)"; }

        using DocumentedSubCommand::DocumentedSubCommand;
    };

    struct FenwickPath final : DocumentedSubCommand<Main>
    {
        static constexpr std::string_view commandName = "util/fenwick-path";

        RequiredNode &n = emplaceParameter<RequiredNode>("node", "A node number.");
        BooleanParameter &excludeRoot = emplaceParameter<BooleanParameter>(
            Parameter::Defaulted{{"false"}}, "exclude-root", "If true, leave out node 0.");
        void execute() override
        {
            Node{n.get()}.fenwick_path_inc_root([&] (Node const i)
            {
                if (!excludeRoot.get() || !i.isRoot())
                    std::cout << i.value << "\n";
            });
            getParent().setExitStatus(ExitStatus::SUCCESS);
        }

        Roff getSelfDocumentation() const override
        {
            return "Print, one per line, the node's Fenwick path, from the node down to 0: the "
                "nodes that restoring it needs.";
        }

        Roff getSummary() const override
        { return "print a node's Fenwick path"; }

        using DocumentedSubCommand::DocumentedSubCommand;
    };

    struct Prune final : DocumentedSubCommand<Main>
    {
        static constexpr std::string_view commandName = "util/prune";

        RequiredNode &n = emplaceParameter<RequiredNode>("node", "A node number.");
        void execute() override
        {
            Node{n.get()}.prune(
                [] (Node const i) { std::cout << i.value << "\n"; });
            getParent().setExitStatus(ExitStatus::SUCCESS);
        }

        Roff getSelfDocumentation() const override
        {
            return "Print, one per line, the nodes deleted when the node given is created.";
        }

        Roff getSummary() const override
        { return "print prune(node)"; }

        using DocumentedSubCommand::DocumentedSubCommand;
    };

    struct TimeOfDemise final : DocumentedSubCommand<Main>
    {
        static constexpr std::string_view commandName = "util/time-of-demise";

        RequiredNode &n = emplaceParameter<RequiredNode>("node", "A node number.");
        void execute() override
        {
            std::cout << Node{n.get()}.time_of_demise().value << "\n";
            getParent().setExitStatus(ExitStatus::SUCCESS);
        }

        Roff getSelfDocumentation() const override
        {
            return "Print the node whose creation deletes the node given, node + 3 * "
                "LSB(node). Node 0 is never deleted.";
        }

        Roff getSummary() const override
        { return "print the node whose creation deletes a node"; }

        using DocumentedSubCommand::DocumentedSubCommand;
    };

    explicit Main(std::vector<std::string> commandLine)
        : DocumentedRootCommand(programName()),
          commandLine(std::move(commandLine))
    {
        emplace<Init>(*this);
        emplace<AliveAfter>(*this);
        emplace<FenwickPath>(*this);
        emplace<Prune>(*this);
        emplace<TimeOfDemise>(*this);
        emplace<ShowInit>(*this);
        emplace<InitMirror>(*this);
        emplace<SetMirrorConfig>(*this);
        emplace<ShowMirrorConfig>(*this);
        emplace<CreateRepositoryKey>(*this);
        emplace<CreateKeyslot>(*this);
        emplace<CreateRetirementToken>(*this);
        emplace<VerifyKeyslot>(*this);
        emplace<ImportKeyslot>(*this);
        emplace<ListKeyslots>(*this);
        emplace<DumpKeyslot>(*this);
        emplace<RetireKeyslot>(*this);
        emplace<Snapshot>(*this);
        emplace<SnapshotImport>(*this);
        emplace<Restore>(*this);
        emplace<TrustAllAndPrune>(*this);
        emplace<Discard>(*this);
        emplace<ExportRepository>(*this);
        emplace<Send>(*this);
        emplace<Receive>(*this);
        emplace<ListNodes>(*this);
        emplace<DumpBackendVersions>(*this);
        emplace<Verify>(*this);
    }
};

RepositoryParameters::RepositoryParameters(Command &command, Access const access)
    : path(command.emplaceParameter<RepositoryPath>(
          Parameter::Defaulted{{"."}}, "R",
          "The repository: the directory that " + ref<Main::Init>() + " or "
          + ref<Main::InitMirror>() + " made.")),
      lock(command, access)
{}

CoreInitParameters::CoreInitParameters(Command &command)
    : encryption(command.emplaceParameter<BooleanParameter>(
          Parameter::Defaulted{{"true"}}, "encryption",
          "If true, nodes are encrypted, and " + ref<Main::Init>() + " reads on standard "
          "input, which must not be a terminal, the repository key that "
          + ref<Main::CreateRepositoryKey>() + " wrote. A key slot given in its place is "
          "refused. If false, nothing is encrypted and nothing is read."))
{}

} // <-- Anonymous namespace

RepositoryParams repositoryParams(InitArgs const &initArgs)
{
    return parseInitArgs(initArgs).core;
}

namespace cli_interface {

namespace {
void addPages(Command const &command, std::vector<std::pair<std::string, std::string>> &out)
{
    auto const page = documenter::page(command);
    out.emplace_back(documenter::pageName(page), documenter::renderMan(page));
    for (auto const &sub: command.getSubCommands())
        addPages(sub, out);
}
}

std::vector<std::pair<std::string, std::string>> allPages()
{
    Main const main(std::vector<std::string>{programName()});
    std::vector<std::pair<std::string, std::string>> out;
    addPages(main, out);
    return out;
}

int run(int argc, char const * const * const argv)
{
    Main main(std::vector<std::string>(argv, argv + argc));
    std::vector<std::string_view> const args(argv + 1, argv + argc);
    try
    {
        Parser::parse(&main, args);
        return main.exitStatus;
    } catch (argument_error const &e)
    {
        // The error and the command line that shows the page to read
        // (design.md §4.14): the deepest command reached, or the one meant.
        std::vector<std::string_view> names;
        for (Command const *c = e.command ? e.command : &main; c; c = c->getMaybeParent())
            names.push_back(c->name);
        std::string see;
        for (auto const name: names | std::views::reverse)
            see.append(name).append(" ");
        throw argument_error(std::string("Argument error: ") + e.what() + "\nsee: " + see
                             + std::string(parser::helpWord));
    }
}
}
} // <-- namespace diffmonger
