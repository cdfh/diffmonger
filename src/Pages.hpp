#ifndef DIFFMONGER_PAGES_HPP
#define DIFFMONGER_PAGES_HPP

#include <string>
#include <string_view>
#include <utility>
#include <vector>

/*
 * The pages that help shows ({concept:roff-pages}, design.md §4.14). Each
 * command's page is written in roff (documenter::renderMan()); when building,
 * the generator diffmonger-<driver>-pages writes every page's roff, groff
 * renders each to plain text, and the text is compiled into the build. At a
 * terminal help gives the roff to man instead, and shows the text only where
 * man cannot show it.
 */
namespace diffmonger::pages {

/**
 * The text of the page named name (documenter::pageName()), as groff rendered
 * it when the build was made; empty if there is none. Defined in the file the
 * build generates from the pages (cmake/render-pages.cmake); the generator,
 * which runs before that file exists, has one of its own that no command
 * reaches.
 */
std::string_view rendered(std::string_view name);

}

namespace diffmonger::cli_interface {

/** Every command's page, in roff: its name, then the roff. For the generator. */
std::vector<std::pair<std::string, std::string>> allPages();

}

#endif
