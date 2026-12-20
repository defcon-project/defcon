#!/usr/bin/env python3
# Copyright (c) 2025 The Dash Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""Test the statistics a node sends to a statsd host.

- A stats period that passes before the node has a chain tip: on a fresh data directory the first block is
  connected only after the -loadblock files are read, and the one here is a FIFO that nothing writes to until
  the test opens it, so the node waits without a tip for longer than a period.
- The transactions.inputValue count of an accepted transaction is the value it spends, also when
  prioritisetransaction gave it a fee delta that it does not pay.
"""

import os
import queue
import socket
import threading
import time

from test_framework.blocktools import COINBASE_MATURITY
from test_framework.messages import COIN
from test_framework.test_framework import BitcoinTestFramework, SkipTest
from test_framework.util import (
    assert_equal,
    p2p_port,
)
from test_framework.wallet import MiniWallet

STATS_PERIOD = 5  # MIN_STATSD_PERIOD


class StatsServer:
    """Collects the statsd messages that arrive on a local UDP port."""

    def __init__(self, port):
        self.queue = queue.Queue()
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(('127.0.0.1', port))
        self.sock.settimeout(0.1)
        self.running = True
        self.thread = threading.Thread(target=self.run, daemon=True)
        self.thread.start()

    def run(self):
        while self.running:
            try:
                data, _ = self.sock.recvfrom(65535)
            except socket.timeout:
                continue
            for msg in data.decode('utf-8').split('\n'):
                if msg:
                    self.queue.put(msg)

    def stop(self):
        self.running = False
        self.thread.join(timeout=2)
        self.sock.close()

    def wait_for(self, prefix, timeout=60):
        """The first message from now on that starts with prefix."""
        deadline = time.time() + timeout
        while time.time() < deadline:
            try:
                msg = self.queue.get(timeout=1)
            except queue.Empty:
                continue
            if msg.startswith(prefix):
                return msg
        raise AssertionError(f"no message starting with {prefix} within {timeout} s")


class StatsTest(BitcoinTestFramework):
    def set_test_params(self):
        self.num_nodes = 1
        self.setup_clean_chain = True

    def skip_test_if_missing_module(self):
        if not hasattr(os, 'mkfifo'):
            raise SkipTest("needs os.mkfifo")

    def setup_network(self):
        # The node starts in run_test, with its -loadblock FIFO
        self.add_nodes(self.num_nodes)

    def run_test(self):
        node = self.nodes[0]
        server = StatsServer(p2p_port(self.num_nodes))
        fifo = os.path.join(self.options.tmpdir, 'blocks.fifo')
        os.mkfifo(fifo)

        self.log.info("A stats period passes while the node has no chain tip")
        node.start(extra_args=[
            '-statshost=127.0.0.1', f'-statsport={p2p_port(self.num_nodes)}', '-statsbatchsize=0',
            '-statsduration=0', f'-statsperiod={STATS_PERIOD}', f'-loadblock={fifo}',
        ])
        # The stats task is scheduled before the block import thread starts, and that thread waits in the
        # FIFO's open until the test opens the other end
        self.wait_until(lambda: os.path.exists(node.debug_log_path) and
                        'loadblk thread start' in node.debug_log_path.read_text(encoding='utf-8'))
        time.sleep(2 * STATS_PERIOD)
        assert node.process.poll() is None, "the node stopped while it had no chain tip"
        # Nothing comes from the FIFO: the import ends and the genesis block is connected
        os.close(os.open(fifo, os.O_WRONLY | os.O_NONBLOCK))
        node.wait_for_rpc_connection()
        assert_equal(node.getblockcount(), 0)
        server.wait_for('network.difficulty:', timeout=4 * STATS_PERIOD)

        self.log.info("The input value of a transaction with a fee delta is the value it spends")
        wallet = MiniWallet(node)
        self.generate(wallet, COINBASE_MATURITY + 1)
        utxo = wallet.get_utxo()
        tx = wallet.create_self_transfer(utxo_to_spend=utxo)
        node.prioritisetransaction(tx['txid'], 1000)
        wallet.sendrawtransaction(from_node=node, tx_hex=tx['hex'])
        assert_equal(server.wait_for('transactions.inputValue:'), f"transactions.inputValue:{int(utxo['value'] * COIN)}|c")

        server.stop()


if __name__ == '__main__':
    StatsTest().main()
