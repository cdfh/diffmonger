#ifndef DIFFMONGER_COMMAND_LINE_INTERFACE_HPP
#define DIFFMONGER_COMMAND_LINE_INTERFACE_HPP

namespace diffmonger {

namespace cli_interface {

/**
 * Runs the command argv names, and returns the status to exit with: the one
 * the command set (design.md §4.5). A failure is thrown.
 */
int run(int argc, char const * const argv[]);

}}

#endif
