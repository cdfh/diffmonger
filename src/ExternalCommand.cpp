#include "ExternalCommand.hpp"
#include "Formats.hpp"

#include <stdexcept>
#include <utility>

namespace diffmonger {

namespace {

// Each word in double quotes: a backslash, a double quote and every byte
// outside printable ASCII escaped.
std::string displayed(std::span<std::string const> const words)
{
    std::string out;
    for (auto const &word: words)
    {
        out += out.empty() ? "\"" : " \"";
        for (char const c: escapedForDisplay(word))
            out.append(c == '"' ? "\\" : "").push_back(c);
        out += '"';
    }
    return out;
}

std::vector<std::string> appended(std::vector<std::string> args,
                                  std::span<std::string const> const words)
{
    args.insert(args.end(), words.begin(), words.end());
    return args;
}

class LocalCommand final : public ExternalCommand
{
    std::vector<std::string> args;

public:
    explicit LocalCommand(std::vector<std::string> args) : args(std::move(args))
    {
        if (this->args.empty())
            throw std::logic_error("ExternalCommand: the empty command");
    }

    std::unique_ptr<ExternalCommand>
    extended(std::span<std::string const> const words) const override
    {
        return std::make_unique<LocalCommand>(appended(args, words));
    }

    std::vector<std::string> argv() const override { return args; }

    std::string describe() const override { return displayed(args); }
};

/**
 * ssh, its options and destination, then the remote command (design.md
 * §4.15, {concept:requires-sh}): sh, -c, the script in single quotes, sh,
 * then each word of the command in single quotes, every byte outside
 * [A-Za-z0-9 _./:=@,+-] written \ooo, and % as %%. ssh joins them with
 * spaces; the far side's login shell passes the words to sh, whose printf
 * decodes each (design-rationale.md, “Why commands run through `ssh` are
 * sent this way”).
 */
class SshCommand final : public ExternalCommand
{
    // Each word is printf's format: the x before it keeps a leading - from
    // being an option, the x after it the trailing newlines $(…) strips;
    // the loop rebuilds the positional parameters. In the C locale, since #
    // and % take off characters, and there every byte is one.
    static constexpr char script[] =
        R"(l=$LC_ALL; LC_ALL=C; for a do b=$(printf "x${a}x"); b=${b#x}; shift; )"
        R"(set -- "$@" "${b%x}"; done; LC_ALL=$l; exec "$@")";

    static bool sentAsIs(char const c)
    {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')
            || std::string_view(" _./:=@,+-").contains(c);
    }

    static std::string encoded(std::string_view const word)
    {
        std::string out = "'";
        for (char const c: word)
        {
            auto const b = static_cast<unsigned char>(c);
            if (sentAsIs(c))
                out += c;
            else if (c == '%')
                out += "%%";
            else
                // Convert to octal representation: "\xxx".
                out += {'\\',
                        // '0' is added to each of the following to convert the number
                        // (which is >= 0 and < 8) to ASCII representation.
                        //
                        // Top 2 bits (no need to mask; b only 8 bits wide).
                        static_cast<char>('0' + (b >> 6)),
                        // Next 3 bits.
                        static_cast<char>('0' + ((b >> 3) & 7)),
                        // Bottom 3 bits.
                        static_cast<char>('0' + (b & 7))};
        }
        return out += '\'';
    }

    std::vector<std::string> sshArgs;   // ssh's options and destination
    std::vector<std::string> args;      // the command as given, words appended

public:
    SshCommand(std::vector<std::string> sshArgs, std::vector<std::string> args)
        : sshArgs(std::move(sshArgs)), args(std::move(args))
    {
        if (this->sshArgs.empty() || this->args.empty())
            throw std::logic_error("ExternalCommand: an empty command or companion");
    }

    std::unique_ptr<ExternalCommand>
    extended(std::span<std::string const> const words) const override
    {
        return std::make_unique<SshCommand>(sshArgs, appended(args, words));
    }

    std::vector<std::string> argv() const override
    {
        auto v = appended({"ssh"}, sshArgs);
        v.insert(v.end(), {"sh", "-c", std::string("'") + script + "'", "sh"});
        for (auto const &word: args)
            v.push_back(encoded(word));
        return v;
    }

    // argv() holds the encoded words' backslashes, which displayed() doubles;
    // the command as given, in parentheses, reads as the user wrote it.
    std::string describe() const override
    {
        return displayed(argv()) + " (" + displayed(args)
            + " through ssh " + displayed(sshArgs) + ")";
    }
};

}

std::unique_ptr<ExternalCommand> ExternalCommand::local(std::vector<std::string> args)
{
    return std::make_unique<LocalCommand>(std::move(args));
}

std::unique_ptr<ExternalCommand>
ExternalCommand::throughSsh(std::vector<std::string> sshArgs, std::vector<std::string> args)
{
    return std::make_unique<SshCommand>(std::move(sshArgs), std::move(args));
}

}
