#ifndef DIFFMONGER_HPP
#define DIFFMONGER_HPP

#include <cstdint>
#include <cassert>
#include <stdexcept>

/**
 * \file diffmonger.hpp
 * \brief Low-level primitives for diffmonger's tree structure.
 *
 */


namespace diffmonger::tree {

/**
 * The largest node number the tree supports;
 * every function here refuses a larger node.
 * This simplifies arithmetic, which doesn't have to worry about integer overflows:
 * below 2^62, T(k) = k + 3·LSB(k) fits in 64 bits (with LSB(k) = 2^m, m ≤ 61,
 * k ≤ 2^62 − 2^m, so T(k) ≤ 2^62 + 2^(m + 1) ≤ 2^63), while T(2^62) = 2^64.
 * A repository holds nodes below it (design.md §3.2).
 */
inline constexpr uint64_t max_node = (uint64_t(1) << 62) - 1;

inline void check_node(uint64_t const node)
{
    if (node > max_node)
        throw std::invalid_argument("Node too big");
}

/**
 * Calls the functor on the nodes of the Fenwick path from, but not including,
 * the root to the given node in decreasing order.
 */
template <typename F>
void fenwick_path_exc_root(uint64_t node, F &&f)
{
    check_node(node);

    for (; node; node -= node & -node)
        f(node);
}

template <typename F>
void fenwick_path_inc_root(uint64_t const node, F &&f)
{
    fenwick_path_exc_root(node, f);
    f(0);
}

/**
 * Returns the parent of the given node, or returns the given node itself if it
 * is already the root.
 */
inline uint64_t fenwick_parent(uint64_t const node)
{
    check_node(node);

    return node - (node & -node);
}

/**
 * Calls the given function on each node that should be alive just after the
 * creation of the given node.
 * The function is called in order, with the node value monotonically decreasing
 * from the given node, down to the 0 node.
 *
 * The nodes that will be enumerated are those of the alive set,
 *
 * $$A_n = \{0\} \cup \left\{0 < k \leq n \: | \: k + 3 \operatorname{LSB}(k) \: > \: n\right\}.$$
 */
template <typename F>
void alive_after(uint64_t const node, F &&falive)
{
    check_node(node);

    // Identifies node 0 and the candidates c > 0 such that c <= node and
    // T(c) > node, where T(c) = time_of_demise(c) = c + 3*LSB(c).

    uint64_t uint_2powm = 1;  // 2^m
    // Invariant on cur, writing h = 2^(m - 1) for half of uint_2powm:
    //   - in the first iteration (m = 0), cur = node;
    //   - in every later one, node >= h and cur = (floor(node/h) - 1)*h,
    //     i.e., cur is h below the greatest multiple of h that is <= node.
    // Thus 0 <= cur <= node, and cur is a multiple of h, though not always of
    // 2^m: for node = 4, cur is 4, 3, 2, 0 as 2^m is 1, 2, 4, 8.
    // This variable can be considered an "anchor".
    uint64_t cur = node;
    while (1)
    {
        // The correspondence of alive_after() and time_of_demise(), in outline
        // (the proof is in design/proofs/Proofs.tex, "Correctness of alive_after").
        //
        // Let Q = floor(node/2^e). A node k = a*2^e with a odd, so that
        // LSB(k) = 2^e, is alive if k <= node < T(k) = (a + 3)*2^e,
        // i.e., if a is Q - 2, Q - 1 or Q. Since a is odd and positive,
        // the alive nodes with LSB 2^e are, for each 2^e <= node:
        //   - if bit e of node is 0 (Q is even): (Q - 1)*2^e.
        //     This is cur in the iteration with m - 1 = e.
        //   - if bit e of node is 1 (Q is odd): Q*2^e, and
        //     (Q - 2)*2^e unless Q = 1.
        //     The former are the nodes of the fenwick path of node, less 0.
        //     The first of them is node itself, which is cur at m = 0, and the
        //     parent of each, (Q - 1)*2^e, is cur in the iteration with
        //     m - 1 = e. Thus cur visits the whole path, down to node 0,
        //     which is always alive.
        //     The latter is candidate in the iteration with m - 2 = e.
        //
        // The if statement below tests whether bit m - 2 of node is 1:
        //   node - cur = h + (node mod h), where h = 2^(m - 1),
        // so it tests for (node mod h) >= h/2. If instead that bit is 0, then
        // candidate is the cur of the previous iteration, for which falive()
        // has already been called.
        // (For m < 2 there is no such bit, and candidate = cur.)
        //
        // The complexity arises from the fact that at any point in time,
        // there is more than one fenwick path active:
        // the primary path (i.e., as fenwick_path_inc_root() would report),
        // and one or more secondary paths that are kept for redundancy and so
        // that there is always an option of rolling-back to a recent restoration point.
        // From time to time, the paths overlap, hence the need for the
        // condition to eliminate the overlap.

        // The invariant on cur.
        assert(uint_2powm == 1
               ? cur == node
               : cur == (node/(uint_2powm >> 1) - 1)*(uint_2powm >> 1));
        assert(node >= cur);
        if ((node - cur) >= ((uint_2powm >> 1) + (uint_2powm >> 2)))
        {
            // Note: no need to check for arithmetic overflow;
            // it's a basic invariant that candidate <= node.
            uint64_t const candidate = cur + (uint_2powm >> 2);
            // If m >= 2, then candidate = (Q - 2)*2^(m - 2),
            // where Q = floor(node/2^(m - 2)).
            assert(candidate <= node);
            if (candidate != cur)
                falive(candidate);
        }
        falive(cur);

        if (cur == 0)
            break;

        // Maintains cur's invariant.
        // Proof:
        // In the first iteration nothing is masked, and cur becomes
        // node - 1 = (floor(node/1) - 1)*1, as the next iteration, whose h is 1,
        // requires; and node >= 1, since cur > 0.
        // In a later one, let Q = floor(node/h), so that cur = (Q - 1)*h.
        // Since cur > 0, Q >= 2, and
        //   cur - 1 = (Q - 2)*h + (h - 1).
        // Masking clears the bits below 2^m = 2*h, which gives
        //   floor((Q - 2)/2)*2^m = (floor(Q/2) - 1)*2^m
        //                        = (floor(node/2^m) - 1)*2^m,
        // and floor(node/2^m) = floor(Q/2) >= 1, i.e., node >= 2^m.
        // This is what the next iteration, whose h is 2^m, requires.
        //
        // Further, successive iterations shall visit every fenwick_parent() of cur.
        // Proof:
        // Observe that (cur - 1) clears LSB(cur) and sets all bits to the right of it,
        // leaving all bits to the left unchanged. If LSB(cur) = 2^j, then
        //   cur - 1 = fenwick_parent(cur) + (2^j - 1),
        // where fenwick_parent(cur) is a multiple of 2^(j + 1), and so of 2^m,
        // since j >= m - 1 (cur is a multiple of h).
        // The masking clears the lowest m bits. If j <= m, this leaves exactly
        // fenwick_parent(cur). Otherwise, it leaves
        //   cur' = fenwick_parent(cur) + 2^j - 2^m,
        // whose LSB is 2^m. As m increases by 1 at each iteration, the next
        // iteration leaves fenwick_parent(cur) + 2^j - 2^(m + 1), and so on,
        // until m reaches j and fenwick_parent(cur) is left. The same then applies
        // to fenwick_parent(cur), and so on, down to 0.
        //
        // Visual note: for Fenwick node n, the node n - 1 is the bottom-most descendent of
        // n's left sibling (that sibling itself, if it is a leaf), or n's parent if n has
        // no left sibling.
        // Successive applications of (- 1) shall either continue to visit descendents of
        // left siblings (but always maintaining the current parent as an ancestor),
        // or shall eventually traverse upwards, at which point the traversal shall
        // eventually visit the current fenwick_parent().
        cur = (cur - 1)&~(uint_2powm - 1);

        // node < 2^62 (check_node()), so in the iteration with uint_2powm = 2^62,
        // whose h is 2^61, cur = (floor(node/2^61) - 1)*2^61 = 0, which ends the
        // loop (above): uint_2powm never reaches 2^63, and this shift never
        // overflows.
        assert(uint_2powm < (uint64_t(1) << 62));
        uint_2powm <<= 1;
    }
}

/**
 * The node shall die upon (i.e., just after) the creation of the returned node.
 * That is, if T = time_of_demise(node), then the given node shall exist in
 * alive_after(T - 1, ...), but shall not exist in alive_after(T, ...).
 * Further, prune(T, ...) shall include the given node.
 * (Both functions refuse an argument greater than max_node, which T may be.)
 *
 * Note that node 0 is a special case and time_of_demise(0) is undefined.
 * Mathematically, this should be interpreted as LSB(0) being undefined.
 */
inline uint64_t time_of_demise(uint64_t const node)
{
    check_node(node);

    if (node == 0)
        throw std::invalid_argument("time_of_demise(0) is undefined");

    // Note:
    // Let node = (2q + 1)*2^(m - 1).
    // Then T(node) = time_of_demise(node) = node + 3*LSB(node)
    //              = (2q + 1)*2^(m - 1) + 3*LSB((2q + 1)*2^(m - 1))
    //              = (2q + 1)*2^(m - 1) + 3*2^(m - 1)
    //              = (2q + 4)*2^(m - 1)
    //              = (q + 2)*2^m
    // (noting that LSB((2q + 1)*2^(m - 1)) = 2^(m - 1) due to 2q + 1 being odd,
    // and thus LSB(2q + 1) = 1).
    // Thus, nodes always die at multiples of 2^m,
    // i.e., multiples of 2*LSB(node).
    //
    // Every node lasts exactly 1.5 times the distance to the next node with
    // the same LSB: the nodes whose LSB is 2^k are those equal to 2^k modulo
    // 2^(k + 1) (Corollary 1 below), so they are 2*LSB(node) apart.
    //
    // Regarding the distribution of a node's lifetime, T(node) - node:
    //
    // Let T(node) = time_of_demise(node) = node + 3*(node & -node)
    //                                    = node + 3*LSB(node)
    //                                    = node + h(node),
    //
    // Corollary 1:
    // LSB(n) = 2^k if and only if n mod 2^(k + 1) = 2^k.
    //
    // Theorem 1:
    // If N is a random variable uniformly distributed over
    // {0, 1, ..., 2^d - 1}, where d >= k + 1, then
    //   Pr(LSB(N) = 2^k) = 2^-(k + 1).
    //
    // Proof:
    // By Corollary 1,
    //   Pr(LSB(N) = 2^k) = Pr(N mod 2^(k + 1) = 2^k).
    // Since N is uniformly distributed over {0, 1, ..., 2^d - 1},
    // the random variable N mod 2^(k + 1) is uniformly distributed over
    // {0, 1, ..., 2^(k + 1) - 1}.
    // Therefore, Pr(N mod 2^(k + 1) = 2^k) = 2^-(k + 1).
    //
    // Corollary 2:
    //   Pr(h(N) = v) = Pr(3*LSB(N) = v)
    //    = { Pr(LSB(N) = 2^k) = 2^-(k + 1) if v = 3*2^k for some integer k,
    //                                      0 <= k < d,
    //        0 otherwise }.
    // (These sum to 1 - 2^-d: the rest is N = 0, for which h is undefined.)

    // i.e., node will survive until being pruned in 3*LSB(node) iterations.
    return node + 3*(node & -node);
}

/**
 * Calls the given functor on each node, in order from greatest first,
 * that should be deleted just after the creation of the given node.
 * None of the deleted nodes shall be present in the Fenwick path of the given node,
 * and so it is also safe for the nodes to be pruned just before computing the snapshot
 * for the given node (see comments for proof).
 */
template <typename F>
void prune(uint64_t const node, F &&fdelete)
{
    check_node(node);

    // This function enumerates all solutions of j for the equation
    //   node = j + 3*LSB(j).
    //
    // diffmonger applies it after the given node is committed (design.md
    // §8.1). Applying it just before would also be safe: the pruned nodes
    // are never on the fenwick_path of the given node, nor on that of node - 1.
    //
    // Proof (design/proofs/Proofs.tex, "Pruned nodes are not on the Fenwick path"):
    // Let T(x) = time_of_demise(x) = x + 3*LSB(x); node 0 never dies.
    // A node's parent dies after the node does. That is, let p = k - LSB(k) be
    // the parent of k. If p != 0, then LSB(p) >= 2*LSB(k), and so
    //   T(p) >= k - LSB(k) + 6*LSB(k) > k + 3*LSB(k) = T(k).
    // Since T(node) > node, and T(node - 1) >= (node - 1) + 3 > node (or
    // node - 1 is 0), every node on either path, other than 0, dies after the
    // creation of the given node. But a pruned node j has T(j) = node.

    for (uint64_t mask = 1; node&(~mask); mask |= mask << 1)
    {   // node > mask, so mask < 2^62 (check_node()): neither mask |= mask << 1
        // nor k <= 2*mask + 2 <= 2^63 (below) overflows.
        assert(mask < (uint64_t(1) << 62));

        // Break if LSB(node) <= mask.
        if (node&mask)
            break;

        // LSB(node) > mask

        // Note: mask != 0
        uint64_t const k = mask + (mask >> 1) + 2; // = mask + 1 + ((mask + 1) >> 1);
                                                 // = MSB(mask) | (MSB(mask) << 1)

        // node:     xxxxx10000...0000
        // k from:   00000000000000011
        //    (mask: 00000000000000001)
        //             ...
        // k until:  0000011000...0000
        //    (mask: 00000011111111111)

        if (node >= k)
        {
            // This fails only for the last k ("k until", above), and only if
            // no x is 1, i.e., node is a power of two: every earlier k is
            // below LSB(node), and the last is 1.5*LSB(node).

            // Proving that time_of_demise(j) == node:
            //
            // Let m = lg(mask + 1) > 0, i.e., so that mask = 2^m - 1
            // LSB(x) = x & -x
            // T(x) = time_of_demise(x) = x + 3*LSB(x)
            // k = 2^m + 2^(m - 1)
            //
            // Since LSB(node) > mask,
            // we have
            //   node = q*2^m,
            // for some integer q, where 2^m = mask + 1.
            // Note that
            //   k = 2^m + 2^(m - 1).
            // Then
            //   j = node - k = q*2^m - 2^m - 2^(m - 1)
            //                = (2q - 2 - 1)*2^(m - 1)
            //                = (2q - 3)*2^(m - 1).
            // Since node >= k, then the above is non-negative, and so 2q >= 3;
            // being odd, 2q - 3 is then positive, and so is j.
            // Substituting j into T(x) gives
            //   T(j) = j + 3*LSB(j).
            // Note that
            //   LSB(c*2^i) = LSB(c)*2^i for all integers c > 0 and i >= 0.
            // And so
            //   LSB(j) = LSB((2q - 3)*2^(m - 1)) = LSB(2q - 3)*2^(m - 1).
            // Further, note that 2q - 3 is odd, and so
            //   LSB(2q - 3) = 1.
            // Thus,
            //   LSB(j) = 2^(m - 1)
            // and so
            //   T(j) = (2q - 3)*2^(m - 1) + 3*2^(m - 1)
            //        = (2q - 3 + 3)*2^(m - 1)
            //        = q*2^m = node.

            uint64_t const j = node - k;
            fdelete(j);

            // Checked for every node up to 2^28 by test/node.cpp (design.md §1).
            assert(time_of_demise(j) == node);
        }
    }
}

}

#endif
