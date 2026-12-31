#ifndef DIFFMONGER_UTIL_PARSER_HPP
#define DIFFMONGER_UTIL_PARSER_HPP

#include <diffmonger/util/misc.hpp>
#include <diffmonger/util/parser/Syntax.hpp>

#include <variant>
#include <map>
#include <string>
#include <string_view>
#include <memory>
#include <vector>
#include <span>
#include <cassert>
#include <algorithm>
#include <stdexcept>
#include <ranges>
#include <iomanip>
#include <utility>
#include <sstream>

// Command line argument parser: the commands and parameters of a command
// tree, and the parser that reads a command line into them. It holds no
// documentation: the parameters' processors are in Parameters.hpp, and a
// tree's documentation (its help pages) in Documenter.hpp, whose commands
// and parameters are those of this header with documentation added.
// Unlike most AST parsers, which use a stateless visitor pattern,
// the current framework uses a stateful visitor pattern
// (i.e., nodes hold state that evolves during parsing).
// The object graph is ephemeral: the client generates it for a single operation
// (parsing or documentation output).
// If the same graph is needed in different contexts, then the client should
// implement a graph factory for producing multiple graph instances.

namespace diffmonger
{
class Command;

/**
 * An error in the command line. command, when known, is the deepest command
 * reached when it was found, whose help an error message can point to.
 */
class argument_error : public std::runtime_error
{
public:
    explicit argument_error(std::string const &what, Command const *command = nullptr)
        : std::runtime_error(what), command(command)
    {}

    Command const *command;
};

class Parameter
{
public:

    struct Required{};
    struct Defaulted { std::vector<std::string> defaultValue; };
    struct Optional{};

    using VariantT = std::variant<Required, Defaulted, Optional>;

    Parameter(std::string name,
              VariantT type = Required{})
        : name(std::move(name)),
          type(std::move(type))
    {}

    // The implementation extensively assumes that Parameters are memory-stationary;
    // do not re-enable assignment or move.
    Parameter(Parameter const &) = delete;
    Parameter(Parameter &&) = delete;
    Parameter &operator=(Parameter const &) = delete;
    Parameter &operator=(Parameter &&) = delete;

    virtual void check() const = 0;

    virtual void set(std::vector<std::string_view>) = 0;

    virtual ~Parameter() = default;

    // Must never stop being a const member;
    // allowing names to change would break lookup.
    std::string const name;
    VariantT const type;
};

template <typename>
class SubCommand;

class Command
{
    class Parent
    {
        friend class Command;
        friend class RootCommand;
        Parent(Command *value) : value(value) {}
        Command *value;
    };

    template <typename Map>
    static auto _lookup(std::string_view const key, Map &&map)
    {
        auto const it = map.find(key);
        return
            it == map.end()
            ? decltype(propagate_const_ptr(it->second)){}
            : propagate_const_ptr(it->second);
    }

    template <typename Map>
    static auto mapToValueRange(Map &&map)
    {
        return map |
            std::views::transform(
                [] (auto &pair) -> auto &
                { return *propagate_const_ptr(pair.second); });
    }

    static auto &_root(auto &self)
    {
        auto *command = &self;
        while (command->parent)
            command = command->parent;
        return *command;
    }
public:
    Command(Parent const &parent, std::string name_)
        : name(std::move(name_)), parent(parent.value)
    {
        using namespace parser;
        if (name.contains(keyValueSeparator)
            || name.contains(assignToken)
            || name.contains(appendToken)
            || name == helpWord)
            throw std::logic_error("Invalid command name: " + name);
    }

    // The implementation extensively assumes that Commands are memory-stationary;
    // do not re-enable assignment or move.
    Command(Command const &) = delete;
    Command(Command &&) = delete;
    Command &operator=(Command const &) = delete;
    Command &operator=(Command &&) = delete;

    /**
     * Adds the subcommand T, made from its parent and params, the first of
     * which is normally its name (Command's constructor takes the name after
     * the parent).
     */
    template <typename T, typename Self, typename ...Params>
    static T &emplaceSubCommand(Self &self, Params && ...params)
    {
        auto uniqueptr = std::make_unique<T>(Parent{ &self },
                                             std::forward<Params>(params)...);

        assert(uniqueptr->parent == &self);

        std::string_view const key = uniqueptr->name;

        T *ptr = uniqueptr.get();

        auto [it, success] = self.subcommands.try_emplace(key, std::move(uniqueptr));

        if (!success)
            throw std::runtime_error(
                (std::stringstream{}
                 << "Duplicate subcommand: "
                 << std::quoted(key)).str());

        return *ptr;
    }

    Command *lookupCommand(std::string_view key) { return _lookup(key, subcommands); }
    Command const *lookupCommand(std::string_view key) const
    { return _lookup(key, subcommands); }
    Parameter *lookupParameter(std::string_view key) { return _lookup(key, parameters); }
    Parameter const *lookupParameter(std::string_view key) const
    { return _lookup(key, parameters); }

    template <typename T>
    T &addParameter(std::unique_ptr<T> parameter)
    {
        std::string_view const key = parameter->name;
        if (key == parser::helpWord)
            throw std::logic_error("Invalid parameter name: " + parameter->name);
        auto *ptr = parameter.get();
        auto [it, success] = parameters.try_emplace(key, std::move(parameter));
        if (!success)
            throw std::runtime_error(
                (std::stringstream{}
                 << "Duplicate parameter: "
                 << std::quoted(key)).str());

        return *ptr;
    }

    template <typename T, typename ...Params>
    T &emplaceParameter(Params &&...params)
    {
        return addParameter(std::make_unique<T>(std::forward<Params>(params)...));
    }

    auto getSubCommands() { return mapToValueRange(subcommands); }
    auto getSubCommands() const { return mapToValueRange(subcommands); }

    auto getParameters() { return mapToValueRange(parameters); }
    auto getParameters() const { return mapToValueRange(parameters); }

    Command const *getMaybeParent() const { return parent; }

    /** The root of the tree this command is in: itself, if it has no parent. */
    Command &root() { return _root(*this); }
    Command const &root() const { return _root(*this); }

    /** The names of the commands from the root down to this one. */
    std::vector<std::string_view> path() const
    {
        std::vector<std::string_view> out;
        for (Command const *c = this; c; c = c->parent)
            out.insert(out.begin(), c->name);
        return out;
    }

    // If called, then it's called before before_subcommand() or execute().
    virtual void unrecognisedParameters(
        std::map<std::string_view, std::vector<std::string_view>> unrecognised_params)
    {
        for (auto const &pair: unrecognised_params)
            throw argument_error(
                (std::stringstream{} <<
                 "Unrecognised parameter: " <<
                 std::quoted(pair.first)).str());
    }

    // Called in the second pass (Parser), once this command's parameters are
    // set and checked, with the next command, before that one's are.
    virtual void before_subcommand(Command &subcommand) { (void) subcommand; }
    // Called in place of before_subcommand() if this is the final subcommand.
    virtual void execute()
    {
        throw argument_error("Subcommand expected");
    }

    /**
     * Called by the parser, in place of everything else, when the command
     * line asks for the page of asked (asked help): by default passed to the
     * parent, and at the root refused, as an argument_error. A root that
     * shows pages overrides it; one that parses stored arguments does not,
     * so that there help fails as anything else that does not parse would
     * (design.md §4.14).
     */
    virtual void showHelp(Command const &asked)
    {
        if (parent)
            parent->showHelp(asked);
        else
            throw argument_error("help is not available here", &asked);
    }

    virtual ~Command() = default;

    // Must never stop being a const member;
    // allowing names to change would break lookup.
    std::string const name;
private:
    template <typename>
    friend class SubCommand;

    friend class RootCommand;

    Command * const parent;

    // Each key is a view of the name of the Command or Parameter that its own
    // entry owns. The name is a const member, and the object is memory stable
    // (it is owned by a std::unique_ptr), so a key is valid for as long as
    // its entry holds its object: nothing may take the object out of an entry
    // and leave the entry in its map.
    // While there is an argument for changing to std::string to avoid risk of future
    // memory safety issues, there is no meaningful benefit:
    // each entry holds a pointer to the very object its key views,
    // so if the string_view is unsafe, so is the value.
    std::map<std::string_view, std::unique_ptr<Command>> subcommands;
    std::map<std::string_view, std::unique_ptr<Parameter>> parameters;
};

template <typename Parent_>
class SubCommand : public Command
{
public:
    using Command::Command;

    Parent_ const &getParent() const { return *static_cast<Parent_ *>(Command::parent); }
    Parent_ &getParent() { return *static_cast<Parent_ *>(Command::parent); }
};

class RootCommand : public Command
{
public:
    RootCommand(std::string name)
        : Command(Command::Parent{nullptr}, std::move(name))
    {}
};


/* Syntax is (eBNF):
 *
 *   argv = subcommandargv { <$> subcommandargv }
 *   subcommandargv = subcommandname { <$> param }
 *   param = paramname paramvalue
 *   paramvalue = ":" [assignvalue { <$> assignvalue }]
 *              | "=" value { <$> assignvalue }
 *              | "+=" value
 *   assignvalue = "=" value
 *
 * where "argv" is the input arguments array (i.e., as represented by argc/argv in main()),
 * "<$>" represents advancing to the next element in the argv array,
 * and "value" represents arbitrary data (binary or otherwise).
 *
 * This syntax allows for things like:
 *   command param=value "${USERARGS[@]}"
 * where USERARGS can now choose to override param:
 *   USERARGS=("param=newvalue")
 * or append additional elements to the param vector:
 *   USERARGS=("param+=value1" "param+=value2" ...)
 *
 * Additionally, this syntax supports setting vectors to empty vectors:
 *   command param:  # param is set but empty
 *
 * This is just a special case of the more general syntax:
 *   command param:=value0 =value1 =value2 ...
 *
 * The special ":=" syntax is necessary to differentiate setting a parameter to the
 * empty vector from traversing into a new subcommand. It allows parameter names
 * and command names to occupy different namespaces.
 *
 *
 * In most shells, it's trivial to pass arrays of values in such a way that is completely
 * safe from the normal escaping nightmare:
 *
 *   command param:"${paramvalues[@]/#/=}"
 *
 * It's similarly trivial to pass arrays of values to append to existing initial values:
 *
 *   command param=initial0 =initial1 "${additionalvalues[@]/#/param+=}"
 */
class Parser
{
    static void walkup(Command const *node, auto const &f)
    {
        while (node)
        {
            f(*node);
            node = node->getMaybeParent();
        }
    }

    static void contextstr(Command const &node, std::ostringstream &out)
    {
        std::vector<std::string_view> vec;

        walkup(&node, [&vec] (Command const &node) { vec.push_back(node.name); });

        std::reverse(vec.begin(), vec.end());

        assert(!vec.empty());

        auto it = vec.begin();

        for (out << *it++; it != vec.end(); ++it)
            out << ">>" << *it;
    }

    static void contextstr(Command const &node,
                           Parameter const &param,
                           std::ostringstream &out)
    {
        contextstr(node, out);
        out << ">>" << param.name;
    }

    static std::string contextual(Command const &command, Parameter const *const param,
                                  std::string_view const what)
    {
        std::ostringstream ss;
        ss << "Error while processing ";
        param
            ? contextstr(command, *param, ss)
            : contextstr(command, ss);
        ss << ": " << what;
        return std::move(ss).str();
    }

    template <typename F>
    static auto with_context(Command const &command, Parameter const *param, F &&f)
    {
        try {
            return f();
        } catch (argument_error const &e)
        {
            throw argument_error(contextual(command, param, e.what()),
                                 e.command ? e.command : &command);
        }
    }

    /**
     * The command's parameters set from what was given, and checked: first
     * every value given (so that a value refused, nolock=true on a command
     * that writes, say, is reported before anything else), then any
     * parameter the command does not have, then the required ones missing.
     */
    static void finalise(Command &command,
                         std::map<std::string_view, std::vector<std::string_view>> &map)
    {
        for (auto &parameter: command.getParameters())
            with_context(
                command, &parameter,
                [&]
                {
                    auto const nodehandle = map.extract(parameter.name);
                    if (!nodehandle.empty())
                        parameter.set(std::move(nodehandle.mapped()));
                });

        with_context(
            command, nullptr,
            [&] { command.unrecognisedParameters(std::move(map)); });
        map = {};

        for (auto &parameter: command.getParameters())
            with_context(command, &parameter, [&] { parameter.check(); });
    }
    /**
     * One unit of a command line as the grammar above reads it: a command
     * word, or a parameter, assigned (name=…, name:…) or appended to
     * (name+=…), with its values; and the elements of argv it spans.
     */
    struct Item
    {
        enum class Kind { command, assign, append };
        Kind kind;
        std::string_view name;
        std::vector<std::string_view> values;
        std::span<std::string_view const> elements;
    };

    /**
     * argv (without the root's name) read by the grammar, each Item given
     * to each in turn: the one reading of the grammar, shared by the first
     * pass and filter().
     */
    static void read(std::span<std::string_view const> const args, auto &&each)
    {
        using namespace parser;

        auto cur = args.begin();
        while (cur != args.end())
        {
            auto const first = cur;
            auto const it = std::search(cur->begin(), cur->end(),
                                        keyValueSeparator.begin(),
                                        keyValueSeparator.end());

            // Possibly ends with "+" or ":"
            std::string_view const keyAndMaybeToken{cur->begin(), it};

            bool const endsWithAssignToken = keyAndMaybeToken.ends_with(assignToken);

            Item item;
            if ((it == cur->end()) && !endsWithAssignToken)
            { // cur is a command.
                item = {Item::Kind::command, keyAndMaybeToken, {}, {}};
                ++cur;
            } else if (keyAndMaybeToken.ends_with(appendToken))
            { // Appending, not assigning; "paramxyz+=..."
                item = {Item::Kind::append,
                        {keyAndMaybeToken.begin(), keyAndMaybeToken.end() - appendToken.length()},
                        {{it + keyValueSeparator.length(), cur->end()}}, {}};
                ++cur;
            } else
            { // Assigning: "paramxyz=...", "paramxyz:=..." or "paramxyz:".
                item = {Item::Kind::assign,
                        {cur->begin(), it - (endsWithAssignToken ? assignToken.length() : 0)},
                        {}, {}};
                // Any values present?
                if (it == cur->end())
                    ++cur;
                else
                { // Values present.
                    // Note: no need to check bounds when incrementing by
                    // keyValueSeparator.length():
                    // we already know keyValueSeparator present.
                    item.values.emplace_back(it + keyValueSeparator.length(), cur->end());

                    // Each following element that begins with "=" is one more
                    // value; starts_with() guarantees we won't run off the end.
                    for (++cur; cur != args.end() && cur->starts_with(keyValueSeparator); ++cur)
                        item.values.emplace_back(cur->begin() + keyValueSeparator.length(),
                                                 cur->end());
                }
            }
            // Invariant: cur is the next key (or args.end()).
            item.elements = {first, cur};
            each(item);
        }
    }

    /** A command of a command line, with the parameters given to it. */
    struct Entered
    {
        Command *command;
        std::map<std::string_view, std::vector<std::string_view>> parameters;
    };

    /** A command line, split by the first pass: never empty, the root first. */
    using Chain = std::vector<Entered>;

    /** What the first pass gives: the chain, and whether it ends in help. */
    struct Split
    {
        Chain chain;
        bool help = false;
    };

    /**
     * The first pass: argv (without the root's name) split into the chain of
     * commands it names, each with the parameters given to it, as the
     * grammar above defines. Every command word is looked up among the
     * subcommands of the one before it, and one that is not there throws
     * argument_error. The word help where a command word is expected ends
     * the command line, and anything after it throws, pointing to the page
     * probably meant. Nothing is called on any command,
     * and no parameter name is checked: that is the second pass's.
     */
    static Split split(Command *root, std::span<std::string_view const> args)
    {
        if (!root)
            throw std::logic_error("split() given nullptr");

        Split out{{{root, {}}}};
        read(args, [&](Item const &item)
        {
            Command *const command = out.chain.back().command;
            if (out.help)
            {
                // diffmonger help snapshot: snapshot's page was meant.
                Command const *const meant = item.kind == Item::Kind::command
                    ? command->lookupCommand(item.name) : nullptr;
                throw argument_error(
                    contextual(*command, nullptr,
                               (std::stringstream{}
                                << "help ends the command line, but "
                                << std::quoted(item.elements.front()) << " follows it").str()),
                    meant ? meant : command);
            }

            auto &parameters = out.chain.back().parameters;
            switch (item.kind)
            {
            case Item::Kind::command:
                if (item.name == parser::helpWord)
                    out.help = true;
                else if (Command *const next = command->lookupCommand(item.name))
                    out.chain.push_back({next, {}});
                else
                    throw argument_error(
                        contextual(*command, nullptr,
                                   (std::stringstream{}
                                    << "Unrecognised command: "
                                    << std::quoted(item.name)).str()),
                        command);
                break;
            case Item::Kind::assign:
                parameters[item.name] = item.values;
                break;
            case Item::Kind::append:
                std::ranges::copy(item.values, std::back_inserter(parameters[item.name]));
                break;
            }
        });
        return out;
    }

    /**
     * The second pass: for each command of the chain in turn, its parameters
     * are set and checked, and those it does not have refused (finalise());
     * then before_subcommand() is called with the next command, or, for the
     * last, execute().
     */
    static void run(Chain &chain)
    {
        assert(!chain.empty());
        for (auto entered = chain.begin(); entered != chain.end(); ++entered)
        {
            Command &command = *entered->command;
            finalise(command, entered->parameters);
            with_context(
                command, nullptr,
                [&]
                {
                    if (entered + 1 != chain.end())
                        command.before_subcommand(*(entered + 1)->command);
                    else
                        command.execute();
                });
        }
    }

public:
    /**
     * Both passes, one after the other; or, if the command line asks for
     * help, the first, then showHelp() on the command whose page is asked
     * for, and nothing else: no parameter set or checked, no command entered
     * or run (design.md §4.14).
     */
    static void parse(
        Command *root,
        // Excluding root->name.
        std::span<std::string_view const> args)
    {
        auto [chain, helpAsked] = split(root, args);
        if (helpAsked)
        {
            Command &asked = *chain.back().command;
            asked.showHelp(asked);
        }
        else
            run(chain);
    }

    /**
     * argv (without the root's name) less the elements of the parameters
     * named in drop, each by its path: the root's name, the commands down
     * to it, then its own name ({"diffmonger-zfs", "init", "R"}). The
     * command line is read by the grammar, as the first pass reads it, and
     * every other element is kept, unchanged and in order (design.md §3.1).
     * Meant for a command line that has been parsed: it looks nothing up.
     */
    static std::vector<std::string> filter(
        Command const &root,
        std::span<std::string_view const> args,
        std::span<std::vector<std::string_view> const> drop)
    {
        std::vector<std::string_view> path{root.name};
        std::vector<std::string> out;
        read(args, [&](Item const &item)
        {
            path.push_back(item.name);
            bool const dropped = item.kind != Item::Kind::command
                && std::ranges::find(drop, path) != drop.end();
            if (item.kind != Item::Kind::command)
                path.pop_back();
            if (!dropped)
                out.insert(out.end(), item.elements.begin(), item.elements.end());
        });
        return out;
    }
};

}

#endif
