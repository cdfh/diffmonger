#ifndef DIFFMONGER_UTIL_PARSER_GRAMMAR_HPP
#define DIFFMONGER_UTIL_PARSER_GRAMMAR_HPP

#include <string>
#include <string_view>

/*
 * The signs of the command line's grammar (docs/grammar.md), for
 * whatever writes a command line or part of one (a page, a message, the
 * line that show-init prints), so that none writes them as literals.
 */
namespace diffmonger::parser {

static auto constexpr keyValueSeparator = std::string_view("=");
static auto constexpr appendToken = std::string_view("+");
static auto constexpr assignToken = std::string_view(":");

/**
 * The word that asks for a command's page (design.md §4.14): a subcommand
 * of every command, provided by the parser, so no command or parameter may
 * take its name.
 */
static auto constexpr helpWord = std::string_view("help");

/** name=value: a parameter given one value. */
inline std::string assigned(std::string_view const name, std::string_view const value)
{
    return std::string(name).append(keyValueSeparator).append(value);
}

/** =value: one more value of a list, after its first. */
inline std::string another(std::string_view const value)
{
    return std::string(keyValueSeparator).append(value);
}

}

#endif
