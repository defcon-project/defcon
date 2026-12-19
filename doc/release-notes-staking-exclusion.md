Wallet changes
--------------

- `setstakingexclusion "address" true|false` keeps a pay-to-pubkey-hash address of the wallet out of staking, and
  `liststakingexclusions` lists such addresses. The outputs of an excluded address, pay-to-pubkey-hash
  and pay-to-pubkey alike, are never a stake's kernel and are never combined, by a stake or by
  `combineoutputs`; they stay spendable, so a coin kept there to pay a masternode transaction's fee
  stays where it is. The setting applies from the next selection after the call returns: a stake
  already built by then is not undone. It is stored in the wallet, holds across restarts and needs no
  unlock; a wallet with private keys disabled is refused, and so is an address of another kind (a
  script hash or a BLS address), which never stakes. `getstakinginfo` reports, as
  `excluded.staking_exclusion`, the value of the excluded addresses' outputs that the wallet can spend
  now (an output locked with `lockunspent` is not counted, and immature value stays under `immature`);
  it is not part of the warning about value the staking rules will not release. An older version does
  not apply the setting, and loses it if that version deletes the address from the address book.
