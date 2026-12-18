Wallet changes
--------------

- A winning stake now combines only the winning key's small outputs: `-stakecombinescope` defaults
  to `key`, no longer to `wallet`. With `wallet`, a stake could take a coin kept at another address
  of the wallet, such as one set aside to pay a masternode registration's or update's fee, and
  `protx` then found no funds there. A wallet with many addresses now consolidates more slowly; in
  return its addresses are no longer linked on chain by staking. `-stakecombinescope=wallet` restores
  the previous behaviour.
