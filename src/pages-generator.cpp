/*
 * diffmonger-<driver>-pages <directory>: writes the roff of every command's
 * page into the directory, as <name>.1 (design.md §4.14, {concept:roff-pages}).
 * Run when building, before the pages are rendered and compiled into
 * diffmonger-<driver>; it is linked with the build's command line, so its
 * pages are that build's. Not installed.
 */
#include "Pages.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

std::string_view diffmonger::pages::rendered(std::string_view)
{
    // The generator parses no command line, so no page is ever shown.
    throw std::logic_error("diffmonger-<driver>-pages shows no page");
}

int main(int argc, char *argv[])
{
    if (argc != 2)
    {
        std::cerr << "usage: " << argv[0] << " <directory>\n";
        return 2;
    }
    std::filesystem::path const directory = argv[1];
    std::filesystem::create_directories(directory);
    for (auto const &[name, roff]: diffmonger::cli_interface::allPages())
    {
        std::ofstream out(directory / (name + ".1"), std::ios::binary);
        out << roff;
        out.close();
        if (!out)
        {
            std::cerr << argv[0] << ": could not write " << (directory / (name + ".1")) << "\n";
            return 1;
        }
    }
    return 0;
}
