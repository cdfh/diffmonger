#ifndef DIFFMONGER_EXTERNAL_COMMAND_HPP
#define DIFFMONGER_EXTERNAL_COMMAND_HPP

#include <concepts>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace diffmonger {

/**
 * A command diffmonger runs, given by a parameter that names one
 * (design.md §4.15, {concept:ssh-args}): run as it is, or through ssh.
 * Made only by local() and throughSsh(), each kind a private class, so
 * that every pure virtual is implemented and neither kind can turn into
 * the other. Not copyable, so it cannot be sliced. Every member function
 * is const and there is no other, so a command is immutable by its class,
 * and the pointers to it need not say so.
 */
class ExternalCommand
{
public:
    // args[0] found on PATH. An empty args is a bug: the parameters refuse it.
    [[nodiscard]] static std::unique_ptr<ExternalCommand>
    local(std::vector<std::string> args);

    // ssh, found on PATH, with sshArgs (its options and destination), then
    // args run on the far side exactly. Neither may be empty.
    [[nodiscard]] static std::unique_ptr<ExternalCommand>
    throughSsh(std::vector<std::string> sshArgs, std::vector<std::string> args);

    ExternalCommand(ExternalCommand const &) = delete;
    ExternalCommand &operator=(ExternalCommand const &) = delete;
    virtual ~ExternalCommand() = default;

    // A new command of the same kind, with words appended to the command;
    // this one is unchanged.
    [[nodiscard]] virtual std::unique_ptr<ExternalCommand>
    extended(std::span<std::string const> words) const = 0;

    // The same, for a few words written in place.
    template <typename ...T>
        requires (std::convertible_to<T const &, std::string_view> && ...)
    [[nodiscard]] std::unique_ptr<ExternalCommand> extended(T const &...words) const
    {
        std::vector<std::string> const v{std::string(std::string_view(words))...};
        return extended(std::span<std::string const>(v));
    }

    // What is run: argv()[0], found on PATH, with the rest as arguments.
    [[nodiscard]] virtual std::vector<std::string> argv() const = 0;

    // What a message shows (design.md §4.15, “A command that fails”).
    [[nodiscard]] virtual std::string describe() const = 0;

protected:
    ExternalCommand() = default;
};

}

#endif
