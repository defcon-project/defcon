# DeFCoN Core v23.1.0 — release notes

> **v23.1.0 was withdrawn on 4 December 2026.** v23.1.1 moves the activation these notes describe
> from block 187 200 to block 191 232, and a node running v23.1.0 must be upgraded before block
> 187 200. See the v23.1.1 release notes. The text below is that of the v23.1.0 release.

## What you must do, and by when

| | Block | Estimated time (UTC) |
|---|---|---|
| **Upgrade every node before** | **187 200** | Monday 14 December 2026, about 11:10 |
| Activation | **187 200** | the same block |
| Wallets start mixing the larger CoinJoin amounts | 187 776 | Tuesday 15 December 2026, about 11:20 |

**Upgrade to v23.1.0 before block 187 200.** This is a mandatory upgrade. From that block the rules
for what a block pays change. A node still running v23.0.0 refuses the network's block 187 200 and
everything built on it, the upgraded network refuses the blocks such a node produces, and the node
stops following the network's chain.

**Back up your data directory first, and everything the node uses from outside it**, with the
node stopped.

**The deadline is the activation block itself.** Unlike v23.0.0, this release has no earlier
cut-off. The peer protocol version rises from 70242 to 70243, but a node goes on accepting peers
that speak 70242, so nothing disconnects a node that has not upgraded before 187 200, and no ChainLock
pause is scheduled.

**Upgrade early, and do not coordinate a single moment.** v23.1.0 can run from the day it is
published. The rules bound to 187 200 sleep until then; everything else in the release, a long list of
fixes, works from the first start. If a large share of masternodes restart within the same few
minutes, the quorum round covering that window can fail.

The times are **estimates**, not promises. They were computed on 28 November 2026 from block
177 985 and the average spacing of the 5 760 blocks before it, 151.2 seconds; a spacing one per
cent longer or shorter moves block 187 200 by about four hours. **The block height is exact; the
clock time is not.**

---

## What v23.1 is

One number again. `V231_MAINNET_ACTIVATION_HEIGHT` is **187 200** in this release
(`src/chainparams.cpp`). Testnet stays unscheduled in this release.

At that one height, **six** changes turn on at once, on mainnet:

| # | What |
|---|---|
| 1 | **The masternode payment falls from 10 000 to 5 000 DFCN per paid block.** The staking reward stays 500 DFCN, so a block that pays a masternode and takes the full staking reward creates 5 500 DFCN instead of 10 500. |
| 2 | The quorum type `llmq_400_60` stops forming. It signed ChainLocks before v23. Since block 144 888 the Q60 profile `llmq_defcon` signs them, but masternodes went on generating keys for the old type. |
| 3 | The quorum type `llmq_400_85` stops forming. It exists for a signalling mechanism inherited from Dash that this chain does not use. From the height a block may carry no commitment of either retired type. |
| 4 | No superblock path skips the ceiling on what a staked block may create. Superblocks were retired at 144 888; from 187 200 the ceiling is checked the same way at every height. |
| 5 | When masternodes are registered but none of them can be paid, the block pays no masternode, and its coinbase holds nothing but its empty first output. See "A block with no payable masternode" under Detailed changes. |
| 6 | Every masternode payment a block owes needs a coinbase output of its own. A masternode whose owner and operator are both owed part of the payment is paid in two outputs, also where the two are identical. See "Each masternode payment in its own output" under Detailed changes. |

They cannot be set individually. `ApplyV231ActivationBundle` writes them from the one height, and
`CheckV231ActivationBundle` refuses to start if they ever disagree.

187 200 is a multiple of 576. A key-generation cycle of a retired type that started below 187 200 still
completes and its result is still mined; none starts at or above it. Both types stay known to the
software, so the history they signed can still be verified.

**There is no network switch that can delay or cancel the activation.** It is compiled into the
release.

**One more change follows 187 200 without being a block rule: three larger CoinJoin amounts.** From
187 200, masternodes open mixing sessions for 100.001, 1000.01 and 10 000.1 DFCN, and from block
187 776, about a day later, wallets mix coins of these amounts. Both are counted by the height of
the next block, as the block rules count: a masternode accepts such a session once its tip is
block 187 199, a wallet starts once its tip is 187 775. Blocks are checked the same way with or
without them. See "If you mix with CoinJoin" and "CoinJoin: three larger amounts".

### What does not change at 187 200

- **The staking reward**: 500 DFCN per block, as before.
- **ChainLocks and InstantSend**: signed by the Q60 profile before and after. Signing needs 41 of a
  quorum's 60 members, and a masternode that has not upgraded stops signing the network's chain at
  187 200: the more masternodes run v23.1.0 by then, the less likely locking is to stall.
- **The peer protocol version**: v23.1.0 speaks 70243 from its first start, before and after
  187 200; v23.0.0 speaks 70242.
- **The Sentinel layer**: it goes on recording and does not punish. The enforcing half still has no
  height in this release; `dslstatus` shows `enforcementheight` 2147483647.

---

## What changes the day you upgrade

These take effect the moment you run the new binary, at any height. Each is described in full
under "Detailed changes"; this is the short version, by who it concerns.

### If you stake

- **Staking now combines small outputs, and by default that links addresses.** New since v23.0.0:
  with `-stakecombine=1`, the default, a winning stake can spend up to 19 more of the wallet's
  outputs along with it. With the default `-stakecombinescope=wallet` they may come from different
  addresses of the same wallet, which links those addresses on the chain.
  `-stakecombinescope=key` keeps combining within the winning key, and `-stakecombine=0` turns it
  off. Masternode collateral amounts, CoinJoin denominations and CoinJoin collateral amounts are
  never combined. The transaction list shows such a stake as **Staked (combined)**. The policy is
  described in [`doc/stake-combine.md`](https://github.com/defcon-project/defcon/blob/v22.1.x/doc/stake-combine.md).
- **An encrypted wallet can stake without a full unlock.** `walletpassphrase <passphrase> <timeout> true`
  unlocks it for mixing and staking only; sending and exporting keys stay refused in that state.
  Changing the passphrase no longer changes the state, and `getwalletinfo` shows it as
  `unlock_mode`. One thing to watch: a timed unlock made over RPC still ends with the wallet
  locked, also when the wallet was unlocked for staking in the desktop wallet in the meantime.
  Staking then stops without a message, so unlock for staking again once a timed unlock has run
  out.
- **The network weight and the expected time to a reward read about two thirds of what they did.**
  The old figures were too high. Which stake wins a block did not change. The automatic stake
  target size follows the same figure, so a wallet may split a staked amount into more outputs
  than before.
- **Staking twice with one wallet shows up.** `getblockchaininfo` counts the cases the node has
  seen of one staker signing two blocks at the same height, most often one wallet running on two
  nodes. Nothing is refused or penalised.

### If you run a masternode

- **From 187 200 the payment is 5 000 DFCN per block.** An operator share set as a percentage keeps
  its percentage.
- **From 187 200 your node forms only `llmq_defcon` quorums.** The key generation for `llmq_400_60`
  and `llmq_400_85` ends, and so do the PoSe penalties a masternode could collect by missing it.
- **From 187 200 your masternode opens mixing sessions for the three larger CoinJoin amounts**
  (100.001, 1000.01 and 10 000.1 DFCN). Nothing has to be configured.
- **The Sentinel layer costs a masternode less work.** Since v23.0.0, Sentinel processing no longer
  delays quorum key generation, verified reports are not verified again, copies of a report the
  node already holds are not decoded, old messages are refused earlier, and fewer messages are
  sent back to peers that already sent them.
- **Payments wait much less behind the hourly Sentinel reports.** A node checks the signatures of
  the reports on a thread of its own, and InstantSend messages go ahead of reports that are not
  checked yet, so a payment sent while the reports go round waits much less for its lock.
- **Your BLS operator key is unchanged by the upgrade.** Do not regenerate it.
- The log no longer shows "quorum initialization failed" for quorum types that do not form at
  that height.

### If you mix with CoinJoin

- **Three larger amounts join the five standard ones: 100.001, 1000.01 and 10 000.1 DFCN.** The
  standard amounts end at about 10 DFCN, so on their own they suit smaller sums. Masternodes open
  sessions for the larger amounts from 187 200, and wallets mix them from block 187 776. The wallet
  knows the amounts from its first start: it counts their rounds and keeps such coins out of
  staking and combining.
- **Your wallet mixes coins of the larger amounts, but it does not make them.** You make them
  with one normal payment to yourself. The recipe is in the wallet's CoinJoin help and under
  "CoinJoin: three larger amounts".
- **From block 187 776, while mixing is switched on, the wallet mixes every coin of these
  amounts that it can spend with its own key on a standard (P2PKH) address, whatever the target
  balance is**, also a coin that someone else paid to you. To keep a coin out, lock it before you start mixing.
- **A normal payment can spend a coin of a larger amount like any other coin**, mixed or not.
  Lock the coins you want to keep, or choose the coins of a payment yourself.
- **Coins of a CoinJoin amount do not stake and are not combined.** From the first start, a coin
  of exactly one of the eight amounts earns no staking reward, mixed or not, and neither staking
  nor `combineoutputs` combines such coins or the mixing collaterals with other coins. See
  "Staking and CoinJoin coins".
- In the desktop wallet, the CoinJoin help explains the amounts and how much mixing suits, and
  the target balance in Options takes at most 10 000 DFCN.

### If you use BLS addresses, PSBTs or several wallets

- **BLS keys are not derived from the wallet's seed.** A legacy wallet that pays a BLS address
  sends its change to a new BLS key, so back up the wallet file after such a payment
  (`dumpwallet` does not include BLS keys).
- A descriptor wallet that pays a BLS address now keeps its change. To receive at a BLS address,
  use a legacy wallet.
- An encrypted legacy wallet now sees payments to its BLS addresses while it is locked. A wallet
  that missed such payments under an earlier version needs one rescan (`rescanblockchain`).
- Each wallet signs BLS inputs only with its own BLS keys.
- When the wallet cannot write a transaction to its file, it says so and finds the transaction
  again at the next start, instead of losing it.

### If you run an exchange, a block explorer or a monitor

- **From 187 200, a block that pays a masternode pays it 5 000 DFCN** (a block with no payable
  masternode pays none). Anything that checks or displays block rewards against a fixed 10 000
  needs the new figure from that height.
- **Once the next block is 187 200 (the tip at 187 199), `llmq_400_60` and `llmq_400_85` are no
  longer listed** by `quorum list` and the other calls that enumerate the quorum types in use.
- `getblockchaininfo` lists the activation height under `softforks` as `v231`, with `active` false
  until the block before 187 200.
- The peer protocol version is 70243 (`getnetworkinfo`).
- `getbalances` counts fully mixed coins of the larger CoinJoin amounts in `mine.coinjoin`, and
  `listunspent` lists coins of these amounts under `coinType` 1 and 2 by their rounds; `coinType`
  3 leaves them out.
- `getblockchaininfo` has a new `chainlock` object; its `age_blocks` counts the blocks above the
  last ChainLock, which a monitor can alert on.
- `getblockchaininfo`, `getnetworkinfo` and `getmininginfo` carry a warning while the node's peers
  keep offering a chain the node does not move to (see "Headers on a deep branch").
- `quorum rotationinfo` is removed. `help` lists the commands by topic; command names, arguments
  and replies do not change.
- `protx listdiff` reports changes to the four Sentinel fields of a masternode's state.

### If your node was left behind

A node now accepts headers that arrive without their blocks only within limits. One consequence
matters for upgrades: **a node that stayed on its own chain for more than 100 blocks does not move
back to the network's chain on its own.** It warns in the log and over RPC, and the way back is a
trusted, up-to-date node added with `addnode`. A node that upgrades only well after 187 200 can be in
this position. See "Headers on a deep branch".

Two more things about a node in that position. The warning comes only from peers the node
connected to itself: a node that has incoming connections only is not warned. And the node keeps
dropping an outgoing peer it syncs from after about 22 minutes (`Disconnecting outbound peer ...
for old chain` in the log), because it does not take the headers that peer offers; the peer is not
at fault.

A node that merely fell behind on the network's chain, because its computer slept or its
connection dropped, catches up as before. Once its initial sync is done it fetches the staked
blocks it missed one after another; see "Network: staked blocks whose parent is missing".

### In the desktop wallet

- **The Abyss theme has been reworked throughout.** Every page starts with its name and a line
  about what it is for, and has at most one blue button, for its main action. The Overview shows
  the network's state in one bar (block height and age, synchronization and ChainLock state,
  peers, masternodes, mempool) and has a staking card that says whether the wallet is staking,
  and if not, why, with one button to start, pause or unlock it. The Send page puts coin control
  first and shows a summary of the payment beside the recipients; the Receive page opens on your
  address and its QR code. An empty list says why it is empty and offers the next step.
- **The Abyss window can be made much smaller.** A page that does not fit scrolls, and in a
  narrow window the Overview and the Send page stack into one column.
- **Abyss has a still backdrop of dark blue waves.** The moving night sky of v23.0.0 and its
  switch in the Appearance settings are out of sight for now; nothing in the background moves.
- In Abyss the pages used less often (CoinJoin, Multisig, Masternodes, Governance) fold under
  "More" in the sidebar. Four buttons at the top right open the settings, hide the amounts, lock
  or unlock the wallet and open the console. The Wallet and Tools menus show related entries side
  by side. Amounts are shown without trailing zeros, with every digit in the tooltip, and text
  is drawn in the regular weight until you choose another.
- **In the Abyss theme the Send page has no fee chooser:** a payment always pays the wallet's
  recommended fee. The other themes keep the chooser.
- Buttons show keyboard focus in the Abyss, Light and Dark themes. The Light theme is easier to
  read: its buttons, table headers and top bar are a darker blue, and grey buttons and
  unselected tabs have darker text.
- **The transaction list puts amounts that do not count yet in brackets:** unconfirmed payments
  and maturing rewards, in every theme. The type filter no longer offers "Mined", and the recent
  transactions on the Overview and the "Most Common" filter now include masternode rewards and
  payments to yourself.
- A stake that combined outputs is listed as **Staked (combined)**, and its details show the
  inputs, the new outputs and the reward.
- **The console window has a searchable Commands tab.** It lists every command by topic, says
  what each may do (only read, or change things; whether it needs a wallet or may ask for the
  passphrase), and offers examples to copy or to put into the input line without running them.
  The console hides more of the private keys and passwords typed into it, on screen and in its
  history, and warns before a reply that contains keys.
- The CoinJoin help describes the standard and the larger amounts, the recipe for making coins of
  the larger amounts, and how much mixing suits. The CoinJoin balance on the Overview and the
  balance on the CoinJoin Send page count fully mixed coins of the larger amounts, and that
  page's coin list (Inputs…) lists them with the other CoinJoin coins.
- Fixed: a crash when Options was closed with Cancel after trying another theme; a crash when a
  wallet was closed while it was being opened; a saved transaction type filter that the list no
  longer has left the list empty; saving a PSBT or a multisig setup said "saved" without looking
  at the write.
- The masternode list refreshes faster, and only while it is on display.
- QR codes are drawn in black on white with whole pixels for each module, in every theme.
- On macOS the application has its own identifier, apart from Dash Core's; the system may ask
  once more whether it may show notifications.
- The wallet's own text comes in 17 languages; seven inherited ones that nobody maintained are
  gone. See "Languages of the desktop wallet".

Known limits of the desktop wallet. v23.0.0 has all of them too, and none of them touches money:

- On the Send and the CoinJoin Send page the Tab key runs in a circle from the amount to "Add
  Recipient" and back; Shift+Tab and the mouse reach everything.
- In the Abyss, Light and Dark themes, check boxes, sliders and buttons that show only an icon do
  not show keyboard focus.
- With the font size at the end of the Appearance slider on a display scaled to 125 %, the bottom
  of some labels and check boxes is cut by a pixel or two, most visibly in Light and Dark.
- On a display scaled to 125 %, in the smallest Abyss window, the Send page scrolls sideways
  while coins are selected by hand.

---

## Detailed changes

### Rules that start at the activation height

#### A block with no payable masternode

If masternodes are registered but none of them can be paid, because every one is
banned or suspended, a staked block has no masternode payout. The honest producer
already leaves the coinbase empty in that case; from the v23.1 height a rule checks
it. The coinbase of such a block may then hold nothing but its empty first output:
no payout, and no extra data.

Two things follow. The height cannot be scheduled before superblocks are retired,
nor together with the platform share of masternode rewards (mn_rr), since either
could put an output of its own into that coinbase. Every release network already
retires superblocks earlier and schedules no platform share, so neither changes
anything there; a regtest that schedules the height names both.

Nothing changes before the height. On mainnet it is block 187 200, and testnet stays
unscheduled; a devnet can schedule it with `-v231activationheight=<n>`, and a regtest
with `-testactivationheight=v231@<n>`. The condition itself is rare: it needs every
masternode on the network to be banned at once.

#### Each masternode payment in its own output

A masternode whose owner and operator are both owed part of the payment is paid in
two coinbase outputs, the owner's and the operator's. From the v23.1 height every
expected payment needs a coinbase output of its own, also where two payments are
identical.

The honest producer has always added both outputs, so nothing changes for
masternode owners, operators or stakers. Nothing changes before the height either:
blocks below it are checked as before. On mainnet the height is block 187 200.

#### No commitment of a quorum type that is not enabled

From the v23.1 height `llmq_400_60` and `llmq_400_85` form no more quorums. A
block could still carry an empty (null) commitment of such a type: the block
checks counted the commitments of the enabled types only, and an empty
commitment was taken on its shape. No quorum came of it; it only took room in the
block. From the v23.1 height a block that carries a commitment of a type that is
not enabled for it is refused (`bad-qc-not-allowed`), empty or not.

The honest block producer never adds such a commitment, so nothing changes for
stakers or masternodes. Nothing changes before the height either: blocks below
it are checked as before. On mainnet the height is block 187 200.

#### A node upgraded after the v23.1 height

- A node that was still on an earlier version at the v23.1 activation height
  may have gone on from there on blocks that only the earlier rules allow: its
  own, or those of other nodes that had not upgraded. Once upgraded, such a
  node does not start on that chain. It stops with "Blocks at or above the
  v23.1 activation height were accepted by an earlier version and have to be
  validated again", and the log names the block. Restart it once with
  `-reindex` (the wallet offers to rebuild the block database; answer yes): the
  node validates the blocks it has stored again, leaves out those the v23.1
  rules refuse, and gets the rest from the network.
- A node that was still on an earlier version when the network's block at
  the height reached it has refused that block, and stored the refusal.
  Once upgraded it does not start on that block index either: it stops
  with "Blocks refused at or above the v23.1 activation height have to be
  validated again". Restart it once with `-reindex`, as above;
  `-reindex-chainstate` is refused the same way. (A pruned node downloads
  the chain again for this. If the node had also gone on from a block of
  the earlier rules, a plain start shows the message of the first point
  instead; the remedy is the same.)
- A node of this version asks for the same `-reindex` if it is restarted
  after it has refused a block at or above the height and before it has
  connected its first block there, a short interval at the activation.
  After a power loss or a crash this can also happen somewhat later, until
  the node has next written its block index (about hourly, and at every
  regular stop).
- A node that has connected a block at or above the height with this
  version is not affected, nor is one that holds no block from the height
  on yet (stopped before the network reached it, or switched off across
  it).
- To tell the two apart, a node marks each block it connects from the height
  on in its block index, and asks for one `-reindex` when its active chain
  holds an unmarked block at or above the activation height it now runs
  with. In a devnet or regtest data directory that happens when those blocks
  were connected by a build that did not mark them: one made from the
  development branch before 2026-11-23 (#537), or one started without the
  height or with a higher one.

### Network and synchronisation

#### Network: headers and blocks that arrive without their data

- A proof-of-stake header costs nothing to make, and every header a node stores stays in its block
  index for good. A node now stores a header that comes without its block only up to 24 blocks above
  its tip (more when its tip is behind, so a node catching up still follows the real chain), not when
  it branches off more than 100 blocks below the tip (a peer added with `addnode` or given the `noban`
  permission is exempt; see "Headers on a deep branch"), and not when it conflicts with a ChainLock.
  Each peer can also open at most 32 new branches in 24 hours with headers whose blocks it does not
  send, or with blocks the node did not ask for; inbound peers of one network group share that number
  (see "New branches from inbound peers"). Whatever is over these limits is dropped without
  penalising the peer, so nodes are not disconnected for sending it.
- A node left on its own branch for more than 100 blocks does not move back on its own: it warns, and
  a trusted peer brings it back (see "Headers on a deep branch").
- Headers announced above the tip whose blocks never arrive no longer keep the masternode sync -- and
  with it staking and the masternode services -- waiting after a restart: the sync's blockchain stage
  now also ends once the node's own chain tip is less than 30 minutes old.

#### Network: staked blocks whose parent is missing

- Once a node has finished its initial sync, it asks its peers for a proof-of-stake block, and takes one from them,
  only when it has the chain that block builds on; blocks from peers whose parent never arrives are no longer stored.
  A node that falls behind after its initial sync (for example after its computer slept) therefore downloads the
  blocks it missed one after another. A node in its initial sync downloads in parallel as before, and blocks given
  with `submitblock`, `-loadblock` or `-reindex`, or fetched with `getblockfrompeer`, are taken as before.

#### Headers on a deep branch

- A node takes headers that arrive without their blocks only on a branch that
  leaves its chain at most 100 blocks below its tip (a limit new in this
  release; v23.0.0 had none). A node that stayed on a chain the rest of the
  network left more than 100 blocks ago (for example one upgraded only after an
  activation, or cut off for a long time) therefore does not move to the
  network's chain on its own.
- Such a node now says so: a line in the log, at most once an hour, and a
  warning in `getnetworkinfo`, `getblockchaininfo`, `getmininginfo` and the GUI
  while its outbound peers keep offering such a chain. The warning clears a day
  after the last time they did.
- The way back is a trusted, up-to-date node added with `addnode` (or given the
  `noban` permission, for example `-whitelist=noban@<address>`): such a peer is
  not held to the 100-block limit, so the node can take its chain and move to
  it, if that chain is valid and does not conflict with a ChainLock this node
  has accepted. A conflicting ChainLock needs separate recovery; adding the peer
  is not enough then. The trust is real: such a peer can also add a longer
  branch of headers without blocks than other peers can.

#### New branches from inbound peers

- A node takes only a limited number of new branches a day from a peer when
  they come as headers without their blocks, or as blocks it did not ask for
  (32 that are never connected, a limit new in this release). For inbound peers
  this number is now kept for the peer's network group, not for the single
  connection, so reconnecting does not start it again.
- Inbound peers of one network group therefore share the number. Outbound
  peers, peers added with `addnode` and peers with the `noban` permission keep
  their own, so the node goes on following the chain through them.

#### Blocks-only mode

- A node started with `-blocksonly`, in a build with the wallet, now handles
  the CoinJoin queue's network messages and `getcoinjoininfo` correctly.
  `getcoinjoininfo` keeps its `queue_size` field there, with the value 0.

#### Block import

- A damaged copy of a proof-of-stake block read on `-reindex` or `-loadblock`
  (a bad or overlong block signature, or a damaged coinstake) no longer marks
  the block as invalid, so the node takes the good copy from its peers instead
  of stalling. `submitblock` now answers `bad-txnmrklroot` for a
  proof-of-stake block whose coinstake was damaged so that the block reads as
  proof of work.

#### A missing quorum record

- When the node's own database is missing the record of a quorum commitment
  mined in the active chain, or holds it in a form that cannot be decoded, the
  node no longer marks the next good block as invalid, which kept it off the
  chain even after the database was rebuilt. It now stops with a message
  asking for a restart with `-reindex`, and the debug log names the quorum
  whose record is missing.

### InstantSend, quorums and CoinJoin

#### InstantSend

- A lock that names a cycle with no quorum no longer makes the node drop the
  other locks it was checking with it.
- A lock with more inputs than a transaction can have is still refused, but no
  longer counts against the peer that relayed it.
- Locks that arrive before their transaction are kept one per transaction, and
  a lock that has waited an hour makes room for a new one, so the waiting list
  can no longer fill up for good.

#### CoinJoin

- A masternode now looks up the inputs of a mixing request's collateral through
  the same mempool-aware coin view as the mixing inputs themselves, and holds the
  chain lock while it reads them. A collateral that spends an output which does
  not exist is refused like any other invalid collateral.
- The amounts of a mixing request's collateral are checked against the money
  range before they are added up, so a collateral with an amount out of range is
  refused early.

#### The CoinJoin help and the target balance

- The CoinJoin help now says how much mixing suits, and the target balance field in Options takes at most
  10,000 DFCN instead of 21,000,000 (a larger target saved earlier is kept until it is changed).

#### CoinJoin payments with the fee subtracted from the amount

- A payment from the mixed (CoinJoin) balance has no change: what its coins
  hold beyond the amount goes to the fee. With "Subtract fee from amount"
  switched on, that rest was taken twice, from the recipient's amount and from
  the coins, while the wallet showed it once, so the payment paid a higher fee
  than the wallet showed. Now the recipient's amount is reduced only by the fee
  the transaction needs, the rest of the coins is paid once, and the fee shown
  is the fee paid. Payments without fee subtraction, and payments that are not
  made from the mixed balance alone, are built as before.

#### Quorum types that do not form

**Logging**

- Masternodes no longer log "quorum initialization failed" for quorum types that do not form on the
  network at that height. The line stays for a type that does form but has too few members.

**RPC changes**

- `quorum dkginfo`: `next_dkg` now counts only quorum types that form at that height, and
  `upcoming_dkgs` no longer lists a cycle at or above a type's formation end. On a chain above the
  Q60 formation the value of `next_dkg` does not change, because `llmq_defcon` shares the 24-block
  grid of the types it no longer follows.

#### Quorum rotation removed

The never-activated Dash quorum rotation (DIP0024) is gone. No public DeFCoN network registered a rotating
quorum type, so blocks, quorums, ChainLocks and InstantSend on those networks are unchanged.

- The `quorum rotationinfo` RPC is removed. On the public networks it only ever returned an error.
- The P2P messages `getqrinfo` and `qrinfo` are ignored: a request gets no answer and no penalty, and an
  unsolicited `qrinfo` is no longer penalized. Their names and v2 short IDs stay reserved.
- `quorum listextended` now reports `quorumIndex` (always 0) for every quorum, as `quorum info` does. Before,
  it reported it only for rotating quorums, which no public network had.
- Regtest: the `dip0024` softfork and the `-testactivationheight=dip0024@<height>` option are gone, the
  rotating `llmq_test_dip0024` quorum type no longer exists, and InstantSend is signed by
  `llmq_test_instantsend`, which is now always enabled, with one quorum per 24-block DKG cycle.
- Regtest: an existing regtest chain made by an earlier version can stop working with this version. Measured
  on such a chain made with the default settings: block 442, the first quorum mining window after DIP3, lacks
  the `llmq_test_instantsend` commitment this version requires and is rejected, so `-reindex` stops at block
  441. From block 444 on, the old blocks also carry commitments of the removed rotating quorum type, which this
  version cannot disconnect: a reorganization that has to disconnect such a block fails, and the node refuses
  to start ("Corrupted block database detected") when such a block is among the recent blocks it checks at
  startup. To start a new chain, stop the node and rename the `regtest` directory rather than deleting it:
  without `-walletdir`, the regtest wallets are inside it. Mainnet, testnet and devnet did not register a
  rotating quorum type or `llmq_test_instantsend` before this change either, and the mainnet chain holds no
  rotating commitment, so their data is not affected.

### Staking

#### Staking and CoinJoin coins

- Staking no longer combines CoinJoin coins. With `-stakecombine` (on by default) a winning stake
  can also spend up to 19 of the wallet's small outputs, smallest first, within the block's size
  and the wallet's budget limits, and with the default `-stakecombinescope=wallet` it takes them
  from any address of the wallet. A wallet that mixed and staked could therefore spend some of its
  mixed coins and mixing collaterals with each win and pay them to its staking address, which
  linked them on the chain. Staking and `combineoutputs` now leave out every output whose amount
  is a CoinJoin denomination (10 000.1, 1 000.01, 100.001, 10.0001, 1.00001, 0.100001, 0.0100001
  or 0.00100001 DFCN) or a CoinJoin collateral amount (0.0001 to 0.0004 DFCN), in both scopes.
  On testnet and regtest, where the staking floor is zero, a stake won by a coin of a CoinJoin
  collateral amount takes no other output with it. Only the wallet changes; blocks and network
  rules stay the same.
- `combineoutputs` no longer reports a batch with an output of exactly a CoinJoin denomination
  amount as stakeable, since staking skips such a coin: with `staking_only` or `output_size` a
  batch otherwise within the staking limits fails with "Batch cannot be laid out within staking
  amount limits", otherwise it reports `stakeable_amounts` false. A preview now sizes each batch for the kind of address the send pays
  to (P2SH for a `sh(pkh(...))` receiving descriptor), still without taking a key.
- Known limitation: the rule goes by amount, so an ordinary output of exactly one of these amounts
  is left out too; it can still be spent normally. Coins combined before this change stay linked,
  and with the default scope staking still links the wallet's other addresses.
- Wallets that mix and still run an older version can turn combining off with `-stakecombine=0`, or
  keep it within the winning key with `-stakecombinescope=key`.

#### Staking without a full unlock

- A wallet unlocked for mixing only (`walletpassphrase <passphrase> <timeout> true`) can now also
  stake. Sending, message signing and exporting keys stay refused in that state, exactly as before,
  and the wallet is locked again after a restart. An encrypted staking wallet therefore no longer
  has to be fully unlocked to produce blocks. If CoinJoin mixing is enabled and running, this unlock
  also lets it go on mixing, as it always did.
- Signing a partially signed transaction now always needs a full unlock: with a wallet unlocked
  for mixing only, `send` returns the transaction unsigned, as a PSBT, and does not send it, and
  the PSBT and multisig dialogs of the desktop wallet report the inputs as unsigned.
- Locking and unlocking for mixing only now take turns, so the wallet always ends up in the state
  one of them asked for. Likewise `listdescriptors true` now checks for a full unlock under the same wallet lock
  as the export itself, as `dumpprivkey` and `dumpwallet` already did.
- Known limitation, unchanged: some commands check for the full unlock only when they start --
  sending from the desktop wallet, `gobject prepare` and governance votes, `protx update_registrar`.
  If, while one of them is still running, the wallet is locked and unlocked for mixing only (which
  needs the passphrase), it can still complete. Started while the wallet is unlocked for mixing only,
  they are refused.

#### Staking figures and messages

- The network stake weight (`netstakeweight` in `getstakinginfo`) assumed a
  valid coinstake time every 6 seconds; with this chain's time mask one comes
  every 4 seconds, so the figure was about 1.5 times too high. It is now about
  two thirds of what it was, and so is the expected time to a reward
  (`expectedtime`), which is computed from it.
- The automatic stake target size is computed from the same figure. Between its
  lower and upper limits it is now about two thirds of what it was; at a limit
  it can stay the same, and a size set with `-staketarget` is not affected.
  With a smaller target a wallet can split a staked amount into more
  outputs, and stops combining small outputs at a smaller size, than before.
  Which blocks and coinstakes are valid, and their format, are unchanged.
- When staking cannot be switched on for a wallet (it is locked, holds no
  private keys, its coinstake descriptors cannot be added, or it was loaded a
  moment ago and the staking list does not have it yet), the reason is now
  written to the log without `-debug=pos`.

#### Double signing and combining, as the node reports them

**RPC changes**

- `getblockchaininfo` has a new `stake_double_signs` object. `count` is how many times since the
  node started it has seen a staker sign twice: two different blocks at one height that spend the
  same kernel and are both signed by that kernel's owner (the key the kernel's output pays), most
  often one wallet staking on two nodes at once. Blocks that name somebody else's kernel under a
  key of their own, which anyone can write, are not kept and never count; nor are blocks on a
  kernel that could not have staked them (too young, its value or age out of range, or its hash
  over the target), which the owner of any coin could sign, or on a parent that is not on the
  node's active chain, where the node cannot judge the stake yet. The latest one is
  named by `last_height`, `last_kernel` and `last_blocks`, and logged once. This is observation
  only: nothing is refused or penalised. Limits: a second block is seen only if the node accepts
  it, which in practice means one that arrives before the next block does; the record is kept in
  memory for the last 100 blocks below the tip and for at most 10,000 height and kernel pairs, and
  is lost on restart; a kernel whose output the node cannot read when it first sees a block on it
  (already spent, for example after a restart) is not tracked; and only kernels paying a public key
  or a public key hash, which are the ones the wallet stakes, have an owner key to compare.

- `getstakinginfo` has a new `stake_combine_rest_allowance` per wallet: what is left of the
  wallet's resting-value budget for optional consolidation (`stake_combine_rest_budget_bps`). When
  it is 0, a win combines only outputs under the minimum stakeable amount.

**Logging**

- With `-debug=pos`, each win's coinstake plan line now says how many outputs consolidation left
  out and why: `budget` (over what may still be spent or set resting), `size` (no room for more
  inputs), `split` (taking it would not reduce the wallet's outputs) and `signature` (no key, or
  signing failed), next to `room`, the inputs the block still had space for. With
  `-stakecombine=0` the line says `combine=off`. Staking itself does not change.

### Wallet

#### BLS keys belong to their wallet

- Each wallet now signs BLS inputs only with its own BLS keys, and only the calls that are asked
  to sign add BLS signatures. Locking, unlocking or loading one wallet no longer affects the BLS
  keys of another.

#### Change of payments to BLS addresses

- A descriptor wallet that pays a BLS address now sends its change to an
  ordinary address of its own. Before, the change went to a new BLS key, which
  a descriptor wallet stores but does not count as its own: the change was
  missing from its balance and could not be spent from it. Change that earlier
  versions sent this way stays stored in the wallet file, but this version does
  not show or spend it either.
- A legacy wallet still sends the change of a payment to a BLS address to a new
  BLS key. That key is not derived from the wallet's seed, so back up the wallet
  file after such a payment (`dumpwallet` does not include BLS keys).
- Only a payment to a BLS public key counts as one. Before, any output script of
  50 bytes or more, such as a data carrier, also sent the change to a new BLS
  key.
- A descriptor wallet stores BLS keys (`bls generate`) but does not count
  payments to their addresses as its own; `listblsaddresses` and the help of
  `bls generate` now say so. To receive at a BLS address, use a legacy wallet.

#### Locked wallets and BLS addresses

- An encrypted legacy (non-descriptor) wallet now knows the payments to its own
  BLS addresses while it is locked or unlocked for mixing and staking only.
  Before, such a payment was not recorded when it arrived in that state and
  stayed missing until a rescan (`rescanblockchain`), and recorded ones dropped
  out of the balance while the wallet was locked. Spending them needs the full
  unlock, as before.
- `listblsaddresses` lists the BLS addresses of a locked wallet as well, legacy
  or descriptor; it returned none for one before.
- The wallet file format is unchanged. A legacy wallet that missed such
  payments under an earlier version needs one rescan to find them.

#### BLS keys that could not be saved, and wallets without private keys

- A new BLS key that could not be written to the wallet file is no longer one
  of the wallet's keys. Before, `bls generate`, `importblsprivkey` or a payment
  that needed a BLS change address reported the failure, but the wallet went on
  listing the key's address (`listblsaddresses`), and a legacy wallet went on
  counting payments to it, until its next start, when the key was gone. A BLS
  key is not derived from the wallet's seed.
- A wallet created without private keys (`disable_private_keys`) takes no new
  BLS secret key. `bls generate` fails in it, and a legacy one whose payment to
  a BLS address leaves change asks for a change address instead of making a BLS
  key for it. A BLS key that an earlier version saved in such a wallet stays in
  its file: this version does not remove it.

#### PSBTs with a BLS input

- `walletprocesspsbt` with `finalize=false` now finalizes an input it signs
  with a BLS key. A BLS signature does not fit the partial signature record of
  a PSBT, so the PSBT the wallet returned was refused by the next step,
  `decodepsbt`, `combinepsbt` and `finalizepsbt` of the same node included.
  Inputs signed with ECDSA keys stay partial signatures as before.

#### A zero fee in the PSBT preview

- The PSBT preview shows a fee of zero, with the total amount, when the fee is zero, and says that the fee
  cannot be calculated only when the analysis cannot determine it.

#### Wallet unlock modes

- Changing the wallet passphrase (`walletpassphrasechange`, or in the GUI) now
  leaves the wallet unlocked the way it was: locked, unlocked for mixing and
  staking only, or fully unlocked. Before, a wallet unlocked for mixing and
  staking only came out of the change fully unlocked from the call and locked
  from the GUI, or, after a wrong old passphrase, locked, and staking stopped.
- `getwalletinfo` shows the mode in a new field, `unlock_mode`: `locked`,
  `mixing_staking_only` or `full` (encrypted wallets only).
- Unchanged: a timed full unlock (`walletpassphrase` without `mixingonly`)
  ends with the wallet locked, also when it was unlocked for mixing and staking
  only before. To keep staking, unlock it for mixing and staking again after a
  full unlock ends, or use `walletlock` and `walletpassphrase ... true`.

#### Wallet transactions that could not be saved

- When the wallet cannot write a transaction to its file (a full or failing
  disk), it logs an error and no longer moves on the block it has recorded as
  processed, so the next start rescans from there and finds the transaction
  again. Before, the transaction could be missing from the wallet after a
  restart.
- A rescan now fails when it cannot save a transaction it found, and goes on
  failing until the transaction is saved: `rescanblockchain`, `upgradetohd`
  and the rescan at startup report it, as do `importmulti`, `importprivkey`,
  `importaddress`, `importpubkey` and `importwallet`. `importelectrumwallet`
  does not check the result of its rescan.
- `importprunedfunds` returns an error when the transaction could not be saved,
  instead of reporting success.

#### Languages of the desktop wallet

- The wallet no longer offers seven languages it inherited from Dash: Arabic, Bulgarian, Dutch,
  Finnish, Romanian, Slovak and Thai. Nobody maintained them: almost half to more than
  half of the wallet's text was missing in each, so the wallet showed a mix of that language and
  English. Where one of them was selected, or is the language of the computer, the wallet's own text
  is now in English; standard dialogs drawn by Qt can still follow the computer's language. English,
  German, French, Spanish, Portuguese, Russian, Japanese, Korean and Simplified Chinese stay, Italian,
  Polish, Turkish, Traditional Chinese and Vietnamese are back, and Ukrainian, Indonesian and Hungarian
  are new.
  The wallet's translations are maintained in the DeFCoN Transifex project
  (https://app.transifex.com/defcon/defcon/); a removed language can come back once it is translated
  there.

### RPC, logging and the console

#### `protx listdiff`

- `protx listdiff` now reports changes to the four Sentinel layer fields of a masternode state. An
  `updatedMNs` entry includes `missedServiceEpochs`, `lastServiceEpoch`, `rewardSuspended` and
  `dslBanHeight` when they changed, under the same names and types as the full masternode state.
  Previously a change to only these fields appeared as an empty object. Existing keys are
  unchanged.

#### The age of the last ChainLock

- `getblockchaininfo` has a new `chainlock` object. `enabled` tells whether ChainLocks are switched
  on. While the node enforces a ChainLock, `height`, `blockhash` and `time` name the locked block,
  and `age_blocks` counts the blocks of the active chain above the newest block a ChainLock covers:
  0 while the tip is locked. These are the blocks a reorg can still replace. If the ChainLock
  quorum stops signing, the chain goes on without ChainLocks and `age_blocks` keeps growing, which
  a monitor can alert on. Existing keys are unchanged.

#### Console help by topic

**RPC changes**

- `help` lists the commands by topic. The `Evo` and `DeFCoN` groups are gone: their commands are now
  under `CoinJoin`, `Governance`, `Keys and signatures`, `Masternodes`, `Network security` and
  `Sentinel`; `combineoutputs` moved to `Staking`, and `setcoinjoinrounds` and `setcoinjoinamount` to
  `CoinJoin`. Developer commands (`faultinject`, `quorum dkgsimerror`) and deprecated ones
  (`getunconfirmedbalance`, and `getassetunlockstatuses` and `quorum platformsign`, left over from Dash
  Platform) are no longer listed by `help`, by the subcommand lists of `help quorum` and
  `help masternode`, or by the completion of the Qt console. They still run, and `help <command>`
  still describes them. `help masternode` now lists `connect`, and no longer the hidden `current` and
  `winner`. Command names, arguments and replies do not change.

**GUI changes**

- The console's `help-console` page begins with a short way in to this network's commands, and it can
  be translated.

#### The limit on a block's time

- A block refused as `time-too-new` is logged with the limit the rule applied,
  the node's adjusted time plus this chain's 3 minutes, rather than plus
  Bitcoin's two hours. The help of `importmulti`, `importdescriptors` and
  `pruneblockchain` gives the same window in seconds where it said two hours.
  The rule itself does not change.

#### The v23.1 activation height over RPC

- `getblockchaininfo` lists the v23.1 upgrade under `softforks` as `v231`, in
  the form of a buried deployment: `height` is the activation height, and
  `active` tells whether the next block is at or above it. The entry is there
  only where the height is scheduled: on mainnet and testnet from the release
  that sets it, on a devnet started with `-v231activationheight=<n>`, and on a
  regtest with `-testactivationheight=v231@<n>`. A node whose
  `help getblockchaininfo` describes `v231` and whose reply does not list it
  carries no activation height. Earlier builds never list it, scheduled or
  not.

### Test networks and removed switches

#### Devnet: rehearsing the v23.1 upgrade

The new devnet-only option `-v231activationheight=<n>` schedules the v23.1 upgrade on a
devnet without rebuilding the binary. From that height the masternode payment falls from
10000 to 5000 DFCN per block, `llmq_400_60` and `llmq_400_85` stop forming, and no
superblock path skips the coinstake ceiling.

The height must be a multiple of 576, above the devnet's Q60 ChainLocks switchover and not
below its proof-of-stake coinbase bound, so the lowest it can take is 8064. Every node must
run with the same value before that height, because a node without it forks off there. The
option has no effect on mainnet, testnet or regtest. On mainnet the v23.1 height is
187 200, testnet stays unscheduled, and a regtest node can schedule it for testing with
`-testactivationheight=v231@<n>`.

#### Removed: the DIP0020 and BRR activation switches

The activation switches (deployments) of two Dash upgrades, DIP0020 and the
block reward reallocation (BRR), are removed. On mainnet, testnet and devnet
their activation heights were set to a value that is never reached; only
regtest, the local test network, had them switched on, from its first block.
The script opcodes DIP0020 introduced do not depend on the switch and are not
affected. Block validation, rewards and stored data do not change.

Visible only on regtest: `getblockchaininfo` no longer lists the `dip0020` and
`realloc` softforks (mainnet, testnet and devnet did not list them), and
`-testactivationheight=brr@<height>` is no longer accepted; a node started
with it stops with "Invalid name".

### CoinJoin: three larger amounts

Beside the five standard amounts (0.00100001, 0.0100001, 0.100001, 1.00001 and 10.0001 DFCN) the
network and the wallet know three more: **100.001, 1000.01 and 10 000.1 DFCN**. The standard
amounts end at about 10 DFCN, and one payment from coins of the standard amounts can be at most
about 6 700 DFCN; the larger amounts are for larger sums.

#### When each part starts

| From | What |
|---|---|
| The first start of v23.1.0 | The wallet recognises all eight amounts: it counts the rounds of a coin of a larger amount, lists it as a CoinJoin coin (`listunspent`), and keeps it out of staking and combining. Nodes announce mixing transactions of the larger amounts as such only to peers that speak protocol 70243, never to a peer on 70242, which would count it against the sender; a peer on 70242 can still fetch the transaction as an ordinary one. |
| Block 187 200 | Masternodes open mixing sessions for the larger amounts. |
| Block 187 776 | Wallets mix coins of the larger amounts. A session that was accepted keeps its amount to its end. |

Both heights count the way the block rules count, by the height of the next block: a masternode
accepts a session for the larger amounts once its tip is block 187 199, and a wallet starts mixing
them once its tip is block 187 775, so the first such mix can be in block 187 776 itself (on the
devnet the first one was in its starting block). Lock a coin before then if it is to stay out:
in the desktop wallet, or with `lockunspent` and `persistent=true`, so that the lock outlasts a
restart.

The desktop wallet's CoinJoin help shows the block at which mixing the larger amounts starts.

#### Making the coins

**The wallet mixes coins of the larger amounts, but it does not make them.** You make them with
one normal payment to yourself, from ordinary funds:

1. Create a new receiving address for each coin you want, and one more.
2. In one payment (the Send page with several recipients, or `sendmany`), pay exactly 100.001,
   1000.01 or 10 000.1 DFCN to each coin's address and 0.01 DFCN to the last one, with "Subtract
   fee from amount" switched off for every recipient (`sendmany` with an empty
   `subtractfeefrom`), so that every amount arrives exact.

The 0.01 DFCN is ordinary money on one address, from which the wallet makes the mixing collaterals
for these amounts (each about 0.0004 DFCN with its fee).

**Use the recipe only in a wallet whose receiving and change addresses are its own spendable
P2PKH addresses**, as they are by default (in a descriptor wallet, the active receiving and
change descriptors are `pkh()`). A wallet that was given other active descriptors may not
recognise the coins it pays to itself, or a masternode may refuse the change of its collateral.

#### What the wallet does with them

- From block 187 776, while mixing is switched on, the wallet mixes **every** coin of a larger
  amount that it can spend with its own key on a P2PKH address, for at least the configured
  number of rounds (a coin can get a few more, at random, before it counts as fully mixed) and
  whatever the target balance is. That includes a coin someone else paid to you, and an output
  of exactly such an amount that another payment of yours happened to produce. **To keep a coin
  out, lock it before you start mixing** (enable the coin control features in Options, then use
  Inputs… on the Send page, or `lockunspent` with `persistent=true`; without it the lock ends with
  the wallet's next start).
- The larger amounts are mixed apart from the target. They never count toward the target balance
  or the figures derived from it; `getbalances` adds the fully mixed ones to `mine.coinjoin`.
  The desktop wallet shows them as well: the CoinJoin balance on the Overview and the balance on
  the CoinJoin send page include the fully mixed coins of all eight amounts, and that page's
  coin list (Inputs…) lists them with the other CoinJoin coins. The completion bar on the
  Overview follows the target, so it counts the standard amounts only.
- The wallet never breaks a coin of a larger amount to make standard amounts or collaterals.
- Mixing transactions are free, as for the standard amounts, and now and then a round costs the
  usual collateral of about 0.0001 DFCN.
- A payment from the mixed balance uses fully mixed coins of the larger amounts as it uses the
  standard ones. Such a payment has no change: what the coins hold beyond the amount sent goes to
  the fee, and the fee can be at most 0.1 DFCN by default (`-maxtxfee`). With coins of the larger
  amounts, switch off "Subtract fee from amount" and send a little less than the coins add up to,
  or keep coins of the standard amounts to make up the rest.
- A session needs other wallets that mix the same amount at the same time, so a larger amount can
  wait longer for its rounds.

Two changes apply to all eight amounts: the wallet offers a coin for mixing only when a masternode
can take it as an input at that moment (confirmed or InstantSend-locked, and not already spent in
the mempool), and a session keeps the budget it chose its coins with until the coins are handed
in.

#### Known limits

- **A normal payment does not spare coins of the larger amounts.** It can spend them like any
  other coin, mixed or not. Lock the ones you want to keep before you start mixing, or choose the
  coins of the payment yourself.
- **While a session for a larger amount is being set up, its coin is still free in the wallet.**
  If a payment spends that coin, or you lock it, before the session has ended, the session lacks
  its input and the masternode may charge its collateral. While mixing is running, choose payment
  coins that are not of a CoinJoin amount, and neither lock nor spend a coin that is waiting to
  be mixed.
- **Keep ordinary funds for the collaterals.** When the wallet has no free collateral and no
  ordinary funds to make one from, on an address that holds no coin of a standard amount, mixing
  the larger amounts waits; it does not break a mixed coin for it. Before block 187 776 the
  wallet's mixing of the standard amounts may use up the recipe's 0.01 DFCN, so check that
  ordinary funds are left when mixing the larger amounts starts.
- **A wallet whose only ordinary money is a coin of a larger amount** gets the collateral for
  mixing the standard amounts as v23.0.0 gets it in a wallet without ordinary funds: by breaking
  a coin of a standard amount. When several of the wallet's own sessions overlap (up to
  `-coinjoinsessions`, four by default), that coin can be one a pending session counted on, and
  that session can lose its collateral.
- A coin of a larger amount on an address the wallet cannot mix from (P2SH, or an output it only
  watches) is an ordinary coin to mixing. Staking and combining still leave it out, because they
  go by the amount alone.
- `listunspent` shows `coinjoin_rounds` 0 for a coin of a larger amount that was never mixed.
  The round count is read from the shape of the coin's history, so a transaction signed outside
  the mixing client with the wallet's own keys that looks like a mix in every checked detail
  counts as one.
- With CoinJoin enabled, `coinjoinsalt set` asks for `overwrite` when the wallet holds a coin of a
  larger amount, mixed or not.
- v23.0.0 does not know the larger amounts: a wallet taken back to it treats these coins as
  ordinary coins, and can stake, combine or spend them.
- The wallet does not create coins of the larger amounts on its own. That is left for a later
  release.

Pull requests: the network rules (#499), the wallet's choice of coins and the session's budget
(#501, #503), recognising, selecting, counting and mixing the larger amounts (#505, #507, #508,
#510), staking and combining (#512, #517, #519, #520), the speed of balance and coin-list
queries (#531), the desktop wallet's balances and coin list (#532), the fee of a mixed-only
payment with the fee subtracted (#535, described above under "CoinJoin payments with the fee
subtracted from the amount"), and the help text (#530).

### Other changes since v23.0.0

These have no entry of their own above. The number is the pull request in the project repository.

**Node stability**

- Valid InstantSend locks are no longer rejected while quorums change (#297), and InstantSend
  locks are handled more strictly (#377).
- Four cases where bad network data could stop a node are fixed (#311), together with three crash
  fixes taken from Dash Core v23.1.8 (#310).
- Pending locks, message intake from peers and signature-share inventories are bounded (#309,
  #312).
- Governance replies are tied to the peer that was asked, and new blocks are fetched in parallel
  (#313).
- An invalid private key is refused instead of stopping the node (#372).
- A restart of the masternode sync is no longer lost (#369).
- A DKG session stays alive while a peer's request reads it (#452).

**Starting, stopping and storage**

- The node stops in order when its database reports an error (#379), and storage failures keep
  the state they found (#328, #330, #334).
- Starting is safer after a crash or a failed start (#436), and a partly written coin database is
  not marked as complete (#438).
- On shutdown the block import thread ends before the scheduler stops (#344) and the ChainLocks
  thread is joined (#345); a shutdown request can stop the history check at startup (#360).
- The settings file is kept when saving it fails (#346).
- BLS signing no longer loses protected memory with every signature (#347).
- The node refuses to start with unused Dash rules switched on (#370).

**Wallet and staking**

- Staking outputs are consolidated automatically, and combined stakes are explained in the
  transaction details (#300; see "If you stake").
- Staking and `getstakinginfo` lock the wallet more carefully and no longer rescan unchanged
  coinstake history (#276, #279, #282, #295, #343).
- A crash when a wallet is closed while it is being opened is fixed (#355).
- An old-format wallet file stays as it was when its rewrite cannot read it, instead of being
  replaced by an empty copy (#480).

**Masternodes and the Sentinel layer**

- Sentinel: successful report verification is cached (#299), announcements are retained (#303),
  exact copies of held reports are not decoded (#304), Sentinel work no longer delays quorum key
  setup (#390), fewer messages are sent back to peers that already sent them (#393), reports
  follow the epoch's own masternode list (#408), and old messages are refused earlier (#426).
- Sentinel report signatures are checked on a thread of their own, so payments and other messages
  wait much less behind the reports (#542), and a relayed Sentinel message is prepared once for all
  its recipients (#540).
- A missing masternode list diff is no longer taken for the start of the list (#339).
- The `masternode payments` call is safe at the edges of the chain and on unconnected blocks
  (#440, #442).

**Command line, help and documentation**

- The manuals, the guides and the help of the commands describe DeFCoN rather than Dash, with
  this network's ports in the examples (#365, #391, #392, #394, #397, #541).
- Two command-line calls that rejected valid arguments are fixed (#399).
- Clearer error messages and small fixes (#439).
- The Sentinel processing design note that the code comments cite is in the repository (#475).

**Desktop wallet**

- Abyss, layout and looks: a new layout with icons, a network bar and quick buttons (#338); empty
  and loading states (#340); buttons kept whole in their rows (#352); one synchronization
  indicator and a signing icon for Multisig (#353); the same heading on every page, with one main
  button (#359); the staking card on the Overview (#378), its columns in line (#382) and a
  balance card that is not squeezed while the wallet is locked (#389); the address first on the
  Receive page (#395) and coin control first on the Send page (#398); rarely used pages under
  "More" in the sidebar (#413); paired menu entries and a slimmer Wallet menu (#422, #450);
  amounts without trailing zeros (#431); quick buttons that show only their icons (#432);
  leftover Dark colours (#441); the wave backdrop (#444, #448); a much smaller window (#449);
  keyboard focus on buttons (#451); status texts that say what the wallet is waiting for (#467).
- Light, Dark and Traditional: keyboard focus on buttons and small style fixes (#455); Light's
  buttons, tabs, table headers and top bar are easier to read (#460, #462).
- Transactions, in every theme: brackets around amounts that do not count yet (#469), the filters
  in one line without "Mined" (#470), masternode rewards and payments to yourself among the
  recent transactions (#471).
- Console: more of the private keys and passwords typed into it are hidden (#396); the searchable
  Commands tab (#403) shows what each command may do (#410).
- The masternode list does less work on its rows and waits while it is hidden (#277, #280, #283,
  #287).
- A crash on Cancel in Options is fixed (#478).
- A transaction type filter saved by an earlier version that the list no longer has is treated
  as All, instead of leaving the list empty (#476).
- The send confirmation escapes the text it shows (#477).
- A PSBT or multisig setup file that could not be saved is reported (#479).
- The Send page's PSBT messages can be translated (#518).
- Abyss: the Overview and Send pages stack into one column in a narrow window and fit the
  smallest window (#500, #509, #511, #516, #523); text is drawn in the regular weight until
  another is chosen (#490); the wave backdrop shows through the page cards (#504); the button of
  the open menu is highlighted and "Use available balance" sits beside the amount (#502); a
  recipient that a failed send check marks is brought into view (#527).
- Translations: Italian, Polish, Turkish, Traditional Chinese and Vietnamese are back (#492,
  #506), Ukrainian, Indonesian and Hungarian are new (#495, #498), the other languages were
  updated and corrected from review (#461, #464, #468, #484, #493, #496, #497, #524), and the
  wallet texts added since are translated into all sixteen languages (#534).

**Building and packaging**

- The source builds with current GCC and Clang (#317, #356).
- The macOS application bundle is packaged under one name, `Defcon-Qt.app`, and registers the
  `defcon:` URI scheme (#463); it has its own bundle identifier (#482).

---

## Upgrading, and going back

**Upgrading is a binary swap.** Stop the node, replace the programs, start it. v23.1.0 opens a
v23.0.0 data directory as it is: nothing is converted, and no `-reindex` is needed, as long as
the node is upgraded before block 187 200 reaches it (for a node upgraded later, see "If your
node is stuck after the upgrade").

**Until block 187 200 you can go back the same way.** v23.0.0 opens a data directory that v23.1.0
has run on, without `-reindex`, and goes on connecting blocks from where v23.1.0 left it. This
was measured on the node's databases. The wallet was tried on its own, with a Linux archive of
the release candidate (commit `5f6c4152`) and the published v23.0.0 archive: an encrypted legacy wallet made by
v23.0.0 kept its balance under v23.1.0, received a payment while locked and kept it across a
restart; after a payment out, a v23.0.0 backup of it restored under v23.1.0 showed that balance
after its rescan, and v23.0.0 opened the wallet again with the same balance. Take the backup before you
upgrade regardless.

**From block 187 200 there is no way back.** v23.0.0 does not accept the network's chain from that
block on, with or without a reindex.

**If your node will be off across the activation, that is fine.** Upgrade the binary before you
start it again and it syncs forward.

**Do not leave a node on v23.0.0 running through 187 200.** It refuses the network's block 187 200. If
other nodes that have not upgraded are reachable and any of them produces blocks, it follows
them onto a chain of their own: **a v23.0.0 node whose block count is still climbing after 187 200
is not on the network's chain.** Bringing such a node back is described under "If your node is
stuck after the upgrade".

### Taking the backup

Stop the node and wait for it to exit fully, then, while it is stopped, copy the whole data
directory and everything the node uses from outside it: wallets kept elsewhere (`-walletdir`, a
wallet given by its full path), configuration kept elsewhere (`-conf`, for example
`/etc/defcon/defcon.conf` with the project's systemd service, files loaded with `includeconf`, a
`-settings` file) and, on a masternode, its BLS operator key wherever it is set. At minimum, copy
every wallet you use (the `wallets` directory, those kept elsewhere, and a `wallet.dat` that an
older layout keeps in the data directory itself), your configuration and the operator key. **A copy taken from a
running node may be unusable.**

---

## What you will see, and what it means

| What you see | What it is |
|---|---|
| From 187 200, the masternode payment of a block is 5 000 DFCN | The activation. |
| After the upgrade, `getstakinginfo` shows a network weight and an expected time about a third lower | A corrected estimate, not a change in the rules. See "Staking figures and messages". |
| Stakes listed as **Staked (combined)**, and fewer, larger outputs in a staking wallet | Combining while staking. `-stakecombinescope=key` narrows it, `-stakecombine=0` turns it off. |
| A warning that your peers offer a chain your node does not move to | A peer offers headers that leave your chain more than 100 blocks below your tip. See "Headers on a deep branch". |
| From 187 200, `quorum list` no longer shows `llmq_400_60` and `llmq_400_85` | The two retired quorum types. |
| `dslstatus` shows `enforcementheight: 2147483647` | Correct. The enforcing half of the Sentinel layer has no height in this release. |
| A coin of exactly 100.001, 1000.01 or 10 000.1 DFCN earns no staking reward and is not combined | It is a CoinJoin amount. See "Staking and CoinJoin coins". |
| Before the tip reaches block 187 775, coins of the larger CoinJoin amounts are not mixed although mixing is on | Mixing them starts once the next block is 187 776. See "CoinJoin: three larger amounts". |
| `getnetworkinfo` shows protocol version 70243 | The version of this release. Peers on 70242 stay connected. |
| At its first start on v23.1.0 the node stops and asks for its blocks to be validated again | It ran an earlier version when block 187 200 arrived: it accepted blocks of the old rules from that height, or stored its refusal of the network's block 187 200 (its tip can still read 187 199). Start it once with `-reindex`. See "If your node is stuck after the upgrade". |

## If your node is stuck after the upgrade

This concerns a node that was still on v23.0.0 when block 187 200 reached it.

1. **Start it on v23.1.0 and read the log.** If it stored blocks from that height on under
   v23.0.0, or stored its refusal of the network's block there, it stops at once with "Blocks at
   or above the v23.1 activation height were accepted by an earlier version and have to be
   validated again" or "Blocks refused at or above the v23.1 activation height have to be
   validated again", and the log names the block. Start it once with `-reindex` (the desktop
   wallet offers to rebuild the block database; answer yes). See "A node upgraded after the v23.1
   height" under Detailed changes.
2. If it starts but does not move, `getchaintips` lists the tips the node knows and which of
   them it holds `invalid`; `reconsiderblock <hash>` releases one by hand.
3. Compare it with a trusted, upgraded node: take the smaller of the two `getblockcount` values
   and ask both nodes for `getblockhash <that height>`. If the two hashes differ and the node does
   not move on its own (it is more than 100 blocks down a branch of its own), it needs a trusted,
   upgraded peer that is not held to the 100-block limit: see "Headers on a deep branch".
4. If that does not settle it, `-reindex` rebuilds from your local block files (a pruned node
   downloads the chain again).

The first step was rehearsed on the devnet: a v23.0.0 node that had refused the switch-over block,
and nodes that had gone past it on an earlier test build, each stopped with the message above and
was back on the network's chain after one `-reindex`.

## Where to get it, and how to verify it

The binaries are published as a release of the project repository:

**https://github.com/defcon-project/defcon/releases/tag/v23.1.0**

Three archives, under the same names as the previous release:

| File | Contents |
|---|---|
| `defcon-linux.tgz` | Linux x86-64, built for glibc 2.31 (Ubuntu 20.04) and newer |
| `defcon-windows.zip` | Windows x86-64 |
| `defcon-apple.tgz` | macOS 11 or newer, Intel x86-64 |

The macOS application bundle `Defcon-Qt.app` is not published as a file of its own in this
release; the macOS programs are in `defcon-apple.tgz`, as for v23.0.0.

Each archive holds the five programs and the license (`COPYING`). Beside the archives:
`SHA256SUMS` (one line per archive), `SHA256SUMS.binaries` (every binary inside the archives) and
`BUILDINFO.txt` (the source commit, tree, tag and build targets). The separate `SHA256SUMS_apple`
of earlier releases is gone: the macOS archive is in `SHA256SUMS` with the others. **The same
archive hashes are printed at the end of the copy of these notes attached to the release**,
so the checksum file and the release text can be checked against each other.

```
# Linux
grep ' defcon-linux.tgz$' SHA256SUMS | sha256sum -c
# macOS
grep ' defcon-apple.tgz$' SHA256SUMS | shasum -a 256 -c
# Windows, PowerShell: prints True when the file matches
(Get-FileHash defcon-windows.zip -Algorithm SHA256).Hash -eq '<the hash in the defcon-windows.zip line of SHA256SUMS>'
```

**There is no detached signature**, as there was none for v23.0.0. The checksums show that a
download arrived intact. They do not show where it came from. Take them from the release page
itself, not from a copy someone sent you.

**The macOS binaries are unsigned and not notarized, and they are Intel only.** macOS marks
anything downloaded through a browser and will refuse to open an unsigned binary; clearing that
mark (`xattr -d com.apple.quarantine defcond`) or approving it in System Settings is required.
There is no Apple Silicon build in this release.

### Checking what you are running

The release reports **23.1.0** and speaks protocol **70243** (`defcond -version`, and
`getnetworkinfo` for the protocol version).

**The version string is not enough.** Builds made from the public development branch between
2026-11-15 and this release also report 23.1.0, and they carry no activation height: such a build does not follow
the network past 187 200. Identify the release by the published binary hashes and by the commit hash
of the release build.

**Ask the node for the height.** `defcon-cli getblockchaininfo` lists it under `softforks` as
`v231`, and on this release its `height` reads **187 200**. A build that knows the entry and carries
no height does not list `v231` at all, although its `help getblockchaininfo` describes it;
v23.0.0 never lists it. `dslstatus` is not the check: it reports the Sentinel heights, which are
the same in v23.0.0.

---

## What has been measured, and what has not

This is the state when the release was made. The release builds on commit `5946dd51` of the
development branch; the release commits add the activation height, the mainnet data that goes
with it, the fixed seeds, the manual pages and these notes.

**Measured:**

- The project's hosted checks are required before a code change is merged: the unit tests and
  the functional tests of the hosted gate, and since 2026-11-06 a run of the fuzz targets (all but
  `rpc`). They passed on the release code (pull request #543).
- The difference to v23.0.0 was reviewed independently three times between 2026-11-17 and
  2026-11-20, the CoinJoin additions as a whole on 2026-11-22, and the release candidate twice on
  2026-11-23. The fixes that followed are part of this release, among them the fee of a mixed-only
  payment with the fee subtracted (#535), a node upgraded late (#537, #539) and commitments of
  retired quorum types (#538).
- From 2026-11-22 to 2026-11-24, after each set of fixes and last on commit `5f6c4152`, v23.0.0
  and the development branch each rebuilt the same copy of mainnet (165 577 blocks, taken
  2026-11-06) from nothing with `-reindex`, and reached the same tip, chain work,
  UTXO set hash, masternode and quorum Merkle roots, quorum list and masternode set: the new
  version reads the chain's history as v23.0.0 does.
- On the same copy of mainnet, one data directory went through an upgrade and back. v23.0.0
  built it from the block files; the new version opened it as it was, to the same state, and a
  level-4 verification of the last 1 000 blocks passed; v23.0.0 then opened it again without
  `-reindex`, to the same state. In a second run each version also connected the last 1 000
  blocks itself on top of the directory the other had written, and again reached the same tip,
  chain work, UTXO set hash, masternode and quorum Merkle roots. No wallet was loaded.
- The release packaging, run with the recipe of the release on 2026-11-24 (commit `5f6c4152`,
  the candidate before the two Sentinel changes): the archives hold what is listed above, the
  Linux binaries need nothing newer than glibc 2.31, the Windows binaries need no runtime DLL,
  the macOS binaries need macOS 11, and the Linux archive starts on Debian 13.
- A build of the release code (commit `5946dd51` with the activation height and the mainnet data
  of this release), started offline on a copy of mainnet taken on 2026-11-28, rebuilt it with
  `-reindex` past the new checkpoint at block 177 408 to the copy's tip and left initial block
  download.
- The macOS application bundle, cross-built on Linux and built natively, starts on an Intel Mac
  running macOS 15, answers over RPC and stops cleanly.
- Functional tests of the hosted gate mix the larger CoinJoin amounts on a local test network
  with a masternode and two wallets: a mix of a larger amount once the block at which wallets start is reached, and none a
  block earlier; a mix of a standard amount beside coins of a larger amount before that block,
  which leaves those coins untouched; wallets that hold different standard amounts mixing a
  larger amount they share; a session that still completes when a reorganisation drops the chain
  below the starting block; a reopened wallet that keeps its rounds and its mixed balance; and
  nodes on the older protocol, which are not sent the announcement of a mix of a larger amount
  (they can still fetch the mixed transaction as an ordinary one).
- In a regression test wallet holding mixed coins of a larger amount, the balance and coin-list
  queries answered in 2 to 58 milliseconds (the medians of seven runs).
- The activation was rehearsed on the devnet (about 140 nodes, 122 masternodes) at block 53 568,
  scheduled with `-v231activationheight`. Blocks 53 415 to 53 567 paid 10 000 DFCN to their
  masternode; blocks 53 568, 53 569 and 53 853 to 53 996 paid 5 000 to it and 500 to the staker,
  each locked by a ChainLock; a test masternode with a 50 % operator share was paid in two
  outputs; from block 53 540 to 53 821 only `llmq_defcon` commitments were mined, and
  `quorum list` showed no other type. Nodes without the height (the released v23.0.0, an earlier
  build, and a candidate started without it) refused the network's block 53 568. The devnet then
  moved to the final candidate (commit `5f6c4152`) while it kept running, one control node left
  on the previous build on purpose: every quorum formed with all 60 members, no masternode was
  penalised, and after the move 20 payments were locked in a median of 2.1 seconds. A node
  synchronised from nothing on that build went past the height. From block 54 144 two wallets
  mixed all three larger amounts through five different masternodes, each mix locked and
  confirmed.

**Not measured, and stated plainly:**

- **No v23.0.0 node has been watched meeting block 187 200 on the live network.** What happens there
  is read from the code and rehearsed on the devnet.
- **There is no Apple Silicon build**, and the macOS binaries are neither signed nor notarized.
  On an Apple Silicon machine they would need Rosetta, which was not tested.
- What combining while staking does to a wallet's output count and returns over weeks on mainnet
  has not been measured.
- **No coin of a larger CoinJoin amount has been mixed on the live network**: masternodes open
  these sessions only from 187 200. How long a larger amount waits for other wallets that mix the
  same amount is not known.

---

## Checksums

The hashes of the three archives are in `SHA256SUMS` on the release page and at the end of the
copy of these notes attached to the release; the commit they were built from is in `BUILDINFO.txt`.
