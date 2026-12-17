### Release signals

A release signal tells the nodes about a release of DeFCoN Core: that it is recommended or mandatory, that a version is
withdrawn, or that the signals before it no longer count. It is a signed message in an output of an ordinary
transaction. A node only shows a warning because of one; it does not download or install anything.

`release_signal.py` makes a signal and sends it through a running node (Python 3.8, no other module). The wallet pays
the transaction's fee. It also signs the signal, unless `--signature` gives a signature that was made elsewhere with
`signmessage`; the text to sign is printed first. It refuses an address that is not a release address of the node's
chain, and checks the chain once more just before it sends.

    ./release_signal.py recommended 23.3.0 --until 259200 --seq 12 --address <release address>
    ./release_signal.py mandatory 23.3.0 --height 250000 --until 259200 --seq 13 --address <release address>
    ./release_signal.py withdrawn 23.2.1 --until 259200 --seq 14 --address <release address>
    ./release_signal.py cancel --seq 15 --address <release address>

This shows what would be sent; `--send` sends it. `--cli "defcon-cli -rpcwallet=<name>"` chooses the client and the
wallet.

- The sequence number grows with every signal. `getnetworkinfo` gives the largest one in the last 20160 blocks
  (`last_sequence`), and the tool refuses a number that is not larger. Older signals are not in it, so it can be smaller
  than a number used before, even 0: keep your own record of the largest number used, and go on above it. A signal with
  a smaller number than an old cancellation would be voided if anyone put that cancellation into the chain again.
- A signal holds until the block given with `--until`, fewer than 20160 blocks (about five weeks) after its own. To go
  on longer, send a new one.
- The nodes follow the newest signal of each kind, and all the withdrawn versions.
- A cancellation voids every signal with a smaller number, including the withdrawals. It is only for signals that are in
  the chain: do not sign a signal and leave it unsent.

What a node has found is in the `release` field of `getnetworkinfo`. The format and the rules are in
`src/node/release_signals.h`. The nodes accept the addresses in `vReleaseAddresses` of `src/chainparams.cpp`; while that
list is empty for a network, its nodes do not look for signals.
