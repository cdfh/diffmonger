#include "Discovery.hpp"

#include "CorruptRepository.hpp"
#include "assert.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <string>

namespace diffmonger::discovery {

namespace {

void check_rate(duration_t const m)
{
    if (m < duration_t::zero())
        throw std::runtime_error(
            "Quarantine rate (min-duration-between-snapshots) is negative");
}

}

timestamp_t saturating_add(timestamp_t const a, Node::value_t const steps,
                           duration_t const m)
{
    check_rate(m);

    if (steps == 0 || m == duration_t::zero())
        return a;

    using rep = timestamp_t::rep;
    static_assert(std::is_same_v<rep, int64_t>);
    rep const max = std::numeric_limits<rep>::max();

    // The room above a, computed in unsigned arithmetic, where it is exact
    // for every a (negative ones included): max − a ≤ 2^64 − 1.
    uint64_t const headroom =
        static_cast<uint64_t>(max) - static_cast<uint64_t>(a.time_since_epoch().count());
    uint64_t const step = static_cast<uint64_t>(m.count());

    if (steps > headroom/step)
        return timestamp_t{duration_t{max}};

    // steps·step ≤ headroom, so the sum is at most max: the conversion back
    // is exact (modular unsigned addition, then a value in range).
    uint64_t const sum =
        static_cast<uint64_t>(a.time_since_epoch().count()) + steps*step;
    return timestamp_t{duration_t{static_cast<rep>(sum)}};
}

timestamp_t effective_now(Breadcrumb const &breadcrumb, timestamp_t const now)
{
    return std::max(breadcrumb.last_trusted_node_authorised_at, now);
}

timestamp_t cutoff(Breadcrumb const &breadcrumb, duration_t const m,
                   Node const n)
{
    Node const l = breadcrumb.head();
    if (n < l)
        throw std::invalid_argument("cutoff(N) needs N >= L");
    return saturating_add(breadcrumb.last_trusted_node_authorised_at,
                          n.value - l.value, m);
}

bool passes(Breadcrumb const &breadcrumb, duration_t const m,
            timestamp_t const now, Node const n)
{
    return cutoff(breadcrumb, m, n) <= effective_now(breadcrumb, now);
}

Breadcrumb breadcrumb_for_move(Breadcrumb const &breadcrumb,
                               duration_t const m,
                               timestamp_t const now,
                               Node const h,
                               timestamp_t const ts_h)
{
    Node const l = breadcrumb.head();
    always_assert(h > l, "breadcrumb_for_move: the new head is above L");

    timestamp_t const a = breadcrumb.last_trusted_node_authorised_at;
    timestamp_t const e = effective_now(breadcrumb, now);
    timestamp_t const cut = cutoff(breadcrumb, m, h);

    always_assert(cut <= e, "breadcrumb_for_move: the new head passes quarantine");

    Breadcrumb const out{
        .untrusted_begin = h.next(),
        .last_trusted_node_authorised_at = std::max(cut, std::min(ts_h, e)),
    };

    // Invariant R3, and design.md §5.1: the source's timestamp cannot push
    // A_new below cutoff(H) or above E; neither L nor A decreases.
    always_assert(cut <= out.last_trusted_node_authorised_at,
                  "R3: cutoff(H) <= A_new");
    always_assert(out.last_trusted_node_authorised_at <= e, "R3: A_new <= E");
    always_assert(a <= out.last_trusted_node_authorised_at, "R3: A <= A_new");
    always_assert(out.untrusted_begin > breadcrumb.untrusted_begin,
                  "R3: untrusted_begin increases");
    return out;
}

Breadcrumb first_breadcrumb(Node const h, timestamp_t const ts_h,
                            timestamp_t const now)
{
    return Breadcrumb{
        .untrusted_begin = h.next(),
        .last_trusted_node_authorised_at = std::min(ts_h, now),
    };
}

Outcome
discover(std::optional<Breadcrumb> const breadcrumb,
         duration_t const mindur,
         timestamp_t const now,
         NodeSet present,
         ReadTimestamp const &read_timestamp)
{
    check_rate(mindur);

    // Step 1, with no breadcrumb (design.md §3.4): every present node is
    // trusted, and the highest is the head. Quarantine does not apply.
    if (!breadcrumb)
    {
        if (present.empty())
            return Outcome{};

        // In every state without a breadcrumb (invariant R12), every node
        // arrived after its Fenwick path and nothing has been deleted, so
        // the highest node has its Fenwick path (R7). If it does not, the
        // repository was changed from outside: corrupt.
        Node const h = *present.rbegin();
        timestamp_t const ts_h = read_timestamp(h);
        if (auto const missing = missing_from_fenwick_path(h, present); !missing.empty())
            throw CorruptRepository(
                "There is no breadcrumb, and node " + std::to_string(h.value)
                + ", the highest node, lacks part of its Fenwick path (missing: "
                + node_list(missing) + "; invariant R7): the repository has been changed"
                " from outside diffmonger; nothing was changed");

        return Outcome{
            .head = h,
            .breadcrumb_to_write = first_breadcrumb(h, ts_h, now),
            .quarantined = {},
        };
    }

    // Step 2. The breadcrumb head is always present, because the pruning
    // routine moves the breadcrumb before it deletes, and nothing deletes
    // the head while the breadcrumb names it (design.md §3.4, §5.1); no
    // interruption can make it absent (R5). Its id is read, which checks
    // that. If it is absent, the repository was changed from outside:
    // corrupt.
    Node const l = breadcrumb->head();
    if (!present.contains(l))
        throw CorruptRepository(
            "Node " + std::to_string(l.value) + ", the breadcrumb's head, is"
            " absent (invariant R5): the repository has been changed from"
            " outside diffmonger; nothing was changed");
    timestamp_t const ts_l = read_timestamp(l);

    // Step 3: the largest eligible node above L. Nodes are tried from the
    // highest down, so the first eligible one is the answer, and an id is
    // read only for a node that passes quarantine and has its Fenwick path.
    // (Whether N passes depends only on N, so the outcome is the same as
    // reading every id above L.) The Fenwick path is checked although R7
    // guarantees it, so that a repository damaged from outside is never
    // pruned on the strength of a node that cannot be restored (§5.2).
    std::optional<Node> h;
    std::optional<timestamp_t> ts_h;
    for (auto it = present.rbegin(); it != present.rend() && *it > l; ++it)
    {
        if (!passes(*breadcrumb, mindur, now, *it))
            continue;
        if (!fenwick_path_present(*it, present))
            continue;
        h = *it;
        ts_h = read_timestamp(*it);
        break;
    }

    Outcome out;
    if (h)
    {
        // R11 (timestamps never decrease) gives ts(L) <= ts(H) (R3):
        // ingestion refuses a node that would break it (§9.2), and snapshot
        // reuses the previous timestamp when the clock has gone backwards
        // (§3.2). So only outside interference with the ids can break it.
        // That is a fault of the repository, not of the code, so it is
        // checked, not asserted, and nothing is changed (§5.2, principle 2).
        if (*ts_h < ts_l)
            throw CorruptRepository(
                "The id of node " + std::to_string(h->value)
                + " has an earlier timestamp than that of node "
                + std::to_string(l.value) + ", the breadcrumb's head, which"
                " is below it (invariant R11):"
                " the repository has been changed from outside diffmonger;"
                " nothing was changed");

        out.breadcrumb_to_write =
            breadcrumb_for_move(*breadcrumb, mindur, now, *h, *ts_h);
        always_assert(fenwick_path_present(*h, present),
                      "R5: the new head is present with its whole Fenwick path");
        out.head = h;
    } else
    {
        out.head = l;
    }

    out.quarantined.insert(present.upper_bound(*out.head), present.end());

    return out;
}

}
