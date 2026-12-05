# DeFCoN Core v23.1.1 — release notes

## What you must do, and by when

| You run | Upgrade to v23.1.1 before | Estimated time (UTC) |
|---|---|---|
| **v23.1.0** | **block 187 200** | Monday 14 December 2026, about 11:45 |
| **v23.0.0** | **block 191 232** | Monday 21 December 2026, about 13:20 |

| | Block | Estimated time (UTC) |
|---|---|---|
| Activation of v23.1 | **191 232** | Monday 21 December 2026, about 13:20 |
| Wallets start mixing the larger CoinJoin amounts | 191 808 | Tuesday 22 December 2026, about 13:35 |

**v23.1.1 is a mandatory upgrade. It moves the activation of v23.1 from block 187 200 to block
191 232.** v23.1.0 was withdrawn on 4 December 2026 to give operators more time. The rules that
start at the activation are those of v23.1.0, unchanged. Only the block they start at has moved,
and with it the block from which wallets mix the larger CoinJoin amounts, from 187 776 to
191 808.

**If you run v23.1.0, upgrade before block 187 200.** v23.1.0 still starts the v23.1 rules at
block 187 200, and the network does not. From that block on, the two refuse each other's blocks
that pay a masternode, which is nearly every block, and a v23.1.0 node stops following the
network's chain. Upgrading from v23.1.0 is a binary swap: stop the node, replace the programs,
start it.

**If you run v23.0.0, upgrade before block 191 232**, straight to v23.1.1. From that block on, a
node still running v23.0.0 refuses the network's blocks that pay a masternode, which is nearly
every block, and stops following the network's chain.

**Back up your data directory first, and everything the node uses from outside it**, with the
node stopped. "Taking the backup" in the v23.1.0 notes lists what to copy.

**Upgrade early, masternodes first, and do not coordinate a single moment.** If a large share of
masternodes restart within the same few minutes, the quorum round covering that window can fail.

The times are **estimates**, not promises. They were computed on 5 December 2026 from block
181 782 and the average spacing of the 5 760 blocks before it, 151.4 seconds. A spacing one per
cent longer or shorter moves block 191 232 by about four hours, and block 187 200 by about two.
**The block heights are exact; the clock times are not.**

### If a v23.1.0 node was still running at block 187 200

This concerns a v23.1.0 node that, before it was upgraded, refused one of the network's blocks at
or above 187 200 and stored that refusal, or accepted even one block at or above 187 200 that only
v23.1.0 accepts, or both. The two rule sets part at the first block from 187 200 on that they
judge differently. That is nearly always block 187 200 itself, which pays a masternode. Only where
both versions accepted the network's block 187 200, which can happen when it pays no masternode,
do they part at a later block, for example one that has to record one of the two quorum types
v23.1 ends. A node can hold such a refusal with its tip below block 187 200, so the tip height
alone does not settle it.

The sign that a node is affected is a line in its log (`debug.log`),
`InvalidChainFound: invalid block=<hash>  height=<height>`, with a height of 187 200 or more and
the hash of the network's block at that height, as a block explorer or an upgraded node shows it.
The same line is also written for blocks refused for other reasons, so compare the hash, not only
the height. A hash from `defcon-cli getblockhash <height>` that differs from the network's at a
height of 187 200 or more shows that the node's chain branches off from the network's there; that
branch may also be an ordinary one that both versions accept, so on its own it does not show that
the node is affected. Neither a missing log line nor a matching hash rules a node out: the log may
have been trimmed, and a matching hash at one height says nothing about the next. A node is not
affected, and is upgraded with a binary swap like any other, if you know that v23.1.0 never tried
to add block 187 200 or a later one to its chain with this data directory, for example because it
was still catching up below that block whenever it ran v23.1.0. The height of its tip does not
show this on its own.

For a node that is affected, the upgrade alone may not be enough. The checks v23.1.1
makes at startup for a late upgrade look only at blocks from 191 232 on. With the default settings,
depending on what the node has stored, it may take the network's block it refused again at its
first start, or stay where it is. With a higher `-checklevel` (`-addressindex`, `-spentindex` and
`-timestampindex` set it to 4) it may instead stop at startup with "Corrupted block database
detected" and offer to rebuild the block database. **Upgrade it, then start it once with
`-reindex`** (for the desktop wallet, add `-reindex` to its command line for that one start, or
accept the rebuild it offers). The node validates the blocks it has stored again under the v23.1.1
rules, leaves out those they refuse, and follows the network from there. A pruned node downloads
the chain again for this. **If you cannot tell whether a node is affected, start it once with
`-reindex` as well:** that is safe in every case, only slower.

A v23.1.0 node that was switched off before any block 187 200 existed, and is upgraded before it
starts again, is not affected: a binary swap is enough.

---

## What v23.1.1 changes

| | What |
|---|---|
| The activation height | `V231_MAINNET_ACTIVATION_HEIGHT` is **191 232** (`src/chainparams.cpp`), a multiple of 576 as 187 200 was. Everything bound to it follows: the six rules, the end of `llmq_400_60` and `llmq_400_85`, the masternodes' larger CoinJoin amounts from block 191 232 and the wallets' from block 191 808, 576 blocks (about a day) later. Testnet stays unscheduled. |
| Payments wait less behind the hourly Sentinel reports | v23.1.0 lets InstantSend messages go ahead of reports that are not checked yet. While the reports go round, InstantSend messages and transactions could still wait behind repeats of reports a node already holds. They may now go ahead of such repeats too (#546). |

## Reading the v23.1.0 notes

The [v23.1.0 release notes](https://github.com/defcon-project/defcon/blob/v23.1.1/doc/release-notes/release-notes-23.1.0.md)
describe the v23.1 rules and every other change since v23.0.0. They describe v23.1.1 as well,
with these numbers in place of theirs:

| Where the v23.1.0 notes say | Read for v23.1.1 |
|---|---|
| v23.1.0 | v23.1.1 |
| block 187 200 | block 191 232 |
| block 187 199 (the tip before the activation) | block 191 231 |
| block 187 776 (wallets mix the larger amounts) | block 191 808 |
| block 187 775 | block 191 807 |
| Monday 14 December 2026, about 11:10 UTC | Monday 21 December 2026, about 13:20 UTC |
| Tuesday 15 December 2026, about 11:20 UTC | Tuesday 22 December 2026, about 13:35 UTC |

## What does not change

- The rules that start at the activation, and the three larger CoinJoin amounts: as in v23.1.0.
- The peer protocol version: 70243, as in v23.1.0. Nodes on v23.1.0 and v23.1.1 connect to each
  other, and below block 187 200 they follow the same chain.
- The mainnet checkpoint and the chain data that go with it (block 177 408), the fixed seeds, the
  configuration options and the RPC commands.
- The data directory and the wallets: nothing in them is converted.

## Upgrading, and going back

**From v23.1.0, before block 187 200: a binary swap.** Stop the node, replace the programs, start
it. No `-reindex` is needed.

**From v23.0.0, before block 191 232**, as the
[v23.1.0 notes](https://github.com/defcon-project/defcon/blob/v23.1.1/doc/release-notes/release-notes-23.1.0.md#upgrading-and-going-back)
describe, with v23.1.1 in place of v23.1.0 and block 191 232 in place of 187 200.

**Do not go back to v23.1.0**: it starts the v23.1 rules at block 187 200. **Until block 191 232
you can go back to v23.0.0** the same way as from v23.1.0: v23.1.1 stores nothing differently.
From block 191 232 there is no way back.

## Where to get it, and how to verify it

The binaries are published as a release of the project repository:

**https://github.com/defcon-project/defcon/releases/tag/v23.1.1**

The files are those of v23.1.0, under the same names:

| File | Contents |
|---|---|
| `defcon-linux.tgz` | Linux x86-64, built for glibc 2.31 (Ubuntu 20.04) and newer |
| `defcon-windows.zip` | Windows x86-64 |
| `defcon-apple.tgz` | macOS 11 or newer, Intel x86-64 |
| `SHA256SUMS` | one line per archive |
| `SHA256SUMS.binaries` | every program inside the archives |
| `SHA256SUMS_apple` | the macOS archive and the macOS programs |
| `BUILDINFO.txt` | the source commit, tree, tag, build targets and the mainnet activation height |
| `RELEASE_NOTES.md` | these notes, with the archive hashes and the source commit at the end |

Each archive holds the five programs and the license (`COPYING`). **The archive hashes are also
printed at the end of the copy of these notes attached to the release**, so the checksum file and
the release text can be checked against each other.

```
# Linux
grep ' defcon-linux.tgz$' SHA256SUMS | sha256sum -c
# macOS
grep ' defcon-apple.tgz$' SHA256SUMS | shasum -a 256 -c
# Windows, PowerShell: prints True when the file matches
(Get-FileHash defcon-windows.zip -Algorithm SHA256).Hash -eq '<the hash in the defcon-windows.zip line of SHA256SUMS>'
```

**There is no detached signature.** The checksums show that a download arrived intact. They do not
show where it came from. Take them from the release page itself, not from a copy someone sent you.

**The macOS binaries are unsigned and not notarized, and they are Intel only**, as in v23.1.0:
clearing the quarantine mark (`xattr -d com.apple.quarantine defcond`) or approving them in System
Settings is required.

### Checking what you are running

The release reports **23.1.1** and speaks protocol **70243** (`defcond -version`, and
`getnetworkinfo` for the protocol version). On mainnet, `defcon-cli getblockchaininfo` (with
`chain` `main`) lists the activation under `softforks` as `v231`, with `height` **191 232**; a
mainnet node that shows `height` 187 200 there still runs v23.1.0.

---

## What has been measured, and what has not

The release builds on commit `51b7f3ee` of the development branch, which is v23.1.0 and the fix;
the release commit adds the new height, the version, the manual pages and these notes.

**Measured:**

- The project's hosted checks, the unit tests, the functional tests of the hosted gate and the fuzz
  regression run, passed on the fix (pull request #546).
- On a build of the release code, every unit suite of the hosted gate passed, and so did the
  functional tests of the v23.1 rules and of the larger CoinJoin amounts.
- The fix was reviewed independently before it was merged, and it comes with unit and functional
  tests of its own.
- The new height: the unit tests hold mainnet at block 191 232, with the masternode payment of
  10 000 DFCN at block 191 231 and 5 000 DFCN from block 191 232, and the two quorum types ending
  there. A Linux archive of the release code, started on mainnet parameters, reports `height`
  191 232.
- A late upgrade from v23.1.0, on a local test network, with two nodes standing in for v23.1.0
  (scheduled at an earlier height than the others). Both had refused the network's block at that
  height. The one that had stopped there took that block again at its first start with the
  network's height and followed the network's chain, and a later start with `-reindex` arrived at
  the same tip. The other had gone on from there on a block only it accepted: it stayed where it
  was, also while connected to the network, until one start with `-reindex`, after which it
  followed the network's chain.
- The release packaging, run with the recipe of v23.1.0 on the release code: the archives hold what
  is listed above, the Linux binaries need nothing newer than glibc 2.31, the Windows binaries need
  no runtime DLL, the macOS binaries need macOS 11, and the Linux archive starts on Debian 13.
- The wallet was tried with the Linux archive of the release code, on a local test chain, once from
  the published v23.0.0 archive and once from the published v23.1.0 archive: an encrypted legacy
  wallet made by the older version kept its balance under v23.1.1, received a payment while locked
  and kept it across a restart; after a payment out, a backup of it from the older version restored
  under v23.1.1 showed that balance after its rescan, and the older version opened the wallet again
  with the same balance.

**Not measured, and stated plainly:**

- **How much sooner a payment locks on mainnet while the reports go round.** The fix has not run on
  the live network before this release.
- **The late upgrade from v23.1.0 on a real chain.** It was tried only on the local test network
  described above.
- Everything the v23.1.0 notes list as not measured is still not measured.

---

## Checksums

The hashes of the three archives are in `SHA256SUMS` on the release page and at the end of the
copy of these notes attached to the release; the commit they were built from is in `BUILDINFO.txt`.
