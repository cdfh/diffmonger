#ifndef DIFFMONGER_NODE_UTIL_HPP
#define DIFFMONGER_NODE_UTIL_HPP

/**
 * \file NodeUtil.hpp
 * \brief What is done with nodes beyond the type itself (Node.hpp): sets of
 * them, the questions asked of a set, and how they are written in messages.
 * Look here before writing a helper about nodes, so that none is written
 * twice.
 */

#include "Node.hpp"

#include <ranges>
#include <set>
#include <string>
#include <string_view>

namespace diffmonger {

/**
 * A set of nodes, in increasing order: among others, the listing of
 * snapshots/ ({concept:dir-listing-for-mirror},
 * {concept:dir-listing-for-snapshotting}). A set, so that being sorted and
 * without duplicates is the type's, never a caller's precondition.
 */
using NodeSet = std::set<Node>;

/**
 * The numbers of nodes, in the range's order, separated by separator: for a
 * message. Not for list-nodes's own output, which prints a node per line, of
 * a listing of any size (design.md §8.3).
 */
template <std::ranges::input_range Nodes>
std::string node_list(Nodes const &nodes, std::string_view const separator = " ")
{
    std::string out;
    bool first = true;
    for (Node const k: nodes)
    {
        if (!first)
            out += separator;
        first = false;
        out += std::to_string(k.value);
    }
    return out;
}

/** The members of n's Fenwick path, n included, that are not in present. */
inline NodeSet missing_from_fenwick_path(Node const n, NodeSet const &present)
{
    NodeSet missing;
    n.fenwick_path_inc_root([&] (Node const k)
    {
        if (!present.contains(k))
            missing.insert(k);
    });
    return missing;
}

/**
 * Whether every node of n's Fenwick path, n included, is in present: whether
 * n can be restored from it (design.md §1).
 */
inline bool fenwick_path_present(Node const n, NodeSet const &present)
{
    return missing_from_fenwick_path(n, present).empty();
}

/**
 * The nodes of present dead at head: every k ≤ head with k ∉ alive-after(head)
 * (design.md §1, the leftovers, and §6 step 3). The pruning routine deletes
 * them in decreasing order, so it takes them reversed.
 */
inline NodeSet dead_at(Node const head, NodeSet const &present)
{
    // alive-after(head) holds at most about 128 nodes (design.md §1,
    // property 7).
    NodeSet alive;
    head.alive_after([&] (Node const k) { alive.insert(k); });

    NodeSet out;
    for (auto it = present.begin(); it != present.end() && *it <= head; ++it)
        if (!alive.contains(*it))
            out.insert(*it);
    return out;
}

}

#endif
