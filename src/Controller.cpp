#include "Controller.hpp"
#include "BackendDriver.hpp"
#include "EncryptionUtil.hpp"
#include "RepositoryParams.hpp"
#include "RepositoryStructure.hpp"
#include "KeyPair.hpp"
#include "sysutil.hpp"
#include "Trust.hpp"
#include "assert.hpp"

#include <diffmonger/util/PidOwner.hpp>
#include <diffmonger/util/misc.hpp>
#include <diffmonger/util/Serialisation.hpp>
#include <diffmonger/util/ioutil.hpp>

#include <filesystem>
#include <functional>
#include <vector>
#include <set>
#include <iostream>
#include <span>
#include <tuple>
#include <array>
#include <future>
#include <thread>

#include <unistd.h>
#include <error.h>


namespace diffmonger {

namespace {

using Snapshot = BackendDriver::SnapshotId::Encoded;

struct MissingNode : std::runtime_error
{
    MissingNode(Node const node)
        : runtime_error("Missing node: " + std::to_string(node.value)),
          node(node)
    {}

    Node const node;
};

void store_snapshot(RepositoryStructure &repositoryStructure,
                    Node const node,
                    RepositoryStructure::timestamp_t timestamp,
                    BackendDriver::SnapshotId const &snapshotId,
                    BackendDriver::SnapshotId const *maybeParentSnapshotId,
                    RepositoryParams const &repositoryParams,
                    BackendDriver &backendDriver)
{
    auto temporarySnapshot = repositoryStructure.checkOutTemporarySnapshot();

    auto const storeSnapshotOrDiff =
        [&] (FdOwner out)
        {
            if (node == Node::initial_value())
                backendDriver.initial(snapshotId, std::move(out));
            else
            {
                if (!maybeParentSnapshotId)
                    throw std::logic_error(
                        "Bug: store_snapshot() not given parent when needed");
                backendDriver.diff(*maybeParentSnapshotId,
                                   snapshotId,
                                   std::move(out));
            }
        };

    RepositoryStructure::NodeEntry::EncryptedSessionKeys encryptedSessionKeys;

    if (repositoryParams.encryption)
    {
        auto driver_to_encryption_pair = FdPipePair::create(O_CLOEXEC);

        std::packaged_task task{
            [fromfd = std::move(driver_to_encryption_pair.read_end),
             tofd = temporarySnapshot.takeFd(),
             keyPairs = repositoryStructure.readKeyPairs()] () mutable
            {
                return
                    encryptToFd(keyPairs, std::move(fromfd), std::move(tofd));
            }};

        auto future = task.get_future();

        // Important: the thread needs to be created /before/ storeSnapshotOrDiff().
        // This is because the latter blocks until the backend process finishes,
        // and so if we've not already set up a consuming end on the pipe,
        // the backendDriver will end up blocking indefinitely once the pipe becomes full.
        std::jthread thread(std::move(task));

        storeSnapshotOrDiff(std::move(driver_to_encryption_pair.write_end));

        encryptedSessionKeys = future.get();
    } else
    {
        storeSnapshotOrDiff(temporarySnapshot.takeFd());
    }

    repositoryStructure.commit(
        std::move(temporarySnapshot),
        node, timestamp, snapshotId.encoded(), std::move(encryptedSessionKeys));
}

std::unique_ptr<BackendDriver::SnapshotId>
nodeToSnapshotId(RepositoryStructure const &repositoryStructure,
                 BackendDriver &backendDriver,
                 Node const node)
{
    return backendDriver.snapshotId(
        repositoryStructure.getEncodedSnapshotId(node).getEncodedSnapshotId());
}

template <typename F>
void prune(RepositoryStructure const &repositoryStructure, F const fremove)
{
    auto const maybe_node = repositoryStructure.getLatestTrustedNode();

    if (!maybe_node)
        return;

    maybe_node->prune([&] (Node const node) { fremove(node); });
}

std::unique_ptr<DecryptedKeyPair>
decryptKeyPair(RepositoryStructure const &repositoryStructure,
               PasswordBuffer const &password)
{
    std::unique_ptr<DecryptedKeyPair> out;
    size_t slot = 0;
    repositoryStructure.withKeyPairs(
        [&] (KeyPair const &keyPair)
        {
            try
            {
                out = std::make_unique<DecryptedKeyPair>(keyPair, password);
            } catch (std::runtime_error const &e)
            {
                // No need to differentiate wrong password from other errors:
                // in either case, the correct course of action is to continue to try
                // other slots.
                std::cerr <<
                    "When decrypting slot " << slot << ": " << e.what() << "\n";
            }
            ++slot;

            return true;
        });
    return out;
}

} // <-- anonymous namespace

void init_repository(std::filesystem::path const &repository_path,
                     Uuid const &repositoryStructureFormatUuid,
                     std::vector<std::string> const &initargs)
{
    auto repositoryStructure =
        RepositoryStructure::createRepository(repository_path, repositoryStructureFormatUuid, initargs);
}

// TODO: Need to check whether exceeding maxKeySlots.
void init_keypair(std::filesystem::path const &repositoryPath,
                  InitKeyPairParams const &initKeyPairParams)
{
    KdfParams params{};

    params.memlimit = initKeyPairParams.memlimit;

    auto const decryptedKeyPair =
        DecryptedKeyPair::generateFromPassphrase(params,
                                                 *initKeyPairParams.password);
    RepositoryStructure::storeKeyPair(repositoryPath, decryptedKeyPair.getKeyPair());
}

void RepositoryParams::verify() const
{
}

namespace {
bool _snapshot(RepositoryStructure &repositoryStructure,
               RepositoryParams const &repositoryParams,
               BackendDriver &backendDriver,
               SnapshotParams const &)
{
    // Regarding not checking for snapshots that exceed the min_seconds_between_snapshots
    // rule:
    //   This function only adds snapshots, it does not itself prune snapshots.
    //   Adding snapshots is safe, so no need to consider invalids when adding snapshots.

    auto const [node, timestamp] = repositoryStructure.getNextSnapshotNodeAndTimestamp();

    // Pruning.
    // Pruning intentionally occurs before taking the snapshot.
    // The comments in tree::prune() prove that the nodes that get pruned shall
    // never be in the fenwick_path() of the given node, and thus,
    // pruning can safely occur prior to storing the snapshot.
    prune(repositoryStructure,
          [&] (Node const node) // Node may have already been pruned; this is okay.
          {
              std::cerr << "Pruning " << node.value << "\n";
              try
              {
                  // Does not throw if non-existing.
                  repositoryStructure.deleteNode(node);

                  // Throws SnapshotDoesNotExist if non-existing.
                  if (auto const maybeSnapshotId =
                      repositoryStructure.tryGetEncodedSnapshotId(node))
                      backendDriver.remove_snapshot(
                          *backendDriver.snapshotId(maybeSnapshotId->getEncodedSnapshotId()));
              }
              // If the snapshot does not exist in the backend,
              // then nodeToSnapshotId() will throw.
              // However, we don't care if it doesn't exist, as we're trying to delete
              // it anyway!
              catch (BackendDriver::SnapshotDoesNotExist const &) {}
          });

    auto const maybeParentSnapshotId =
        node.fenwick_maybe_parent()
        .and_then(
            [&] (Node const parent)
            {
                auto parentSnapshotId =
                    nodeToSnapshotId(repositoryStructure, backendDriver, parent);
                if (!backendDriver.exists(*parentSnapshotId))
                    throw
                        BackendDriver::SnapshotDoesNotExist(
                            *parentSnapshotId,
                            std::string("Parent snapshot (")
                            .append(parentSnapshotId->pretty())
                            .append(") does not exist; "
                                    "it must be created by restoring to the dataset."));
                return std::optional{std::move(parentSnapshotId)}; })
        .value_or(nullptr);

    auto const [snapshot, already_old] =
        backendDriver.snapshot(node, repositoryStructure.getRepositoryUuid());

    store_snapshot(repositoryStructure,
                   node,
                   timestamp,
                   *snapshot,
                   maybeParentSnapshotId.get(),
                   repositoryParams,
                   backendDriver);

    return !already_old;
}}


void snapshot(RepositoryStructure &repositoryStructure,
              RepositoryParams const &repositoryParams,
              BackendDriver &backendDriver,
              SnapshotParams const &params)
{
    while (!_snapshot(repositoryStructure,
                      repositoryParams,
                      backendDriver,
                      params))
        printf("%s\n", "Snapshot was old");
}


// Counterpart to export_repository(). The two commands work together.
void snapshot_import(RepositoryStructure &repositoryStructure,
                     RepositoryParams const &repositoryParams,
                     BackendDriver &backendDriver,
                     SnapshotImportParams const &params)
{
    // Protocol between snapshot_import() and export_repository().
    auto const stdinbytes = ioutil::read2(FdOwner::dup(STDIN_FILENO));

    auto const nodeEntry =
        serialisation::Deserialiser{stdinbytes}.deserialise<RepositoryStructure::NodeEntry>();

    /*
     * TOOD: In the long run, it would be nice to be able to continue from
     * a previous export. However, there are several complexities:
     *   1. On the export side, restore() needs to be told it doesn't need to
     *      restore each node (which is expensive).
     *   2. If the stored snapshot was created (i.e., due to params.create_snapshot),
     *      then we need to be sure the stored snapshot truely corresponds to the
     *      snapshot currently being restored.
     *      This is probably best done by adding a member to Encoded
     *      (which needs to be interpretable by the Controller, not just the BackendDriver)
     *      that stores the origin SnapshotId, if one exists.
     *      An origin exists if and only if a snapshot is created
     *      (i.e., with BackendDriver::snapshot()) by snapshot_import()
     *      Note that if the stored snapshot was adaptod by snapshot_import()
     *      (rather than being created),
     *      then everything is easy, as the binary encoded representation
     *      does not change after adoption, so it's trivial to verify the already
     *      stored snapshot corresponds to the currently restored snapshot.
     */
    if (repositoryStructure.nodeExists(nodeEntry.getNode()))
        throw std::runtime_error("Cannot import snapshot: node already exists");

    auto const snapshotId =
        params.create_snapshot
        // Node created by /creating/ a new snapshot.
        ? backendDriver.snapshot(nodeEntry.getNode(),
                                 repositoryStructure.getRepositoryUuid()).first
        // Node created by /adopting/ the existing snapshot.
        : backendDriver.snapshotId(nodeEntry.getEncodedSnapshotId());

    auto const maybeParentSnapshotId =
        nodeEntry.getNode().fenwick_maybe_parent()
        .transform(
            [&] (Node const parent)
            {
                return nodeToSnapshotId(repositoryStructure, backendDriver, parent);
            })
        .value_or(nullptr);

    // Note: no need to prune after calling store_snapshot():
    // the exporting command will have only exported alive snapshots.
    store_snapshot(repositoryStructure,
                   nodeEntry.getNode(),
                   nodeEntry.getTimestamp(),
                   *snapshotId,
                   maybeParentSnapshotId.get(),
                   repositoryParams,
                   backendDriver);
}


void restore(RepositoryStructure const &repositoryStructure,
             RepositoryParams const &repositoryParams,
             BackendDriver &backendDriver,
             RestoreParams const &params,
             bool const restore_all_available_nodes,
             std::function<void(BackendDriver::SnapshotId const &,
                                RepositoryStructure::NodeEntry const &)>
             const &uponEachSnapshot = {})
{
    std::unique_ptr<DecryptedKeyPair> const decryptedKeyPair =
        repositoryParams.encryption
        ? decryptKeyPair(
            repositoryStructure,
            params.password
            ? *params.password
            : throw std::runtime_error("Password needed but not given"))
        : std::unique_ptr<DecryptedKeyPair>{};

    auto const decrypted =
        [&] (RepositoryStructure::NodeEntry const &nodeEntry, auto const &f)
        {
            auto input = repositoryStructure.createPayloadFdForReading(nodeEntry.getNode());

            if (decryptedKeyPair)
            {
                fprintf(stderr, "encryption enabled for repository %s\n",
                        repositoryStructure.getRepository().c_str());

                auto decryption_to_driver_pair = FdPipePair::create();

                std::packaged_task task{
                    [fromfd=std::move(input),
                     tofd=std::move(decryption_to_driver_pair.write_end),
                     encryptedSessionKeys=nodeEntry.getEncryptedSessionKeys(),
                     &decryptedKeyPair=*decryptedKeyPair] () mutable
                    {
                        decryptFromFd(decryptedKeyPair,
                                      encryptedSessionKeys,
                                      std::move(fromfd), std::move(tofd));
                    }};

                auto future = task.get_future();

                std::jthread thread(std::move(task));

                f(std::move(decryption_to_driver_pair.read_end));

                future.get();
            } else
            {
                fprintf(stderr, "no encryption enabled\n");
                f(std::move(input));
            }
        };

    // Invariant: Shall always be self contained
    // (i.e., set contains every node's fenwick parent, up to the root).
    std::set<Node> nodes;

    if (!restore_all_available_nodes)
    {
        params.node.fenwick_path_inc_root([&] (Node const node) { nodes.emplace(node); });
    } else
    {
        // Do not do the following:
        //   alive_after(node.value, [&] (size_t const node) { nodes.emplace_back(node); });
        // Because if node is historic, then even though the Fenwick path for the given
        // node may exist in the repository, the diffmonger nodes that would have been
        // alive when the given node was current (i.e., as given by alive_after(node, ...))
        // may no longer be alive (e.g., for zfs, it's impossible to restore a tree
        // snapshot structure; fundamentally, only linear histories can be reconstructed,
        // and so only the Fenwick parents are guranateed to exist).
        // The act of least surprise is to restore all snapshots that are available,
        // up to and including the given node. If fewer are desired, the user should specify
        // required_nodes_only.

        // Iterates in increasing order.
        for (Node const node: repositoryStructure.getNodesIncludingUntrusted(params.node.next()))
        {
            always_assert(node <= params.node, "restore: node <= params.node");
            always_assert(
                (node == Node::initial_value()) || nodes.contains(node.fenwick_parent()),
                "restore: nodes don't contain fenwick parent");

            nodes.emplace(node);
        }
    }

    for (auto const node: nodes)
    {
        auto const nodeEntry = repositoryStructure.getEncodedSnapshotId(node);
        auto const snapshotId = backendDriver.snapshotId(nodeEntry.getEncodedSnapshotId());

        std::cerr << "restoring snapshot: " + snapshotId->pretty_diagnostics() << std::endl;
        if (!backendDriver.exists(*snapshotId) || !params.skip_existing)
        {
            decrypted(
                nodeEntry,
                [&] (FdOwner in)
                {
                    if (node == Node::initial_value())
                        backendDriver.restoreInitial(
                            *snapshotId,
                            std::move(in));
                    else
                        backendDriver.restoreDiff(
                            *nodeToSnapshotId(repositoryStructure, backendDriver,
                                              node.fenwick_parent()),
                            *snapshotId,
                            std::move(in));

                });
        } else std::cerr << "(skipped)\n";

        if (uponEachSnapshot)
            uponEachSnapshot(*snapshotId, nodeEntry);
    }
}


void restore(RepositoryStructure &repositoryStructure,
             RepositoryParams const &repositoryParams,
             BackendDriver &backendDriver,
             RestoreParams const &params)
{
    restore(repositoryStructure, repositoryParams, backendDriver, params, false);
}


void prune_repository(RepositoryStructure &repositoryStructure,
                      RepositoryParams const &repositoryParams,
                      PruneParams const &)
{
    using timestamp_t = RepositoryStructure::timestamp_t;
    auto const now = timestamp_t::clock::now();
    /*
     * Note: the following loop does pruning,
     * then calls RepositoryStructure::writeBreadcrumb().
     * Tempting as it may be, writeBreadcrumb() must not be refactored out of the loop
     * (i.e., so as to be called only once upon the loop's completion).
     * This is because the repository invariants must be maintained on the filesystem
     * so that, if at any point the process is spontaneously terminated,
     * the repository on-filesystem is in a valid state.
     */
    while (1)
    {
        auto const &breadcrumb = repositoryStructure.getBreadcrumb();
        auto const maybe_snapshot =
            repositoryStructure.tryGetEncodedSnapshotId(breadcrumb.untrusted_begin);

        if (!maybe_snapshot)
            break;

        auto const maybe_updated_breadcrumb =
            trust::maybeUpdateBreadcrumb(
                repositoryStructure,
                breadcrumb,
                *maybe_snapshot,
                std::chrono::duration_cast<timestamp_t::duration>(
                    std::chrono::seconds{repositoryParams.min_seconds_between_snapshots}),
                now);
        if (!maybe_updated_breadcrumb)
            break;
        breadcrumb.untrusted_begin.prune(
            [&] (Node const node)
            {
                repositoryStructure.deleteNode(node);
            });
        repositoryStructure.writeBreadcrumb(*maybe_updated_breadcrumb);
    }
}

ExitStatus export_repository(RepositoryStructure &repositoryStructure,
                             RepositoryParams const &repositoryParams,
                             BackendDriver &backendDriver,
                             ExportParams const &exportParams)
{
    RestoreParams const restoreParams {
        .password = exportParams.password,
        .node = exportParams.node,
        .skip_existing = false
    };

    if (exportParams.importCommand.empty())
        throw std::runtime_error("Invalid command: empty command");

    restore(
        repositoryStructure,
        repositoryParams,
        backendDriver,
        restoreParams,
        true,
        [&] (BackendDriver::SnapshotId const &,
             RepositoryStructure::NodeEntry const &nodeEntry)
        {
            // O_CLOEXEC is important: the child (from systemvp3())
            // can't have access to the write end
            // (or else it will never receive EOF when reading from the read end).
            auto pipePair = FdPipePair::create(O_CLOEXEC);

            with_null_terminated_array_of_cstrs2(
                exportParams.importCommand,
                [&] (char const * const * const argv)
                {
                    PidOwner child = systemvp3(exportParams.importCommand.front().c_str(),
                                               argv,
                                               std::move(pipePair.read_end));

                    std::vector<std::byte> serialised;
                    serialisation::Serialiser{serialised}.serialise(nodeEntry);

                    // Protocol between export_repository() and snapshot_import().
                    ioutil::write2(std::move(pipePair.write_end), serialised);

                    try
                    {
                        child.wait_or_throw();
                    } catch (std::runtime_error const &e)
                    {
                        throw std::runtime_error(
                            "Snapshot command failed: " + std::string(e.what()));
                    }
                });
        });

    // Possibly error exit statuses should reflect whether the destination
    // repository got touched.
    return ExitStatus::SUCCESS;
}

void show_init(RepositoryStructure const &repositoryStructure,
               ShowInitParams const &showInitParams)
{
    auto const initargs = repositoryStructure.getInitArgs();

    if (showInitParams.nullsep)
    {
        for (auto const &initarg: initargs)
            printf("%s%c", initarg.c_str(), '\0');
    } else
    {
        auto pid = PidOwner::runInChild(
            [&]
            {
                std::vector<char const *> args = {
                    "bash",
                    "-c",
                    "printf '%q' \"$0\"; "
                    "printf ' %q' \"$@\"; "
                    "printf '\n'" };
                for (auto const &initarg: initargs)
                    args.push_back(initarg.c_str());
                args.push_back(nullptr);

                execvp(args[0], const_cast<char **>(args.data()));
                ::error(EXIT_FAILURE, errno, "Could not run bash");
            });

        pid.wait_or_throw();
    }
}

void list_nodes(RepositoryStructure const &repositoryStructure,
                RepositoryParams const &repositoryParams,
                ListNodesParams const &listNodesParams)
{
    (void) repositoryParams;

    auto const nodes = repositoryStructure.getNodesIncludingUntrusted();

    for (const auto &node : nodes)
    {
        std::cout << node.value;

        if (listNodesParams.show_timestamps)
        {
            auto const encoded = repositoryStructure.getEncodedSnapshotId(node);

            std::time_t const tt =
                RepositoryStructure::timestamp_t::clock::to_time_t(encoded.getTimestamp());

            std::tm tm = *std::gmtime(&tt);

            std::cout << std::put_time(&tm, "\t%Y-%m-%d-%Hh%Mm-UTC");
        }

        std::cout << "\n";
    }

}

}
