#ifndef DIFFMONGER_REPOSITORY_LOCK_HPP
#define DIFFMONGER_REPOSITORY_LOCK_HPP

#include <diffmonger/util/FdOwner.hpp>

namespace diffmonger {

/**
 * The repository lock's descriptor (design.md §4.1), owned by
 * RepositoryStructure, which holds the lock for exactly its own lifetime.
 *
 * A distinct type so that the lock cannot be confused with any other
 * descriptor. Passed by const reference to each BackendDriver method that
 * starts a process: every backend command keeps it across exec, and no other
 * child does. The descriptor has close-on-exec set; systemvp3() clears the
 * flag in the backend command's child only.
 *
 * An empty fd means no lock (a command that has none, such as one run with
 * nolock): backend commands then inherit nothing.
 */
struct RepositoryLock
{
    FdOwner fd;
};

}
#endif
