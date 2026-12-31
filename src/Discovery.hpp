#ifndef DIFFMONGER_DISCOVERY_HPP
#define DIFFMONGER_DISCOVERY_HPP

/**
 * \file Discovery.hpp
 * \brief Discovery and per-number quarantine (design.md §5), as pure code
 * over a set of node numbers. The questions asked of a set of nodes (dead_at(),
 * missing_from_fenwick_path(), …) are NodeUtil.hpp's.
 *
 * Nothing here touches a repository, the clock or the backend: the caller
 * passes the breadcrumb, the quarantine rate, the time and the listing of
 * `snapshots/`, and a function that reads a node's timestamp from its `id`.
 * So the whole of the rule can be tested with an injected clock
 * (test/discovery.cpp), and the pruning routine (design.md §6) and
 * `snapshot` (§8.1) share one implementation of each primitive.
 */

#include "Formats.hpp"
#include "Node.hpp"
#include "NodeUtil.hpp"

#include <chrono>
#include <functional>
#include <optional>

namespace diffmonger::discovery {

/** The quarantine rate m, `min-duration-between-snapshots` (design.md §3.5). */
using duration_t = std::chrono::nanoseconds;

/**
 * Reads the timestamp `ts(N)` from node N's `id`.
 *
 * Throws a std::runtime_error if the `id` cannot be read: it is malformed
 * (design.md §3.2), or an I/O error stops it being read. Discovery does not
 * catch it: it throws too, having changed nothing, since it changes nothing
 * ever, and the command fails. It is called only for nodes that are
 * present.
 */
using ReadTimestamp = std::function<timestamp_t(Node)>;

/**
 * `a + steps·m`, saturating at the largest timestamp instead of
 * overflowing (design.md §5.1). `m` must not be negative.
 */
timestamp_t saturating_add(timestamp_t a, Node::value_t steps, duration_t m);

/** `E = max(A, now)`, the effective now (design.md §5.1). */
timestamp_t effective_now(Breadcrumb const &breadcrumb, timestamp_t now);

/** `cutoff(N) = A + (N − L)·m`, saturating (design.md §5.1). `N ≥ L`. */
timestamp_t cutoff(Breadcrumb const &breadcrumb, duration_t m, Node n);

/** `passes(N) ⇔ cutoff(N) ≤ E` (design.md §5.1). `N ≥ L`. */
bool passes(Breadcrumb const &breadcrumb, duration_t m, timestamp_t now,
            Node n);

/**
 * The breadcrumb for a move of HEAD from the breadcrumb's head L to `h > L`
 * (design.md §5.1):
 *
 *     (h + 1,  max(cutoff(h), min(ts(h), E)))
 *
 * Also the breadcrumb `snapshot` writes for its node `h`, with `m = 0`
 * (design.md §8.1). Asserts the bounds of invariant R3:
 * `cutoff(h) ≤ A_new ≤ E`, `A ≤ A_new` and `untrusted_begin` increasing.
 */
Breadcrumb breadcrumb_for_move(Breadcrumb const &breadcrumb, duration_t m,
                               timestamp_t now, Node h, timestamp_t ts_h);

/**
 * The first breadcrumb of a repository, for head `h`, when there is none
 * (design.md §3.4, §5.1, §8.1): `(h + 1, min(ts(h), now))`.
 */
Breadcrumb first_breadcrumb(Node h, timestamp_t ts_h, timestamp_t now);

/** What discovery found (design.md §5.2 step 4). */
struct Outcome
{
    /**
     * HEAD. Nothing only when there is no breadcrumb and no node is present:
     * then there is nothing to trust, write or delete.
     */
    std::optional<Node> head;
    /**
     * The breadcrumb to write: present when HEAD moves (`head > L`, or there
     * was no breadcrumb and a node is present), and absent when it does not,
     * in which case the breadcrumb is not written and A stays as it is.
     */
    std::optional<Breadcrumb> breadcrumb_to_write;
    /** The present nodes above HEAD: still quarantined. */
    NodeSet quarantined;
};

/**
 * Discovery (design.md §5.2): where HEAD may move.
 *
 * `breadcrumb` is the content of `breadcrumb/cur`, or nothing if there is
 * none. `mindur` is the quarantine rate: the `mirror-config`'s for
 * `receive`, zero for `trust-all-and-prune`. `now` is the mirror's clock.
 * `present` is the listing of `snapshots/`. Everything is passed by value, and nothing is changed: not the
 * repository, and not the caller's state.
 *
 * A node N above L is eligible when it passes quarantine and its whole
 * Fenwick path is present. HEAD is the largest
 * eligible node, or L if there is none. With no breadcrumb, HEAD is the
 * highest present node and quarantine does not apply.
 *
 * Throws CorruptRepository if the repository breaks an invariant that no
 * interruption can break, only outside interference or an incomplete copy
 * (design.md §5.2): the breadcrumb head is absent (R5); with no breadcrumb,
 * the highest node lacks part of its Fenwick path (R7, R12); or HEAD would
 * move to a node whose timestamp is below L's (R11). Passes on anything
 * `read_timestamp` throws, a malformed `id` included. Diffmonger never
 * tries to recover from corruption: nothing has been changed, and the
 * command fails (§11 principles 1 and 2).
 */
Outcome
discover(std::optional<Breadcrumb> breadcrumb,
         duration_t mindur,
         timestamp_t now,
         NodeSet present,
         ReadTimestamp const &read_timestamp);

}

#endif
