#!/usr/bin/env python3
# Copyright (c) 2026 The DeFCoN Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""Tests of the release manifest tool. The keys here are made up for the tests."""

import base64
import contextlib
import copy
import hashlib
import io
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import release_manifest as tool  # noqa: E402
import ripemd160  # noqa: E402
import signed_message as sm  # noqa: E402

OWNER, SECOND, THIRD, STRANGER = 0x1111, 0x2222, 0x3333, 0x4444


def address(key, network='main'):
    point = sm.point_mul(key, sm.G)
    return sm.address_of(bytes([2 + (point[1] & 1)]) + point[0].to_bytes(32, 'big'), network)


def sign(key, text):
    """A compact signature, as signmessage makes it for a compressed key."""
    digest = int.from_bytes(sm.message_hash(text), 'big')
    nonce = int.from_bytes(hashlib.sha256(b'%d %d' % (key, digest)).digest(), 'big') % sm.N
    point = sm.point_mul(nonce, sm.G)
    r = point[0] % sm.N
    s = pow(nonce, -1, sm.N) * (digest + r * key) % sm.N
    recovery_id = (point[1] & 1) + (2 if point[0] >= sm.N else 0)
    if s > sm.N // 2:
        s, recovery_id = sm.N - s, recovery_id ^ 1
    return base64.b64encode(bytes([27 + 4 + recovery_id]) + r.to_bytes(32, 'big') + s.to_bytes(32, 'big')).decode()


class SignedMessage(unittest.TestCase):
    # Signatures made by the node: src/test/util_tests.cpp (message_verify), test/functional/rpc_signmessage.py.
    NODE = (
        ('main', 'D9LXVWacjEAqsWLXrsmrUFoWc8MdPuYuMP', 'Trust no one',
         'IIOzMDkvw3GtLWXkeEYRRRH53MOLHM44sJ428Nu4NNacTPJTGcKesMJ+3s3OadYK34tpSQIhu922EviNNWTsiQg='),
        ('main', 'D9Ejp8Csk6jZKoZDTkQNMSRUyUkMXYYcTh', 'Trust me',
         'IOACalWiJTLJ2U7wTKICx5mQ2tOAJ3to8dko8FMb2XSYbmvL+yMWedyfSfaK6V8jwoociyYx628nkXXnrOhPFIY='),
        ('regtest', 'yeMpGzMj3rhtnz48XsfpB8itPHhHtgxLc3', 'This is just a test message',
         'ICzMhjIUmmXcPWy2+9nw01zQMawo+s5FIy6F7VMkL+TmIeNq1j3AMEuw075os29kh5KYLbysKkDlDD+EAqERBd4='),
    )

    def refused(self, *args):
        with self.assertRaises(sm.BadSignature):
            sm.verify_message(*args)

    def test_signatures_of_the_node(self):
        for network, signer, message, signature in self.NODE:
            sm.verify_message(signer, signature, message, network)
            self.refused(signer, signature, message + '.', network)
            self.refused(self.NODE[0][1] if signer != self.NODE[0][1] else self.NODE[1][1], signature, message, network)
        # the node's own refusals, in the same test
        self.refused('D9LXVWacjEAqsWLXrsmrUFoWc8MdPuYuMP',
                     'IPojfrX2dfPnH26UegfbGQQLrdK844DlHq5157/P6h57WyuS/Qsl+h/WSVGDF4MUi4rWSswW38oimDYfNNUBUOk=', 'I never signed this', 'main')
        self.refused('DPygj5HcNf4iJTZoo5ZLkyz9ctDE7BFjZB', 'invalid signature, not in base64 encoding', 'message', 'main')
        self.refused('DPygj5HcNf4iJTZoo5ZLkyz9ctDE7BFjZB', 'A' * 87 + '=', 'message', 'main')

    def test_malformed_signatures(self):
        network, signer, message, signature = self.NODE[0]
        raw = bytearray(base64.b64decode(signature))
        order = sm.N.to_bytes(32, 'big')
        for bad in (raw[:-1], raw + b'\0', bytes([26]) + raw[1:], bytes([35]) + raw[1:], bytes([27 + (raw[0] - 27 ^ 1)]) + raw[1:],
                    bytes([27 + (raw[0] - 27 ^ 4)]) + raw[1:], raw[:1] + bytes(32) + raw[33:], raw[:33] + bytes(32),
                    raw[:1] + order + raw[33:], raw[:33] + order, b''):
            self.refused(signer, base64.b64encode(bytes(bad)).decode(), message, network)
        self.refused(signer, signature + '\n', message, network)
        same_bytes = signature[:-2] + 'h='  # 'g=' with one of its unused bits set
        self.assertEqual((signature[-2:], base64.b64decode(same_bytes)), ('g=', bytes(raw)))
        self.refused(signer, same_bytes, message, network)

    def test_signer_of_these_tests(self):
        for key in (OWNER, SECOND, THIRD, STRANGER):
            sm.verify_message(address(key), sign(key, 'text'), 'text', 'main')

    def test_ripemd160(self):
        # https://homes.esat.kuleuven.be/~bosselae/ripemd160.html
        for data, digest in ((b'', '9c1185a5c5e9fc54612808977ee8f548b2258d31'), (b'a', '0bdc9d2d256b3ee9daae347be6f4dc835a467ffe'),
                             (b'abc', '8eb208f7e05d987a9b044a8e98c6b087f15a0bfc'), (b'message digest', '5d0689ef49d2fae572b881b123a85ffa21595f36'),
                             (b'abcdefghijklmnopqrstuvwxyz', 'f71c27109c692c1b56bbdceb5b9d2865b3708dbc'),
                             (b'abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq', '12a053384a9c0c88e405a06c27dcf49ada62eb2b'),
                             (b'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789', 'b0e20b6e3116640286ed3a87a5713079b21f5189'),
                             (b'1234567890' * 8, '9b752e45573d4b39f4dbd3323cab82bf63326bfb')):
            self.assertEqual(ripemd160.ripemd160(data).hex(), digest)


class Release(unittest.TestCase):
    def setUp(self):
        holder = tempfile.TemporaryDirectory()
        self.addCleanup(holder.cleanup)
        self.dir = Path(holder.name) / 'files'
        self.binaries = Path(holder.name) / 'bin'
        self.signers = Path(holder.name) / 'signers.json'
        self.dir.mkdir()
        self.binaries.mkdir()
        (self.binaries / 'defcond').write_bytes(b'the daemon')
        (self.binaries / 'defcon-cli').write_bytes(b'the client')
        (self.dir / 'defcon-linux.tgz').write_bytes(b'linux' * 1000)
        (self.dir / 'defcon-windows.zip').write_bytes(b'windows' * 1000)
        trusted = {name: {'owner': [], 'others': []} for name in sm.P2PKH_VERSION}
        trusted['main'] = {'owner': [address(OWNER)], 'others': [address(SECOND), address(THIRD)]}
        self.signers.write_text(json.dumps(trusted), encoding='utf-8')
        status, out, _ = self.run_tool('make', '--network', 'main', '--version', '23.1.2', '--commit', 'ab' * 20, '--first',
                                       '--mandatory', '23.0.0@144768', '--mandatory', '23.1.1@191232', '--withdrawn', '23.1.0', '--rollback-to', '23.1.1', '--package', f'linux-x86_64=defcon-linux.tgz={self.binaries}',
                                       '--package', 'windows-x86_64=defcon-windows.zip')
        self.assertEqual(status, 0)
        self.text = out.strip()
        self.manifest = json.loads((self.dir / tool.MANIFEST).read_text(encoding='utf-8'))
        self.write_signatures(OWNER, SECOND)

    def run_tool(self, command, *args):
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            status = tool.main([command, '--dir', str(self.dir), *args])
        return status, out.getvalue(), err.getvalue()

    def write_signatures(self, *keys, text=None, change=None):
        entries = [{'name': f'signer {key}', 'address': address(key), 'signature': sign(key, text or self.text)} for key in keys]
        data = {'schema': 1, 'signatures': entries}
        if change:
            change(data)
        (self.dir / tool.SIGNATURES).write_text(json.dumps(data), encoding='utf-8')

    def write_manifest(self, data, resign=True):
        raw = data if isinstance(data, bytes) else json.dumps(data).encode('utf-8')
        (self.dir / tool.MANIFEST).write_bytes(raw)
        if resign:
            self.write_signatures(OWNER, SECOND, text=f'DeFCoN release manifest v23.1.2 sha256 {hashlib.sha256(raw).hexdigest()}')

    def check(self, *args, network='main', version='23.1.2'):
        return self.run_tool('verify', '--network', network, '--version', version, '--signers', str(self.signers), *args)

    def refused(self, reason, *args, **kwargs):
        status, out, err = self.check(*args, **kwargs)
        self.assertEqual(status, 1, out)
        self.assertIn('REFUSED: ', err)
        self.assertIn(reason, err)

    def test_a_good_release(self):
        for args in ((), ('--platform', 'linux-x86_64'), ('--platform', 'linux-x86_64', '--binaries', str(self.binaries))):
            status, out, err = self.check(*args)
            self.assertEqual((status, err), (0, ''))
            self.assertIn('v23.1.2 for main: signed and unchanged', out)
        self.assertIn('ok  defcond', out)
        self.assertEqual(self.run_tool('text')[1].strip(), self.text)
        self.assertEqual(self.text, 'DeFCoN release manifest v23.1.2 sha256 '
                         + hashlib.sha256((self.dir / tool.MANIFEST).read_bytes()).hexdigest())
        self.write_signatures(OWNER, THIRD, STRANGER)  # a signer this copy does not know yet counts for nothing
        self.assertEqual(self.check()[0], 0)

    def test_changed_files(self):
        linux = self.dir / 'defcon-linux.tgz'
        good = linux.read_bytes()
        linux.write_bytes(b'x' + good[1:])
        self.refused('defcon-linux.tgz: not the file of the release')
        self.assertEqual(self.check('--platform', 'windows-x86_64')[0], 0)
        linux.write_bytes(good + b'x')
        self.refused('defcon-linux.tgz: not the file of the release')
        linux.unlink()
        self.refused('defcon-linux.tgz')
        if hasattr(os, 'symlink') and os.name != 'nt':
            (self.dir / 'elsewhere').write_bytes(good)
            linux.symlink_to(self.dir / 'elsewhere')
            self.refused('defcon-linux.tgz: not a regular file')
            linux.unlink()
        linux.write_bytes(good)
        self.assertEqual(self.check()[0], 0)
        self.refused('there is no package for', '--platform', 'linux-arm')

    def test_changed_binaries(self):
        args = ('--platform', 'linux-x86_64', '--binaries', str(self.binaries))
        (self.binaries / 'defcond').write_bytes(b'another daemon')
        self.refused('defcond: not the binary of the release', *args)
        (self.binaries / 'defcond').unlink()
        self.refused('defcond', *args)
        self.refused('the platform of the binaries is needed', '--binaries', str(self.binaries))
        self.refused('lists no binaries', '--platform', 'windows-x86_64', '--binaries', str(self.binaries))

    def test_another_release(self):
        # An older release, or one for another network, is signed just as well.
        self.refused('the manifest is of 23.1.2 for main, not of 23.1.3', version='23.1.3')
        trusted = json.loads(self.signers.read_text(encoding='utf-8'))
        trusted['test'] = trusted['main']
        self.signers.write_text(json.dumps(trusted), encoding='utf-8')
        self.refused('the manifest is of 23.1.2 for main, not for test', network='test')

    def test_the_manifest_alone(self):
        (self.dir / 'defcon-linux.tgz').unlink()  # before the archives are downloaded
        data, raw, signed = tool.verify_manifest(self.dir, 'main', self.signers)
        self.assertEqual((data, raw), (self.manifest, (self.dir / tool.MANIFEST).read_bytes()))
        self.assertEqual(signed, sorted([address(OWNER), address(SECOND)]))
        self.write_signatures(OWNER)
        with self.assertRaisesRegex(tool.BadRelease, "a second signer's signature is missing"):
            tool.verify_manifest(self.dir, 'main', self.signers)

    def test_signatures(self):
        for keys, reason in (((SECOND, THIRD), "the owner's signature is missing"), ((OWNER,), "a second signer's signature is missing"),
                             ((OWNER, OWNER), f'{address(OWNER)} is listed twice'), ((OWNER, STRANGER), "a second signer's signature is missing"),
                             ((), "the owner's signature is missing")):
            self.write_signatures(*keys)
            self.refused(reason)
        self.write_signatures(OWNER, SECOND, text=self.text.replace('v23.1.2', 'v23.1.3'))
        self.refused('the signature is not of')

        def claim(data):  # a stranger's signature under a trusted address
            data['signatures'][1]['signature'] = sign(STRANGER, self.text)
        self.write_signatures(OWNER, SECOND, THIRD, change=claim)
        self.refused('the signature is not of')
        self.write_signatures(OWNER, SECOND, SECOND)
        self.refused(f'{address(SECOND)} is listed twice')
        self.write_signatures(OWNER, SECOND, STRANGER, STRANGER)  # an address that is not known counts for nothing, however often
        self.assertEqual(self.check()[0], 0)
        for change, reason in ((lambda d: d.update(schema=2), 'not known'), (lambda d: d.update(schema=True), 'not known'),
                               (lambda d: d.update(more=1), 'the keys are not the expected ones'),
                               (lambda d: d['signatures'][0].update(more=1), 'the keys are not the expected ones'),
                               (lambda d: d['signatures'][0].update(address=1), 'not a string'),
                               (lambda d: d.update(signatures={}), 'not known')):
            self.write_signatures(OWNER, SECOND, change=change)
            self.refused(reason)
        (self.dir / tool.SIGNATURES).unlink()
        self.refused(tool.SIGNATURES)

    def test_the_manifest_is_signed_as_a_whole(self):
        raw = (self.dir / tool.MANIFEST).read_bytes()
        self.write_manifest(raw.replace(b'"main"', b'"main" '), resign=False)
        self.refused('the signature is not of')

    def test_manifest_fields(self):
        def package(index, **fields):
            return lambda d: d['packages'][index].update(fields)
        cases = (
            (lambda d: d.update(schema=2), 'schema 2'), (lambda d: d.update(schema=True), 'schema True'), (lambda d: d.update(schema='1'), "schema '1'"),
            (lambda d: d.update(more=1), 'keys are not the expected ones (more)'), (lambda d: d.pop('notes'), 'keys are not the expected ones (notes)'),
            (lambda d: d.update(network='other'), 'is not known'), (lambda d: d.update(network=[]), 'is not known'),
            (lambda d: d.update(version='23.1'), 'not a version'), (lambda d: d.update(version='23.01.2'), 'not a version'),
            (lambda d: d.update(version='23.1.256'), 'not a version'), (lambda d: d.update(version='23.1.2\n'), 'not a version'),
            (lambda d: d.update(version=23), 'not a version'),
            (lambda d: d.update(tag='v23.1.1'), 'the tag or the notes'), (lambda d: d.update(notes='https://example.org/v23.1.2'), 'the tag or the notes'),
            (lambda d: d.update(commit='AB' * 20), 'commit: '), (lambda d: d.update(commit='ab' * 19), 'commit: '),
            (lambda d: d.update(mandatory=None), 'mandatory: not a list'), (lambda d: d.update(mandatory=['23.1.1']), 'mandatory: not an object'),
            (lambda d: d['mandatory'][0].update(more=1), 'mandatory: the keys are not the expected ones'),
            (lambda d: d['mandatory'][0].update(below='23.1'), 'not a version'), (lambda d: d['mandatory'][1].update(below='23.1.3'), 'does not meet its own rule'),
            (lambda d: d['mandatory'][0].update(height=0), 'needs its block height'), (lambda d: d['mandatory'][0].update(height=True), 'needs its block height'),
            (lambda d: d['mandatory'][0].update(height=2**32), 'needs its block height'), (lambda d: d['mandatory'][0].update(height=None), 'needs its block height'),
            (lambda d: d['mandatory'].append({'below': '23.1.1', 'height': 191233}), 'for a higher version than the one before'),
            (lambda d: d['mandatory'].reverse(), 'for a higher version than the one before'), (lambda d: d['withdrawn'].append('23.0.0'), '23.0.0 is withdrawn, and its rule with it'),
            (lambda d: d.update(withdrawn=['23.1.2']), 'withdraws itself'), (lambda d: d.update(withdrawn='23.1.0'), 'withdrawn: not a list'),
            (lambda d: d.update(withdrawn=['23.1.0', '23.1.0']), 'listed twice'), (lambda d: d.update(withdrawn=['23.1.1'], mandatory=[]), 'rollback_to: '),
            (lambda d: d.update(rollback_to=['23.1.2']), 'rollback_to: '),
            (lambda d: d.update(packages=[]), 'packages: none'), (lambda d: d.update(packages=[1]), 'not an object'),
            (package(0, more=1), 'keys are not the expected ones'), (package(0, size=0), 'the size is not allowed'), (package(0, size=True), 'the size is not allowed'),
            (package(0, size=5000.0), 'the size is not allowed'), (package(0, sha256='0' * 63), 'sha256: '), (package(0, sha256='A' * 64), 'sha256: '),
            (package(0, file='../defcon-linux.tgz'), 'file: '), (package(0, file='/etc/passwd'), 'file: '), (package(0, file='a\\b'), 'file: '),
            (package(0, file='C:x'), 'file: '), (package(0, file='..'), 'file: '), (package(0, file='-x'), 'file: '), (package(0, file=''), 'file: '),
            (package(0, file='Release.json'), 'lists itself'), (package(1, file='DEFCON-linux.tgz'), 'a file is listed twice'),
            (package(1, platform='linux-x86_64'), 'a platform is listed twice'),
            (package(0, binaries=[]), 'binaries: not an object'), (package(0, binaries={'../defcond': '0' * 64}), 'binary: '), (package(0, binaries={'defcond': 'x'}), 'sha256: '),
        )
        for change, reason in cases:
            data = copy.deepcopy(self.manifest)
            change(data)
            with self.subTest(reason=reason, data=data):
                self.write_manifest(data)
                self.refused(reason)
        for change in (lambda d: d['mandatory'].append({'below': '23.1.2', 'height': 190000}), lambda d: d.update(mandatory=[]),
                       lambda d: d.update(withdrawn=['23.1.0', '23.2.0'])):
            data = copy.deepcopy(self.manifest)
            change(data)
            self.write_manifest(data)
            self.assertEqual(self.check()[0], 0)

    def test_json(self):
        raw = (self.dir / tool.MANIFEST).read_bytes()
        for bad, reason in ((raw.replace(b'"schema": 1,', b'"schema": 1, "mandatory": [],'), 'a key is given twice'),
                            (raw.replace(b'"size": 5000,', b'"size": 5000, "size": 5000,'), 'a key is given twice'),
                            (raw.replace(b'"size": 5000,', b'"size": NaN,'), 'NaN is not a number'),
                            (raw.replace(b'"size": 5000,', b'"size": ' + b'5' * 5000 + b','), 'REFUSED'),  # newer Pythons do not read it
                            (raw[:-3], 'not JSON'), (b'\xff' + raw, 'not JSON'), (b'', 'not JSON'), (b'[]', 'not an object'),
                            (b'[' * 100000, 'not JSON'), (b' ' * (1 << 20) + raw, 'too large')):
            self.write_manifest(bad)
            self.refused(reason)

    def test_an_unknown_network(self):
        with self.assertRaisesRegex(tool.BadRelease, "network 'other' is not known"):
            tool.verify_manifest(self.dir, 'other', self.signers)

    def test_signers(self):
        for change, reason in ((lambda d: d['main'].update(owner=[]), 'no release signers are set for main'),
                               (lambda d: d['main'].update(others=[]), 'no release signers are set for main'),
                               (lambda d: d['main']['others'].append(address(OWNER)), 'at once'),
                               (lambda d: d['main'].update(owner='D'), 'not a list of addresses'), (lambda d: d.pop('test'), 'the keys are not the expected ones')):
            trusted = json.loads(self.signers.read_text(encoding='utf-8'))
            good = json.dumps(trusted)
            change(trusted)
            self.signers.write_text(json.dumps(trusted), encoding='utf-8')
            self.refused(reason)
            self.signers.write_text(good, encoding='utf-8')
        # The list in the repository: each network's is empty, and refused for that, or it loads.
        for network, listed in json.loads((HERE / 'signers.json').read_text(encoding='utf-8')).items():
            if listed == {'owner': [], 'others': []}:
                with self.assertRaisesRegex(tool.BadRelease, f'no release signers are set for {network}'):
                    tool.load_signers(HERE / 'signers.json', network)
            else:
                tool.load_signers(HERE / 'signers.json', network)

    def test_make_does_not_overwrite(self):
        before = (self.dir / tool.MANIFEST).read_bytes()
        status, _, err = self.run_tool('make', '--network', 'main', '--version', '23.1.2', '--commit', 'cd' * 20, '--first',
                                       '--package', 'linux-x86_64=defcon-linux.tgz')
        self.assertEqual(status, 1)
        self.assertIn('REFUSED', err)
        self.assertEqual((self.dir / tool.MANIFEST).read_bytes(), before)

    def test_make_writes_only_what_verify_reads(self):
        (self.dir / tool.MANIFEST).unlink()
        args = ('make', '--network', 'main', '--version', '23.1.2', '--commit', 'cd' * 20, '--first',
                '--package', 'linux-x86_64=defcon-linux.tgz')
        with mock.patch.object(tool, 'MAX_JSON', 100):
            status, _, err = self.run_tool(*args)
        self.assertEqual(status, 1)
        self.assertIn('REFUSED: release.json: too large', err)
        self.assertFalse((self.dir / tool.MANIFEST).exists())
        self.assertEqual(self.run_tool(*args)[0], 0)

    def make_next(self, previous, version, *args, keys=(OWNER, SECOND)):
        """A directory with the signed manifest of the version after the previous one; if it is refused, the reason."""
        directory = self.dir.parent / f'v{version}'
        directory.mkdir(exist_ok=True)
        (directory / 'defcon-linux.tgz').write_bytes(b'linux')
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            status = tool.main(['make', '--dir', str(directory), '--network', 'main', '--version', version, '--commit', 'cd' * 20, '--signers', str(self.signers),
                                *(('--previous', str(previous)) if previous else ('--first',)), '--package', 'linux-x86_64=defcon-linux.tgz', *args])
        if status:
            return err.getvalue()
        signatures = [{'name': 'a signer', 'address': address(key), 'signature': sign(key, out.getvalue().strip())} for key in keys]
        (directory / tool.SIGNATURES).write_text(json.dumps({'schema': 1, 'signatures': signatures}), encoding='utf-8')
        return directory

    def deadlines(self, directory, *versions):
        data, _, _ = tool.verify_manifest(directory, 'main', self.signers)
        return [tool.replace_before(data, version) for version in versions]

    def test_the_deadlines_there_were(self):
        """doc/release-notes: 22.1.4 before block 144768, 23.0.0 before 191232; 23.1.0 had 187200 of its own, and was withdrawn."""
        history = ('22.1.4', '23.0.0', '23.1.0', '23.1.1', '23.1.2')
        self.assertEqual(self.deadlines(self.dir, *history), [144768, 191232, 0, None, None])  # as the guide makes the first manifest
        # The same, had each release had a manifest: 23.1.1 took the place of 23.1.0 and moved its block.
        first = self.make_next(None, '23.0.0', '--mandatory', '23.0.0@144768')
        second = self.make_next(first, '23.1.0', '--mandatory', '23.1.0@187200')
        self.assertEqual(self.deadlines(second, *history[:3]), [144768, 187200, None])
        third = self.make_next(second, '23.1.1', '--withdrawn', '23.1.0', '--mandatory', '23.1.1@191232')
        self.assertEqual(self.deadlines(third, *history), [144768, 191232, 0, None, None])

    def test_rules_go_on_in_later_releases(self):
        second = self.make_next(self.dir, '23.2.0', '--mandatory', '23.2.0@250000')
        third = self.make_next(second, '23.2.1')  # a small fix, mandatory for nobody who has 23.2.0
        self.assertEqual(self.deadlines(third, '23.0.0', '23.1.0', '23.1.1', '23.1.9', '23.2.0', '23.2.1'), [191232, 0, 250000, 250000, None, None])
        fourth = self.make_next(third, '23.2.2', '--mandatory', '23.2.2@240000')  # an emergency, before the block of the rule before
        self.assertEqual(self.deadlines(fourth, '23.0.0', '23.1.1', '23.2.0', '23.2.1', '23.2.2'), [191232, 240000, 240000, 240000, None])
        fifth = self.make_next(fourth, '23.2.3', '--mandatory', '23.2.1@245000', '--mandatory', '23.1.10@210000', '--mandatory', '23.1.5@200000')  # rules for versions in between
        self.assertEqual(self.deadlines(fifth, '23.0.0', '23.1.1', '23.2.0', '23.2.1', '23.2.2'), [191232, 200000, 240000, 240000, None])
        (fifth / tool.MANIFEST).unlink()
        for args, reason in (((), 'a release with a mandatory rule is withdrawn'), (('--mandatory', '23.2.3@250000'), None), (('--rule-cancelled',), None)):
            result = self.make_next(third, '23.2.3', '--withdrawn', '23.2.0', *args)
            with self.subTest(args=args):
                if reason:
                    self.assertIn(reason, result)
                else:
                    self.assertEqual(self.deadlines(result, '23.0.0', '23.1.1', '23.2.0'), [191232, 250000 if '--mandatory' in args else None, 0])
                    (result / tool.MANIFEST).unlink()

    def test_what_make_refuses(self):
        twice = self.make_next(self.dir, '23.2.0', '--withdrawn', '23.1.1', '--withdrawn', '23.1.2', '--mandatory', '23.2.0@260000', '--rollback-to', '22.1.4', '--rollback-to', '23.0.0')
        self.assertEqual(self.deadlines(twice, '23.1.0', '23.1.1', '23.1.2'), [0, 0, 0])
        self.assertEqual(json.loads((twice / tool.MANIFEST).read_text(encoding='utf-8'))['rollback_to'], ['22.1.4', '23.0.0'])
        (twice / tool.MANIFEST).unlink()
        for previous, version, args, reason in (
                (self.dir, '23.1.2', (), 'the manifest is of 23.1.2, not of an older release'), (self.dir, '23.1.1', (), 'not of an older release'),
                (self.dir, '23.3.0', ('--mandatory', '23.1.1@260000'), 'for a higher version than the one before'),
                (self.dir, '23.3.0', ('--mandatory', '23.3.0'), 'has to be a version and a block'), (self.dir, '23.3.0', ('--mandatory', '23.3.0@soon'), 'has to be a version and a block'),
                (self.dir, '23.3.0', ('--mandatory', '23.3.0@' + '9' * 5000), 'has to be a version and a block'), (self.dir, '23.3.0', ('--mandatory', '23.3.0@4294967296'), 'needs its block height'),
                (self.dir, '23.3.0', ('--mandatory', '23.2@260000'), 'is not a version'), (self.dir, '23.3.0', ('--withdrawn', '23.3.0'), 'withdraws itself'),
                (self.dir, '23.3.0', ('--rule-cancelled',), 'no release with a mandatory rule is withdrawn'), (self.dir, '23.3.0', ('--withdrawn', '23.1.1x'), 'is not a version'),
                (self.dir, '23.3.0', ('--rule-cancelled', '--withdrawn', '23.1.0'), 'no release with a mandatory rule is withdrawn'),
                (self.make_next(self.dir, '23.2.0', keys=(OWNER,)), '23.3.0', (), "a second signer's signature is missing")):
            with self.subTest(version=version, args=[a[:20] for a in args]):
                self.assertIn(reason, self.make_next(previous, version, *args))
        with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):  # neither --previous nor --first
            self.run_tool('make', '--network', 'main', '--version', '23.3.0', '--commit', 'cd' * 20, '--package', 'linux-x86_64=defcon-linux.tgz')


if __name__ == '__main__':
    unittest.main()
