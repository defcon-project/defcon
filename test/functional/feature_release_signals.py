#!/usr/bin/env python3
# Copyright (c) 2026 The DeFCoN Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""Signed release signals in the chain: what a node reports and warns of.

The signals are made and sent with contrib/release-signal/release_signal.py. The checks of a signal, of the window and
of reorganizations are in src/test/release_signals_tests.cpp.
"""

import os
import shlex
import subprocess
import sys

from test_framework.test_framework import BitcoinTestFramework
from test_framework.util import assert_equal

# The release address of the regtest chain parameters, and its key.
ADDRESS = 'yeMpGzMj3rhtnz48XsfpB8itPHhHtgxLc3'
KEY = 'cU4zhap7nPJAWeMFu4j6jLrfPmqakDAzy8zn8Fhb3oEevdm4e5Lc'
EXPIRY_UNIT = 576
REMINDER = 576
NOTHING = {'complete': True, 'addresses': [ADDRESS], 'last_sequence': 0, 'withdrawn': []}
# Run as the command line client of the tool: passes each call on, and right after the tool's second getblockchaininfo
# (its last look before it sends) mines blocks and waits until the node has read them, so that the chain has moved on
# between that call and the next one, which asks for the signals.
MOVE_ON = """
import json
import subprocess
import sys
import time
blocks, address, calls, cli, call = sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4:7], sys.argv[7:]
result = subprocess.run(cli + call)
if call[0] == 'getblockchaininfo':
    with open(calls, 'a+', encoding='utf8') as f:
        f.write('.')
        f.seek(0)
        second = len(f.read()) == 2
    if second:
        subprocess.run(cli + ['generatetoaddress', blocks, address], stdout=subprocess.DEVNULL, check=True)
        info = lambda: json.loads(subprocess.run(cli + ['getnetworkinfo'], stdout=subprocess.PIPE, check=True).stdout)
        deadline = time.time() + 60
        while not info()['release']['complete']:
            if time.time() > deadline:
                sys.exit('the release status of the node was not complete within 60 seconds')
            time.sleep(0.1)
sys.exit(result.returncode)
"""


class ReleaseSignalsTest(BitcoinTestFramework):
    def set_test_params(self):
        self.num_nodes = 2

    def skip_test_if_missing_module(self):
        self.skip_if_no_wallet()
        self.skip_if_no_cli()

    def setup_network(self):
        self.alerts_file = os.path.join(self.options.tmpdir, 'alerts.txt')
        # with the staking subsystem, which no wallet stakes in (setstaking is off at startup): getstakinginfo lists the wallet
        self.alert_args = [f'-alertnotify=echo %s >> {shlex.quote(self.alerts_file)}', '-staking=1']
        self.extra_args = [self.alert_args, ['-releasesignals=0']]
        super().setup_network()

    def tool(self, *args, refused=None, address=ADDRESS, before_cli=(), cli=None):
        """Run the sending tool for the first node."""
        node = self.nodes[0]
        script = os.path.join(self.config['environment']['SRCDIR'], 'contrib', 'release-signal', 'release_signal.py')
        if cli is None:
            cli = ' '.join(shlex.quote(str(part)) for part in (*before_cli, self.options.bitcoincli, f'-datadir={node.datadir}', f'-rpcwallet={self.default_wallet_name}'))
        command = [sys.executable, script, *[str(arg) for arg in args], '--address', address, '--cli', cli]
        result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE, universal_newlines=True)
        if refused is not None:
            assert_equal(result.returncode, 1)
            assert refused in result.stderr, result.stderr
        else:
            assert_equal(result.stderr, '')
            assert_equal(result.returncode, 0)
        return result.stdout

    def signed(self, text):
        return ['--signature', self.nodes[0].signmessagewithprivkey(KEY, text)]

    def send(self, *args, text):
        """Send a signal, and mine the block with it."""
        output = self.tool(*args, *self.signed(text), '--send')
        assert_equal(output.splitlines()[0], f'signed text:  {text}')
        txid = output.splitlines()[-1].split()[-1]
        block = self.generate(self.nodes[0], 1)[0]
        assert txid in self.nodes[0].getblock(block)['tx']
        return block

    def release(self):
        """What the first node has found, once it has checked the blocks up to its tip (the tip it gives, taken out)."""
        self.nodes[0].syncwithvalidationinterfacequeue()
        self.wait_until(lambda: self.nodes[0].getnetworkinfo()['release']['complete'])
        self.nodes[0].syncwithvalidationinterfacequeue()
        release = self.nodes[0].getnetworkinfo()['release']
        assert_equal(release.pop('height'), self.nodes[0].getblockcount())
        return release

    def check_warning(self, *parts):
        """The warning of the first node holds all of the parts; without any, there is no warning. Every RPC that gives the
        warnings gives the same."""
        self.release()
        node = self.nodes[0]
        self.wait_until(lambda: len(node.liststakingwallets()) > 0, timeout=30)
        staking = node.getstakinginfo()
        assert staking
        warnings = {node.getnetworkinfo()['warnings'], node.getblockchaininfo()['warnings'], node.getmininginfo()['warnings']}
        warnings |= {wallet['errors'] for wallet in staking.values()}
        assert_equal(len(warnings), 1)
        warning = warnings.pop()
        assert_equal(bool(warning), bool(parts))
        for part in parts:
            assert part in warning, warning

    def check_alerts(self, count):
        """This many alerts were given (one line each); they are returned. An alert is the warning as it was when it was
        given: the warning goes on counting down between two alerts."""
        def alerts():
            if not os.path.exists(self.alerts_file):
                return []
            with open(self.alerts_file, encoding='utf8') as f:
                return f.read().splitlines()
        self.wait_until(lambda: len(alerts()) >= count, timeout=10)
        assert_equal(len(alerts()), count)
        return alerts()

    def run_test(self):
        node = self.nodes[0]
        number = node.getnetworkinfo()['version']
        running = f'{number // 10000}.{number // 100 % 100}.{number % 100}'
        tip = node.getblockcount()
        until = (tip // EXPIRY_UNIT + 3) * EXPIRY_UNIT

        self.log.info('A node that starts up to date reads the blocks at once; without the option it does not look')
        assert_equal(node.getblockchaininfo()['initialblockdownload'], False)
        assert_equal(self.release(), NOTHING)
        assert 'release' not in self.nodes[1].getnetworkinfo()
        self.check_warning()

        self.log.info('The tool sends nothing unless it is told to, and refuses what the nodes would not follow')
        text = f'DeFCoN release signal 1 regtest recommended 200.1.2 seq 5 until {until}'
        assert 'Nothing was sent' in self.tool('recommended', '200.1.2', '--until', until, '--seq', 5, *self.signed(text))
        assert_equal(node.getrawmempool(), [])
        self.tool('recommended', '200.1.2', '--until', until, '--seq', 6, *self.signed(text), refused='the signature is not one of')
        missing = os.path.join(self.options.tmpdir, 'no-such-client').replace(os.sep, '/')
        for cli, why in (('', '--cli is empty'), ('"', '--cli: '), (missing, f'{missing}: ')):
            self.tool('recommended', '200.1.2', '--until', until, '--seq', 5, *self.signed(text), refused=f'refused: {why}', cli=cli)
        self.tool('recommended', '200.1.2', '--until', until, '--seq', 5, '--signature', '', refused='the signature is not one of')
        self.tool('recommended', '200.1.2', '--until', until + 1, '--seq', 5, refused=f'such as {until} or {until + EXPIRY_UNIT}')
        self.tool('recommended', '200.1.2', '--until', 100 * EXPIRY_UNIT, '--seq', 5, refused='fewer than 20160 blocks')
        self.tool('recommended', '200.1', '--until', until, '--seq', 5, refused='is not a version')
        self.tool('recommended', '200.1.256', '--until', until, '--seq', 5, refused='above 255')
        self.tool('cancel', '--seq', 5, refused='no signal in the chain to cancel')

        self.log.info('A recommended release is reported, without a warning')
        block = self.send('recommended', '200.1.2', '--until', until, '--seq', 5, text=text)
        recommended = {'version': '200.1.2', 'sequence': 5, 'until': until, 'height': node.getblockcount(), 'blockhash': block}
        assert_equal(self.release(), {'complete': True, 'addresses': [ADDRESS], 'last_sequence': 5, 'recommended': recommended, 'withdrawn': []})
        self.check_warning()
        self.tool('recommended', '200.1.3', '--until', until, '--seq', 5, refused='has to grow')

        self.log.info('A signal that another key has signed is not followed, and the tool does not make one')
        text = f'DeFCoN release signal 1 regtest mandatory 200.2.0 height {tip + 50} seq 6 until {until}'
        self.tool('mandatory', '200.2.0', '--height', tip + 50, '--until', until, '--seq', 6, address=node.getnewaddress(),
                  refused='the nodes do not take signals signed by')
        other_key = 'cVpF924EspNh8KjYsfhgY96mmxvT6DgdWiTYMtMjuM74hJaU5psW'
        sys.path.append(os.path.join(self.config['environment']['SRCDIR'], 'contrib', 'release-signal'))
        from base64 import b64decode
        from release_signal import signal_data
        data = signal_data('mandatory', '200.2.0', tip + 50, 6, until, b64decode(node.signmessagewithprivkey(other_key, text)))
        raw = node.fundrawtransaction(node.createrawtransaction([], {'data': data.hex()}))['hex']
        node.sendrawtransaction(node.signrawtransactionwithwallet(raw)['hex'])
        self.generate(node, 1)
        assert_equal(node.getrawmempool(), [])
        assert_equal(self.release()['last_sequence'], 5)
        self.check_warning()

        self.log.info('A mandatory release newer than this node: a warning and one alert, and one more when 576 blocks are left')
        height = node.getblockcount() + 1 + REMINDER + 10
        text = f'DeFCoN release signal 1 regtest mandatory 200.2.0 height {height} seq 7 until {until}'
        assert height < until
        block = self.send('mandatory', '200.2.0', '--height', height, '--until', until, '--seq', 7, text=text)
        mandatory = {'version': '200.2.0', 'mandatory_height': height, 'sequence': 7, 'until': until, 'height': node.getblockcount(), 'blockhash': block}
        assert_equal(self.release(), {'complete': True, 'addresses': [ADDRESS], 'last_sequence': 7, 'recommended': recommended, 'mandatory': mandatory, 'withdrawn': []})
        self.check_warning(f'Version 200.2.0 is mandatory from block {height} (blocks left: {REMINDER + 10})', f'this node runs {running}')
        assert f'(blocks left: {REMINDER + 10})' in self.check_alerts(1)[0]
        self.generate(node, 9)
        self.check_warning(f'(blocks left: {REMINDER + 1})')
        self.check_alerts(1)
        self.generate(node, 1)
        self.check_warning(f'(blocks left: {REMINDER})')
        assert f'(blocks left: {REMINDER})' in self.check_alerts(2)[1]
        self.generate(node, 1)
        self.check_warning(f'(blocks left: {REMINDER - 1})')
        self.check_alerts(2)
        assert_equal(self.nodes[1].getnetworkinfo()['warnings'], '')

        self.log.info('After a restart the blocks are read again, and the alert is given again')
        self.restart_node(0, extra_args=self.alert_args)
        self.connect_nodes(0, 1)
        assert_equal(self.release()['mandatory'], mandatory)
        self.check_warning(f'(blocks left: {REMINDER - 1})')
        self.check_alerts(3)

        self.log.info('Nothing is reported during the initial download')
        self.bump_mocktime(1000)
        self.restart_node(0, extra_args=self.alert_args + ['-maxtipage=100'])
        assert_equal(node.getblockchaininfo()['initialblockdownload'], True)
        node.syncwithvalidationinterfacequeue()
        assert_equal(node.getnetworkinfo()['release'], {'complete': False, 'addresses': [ADDRESS]})
        assert_equal(node.getnetworkinfo()['warnings'], '')
        self.tool('cancel', '--seq', 8, refused='still downloading')
        self.generate(node, 1, sync_fun=self.no_op)
        assert_equal(node.getblockchaininfo()['initialblockdownload'], False)
        self.connect_nodes(0, 1)
        self.sync_blocks()
        assert_equal(self.release()['mandatory'], mandatory)
        self.check_warning(f'(blocks left: {REMINDER - 2})')
        self.check_alerts(4)

        self.log.info('A withdrawn version: only the one that runs is warned of, beside the other warning')
        text = f'DeFCoN release signal 1 regtest withdrawn 200.1.2 seq 8 until {until}'
        self.send('withdrawn', '200.1.2', '--until', until, '--seq', 8, text=text)
        self.check_alerts(4)
        text = f'DeFCoN release signal 1 regtest withdrawn {running} seq 9 until {until}'
        withdrawn_block = self.send('withdrawn', running, '--until', until, '--seq', 9, text=text)
        assert_equal([signal['version'] for signal in self.release()['withdrawn']], sorted([running, '200.1.2'], key=lambda v: [int(x) for x in v.split('.')]))
        self.check_warning(f'Version {running}, which this node runs, has been withdrawn', 'Version 200.2.0 is mandatory')
        assert 'has been withdrawn' in self.check_alerts(5)[4]

        self.log.info('The signal goes with its block, and comes back with it, without another alert')
        node.invalidateblock(withdrawn_block)
        assert_equal([signal['version'] for signal in self.release()['withdrawn']], ['200.1.2'])
        self.check_warning('Version 200.2.0 is mandatory')
        assert 'withdrawn' not in node.getnetworkinfo()['warnings']
        node.reconsiderblock(withdrawn_block)
        assert_equal(node.getbestblockhash(), withdrawn_block)
        self.check_warning(f'Version {running}, which this node runs, has been withdrawn', 'Version 200.2.0 is mandatory')
        self.check_alerts(5)

        self.log.info('From the block of the mandatory release on, the warning says so')
        self.generate(node, height - node.getblockcount() - 1)
        self.check_warning('(blocks left: 1)')
        self.generate(node, 1)
        self.check_warning(f'Version 200.2.0 has been mandatory since block {height}')
        self.check_alerts(5)

        self.log.info('A cancellation voids them all, and the warning goes')
        self.send('cancel', '--seq', 10, text='DeFCoN release signal 1 regtest cancel seq 10')
        assert_equal(self.release(), {'complete': True, 'addresses': [ADDRESS], 'last_sequence': 10, 'withdrawn': []})
        self.check_warning()

        self.log.info('The wallet signs the signal itself if it has the key; a release that this node satisfies is no reason to warn')
        if not self.options.descriptors:
            node.importprivkey(KEY)
            until = (node.getblockcount() // EXPIRY_UNIT + 2) * EXPIRY_UNIT
            output = self.tool('mandatory', running, '--height', 1, '--until', until, '--seq', 11, '--send')
            assert 'sent:' in output
            self.generate(node, 1)
            assert_equal(self.release()['mandatory']['version'], running)
            self.check_warning()
        self.check_alerts(5)

        self.log.info('The tool looks at the chain once more before it sends, with the tip of the signals: a signal that expired meanwhile is not sent')
        tip = node.getblockcount()
        until = (tip // EXPIRY_UNIT + 1) * EXPIRY_UNIT
        move_on = os.path.join(self.options.tmpdir, 'move_on.py')
        with open(move_on, 'w', encoding='utf8') as f:
            f.write(MOVE_ON)
        text = f'DeFCoN release signal 1 regtest recommended 200.3.0 seq 12 until {until}'
        calls = os.path.join(self.options.tmpdir, 'move_on_calls.txt')
        self.tool('recommended', '200.3.0', '--until', until, '--seq', 12, *self.signed(text), '--send',
                  before_cli=(sys.executable, move_on, until - tip, node.getnewaddress(), calls), refused=f'the last block has to be after the tip, {until},')
        assert_equal(node.getblockcount(), until)
        assert_equal(node.getrawmempool(), [])


if __name__ == '__main__':
    ReleaseSignalsTest().main()
