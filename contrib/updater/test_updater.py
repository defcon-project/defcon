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
import types
import unittest
from unittest import mock
import urllib.error

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(1, str(HERE.parent / 'release-manifest'))
import defcon_updater  # noqa: E402
import updater_common as common  # noqa: E402
import updater_fetch  # noqa: E402
import updater_node  # noqa: E402
from test_release_manifest import OWNER, SECOND, STRANGER, address, sign  # noqa: E402
from updater_common import manifest  # noqa: E402

LINUX = 'defcon-linux.tgz'


class FakeSite:
    """The releases as a server has them: the files by tag, and the tag of the newest one."""

    def __init__(self):
        self.files, self.latest, self.asked = {}, None, []  # a content of None: not there

    def get(self, name, path, limit, tag=None):
        self.asked.append(name if tag is None else f'{tag}/{name}')
        content = self.files.get((tag or self.latest, name))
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
        self.root_state, self.memory = self.root / 'root-state', self.root / 'memory'
        self.root_state.mkdir()
        self.memory.mkdir()
        # the tests may run as root, without the user of the updater
        for name, value in (('USER', pwd.getpwuid(os.getuid()).pw_name), ('ROOT_STATE', self.root_state)):
            patch = mock.patch.object(common, name, value)
            patch.start()
            self.addCleanup(patch.stop)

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
        moved = []
        with mock.patch.object(Path, 'replace', autospec=True, side_effect=lambda a, b, real=Path.replace: moved.append((a.parent.parent, b)) or real(a, b)):
            self.assertEqual((self.look(), self.seen()), ('23.1.2', '23.1.2'))
        self.assertEqual(moved, [(self.handover, self.handover / common.SEEN)])  # within the directory: /tmp is another disk for the service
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
        with self.assertRaisesRegex(common.UpdaterError, 'release.json: more than the 204800 bytes it may have'):
            self.look()
        self.site.publish('23.1.2')
        self.site.files['v23.1.2', manifest.SIGNATURES] += b' ' * 204800
        with self.assertRaisesRegex(common.UpdaterError, 'release.signatures.json: more than the 204800 bytes it may have'):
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

    def get(self, answer, limit=10, deadline=100, tag=None):
        site = updater_fetch.Site(deadline)
        path = self.root / 'file'
        path.unlink() if path.exists() else None
        with mock.patch.object(site.opener, 'open', side_effect=answer) as opened:
            site.get('a', path, limit, tag)
        where = f'download/{tag}' if tag else 'latest/download'
        self.assertEqual(opened.call_args, mock.call(f'https://github.com/defcon-project/defcon/releases/{where}/a', timeout=60))
        return path.read_bytes()

    def test_answers(self):
        self.assertEqual(self.get([io.BytesIO(b'0123456789')]), b'0123456789')
        self.assertEqual(self.get([io.BytesIO(b'0123456789')], tag='v23.1.2'), b'0123456789')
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
                 (urllib.error.HTTPError('', 404, 'Not Found', {}, None), -1, common.UpdaterError, 'takes too long'),
                 (urllib.error.HTTPError('', 503, 'Unavailable', {}, None), 100, common.UpdaterError, 'the server answers 503'),
                 (urllib.error.HTTPError('', 403, 'Forbidden', {}, None), 100, common.UpdaterError, 'the server answers 403'),
                 (urllib.error.HTTPError('', 429, 'Too Many Requests', {}, None), 100, common.UpdaterError, 'the server answers 429'),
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
        for code in (301, 302, 303, 307, 308):  # what comes with a redirect is not read: it could be endless
            answer = mock.Mock()
            read = answer.read
            if code == 308 and sys.version_info < (3, 11):
                continue  # Python does not follow this one yet
            handler.parent = mock.Mock(open=mock.Mock(return_value='the next answer'))
            request = updater_fetch.urllib.request.Request('https://example.org/a')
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


class Download(Updater):
    """The files of a release that is to be installed."""

    def setUp(self):
        super().setUp()
        self.state = self.root / 'state'
        self.state.mkdir()

    def download(self):
        """The exit status, what it says, and the files that are there afterwards."""
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            status = updater_fetch.download(common.Config(self.write_config()), self.state, self.signers, self.site)
        said = json.loads((self.state / common.RESULT).read_text(encoding='utf-8'))
        self.assertEqual((set(said), out.getvalue()), ({'text'}, said['text'] + '\n'))
        self.assertLessEqual({p.name for p in self.state.iterdir()}, {common.RELEASE, common.RESULT})
        release = self.state / common.RELEASE
        return status, said['text'], {p.name: p.read_bytes() for p in release.iterdir()} if release.exists() else None

    def files(self, version):
        return {name: content for (tag, name), content in self.site.files.items() if tag == 'v' + version}

    def test_the_files_of_the_newest_release(self):
        self.site.publish('23.1.2')
        self.assertEqual(self.download(), (0, 'v23.1.2 is downloaded, and its signatures and hashes are good.', self.files('23.1.2')))
        self.assertEqual(self.site.asked, [*common.PAIR, f'v23.1.2/{LINUX}'])  # the archive by its tag: another release may be the newest by then
        self.site.asked.clear()
        self.assertEqual(self.download()[:2], (0, 'v23.1.2 is here already, and its signatures and hashes are good.'))
        self.assertEqual(self.site.asked, [*common.PAIR])
        for damage in (lambda path: path.write_bytes(b'linuX'), Path.unlink):
            damage(self.state / common.RELEASE / LINUX)
            self.assertEqual(self.download(), (0, 'v23.1.2 is downloaded, and its signatures and hashes are good.', self.files('23.1.2')))
        self.site.publish('23.1.3', archive=b'a newer one')
        self.assertEqual(self.download()[2], self.files('23.1.3'))

    def test_what_fails(self):
        self.site.publish('23.1.2')
        self.download()
        older = self.files('23.1.2')
        self.site.publish('23.1.3', keys=(OWNER,))
        self.assertEqual(self.download(), (1, "the download failed: a second signer's signature is missing", older))
        self.site.publish('23.1.3', change=lambda data: data['packages'][0].update(platform='win64'))
        self.assertEqual(self.download(), (1, 'the download failed: v23.1.3 has no package for linux64', older))
        self.site.latest = 'v23.1.4'
        self.assertEqual(self.download(), (1, 'the download failed: release.json: not on the server', older))
        for archive, reason in ((b'linuX', 'not the file of the release'), (b'linu', 'not the file of the release'), (b'linux+', 'more than the 5 bytes it may have'), (None, 'not on the server')):
            self.site.publish('23.1.3')
            self.site.files['v23.1.3', LINUX] = archive
            status, said, files = self.download()
            with self.subTest(archive=archive):
                self.assertEqual((status, files), (1, None))  # nothing that is not checked, and nothing old any more
                self.assertIn(reason, said)
        (self.state / 'new').mkdir()  # of a download that was killed
        (self.state / 'new' / LINUX).write_bytes(b'l')
        self.site.publish('23.1.3')
        self.assertEqual(self.download()[2], self.files('23.1.3'))

    def node(self, options=(), network='main'):
        """The service of a node with these options, whose home is a directory of the test."""
        unit = types.SimpleNamespace(name='x.service', network=network, user=None, groups=(), home=str(self.root), programs=self.programs, options=list(options))
        unit.run = lambda *args, **kwargs: updater_node.Unit.run(unit, *args, **kwargs)
        unit.settings = lambda: updater_node.Settings(unit)
        return unit

    def test_the_settings_of_the_node(self):
        """By the rules of the node itself: of the options the last one counts, of the lines in the files the first."""
        base = self.root / '.defcon'
        base.mkdir()
        conf, saved = base / 'defcon.conf', base / 'settings.json'
        self.assertEqual((self.node().settings().lines, self.node().settings().data, self.node().settings().network), ([], base, 'main'))
        for options, text, value in (([], 'x=1\nx=2', '1'), (['-x=1', '--x=2'], 'x=3', '2'), (['-x'], '', ''), (['-nox'], 'x=1', False), (['-nox=0'], '', '1'), ([], 'x=1\nnox=1', False), ([], 'x=1\nnox=\nx=2\nx=3', '2'),
                                     ([], 'x=1\n[main]\nx=2 # why', '2'), ([], 'x=1\nmain.x = 2', '2'), ([], '[test]\nx=1\n[ main]\nx=2', None), ([], 'test.x=1\n#x=1\n\nxx=1', None), ([], '[main]\nnox=1\n[test]\nx=1', False), (['-x=1'], '[main]\nx=2', '1'), ([], 'x=a=b', 'a=b'),
                                     ([], '[test]\nx=1\n[]\ntestnet=1', '1'), (['-regtest', '-notestnet'], 'x=1\ntest.x=2\nregtest.x=3', '3'), (['-devnet=a'], 'x=1\n[devnet]\nx=2', '2'), (['-chain=test'], 'x=1\n[test]\nx=2', '2'),
                                     ([], 'x=1\ntest.x=2\ntestnet=1\ntestnet=0', '1')):
            conf.write_text(text + '\n', encoding='utf-8')
            with self.subTest(options=options, text=text):
                self.assertEqual(self.node(options).settings().get('x')[0], value)
        conf.write_text('x=2\n[main]\nx=3\n', encoding='utf-8')
        for said, options, value in (('{"x": 1}', [], '1'), ('{"x": true, "wallet": ["w"]}', [], '1'), ('{"x": false}', [], False), ('{"x": null, "nox": true}', [], None), ('{"nox": true}', [], '3'), ('{"x": ["5", 6]}', ['-x=4'], '4'), ('{"y": {"x": 1, "x": 2}, "x": 3}', [], '3'), ('', [], '3'), ('{"x": 1}', ['-x=4'], '4'), ('{"x": 1}', ['-nosettings'], '3')):  # what the node has saved itself
            saved.write_text(said, encoding='utf-8')
            with self.subTest(said=said, options=options):
                self.assertEqual(self.node(options).settings().get('x')[0], value)
        saved.unlink()
        self.assertEqual([(updater_node.is_on(value), updater_node.number(value or '')) for value in (None, False, '', '1', '0', '-1', '+2x', 'yes', '007', '2147483648', '9' * 5000, '0' * 5000 + '1', '-007')],
                         [(False, 0), (False, 0), (True, 0), (True, 1), (False, 0), (True, -1), (True, 2), (False, 0), (True, 7), (False, 0), (False, 0), (True, 1), (True, -7)])
        conf.write_text('', encoding='utf-8')
        self.assertEqual([updater_node.reserve(self.node([f'-dbcache={size}']).settings()) >> 20 for size in ('400', '-5', 'x', '100000')] + [updater_node.reserve(self.node().settings()) >> 20], [1824, 1032, 1032, 1024 + 2 * 16384, 1624])  # not less than 4, nor more than 16384, and 300 if it is not said
        # files that are included, and those which the node needs
        other, moved, late = self.root / 'other.conf', self.root / 'moved', self.root / 'late.conf'
        moved.mkdir()
        (moved / 'more.conf').write_text('x=moved\nincludeconf=even-more.conf\n', encoding='utf-8')
        (base / 'more.conf').write_text('x=base\n', encoding='utf-8')
        late.write_text(f'datadir={moved}\n', encoding='utf-8')
        for path, options, text, value in ((conf, [], f'includeconf=more.conf\ndatadir={moved}\n', 'base'), (conf, ['-conf=defcon.conf'], f'includeconf=more.conf\ndatadir={moved}\n', 'base'),
                                           (other, [f'-conf={other}'], f'includeconf=more.conf\ndatadir={moved}\n', 'moved'), (other, [f'-conf={other}'], f'includeconf={late}\nincludeconf=more.conf\n', 'moved'),
                                           (other, [f'-conf={other}'], f'includeconf=more.conf\n[main]\ndatadir={moved}\n', 'base')):  # all of them are where the first one was looked for that has no full path
            path.write_text(text, encoding='utf-8')
            with self.subTest(options=options, text=text):
                self.assertEqual((self.node(options).settings().get('x')[0], self.node(options).settings().data), (value, moved))
                self.assertIsNone(self.node([*options, '-noincludeconf']).settings().get('x')[0])
        late.write_text('testnet=1\n', encoding='utf-8')
        conf.write_text(f'includeconf={late}\n[test]\nincludeconf=nowhere.conf\ndatadir={moved}\n', encoding='utf-8')
        self.assertEqual((self.node().settings().network, self.node().settings().own), ('test', moved / 'testnet3'))  # which one it is comes too late for that file
        (base / 'more.conf').unlink()
        for text, options, reason in (('includeconf=more.conf', [], 'more.conf: No such file'), ('', ['-conf=none.conf'], 'none.conf: No such file'), ('datadir=here', [], 'no full path in "datadir=here" in .*defcon.conf'), ('', ['-datadir=here'], 'no full path in "-datadir=here" in x.service'),
                                      ('#' * 65536, [], 'defcon.conf: /bin/cat: it prints more than 64 KiB'), ('reindex', [], 'would not start again, because it does not take the line "reindex..." in .*defcon.conf$'), ('-x=1', [], 'the line "-x..." in '), ('rpcpassword secret', [], 'the line "rpcpassword..." in '), ('main.rpcpassword=a#b', [], 'the line "main.rpcpassword..." in '),
                                      ('testnet=1\nregtest=1', [], 'do not name one network, but regtest and test'), ('testnet=1', ['-chain=main'], 'but test and main'), ('chain=devnet', [], 'but devnet'), ('chain=other', [], 'but other'), ('devnet=a', ['-devnet=a'], 'name more than one devnet'),
                                      ('[test]\nchain=main', ['-testnet'], 'but test and main')):
            conf.write_text(text + '\n', encoding='utf-8')
            with self.subTest(text=text[:30], options=options), self.assertRaisesRegex(common.UpdaterError, reason):
                self.node(options).settings()
        conf.write_text('', encoding='utf-8')
        for text, reason in (('[1]', f'because of {saved}: '), ('{"x": 1, "x": 2}', f'because of {saved}: '), ('{"x": ["5"]}', f'because "x" in {saved} is a list'), ('{"x": []}', f'because "x" in {saved} is a list')):
            saved.write_text(text, encoding='utf-8')
            with self.subTest(text=text), self.assertRaisesRegex(common.UpdaterError, f'would not start again, {reason}'):
                self.node().settings().get('x')
        saved.unlink()
        mine = self.root / 'mine.json'
        for text, reason in (('{"x": true}', None), ('{', 'would not start again, because of .*/mine.json: ')):  # it can be another file
            mine.write_text(text, encoding='utf-8')
            with self.subTest(text=text), self.assertRaisesRegex(common.UpdaterError, reason) if reason else contextlib.nullcontext():
                self.assertEqual(self.node([f'-settings={self.root}/none/../mine.json']).settings().get('x'), ('1', f'"x" in {mine}'))
        late.write_text('nodevnet=1\ndevnet=b\n', encoding='utf-8')
        conf.write_text(f'devnet=a\ndevnet=b\nincludeconf={late}\n', encoding='utf-8')
        self.assertEqual(self.node().settings().own, base / 'devnet-b')  # what is there after a "no..." in the last file is one
        self.assertEqual(self.node([f'-datadir={self.root}/none/../moved/']).settings().data, moved)
        unit = self.node()
        unit.home = 'srv/node'
        with self.assertRaisesRegex(common.UpdaterError, 'no full path in the HOME of x.service, '):
            unit.settings()

    def test_values_that_can_be_there_more_than_once(self):
        """Where the node reads a list. It is strange about a "no...", as the node is."""
        base = self.root / '.defcon'
        base.mkdir()
        for options, saved, text, values in ((['-x=1', '-x=2'], '{"x": ["3", "4"]}', 'x=5\n[main]\nx=6', ['1', '2', '3', '4', '6', '5']), (['-x=1', '-nox', '-x=2'], '{"x": "3"}', 'x=5', ['2', '5']), (['-x=1', '-nox'], '{"x": "3"}', 'x=5', []),
                                             ([], '{}', 'x=1\nnox=1\nx=2\n[main]\nnox=1', []), ([], '{}', 'x=1\n[main]\nx=0\nnox=1\nx=2', ['2', '1'])):
            (base / 'settings.json').write_text(saved, encoding='utf-8')
            (base / 'defcon.conf').write_text(text + '\n', encoding='utf-8')
            with self.subTest(options=options, text=text):
                self.assertEqual(self.node(options).settings().every('x'), values)

    def test_how_the_node_is_asked(self):
        """defcon-cli gets nothing from the files of the node but how to log in: from one it could take orders, and it writes one if there is none."""
        base = self.root / '.defcon'
        base.mkdir()
        conf = base / 'defcon.conf'
        always, here = [self.programs / 'defcon-cli', '-conf=/dev/null', '-rpcclienttimeout=20'], '-rpcconnect=127.0.0.1'
        for options, text, command, places, password in (([], '', [f'-rpccookiefile={base}/.cookie'], [here], None), (['-rpcport=9'], 'rpcport=8\nrpccookiefile=/run/c\ngenerate=1\nrpcconnect=10.0.0.1\nrpcbind=10.0.0.1', ['-rpccookiefile=/run/c'], [here, '-rpcport=9'], None),
                                                         ([], 'rpcuser=me\nrpcpassword=a "b" $c\nrpcport=7', [f'-rpccookiefile={base}/.cookie', '-rpcuser=me', '-stdinrpcpass'], [here, '-rpcport=7'], 'a "b" $c'), (['-testnet'], 'rpcport=7\n[test]\nrpccookiefile=c', ['-testnet', f'-rpccookiefile={base}/testnet3/c'], [here], None),
                                                         ([], 'regtest=1\nregtest.rpcport=7', ['-regtest', f'-rpccookiefile={base}/regtest/.cookie'], [here, '-rpcport=7'], None), ([], 'devnet=a\n[devnet]\nrpcport=7', ['-devnet=a', f'-rpccookiefile={base}/devnet-a/.cookie'], [here, '-rpcport=7'], None),
                                                         (['-devnet'], '', ['-devnet=', f'-rpccookiefile={base}/devnet/.cookie'], [here], None)):
            conf.write_text(text + '\n', encoding='utf-8')
            with self.subTest(options=options, text=text):
                node = updater_node.Node(self.node(options))
                self.assertEqual((node.command, node.places, node.password), ([*always, *command], [places], password))
        for binds, port, places in ((['10.0.0.1'], '7', [['-rpcconnect=10.0.0.1', '-rpcport=7']]), (['10.0.0.1:9', '10.0.0.2'], '7', [['-rpcconnect=10.0.0.1', '-rpcport=9'], ['-rpcconnect=10.0.0.2', '-rpcport=7']]),
                                    (['10.0.0.1', '127.0.0.2:9'], '', [['-rpcconnect=127.0.0.2', '-rpcport=9'], ['-rpcconnect=10.0.0.1']]), (['0.0.0.0:9'], '', [[here, '-rpcport=9']]), (['::'], '7', [['-rpcconnect=[::1]', '-rpcport=7']]),
                                    (['[fd00::1]:9'], '', [['-rpcconnect=[fd00::1]', '-rpcport=9']]), (['fd00::1'], '', [['-rpcconnect=[fd00::1]']]), (['localhost'], '', [['-rpcconnect=localhost']])):  # where it listens
            conf.write_text('rpcallowip=10.0.0.0/8\n' + (f'rpcport={port}\n' if port else '') + ''.join(f'rpcbind={bind}\n' for bind in binds), encoding='utf-8')
            with self.subTest(binds=binds, port=port):
                self.assertEqual(updater_node.Node(self.node()).places, places)
        conf.write_text('rpcallowip=127.0.0.1\nrpcbind=[::1]\nrpcbind=127.0.0.1\n', encoding='utf-8')  # and the node goes on if it cannot listen at one of them
        self.script(self.programs / 'defcon-cli', 'case "$*" in *::1*) echo "error: Could not connect to the server ::1:9998"; exit 1;; esac\necho "{}"\n')
        node = updater_node.Node(self.node())
        self.assertEqual((node.ask('mnsync', 'status'), node.places[0]), ({}, [here]))
        self.script(self.programs / 'defcon-cli', 'case "$*" in *::1*) echo "{}"; exit 0;; esac\necho "error: Could not connect to the server"; exit 1\n')
        with self.assertRaises(updater_node.Silent):  # it has answered, and the one at the next address may be another node
            node.ask('masternode', 'status')
        conf.write_text('rpcbind=127.0.0.2\n', encoding='utf-8')
        (base / 'settings.json').write_text('{"rpcallowip": ["127.0.0.1"]}', encoding='utf-8')
        self.assertEqual(updater_node.Node(self.node()).places, [['-rpcconnect=127.0.0.2']])
        (base / 'settings.json').unlink()
        self.script(self.programs / 'defcon-cli', 'echo "error: Could not locate RPC credentials. ... Configuration file: (/dev/null)"; exit 1\n')
        with self.assertRaisesRegex(updater_node.Silent, f'^it wants a login, but its settings have no rpcpassword, and {base}/.cookie cannot be read$'):
            updater_node.Node(self.node()).ask('mnsync', 'status')
        self.script(self.programs / 'defcon-cli', 'read -r x; printf \'{"line": "%s", "question": "%s"}\' "$x" "$7 $8"\n')
        conf.write_text('rpcuser=me\nrpcpassword=it is $ecret\n', encoding='utf-8')
        self.assertEqual(updater_node.Node(self.node()).ask('mnsync', 'status'), {'line': 'it is $ecret', 'question': 'mnsync status'})  # nobody else can see it there
        conf.write_bytes(b'rpcuser=me\nrpcpassword=p\xe4ss\n')
        self.script(self.programs / 'defcon-cli', 'test "$(od -An -tx1 | tr -d " \\n")" = 70e473730a && echo "{}"\n')
        self.assertEqual(updater_node.Node(self.node()).ask('mnsync', 'status'), {})
        (base / 'settings.json').write_text('{"rpcpassword": "\\nx"}', encoding='utf-8')  # the first line of it is all that defcon-cli takes
        with self.assertRaisesRegex(common.UpdaterError, 'the rpcpassword of the node has a line break in it'):
            updater_node.Node(self.node())
        self.script(self.programs / 'defcon-cli', 'mkdir -p "$HOME/.defcon" 2> /dev/null && echo "{}"; exit 1\n')
        self.assertEqual(self.node().run([self.programs / 'defcon-cli']), (1, ''))  # whatever it falls back to, it can make nothing there
        self.assertEqual(self.node().run(['/bin/sh', '-c', 'echo "$HOME"']), (0, '/dev/null\n'))

    def test_what_a_node_says_in_parts(self):
        """A part of the answers counts, also if none comes after it."""
        answers = []
        settings = mock.Mock(places=1)
        with mock.patch.object(updater_node, 'Node', side_effect=lambda *_: mock.Mock(state=mock.Mock(side_effect=[answers.pop(0)]))), mock.patch.object(updater_node.time, 'sleep'):
            for answers, says in (([(9, None, 'READY'), updater_node.Silent('no'), updater_node.Silent('no')], (9, None, 'READY')), ([(9, None, None), (10, True, None)], (10, True, None)), ([updater_node.Silent('a'), updater_node.Silent('b'), updater_node.Silent('c')], 'c')):
                with self.subTest(says=says):
                    self.assertEqual(updater_node.ask_state(None, settings), says)
        (self.root / '.defcon').mkdir()
        self.script(self.programs / 'defcon-cli', 'case "$*" in *getblockchaininfo) echo \'{"chain": "main", "blocks": 9}\';; *) echo "{}";; esac\n')
        self.assertEqual(updater_node.Node(self.node()).state(), (9, None, 'None'))

    def test_the_room(self):
        """What is wanted on one disk counts together, and a directory that is not there does not count."""
        here, there = self.root / 'here', self.root / 'there'
        here.mkdir()
        there.mkdir()
        free, disks, real = {here: 30 << 20, there: 10 << 20}, {}, os.stat
        with mock.patch.object(shutil, 'disk_usage', side_effect=lambda path: mock.Mock(free=free[path])), \
             mock.patch.object(os, 'stat', side_effect=lambda path, **kwargs: mock.Mock(st_dev=disks[path]) if path in disks else real(path, **kwargs)):
            updater_node.check_rooms([(here, 10 << 20), (self.root / 'nowhere', 1 << 60), (here, 20 << 20)])
            with self.assertRaisesRegex(common.UpdaterError, f'too little room on the disk of {here}: 30 MiB are free, and 31 MiB have to be'):
                updater_node.check_rooms([(here, 10 << 20), (there, (20 << 20) + 1)])  # one disk
            disks.update({here: 1, there: 2})
            with self.assertRaisesRegex(common.UpdaterError, f'too little room on the disk of {there}: 10 MiB are free, and 11 MiB have to be'):
                updater_node.check_rooms([(here, 30 << 20), (there, (10 << 20) + 1)])

    def test_what_root_does_for_it(self):
        work = self.root_state / updater_node.WORK
        commands, ends = [], (0, '')

        def run(command, user=None, timeout=60):
            commands.append((command[0], user, timeout))
            if command[0] == '/bin/rm':
                return common.run(command, None, timeout)
            if ends[1] is not None:
                (self.state / common.RESULT).write_text(json.dumps({'text': ends[1]}), encoding='utf-8')
            return ends[0], 'Job failed.\nSee more.\n' if ends[0] else ''

        for ends, reason in (((0, 'fine'), None), ((1, 'the download failed: no\x1b route'), 'the download failed: no route. See "journalctl -u defcon-updater-download.service"'),
                             ((1, None), 'Job failed. See more.. See "journalctl')):
            shutil.rmtree(work, ignore_errors=True)
            work.mkdir()
            with self.subTest(ends=ends), mock.patch.object(updater_node, 'run', run):
                if reason is None:
                    updater_node.get_release(self.state, self.root_state, lambda text: None)
                else:
                    with self.assertRaises(common.UpdaterError) as caught:
                        updater_node.get_release(self.state, self.root_state, lambda text: None)
                    self.assertIn(reason, str(caught.exception))
        self.assertEqual(commands[:2], [('/bin/rm', updater_node.USER, 60), ('/usr/bin/systemctl', None, 3700)])  # nothing of an earlier time is taken for the answer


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
        path = self.write_config()
        path.write_bytes(b'# \xe9\n' + path.read_bytes())
        with self.assertRaisesRegex(common.UpdaterError, 'updater.conf: .*decode'):
            common.Config(path)

    def test_the_installed_version(self):
        with self.assertRaisesRegex(common.UpdaterError, 'defcond'):
            common.installed_version(self.programs)
        daemon = self.programs / 'defcond'
        self.script(daemon, 'echo "DeFCoN version v23.1.1"; echo more; env >&2\n')
        self.assertEqual(common.installed_version(self.programs), '23.1.1')
        for body in ('echo "DeFCoN version v23.1.1-113-g60c5e424"', 'echo "DeFCoN version v23.1.1"; exit 1', 'echo "Dash Core version v23.1.1"', 'printf "\\033[2J"', ''):
            with self.subTest(body=body), self.assertRaisesRegex(common.UpdaterError, 'does not give the version of a release'):
                self.script(daemon, body + '\n')
                common.installed_version(self.programs)
        with mock.patch.object(common, 'run', return_value=(0, 'DeFCoN version v23.1.1\n')) as ran:
            common.installed_version(self.programs, 7)
        self.assertEqual(ran.call_args, mock.call([daemon, '-version'], common.USER, 7))
        self.assertTrue(common.newer('23.1.10', '23.1.9'))
        self.assertFalse(common.newer('23.1.9', '23.1.9'))

    def test_programs_where_the_updaters_user_cannot_go(self):
        daemon, program = self.programs / 'defcond', self.programs / 'defcond-23.1.1'
        self.script(program, 'echo "DeFCoN version v23.1.1"\n')
        daemon.symlink_to(program.name)
        around = self.root / 'around'
        around.symlink_to(self.programs)
        (self.root_state / 'ask-archive1').symlink_to(self.programs)  # of the operator, or of a run that was cut off: nothing of it goes
        (self.root_state / 'ask-archive2').mkdir()
        (self.root_state / 'ask-archive2' / 'notes').write_text('of the operator', encoding='utf-8')
        os.utime(self.root_state / 'ask-archive2', (0, 0))
        os.utime(self.programs, (0, 0))
        real, asked, theirs = common.run, [], ['ask-archive1', 'ask-archive2', 'notes']

        def left():
            return sorted(path.name for path in self.root_state.glob('**/*'))

        def run(command, user=None, timeout=60):
            path = Path(command[0])
            if path.parent in (self.programs, around):
                raise common.UpdaterError('no') from PermissionError(13, 'Permission denied')
            asked.append((path.parent.parent, user, path.stat().st_nlink, path.parent.stat().st_mode & 0o777, path.stat().st_mode & 0o777))
            return real(command, None, timeout)

        def version(directory=self.programs):
            with mock.patch.object(os, 'geteuid', return_value=0):
                return common.installed_version(directory)

        with mock.patch.object(common, 'run', run):
            with self.assertRaisesRegex(common.UpdaterError, 'no'):
                with mock.patch.object(os, 'geteuid', return_value=1000):
                    common.installed_version(self.programs)
            self.assertEqual(version(around), '23.1.1')
            self.assertEqual(left(), theirs)
            self.assertTrue(program.exists())
            for mode, seen in ((0o755, (2, 0o750, 0o755)), (0o700, (1, 0o750, 0o750))):  # a second name, or a copy, and never as root
                program.chmod(mode)
                self.assertEqual(version(), '23.1.1')
                self.assertEqual(asked[-1], (self.root_state, common.USER, *seen))
                self.assertEqual((program.stat().st_mode & 0o777, program.stat().st_nlink), (mode, 1))
            with mock.patch.object(os, 'link', side_effect=OSError(18, 'Invalid cross-device link')):
                program.chmod(0o755)
                self.assertEqual(version(), '23.1.1')
                self.assertEqual(asked[-1][2:], (1, 0o750, 0o750))
            for target in (program, self.programs / 'x' / '..' / program.name):
                daemon.unlink()
                daemon.symlink_to(target)
                if target == program:
                    self.assertEqual(version(), '23.1.1')
                    continue
                with self.assertRaisesRegex(common.UpdaterError, 'defcond is a link to .*: name that directory in .*, as "programs"'):
                    version()
            asked.clear()
            secret = self.programs / 'secret'  # of root, in a directory where the node's user can write
            secret.write_text('#!/bin/sh\n', encoding='utf-8')
            secret.chmod(0o600)
            for target, reason in ((secret.name, 'secret: not a program'), ('defcond', 'Too many levels of symbolic links'), ('/etc/shadow', 'is a link to /etc/shadow')):
                daemon.unlink()
                daemon.symlink_to(target)
                with self.assertRaisesRegex(common.UpdaterError, reason):
                    version()
            daemon.unlink()
            os.mkfifo(daemon)
            with self.assertRaisesRegex(common.UpdaterError, 'defcond: not a regular file'):
                version()
        self.assertEqual(asked, [])
        self.assertEqual(left(), theirs)

    def test_where_the_programs_are(self):
        config = common.Config(self.write_config(programs=None))
        start = 'ExecStart={{ path={} ; argv[]=x ; ignore_errors=no ; pid=0 }}\n'
        with mock.patch.object(common, 'run', return_value=(0, 'LoadState=loaded\n' + start.format('/opt/de f/defcond'))) as ran:
            self.assertEqual(common.node_programs(config, 9), Path('/opt/de f'))
        self.assertEqual(ran.call_args, mock.call(['/usr/bin/systemctl', 'show', '--property=LoadState', '--property=ExecStart', '--', 'defcond.service'], timeout=9))
        self.assertEqual(common.node_programs(common.Config(self.write_config())), self.programs)
        for status, said, reason in ((0, 'LoadState=not-found\nExecStart=\n', 'there is no service defcond.service here'),
                                     (0, 'LoadState=masked\nExecStart=\n', r'systemd cannot use the file of defcond.service \(masked\): see "systemctl status defcond.service"'),
                                     (1, 'Failed to connect to bus\n', 'systemctl show defcond.service: Failed to connect to bus'),
                                     (0, 'LoadState=loaded\nExecStart=\n', 'does not start defcond itself, with its full path, but nothing'),
                                     (0, 'LoadState=loaded\n' + start.format('/opt/start.sh'), 'but /opt/start.sh'),
                                     (0, 'LoadState=loaded\n' + start.format('/opt/start-defcond'), 'but /opt/start-defcond'),
                                     (0, 'LoadState=loaded\n' + start.format('defcond'), 'but defcond'),
                                     (0, 'LoadState=loaded\n' + start.format('/a/defcond') * 2, 'but /a/defcond, /a/defcond')):
            with self.subTest(said=said), mock.patch.object(common, 'run', return_value=(status, said)), self.assertRaisesRegex(common.UpdaterError, reason):
                common.node_programs(config)

    def test_files_of_somebody_else(self):
        theirs, copy = self.root / 'theirs', self.root / 'copy'
        theirs.mkdir()
        (theirs / 'file').write_bytes(b'0123456789')
        common.take(theirs, 'file', 10, copy)
        self.assertEqual(copy.read_bytes(), b'0123456789')
        (theirs / 'link').symlink_to(theirs / 'file')
        (theirs / 'directory').mkdir()
        os.mkfifo(theirs / 'pipe')
        (self.root / 'link').symlink_to(theirs)
        with self.assertRaisesRegex(common.UpdaterError, 'file: Not a directory'):
            common.take(self.root / 'link', 'file', 10, copy)
        for name, limit, reason in (('file', 9, 'too large'), ('link', 10, 'link: '), ('directory', 10, 'directory: '), ('pipe', 10, 'not a regular file'), ('none', 10, 'none: ')):
            copy.unlink() if copy.exists() else None
            with self.subTest(name=name), self.assertRaisesRegex((common.UpdaterError, OSError), reason):
                common.take(theirs, name, limit, copy)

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
        started = Path('/proc') / (self.root / 'pid').read_text(encoding='utf-8').strip() / 'stat'
        self.assertTrue(not started.exists() or started.read_text(encoding='utf-8').split()[2] == 'Z')  # what it has started is gone as well
        always = mock.MagicMock()
        always.__enter__.return_value.select.return_value = [1]  # there is always something to read
        with mock.patch.object(common.selectors, 'DefaultSelector', return_value=always), self.assertRaisesRegex(common.UpdaterError, 'within 0.5 seconds'):
            common.run([endless], timeout=0.5)
        with mock.patch.object(common.selectors, 'DefaultSelector', side_effect=OSError(24, 'Too many open files')), self.assertRaisesRegex(common.UpdaterError, 'Too many open files'):
            common.run([silent])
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


class Status(Updater):
    """What root writes down after a check, and what the operator reads."""

    def setUp(self):
        super().setUp()
        self.config = self.write_config()
        self.script(self.programs / 'defcond', 'echo "DeFCoN version v23.1.1"\n')
        self.book = defcon_updater.Summary('main', self.root_state)
        self.state = self.root / 'state'

    def once(self, now):
        """One run of the service: the question to the server, then what root does."""
        shutil.rmtree(self.handover)  # systemd makes a new one for each
        self.handover.mkdir()
        with contextlib.redirect_stdout(io.StringIO()):
            updater_fetch.check(common.Config(self.config), self.handover, self.signers, self.site)
        self.record(now)

    def record(self, now=2000, result='success'):
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            defcon_updater.record(common.Config(self.config), self.handover, self.book, self.signers, now, result, self.memory)
        error = self.known()['error']
        self.assertEqual(out.getvalue(), f'Root says: {error}\n' if error else '')  # for the journal
        self.assertEqual(list(self.memory.iterdir()), [])

    def known(self, now=1 << 40):
        return self.book.read(now)

    def lines(self, now=5000, installed='23.1.1'):
        return defcon_updater.attention(self.known(now), installed, now)

    def status(self, now=5000):
        return defcon_updater.status(common.Config(self.config), self.known(now), now)

    def login(self, now=5000):
        return defcon_updater.login(common.Config(self.config), self.known(now), now)

    def test_before_the_first_release(self):
        not_known = ['No check for new releases is known to have gone well. To see why: defcon-updater status']
        self.assertEqual(self.login(int(time.time())), not_known)
        self.record(result='exit-code')  # nothing is there to look at
        self.assertEqual(self.login(), not_known)
        (self.handover / common.RESULT).write_text('{"version": null, "error": " \\t"}', encoding='utf-8')
        self.record()  # a check that failed, without a reason that can be shown
        self.assertEqual((self.login(), self.known()['error']), (not_known, 'the check failed'))
        self.once(1000)
        self.assertEqual(self.login(), [])
        self.assertEqual(self.status(), [f'Installed:             23.1.1, in {self.programs}', 'Newest signed release: none yet', 'Last good check:       1970-01-01 00:16 UTC'])
        self.assertEqual([p.name for p in self.root_state.iterdir()], ['summary-main'])
        self.assertEqual(self.book.path.stat().st_mode & 0o777, 0o644)  # for everybody to read

    def test_a_new_release(self):
        rules = [{'below': '23.1.1', 'height': 191232}, {'below': '23.1.2', 'height': 250000}]
        self.site.publish('23.1.2', mandatory=rules, withdrawn=['23.1.0'])
        self.once(1000)
        available = 'DeFCoN 23.1.2 is available, but NOT installed. This server has 23.1.1.'
        self.assertEqual(self.login(), [available, 'The update is MANDATORY: 23.1.1 has to be replaced before block 250000.'])
        self.assertEqual(self.lines(installed='23.1.2'), [])
        self.assertEqual(self.lines(installed='23.2.0'), [])  # nobody is asked to go back
        self.assertEqual(self.lines(installed='23.1.0'), ['DeFCoN 23.1.0, which this server has, was WITHDRAWN. It has to be replaced now.',
                                                          'DeFCoN 23.1.2 is available, but NOT installed. This server has 23.1.0.'])
        self.assertEqual(self.lines(installed='23.0.0')[1], 'The update is MANDATORY: 23.0.0 has to be replaced before block 191232.')
        self.site.publish('23.1.3', mandatory=rules, withdrawn=['23.1.0'])  # a small fix, mandatory for nobody who has 23.1.2
        self.once(2000)
        self.assertEqual(self.lines()[1], 'The update is MANDATORY: 23.1.1 has to be replaced before block 250000.')
        self.assertEqual(self.lines(installed='23.1.2'), ['DeFCoN 23.1.3 is available, but NOT installed. This server has 23.1.2.'])
        self.site.publish('23.1.4', withdrawn=['23.1.2'])  # what the newest release says holds, and nothing else
        self.once(3000)
        self.assertEqual((self.known()['mandatory'], self.known()['withdrawn']), ([], ['23.1.2']))
        self.config = self.write_config(programs=None)  # then the service starts defcond itself, and the updater can install
        with mock.patch.object(defcon_updater, 'node_programs', return_value=self.programs):
            self.assertEqual(self.login()[0], 'DeFCoN 23.1.4 is available, but NOT installed. This server has 23.1.1.')

    def test_whatever_fails(self):
        """The file is replaced as a whole. Whichever operation fails, and whatever comes after that, what is known does not go back,
        and a check that was not written down does not count as a good one."""
        rules = [{'below': '23.1.3', 'height': 250000}]
        steps = ((Path, 'read_bytes', 1), (Path, 'open', 1), (Path, 'open', 2), (os, 'fchmod', 1), (os, 'fsync', 1), (Path, 'replace', 1), (os, 'open', 1), (os, 'fsync', 2))
        for where, name, nth in steps:
            self.book.path.unlink(missing_ok=True)
            self.site.publish('23.1.2', withdrawn=['23.1.0'])
            self.once(1000)
            self.site.publish('23.1.3', mandatory=rules, withdrawn=['23.1.1'])
            with contextlib.redirect_stdout(io.StringIO()):
                updater_fetch.check(common.Config(self.config), self.handover, self.signers, self.site)
            real, calls = getattr(where, name), []

            def fail(what, *args, _real=real, _calls=calls, _nth=nth, **kwargs):
                if self.root_state in (Path(what), *Path(what).parents) if isinstance(what, (str, Path)) else True:
                    _calls.append(what)
                    if len(_calls) == _nth:
                        raise OSError(28, 'No space left on device')
                return _real(what, *args, **kwargs)

            with mock.patch.object(where, name, fail), contextlib.suppress(OSError, common.UpdaterError), contextlib.redirect_stdout(io.StringIO()):
                defcon_updater.record(common.Config(self.config), self.handover, self.book, self.signers, 2000, memory=self.memory)
            self.assertEqual(len(calls), nth, name)  # it was reached
            now = self.known()
            self.assertEqual([p.name for p in self.root_state.iterdir()], ['summary-main'])
            self.site.publish('23.1.4', keys=(OWNER,))  # and the next check fails
            self.once(3000)
            after = self.known()
            with self.subTest(name=name, nth=nth, calls=len(calls)):
                self.assertIn((now['version'], now['good'], now['mandatory'], now['withdrawn']), (('23.1.2', 1000, [], ['23.1.0']), ('23.1.3', 2000, rules, ['23.1.1'])))
                self.assertEqual({**after, 'error': None}, {**now, 'error': None})
                self.assertIsNotNone(after['error'])
        order = []
        with mock.patch.object(os, 'fsync', side_effect=lambda handle: order.append(os.readlink(f'/proc/self/fd/{handle}'))), \
             mock.patch.object(Path, 'replace', autospec=True, side_effect=lambda a, b, real=Path.replace: order.append('replace') or real(a, b)):
            self.book.write(defcon_updater.NOTHING)
        self.assertEqual(order, [f'{self.book.path}.new', 'replace', str(self.root_state)])  # a power cut leaves the old file or the new one

    def test_a_damaged_file(self):
        """Only what was written is read back, whatever it is. One wrong bit, and nothing of the file is believed."""
        summary = {'version': '23.1.3', 'withdrawn': ['23.1.0'], 'mandatory': [{'below': '23.1.3', 'height': 250000}], 'good': 7, 'error': '\u00e9 \ud800"\n' + 'x' * 5000}
        self.book.write(summary)
        self.assertEqual(self.known(), summary)
        summary['error'] = None
        self.book.write(summary)
        whole = self.book.path.read_bytes()
        changed = [whole[:at] + bytes([whole[at] ^ 1 << bit]) + whole[at + 1:] for at in range(len(whole)) for bit in range(8)]
        for damaged in (*changed, *(whole[:size] for size in range(len(whole))), whole + b'\n', whole + whole, whole.partition(b'\n')[2]):
            self.book.path.write_bytes(damaged)
            with self.assertRaises(common.UpdaterError, msg=damaged):
                self.known()
        self.site.publish('23.1.2')
        for damaged in (whole.replace(b'"version": "23.1.3"', b'"version": "23.1.1"'), b''):  # with its rule, which is whole
            self.assertNotEqual(damaged, whole)
            self.book.path.write_bytes(damaged)
            self.assertEqual(self.command('login'), (0, defcon_updater.CANNOT_TELL + '\n', ''))  # one line, and the login goes on
            for command, euid in (('status', 1000), ('record', 0)):
                with mock.patch.dict(os.environ, {'SERVICE_RESULT': 'success'}):
                    self.assertEqual(self.command(command, euid=euid), (1, '', f'defcon-updater: {self.book.path} is damaged. Remove it to begin anew\n'))
            self.assertEqual(self.book.path.read_bytes(), damaged)

    def test_whatever_is_written_can_be_read(self):
        """The longest manifest that the other part hands over, and the longest reason, which gets longer here."""
        versions = [f'{a}.{b}.{c}' for a in range(23) for b in range(100) for c in range(9)][:19000]
        self.site.publish('23.1.2', withdrawn=versions)
        self.assertTrue(updater_fetch.SMALL - 8192 < len(self.site.files['v23.1.2', manifest.MANIFEST]) <= updater_fetch.SMALL)
        self.once(1000)
        self.assertEqual((self.known()['withdrawn'], self.known()['error']), (versions, None))
        (self.handover / common.RESULT).write_text(json.dumps({'version': None, 'error': 'x' * 1000}), encoding='utf-8')
        for result in ('signal', 'success'):
            self.record(result=result)
            self.assertIn('x' * 300 + '...', self.known()['error'])
        self.book.write({**self.known(), 'error': 'x' * manifest.MAX_JSON})  # the reader has no limit of its own
        self.assertEqual(self.known()['error'], 'x' * manifest.MAX_JSON)

    def test_what_was_seen_stays_known(self):
        self.site.publish('23.1.2', withdrawn=['23.1.0'])
        self.site.publish('23.1.3', withdrawn=['23.1.0', '23.1.2'])
        self.once(1000)
        for latest, reason in (('v23.1.2', 'the newest release is v23.1.2, but v23.1.3 was there before'), ('v23.1.4', 'the newest release has no release.json, and v23.1.3 had one')):
            self.site.latest = latest
            self.once(2000)
            summary = self.known()
            self.assertEqual((summary['version'], summary['withdrawn'], summary['good'], summary['error']), ('23.1.3', ['23.1.0', '23.1.2'], 1000, reason))

    def test_each_network_has_its_own(self):
        trusted = json.loads(self.signers.read_text(encoding='utf-8'))
        trusted['test'] = trusted['main']
        self.signers.write_text(json.dumps(trusted), encoding='utf-8')
        self.site.publish('23.1.3')
        self.once(1000)
        main, self.config = (self.config, self.book), self.write_config(network='test')
        self.book = defcon_updater.Summary('test', self.root_state)
        self.site.publish('23.1.4', network='test')
        self.once(2000)
        self.assertEqual((self.known()['version'], main[1].read(2000)['version']), ('23.1.4', '23.1.3'))
        self.config, self.book = self.write_config(), main[1]
        self.site.publish('23.1.2')
        self.once(3000)
        self.assertEqual((self.known()['version'], self.known()['error']), ('23.1.3', 'the newest release is v23.1.2, but v23.1.3 was there before'))

    def test_what_the_other_part_says_is_checked(self):
        self.site.publish('23.1.2')
        self.once(1000)
        pair = json.loads((self.handover / common.SEEN).read_text(encoding='utf-8'))
        double = json.dumps(pair)[:-1] + ', ' + json.dumps(pair)[1:]
        for name, content in ((common.SEEN, json.dumps({**pair, manifest.MANIFEST: '{}'})), (common.SEEN, json.dumps({**pair, manifest.MANIFEST: '{"\\u001b[2J": 1}'})), (common.SEEN, json.dumps({**pair, manifest.SIGNATURES: '\x1b[2J'})),
                              (common.SEEN, '[]'), (common.SEEN, double), (common.RESULT, '[]'), (common.RESULT, '{}'), (common.RESULT, '{"version": "23.1.2", "error": 5}'),
                              (common.RESULT, '{"version": null, "error": null}'), (common.RESULT, '{"version": null, "error": ""}'), (common.RESULT, '{"version": null, "error": " \\t\\u001b "}'), (common.RESULT, '{"version": null, "error": "a\\u001b[2J"}')):
            path = self.handover / name
            good = path.read_text(encoding='utf-8')
            path.write_text(content, encoding='utf-8')
            with self.subTest(name=name, content=content[:80]):
                self.record()
                summary = self.known()
                self.assertEqual((summary['version'], summary['good']), ('23.1.2', 1000))
                self.assertTrue(summary['error'] and summary['error'].isprintable())
            path.write_text(good, encoding='utf-8')
        self.assertEqual(self.known()['error'], 'a [2J')
        secret = self.root / 'secret'
        secret.write_text('{"version": null, "error": "secret"}', encoding='utf-8')
        for name, target in ((common.RESULT, secret), (common.SEEN, self.root / 'elsewhere'), (common.RESULT, Path('x' * 300))):
            path = self.handover / name
            path.replace(self.root / 'elsewhere')
            path.symlink_to(target)
            self.record()
            self.assertEqual((self.known()['good'], self.known()['error']), (1000, f'{name}: Too many levels of symbolic links'))
            path.unlink()
            (self.root / 'elsewhere').replace(path)
        self.assertNotIn('secret', self.book.path.read_text(encoding='utf-8'))
        self.record()
        self.assertEqual((self.known()['good'], self.known()['error']), (2000, None))

    def test_root_looks_at_its_own_copy_only(self):
        self.site.publish('23.1.2')
        self.once(1000)
        with mock.patch.object(manifest, 'verify_manifest', side_effect=manifest.verify_manifest) as verified, \
             mock.patch.object(manifest, 'read_json', side_effect=manifest.read_json) as read, mock.patch.object(defcon_updater, 'take', side_effect=common.take) as took:
            self.record()
        self.assertIsNone(self.known()['error'])
        self.assertEqual([c[0][0].parent for c in verified.call_args_list], [self.memory])
        self.assertFalse([c[0][0] for c in read.call_args_list if self.handover in c[0][0].parents])
        self.assertEqual([c[0][2] for c in took.call_args_list], [1 << 16, manifest.MAX_JSON])

    def test_silence(self):
        day = 86400
        self.site.publish('23.1.1')
        self.once(day)
        self.site.files.clear()
        self.once(8 * day)
        self.assertEqual(self.login(8 * day), [])
        self.assertEqual(self.login(8 * day + 1), ['The last check for new releases that went well was on 1970-01-02.'])
        self.assertIn('The last check says:   the newest release has no release.json, and v23.1.1 had one', self.status(8 * day))

    def test_a_clock_that_was_wrong(self):
        day, not_known = 86400, 'No check for new releases is known to have gone well. To see why: defcon-updater status'
        self.site.publish('23.1.1')
        self.once(40 * day)
        self.site.publish('23.1.1', keys=(OWNER,))
        self.assertEqual(self.login(40 * day - 100), [])  # a little is nothing: two programs do not look at the clock at the same moment
        self.assertEqual(self.login(10 * day), [not_known])  # the clock was set back
        self.assertEqual(self.status(10 * day)[2:], ['Last good check:       not known', not_known])
        for now in (11, 35, 41, 50):  # and no check goes well since then
            self.once(now * day)
            self.assertEqual(self.login(now * day), [not_known])
        self.site.publish('23.1.1')
        self.once(51 * day)
        self.assertEqual(self.login(51 * day), [])

    def test_no_good_check_at_all(self):
        self.site.publish('23.1.2', keys=(OWNER,))
        self.once(1000)
        self.assertEqual(self.login(), ['No check for new releases is known to have gone well. To see why: defcon-updater status'])
        self.assertEqual(self.status()[2:4], ['Last good check:       not known', "The last check says:   a second signer's signature is missing"])
        self.record(result='exit-code')  # as systemd says then
        self.assertEqual(self.known()['error'], "a second signer's signature is missing")

    def test_a_check_that_died(self):
        self.site.publish('23.1.2')
        self.once(1000)
        self.site.publish('23.1.3')
        with contextlib.redirect_stdout(io.StringIO()):
            updater_fetch.check(common.Config(self.config), self.handover, self.signers, self.site)
        self.record(result='time\x1bout')
        self.assertEqual((self.known()['version'], self.known()['good']), ('23.1.3', 1000))  # what it had found counts
        self.assertEqual(self.known()['error'], 'the check did not end well (time out): see "journalctl -u defcon-updater-fetch.service"')
        shutil.rmtree(self.handover)
        self.handover.mkdir()
        self.record(result='signal')
        self.assertEqual(self.known()['error'], 'the check did not end well (signal): see "journalctl -u defcon-updater-fetch.service". result.json: No such file or directory')
        self.record()
        self.assertEqual(self.known()['error'], 'result.json: No such file or directory')

    def test_a_node_whose_version_is_not_known(self):
        self.site.publish('23.1.2', mandatory=[{'below': '23.0.0', 'height': 9}, {'below': '23.1.2', 'height': 250000}], withdrawn=['23.1.0', '23.1.1'])
        self.once(1000)
        self.script(self.programs / 'defcond', 'printf "\\033[2J"\n')
        facts = ['Every DeFCoN below 23.0.0 has to be replaced before block 9.', 'Every DeFCoN below 23.1.2 has to be replaced before block 250000.',
                 'DeFCoN 23.1.0 was WITHDRAWN. Where it runs, it has to be replaced now.', 'DeFCoN 23.1.1 was WITHDRAWN. Where it runs, it has to be replaced now.']
        self.assertEqual(self.login(), [defcon_updater.CANNOT_TELL, *facts])
        self.assertIn('Installed:             not known: ', self.status()[0])
        self.assertIn('does not give the version of a release: [2J', self.status()[0])
        self.assertEqual(self.status()[3:], facts)

    def command(self, *args, euid=1000):
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err), mock.patch.object(os, 'geteuid', return_value=euid):
            status = defcon_updater.main(args, self.config, self.handover, self.root_state, self.memory, self.signers, self.state)
        return status, out.getvalue(), err.getvalue()

    def serve(self, version, **fields):
        """The files of a release in a directory, for --from."""
        self.site.publish(version, **fields)
        source = self.root / f'files-{version}'
        source.mkdir()
        for name in common.PAIR:
            (source / name).write_bytes(self.site.files['v' + version, name])
        return '--from', str(source)

    def test_the_hook(self):
        told = self.root / 'told'
        self.config = self.write_config(hook=self.script(self.root / 'hook', f'echo "$@" >> {told}; echo "no \\033[2J mail"; exit 3\n'))
        self.assertEqual(self.command('fetch', *self.serve('23.1.2')), (0, 'v23.1.2 is the newest release, and its signatures are good.\nThe hook ended with 3: no [2J mail\n', ''))
        self.record()
        self.assertNotIn('hook', self.command('fetch', '--from', str(self.root / 'files-23.1.2'))[1])  # once for each release
        self.command('fetch', *self.serve('23.1.1'))  # and not for an older one
        (self.root / 'empty').mkdir()
        self.assertEqual(self.command('fetch', '--from', str(self.root / 'empty')), (0, 'The newest release has no release.json.\n', ''))  # or for none
        self.assertEqual(self.command('fetch', *self.serve('23.1.3', keys=(OWNER,)))[0], 1)
        self.assertEqual(told.read_text(encoding='utf-8'), '23.1.2\n')
        self.config = self.write_config(hook=self.script(self.root / 'hook', 'cd "$HOME" && pwd; exit 3\n'))
        self.assertIn('The hook ended with 3: /\n', self.command('fetch', *self.serve('23.1.5'))[1])  # its home directory is one that is there
        self.config = self.write_config(hook=self.root / 'no hook')
        self.assertIn('The hook failed: ', self.command('fetch', *self.serve('23.1.4'))[1])

    def test_the_plan(self):
        """The newest release is looked for first."""
        self.site.publish('23.1.2')
        self.once(int(time.time()))
        with mock.patch.object(updater_node, 'only_plan', return_value=7) as called, mock.patch.object(defcon_updater, 'run', return_value=(0, '')) as ran:
            self.assertEqual(self.command('plan'), (1, '', 'defcon-updater: "defcon-updater plan" needs root: use sudo\n'))
            self.assertEqual(self.command('plan', euid=0), (7, '', ''))
            called.assert_called_once()
            self.assertEqual((called.call_args[0][0].network, called.call_args[0][1:]), ('main', (self.state, self.root_state, self.signers, self.known())))
            ran.assert_called_once_with(['/usr/bin/systemctl', 'start', 'defcon-updater-fetch.service'], timeout=700)
            for what, said in ((common.UpdaterError('there is nothing to install'), 'there is nothing to install'), (KeyboardInterrupt, 'interrupted')):
                called.side_effect = what
                self.assertEqual(self.command('plan', euid=0), (1, '', f'defcon-updater: {said}\n'))
            called.reset_mock(side_effect=True)
            ran.return_value = 1, 'Job failed.\n'
            self.assertEqual(self.command('plan', euid=0), (1, '', 'defcon-updater: the check for a new release failed: Job failed.\n'))
            for result in (ran.return_value, (0, '')):
                self.record(result='signal')
                ran.return_value = result
                self.assertIn('the check for a new release failed: the check did not end well (signal)', self.command('plan', euid=0)[2])
            called.assert_not_called()
        self.state.mkdir()
        status, out, _ = self.command('download', *self.serve('23.1.3', change=lambda data: data['packages'][0].update(platform='win64')))
        self.assertEqual((status, out), (1, 'the download failed: v23.1.3 has no package for linux64\n'))
        self.assertIn('root does not ask the server itself', self.command('download', euid=0)[2])

    def test_commands(self):
        self.assertEqual(self.command('fetch', *self.serve('23.1.2'))[0], 0)
        with mock.patch.dict(os.environ, {'SERVICE_RESULT': 'signal'}):
            self.assertEqual(self.command('record', euid=0), (0, 'Root says: the check did not end well (signal): see "journalctl -u defcon-updater-fetch.service"\n', ''))
        status, out, _ = self.command('status')
        self.assertEqual((status, out.splitlines()[:2]), (0, [f'Installed:             23.1.1, in {self.programs}', 'Newest signed release: 23.1.2']))
        self.assertIn('did not end well (signal)', out)
        self.assertIn('DeFCoN 23.1.2 is available, but NOT installed.', self.command('login')[1])
        with mock.patch.object(defcon_updater, 'run', return_value=(1, 'Job failed.\n')) as ran:
            status, out, err = self.command('check', euid=0)
        self.assertEqual((status, err), (1, 'defcon-updater: Job failed.\n'))
        self.assertIn('Newest signed release: 23.1.2\n', out)
        self.assertEqual(ran.call_args, mock.call(['/usr/bin/systemctl', 'start', 'defcon-updater-fetch.service'], timeout=700))  # longer than the service may take
        for command in ('check', 'record'):
            status, _, err = self.command(command)
            self.assertEqual((status, 'needs root: use sudo' in err), (1, True))
        status, _, err = self.command('fetch', euid=0)
        self.assertEqual((status, 'root does not ask the server itself' in err), (1, True))
        clock = [10**9]
        for error in (None, 'the reason'):  # a check that root did not find good is no success either
            def service(command, timeout, _error=error):
                clock[0] += 600  # it takes a while
                self.book.write({**self.known(), 'good': clock[0] - (7 * 86400 + 300 if _error else 0), 'error': _error})
                return 0, ''

            with mock.patch.object(defcon_updater, 'run', side_effect=service), mock.patch.object(defcon_updater.time, 'time', side_effect=lambda: clock[0]), \
                 mock.patch.object(self.book.__class__, 'read', autospec=True, side_effect=self.book.__class__.read) as read:
                status, out, err = self.command('check', euid=0)
            self.assertEqual((status, err), (1, f'defcon-updater: {error}\n') if error else (0, ''))
            self.assertEqual('The last check for new releases that went well was on' in out, bool(error))  # seven days ago by now, but not yet when it began
            self.assertEqual(read.call_count, 2)  # one of them in the service: what is shown and the exit status are of the same moment
        status, _, err = self.command('record', euid=0)
        self.assertEqual((status, 'use "defcon-updater check"' in err), (1, True))  # by hand it could come in the way of the service
        self.record(int(time.time()))
        self.script(self.programs / 'defcond', 'echo "DeFCoN version v23.1.2"\n')
        self.assertEqual(self.command('login'), (0, '', ''))
        with mock.patch.object(defcon_updater, 'node_programs', return_value=self.programs) as where, mock.patch.object(defcon_updater, 'installed_version', return_value='23.1.2') as asked:
            self.login()
        self.assertEqual((where.call_args[1], asked.call_args[1]), ({'timeout': 10}, {'timeout': 10}))  # nobody waits long for a login
        cannot_tell = (0, defcon_updater.CANNOT_TELL + '\n', '')
        self.config = self.root / 'nowhere'
        self.assertEqual(self.command('login'), cannot_tell)


class Installed(Updater):
    """The files that the README tells to copy."""

    def test_the_command(self):
        """It runs from its own directory alone, isolated from the directory and the environment of whoever starts it."""
        library, text = self.root / 'lib', (HERE / 'defcon-updater').read_text(encoding='utf-8')
        library.mkdir()
        readme = (HERE / 'README.md').read_text(encoding='utf-8')
        copied = [line.split() for line in readme.splitlines() if line.startswith('sudo install -m 644 ') and line.endswith(' /usr/local/lib/defcon-updater/')]
        names = [Path(name) for words in copied for name in words[4:-1]]
        for name in names:
            shutil.copyfile(HERE.parent.parent / name, library / name.name)
        self.assertEqual({name.name for name in names if name.parent.name == 'updater'}, {p.name for p in HERE.glob('*.py')} - {'test_updater.py', 'test_systemd.py'})
        self.assertEqual({name.name for name in names if name.parent.name == 'release-manifest'}, {'release_manifest.py', 'signed_message.py', 'ripemd160.py', 'signers.json'})
        self.assertTrue(text.startswith('#!/usr/bin/python3 -IB\n'))
        self.assertEqual(text.count("'/usr/local/lib/defcon-updater'"), 1)
        common_text = (library / 'updater_common.py').read_text(encoding='utf-8')
        self.assertEqual(common_text.count("Path('/etc/defcon-updater.conf')"), 1)
        (library / 'updater_common.py').write_text(common_text.replace("Path('/etc/defcon-updater.conf')", f"Path('{self.root}/no configuration')"), encoding='utf-8')
        (self.root / 'updater_common.py').write_text('raise SystemExit("planted")', encoding='utf-8')
        command = self.root / 'defcon-updater'
        command.write_text(text.replace('/usr/local/lib/defcon-updater', str(library)), encoding='utf-8')
        ran = subprocess.run([sys.executable, '-IB', str(command), 'login'], cwd=self.root, env={'PYTHONPATH': str(self.root)}, capture_output=True, check=False)
        self.assertEqual((ran.returncode, ran.stdout.decode(), ran.stderr), (0, defcon_updater.CANNOT_TELL + '\n', b''))
        self.assertEqual(sorted(p.name for p in library.iterdir()), sorted(name.name for name in names))  # and leaves nothing there

    def test_the_configuration(self):
        config = common.Config(HERE / 'defcon-updater.conf')
        self.assertEqual((config.network, config.unit, config.programs, config.hook), ('main', 'defcond.service', None, None))


if __name__ == '__main__':
    unittest.main()
