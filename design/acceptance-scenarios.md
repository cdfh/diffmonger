# diffmonger: acceptance scenarios

What the code must do in the situations that matter for pruning, mirroring
and quarantine. Each scenario is tested; the header of
`test/regression-tests/scenarios.sh` maps every scenario to its test.
Scenario numbers are never renumbered or reused.

| # | Scenario | Expected |
|---|---|---|
| 1 | `send` after every snapshot | Mirror's nodes equal the source's. |
| 1a | As 1, with the mirror starting each session: `receive cmd=ssh =…` against a forced `diffmonger send R=…` on the sender | Same result as 1. |
| 1b | Text written into the stream before the protocol starts (a shell startup file that prints, say) | The session fails at the first message; nothing ingested. |
| 1c | A library writes to standard output during `send` or `receive` run without `cmd` | The text appears on standard error; the stream is unaffected. |
| 2 | A mirror in step; then 24 snapshots in seconds, sent together, at a rate of one minute | All 24 that the source still holds are ingested at once. HEAD moves to the largest received node within the budget since its last move, and on each later run to the largest within the budget then, until it reaches the newest. |
| 2a | A source silent for a decade, then a sync of 100 nodes | HEAD moves to the 100th at once; `A` becomes that node's timestamp (about the time of the sync). |
| 2b | As 2a, followed at once by a sync of 9900 more | They wait: one number per `mindur` from the new `A`. |
| 2c | A `send` after a lapse that is cut off part-way; then one that completes | The first ingests a prefix, prunes (HEAD moves within the prefix as far as the budget allows), and fails because the stream was cut off. The second carries on from the last node ingested. |
| 2d | Mirror at 12 (holding 0 4 8 10 11 12) receives the source's state at 34 (16 24 28 30 32 33 34); the budget reaches 20 | HEAD moves to 16, although 16 lacks 14 and 15; 4, 10 and 11 are deleted; `node=trusted` restores 16. Later runs move on as the budget allows. |
| 3 | Mirror at 39; the source's complete state at 64 is ingested | HEAD moves to 64; pruned to `alive-after(64)`. |
| 4 | Mirror at 39; a `send` of the source's state at 64 (48 56 60 62 63 64) cut off after 56 | 48 and 56 ingested. HEAD moves to 56 if the budget allows. `receive` fails because the stream was cut off; so does `send`. `list-nodes` lists what arrived, with no warning, and exits 0. `restore` with no `node` fails, naming 48 and 56, and offers `node=latest` and `node=trusted`. The next `send` starts above 56. |
| 5 | A sender sends 60 without 56 (on 60's Fenwick path), or a node not above the mirror's greatest node | Refused: ingestion stops, what was committed stays, pruning runs, `receive` fails and so does `send`. |
| 6 | A forged node 1,000,000,000 sent with nothing beneath it | Refused (its Fenwick path is missing). |
| 6b | A forged node 1,000,000,000 sent after a forged Fenwick path | Ingested and quarantined; it waits in quarantine, at one number per `mindur`. Honest nodes below it can no longer be ingested (a denial, not a loss), until `discard` drops it. `list-nodes` lists the forged nodes as quarantined. |
| 6a | Mirror at 39 holding the source's complete state at 64 (so node 48 is present without 47, 46 or 44) | No warning: only node 64 is checked. |
| 7 | Nothing above the mirror's greatest node on the sender | Nothing ingested; pruning runs; exit 0. |
| 8a | The mirror already holds the limit of nodes above its breadcrumb | Nothing ingested; failure reported; pruning still runs and can shorten the queue. |
| 8b | Nodes sent would take the mirror past the limit | The lowest-numbered are ingested up to the limit; failure reported. |
| 9 | Any read-only command | Repository bytes identical before and after. |
| 11 | Nodes whose `id` timestamps are forged, in order: spread back across a past quiet period, or in the future | No effect on when they pass. A future timestamp gives `A_new` = the present. |
| 11a | The source's clock a few seconds ahead of the mirror's; ingestion right after each snapshot | Each node passes in the run that ingests it. |
| 11b | A node sent whose timestamp is below that of the mirror's newest node | Refused at ingestion, which ends there; `receive` fails, naming it; pruning still runs. The nodes ingested before it are kept and graduate as quarantine allows (R11). |
| 11c | Mirror at 39 pruning towards 64, killed after the breadcrumb write, at any point in the deletions (node 39 deleted or not) | The breadcrumb says 64, which is present with its Fenwick path. `list-nodes` shows the remaining nodes dead at 64 as left over; `restore` with no `node` restores 64; a copy of the mirror taken now restores the same. The next `receive` deletes the leftovers. |
| 11d | As 11c, then the next `receive` brings a newest node without the whole of its alive-after set | HEAD moves as quarantine allows; the leftovers are deleted; nothing is said of the node missing; exit 0. |
| 11e | Power loss during a prune that moves HEAD | After restart the breadcrumb names a present head with its whole Fenwick path, whichever deletions survived (§4.4). |
| 12 | `snapshot` killed between its commit and its breadcrumb write, at any point in the deletions | Newest node is `L + 1`. The next `snapshot` finishes it (deletes the rest of its prune set, writes the breadcrumb) before creating `L + 2`. No hang; correct list. |
| 13 | New mirror: no breadcrumb, nodes ingested (its first `receive` killed before its pruning wrote the breadcrumb) | All trusted, the highest node taken as the head: `list-nodes` shows them trusted (any node dead at the highest, after several killed sessions, as left over); `restore` with no `node` restores the highest. The next `receive` writes the breadcrumb for its highest node, with no quarantine, and deletes what is dead at it. |
| 14 | Breadcrumb whose head node is absent, or has no readable `id` (only possible by outside interference or an incomplete copy) | `receive`, `trust-all-and-prune` and `snapshot` fail and delete nothing. `list-nodes` works, and warns that the trusted set is damaged; `restore` with no `node`, or `node=trusted`, fails naming restorable nodes; `node=N` works. No message points to `send` or `receive`. |
| 15 | Killed between `zfs snapshot` and the commit | Repository unchanged. Next run adopts the snapshot, then takes another. |
| 16 | Mirror at 39 pruning towards 64, killed before the breadcrumb write | Nothing deleted; the breadcrumb still says 39, which is present. The next `receive` moves to 64 as before. |
| 17 | `snapshot` cannot finish the previous node (its backend snapshot is not as recorded) | Fails; no snapshot taken; no change. |
| 18 | A `breadcrumb/tmp` with arbitrary content exists | No effect; replaced at the next breadcrumb write. |
| 19 | `snapshot` fails for any reason before its commit | Repository byte-for-byte unchanged, apart from catching up. |
| 20 | Any command except `init` and `init-mirror` on a directory with no `diffmonger-version`, or with one holding anything but a known UUID (including a directory that otherwise looks like a repository) | Refuses; nothing created, changed or removed. |
| 21 | A stream cut off within a node | That node is not ingested; pruning runs; `receive` fails. The next `send` sends the node again. |
| 21a | A complete stream whose newest node lacks part of its alive-after set, every node having its Fenwick path (a source made by an export up to an earlier node, §8.5; a sender that left nodes out) | Everything ingested; pruning runs; nothing is said of it, by `receive` or by `list-nodes`; exit 0. |
| 22 | A node is changed or removed on the sender after being ingested | The mirror's node is unchanged; it is not sent again. |
| 23 | Ingestion killed at any point | Every node in the mirror is complete; the next run ingests the rest. |
| 24 | `snapshot` started while `send` runs on the same repository | It waits for `send` to finish. |
| 25 | A sender whose `repository-uuid` differs from the mirror's | `send` fails before sending anything; `receive` refuses it in any case. Nothing ingested. |
| 26 | First `receive` on a new mirror, killed after writing `repository-uuid` (and `keys/public`, if encrypted) but before `initargs` | The mirror is tied to that source, with no source yet. The next `receive` from it writes the rest and carries on; one from another source is refused, changing nothing. |
| 27 | A key slot added on the source after the mirror was created | Sent to the mirror by the next `send`; an existing slot is never replaced. |
| 28 | `receive` on a repository with no `mirror-config` | Fails; no change. |
| 28a | A mirror copied, without `mirror-config`, to another machine | `list-nodes` and `restore` behave exactly as on the mirror. |
| 28b | `restore` with no node when nodes are above the breadcrumb | Fails, naming them; `node=latest` and `node=trusted` both work. |
| 28c | `snapshot` on a copied mirror with nodes waiting | Fails, saying quarantined nodes exist. After `trust-all-and-prune`, it works once the head has been restored into the dataset. |
| 28d | `trust-all-and-prune` when the highest-numbered node lacks its full alive-after set | Moves HEAD to it and prunes, with no warning. |
| 28e | `list-nodes` with and without nodes waiting | Same table shape; `show=trusted` prints bare numbers in both cases. |
| 29 | `list-nodes` and `restore` on a repository that is read-only, or owned by another user | Both work without `nolock`, taking the lock: while another command holds it, they wait. Nothing is created. |
| 30 | The same on storage where the lock cannot be taken | Fail; the message mentions `nolock`. With `nolock=true`, both work and nothing is created. |
| 31 | `nolock=true` with `snapshot`, `receive`, `import-keyslot` or any other command that can change the repository | Refused; no change. |
| 32 | `nolock=even-when-writing` with `snapshot` | Runs without the lock and says so on standard error. |
| 33 | Two commands on one repository at once | The second waits for the first, saying so on standard error. |
| 34 | A command is killed while holding the lock | The next command takes it at once, and says nothing of waiting. |
| 35 | Mirrors A at 9 and B at 5; the source is lost and carried on from a copy of B, with a push to A after every snapshot | Every push fails, saying why, and A ingests nothing, while the source is at 5 to 23; from 24 A takes what is sent. Every node A holds restores throughout. |
| 35a | As 35, with `discard after=5` on A | A's next session succeeds, and brings every node the source holds above the highest A kept. |
| 35b | As 35, with `send` from A into the copy before its `mirror-config` is deleted | The copy is level with A; every later push to A succeeds. |
| 36 | A sender whose newest node is the mirror's greatest, but another version of it | Refused; its key entries are taken; nothing is ingested; pruning runs. |
| 37 | A copy of a repository in which one node has been replaced by another version of itself | `verify` fails, naming a node that does not belong with its parent; so do `restore` and `export-repository` of a node above it, before anything is sent. |
| 38 | `discard after=N` on a mirror, below and above its breadcrumb head, `N` present or pruned | The nodes left are those at or below `N`; the head is the highest of them, or as it was if that is lower. The next session brings the source's nodes above. |
| 38a | As 38, killed at any point | Every node held restores. Running it again leaves what 38 leaves. |
| 38b | `discard` with nothing above `after` | No change; exit 0. |
| 39 | A source's dataset put back to node 4 with 7, or 9, the newest | `snapshot` refuses, changing nothing. After `discard after=4`, with the dataset or without, it takes node 5, holding the present data. |
| 39a | `discard` with no dataset, on a source whose dataset was not put back | The dataset is untouched, the dropped nodes' backend snapshots included. None is adopted: each later snapshot is a new one, holding the present data. |
| 39b | `discard` on a source, killed at any point, then run again | As 39 or 39a. Between the two, `snapshot` refuses, also when one node alone is left above the head. |
| 39c | `discard after=L` with no dataset, on a source whose newest node `L + 1` is unfinished, its dataset not put back | Node `L + 1` is dropped. The next snapshot is a new node `L + 1`, holding the present data. |
| 39d | `discard` with its dataset, on a source whose dataset was not put back | The dropped nodes' backend snapshots are destroyed and no other; the live data is untouched; the next snapshot holds the present data. |
| 40 | `discard` with a dataset that does not hold the backend snapshot of the newest node it keeps | Refused; no change. |
| 40a | `discard` on a mirror with a dataset | Refused; no change. |
| 41 | `snapshot` killed between its commit rename and the `fsync`; `send`; then a power loss at the source | The node the mirror has been sent is present at the source after the restart. |
| 42 | `snapshot` killed between `zfs snapshot` and the commit; then a `discard` that drops a node, the dataset not put back; then `snapshot` | The killed run's backend snapshot is not adopted: the node taken holds the present data. If the `discard` was given the dataset, that snapshot is destroyed. |
| 43 | A source's repository is lost and its dataset is not; the source is carried on, on that dataset, from a copy of a mirror that was one node behind | The lost repository's backend snapshot of the next node is not adopted: the node taken holds the present data. |
| 44 | A command killed between a rename in the repository and the `fsync` of its directory; then any command that may change the repository; then a power loss | Whatever the second command built on is there after the restart: it made the rename durable before anything else (§4.4). |
| 45 | The backend snapshot of a source's newest node, 8, is destroyed, a mirror holding 8; `discard after=7` on the source, with its dataset, and on the mirror | `snapshot` refuses until the first `discard`; then it takes a new node 8, holding the present data. The mirror refuses the source until the second, then takes the new 8 and all that follows. |
