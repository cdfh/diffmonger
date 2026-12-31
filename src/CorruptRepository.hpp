#ifndef DIFFMONGER_CORRUPT_REPOSITORY_HPP
#define DIFFMONGER_CORRUPT_REPOSITORY_HPP

#include <stdexcept>

namespace diffmonger {

/**
 * Thrown when, and only when, the repository is genuinely corrupt: it breaks
 * one of its invariants (repository-invariants.md) in a way that
 * diffmonger's own steps can never produce, so that only outside
 * interference with its files, or an incomplete copy, can have caused it.
 *
 * It must NEVER be thrown for a state that diffmonger itself can reach,
 * that is, for anything a command can leave when it fails or is killed at
 * any instant (power loss included, given the durability of design.md
 * §4.4). diffmonger must recover from every such state (design.md §4.2),
 * and treating one as corruption would leave a repository stuck that should
 * have carried on. Before throwing it, check against the design that no
 * interruption can produce the state, and say in a comment at the throw
 * which invariant is broken and why only corruption breaks it.
 *
 * Races between commands must be checked only up to the lock. Once a
 * command holds the repository's lock, no other command's changes can be in
 * progress: every command, readers included, holds it for its whole run,
 * and so does every `zfs` command it starts, even one left running after
 * diffmonger is killed (design.md §4.1). What a command does before taking
 * the lock (design.md §4.0's check of `diffmonger-version`, opening the
 * repository directory),
 * and everything `init` and `init-mirror` do (they take none), can meet
 * another command part-way, and must be checked against that too. With
 * `nolock` (either value) the user asserts that nothing else is using the
 * repository (design.md §4.1, §10): a command run with `nolock` beside
 * another is outside the contract, and the code assumes it does not happen.
 *
 * diffmonger never tries to recover from corruption: the command stops
 * before changing anything (design.md §11, principles 1 and 2), and main()
 * reports it like any other failure.
 *
 * It is a runtime error, not a logic error: it says nothing about the
 * code. An assertion (always_assert(), which throws std::logic_error) is
 * only for a condition whose failure would mean that the code is wrong, and
 * std::logic_error is never caught. Nothing that comes from disk or from
 * anywhere else outside the code's control is ever a std::logic_error.
 */
struct CorruptRepository : std::runtime_error
{
    using std::runtime_error::runtime_error;
};

}

#endif
