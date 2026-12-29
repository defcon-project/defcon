# Commands for explorers, exchanges and monitors

This page is for programs that read the chain through the [JSON-RPC interface](JSON-RPC-interface.md). It covers the calls that
DeFCoN Core has beside those of Dash Core, and those that answer more here. `help <command>` describes the parameters and the answer;
this page adds the units, what a call needs, and what its figures do and do not say. The examples with figures are answers on the main
chain at block 195127, some of them shortened. Those with `<address>` show only the form.

## Units

One DFCN is 100,000,000 satoshis. Some help texts say duff, which is the same.

| Calls | Amounts |
| --- | --- |
| `getsupplyinfo`, `getblockreward`, `getblockstats`, `masternode payments`, `getaddressbalance`, `getaddressdeltas`, `getaddressutxos`, `getaddressmempool` | whole satoshis |
| `getblock`, `getrawtransaction`, `getblockchaininfo`, `gettxoutsetinfo` | DFCN with eight decimals; outputs have `valueSat`, in satoshis, beside `value`, and the `fee` inside `assetUnlockTx` is in satoshis |
| `getnetworkstakeinfo` and `getstakinginfo`: `netstakeweight`, `weight` | satoshis of stake |

**Read them with exact numbers.** The supply is about 1.3 × 10^18 satoshis. This fits in a signed 64-bit integer, but JavaScript and
many JSON libraries turn every number into a double, which has every whole number only up to 9,007,199,254,740,992. The supply, the
collateral of all masternodes and the stake weight are above that, where the last digits can change. Use a parser that keeps large
integers and decimals as they are written.

## What a call needs

| Calls | Need |
| --- | --- |
| `getaddressbalance` and the other calls for addresses | the address index: see [Addresses](#addresses) |
| `getsupplyinfo` | nothing; with `-coinstatsindex` it does not have to read all outputs |
| `getblockreward`, `getblockstats`, the `prevout` of `getblock` | nothing; the first two fail for the first block of the chain |
| `masternode payments` | for a block with ordinary transactions `-txindex`, which is on unless it was switched off |
| `getrawtransaction` | for a transaction in a block `-txindex`, or the hash of that block; the one of the first block cannot be had |
| `getnetworkstakeinfo`, `masternode queue` | nothing |

## The supply

`getsupplyinfo`

```json
{
  "height": 195127,
  "bestblock": "a5a9552b01910dbb4d8b6d33c739667f615dc26f40099a3c0f1c1eec34be0cfb",
  "total_supply": 1299626399899695623,
  "masternode_collateral": {
    "count": 218,
    "amount": 21800000000000000,
    "types": [
      { "type": "Regular", "collateral": 100000000000000, "count": 218, "amount": 21800000000000000 },
      { "type": "Compute", "collateral": 400000000000000, "count": 0, "amount": 0 }
    ]
  }
}
```

- `total_supply` is the sum of all outputs that are not spent, here 12,996,263,998.99695623 DFCN. The collaterals are part of it.
- It is the same number as `moneysupply` of that block in `getblock`, unless somebody has sent coins to an output whose script begins
  with `OP_RETURN` or is longer than 10,000 bytes. The node does not keep these among the unspent outputs, and `moneysupply` counts
  them.
- Neither knows about coins that nobody can spend for another reason, as when the keys are lost. What a site leaves out of a
  circulating supply is its own choice.
- Without `-coinstatsindex` the call reads every unspent output. With it, the numbers come from the index, and the answer has
  `unspendable` as well. The index can be switched on later, too, and is built in the background. Until it is ready the call fails with
  code -32603 and names the height that the index has reached.
- With the index `gettxoutsetinfo none` has a `total_unspendable_amount`, too. It takes the subsidy for all that a block can create, which
  is not so in a proof-of-stake block (see below): use `unspendable` of `getsupplyinfo`.

## Who got the reward of a block

`getblockreward 195127`

```json
{
  "height": 195127,
  "flags": "proof-of-stake",
  "subsidy": 50000000000,
  "fees": 0,
  "staker": {
    "address": "DEVEMuVUau28HP7HBryyzX1xD2r9kUPurn",
    "stake": 43421875966414,
    "inputs": [ ... ],
    "outputs": [ ... ],
    "reward": 50000000000
  },
  "masternode": {
    "proTxHash": "ea2fc5a1f6e8a5048d5b57a05396b56ac9505814af100a238d49efd9f8102e89",
    "amount": 500000000000,
    "payees": [ ... ]
  }
}
```

- **`subsidy` is not all that a block creates.** In a proof-of-stake block it is the staker's part, here 500 DFCN, and the payment of
  the masternode, here 5000 DFCN, comes on top. `getblock` has both together as `mint`: 5500.00000000.
- **The fees of a proof-of-stake block go to nobody.** On the main chain this is a rule since block 144888. Before that the wallet did not
  take them either, but a changed program could have. The fees of ordinary transactions are not in `mint`, and leave the supply:
  `moneysupply` grows by `mint` less `fees`. This block has none.
- `staker.reward` is what the staker really got: what the outputs of its transaction pay beyond the coins that it staked.
- `masternode` is the payment that is expected by the rules, worked out again from the masternode list of the block before. A block
  before those rules were enforced can have paid something else. On the main chain it is missing where no masternode was to be paid. The
  payments of a superblock are not listed.
- A proof-of-work block has `miner` instead of `staker`. The first block of the chain pays no reward, and the call fails with code -8.

## Staking in the whole network

`getnetworkstakeinfo`

```json
{
  "height": 195127,
  "blockhash": "a5a9552b01910dbb4d8b6d33c739667f615dc26f40099a3c0f1c1eec34be0cfb",
  "difficulty": 472809658.3209897,
  "netstakeweight": 70091143097121568,
  "targetspacing": 150,
  "blocks": 576,
  "avgblocktime": 152.1979166666667
}
```

- `netstakeweight` is an estimate of the coins that stake, here about 701 million DFCN. It comes from the difficulty and the times of
  up to 72 of the last intervals between proof-of-stake blocks, so chance alone often moves it by a tenth or more. Show an average of
  some hours. It is 0 where there is no such interval yet.
- `avgblocktime` is over the last day of blocks, or over as many as the call is asked for: `getnetworkstakeinfo 1440`. That number does
  not change `netstakeweight`. It is missing while the chain has its first block only.
- The call needs no wallet. Every node gives the same figures for the same block.

## Which masternodes are paid next

`masternode queue`

```json
{
  "height": 195127,
  "queue": [
    {
      "position": 1,
      "proTxHash": "799ccd9c2b51f196e03980105eb4457ee3abd8b57391492e6fb7d3c4865d3fbf",
      "type": "Regular",
      "payee": "DHD9hkKGQsocV62YL1jUvvsgXViFVNeUkv",
      "lastPaidHeight": 194946,
      "expectedHeight": 195128
    },
    ...
  ]
}
```

This is what follows if nothing changes. A masternode that is registered, updated, banned or revived can change the order. One that is
banned, or whose rewards are suspended, is not in it: here the queue had 182 of the 218 masternodes. A masternode that is paid more than
once in a row has as many entries.

## Addresses

These calls need the address index: start the node with `-addressindex=1` and, the first time, with `-reindex`. Without it they fail
with code -32600. The index knows the two ordinary kinds of address, of a public key and of a script. An output that pays to an
ordinary public key itself, as those of a stake often do, counts for the address of that key. An output that pays to a BLS key is not
in the index: for the address of one these calls fail with code -5.

- `getaddressbalance` gives the balance, what of it is immature, all that was received and sent, the number of transactions, and the
  first and the last block with one. `received` and `sent` include change that went back to the same address. With `height` all figures
  are those of the chain up to that block: `getaddressbalance '{"addresses": ["<address>"], "height": 190000}'`.
- Give each address once: one that is there twice counts twice in the sums.
- `balance_spendable` is the balance without what is immature. The collateral of a masternode is in it, though it cannot be spent for
  8064 blocks, about two weeks, after the registration.
- `getaddressdeltas` and `getaddresstxids` can be asked for a range of heights. It counts only if both `start` and `end` are there, as
  numbers. With 0 for both they answer for the whole chain. With an `end` of 0 alone `getaddressdeltas` fails with code -5, and
  `getaddresstxids` takes no notice of either.
- `getaddressdeltas`, `getaddresstxids` and `getaddressutxos` can answer in pages. A page takes one address and a `limit`, and
  `"reverse": true` for the newest first. Its answer is an object:

```
$ defcon-cli getaddressdeltas '{"addresses": ["<address>"], "limit": 100, "reverse": true}'
{ "deltas": [ ... ], "next": { "height": <height>, "blockindex": <n>, "txid": "<txid>", "index": <n>, "spending": <true or false> } }

$ defcon-cli getaddressdeltas '{"addresses": ["<address>"], "limit": 100, "reverse": true, "after": <next> }'
```

  Hand `next` back as `after`, as it is. The last page has none. `next` is a place in the index and not a saved list: a new block shows
  up at the end that is still to come, or not at all with `reverse`.
- `getaddressutxos` reads all unspent outputs of the address for every page. For an address with very many of them, take large pages. A
  block that comes between two pages can spend an output of an earlier one, and its change can come on a later one. Where the sum has
  to be right, compare `getbestblockhash` from before the first page and after the last one, and begin again if it has changed.

## A block with the outputs that its inputs spend

`getblock <hash> 3` is `getblock <hash> 2` with `prevout` in every input:

```json
"prevout": {
  "generated": false,
  "coinstake": true,
  "height": 194239,
  "value": 434218.75966414,
  "valueSat": 43421875966414,
  "scriptPubKey": { ... }
}
```

It comes from the block's undo data, so no transaction index is needed. The input of a coinbase has none, and neither has any input of
a block without undo data.
