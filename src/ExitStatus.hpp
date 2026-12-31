#ifndef DIFFMONGER_EXIT_STATUS_HPP
#define DIFFMONGER_EXIT_STATUS_HPP

namespace diffmonger {

/**
 * The exit statuses of a command that ends without throwing (design.md
 * §4.5). A failure is otherwise thrown, as a std::runtime_error, and main()
 * exits 1.
 */
enum class ExitStatus : int
{
    SUCCESS = 0,
    FAILURE = 1,
    // A reading command worked, but stopped short at a node whose id cannot
    // be read ({concept:honest-prefix}).
    PARTIAL_FUNCTIONALITY = 2
};

}

#endif
