#ifndef DIFFMONGER_UTIL_SYSUTIL_HPP
#define DIFFMONGER_UTIL_SYSUTIL_HPP

#include <diffmonger/util/FdOwner.hpp>
#include <diffmonger/util/PidOwner.hpp>

#include <span>
#include <string>

namespace diffmonger {

#ifndef NDEBUG
/**
 * Throws std::logic_error unless the calling process has exactly one thread
 * (as given by the "Threads:" line of /proc/self/status).
 *
 * diffmonger has no threads, so that what a child may do between fork() and
 * exec() is well defined. In a debugging build (NDEBUG not defined),
 * systemvp3() calls this before every fork(). Only there: it needs a
 * readable /proc, which a chroot or rescue system, where a restore may be
 * run, may lack, and it checks the code, not anything at run time.
 */
void ensure_single_threaded();
#endif

/**
 * Calls the given path with the given arguments and the given FdOwners,
 * returning a PidOwner for the caller to wait on.
 * If exec() fails, then throws a std::system_error in the calling process,
 * with errno appropriately set.
 *
 * name is what a failure shows, that of exec() and the PidOwner's alike; by
 * default argv, each word quoted.
 *
 * stdin, stdout and stderr become descriptors 0, 1 and 2 of the child
 * (an empty FdOwner means /dev/null). They are closed in the parent before
 * this function returns, whether or not it throws.
 *
 * The child inherits no descriptor of the parent other than 0, 1 and 2 and
 * those in inherit (empty FdOwners in it are skipped), whether or not they
 * have close-on-exec set: everything else from 3 up is made close-on-exec in
 * the child with close_range() (Linux 5.11 or later; on an older kernel this
 * function throws, as for any exec() failure). The child
 * keeps each across exec() (its close-on-exec flag is cleared in the child
 * only; the parent's is untouched). One that is 0, 1 or 2 is given to the child
 * as a copy numbered 3 or above instead, since 0, 1 and 2 are overwritten.
 * Either way it refers to the same open file description, so the child shares
 * any OFD lock held through it. inherit stays owned by the caller.
 *
 * SIGPIPE is reset to its default disposition in the child.
 *
 * The process must be single-threaded (checked in a debugging build: see
 * ensure_single_threaded()).
 */
PidOwner systemvp3(char const *path,
                   char const *const *argv,
                   FdOwner stdin = FdOwner{},
                   FdOwner stdout = FdOwner::dup_close_on_exec(STDOUT_FILENO),
                   FdOwner stderr = FdOwner::dup_close_on_exec(STDERR_FILENO),
                   std::span<FdOwner const> inherit = {},
                   std::string name = {});

}
#endif
