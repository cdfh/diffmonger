#ifndef DIFFMONGER_MIRRORING_HPP
#define DIFFMONGER_MIRRORING_HPP

/**
 * \file Mirroring.hpp
 * \brief `send`, `receive` and the pruning routine (design.md §6, §8.2,
 * §8.9, §9; {concept:mirror-streaming}).
 */

#include "Discovery.hpp"
#include "ExternalCommand.hpp"
#include "RepositoryStructure.hpp"

#include <diffmonger/util/FdOwner.hpp>
#include <diffmonger/util/PidOwner.hpp>

#include <exception>
#include <memory>
#include <string>

namespace diffmonger {

/**
 * The two-way stream between send and receive (design.md §9.1), used only
 * through two descriptors of its own: over a child's pipes, the child being
 * cmd, or, without cmd, over the process's own standard input and output.
 */
class Stream
{
public:
    /**
     * Without cmd, takes over descriptors 0 and 1 at once (design.md §9.1):
     * C stdio and iostreams are flushed, 0 and 1 copied to close-on-exec
     * descriptors that carry the stream, and 0 pointed at /dev/null and 1
     * at standard error, so that nothing else in the process can read from
     * the stream or write into it. So it is constructed before anything
     * else is done. With cmd, does nothing yet. who ("send" or "receive")
     * begins every message of finish().
     */
    Stream(std::string who, std::unique_ptr<ExternalCommand> cmd);

    /**
     * With cmd, starts it, its standard input and output the stream and
     * its standard error passed through. Without cmd, does nothing.
     */
    void start();

    FdOwner const &in() const { return input; }
    FdOwner const &out() const { return output; }

    /** Closes both of the stream's descriptors (design.md §8.2 step 3). */
    void close();

    /**
     * The end of a session (design.md §8.9): closes the stream, and, if
     * cmd was started, waits for it. Then the outcome: failure, the
     * exception that ended this end's part, is rethrown, beginning with who
     * and, if cmd failed too, saying how it ended (its failure may be the
     * cause: ssh's own, say); otherwise, if this end started the session,
     * cmd's exit status is returned, so that the other end's outcome
     * reaches the user unchanged (a status that is not 0 is also reported);
     * otherwise 0.
     */
    int finish(std::exception_ptr failure);

private:
    std::string who;
    std::unique_ptr<ExternalCommand> cmd;   // null without cmd
    // Declared before the descriptors, so that they are closed before the
    // child is waited on, however this is destroyed.
    PidOwner child;
    FdOwner input;
    FdOwner output;
};

/**
 * send (design.md §8.9): the nodes made durable here; then the protocol
 * version and the report, then the identity, the key entries, every present
 * node above the mirror's greatest node and the end marker. stream has not been started. Returns
 * the exit status (Stream::finish()).
 */
[[nodiscard]] int send(RepositoryStructure const &repository, Stream &stream);

/**
 * receive (design.md §8.2) on a repository holding mirror-config, whose
 * quarantine rate mindur the caller has read and checked: the report, then
 * ingestion (§9.2) of what the sender sends, then the stream closed and
 * the pruning routine run, whatever ingestion's outcome. Ingestion ends at
 * the end marker, or at the first refusal, limit or cut-off, which is a
 * failure; what was committed stays. stream has not been started. Returns
 * the exit status (Stream::finish()).
 */
[[nodiscard]] int receive(RepositoryStructure &repository, Stream &stream,
                          discovery::duration_t mindur);

/**
 * The pruning routine (design.md §6), of receive and trust-all-and-prune:
 * lists snapshots/ once ({concept:dir-listing-for-mirror}), runs discovery
 * with the quarantine rate mindur, frees the scratch (temporary-snapshot/
 * and pending-deletion/), writes the breadcrumb if HEAD moves,
 * then deletes every present node dead at the head; then says, on standard
 * error, when the next node waiting in quarantine can be trusted, its
 * message beginning with who.
 *
 * Throws, having changed nothing, if discovery fails (a corrupt repository,
 * or an id that cannot be read); throws if a write or a deletion fails.
 * Never needs a dataset, a passphrase or a backend command.
 */
void prune(RepositoryStructure &repository, discovery::duration_t mindur,
           std::string const &who);

}

#endif
