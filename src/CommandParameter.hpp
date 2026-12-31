#ifndef DIFFMONGER_COMMAND_PARAMETER_HPP
#define DIFFMONGER_COMMAND_PARAMETER_HPP

#include "ExternalCommand.hpp"

#include <diffmonger/util/parser/Documenter.hpp>

#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace diffmonger {

/**
 * A parameter that names a command to run, and its companion, its name with
 * -ssh-args added, which runs the command on another host through ssh
 * (design.md §4.15, {concept:ssh-args}): both declared on the command that
 * takes them, and made one ExternalCommand by get(). Every parameter that
 * names a command is one of these. Type: Parameter::Required, Defaulted or
 * Optional, of the command; the companion is optional.
 */
template <typename Type>
class CommandParameter
{
    static constexpr bool optional = std::is_same_v<Type, Parameter::Optional>;

    using Words = parameter::DocumentedParameterHelper<Type, std::vector<std::string>,
                                                       parameter::Vector,
                                                       parameter::CommandToRun>;

    struct SshArgs final
        : parameter::DocumentedParameterHelper<Parameter::Optional, std::vector<std::string>,
                                               parameter::Vector>
    {
        Words const &command;

        explicit SshArgs(Words const &command)
            : SshArgs::DocumentedParameterHelper(
                  companion(command.name),
                  documenter::bold(documenter::Roff::escape(companion("<name>")))
                  + " runs the command that <name> gives on another host, through ssh, with "
                  "exactly the arguments it would have here. It is a list: ssh's options and "
                  "its destination, for example "
                  + documenter::Roff::escape("-p " + parser::another("2222") + " "
                                             + parser::another("user@host"))
                  + ", and nothing else (sudo, say, belongs in the command). The other host "
                  "needs sh with a POSIX printf, and a login shell of the POSIX, fish or csh "
                  "family. To reach a forced command, which ignores the command it is sent, "
                  "give ssh itself as the command, without this."),
              command(command)
        {}

        bool describedInNote() const override { return true; }

        // Checked with the other parameters, so refused before anything runs.
        void check() const override
        {
            auto const &args = this->get();
            if (args && args->empty())
                throw argument_error("empty: ssh's destination is needed");
            if constexpr (optional)
                if (args && !command.get())
                    throw argument_error("given without " + command.name + ", the command it "
                                         "runs through ssh");
        }
    };

    Words &command;
    SshArgs &sshArgs;

    /** The name of the companion of the parameter named name. */
    static std::string companion(std::string_view const name)
    { return std::string(name) + "-ssh-args"; }

public:
    CommandParameter(Command &owner, std::string const &name,
                     documenter::Roff const &documentation, Type type = {})
        : command(owner.emplaceParameter<Words>(
              std::move(type), name,
              documentation + " With " + documenter::bold(documenter::Roff::escape(companion(name)))
              + ", it is run on another host, through ssh (see NOTES).")),
          sshArgs(owner.emplaceParameter<SshArgs>(command))
    {}

    /** The parameter that names the command, for a reference to it (documenter::param()). */
    operator Parameter const &() const { return command; }

    /** The command, through ssh if the companion is given; null for an optional one not given. */
    std::unique_ptr<ExternalCommand> get() const
    {
        if constexpr (optional)
            return command.get() ? made(*command.get()) : nullptr;
        else
            return made(command.get());
    }

private:
    std::unique_ptr<ExternalCommand> made(std::vector<std::string> const &args) const
    {
        auto const &companion = sshArgs.get();
        return companion ? ExternalCommand::throughSsh(*companion, args)
                         : ExternalCommand::local(args);
    }
};

}

#endif
