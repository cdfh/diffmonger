#ifndef DIFFMONGER_UTIL_PARSER_DOCUMENTER_HPP
#define DIFFMONGER_UTIL_PARSER_DOCUMENTER_HPP

#include <diffmonger/util/parser/Parser.hpp>
#include <diffmonger/util/parser/Parameters.hpp>
#include <diffmonger/util/parser/Syntax.hpp>

#include <string>
#include <string_view>
#include <vector>
#include <set>
#include <stdexcept>
#include <tuple>
#include <iomanip>
#include <sstream>
#include <algorithm>
#include <ranges>
#include <cctype>

// The documentation of a command tree (design.md §4.14,
// {concept:roff-pages}): its commands and parameters with documentation
// added, written in man(7) roff, and the help page of each command, made as
// a model (Page) and rendered as roff by renderMan(). The parser
// (Parser.hpp) knows none of it, and parses a tree with no documentation as
// well; a tree that is documented is documented throughout, every command
// and parameter in it, and making a page of it throws std::logic_error at
// one that is not.

namespace diffmonger
{

namespace documenter {

/**
 * Text in man(7) roff ({concept:roff-pages}, design.md §4.14): markup,
 * made only from a string literal in the code, written for roff, or by
 * Roff::escape() of data, so that nothing taken from data is read as
 * markup.
 */
class Roff
{
public:
    Roff() = default;

    /** A literal of the code: markup as written. */
    template <std::size_t N>
    Roff(char const (&literal)[N]) : text(literal, N - 1) {}

    std::string const &str() const { return text; }
    bool empty() const { return text.empty(); }

    Roff &operator+=(Roff const &other) { text += other.text; return *this; }
    friend Roff operator+(Roff left, Roff const &right) { return left += right; }

    /**
     * data as roff that shows it as it is: a backslash is \e, a hyphen \-
     * (so that what is copied from a page is what was meant), each word
     * begins with \% (never hyphenated), and a leading . or ' (a request,
     * wherever the data lands at the start of a line) is preceded by \&.
     * With startsWord false, data continues a word (the =<form> after a
     * parameter's name), and its first word has no \%, which there would
     * mark a place to break the word instead.
     */
    static Roff escape(std::string_view data, bool startsWord = true);

private:
    explicit Roff(std::string text) : text(std::move(text)) {}

    std::string text;
};

inline Roff Roff::escape(std::string_view const data, bool const startsWord)
{
    std::string out;
    bool lineStart = true;
    bool wordStart = startsWord;
    for (char const c: data)
    {
        if (lineStart && (c == '.' || c == '\''))
            out += "\\&";
        if (wordStart && c != ' ' && c != '\n')
            out += "\\%";
        wordStart = c == ' ' || c == '\n';
        if (c == '\\')
            out += "\\e";
        else if (c == '-')
            out += "\\-";
        else
            out += c;
        lineStart = c == '\n';
    }
    return Roff(std::move(out));
}

inline Roff bold(Roff const &text) { return "\\fB" + text + "\\fP"; }
inline Roff italic(Roff const &text) { return "\\fI" + text + "\\fP"; }

/** A parameter, as its command's page lists it: data, but for its documentation. */
struct ParameterEntry
{
    std::string name;
    std::string form;          // its value form
    std::string requirement;   // required, optional, or its default
    Roff documentation;        // with what its value form leaves unsaid
};

/** A command, as its parent's page lists it. */
struct CommandEntry
{
    std::string name;          // data
    Roff summary;
};

/** Commands under a subheading, or, with none, under the page's COMMANDS. */
struct CommandSubsection
{
    std::string heading;
    std::vector<CommandEntry> entries;
};

/**
 * A command on the way to a page's: its name, and its required parameters
 * (name and form only), which the synopsis shows, the rest standing as
 * [<parameter>...].
 */
struct PathCommand
{
    std::string name;
    std::vector<ParameterEntry> required;
    bool optional = false;      // takes parameters beyond the required
};

/**
 * A help page (design.md §4.14): a model of a man page, never formatted
 * text, made by page() and rendered by renderMan().
 */
struct Page
{
    std::vector<PathCommand> path;           // the program, then the commands down to this one
    Roff summary;
    Roff description;
    std::vector<ParameterEntry> parameters;  // required first, then the rest
    std::vector<CommandSubsection> commands; // its subcommands, in subsections
    std::vector<Roff> notes;
};

}

/**
 * What a documented command adds to its command (Command): it is
 * implemented beside it, by a command of a documented tree
 * (DocumentedSubCommand, DocumentedRootCommand), and found from the
 * Command by a cross-cast. It is not a Command itself, so that the command
 * keeps a single Command.
 */
class DocumentedCommand
{
public:
    /** The command's description, for its help page. */
    virtual documenter::Roff getSelfDocumentation() const = 0;
    /** One line, lower case first, for the head of its page and its parent's list. */
    virtual documenter::Roff getSummary() const = 0;

    /**
     * The command's help page, as a model (design.md §4.14), given the one
     * generated from what the command declares (documenter::generatedPage()):
     * by default that one.
     */
    virtual documenter::Page page(documenter::Page generated) const { return generated; }

    virtual ~DocumentedCommand() = default;
};

/** A subcommand of a documented tree. */
template <typename Parent>
class DocumentedSubCommand : public SubCommand<Parent>, public DocumentedCommand
{
public:
    using SubCommand<Parent>::SubCommand;
};

/** The root of a documented tree: the program. */
class DocumentedRootCommand : public RootCommand, public DocumentedCommand
{
public:
    using RootCommand::RootCommand;
};

/** What a documented parameter adds to its Parameter, as DocumentedCommand does. */
class DocumentedParameter
{
public:
    virtual documenter::Roff const &getDocumentation() const = 0;
    /**
     * The form of the value, in words, for a help page: <value>,
     * true|false, <value> =<value>... and so on: the valueForm() of the
     * last processor of the parameter's chain, which refines the others.
     */
    virtual std::string getValueForm() const = 0;
    /**
     * What the value form leaves unsaid (a duration's units, say): the
     * valueExplanation() of every processor of the chain that has one, or
     * nothing.
     */
    virtual documenter::Roff getValueExplanation() const = 0;
    /**
     * Whether the page gives the parameter's documentation as a note, once
     * for all that share it, in place of an entry among the parameters.
     */
    virtual bool describedInNote() const { return false; }

    virtual ~DocumentedParameter() = default;
};

namespace parameter {

/*
 * The value forms of the processors (Parameters.hpp), for their parameters'
 * pages: valueForm(), a free function of the processor, so that a processor
 * is only a step of parsing. Every processor that ends a documented
 * parameter's chain has one; one that needs its form explained has a
 * valueExplanation() too. A processor of the program's own declares them
 * in its namespace, beside it, where a documented parameter finds them (by
 * argument-dependent lookup).
 */

inline std::string valueForm(Scalar const &) { return "<value>"; }

inline std::string valueForm(Vector const &) { return "<value> " + parser::another("<value>..."); }

inline std::string valueForm(CommandToRun const &) { return valueForm(Vector{}); }

template <typename T>
std::string valueForm(Integer<T> const &) { return "<number>"; }

/** Its choices: also Boolean's, true|false. */
template <typename T>
std::string valueForm(Choice<T> const &choice)
{
    std::string out;
    for (auto const &pair: choice.map)
        out.append(out.empty() ? "" : "|").append(pair.first);
    return out;
}

inline std::string valueForm(Path const &) { return "<path>"; }

inline std::string valueForm(ExistingFile const &) { return "<file>"; }

/**
 * A parameter of a documented tree: ParameterHelper, given its
 * documentation after its name.
 */
template <typename Type, typename T, typename ...Classes>
class DocumentedParameterHelper
    : public ParameterHelper<Type, T, Classes...>, public DocumentedParameter
{
    using Base = ParameterHelper<Type, T, Classes...>;

public:
    DocumentedParameterHelper(Type type, std::string name, documenter::Roff documentation)
        : Base(std::move(type), std::move(name)), documentation(std::move(documentation))
    {}

    DocumentedParameterHelper(std::string name, documenter::Roff documentation)
        : Base(std::move(name)), documentation(std::move(documentation))
    {}

    template <typename Type_, typename Chain_>
    DocumentedParameterHelper(Type_ &&type, std::string name,
                              documenter::Roff documentation, Chain_ &&chain)
        : Base(std::forward<Type_>(type), std::move(name), std::forward<Chain_>(chain)),
          documentation(std::move(documentation))
    {}

    documenter::Roff const &getDocumentation() const override { return documentation; }

    std::string getValueForm() const override
    {
        return valueForm(std::get<std::tuple_size_v<typename Base::Chain> - 1>(this->chain));
    }

    documenter::Roff getValueExplanation() const override
    {
        documenter::Roff out;
        std::apply(
            [&](auto const &...processors)
            {
                auto const append = [&](auto const &processor)
                {
                    if constexpr (requires { valueExplanation(processor); })
                        out += out.empty() ? valueExplanation(processor)
                                           : " " + valueExplanation(processor);
                };
                (append(processors), ...);
            },
            this->chain);
        return out;
    }

private:
    documenter::Roff documentation;
};

}

namespace documenter {

/*
 * Help pages (design.md §4.14, {concept:roff-pages}): made as models
 * (Page) by page(), and rendered as man(7) roff by renderMan(), using only
 * macros that both groff and mandoc render.
 */

namespace detail {

/** What command, of a documented tree, adds to it: throws std::logic_error if nothing. */
inline DocumentedCommand const &documented(Command const &command)
{
    auto const *const out = dynamic_cast<DocumentedCommand const *>(&command);
    if (!out)
        throw std::logic_error("help: the command " + command.name + " is not documented");
    return *out;
}

/** What parameter, of a documented tree, adds to it: throws std::logic_error if nothing. */
inline DocumentedParameter const &documented(Parameter const &parameter)
{
    auto const *const out = dynamic_cast<DocumentedParameter const *>(&parameter);
    if (!out)
        throw std::logic_error("help: the parameter " + parameter.name + " is not documented");
    return *out;
}

}

/** A reference to the command named name, set in bold. */
inline Roff commandRef(std::string_view const name) { return bold(Roff::escape(name)); }

/** A reference to a parameter (not ref(), which would meet std::ref). */
inline Roff param(Parameter const &parameter) { return bold(Roff::escape(parameter.name)); }

/** name=value, as given on a command line, set as a reference is. */
inline Roff assigned(std::string_view const name, std::string_view const value)
{
    return bold(Roff::escape(parser::assigned(name, value)));
}

/** A parameter given value, set as a reference is. */
inline Roff param(Parameter const &parameter, std::string_view const value)
{
    return assigned(parameter.name, value);
}

/** Commands under a subheading, by name. */
struct CommandGroup
{
    std::string heading;
    std::vector<std::string_view> names;
};

/**
 * command's subcommands, each with its summary, in the groups given.
 * Throws std::logic_error unless the groups name each subcommand exactly
 * once.
 */
inline std::vector<CommandSubsection> commandList(Command const &command,
                                                  std::vector<CommandGroup> const &groups)
{
    std::vector<CommandSubsection> out;
    std::set<std::string_view> listed;
    for (auto const &[heading, names]: groups)
    {
        std::vector<CommandEntry> entries;
        for (auto const name: names)
        {
            Command const *const sub = command.lookupCommand(name);
            if (!sub || !listed.insert(name).second)
                throw std::logic_error("help: " + std::string(name) + " is not a command of "
                                       + command.name + ", or is listed twice");
            entries.push_back({std::string(name), detail::documented(*sub).getSummary()});
        }
        out.push_back({heading, std::move(entries)});
    }
    if (listed.size() != static_cast<std::size_t>(std::ranges::distance(command.getSubCommands())))
        throw std::logic_error("help: the list of commands of " + command.name
                               + " leaves one out");
    return out;
}

namespace detail {

inline std::string quotedIfNeeded(std::string const &value)
{
    if (!value.empty() && value.find_first_of(" \t\n\"'\\") == std::string::npos)
        return value;
    std::ostringstream ss;
    ss << std::quoted(value);
    return std::move(ss).str();
}

inline ParameterEntry parameterEntry(Parameter const &parameter)
{
    struct Note
    {
        std::string operator()(Parameter::Required) const { return "required"; }
        std::string operator()(Parameter::Optional) const { return "optional"; }
        std::string operator()(Parameter::Defaulted const &d) const
        {
            std::string out = "default: ";
            for (auto it = d.defaultValue.begin(); it != d.defaultValue.end(); ++it)
                out.append(it == d.defaultValue.begin() ? quotedIfNeeded(*it)
                           : " " + parser::another(quotedIfNeeded(*it)));
            return d.defaultValue.empty() ? out + "(none)" : out;
        }
    };
    DocumentedParameter const &documentedParameter = documented(parameter);
    Roff description = documentedParameter.getDocumentation();
    if (auto const explanation = documentedParameter.getValueExplanation(); !explanation.empty())
        description += "\n.IP\n" + explanation;
    return {parameter.name, documentedParameter.getValueForm(),
            std::visit(Note{}, parameter.type), std::move(description)};
}

inline bool isRequired(Parameter const &parameter)
{
    return std::holds_alternative<Parameter::Required>(parameter.type);
}

/** data as one argument of a request: quoted, its double quotes escaped. */
inline std::string argument(std::string_view const data)
{
    std::string out = "\"";
    Roff const escaped = Roff::escape(data);
    for (char const c: escaped.str())
        out += c == '"' ? std::string("\\(dq") : std::string(1, c);
    return out + "\"";
}

}

/** The page that command declares, whose root's name is the program's. */
inline Page generatedPage(Command const &command)
{
    std::vector<Command const *> path;
    for (Command const *c = &command; c; c = c->getMaybeParent())
        path.insert(path.begin(), c);
    Command const &root = command.root();
    bool const isRoot = &command == &root;

    Page out;
    for (auto const *c: path)
    {
        PathCommand &element = out.path.emplace_back(PathCommand{c->name, {}});
        for (auto const &parameter: c->getParameters())
            if (detail::isRequired(parameter))
                element.required.push_back(
                    {parameter.name, detail::documented(parameter).getValueForm(), "", ""});
            else
                element.optional = true;
    }
    out.summary = detail::documented(command).getSummary();
    out.description = detail::documented(command).getSelfDocumentation();

    bool lists = false;
    for (bool const required: {true, false})
        for (auto const &parameter: command.getParameters())
        {
            if (detail::isRequired(parameter) != required)
                continue;
            if (auto const &documented = detail::documented(parameter);
                documented.describedInNote())
            {
                Roff const &note = documented.getDocumentation();
                if (std::ranges::find(out.notes, note.str(), &Roff::str) == out.notes.end())
                    out.notes.push_back(note);
                continue;
            }
            out.parameters.push_back(detail::parameterEntry(parameter));
            lists = lists || out.parameters.back().form.ends_with("...");
        }

    if (!command.getSubCommands().empty())
    {
        CommandGroup all;
        for (auto const &sub: command.getSubCommands())
            all.names.push_back(sub.name);
        out.commands = commandList(command, {all});
    }

    if (lists)
        out.notes.push_back("A list is given as "
                            + Roff::escape(parser::assigned("name", "<first>") + " "
                                           + parser::another("<second> ..."))
                            + ": each element of the command line after the first that "
                            "begins with " + Roff::escape(parser::keyValueSeparator)
                            + " is one more value. "
                            + bold(Roff::escape(std::string("name").append(parser::assignToken)))
                            + " gives the empty list.");
    std::string const help(parser::helpWord);
    if (isRoot)
        out.notes.push_back("Every command takes " + bold(Roff::escape(help)) + ", as in "
                            + bold(Roff::escape(root.name + " <command> " + help)) + ", which shows "
                            "its page. The grammar of the command line is described in "
                            "docs/grammar.md.");
    else if (!root.getParameters().empty())
        out.notes.push_back("The top-level parameters are on the page that "
                            + bold(Roff::escape(root.name + " " + help)) + " shows.");
    return out;
}

/** command's help page: the generated one, as the command makes it its own. */
inline Page page(Command const &command)
{
    return detail::documented(command).page(generatedPage(command));
}

namespace detail {

/** An entry of a list, as it is set: its tag, the tag's width, its text. */
struct Item
{
    Roff tag;
    std::size_t width;
    Roff body;
};

/**
 * A section listing items, in subsections (with no heading, none), the
 * tags in one column: one indent for every subsection, from the widest tag
 * that fits; a wider tag has its text on the line after it. Dense: no
 * space between items (each a line, as commands are).
 */
inline void list(std::string &out, std::string const &heading,
                 std::vector<std::pair<std::string, std::vector<Item>>> const &subsections,
                 bool const dense)
{
    out.append(".SH ").append(argument(heading)).append("\n");
    constexpr std::size_t widest = 28;
    std::size_t width = 0;
    for (auto const &subsection: subsections)
        for (auto const &item: subsection.second)
            if (item.width <= widest)
                width = std::max(width, item.width);
    std::string const tp = ".TP " + std::to_string(width + 2) + "n\n";

    for (auto const &[subheading, items]: subsections)
    {
        if (!subheading.empty())
            out.append(".SS ").append(argument(subheading)).append("\n");
        if (dense)
            out.append(".PD 0\n");
        for (auto const &item: items)
            out.append(tp).append(item.tag.str()).append("\n").append(item.body.str())
                .append("\n");
    }
    if (dense)
        out.append(".PD\n");
}

}

/**
 * The page's name: the commands joined by '-', a '/' (util/prune) made '-'
 * too, so that it can name a file (diffmonger-zfs-util-prune). It names the
 * man page, and the text rendered from it when building.
 */
inline std::string pageName(Page const &page)
{
    std::string name;
    for (auto const &element: page.path)
        name.append(name.empty() ? "" : "-").append(element.name);
    std::ranges::replace(name, '/', '-');
    return name;
}

/** The page as man(7) roff. */
inline std::string renderMan(Page const &page)
{
    std::string const name = pageName(page);
    std::string upper = name;
    std::ranges::transform(upper, upper.begin(),
                           [](unsigned char const c) { return std::toupper(c); });

    // No text in the header's middle (by default "General Commands Manual"),
    // so that the title beside it is shown whole wherever it fits.
    std::string out = ".TH " + detail::argument(upper) + " 1 \"\" "
        + detail::argument(page.path.front().name) + " \"\"\n";
    out.append(".SH NAME\n").append(Roff::escape(name).str()).append(" \\- ")
        .append(page.summary.str()).append("\n");

    // The synopsis: the command line that runs the command, then the one that
    // shows its page (design.md §4.14).
    Roff run, help;
    auto const word = [](Roff &line, Roff const &w) { line += line.empty() ? w : " " + w; };
    for (auto const &element: page.path)
    {
        Roff const name = bold(Roff::escape(element.name));
        word(run, name);
        word(help, name);
        for (auto const &parameter: element.required)
            word(run, bold(Roff::escape(parameter.name))
                          + Roff::escape(parser::another(parameter.form), false));
        if (element.optional)
            word(run, Roff::escape("[<parameter>...]"));
    }
    if (!page.commands.empty())
    {
        word(run, Roff::escape("<command> [<parameter>...]"));
        word(help, Roff::escape("[<command>]"));
    }
    word(help, bold(Roff::escape(parser::helpWord)));
    // Left-aligned, so that a wrapped line is not spread out.
    out.append(".SH SYNOPSIS\n.ad l\n").append(run.str()).append("\n.br\n")
        .append(help.str()).append("\n.ad\n");
    if (!page.description.empty())
        out.append(".SH DESCRIPTION\n").append(page.description.str()).append("\n");

    std::vector<std::pair<std::string, std::vector<detail::Item>>> parameters(1);
    for (auto const &p: page.parameters)
        parameters.front().second.push_back(
            {bold(Roff::escape(p.name)) + Roff::escape(parser::another(p.form), false),
             parser::assigned(p.name, p.form).size(),
             italic("(" + Roff::escape(p.requirement) + ")") + " " + p.documentation});
    if (!page.parameters.empty())
        detail::list(out, "PARAMETERS", parameters, false);

    std::vector<std::pair<std::string, std::vector<detail::Item>>> commands;
    for (auto const &subsection: page.commands)
    {
        auto &items = commands.emplace_back(subsection.heading,
                                            std::vector<detail::Item>{}).second;
        for (auto const &c: subsection.entries)
            items.push_back({bold(Roff::escape(c.name)), c.name.size(), c.summary});
    }
    if (!page.commands.empty())
        detail::list(out, "COMMANDS", commands, true);

    if (!page.notes.empty())
    {
        out.append(".SH NOTES\n");
        for (auto it = page.notes.begin(); it != page.notes.end(); ++it)
            out.append(it == page.notes.begin() ? "" : ".PP\n").append(it->str()).append("\n");
    }
    return out;
}

}

}

#endif
