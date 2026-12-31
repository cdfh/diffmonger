# Tree structure

Diffmonger's tree structure and the invariants it satisfies
are central to its value as a backup tool.
This section introduces the tree and its value from a user perspective by way of examples.
It then goes on to define the mathematical structure of the tree and the invariants it
maintains.

Recall from the introduction that every snapshot taken by diffmonger results in a node
being inserted into a tree structure.
These nodes are assigned consecutive integer indices starting from 0.
Figure 1 shows the tree after 24 snapshots have been taken.
Recall that each snapshot is stored as a difference from its parent in the tree,
forming a chain anchored at the root.
Thus, to reconstruct the snapshot associated with node 23,
diffmonger applies the following chain of differences:
0, 16, 20, 22, 23. The snapshots associated with the other nodes in the tree
can be reconstructed in a similar way.

![Figure 1: The tree after the insertion of 24 nodes. Only nodes 23,22,21,20,18,16,12,8, and 0 are alive.](imgs/tree-23-kept-nodes-only.svg)

The tree contains only 9 nodes despite 24 snapshots having been taken,
and so it is apparent that most snapshots were short lived and have since been pruned.
To visualise the sparsity of the tree,
Figure 2 shows the tree as it would exist had no nodes been pruned
(pruned nodes are unshaded);
without pruning, the tree becomes a regular
[Fenwick tree](https://en.wikipedia.org/wiki/Fenwick_tree).

![Figure 2: The tree after the insertion of the 24 nodes, with pruned nodes shown (unshaded). The tree is rightwards leaning, with the greatest depth of 5 at the right spine and a depth of 2 at the left spine (note: this is a description of the current tree for readers without access to images; in the general case, a Fenwick tree is not always deepest at the right spine, but is always right leaning).](imgs/tree-23.svg)

The sparsity becomes increasingly extreme as more snapshots are taken.
Figure 3 shows the tree as it exists after 7920 snapshots have been taken
and Figure 4 shows the tree after 1,000,001 snapshots have been taken
(in both cases, showing only the alive nodes as the corresponding Fenwick trees are too large to visualise).

![Figure 3: The tree after insertion of 7920 nodes. Only nodes 7919,7918,7917,7916,7914,7912,7908,7904,7896,7888,7872,7840,7808,7744,7680,7552,7424,7168,6656,6144,5120,4096,2048, and 0 are alive.](imgs/tree-7919-kept-nodes-only.svg)

![Figure 4: The tree after insertion of 1,000,001 nodes. Only nodes 1000000,999999,999998,999996,999992,999984,999968,999936,999872,999808,999680,999424,998912,998400,997376,995328,991232,983040,966656,950272,917504,851968,786432,655360,524288,262144, and 0 are alive.](imgs/tree-1000000-kept-nodes-only.svg)

Despite the sparsity, each tree contains a high density of nodes near the
most recently inserted node.
For example, although the 1000001-tree contains only 27 nodes,
those nodes include 1000000, 999999, 999998, 999996, and 999992.
<!--
./build/diffmonger-zfs util/alive-after node=1000000 | xargs perl -e 'print join(",", @ARGV), "\n"; $prev = shift; for my $x (@ARGV) { printf("%d, ", $x - $prev, log($prev - $x)/log(2)) } print "\n"'
-->
Represented as offsets from the most recently inserted node,
these are 0, -1, -2, -4, and -8.
While this initially appears to be a sequence of 0 followed by successive negative powers of two,
the sequence later goes on to make deviations from this pattern.
However, these deviations are minor (shifts and additional insertions)
and do not change the trend of an approximately doubling progression.

This density structure is perhaps most readily apparent by plotting
the nodes as spikes on a number line.
Figures 5, 6, and 7 show the nodes present in the 24-tree, 7920-tree, and 1000001-tree, respectively,
each plotted as upwards ticks on a number line with 0 at the left and values increasing to the right.
Also plotted are ticks at the positions of $`\{n, n - 2^0, n - 2^1, \ldots,\}`$
where $n$ is the most recently inserted node.
While the upper ticks often do not align with the lower ticks,
they have a similar density structure.

<!-- ./build/diffmonger-zfs util/alive-after node=23 | \
   xargs ./tools/numberline-visualisation.pl >build/comb.tex ; \
   ( cd build ; latex comb.tex && dvisvgm comb.dvi --font-format=woff )
-->
![Figure 5: The nodes of the 24-tree, plotted as upper spikes on a number line. Relative to the right, spikes are at 0, -1, -2, -3, -5, -7, -11, -15, and -23.](imgs/comb-23.svg)

![Figure 6: The nodes of the 7920-tree, plotted as upper spikes on a number line. Relative to the right, spikes are at 0, -1, -2, -3, -5, -7, -11, -15, -23, -31, -47, -79, -111, -175, -239, -367, -495, -751, -1263, -1775, -2799, -3823, -5871, and -7919.](imgs/comb-7919.svg)

![Figure 7: The nodes of the 1000001-tree, plotted as upper spikes on a number line. Relative to the right, spikes are at 0, -1, -2, -4, -8, -16, -32, -64, -128, -192, -320, -576, -1088, -1600, -2624, -4672, -8768, -16960, -33344, -49728, -82496, -148032, -213568, -344640, -475712, -737856, -1000000.](imgs/comb-1000000.svg)

## Mathematical details

The tree's unusual structure arises from two functions,
```math
P(n) = n - \mathrm{LSB}(n),
```
and
```math
T(n) = n + 3\cdot\mathrm{LSB}(n),
```
where $`n \in \mathbb{Z}_{> 0}`$ and
$`\mathrm{LSB}(n)`$ is the value of the least significant set bit of $n$
(i.e., so that if $`n = \sum_{i \geq 0}\ c_i 2^i,`$ where $`c_i \in \{0,1\},`$
then $`\mathrm{LSB}(n) = 2^{\min\{i \geq 0 : c_i = 1\}}`$).
If $n$ is a non-root node in the tree, then $P(n)$ is its parent
and $T(n)$ is the point at which it shall be pruned from the tree
(i.e., so that after insertion of node $T(n)$, node $n$ shall no longer exist).
It immediately follows that the set of nodes alive after the insertion of node $n$
is given by
```math
A_n = \{0\} \cup \{ k \in \mathbb{Z}_{> 0} \  \mid \  k \leq n \wedge T(k) > n \}.
```

These dynamics give rise to the following three invariants:

1. After insertion of node $n$,
   a path exists from the inserted node to the root that is $O(\log n)$ in depth
   (lifetime invariant).
2. The total number of stored snapshots in the diffmonger repository at the time of
   taking the $n$-th snapshot is $`{O(\log n)}`$ (repository size invariant).
3. After insertion of node $n$,
   for all $`d \in \mathbb{Z}`$, $`0 < d \leq n`$,
   there always exists at least one alive node in
   $`\{ k \in \mathbb{Z} \  \mid \  n - d \; \leq \; k \; \leq \; n - \lfloor d/2 \rfloor\}`$
   (node distribution invariant).

Proofs of these invariants,
and that the code in [diffmonger.hpp](../src/diffmonger.hpp) computes the functions above,
are in [Proofs.pdf](https://cdfh.github.io/diffmonger/Proofs.pdf);
they are also checked by brute force for every $n$ up to $`2^{28}`$
in [node.cpp](../test/node.cpp).

## Efficiency analysis

Diffmonger's tree structure necessarily incurs some space overhead and write amplification
compared to storing snapshots as an unbroken linear chain of differences.
Assuming that each snapshot introduces 1 unit of new, unique, incompressible data
(i.e., so that compression and deduplication opportunities do not apply),
then a linear chain is the optimal storage mechanism to avoid space overhead and
 write amplification.
Diffmonger's space consumption is a factor of 1.69 times the optimal in the average case
(precisely, $`1 + \ln 2`$ in the limit, averaged over each doubling of the number of snapshots),
and less than 2 times in the worst case,
rising to less than 2.5 times between storing a snapshot and pruning the tree.
If snapshots differ in size, these worst cases become 2 and 3 times a linear chain
(with reasonable assumptions; see [Proofs.pdf](https://cdfh.github.io/diffmonger/Proofs.pdf)).
Diffmonger's amortised write amplification grows with the logarithm of the number of
 snapshots taken.
A repository with $`2^{28}`$ commits will incur a total write amplification of 15x the optimal.
