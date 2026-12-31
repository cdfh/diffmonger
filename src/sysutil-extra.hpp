#ifndef DIFFMONGER_SYSUTIL_HPP
#define DIFFMONGER_SYSUTIL_HPP

#include "ExternalCommand.hpp"

#include <diffmonger/util/sysutil.hpp>
#include <diffmonger/util/FdOwner.hpp>
#include <diffmonger/util/PidOwner.hpp>

#include <unistd.h>

#include <filesystem>
#include <span>
#include <string>

namespace diffmonger {

/**
 * Starts command as systemvp3() does its argv(), a failure showing its
 * describe() (design.md §4.15). The one way diffmonger starts a program.
 */
PidOwner systemvp3(ExternalCommand const &command,
                   FdOwner stdin = FdOwner{},
                   FdOwner stdout = FdOwner::dup_close_on_exec(STDOUT_FILENO),
                   FdOwner stderr = FdOwner::dup_close_on_exec(STDERR_FILENO),
                   std::span<FdOwner const> inherit = {});

/**
 * Runs command, its standard input /dev/null and its standard output and
 * error passed through, and throws command_failed if it fails. inherit: as
 * for systemvp3().
 */
void systemvp_throw_on_failure(ExternalCommand const &command,
                               std::span<FdOwner const> inherit = {});

/**
 * The same, but returns what it writes on standard output.
 */
std::string systemvp_str(ExternalCommand const &command,
                         FdOwner stderr = FdOwner::dup_close_on_exec(STDERR_FILENO),
                         std::span<FdOwner const> inherit = {});

/**
 * The same as systemvp_str(), but removes the last character if it is a newline.
 */
std::string systemvp_strchomp(ExternalCommand const &command,
                              FdOwner stderr = FdOwner::dup_close_on_exec(STDERR_FILENO),
                              std::span<FdOwner const> inherit = {});

/*
 * Durability (design.md §4.4) is made in one of two ways, by what is made
 * durable:
 *
 *   - a file's content, by fsync on the descriptor it was written through
 *     (or one sharing its open file description, a dup), before it is
 *     closed: never by opening its path again (fsyncFile());
 *   - a directory's entries (a file or directory created, renamed or
 *     removed in it), by opening the directory and syncing it, since
 *     nothing writes a directory through a descriptor (fsyncDirectory()).
 */

/**
 * Makes what was written through fd durable; what names the file in an
 * error.
 */
void fsyncFile(FdOwner const &fd, std::string const &what);

/**
 * Makes directory's entries durable. Refuses anything but a directory.
 * {concept:linux-specific}: an fsync of a directory makes its entries,
 * renames included, durable (design.md §4.4, §4.10).
 */
void fsyncDirectory(std::filesystem::path const &directory);

/**
 * fsyncDirectory(), for a command that only reads, whose repository may be on
 * a filesystem mounted read-only. One that is never written (squashfs, erofs)
 * has nothing waiting and refuses the fsync, with EINVAL: that is no failure.
 * Any other error is, and so is that one on a filesystem that can be written.
 */
void fsyncDirectoryPerhapsReadOnly(std::filesystem::path const &directory);

/**
 * Renames from to to (rename(2), so atomically, replacing a file or an empty
 * directory there), and makes the rename durable (design.md §4.4): to's
 * directory is synced, and from's too when it is another, since the rename
 * takes the entry out of one and puts it in the other. The one way
 * diffmonger renames anything in a repository.
 */
void renameDurably(std::filesystem::path const &from, std::filesystem::path const &to);

/**
 * The mode every file diffmonger creates is given, before the umask
 * (design.md §3); every directory gets 0777.
 */
inline constexpr mode_t newFileMode = 0666;

/**
 * Creates path, which must not exist, holding bytes, with newFileMode, and
 * makes its content durable through the descriptor it is written by; not
 * its directory entry, which is the caller's (a rename's, say).
 */
void writeNewFileDurably(std::filesystem::path const &path,
                         std::span<std::byte const> bytes);

/**
 * writeNewFileDurably(), then its directory's entry for it (design.md
 * §4.4). Not atomic: an interruption can leave the file partly written.
 * So it is used only where no command can see the file before a later
 * step makes it visible (a rename, or diffmonger-version, design.md
 * §4.9), or where a partial file is refused anyway.
 */
void createFileDurably(std::filesystem::path const &path,
                       std::span<std::byte const> bytes);

std::string concat_interspersed(char const *const *argv, char const *const separator = " ");

}
#endif
