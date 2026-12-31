#include "Node.hpp"

#include <unordered_set>
#include <memory_resource>
#include <cstdlib>
#include <stdexcept>
#include <array>
#include <bit>
#include <utility>

using namespace diffmonger;

// Checks Node::time_of_demise(), Node::prune(), Node::alive_after() and the
// Fenwick path for every node 1..N, and the properties of the tree that
// design/design.md section 1 ("Properties of the tree") relies on.
//
// time_of_demise() is the definition, T(k) = k + 3*LSB(k). The test keeps the
// alive set itself (aliveset), adding each node and removing what prune()
// gives. Together with "k is in prune(T(k))" for every k, this pins prune(n)
// to exactly {k : T(k) = n}: any other node, a repeat, or node 0 makes a
// removal fail now or at T(k), or breaks parent closure (the largest power of
// two <= n is always alive and its parent is 0). alive_after(n) must then
// equal the kept set: every node it gives is in the set, they are strictly
// decreasing (so distinct), and there are as many as the set holds.
//
// Where each property of design.md section 1 is checked:
//   1  "prune() not on Fenwick path": path of n and of n - 1, directly.
//      (Also implied by 3: n and n - 1 are alive after n, as T(k) >= k + 3.)
//   2  "wasInPath": the parent of n + 1 is on the path of n. Equivalent, since
//      the path of n + 1 without n + 1 is the path of its parent.
//   3  "Set does not contain parent": every alive node's parent is alive,
//      after every n.
//   4, 5  follow from the definition (a node's death point never changes),
//      which prune() and alive_after() are pinned to as above.
//   6  check_property_6_example(): the example given in design.md.
//   7  "property 7": |alive-after(n)| = (binary digits of n) + (set bits of
//      n), which is at most twice the binary digits (design/proofs/Proofs.tex, "Size
//      of the alive set").
//   8  "gap width": for consecutive alive nodes a < p, 2(p - a - 1) <= n - a.
//      This is exactly property 8: an empty window [n - d, n - floor(d/2)]
//      lies in some such gap, the hardest is d = n - a - 1, and
//      floor((n - a - 1)/2) <= n - p  <=>  2p <= n + a + 2  <=>  the above.
// Also checked: prune() and alive_after() give strictly decreasing nodes
// (design.md section 6 deletes in that order), and time_of_demise() directly
// against alive_after() at T(k) - 1, T(k), and sampled points before and after.

// Exhaustive runs that pass, so that they are not repeated (g++ 13.3, asserts
// enabled):
// - -O2: n = 2^28 (about 5 min);
// - -O1 -fsanitize=address,undefined: n = 2^24 (about 3 min).
//
// Each check was shown to fail, at n = 4096 unless another is given:
// - time_of_demise(40) one too large, and prune() omitting node 37:
//   wasPruned (the first is caught by prune()'s own assert, without NDEBUG);
// - prune(4000) also giving an alive node: "Not present in set";
// - alive_after(100) giving 100 again in place of 0: alive < prev;
// - node 0 added to prune(50), checked against the path of n - 1 only:
//   property 1;
// - the property 6 count changed to 11: property 6;
// - one set bit left out of the count: property 7, at n = 1;
// - the gap width with 3* for 2*: property 8 (with 2*gap + 1 <= n - a it
//   passes, so property 8 holds with a margin up to 4096);
// - in alive_after(), cur's update masking one bit fewer, or one bit more
//   without subtracting 1, and cur required to be a multiple of uint_2powm:
//   its assertion on cur.
// alive_after()'s assertion of the bound on uint_2powm is out of this test's
// reach, since it needs nodes near 2^62: a run over the 2,000,000 largest
// nodes passed, and failed with the bound lowered to 2^61.

class WasSeen
{
public:
    WasSeen(Node const target) : target(target) {}
    operator bool() const { return result; }

    void operator()(Node const node)
    {
        result |= target == node;
    }
private:
    Node target;
    size_t result = 0;
};


void run(size_t const n)
{
    Node cur;

    auto const fassert =
        [&cur] (bool b, char const *str)
        {
            if (!b)
                throw std::logic_error(
                    std::string(str).append(": ").append(std::to_string(cur.value)));
        };

    // The alive set never holds more than about 2*64 nodes (property 7), so
    // after the first few nodes the pool reuses the nodes freed by erase()
    // and nothing reaches the heap; reserve() sizes the bucket array once.
    std::pmr::unsynchronized_pool_resource pool;
    std::pmr::unordered_set<uint64_t> aliveset(&pool);
    aliveset.reserve(512);
    aliveset.insert(0);
    size_t longdead_j = 0, veryalive_j = 0;
    Node const end{n + 1};
    for (cur = Node{1}; cur != end; cur = cur.next())
    {
        auto const demise = cur.time_of_demise();

        {
            WasSeen wasPruned{cur};
            demise.prune(wasPruned);
            fassert(wasPruned, "wasPruned");
        }

        if (demise.value > 0)
        {
            Node const still_alive{demise.value - 1};
            WasSeen wasAlive{cur};
            still_alive.alive_after(wasAlive);
            fassert(wasAlive, "wasAlive");
        }

        {
            WasSeen wasAlive{cur};
            demise.alive_after(wasAlive);
            fassert(!wasAlive, "!wasAlive");
        }

        {
            Node const longdead{demise.value + longdead_j};
            WasSeen wasAlive{cur};
            longdead.alive_after(wasAlive);
            fassert(!wasAlive, "!wasAlive (longdead)");

            if (++longdead_j > 4*cur.value)
                longdead_j = 0;
        }

        {
            if (++veryalive_j >= (demise.value - cur.value))
                veryalive_j = 0;

            Node const veryalive{cur.value + veryalive_j};
            WasSeen wasAlive{cur};
            veryalive.alive_after(wasAlive);
            fassert(wasAlive, "wasAlive (veryalive)");
        }

        {
            // Property 2: the parent of the next node must always be in the
            // current fenwick path.
            WasSeen wasInPath{cur.next().fenwick_parent()};
            cur.fenwick_path_inc_root(wasInPath);
            fassert(wasInPath, "wasInPath (property 2)");
        }

        {
            auto const [it, b] = aliveset.emplace(cur.value);
            fassert(b, "Already in set");
            cur.prune(
                [&] (Node const pruned)
                {
                    bool const wasErased = aliveset.erase(pruned.value);
                    fassert(wasErased, "Victim not present in set");
                });
            size_t count = 0;
            cur.alive_after(
                [&] (Node const alive)
                {
                    fassert(aliveset.contains(alive.value), "Not present in set");
                    ++count;
                });
            fassert(count == aliveset.size(), "Set wrong size");
            // Property 7: binary digits plus set bits
            // (which is at most twice the binary digits).
            fassert(count == static_cast<size_t>(std::bit_width(cur.value)
                                                 + std::popcount(cur.value)),
                    "property 7");

            // Property 3.
            for (auto const node: aliveset)
                fassert(aliveset.contains(Node{node}.fenwick_parent().value),
                        "Set does not contain parent (property 3)");
        }

        // Checks alive_after() calls functor with cur first, then strictly
        // decreasing values (so each node once), and checks the gap width
        // invariant, which is property 8 (see the header).
        {
            Node prev = cur; // <-- Monotonically decreases.
            bool first = true;
            cur.alive_after(
                [&] (Node const alive)
                {
                    if (std::exchange(first, false))
                    {
                        fassert(alive == cur, "alive_after() starts at cur");
                        return;
                    }

                    /* The nodes that are unreachable (i.e., because they're not alive).
                     * Note: this is -1 as we're counting the number of /skipped/ integers
                     * in a consecutive sequence.
                     */
                    auto const unreachable_gap_width = prev.value - alive.value - 1;
                    auto const behind = cur.value - alive.value;
                    fassert((alive.value < prev.value), "alive < prev");
                    fassert(2*unreachable_gap_width <= behind, "gap width (property 8)");
                    prev = alive;
                });
        }

        // Property 1, and the order of prune(): the nodes of prune(cur) are
        // strictly decreasing and none is on the Fenwick path of cur or of
        // cur - 1.
        {
            std::array<Node, 128> pruned;
            auto pruned_end = pruned.begin();
            Node prev = cur;
            cur.prune(
                [&] (Node const node)
                {
                    fassert(node < std::exchange(prev, node),
                            "prune() monotonically decreasing");
                    fassert(pruned_end != pruned.end(), "prune() too big");
                    *pruned_end++ = node;
                });

            for (Node const path_of: {cur, Node{cur.value - 1}})
            {
                std::array<Node, 128> fenwick_path;
                auto end = fenwick_path.begin();
                path_of.fenwick_path_inc_root(
                    [&] (Node const node)
                    {
                        fassert(end != fenwick_path.end(), "fenwick path too big");
                        *end++ = node;
                    });

                fassert(end != fenwick_path.begin(), "fenwick path non-empty");
                for (auto p = fenwick_path.begin(); std::next(p) != end; ++p)
                    fassert(*std::next(p) < *p, "fenwick path strictly decreasing");

                // Both lists are strictly decreasing, so one forward merge
                // checks that they share no node.
                auto it = fenwick_path.begin();
                for (auto p = pruned.begin(); p != pruned_end; ++p)
                {
                    while (it != end && *p < *it)
                        ++it;
                    fassert(it == end || *it != *p,
                            "property 1: prune() removed from fenwick path");
                }
            }
        }
    }
}

// Property 6, by the example design.md gives: 10 of the nodes alive at 8192
// (such as 8191) are dead by 10000.
void check_property_6_example()
{
    size_t count = 0;
    bool saw_8191 = false;
    Node{8192}.alive_after(
        [&] (Node const k)
        {
            WasSeen stillAlive{k};
            Node{10000}.alive_after(stillAlive);
            if (!stillAlive)
            {
                ++count;
                saw_8191 |= k == Node{8191};
            }
        });
    if (count != 10 || !saw_8191)
        throw std::logic_error("property 6 example: " + std::to_string(count)
                               + " nodes alive at 8192 are dead by 10000");
}

int main(int argc, char *argv[])
{
    if (argc != 2)
    {
        fprintf(stderr,
                "Call as: %s N\n", argv[0]);
        exit(1);
    }

    size_t const n = atoi(argv[1]);

    check_property_6_example();
    run(n);

    return 0;
}
