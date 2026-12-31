// Checks discovery and per-number quarantine (design.md §5), and the set of
// nodes dead at a head (design.md §6 step 3): src/Discovery.hpp. Pure code:
// no ZFS, no repository; the clock is injected.
//
// Call as: discovery-test [ITERATIONS [SEED]]   (defaults: 2000, 1)
//
// 1. Scenarios. The acceptance scenarios of acceptance-scenarios.md that discovery
//    decides, each against the numbers the scenario gives or against the
//    definitions of design.md §1 and §5.1: 2, 2a, 2b, 2d, 3, 4, 6, 6b, 11,
//    11a, 13 and 14, and the edge cases of §5.1 and §5.2 (HEAD not moving, a
//    malformed id above L (never skipped; the model's reader throws
//    CorruptRepository for one, where the real one throws a plain
//    std::runtime_error, to the same effect), an id above L
//    that cannot be read, a timestamp below L's (R11 broken from outside:
//    CorruptRepository), the clock gone backwards, saturation, a negative
//    rate (a runtime error)).
//
// 2. Property tests, ITERATIONS random cases each:
//    a. safety: random repositories (with and without breadcrumb, leftovers,
//       quarantined nodes, malformed ids, Fenwick paths broken from outside),
//       pruned as the pruning routine prunes (design.md §6: write the
//       breadcrumb discovery returns, delete dead_at(HEAD)). Discovery
//       throws CorruptRepository exactly when the repository is corrupt
//       (the breadcrumb head absent; with no breadcrumb, the highest node
//       lacking its Fenwick path; or an id discovery reads malformed: L's,
//       or the largest eligible node's), and then nothing changes.
//       Otherwise, afterwards HEAD
//       is present with its whole Fenwick path (R5); every node that had its
//       Fenwick path still has it, so every graduated node remains
//       restorable (R7); nothing above HEAD and nothing in alive-after(HEAD)
//       was deleted (R6); nothing dead at HEAD remains (R4). HEAD is checked
//       against the definition: it is eligible, and no node above it is
//       (design.md §5.2 step 3).
//    b. the rate: an adversarial sender (any node numbers above the mirror's
//       greatest, each after its Fenwick path; any timestamps not below the
//       previous node's; design.md §12) and a clock that may go backwards.
//       Over any run of prunes HEAD advances at most one number per m
//       measured from the first A to the latest clock reading, A never
//       decreases and never passes the latest clock reading (§5.1, R3).
//    c. an honest source: snapshots at intervals of at least m, sessions at
//       random times, some cut off. Every node sent passes ingestion's checks
//       (§9.2: an honest sender always does); after a complete stream the
//       mirror holds every node the source holds (§9.2), here the newest
//       node's whole alive-after set, the source being made by snapshots
//       alone; after every prune R4, R5 and R7 hold; and once the source
//       stops and enough time passes, HEAD reaches the source's newest node.
//
// Expectations are the definitions of design.md, never a copy of the
// algorithm (design/testing.md, "Principles").
//
// Shown to fail, each on a deliberately broken copy of
// src/Discovery.cpp, with the default arguments. The first two are caught
// first by Discovery.cpp's own assertions (R5; R3 cutoff(H) <= A_new); with
// always_assert() made a no-op they are caught by this test as listed:
// - eligibility without the Fenwick-path check: property a (HEAD not
//   eligible; R5) and scenario 6;
// - A_new = min(ts(H), E), without max(cutoff(H), ...): property b (the
//   rate), scenarios 2 and 11, and the m = 0 breadcrumb ("never below A");
// - dead_at() also returning nodes above the head: property a (nodes above
//   HEAD deleted), scenarios 2, 2b and 2d;
// - cutoff() as A + (N − L − 1)·m for N > L: property a (HEAD not
//   eligible), scenarios 2, 2b and 6b;
// - the R11 check removed: "timestamp below L's" (no CorruptRepository);
// - an error from read_timestamp taken as ineligible: "unreadable id above
//   L";
// - a malformed id skipped as ineligible: "malformed id above L" and
//   property a; the negative rate thrown as std::invalid_argument:
//   "negative rate";
// - an absent breadcrumb head taken as HEAD staying put, and no check of
//   the highest node's Fenwick path without a breadcrumb: scenario 14 and
//   property a (also R5);
// - node 33 erased from the model's mirror before scenario 2d's last check:
//   "34, the newest, has its whole alive-after set: 33".
//
// Why property a may give forged nodes above L any Fenwick path that is
// present: if k is on the Fenwick path of N, then N < k + LSB(k) < T(k), so
// k is alive at every m with k <= m < N. A member at or below HEAD of the
// path of a node above HEAD is therefore alive at HEAD, never dead at it, and
// no prune deletes it: R7 holds for quarantined nodes, forged or not.
// (Generating such paths adds only nodes alive at L, as it should.)
//
// Longer runs that pass (g++ 13.3): 200000 iterations, seed 7 (about 3 min).

#include "CorruptRepository.hpp"
#include "Discovery.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <random>
#include <set>
#include <string>
#include <vector>

using namespace diffmonger;
using namespace diffmonger::discovery;
using namespace std::chrono_literals;

namespace {

int failures = 0;
std::string context;

// How often each outcome arose in property a, so that a run shows the
// property tests are not vacuous.
struct
{
    long moved = 0, stayed = 0, corrupt = 0, deleted = 0, first = 0;
} stats;

void check(bool const ok, std::string const &what)
{
    if (!ok)
    {
        std::fprintf(stderr, "FAIL [%s]: %s\n", context.c_str(), what.c_str());
        ++failures;
        if (failures > 50)
        {
            std::fprintf(stderr, "Too many failures; stopping.\n");
            std::exit(1);
        }
    }
}

timestamp_t at(duration_t const d) { return timestamp_t{d}; }

// Whether f throws CorruptRepository.
bool throws_corrupt(auto &&f)
{
    try
    {
        f();
    } catch (CorruptRepository const &)
    {
        return true;
    }
    return false;
}

// A model mirror: node -> timestamp, or nothing for a malformed id, which the
// model's reader refuses with CorruptRepository (the real one throws a plain
// std::runtime_error; either fails discovery, changing nothing).
struct Repo
{
    std::map<Node, std::optional<timestamp_t>> ids;
    std::optional<Breadcrumb> breadcrumb;

    NodeSet present() const
    {
        NodeSet out;
        for (auto const &[k, ts]: ids)
            out.insert(k);
        return out;
    }

    bool has(Node const k) const { return ids.contains(k); }

    ReadTimestamp reader() const
    {
        return [this] (Node const k) -> timestamp_t
        {
            auto const it = ids.find(k);
            if (it == ids.end())
                throw std::logic_error("read_timestamp called for an absent node");
            if (!it->second)
                throw CorruptRepository("malformed id");
            return *it->second;
        };
    }

    Outcome discover(duration_t const m, timestamp_t const now) const
    {
        return discovery::discover(breadcrumb, m, now, present(), reader());
    }

    // The pruning routine of design.md §6, steps 1-3. Returns the outcome.
    Outcome prune(duration_t const m, timestamp_t const now)
    {
        auto const r = discover(m, now);
        if (r.breadcrumb_to_write)
            breadcrumb = r.breadcrumb_to_write;
        if (breadcrumb)
            for (Node const k: dead_at(breadcrumb->head(), present()))
                ids.erase(k);
        return r;
    }
};

NodeSet alive_after(Node const n)
{
    NodeSet out;
    n.alive_after([&] (Node const k) { out.insert(k); });
    return out;
}

bool in_alive_after(Node const head, Node const k)
{
    return alive_after(head).contains(k);
}

NodeSet fenwick_path(Node const n)
{
    NodeSet out;
    n.fenwick_path_inc_root([&] (Node const k) { out.insert(k); });
    return out;
}

bool path_present(Repo const &r, Node const n)
{
    for (Node const k: fenwick_path(n))
        if (!r.has(k))
            return false;
    return true;
}

std::string str(NodeSet const &v)
{
    return node_list(v);
}

// A mirror kept in step with a source to node l: holding alive-after(l),
// node k stamped at t0 + k·m, the breadcrumb at l with A = ts(l).
Repo in_step(Node const l, timestamp_t const t0, duration_t const m)
{
    Repo r;
    for (Node const k: alive_after(l))
        r.ids[k] = t0 + m*static_cast<int64_t>(k.value);
    r.breadcrumb = Breadcrumb{l.next(), t0 + m*static_cast<int64_t>(l.value)};
    return r;
}

// The definition of HEAD (design.md §5.2 step 3), for checking an outcome:
// N > L is eligible when well formed, passing and with its Fenwick path.
bool eligible(Repo const &r, duration_t const m, timestamp_t const now,
              Node const n)
{
    Breadcrumb const &b = *r.breadcrumb;
    auto const it = r.ids.find(n);
    if (it == r.ids.end())
        return false;
    // passes(N) ⇔ A + (N − L)·m ≤ max(A, now), written out from §5.1.
    timestamp_t const a = b.last_trusted_node_authorised_at;
    timestamp_t const e = std::max(a, now);
    Node::value_t const steps = n.value - b.head().value;
    bool const pass =
        m == duration_t::zero()
        || (e - a).count()/m.count() >= static_cast<int64_t>(steps);
    return pass && path_present(r, n);
}

// ---------------------------------------------------------------------------
// Scenarios
// ---------------------------------------------------------------------------

void scenario_2()
{
    context = "scenario 2";
    duration_t const m = 60s;
    timestamp_t const t0 = at(1'000'000s);
    Repo r = in_step(Node{39}, t0, m);
    timestamp_t const a0 = r.breadcrumb->last_trusted_node_authorised_at;

    // 24 snapshots in seconds; the source then holds alive-after(63).
    for (Node const k: alive_after(Node{63}))
        if (k > Node{39})
            r.ids[k] = a0 + 1s*static_cast<int64_t>(k.value - 39);

    // Ten minutes and a half later: the budget reaches 39 + 10 = 49.
    timestamp_t now = a0 + 10min + 30s;
    auto res = r.prune(m, now);
    Node expected{39};
    for (Node const k: r.present())
        if (k <= Node{49})
            expected = std::max(expected, k);
    check(res.head == expected,
          "HEAD moves to the largest received node within the budget: "
          + std::to_string(res.head->value) + " vs " + std::to_string(expected.value));
    check(r.breadcrumb->last_trusted_node_authorised_at
              == a0 + m*static_cast<int64_t>(expected.value - 39),
          "A_new = cutoff(H), the node's timestamp being earlier");

    // Every five minutes thereafter, the largest within the budget then.
    for (int run = 0; run != 20 && r.breadcrumb->head() != Node{63}; ++run)
    {
        Breadcrumb const before = *r.breadcrumb;
        now += 5min;
        Node::value_t const bound =
            before.head().value
            + static_cast<Node::value_t>(
                (now - before.last_trusted_node_authorised_at)/m);
        Node want = before.head();
        for (Node const k: r.present())
            if (k.value <= bound)
                want = std::max(want, k);
        res = r.prune(m, now);
        check(res.head == want,
              "later run moves to the largest within the budget");
    }
    check(r.breadcrumb->head() == Node{63}, "HEAD reaches the newest node");
    check(r.present() == alive_after(Node{63}),
          "the mirror holds alive-after(63): " + str(r.present()));
}

void scenario_2a_2b()
{
    context = "scenario 2a";
    duration_t const m = 60s;
    timestamp_t const t0 = at(1'000'000s);
    Repo r = in_step(Node{39}, t0, m);

    // A decade of silence, then 100 snapshots in seconds, and a sync.
    timestamp_t const sync = t0 + 39min + 24h*3653;
    for (Node const k: alive_after(Node{139}))
        if (k > Node{39})
            r.ids[k] = sync + 1s*static_cast<int64_t>(k.value - 39);
    timestamp_t const now = sync + 200s;
    auto res = r.prune(m, now);
    check(res.head == Node{139}, "HEAD moves to the 100th at once");
    check(r.breadcrumb->last_trusted_node_authorised_at == *r.ids[Node{139}],
          "A becomes the 100th node's timestamp (about the time of the sync)");

    context = "scenario 2b";
    timestamp_t const a1 = r.breadcrumb->last_trusted_node_authorised_at;
    for (Node const k: alive_after(Node{10039}))
        if (k > Node{139})
            r.ids[k] = sync + 100s + 1ms*static_cast<int64_t>(k.value - 139);
    res = r.prune(m, now);
    Node::value_t const allowed =
        static_cast<Node::value_t>((now - a1)/m);
    check(res.head->value - 139 <= allowed,
          "the 9900 wait: at most one number per mindur from the new A");
    timestamp_t later = now;
    for (int run = 0; run != 10; ++run)
    {
        later += 7min;
        res = r.prune(m, later);
        check(r.breadcrumb->head().value - 139
                  <= static_cast<Node::value_t>((later - a1)/m),
              "never more than one number per mindur from the new A");
    }
    // They pass one number per mindur: the lowest of them, when the budget
    // reaches it, and not a nanosecond before.
    check(!res.quarantined.empty(), "nodes are still waiting");
    if (res.quarantined.empty())
        return;
    Node const lowest = *res.quarantined.begin();
    timestamp_t const due = a1 + m*static_cast<int64_t>(lowest.value - 139);
    auto const early = r.discover(m, due - 1ns);
    check(early.head == Node{139}, "the lowest waiting does not pass early");
    auto const on_time = r.discover(m, due);
    check(on_time.head >= lowest, "and passes when its turn comes");
}

void scenario_2d()
{
    context = "scenario 2d";
    duration_t const m = 60s;
    timestamp_t const a = at(5'000'000s);
    Repo r;
    for (uint64_t k: {0, 4, 8, 10, 11, 12})
        r.ids[Node{k}] = a - 1h + 1s*static_cast<int64_t>(k);
    r.breadcrumb = Breadcrumb{Node{13}, a};
    for (uint64_t k: {16, 24, 28, 30, 32, 33, 34})
        r.ids[Node{k}] = a + 1s*static_cast<int64_t>(k);

    // The budget reaches 20.
    timestamp_t const now = a + 8min + 1s;
    check(dead_at(Node{16}, r.present()) == NodeSet{Node{4}, Node{10}, Node{11}},
          "4, 10 and 11 are dead at 16");
    auto const res = r.prune(m, now);
    check(res.head == Node{16},
          "HEAD moves to 16, although 16 lacks 14 and 15");
    check(!r.has(Node{4}) && !r.has(Node{10}) && !r.has(Node{11}),
          "4, 10 and 11 are deleted");
    check(path_present(r, Node{16}), "16 is restorable");
    check(res.quarantined
              == NodeSet{Node{24}, Node{28}, Node{30}, Node{32}, Node{33}, Node{34}},
          "the rest wait");

    auto const later = r.prune(m, now + 1h);
    check(later.head == Node{34}, "later runs move on");
    for (Node const k: alive_after(Node{34}))
        check(r.has(k), "34, the newest, has its whole alive-after set: "
                        + std::to_string(k.value));
}

void scenario_3_and_4()
{
    duration_t const m = 60s;
    timestamp_t const t0 = at(1'000'000s);
    NodeSet const state64{Node{48}, Node{56}, Node{60}, Node{62},
                          Node{63}, Node{64}};
    check(alive_after(Node{64})
              == NodeSet{Node{0}, Node{32}, Node{48}, Node{56},
                         Node{60}, Node{62}, Node{63}, Node{64}},
          "alive-after(64) is as the scenarios assume");

    context = "scenario 3";
    {
        Repo r = in_step(Node{39}, t0, m);
        for (Node const k: state64)
            r.ids[k] = t0 + 1h + 1s*static_cast<int64_t>(k.value);
        auto const res = r.prune(m, t0 + 2h);
        check(res.head == Node{64}, "HEAD moves to 64");
        check(r.present() == alive_after(Node{64}),
              "pruned to alive-after(64): " + str(r.present()));
    }

    context = "scenario 4";
    {
        Repo r = in_step(Node{39}, t0, m);
        // Cut off after 56.
        for (Node const k: {Node{48}, Node{56}})
            r.ids[k] = t0 + 1h + 1s*static_cast<int64_t>(k.value);
        auto res = r.prune(m, t0 + 2h);
        check(res.head == Node{56}, "HEAD moves to 56");
        check(path_present(r, Node{56}), "56 is restorable");
        // The next send starts above 56.
        for (Node const k: {Node{60}, Node{62}, Node{63}, Node{64}})
            r.ids[k] = t0 + 1h + 1s*static_cast<int64_t>(k.value);
        res = r.prune(m, t0 + 3h);
        check(res.head == Node{64}, "then HEAD moves to 64");
        check(r.present() == alive_after(Node{64}),
              "pruned to alive-after(64): " + str(r.present()));
    }
}

void scenario_6()
{
    duration_t const m = 60s;
    timestamp_t const t0 = at(1'000'000s);
    Node const forged{1'000'000'000};

    context = "scenario 6";
    {
        Repo r = in_step(Node{39}, t0, m);
        r.ids[forged] = t0 + 1h;   // only by outside interference: ingestion
                                   // refuses it (§9.2)
        for (duration_t const rate: {m, duration_t::zero()})
        {
            auto const res = r.discover(
                rate, at(duration_t{std::numeric_limits<int64_t>::max()}));
            check(res.head == Node{39},
                  "a node without its Fenwick path is never HEAD");
            check(res.quarantined == NodeSet{forged},
                  "it is listed as quarantined");
        }
    }

    context = "scenario 6b";
    {
        // A rate of one second, so that 2^29 periods fit in a timestamp.
        duration_t const m = 1s;
        Repo r = in_step(Node{39}, t0, m);
        timestamp_t const a = r.breadcrumb->last_trusted_node_authorised_at;
        auto const path = fenwick_path(forged);
        for (Node const k: path)
            if (k != Node{0})
                r.ids[k] = a + 1s;
        auto res = r.discover(m, a + 1000*m);
        check(res.head == Node{39},
              "the forged nodes wait in quarantine");
        check(res.quarantined.size() == path.size() - 1,
              "all of them are listed as quarantined");
        Node const lowest = *std::next(path.begin());
        res = r.discover(m, a + m*static_cast<int64_t>(lowest.value - 39) - 1ns);
        check(res.head == Node{39}, "one number per mindur: not yet");
        res = r.discover(m, a + m*static_cast<int64_t>(lowest.value - 39));
        check(res.head == lowest, "one number per mindur: now");
    }
}

void scenario_11()
{
    context = "scenario 11";
    duration_t const m = 60s;
    timestamp_t const t0 = at(1'000'000s);
    timestamp_t const a = t0 + 39*m;
    timestamp_t const now = a + 30min + 5s;

    // The same nodes, three ways of stamping them.
    auto make = [&] (auto stamp)
    {
        Repo r = in_step(Node{39}, t0, m);
        for (Node const k: alive_after(Node{70}))
            if (k > Node{39})
                r.ids[k] = stamp(k);
        return r;
    };
    Repo honest = make([&] (Node k) { return a + 1min*static_cast<int64_t>(k.value - 39); });
    // Spread back across the quiet period since A: below every cutoff, but
    // not below ts(L) = A, which ingestion would refuse (R11).
    Repo spread = make([&] (Node k) { return a + 1s*static_cast<int64_t>(k.value - 39); });
    Repo future = make([&] (Node k) { return a + 24h*365 + 1s*static_cast<int64_t>(k.value); });

    auto const rh = honest.discover(m, now);
    auto const rs = spread.discover(m, now);
    auto const rf = future.discover(m, now);
    check(rh.head == rs.head && rh.head == rf.head,
          "forged timestamps do not change when nodes pass");
    Node const h = *rh.head;
    check(rs.breadcrumb_to_write->last_trusted_node_authorised_at
              == a + m*static_cast<int64_t>(h.value - 39),
          "timestamps spread back: A_new = cutoff(H)");
    check(rf.breadcrumb_to_write->last_trusted_node_authorised_at == now,
          "a future timestamp gives A_new = the present");
}

void scenario_11a()
{
    context = "scenario 11a";
    duration_t const m = 60s;
    timestamp_t const t0 = at(1'000'000s);
    Repo r;
    // Source clock 3 s ahead; snapshot every m; ingestion 1 s after each
    // snapshot by the mirror's clock.
    for (uint64_t i = 0; i != 200; ++i)
    {
        timestamp_t const real = t0 + m*static_cast<int64_t>(i);
        Node const n{i};
        // The source holds alive-after(i); the mirror is sent what is above
        // its greatest node: here just node i.
        r.ids[n] = real + 3s;
        auto const res = r.prune(m, real + 1s);
        check(res.head == n,
              "node " + std::to_string(i) + " passes in the run that ingests it");
    }
}

void scenario_13_and_14()
{
    duration_t const m = 60s;
    timestamp_t const t0 = at(1'000'000s);

    context = "scenario 13";
    {
        Repo r;
        // Several first receives, each killed before its pruning: what the
        // source held at 39, then its state at 64 above that.
        for (Node const k: alive_after(Node{39}))
            r.ids[k] = t0 + 1s*static_cast<int64_t>(k.value);
        for (Node const k: alive_after(Node{64}))
            if (k > Node{39})
                r.ids[k] = t0 + 1s*static_cast<int64_t>(k.value);
        timestamp_t const now = t0 + 1h;
        auto const d = r.discover(m, now);
        check(d.head == Node{64} && d.quarantined.empty(),
              "with no breadcrumb all are trusted, the highest is the head");
        check(d.breadcrumb_to_write
                  == Breadcrumb{Node{65}, std::min(*r.ids[Node{64}], now)},
              "the first breadcrumb is (65, min(ts(64), now)), no quarantine");
        r.prune(m, now);
        check(r.present() == alive_after(Node{64}),
              "what is dead at 64 is deleted: " + str(r.present()));

        Repo empty;
        auto const e = empty.discover(m, now);
        check(!e.head && !e.breadcrumb_to_write,
              "no breadcrumb and no node: nothing to do");

        // R12's source state: the first snapshot killed between the commit
        // of node 0 and the breadcrumb write. Not corrupt.
        Repo zero;
        zero.ids[Node{0}] = t0;
        auto const z = zero.discover(m, now);
        check(z.head == Node{0} && z.breadcrumb_to_write == Breadcrumb{Node{1}, t0},
              "no breadcrumb, node 0 alone: head 0, first breadcrumb (1, ts(0))");
    }

    context = "scenario 14";
    {
        Repo r = in_step(Node{39}, t0, m);
        r.ids.erase(Node{39});
        check(throws_corrupt([&] { r.discover(m, t0 + 24h); }),
              "breadcrumb head absent: CorruptRepository");
    }
    {
        Repo r = in_step(Node{39}, t0, m);
        r.ids[Node{39}] = std::nullopt;
        check(throws_corrupt([&] { r.discover(m, t0 + 24h); }),
              "breadcrumb head's id malformed: CorruptRepository");
    }
    {
        Repo r;
        r.ids[Node{0}] = t0;
        r.ids[Node{4}] = std::nullopt;
        check(throws_corrupt([&] { r.discover(m, t0 + 24h); }),
              "no breadcrumb, highest node's id malformed: CorruptRepository");
    }
    {
        Repo r;
        r.ids[Node{0}] = t0;
        r.ids[Node{6}] = t0;   // its path is 6 4 0
        check(throws_corrupt([&] { r.discover(m, t0 + 24h); }),
              "no breadcrumb, highest node lacks its Fenwick path: CorruptRepository");
    }
}

void edge_cases()
{
    duration_t const m = 60s;
    timestamp_t const t0 = at(1'000'000s);

    context = "HEAD does not move";
    {
        Repo r = in_step(Node{39}, t0, m);
        timestamp_t const a = r.breadcrumb->last_trusted_node_authorised_at;
        r.ids[Node{40}] = a + 1s;
        auto const d = r.discover(m, a + m - 1ns);
        check(d.head == Node{39} && !d.breadcrumb_to_write,
              "no breadcrumb is written, and A stays as it is");
        check(d.quarantined == NodeSet{Node{40}}, "40 waits");
        auto const d2 = r.discover(m, a + m);
        check(d2.head == Node{40}, "and passes at A + m");
    }

    context = "malformed id above L";
    {
        Repo r = in_step(Node{39}, t0, m);
        timestamp_t const a = r.breadcrumb->last_trusted_node_authorised_at;
        r.ids[Node{40}] = a + 1s;
        r.ids[Node{41}] = std::nullopt;
        check(throws_corrupt([&] { r.discover(m, a + 24h); }),
              "a malformed id is not skipped: CorruptRepository");
    }

    // design.md §5.2: an id above L that cannot be read for a reason other
    // than malformation fails discovery; HEAD does not move to a lower node.
    context = "unreadable id above L";
    {
        Repo r = in_step(Node{39}, t0, m);
        timestamp_t const a = r.breadcrumb->last_trusted_node_authorised_at;
        r.ids[Node{40}] = a + 1s;
        r.ids[Node{41}] = a + 2s;
        ReadTimestamp const base = r.reader();
        ReadTimestamp const reader = [&] (Node const k)
        {
            if (k == Node{41})
                throw std::runtime_error("I/O error");
            return base(k);
        };
        bool threw = false;
        try
        {
            discover(r.breadcrumb, m, a + 24h, r.present(), reader);
        } catch (std::runtime_error const &)
        {
            threw = true;
        }
        check(threw, "the reader's error is passed on, not taken as ineligible");
    }

    // R11 broken from outside: a node above L stamped before L. A fault of
    // the repository, so CorruptRepository, a runtime error, and never an
    // assertion (std::logic_error).
    context = "timestamp below L's (R11 broken from outside)";
    {
        Repo r = in_step(Node{39}, t0, m);
        timestamp_t const a = r.breadcrumb->last_trusted_node_authorised_at;
        r.ids[Node{40}] = r.ids.at(Node{39}).value() - 1s;
        check(throws_corrupt([&] { r.discover(m, a + 24h); }),
              "refused with CorruptRepository");
    }

    context = "clock gone backwards";
    {
        Repo r = in_step(Node{39}, t0, m);
        timestamp_t const a = r.breadcrumb->last_trusted_node_authorised_at;
        r.ids[Node{40}] = a;
        auto const d = r.discover(m, a - 24h);
        check(d.head == Node{39}, "with m > 0, nothing passes before A + m");
        auto const d0 = r.discover(duration_t::zero(), a - 24h);
        check(d0.head == Node{40}, "with m = 0, E = A and 40 passes");
        check(d0.breadcrumb_to_write->last_trusted_node_authorised_at == a,
              "and A does not decrease");
    }

    context = "saturation";
    {
        using rep = timestamp_t::rep;
        timestamp_t const max{duration_t{std::numeric_limits<rep>::max()}};
        timestamp_t const min{duration_t{std::numeric_limits<rep>::min()}};
        check(saturating_add(at(0ns), 3, 5ns) == at(15ns), "0 + 3·5 = 15");
        check(saturating_add(max, 1, 1ns) == max, "max + 1 saturates");
        check(saturating_add(min, ~uint64_t(0), 1ns) == max,
              "min + (2^64 − 1)·1 = max exactly");
        check(saturating_add(min, ~uint64_t(0), 2ns) == max,
              "min + (2^64 − 1)·2 saturates");
        check(saturating_add(at(-10ns), 2, 5ns) == at(0ns), "−10 + 2·5 = 0");
        check(saturating_add(at(1ns), ~uint64_t(0), duration_t{std::numeric_limits<rep>::max()}) == max,
              "huge product saturates");

        Repo r;
        r.ids[Node{0}] = t0;
        r.ids[Node{1}] = t0;
        r.breadcrumb = Breadcrumb{Node{1}, max - 1s};
        auto const d = r.discover(24h*365*100, t0);
        check(d.head == Node{0}, "a saturated cutoff does not pass");
    }

    context = "negative rate";
    {
        bool threw = false;
        try
        {
            Repo{}.discover(-1ns, t0);
        } catch (std::logic_error const &)
        {
        } catch (std::runtime_error const &)
        {
            threw = true;
        }
        check(threw, "a negative rate is refused, as a runtime error");
    }

    context = "breadcrumb for snapshot (m = 0)";
    {
        // design.md §8.1: (n + 1, max(A, min(ts(n), max(A, now)))).
        Breadcrumb const b{Node{8}, t0};
        check(breadcrumb_for_move(b, duration_t::zero(), t0 + 1h, Node{8}, t0 + 1h)
                  == Breadcrumb{Node{9}, t0 + 1h},
              "the node's timestamp, normally");
        check(breadcrumb_for_move(b, duration_t::zero(), t0 + 1h, Node{8}, t0 + 2h)
                  == Breadcrumb{Node{9}, t0 + 1h},
              "capped at the present");
        check(breadcrumb_for_move(b, duration_t::zero(), t0 - 1h, Node{8}, t0 - 2h)
                  == Breadcrumb{Node{9}, t0},
              "never below A");
        check(first_breadcrumb(Node{0}, t0 + 1h, t0) == Breadcrumb{Node{1}, t0},
              "the first: (1, min(ts(0), now))");
    }
}

// ---------------------------------------------------------------------------
// Property tests
// ---------------------------------------------------------------------------

using Rng = std::mt19937_64;

uint64_t uniform(Rng &rng, uint64_t lo, uint64_t hi)
{
    return std::uniform_int_distribution<uint64_t>(lo, hi)(rng);
}

bool chance(Rng &rng, double p)
{
    return std::bernoulli_distribution(p)(rng);
}

// Adds n with its whole Fenwick path.
void add_with_path(std::set<Node> &s, Node const n)
{
    n.fenwick_path_inc_root([&] (Node const k) { s.insert(k); });
}

// a. Safety of one prune on a random repository.
void property_safety(Rng &rng, int const iterations)
{
    context = "property a (safety)";
    duration_t const m = 60s;
    timestamp_t const t0 = at(1'000'000s);

    for (int it = 0; it != iterations; ++it)
    {
        bool const with_breadcrumb = chance(rng, 0.85);
        Node const l{uniform(rng, 0, 300)};
        std::set<Node> nodes;

        if (with_breadcrumb)
        {
            add_with_path(nodes, l);
            for (Node const k: alive_after(l))
                if (chance(rng, 0.6))
                    add_with_path(nodes, k);
            // Leftovers: nodes dead at l, with their Fenwick paths (R7).
            for (int i = 0, n = int(uniform(rng, 0, 4)); i != n; ++i)
                add_with_path(nodes, Node{uniform(rng, 0, l.value)});
        }
        // Nodes above L (or, with no breadcrumb, any), each with its path:
        // the paths' members at or below L are alive at L (the note in the
        // header), and added if absent.
        Node top = l;
        for (int i = 0, n = int(uniform(rng, 0, 12)); i != n; ++i)
        {
            top = Node{top.value + uniform(rng, 1, 40)};
            add_with_path(nodes, top);
        }

        Repo r;
        // Timestamps non-decreasing (R11), random steps.
        timestamp_t ts = t0;
        for (Node const k: nodes)
        {
            ts += 1s*static_cast<int64_t>(uniform(rng, 0, 120));
            r.ids[k] = ts;
        }
        // Outside damage above L: a malformed id, a missing path member.
        for (Node const k: nodes)
            if (k > l && chance(rng, 0.05))
                r.ids[k] = std::nullopt;
        if (chance(rng, 0.2))
        {
            std::vector<Node> above;
            for (Node const k: nodes)
                if (k > l)
                    above.push_back(k);
            if (!above.empty())
                r.ids.erase(above[uniform(rng, 0, above.size() - 1)]);
        }
        if (with_breadcrumb)
            r.breadcrumb = Breadcrumb{
                l.next(), *r.ids[l] + 1s*static_cast<int64_t>(uniform(rng, 0, 600))};

        // Which nodes have their Fenwick path before the prune.
        std::set<Node> restorable_before;
        for (auto const &[k, t]: r.ids)
            if (path_present(r, k))
                restorable_before.insert(k);

        Repo const before = r;
        timestamp_t const now =
            t0 + 1s*static_cast<int64_t>(uniform(rng, 0, 400*60));
        duration_t const rate = chance(rng, 0.1) ? duration_t::zero() : m;
        // Expected from the definitions: the repository is corrupt (§3.2,
        // §3.4, §5.2; R5, R7) when the breadcrumb head is absent, or with no
        // breadcrumb the highest node lacks its Fenwick path; or when an id
        // discovery reads is malformed: L's (with no breadcrumb, the highest
        // node's) and the largest eligible node's above L. Timestamps here
        // never decrease, so R11 holds.
        auto const malformed = [&] (Node const k)
        {
            auto const it = before.ids.find(k);
            return it != before.ids.end() && !it->second;
        };
        bool expect_corrupt = false;
        if (!before.breadcrumb)
            expect_corrupt = !before.ids.empty()
                && (malformed(before.ids.rbegin()->first)
                    || !path_present(before, before.ids.rbegin()->first));
        else if (!before.has(before.breadcrumb->head()))
            expect_corrupt = true;
        else
        {
            expect_corrupt = malformed(before.breadcrumb->head());
            for (auto it = before.ids.rbegin();
                 !expect_corrupt && it != before.ids.rend()
                     && it->first > before.breadcrumb->head();
                 ++it)
                if (eligible(before, rate, now, it->first))
                {
                    expect_corrupt = !it->second;
                    break;
                }
        }

        std::optional<Outcome> attempt;
        bool const corrupt = throws_corrupt([&] { attempt = r.prune(rate, now); });
        check(corrupt == expect_corrupt,
              "CorruptRepository exactly when the repository is corrupt");
        if (corrupt)
        {
            ++stats.corrupt;
            check(r.ids == before.ids && r.breadcrumb == before.breadcrumb,
                  "a corrupt repository is not changed");
            continue;
        }
        auto const &res = *attempt;
        if (!res.head)
        {
            check(before.ids.empty() && !before.breadcrumb, "no head only when empty");
            continue;
        }
        Node const h = *res.head;
        if (!before.breadcrumb)
            ++stats.first;
        else if (h > before.breadcrumb->head())
            ++stats.moved;
        else
            ++stats.stayed;
        if (r.ids.size() < before.ids.size())
            ++stats.deleted;

        // HEAD against the definition (§5.2).
        if (before.breadcrumb)
        {
            Node const lb = before.breadcrumb->head();
            check(h >= lb, "HEAD is not below L");
            if (h > lb)
                check(eligible(before, rate, now, h), "HEAD is eligible");
            for (auto const &[k, t]: before.ids)
                if (k > h)
                    check(!eligible(before, rate, now, k),
                          "no node above HEAD is eligible: " + std::to_string(k.value));
            check(res.breadcrumb_to_write.has_value() == (h > lb),
                  "the breadcrumb is written exactly when HEAD moves");
        } else
        {
            check(h == before.ids.rbegin()->first,
                  "with no breadcrumb HEAD is the highest node");
        }

        // R5: HEAD present with its whole Fenwick path.
        check(path_present(r, h), "R5: HEAD present with its Fenwick path");
        check(r.breadcrumb && r.breadcrumb->head() == h, "the breadcrumb names HEAD");
        // R7: every node that had its path still has it.
        for (Node const k: restorable_before)
            if (r.has(k))
                check(path_present(r, k),
                      "R7: node " + std::to_string(k.value) + " keeps its Fenwick path");
        // R6: nothing above HEAD deleted; nothing alive at HEAD deleted.
        for (auto const &[k, t]: before.ids)
        {
            bool const kept = r.has(k);
            if (k > h || in_alive_after(h, k))
                check(kept, "nothing above HEAD or alive at it is deleted: "
                            + std::to_string(k.value));
            else
                check(!kept, "R4: nothing dead at HEAD remains: "
                             + std::to_string(k.value));
        }
        // Quarantined: exactly the present nodes above HEAD.
        NodeSet above;
        for (auto const &[k, t]: r.ids)
            if (k > h)
                above.insert(k);
        check(res.quarantined == above, "quarantined = the nodes above HEAD");
    }
}

// b. The rate, against an adversarial sender and an erratic clock.
void property_rate(Rng &rng, int const iterations)
{
    context = "property b (rate)";
    for (int it = 0; it != iterations; ++it)
    {
        duration_t const m = 1s*static_cast<int64_t>(uniform(rng, 1, 3600));
        timestamp_t const t0 = at(1s*static_cast<int64_t>(uniform(rng, 0, 1'000'000'000)));
        Node const l0{uniform(rng, 0, 200)};
        Repo r = in_step(l0, t0 - m*static_cast<int64_t>(l0.value), m);
        timestamp_t const a0 = r.breadcrumb->last_trusted_node_authorised_at;

        timestamp_t clock = a0;
        timestamp_t latest = a0;   // max(A0, every clock reading)
        timestamp_t last_ts = *r.ids.rbegin()->second;
        for (int run = 0; run != 30; ++run)
        {
            // The sender sends some nodes above the mirror's greatest, each
            // after its Fenwick path (or the mirror refuses it), with any
            // timestamp not below the previous node's.
            for (int i = 0, n = int(uniform(rng, 0, 8)); i != n; ++i)
            {
                Node const g = r.ids.rbegin()->first;
                Node const target{g.value + uniform(rng, 1, chance(rng, 0.1) ? 100000 : 50)};
                for (Node const k: fenwick_path(target))
                    if (k > g)
                    {
                        switch (uniform(rng, 0, 3))
                        {
                        case 0: break;                                   // the same
                        case 1: last_ts += 1ns; break;
                        case 2: last_ts += 24h*365; break;               // the future
                        default: last_ts += m*static_cast<int64_t>(uniform(rng, 0, 5));
                        }
                        r.ids[k] = last_ts;
                    }
            }
            // The clock wanders, sometimes backwards.
            int64_t const step_s = static_cast<int64_t>(uniform(rng, 0, 4*3600)) - 3600;
            clock += 1s*step_s;
            latest = std::max(latest, clock);

            Breadcrumb const before = *r.breadcrumb;
            auto const res = r.prune(m, clock);
            Breadcrumb const &b = *r.breadcrumb;
            check(b.last_trusted_node_authorised_at >= before.last_trusted_node_authorised_at,
                  "A never decreases");
            check(b.untrusted_begin >= before.untrusted_begin, "L never decreases");
            check(b.last_trusted_node_authorised_at <= latest,
                  "A never passes the latest clock reading");
            Node::value_t const advanced = b.head().value - l0.value;
            check(advanced <= static_cast<Node::value_t>((latest - a0)/m),
                  "HEAD advances at most one number per m: "
                  + std::to_string(advanced) + " in "
                  + std::to_string((latest - a0)/m) + " periods");
            check(path_present(r, b.head()), "R5");
        }
    }
}

// c. An honest source and its mirror.
void property_honest(Rng &rng, int const iterations)
{
    context = "property c (honest source)";
    for (int it = 0; it != iterations; ++it)
    {
        duration_t const m = 60s;
        timestamp_t clock = at(1'000'000s);
        int64_t const skew_s = static_cast<int64_t>(uniform(rng, 0, 10)) - 5;

        // The source: nodes 0..newest, holding alive-after(newest).
        std::map<Node, timestamp_t> source;
        std::optional<Node> newest;
        auto snapshot = [&]
        {
            Node const n = newest ? newest->next() : Node{0};
            timestamp_t ts = clock + 1s*skew_s;
            if (!source.empty())
                ts = std::max(ts, source.rbegin()->second);
            source[n] = ts;
            newest = n;
            if (n.value > 0)
                n.prune([&] (Node const k) { source.erase(k); });
        };

        Repo mirror;
        // A session: ingestion of a prefix (or all) of what is sent.
        auto session = [&] (bool const complete)
        {
            std::optional<Node> g;
            if (!mirror.ids.empty())
                g = mirror.ids.rbegin()->first;
            std::vector<Node> sent;
            for (auto const &[k, ts]: source)
                if (!g || k > *g)
                    sent.push_back(k);
            size_t const count =
                complete ? sent.size() : uniform(rng, 0, sent.size());
            for (size_t i = 0; i != count; ++i)
            {
                Node const k = sent[i];
                // Ingestion's checks (§9.2), which an honest sender passes.
                if (!mirror.ids.empty())
                    check(*mirror.ids.rbegin()->second <= source[k],
                          "an honest node's timestamp is not below the newest");
                bool path = true;
                for (Node const p: fenwick_path(k))
                    if (p != k)
                        path = path && mirror.has(p);
                check(path, "an honest node arrives after its Fenwick path: "
                            + std::to_string(k.value));
                mirror.ids[k] = source[k];
            }
            if (complete && newest)
            {
                for (Node const k: alive_after(*newest))
                    check(mirror.has(k),
                          "after a complete stream the mirror holds alive-after(newest): "
                          + std::to_string(k.value));
            }
        };

        for (int step = 0; step != 150; ++step)
        {
            clock += m + 1s*static_cast<int64_t>(uniform(rng, 0, 3*60));
            snapshot();
            if (chance(rng, 0.3))
            {
                clock += 1s*static_cast<int64_t>(uniform(rng, 0, 30));
                session(chance(rng, 0.7));
                auto const res = mirror.prune(m, clock);
                if (!mirror.breadcrumb)
                {
                    // A first session cut off before any node: nothing yet.
                    check(mirror.ids.empty(), "no breadcrumb only when empty");
                    continue;
                }
                Node const h = mirror.breadcrumb->head();
                check(path_present(mirror, h), "R5");
                for (auto const &[k, ts]: mirror.ids)
                {
                    check(path_present(mirror, k), "R7: " + std::to_string(k.value));
                    if (k <= h)
                        check(in_alive_after(h, k), "R4: no leftover");
                }
            }
        }
        // The source stops; a complete session; time passes.
        session(true);
        clock += 24h*365;
        auto const res = mirror.prune(m, clock);
        check(res.head == newest, "HEAD reaches the source's newest node");
        for (auto const &[k, ts]: mirror.ids)
            check(source.contains(k), "the mirror holds nothing the source has dropped");
    }
}

}

int main(int argc, char *argv[])
{
    int const iterations = argc > 1 ? std::atoi(argv[1]) : 2000;
    uint64_t const seed = argc > 2 ? std::strtoull(argv[2], nullptr, 10) : 1;

    scenario_2();
    scenario_2a_2b();
    scenario_2d();
    scenario_3_and_4();
    scenario_6();
    scenario_11();
    scenario_11a();
    scenario_13_and_14();
    edge_cases();

    Rng rng(seed);
    property_safety(rng, iterations);
    property_rate(rng, std::max(1, iterations/10));
    property_honest(rng, std::max(1, iterations/20));

    if (failures)
    {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("discovery-test: all checks passed (%d iterations, seed %llu)\n"
                "property a: HEAD moved %ld, stayed %ld, first breadcrumb %ld, "
                "CorruptRepository %ld; nodes deleted in %ld\n",
                iterations, static_cast<unsigned long long>(seed),
                stats.moved, stats.stayed, stats.first,
                stats.corrupt, stats.deleted);
    return 0;
}
