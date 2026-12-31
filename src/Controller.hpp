#ifndef DIFFMONGER_CONTROLLER_HPP
#define DIFFMONGER_CONTROLLER_HPP

#include "BackendDriver.hpp"
#include "ExitStatus.hpp"
#include "ExternalCommand.hpp"
#include "Keys.hpp"
#include "Node.hpp"
#include "RepositoryParams.hpp"
#include "RepositoryStructure.hpp"

#include <string>
#include <optional>
#include <filesystem>
#include <memory>

namespace diffmonger {

class RepositoryStructure;
class PasswordBuffer;

/**
 * restore's and export-repository's node= (design.md §8.4): latest, trusted,
 * or a node number. Without it, there is no NodeChoice.
 */
struct NodeChoice
{
    enum class Kind { latest, trusted, number };
    Kind kind;
    /** For Kind::number. */
    Node number{};
};

/**
 * The node restore or export-repository uses (design.md §8.4, §8.5),
 * chosen from one listing of snapshots/ and the breadcrumb head L (with no
 * breadcrumb, the highest present node), never by evaluating quarantine:
 *
 *   - none: L, unless nodes are waiting above it, when it throws, naming
 *     them and their timestamps and offering node=latest and node=trusted;
 *   - latest: the highest node list-nodes lists, below the first id that
 *     cannot be read ({concept:honest-prefix});
 *   - trusted: L;
 *   - a number: that node.
 *
 * The node chosen must be present, above L or in alive-after(L) (a leftover
 * is refused), with its whole Fenwick path. With L absent there is no
 * default and node=trusted fails, naming the nodes that can be restored.
 * Throws, having changed nothing, if any of this fails. Reads no id but for
 * latest and the waiting nodes' message, which read as list-nodes does.
 */
Node choose_node(RepositoryStructure const &repositoryStructure,
                 std::optional<NodeChoice> choice);

struct RestoreParams
{
    /**
     * The repository secret, exactly when encryption is enabled, found
     * before restore() is called, so before anything is sent to the backend
     * (findRepositorySecret(); cryptographic-design.md §5.3): its presence
     * is how restore() knows that encryption is enabled.
     */
    keys::RepositorySecret const *secret = nullptr;
    /** As choose_node() returned it. */
    Node node;
};

struct ExportParams
{
    /** As RestoreParams::secret. */
    keys::RepositorySecret const *secret = nullptr;
    /** Never null. */
    std::unique_ptr<ExternalCommand> importCommand;
    /** The node exported up to (inclusive), as choose_node() returned it. */
    Node node;
};

struct ShowInitParams
{
    // Output as null-separated values?
    bool nullsep = false;
};


/** list-nodes' show= (design.md §8.3): which bare node numbers to print. */
enum class ListNodesShow { trusted, quarantined, all };

void show_init(RepositoryStructure const &repositoryStructure,
              ShowInitParams const &initCmdParams);

/** show-mirror-config (design.md §8.12). */
void show_mirror_config(RepositoryStructure const &repositoryStructure, bool nullsep);

/**
 * set-mirror-config (design.md §8.11): replaces mirror-config by
 * mirrorConfig, whose arguments the caller has checked. Refuses, changing
 * nothing, a repository with no mirror-config.
 */
void set_mirror_config(RepositoryStructure &repositoryStructure, MirrorConfig const &mirrorConfig);

/**
 * snapshot (design.md §8.1). The backend is asked for its version, which
 * each node records ({concept:backend-version}, §3.2), before anything is
 * changed; if it cannot say, snapshot fails, or with ignoreVersionFailure
 * goes ahead, recording what was collected and the failure.
 */
void snapshot(RepositoryStructure &repositoryStructure,
              RepositoryParams const &repositoryParams,
              BackendDriver &backendDriver,
              bool ignoreVersionFailure);

/**
 * discard (design.md §8.16): drops every present node above after, the
 * breadcrumb written first, so that the repository can carry on from the
 * highest node left, g. With none above after, says so and changes nothing.
 * backendDriver is null if no dataset was given; with one, the dropped nodes'
 * backend snapshots are destroyed there too, and an interrupted snapshot's.
 *
 * Throws, having changed nothing, if g cannot be carried on from, or, with a
 * dataset, if the repository is a mirror, the dataset does not hold g's
 * backend snapshot, or the id of a node above after cannot be read. Throws
 * if a write, a destroy or a deletion fails; run again, it finishes.
 */
void discard(RepositoryStructure &repositoryStructure,
             Node after,
             BackendDriver *backendDriver);

/**
 * snapshot-import (design.md §8.5). afterInitialReceive, if not null, is run by
 * the import of node 0 once its receive has ended, before the node is built
 * (step 4). ignoreVersionFailure: as snapshot's.
 */
void snapshot_import(RepositoryStructure &repositoryStructure,
                     RepositoryParams const &repositoryParams,
                     BackendDriver &backendDriver,
                     ExternalCommand const *afterInitialReceive,
                     bool ignoreVersionFailure);

/**
 * restore (design.md §8.4), of params.node. Every id on its Fenwick path is
 * read before anything reaches the backend; one that cannot be read fails
 * the restore, naming it. Then each node of the path, in increasing order,
 * is received unless its backend snapshot is already in the dataset.
 */
void restore(RepositoryStructure &repositoryStructure,
             BackendDriver &backendDriver,
             RestoreParams const &params);

/**
 * export-repository (design.md §8.5), up to exportParams.node: the present
 * nodes of its alive-after set, in increasing order, each to its own run of
 * the import command. Every id to replay is read first. One that cannot be
 * read on the node's Fenwick path fails the export before any command is
 * started; one off it is left out, with every node to replay whose Fenwick
 * path contains it, and PARTIAL_FUNCTIONALITY is returned
 * ({concept:honest-prefix}).
 */
[[nodiscard]] ExitStatus export_repository(RepositoryStructure const &repositoryStructure,
                                           ExportParams const &exportParams);

/**
 * list-nodes (design.md §8.3). Never changes anything, and does not
 * evaluate quarantine: the breadcrumb head L (with no breadcrumb, the
 * highest present node) and the present nodes of alive-after(L) are
 * trusted, those above L quarantined, the rest left over. With no show, a
 * table for humans of every node; with one, bare node numbers. Nothing is
 * listed from the first node whose id cannot be read up
 * ({concept:honest-prefix}), and then PARTIAL_FUNCTIONALITY is returned.
 * Warnings go to standard error and never change the output.
 */
[[nodiscard]] ExitStatus list_nodes(RepositoryStructure const &repositoryStructure,
                                    std::optional<ListNodesShow> show);

/**
 * dump-backend-versions (design.md §8.17, {concept:backend-version}): on
 * standard output, for each present node in increasing order, a heading at
 * the margin, `=== Node <n> (<timestamp>) ===`, then the backend's version
 * text its id records, indented by four spaces and escaped as text from
 * outside is; or, at the margin, diffmonger's own words in its place:
 * `(same as node <m>)`, m being the last node whose text was shown,
 * `(empty)`, or `(cannot be read: …)`. secret is the repository secret,
 * exactly when encryption is enabled (as RestoreParams::secret).
 *
 * A text that cannot be read does not stop the dump; nothing is dumped from
 * the first node whose id cannot be read up ({concept:honest-prefix}).
 * Either returns PARTIAL_FUNCTIONALITY, with a warning on standard error.
 * Never changes anything.
 */
[[nodiscard]] ExitStatus dump_backend_versions(RepositoryStructure const &repositoryStructure,
                                               keys::RepositorySecret const *secret);

/**
 * verify (design.md §8.15): that the repository is whole, with no key. Checks
 * the layout, the checksum of every file ({concept:file-checksum}), the
 * identity (R13, R14: initargs, and mirror-config with parseMirrorConfig,
 * parsed; every key slot valid), that the breadcrumb's head is present
 * (R5), and for each present node, in increasing order, its id and session
 * key, its Fenwick path (R7), its timestamp (R11) and its blob against the
 * checksum in its id. Throws at the first problem, naming it. Never changes
 * anything, and does not evaluate quarantine.
 */
void verify(RepositoryStructure const &repositoryStructure,
            std::function<void(MirrorConfig const &)> const &parseMirrorConfig);

}

#endif
