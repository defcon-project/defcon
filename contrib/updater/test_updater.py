#!/usr/bin/env python3
# Copyright (c) 2026 The DeFCoN Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""Tests of defcon-updater. No network, no privileges, no systemd: the releases are signed with keys made up for the tests."""

import contextlib
import hashlib
import io
import json
import os
from pathlib import Path
import pwd
import shutil
import subprocess
import sys
import tempfile
import time
import unittest
from unittest import mock
import urllib.error

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(1, str(HERE.parent / 'release-manifest'))
import updater_common as common  # noqa: E402
import updater_fetch  # noqa: E402
from test_release_manifest import OWNER, SECOND, STRANGER, address, sign  # noqa: E402
from updater_common import manifest  # noqa: E402

LINUX = 'defcon-linux.tgz'


class FakeSite:
    """The releases as a server has them: the files by tag, and the tag of the newest one."""

    def __init__(self):
        self.files, self.latest, self.asked = {}, None, []  # a content of None: not there

    def get(self, name, path, limit):
        self.asked.append(name)
        content = self.files.get((self.latest, name))
        if content is None:
            raise updater_fetch.NotThere(f'{name}: not on the server')
        if len(content) > limit:
            raise common.UpdaterError(f'{name}: more than the {limit} bytes it may have')
        with path.open('xb') as f:
            f.write(content)

    def publish(self, version, archive=b'linux', keys=(OWNER, SECOND), change=None, **fields):
        """Put a signed release on the server and make it the newest."""
        tag = 'v' + version
        data = {'schema': 1, 'network': 'main', 'version': version, 'tag': tag, 'commit': 'ab' * 20, 'mandatory': [],
                'withdrawn': [], 'rollback_to': [], 'notes': manifest.NOTES + tag,
                'packages': [{'platform': 'linux64', 'file': LINUX, 'size': len(archive), 'sha256': hashlib.sha256(archive).hexdigest(), 'binaries': {}}]}
        data.update(fields)
        if change:
            change(data)
        raw = json.dumps(data).encode()
        text = manifest.signed_text(raw, data)
        signatures = [{'name': 'a signer', 'address': address(key), 'signature': sign(key, text)} for key in keys]
        self.files[tag, manifest.MANIFEST] = raw
        self.files[tag, manifest.SIGNATURES] = json.dumps({'schema': 1, 'signatures': signatures}).encode()
        self.files[tag, LINUX] = archive
        self.latest = tag


class Updater(unittest.TestCase):
    def setUp(self):
        holder = tempfile.TemporaryDirectory()
        self.addCleanup(holder.cleanup)
        self.root = Path(holder.name)
        self.handover = self.root / 'handover'
        self.handover.mkdir()
        self.programs = self.root / 'bin'
        self.programs.mkdir()
        self.signers = self.root / 'signers.json'
        trusted = {name: {'owner': [], 'others': []} for name in manifest.P2PKH_VERSION}
        trusted['main'] = {'owner': [address(OWNER)], 'others': [address(SECOND)]}
        self.signers.write_text(json.dumps(trusted), encoding='utf-8')
        self.site = FakeSite()

    def write_config(self, **changes):
        values = {'network': 'main', 'unit': 'defcond.service', 'programs': str(self.programs), **changes}
        path = self.root / 'updater.conf'
        path.write_text('[updater]\n' + ''.join(f'{k} = {v}\n' for k, v in values.items() if v is not None), encoding='utf-8')
        return path

    def script(self, path, body):
        path.write_text('#!/bin/sh\n' + body, encoding='utf-8')
        path.chmod(0o755)
        return path


class Fetch(Updater):
    def look(self):
        return updater_fetch.look(self.handover, 'main', self.signers, self.site)

    def seen(self):
        """The version that was handed over, with good signatures, or None."""
        if not (self.handover / common.SEEN).exists():
            return None
        common.unfold(self.handover / common.SEEN, self.root)
        return manifest.verify_manifest(self.root, 'main', self.signers)[0]['version']

    def test_the_newest_release(self):
        self.assertIsNone(self.look())  # nothing signed is published yet
        self.assertEqual(list(self.handover.iterdir()), [])
        self.site.publish('23.1.2')
        self.assertEqual((self.look(), self.seen()), ('23.1.2', '23.1.2'))
        self.assertEqual([p.name for p in self.handover.iterdir()], [common.SEEN])
        self.assertEqual(self.site.asked[1:], [manifest.MANIFEST, manifest.SIGNATURES])  # and nothing else

    def test_what_is_not_signed_is_not_handed_over(self):
        def network(data):
            data['network'] = 'devnet'

        for fields, reason in (({'keys': (OWNER,)}, "a second signer's signature is missing"), ({'keys': (SECOND,)}, "the owner's signature is missing"),
                               ({'keys': (OWNER, STRANGER)}, "a second signer's signature is missing"), ({'change': network}, 'not for main'),
                               ({'change': lambda data: data.update(more=1)}, 'the keys are not the expected ones')):
            self.site.publish('23.1.2', **fields)
            with self.subTest(reason=reason), self.assertRaisesRegex(manifest.BadRelease, reason):
                self.look()
            self.assertEqual(list(self.handover.iterdir()), [])
        self.site.publish('23.1.2')
        self.site.files['v23.1.2', manifest.SIGNATURES] = None
        with self.assertRaisesRegex(common.UpdaterError, 'release.signatures.json: not on the server'):
            self.look()
        self.site.publish('23.1.2', change=lambda data: data['packages'][0].update(binaries={f'x{i}': 'ab' * 32 for i in range(3000)}))
        with self.assertRaisesRegex(common.UpdaterError, 'more than the 204800 bytes it may have'):
            self.look()
        self.assertEqual(list(self.handover.iterdir()), [])

    def check(self):
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            found = updater_fetch.check(common.Config(self.write_config()), self.handover, self.signers, self.site)
        self.assertEqual(json.loads((self.handover / common.RESULT).read_text(encoding='utf-8')), dict(zip(('version', 'error'), found)))
        return (*found, out.getvalue())

    def test_what_a_check_found(self):
        self.assertEqual(self.check(), (None, None, 'The newest release has no release.json.\n'))
        self.site.publish('23.1.2')
        self.assertEqual(self.check(), ('23.1.2', None, 'v23.1.2 is the newest release, and its signatures are good.\n'))
        self.site.publish('23.1.3', keys=(OWNER,))
        reason = "a second signer's signature is missing"
        self.assertEqual(self.check(), (None, reason, f'The check failed: {reason}\n'))
        with mock.patch.object(updater_fetch, 'look', side_effect=OSError(28, 'No space\x1b[2J left')):
            self.assertEqual(self.check(), (None, '[Errno 28] No space [2J left', 'The check failed: [Errno 28] No space [2J left\n'))

    def test_files_from_a_directory(self):
        self.site.publish('23.1.2')
        for (_, name), content in self.site.files.items():
            (self.root / name).write_bytes(content)
        self.site = updater_fetch.Files(self.root)
        self.assertEqual(self.look(), '23.1.2')
        self.site.get(LINUX, self.root / 'x', 5)
        self.assertEqual((self.root / 'x').read_bytes(), b'linux')
        with self.assertRaisesRegex(common.UpdaterError, 'more than the 4 bytes'):
            self.site.get(LINUX, self.root / 'y', 4)
        self.assertFalse((self.root / 'y').exists())
        with self.assertRaisesRegex(updater_fetch.NotThere, 'z: not in '):
            self.site.get('z', self.root / 'z', 1)


class Server(Updater):
    """updater_fetch.Site, with answers in the place of a server's."""

    def get(self, answer, limit=10, deadline=100):
        site = updater_fetch.Site(deadline)
        path = self.root / 'file'
        path.unlink() if path.exists() else None
        with mock.patch.object(site.opener, 'open', side_effect=answer) as opened:
            site.get('a', path, limit)
        self.assertEqual(opened.call_args, mock.call('https://github.com/defcon-project/defcon/releases/latest/download/a', timeout=60))
        return path.read_bytes()

    def test_answers(self):
        self.assertEqual(self.get([io.BytesIO(b'0123456789')]), b'0123456789')
        answer = mock.MagicMock(read1=mock.Mock(side_effect=[b'0123', b'456789', b'a']), __enter__=lambda s: s, __exit__=lambda *a: None)
        with self.assertRaisesRegex(common.UpdaterError, 'more than the 10 bytes'):
            self.get([answer])
        self.assertEqual([c[0][0] for c in answer.read1.call_args_list], [11, 7, 1])  # no more is asked for than what shows that it is too much
        self.assertEqual((self.root / 'file').read_bytes(), b'0123456789')
        self.assertEqual(self.get([mock.MagicMock(read1=mock.Mock(side_effect=[b'01', b'23', b'']), length=0, __enter__=lambda s: s)]), b'0123')
        cases = ((io.BytesIO(b'0123456789a'), 100, common.UpdaterError, 'more than the 10 bytes'),
                 (io.BytesIO(b'0'), -1, common.UpdaterError, 'takes too long'),
                 (mock.MagicMock(read1=mock.Mock(side_effect=[b'01', b'']), length=8, __enter__=lambda s: s, __exit__=lambda *a: None), 100, common.UpdaterError, 'ended early'),
                 (urllib.error.HTTPError('', 404, 'Not Found', {}, None), 100, updater_fetch.NotThere, 'not on the server'),
                 (urllib.error.HTTPError('', 503, 'Unavailable', {}, None), 100, common.UpdaterError, 'the server answers 503'),
                 (urllib.error.URLError('no\x1b[2J route'), 100, common.UpdaterError, r'a: <urlopen error no \[2J route>'),
                 (updater_fetch.http.client.BadStatusLine('x'), 100, common.UpdaterError, 'a: '))
        for answer, deadline, error, reason in cases:
            with self.subTest(reason=reason), self.assertRaisesRegex(error, reason):
                self.get([answer], deadline=deadline)

    def test_only_https(self):
        handlers = updater_fetch.Site(1).opener.handlers
        self.assertEqual(len([h for h in handlers if isinstance(h, updater_fetch.HttpsOnly)]), 1)
        [context] = [h._context for h in handlers if isinstance(h, updater_fetch.urllib.request.HTTPSHandler)]
        self.assertEqual((context.verify_mode, context.check_hostname), (updater_fetch.ssl.CERT_REQUIRED, True))
        handler = updater_fetch.HttpsOnly()
        request = updater_fetch.urllib.request.Request('https://example.org/a')
        self.assertEqual(handler.redirect_request(request, None, 302, 'Found', {}, 'https://example.org/b').full_url, 'https://example.org/b')
        with self.assertRaisesRegex(common.UpdaterError, 'without https'):
            handler.redirect_request(request, None, 302, 'Found', {}, 'http://example.org/b')
        for code in (301, 302, 303, 307):  # what comes with a redirect is not read: it could be endless
            answer = mock.Mock()
            read = answer.read
            handler.parent = mock.Mock(open=mock.Mock(return_value='the next answer'))
            request.timeout = 60
            self.assertEqual(getattr(handler, f'http_error_{code}')(request, answer, code, 'Found', {'location': 'https://example.org/c'}), 'the next answer')
            read.assert_not_called()
            answer.close.assert_called_once_with()
            self.assertEqual(handler.parent.open.call_args[0][0].full_url, 'https://example.org/c')

    def test_the_environment_does_not_count(self):
        with mock.patch.dict(os.environ, {'https_proxy': 'http://proxy.example:1', 'SSLKEYLOGFILE': str(self.root / 'keys')}):
            site = updater_fetch.Site(1)
            self.assertNotIn('SSLKEYLOGFILE', os.environ)
        self.assertFalse([h for h in site.opener.handlers if isinstance(h, updater_fetch.urllib.request.ProxyHandler) and h.proxies])
        self.assertFalse((self.root / 'keys').exists())


class Common(Updater):
    def test_config(self):
        config = common.Config(self.write_config())
        self.assertEqual((config.network, config.unit, config.programs, config.hook), ('main', 'defcond.service', str(self.programs), None))
        self.assertIsNone(common.Config(self.write_config(programs=None)).programs)
        for changes, reason in (({'network': 'other'}, 'is not known'), ({'unit': 'defcond'}, 'is not a service'), ({'unit': '-x.service'}, 'is not a service'),
                                ({'unit': '../x.service'}, 'is not a service'), ({'programs': 'bin'}, 'a full one'), ({'hook': 'hook'}, 'a full one'),
                                ({'network': None}, 'network')):
            with self.subTest(changes=changes), self.assertRaisesRegex(common.UpdaterError, reason):
                common.Config(self.write_config(**changes))
        with self.assertRaisesRegex(common.UpdaterError, 'nowhere'):
            common.Config(self.root / 'nowhere')

    def test_programs_that_are_started(self):
        program = self.script(self.root / 'program', 'test -t 0 || echo "no terminal"; pwd; env | sort; echo to stderr >&2; exit 3\n')
        with mock.patch.dict(os.environ, {'PYTHONPATH': 'x', 'LD_PRELOAD_X': 'x'}):
            status, said = common.run([program])
        self.assertEqual(status, 3)
        self.assertEqual(said.splitlines()[:2], ['no terminal', '/'])
        self.assertEqual({line.partition('=')[0] for line in said.splitlines() if '=' in line} - {'PWD', 'OLDPWD', '_', 'SHLVL'}, {'HOME', 'LC_ALL', 'PATH'})
        self.assertIn('to stderr', said)
        self.assertEqual(common.run([self.script(self.root / 'much', 'head -c 300000 /dev/zero | tr "\\0" x; exit 4\n')]), (4, 'x' * 65536))
        slow = self.script(self.root / 'slow', f'sleep 9 & echo $! > {self.root}/pid; wait\n')
        silent = self.script(self.root / 'silent', 'exec > /dev/null 2>&1; sleep 9\n')
        endless = self.script(self.root / 'endless', 'yes\n')
        for command in (slow, silent, endless):
            begun = time.monotonic()
            with self.assertRaisesRegex(common.UpdaterError, 'it did not end within 0.5 seconds'):
                common.run([command], timeout=0.5)
            self.assertLess(time.monotonic() - begun, 5)
        always = mock.MagicMock()
        always.__enter__.return_value.select.return_value = [1]  # there is always something to read
        with mock.patch.object(common.selectors, 'DefaultSelector', return_value=always), self.assertRaisesRegex(common.UpdaterError, 'within 0.5 seconds'):
            common.run([endless], timeout=0.5)
        with mock.patch.object(common.selectors, 'DefaultSelector', side_effect=OSError(24, 'Too many open files')), self.assertRaisesRegex(common.UpdaterError, 'Too many open files'):
            common.run([slow])
        started = Path('/proc') / (self.root / 'pid').read_text(encoding='utf-8').strip() / 'stat'
        self.assertTrue(not started.exists() or started.read_text(encoding='utf-8').split()[2] == 'Z')  # what it has started is gone as well
        self.assertEqual(common.run([sys.executable, '-c', 'import os; print(os.getsid(0) == os.getpid())']), (0, 'True\n'))  # cut off from the terminal
        with mock.patch.object(os, 'geteuid', return_value=0), self.assertRaisesRegex(common.UpdaterError, 'there is no user no-such-user'):
            common.run([program], 'no-such-user')

    def test_programs_that_root_starts_as_somebody_else(self):
        steps = mock.Mock()
        me = pwd.getpwuid(os.getuid())
        with mock.patch.object(os, 'geteuid', return_value=0), mock.patch.object(subprocess, 'Popen', side_effect=OSError('not now')) as started:
            for user in (me.pw_name, None):
                with self.assertRaisesRegex(common.UpdaterError, 'x: not now'):
                    common.run(['x'], user)
            become = started.call_args_list[0][1]['preexec_fn']
            self.assertIsNone(started.call_args_list[1][1]['preexec_fn'])
        with mock.patch.object(os, 'setgroups', steps.setgroups), mock.patch.object(os, 'setgid', steps.setgid), mock.patch.object(os, 'setuid', steps.setuid):
            become()
        self.assertEqual(steps.mock_calls, [mock.call.setgroups([]), mock.call.setgid(me.pw_gid), mock.call.setuid(me.pw_uid)])

    def test_the_file_with_the_manifest_and_its_signatures(self):
        path = self.root / 'pair'
        good = {name: f'"{name} \u00e9"\r\n' for name in common.PAIR}
        path.write_text(json.dumps(good), encoding='utf-8')
        common.unfold(path, self.root)
        self.assertEqual([(self.root / name).read_bytes() for name in common.PAIR], [good[name].encode() for name in common.PAIR])
        for bad in ([], {}, {**good, 'more': 'x'}, {**good, common.PAIR[0]: 1}, {**good, common.PAIR[1]: '\ud800'}, {common.PAIR[0]: 'x', '../x': 'x'}):
            path.write_text(json.dumps(bad), encoding='utf-8')
            with self.subTest(bad=bad), self.assertRaisesRegex(common.UpdaterError, 'pair: not a manifest with its signatures'):
                common.unfold(path, self.root)

    def test_texts_from_elsewhere(self):
        self.assertEqual(common.plain('a\x1b[2J\r\nb\u202e  c'), 'a [2J b c')
        self.assertEqual(common.plain('x' * 1000), 'x' * 300 + '...')


if __name__ == '__main__':
    unittest.main()
