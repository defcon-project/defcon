#!/usr/bin/env python3
# Copyright (c) 2026 The DeFCoN Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""Make a release signal, and send it into the chain.

A release signal tells every node that a release is recommended or mandatory, that a version is withdrawn, or that the
signals before it no longer count (src/node/release_signals.h). It is signed with the key of a release address in the
node's chain parameters, and goes into an output of an ordinary transaction.

The tool talks to a running node through its command line client. Without --send it only shows what it would send.
"""

import argparse
import base64
import json
import re
import shlex
import subprocess
import sys

TYPES = {'recommended': 1, 'mandatory': 2, 'withdrawn': 3, 'cancel': 4}
EXPIRY_UNIT = 576  # blocks
WINDOW = 20160     # blocks


class Refused(Exception):
    """The signal would be wrong, or the node would not accept it."""


def parse_version(text):
    if not re.fullmatch(r'(0|[1-9][0-9]{0,2})(\.(0|[1-9][0-9]{0,2})){2}', text):
        raise Refused(f'{text} is not a version such as 23.3.0')
    version = [int(part) for part in text.split('.')]
    if max(version) > 255:
        raise Refused(f'a part of version {text} is above 255')
    return version


def signal_text(network, kind, version, height, sequence, until):
    """The text that is signed."""
    start = f'DeFCoN release signal 1 {network} {kind} '
    if kind == 'cancel':
        return start + f'seq {sequence}'
    return start + version + (f' height {height}' if kind == 'mandatory' else '') + f' seq {sequence} until {until}'


def signal_data(kind, version, height, sequence, until, signature):
    """The 80 bytes of the output."""
    data = b'DR1' + bytes([TYPES[kind]]) + bytes(parse_version(version) if version else (0, 0, 0))
    data += (height or 0).to_bytes(4, 'big') + sequence.to_bytes(2, 'big') + ((until or 0) // EXPIRY_UNIT).to_bytes(2, 'big')
    data += signature
    if len(data) != 80:
        raise Refused('the signature is not one of signmessage: 65 bytes in base64')
    return data


def check_fields(kind, version, height, sequence, until, tip, release):
    """Whether the signal makes sense on top of what the node has found in the chain."""
    if not release.get('complete'):
        raise Refused('the node has not read the last blocks yet, so it does not know the signals in them; try again later')
    if not 0 < sequence <= 0xffff:
        raise Refused('the sequence number has to be from 1 to 65535')
    if sequence <= release['last_sequence']:
        raise Refused(f"the sequence number has to grow with every signal, and {release['last_sequence']} is in the chain already")
    if kind == 'cancel':
        if not (release.get('recommended') or release.get('mandatory') or release['withdrawn']):
            # A signal that was signed but never mined could still be mined after the cancellation has left the window.
            raise Refused('there is no signal in the chain to cancel')
        return
    parse_version(version)
    if until % EXPIRY_UNIT or not 0 < until // EXPIRY_UNIT <= 0xffff:
        below = until // EXPIRY_UNIT * EXPIRY_UNIT
        raise Refused(f'the last block has to be a multiple of {EXPIRY_UNIT}, such as {below} or {below + EXPIRY_UNIT}')
    if not tip < until < tip + 1 + WINDOW:
        raise Refused(f'the last block has to be after the tip, {tip}, and fewer than {WINDOW} blocks after the next one')
    if kind == 'mandatory' and not 0 < height <= 0xffffffff:
        raise Refused('the block from which the release is mandatory is missing or too large')


class Node:
    def __init__(self, command):
        try:
            self.command = shlex.split(command)
        except ValueError as error:
            raise Refused(f'--cli: {error}') from error
        if not self.command:
            raise Refused('--cli is empty')

    def __call__(self, *args):
        arguments = [arg if isinstance(arg, str) else json.dumps(arg) for arg in args]
        try:
            result = subprocess.run(self.command + arguments, stdout=subprocess.PIPE, stderr=subprocess.PIPE, universal_newlines=True)
        except OSError as error:
            # On Windows a path in --cli needs quotes within the argument, or forward slashes: a backslash is taken as in a shell
            raise Refused(f'{self.command[0]}: {error.strerror or error}') from error
        if result.returncode:
            raise Refused(f'{args[0]}: {result.stderr.strip()}')
        output = result.stdout.strip()
        try:
            return json.loads(output)
        except ValueError:
            return output


def look(node, args):
    """The network, if the signal makes sense on top of the chain as the node has it now."""
    chain = node('getblockchaininfo')
    if chain['initialblockdownload']:
        raise Refused('the node is still downloading the chain')
    release = node('getnetworkinfo').get('release')
    if release is None:
        raise Refused('the node does not look for release signals (-releasesignals=0, or no release address on this chain)')
    if args.address not in release['addresses']:
        # verifymessage checks the signature against the address given, not against the node's list
        raise Refused(f"the nodes do not take signals signed by {args.address}; the release addresses of this chain are: {', '.join(release['addresses'])}")
    version, height, until = (getattr(args, name, None) for name in ('version', 'height', 'until'))
    # The tip that the signals are true at, from the same call: getblockchaininfo can have been at another one.
    check_fields(args.kind, version, height, args.seq, until, release.get('height'), release)
    return 'devnet' if chain['chain'].startswith('devnet') else chain['chain']


def make(node, args):
    """The network, and the signed transaction with the signal."""
    network = look(node, args)
    version, height, until = (getattr(args, name, None) for name in ('version', 'height', 'until'))
    text = signal_text(network, args.kind, version, height, args.seq, until)
    print(f'signed text:  {text}')
    signature = node('signmessage', args.address, text) if args.signature is None else args.signature
    if node('verifymessage', args.address, signature, text) is not True:
        raise Refused(f'the signature is not one of {args.address} for this text')
    data = signal_data(args.kind, version, height, args.seq, until, base64.b64decode(signature))

    raw = node('createrawtransaction', [], {'data': data.hex()})
    funded = node('fundrawtransaction', raw)
    signed = node('signrawtransactionwithwallet', funded['hex'])
    if not signed['complete']:
        raise Refused('the wallet cannot sign the transaction')
    accepted = node('testmempoolaccept', [signed['hex']])[0]
    if not accepted['allowed']:
        raise Refused(f"the node does not accept the transaction: {accepted.get('reject-reason')}")
    print(f"fee:          {funded['fee']}")
    return network, signed['hex']


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    kinds = parser.add_subparsers(dest='kind', metavar='{' + ','.join(TYPES) + '}')
    kinds.required = True
    for kind in TYPES:
        sub = kinds.add_parser(kind)
        if kind != 'cancel':
            sub.add_argument('version', help='the release, such as 23.3.0')
            sub.add_argument('--until', type=int, required=True, help=f'the last block at which the signal holds, a multiple of {EXPIRY_UNIT}')
        if kind == 'mandatory':
            sub.add_argument('--height', type=int, required=True, help='the block from which the release is mandatory')
        sub.add_argument('--seq', type=int, required=True, help='the sequence number, larger than that of every signal before')
        sub.add_argument('--address', required=True, help='the release address; the node has to have it in its chain parameters')
        sub.add_argument('--signature', help='of the text, if it was signed elsewhere; by default the wallet signs')
        sub.add_argument('--cli', default='defcon-cli', help='the command line client, with its options (default: %(default)s)')
        sub.add_argument('--send', action='store_true', help='send the transaction')
    args = parser.parse_args()
    try:
        node = Node(args.cli)
        network, transaction = make(node, args)
        if args.send:
            # Blocks can come while the transaction is made: the signal can have expired, or a newer one be in the chain.
            # That it gets into a block in time is still not certain.
            if look(node, args) != network:
                raise Refused('the node is on another network now')
            print(f"sent:         {node('sendrawtransaction', transaction)}")
        else:
            print(f'transaction:  {transaction}')
            print('Nothing was sent. Add --send to send it.')
    except Refused as error:
        print(f'refused: {error}', file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
