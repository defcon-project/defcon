#!/usr/bin/env python3
# Copyright (c) 2026 The DeFCoN Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""Tests of defcon-updater on a real systemd. They need root, and a machine that may be thrown away: they make users, services and
files, and install and remove the updater. The node is a small program of its own, test_node.c. gcc compiles it, unless NODES names a
directory where that was done already."""

import contextlib
import fcntl
import hashlib
import io
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile
import time
import types
import unittest
from unittest import mock

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(1, str(HERE.parent / 'release-manifest'))
import json  # noqa: E402
import test_updater  # noqa: E402
import updater_common as common  # noqa: E402
import updater_node  # noqa: E402

OLD, NEW = '23.1.1', '23.1.2'
USER = 'upd-test'
CAN_RUN = os.geteuid() == 0 and Path('/run/systemd/system').is_dir()
NODES = Path(os.environ.get('NODES') or '/nowhere')  # the compiled test_node.c, one program for each version
COMMUNITY = """[Service]
User={user}
Type=forking
ExecStart={bin}/defcond -conf={data}/defcon.conf -datadir={data}
ExecStop={bin}/defcon-cli -conf={data}/defcon.conf -datadir={data} stop
Restart=on-failure
RestartSec=1
TimeoutStopSec=2
"""


def run(*command):
    return subprocess.run([str(c) for c in command], check=False, stdout=subprocess.PIPE, stderr=subprocess.STDOUT).stdout.decode()


def make_users():
    for user in (USER, common.USER):
        subprocess.run(['/usr/sbin/useradd', '--system', '--user-group', '--home-dir', f'/home/{user}', user], check=False, stderr=subprocess.DEVNULL)


def setUpModule():
    global NODES
    if not CAN_RUN:
        return
    make_users()
    if 'NODES' not in os.environ:
        directory = tempfile.TemporaryDirectory()  # pylint: disable=consider-using-with
        unittest.addModuleCleanup(directory.cleanup)
        NODES = Path(directory.name)
        for version in (OLD, NEW):
            subprocess.run(['gcc', '-Wall', '-Wextra', '-Werror', '-O2', '-static', f'-DVERSION="{version}"', '-o', NODES / f'node-{version}', HERE / 'test_node.c'], check=True)


def program(version, name):
    """The test node of this version, as a file of its own for each program."""
    return (NODES / f'node-{version}').read_bytes() + name.encode()


@unittest.skipUnless(CAN_RUN, 'needs root and systemd')
class Server(unittest.TestCase):
    count = 0

    def setUp(self):
        Server.count += 1
        self.name = f'upd-test-{os.getpid()}-{Server.count}.service'
        self.base = Path(tempfile.mkdtemp(prefix='upd-test-', dir='/var/lib'))  # as few others can write there as in /usr/local/bin
        self.base.chmod(0o755)
        self.bin, self.data, self.state, self.root_state = (self.base / n for n in ('bin', 'data', 'state', 'root-state'))
        for path in (self.bin, self.data, self.state, self.root_state):
            path.mkdir()
        shutil.chown(self.data, USER, USER)
        for name in ('defcond', 'defcon-cli', 'defcon-tx'):
            self.place(name, OLD)
        self.unit_file = Path('/etc/systemd/system') / self.name
        self.config = types.SimpleNamespace(network='main', unit=self.name, programs=None)
        self.behave()
        (self.data / 'defcon.conf').write_text('daemon=1\n', encoding='utf-8')
        self.publish()
        self.addCleanup(self.clean)
        patch = mock.patch.object(updater_node, 'get_release')  # publish() does it
        self.get_release = patch.start()
        self.addCleanup(patch.stop)
        self.replace(updater_node, 'LOOK', 0.2)

    def replace(self, module, name, value):
        patch = mock.patch.object(module, name, value)
        patch.start()
        self.addCleanup(patch.stop)

    def clean(self):
        run('systemctl', 'kill', '--signal=KILL', self.name)
        run('systemctl', 'stop', self.name)
        self.unit_file.unlink() if self.unit_file.exists() else None
        shutil.rmtree(f'/run/systemd/system/{self.name}.d', ignore_errors=True)
        shutil.rmtree(f'/etc/systemd/system/{self.name}.d', ignore_errors=True)
        shutil.rmtree(self.base)
        run('systemctl', 'daemon-reload')

    def place(self, name, version):
        new = self.base / 'new'  # what runs cannot be written over
        new.write_bytes(program(version, name))
        new.chmod(0o755)
        new.replace(self.bin / name)

    def behave(self, **how):
        how = {'state': 'READY', 'next_dkg': 10, 'height': 1000, **how}
        (self.data / 'behave').write_text(''.join(f'{k}={v}\n' for k, v in how.items()), encoding='utf-8')

    def publish(self, version=NEW, content=None, names=('defcond', 'defcon-cli', 'defcon-tx', 'defcon-wallet', 'defcon-qt'), wrong=(), whole=True, **fields):
        """The release, as the download part leaves it."""
        files = {name: program(content or version, name) for name in names}
        archive = io.BytesIO()
        with tarfile.open(fileobj=archive, mode='w:gz') as tar:
            for name, data in (('COPYING', b'licence'), *files.items()):
                info = tarfile.TarInfo(f'defcon-linux/{name}')
                info.size, info.mode = len(data), 0o755
                tar.addfile(info, io.BytesIO(data))
        site = test_updater.FakeSite()
        hashes = {name: '0' * 64 if name in wrong else hashlib.sha256(data).hexdigest() for name, data in files.items()}
        site.publish(version, archive.getvalue()[:None if whole else 100000], change=lambda data: data['packages'][0].update(binaries=hashes), **fields)
        shutil.rmtree(self.state / 'release', ignore_errors=True)
        (self.state / 'release').mkdir()
        for (_, name), data in site.files.items():
            (self.state / 'release' / name).write_bytes(data)
        for path in (self.state, self.state / 'release', *(self.state / 'release').iterdir()):
            shutil.chown(path, common.USER, common.USER)
        self.signers = self.base / 'signers.json'
        trusted = {name: {'owner': [], 'others': []} for name in common.manifest.P2PKH_VERSION}
        trusted['main'] = {'owner': [test_updater.address(test_updater.OWNER)], 'others': [test_updater.address(test_updater.SECOND)]}
        self.signers.write_text(json.dumps(trusted), encoding='utf-8')

    def service(self, text=COMMUNITY, start=True, user=USER):
        self.unit_file.write_text(text.format(user=user, bin=self.bin, data=self.data), encoding='utf-8')
        self.reload(self.unit_file)
        if start:
            self.assertEqual(run('systemctl', 'start', self.name), '')
            self.wait_for(lambda: self.log())

    def reload(self, path):
        """Have systemd read this file. It compares times, and the clock of a virtual machine can be set back in between."""
        os.utime(path, (0, 0))
        run('systemctl', 'daemon-reload')

    def wait_for(self, what):
        for _ in range(400):
            if what():
                return
            time.sleep(0.05)
        self.fail('it does not happen')

    def facts(self):
        return dict(line.partition('=')[::2] for line in run('systemctl', 'show', self.name).splitlines())

    def plan(self, **summary):
        """What `plan` says goes to self.said. Returns what is in the way, or None."""
        summary, reason, out = {'version': NEW, 'withdrawn': [], 'mandatory': [], 'good': 0, 'error': None, **summary}, None, io.StringIO()
        with contextlib.redirect_stdout(out):
            try:
                self.assertEqual(updater_node.only_plan(self.config, self.state, self.root_state, self.signers, summary), 0)
            except (common.UpdaterError, common.manifest.BadRelease, OSError) as e:
                reason = common.plain(e)
        self.said = out.getvalue()
        return reason

    def nothing_was_done(self):
        self.assertEqual(sorted(p.name for p in self.bin.iterdir()), ['defcon-cli', 'defcon-tx', 'defcond'])
        for path in self.bin.iterdir():
            self.assertEqual(path.read_bytes(), program(OLD, path.name))
        self.assertFalse(Path(f'/run/systemd/system/{self.name}.d').exists())
        self.assertEqual([p.name for p in self.root_state.iterdir()], ['lock'])

    def log(self):
        path = self.data / 'debug.log'
        return [line.partition(' pid')[0] for line in path.read_text(encoding='utf-8').splitlines()] if path.exists() else []

    def pid(self):
        return dict(line.strip().split('=') for line in (self.data / 'running').read_text(encoding='utf-8').splitlines())['pid']


class Plan(Server):
    """What an update would do, and what is in its way."""

    def test_the_plan(self):
        self.service()
        self.publish(mandatory=[{'below': NEW, 'height': 1000}])
        self.assertIsNone(self.plan(), self.said)
        self.assertIn('This server has DeFCoN 23.1.1. DeFCoN 23.1.2 is downloaded, and its signatures are checked.\n', self.said)
        self.assertRegex(self.said, f'  Node:     {self.name}, block 1\\d\\d\\d, in sync, masternode READY\n  Programs: defcond, defcon-cli, defcon-tx, in {self.bin}\n')
        self.assertIn('    - wait for a good moment between two quorum rounds\n    - stop the node', self.said)
        self.assertIn('WARNING:  23.1.1 had to be replaced before block 1000, and the node is past it', self.said)
        self.assertEqual(self.said.splitlines()[-1], 'Nothing was changed. The update itself is done by hand, as the release notes describe.')
        self.nothing_was_done()
        self.publish()  # the rule that was seen before is not one of this release any more
        self.get_release.side_effect = lambda *_: run('systemctl', 'stop', self.name)  # the download takes its time
        self.assertIsNone(self.plan(mandatory=[{'below': NEW, 'height': 1000}]), self.said)
        self.assertNotIn('WARNING', self.said)
        self.get_release.side_effect = None
        self.assertIn(f'  Node:     {self.name} does not run (inactive)\n', self.said)
        self.assertIn('    - replace the programs\n    - leave the node stopped, as it is\n', self.said)
        run('systemctl', 'start', self.name)
        for how in ({'synced': 'false'}, {'state': 'POSE_BANNED'}, {'state': ''}):  # not in service
            self.behave(**how)
            with self.subTest(how=how):
                self.assertIsNone(self.plan(), self.said)
                self.assertNotIn('good moment', self.said)
        self.behave(silent=1)
        self.assertIsNone(self.plan(), self.said)
        self.assertIn(f'  Node:     {self.name} runs, but does not answer: error: Could not connect to the server', self.said)
        self.assertNotIn('good moment', self.said)
        self.behave(forbidden='masternode status')  # it may have a masternode
        self.assertIsNone(self.plan(), self.said)
        self.assertRegex(self.said, f'  Node:     {self.name}, block 1\\d\\d\\d, in sync, masternode NOT KNOWN: error: server returned HTTP error 403\n')
        self.assertIn('good moment', self.said)
        self.behave(chain='test')
        self.assertEqual(self.plan(), 'the node that answers is one of the network test, and /etc/defcon-updater.conf says main')

    def test_the_node_is_asked_and_nothing_else(self):
        """defcon-cli reads the settings as well. Because of one of them it would create an address, and it would write an empty file if there is none."""
        conf = self.data / 'defcon.conf'
        conf.write_text('', encoding='utf-8')
        self.service('[Service]\nUser={user}\nExecStart={bin}/defcond -datadir={data}\n')
        conf.unlink()
        self.assertIsNone(self.plan(), self.said)
        self.assertIn('in sync, masternode READY', self.said)
        self.assertFalse(conf.exists())
        for text in ('generate=1', f'rpcuser={self.data}\nrpcpassword=it is "$ecret"'):
            conf.write_text(text + '\n', encoding='utf-8')
            with self.subTest(text=text):
                self.assertIsNone(self.plan(), self.said)
                self.assertIn('in sync, masternode READY', self.said)
                self.assertFalse((self.data / 'addresses').exists())
        conf.write_text('testnet=1\n', encoding='utf-8')
        self.assertEqual(self.plan(), 'the node is one of the network test, and /etc/defcon-updater.conf says main')

    def test_what_is_not_replaced(self):
        """Programs that are not in the release, or not on the server."""
        self.service(start=False)
        self.publish(names=('defcond', 'defcon-cli', 'defcon-qt'))
        self.assertIsNone(self.plan(), self.said)
        self.assertIn(f'  Programs: defcond, defcon-cli, in {self.bin}\n', self.said)
        self.assertIn('  Note:     defcon-tx is not in this release and stays as it is.\n', self.said)
        self.publish(names=('defcond',))
        self.assertEqual(self.plan(), '23.1.2 does not list defcond and defcon-cli for linux64')

    def test_refusals(self):
        self.service()
        for seen, reason in ((None, 'the newest release has no signed manifest'), *((seen, f'this server has 23.1.1, and the newest signed release is {seen}') for seen in (OLD, '23.0.0'))):
            self.assertEqual(self.plan(version=seen), f'there is nothing to install: {reason}')
        self.get_release.assert_not_called()
        for reason, what, summary in (('the newest release is 23.1.2, which was withdrawn', {}, {'withdrawn': [NEW]}), ('the newest release is 23.1.2 now, but 23.1.3 was seen before', {}, {'version': '23.1.3'}),
                                      ('there is nothing to install: this server has 23.1.1, and the newest release that is downloaded is 23.1.1', {'version': OLD}, {}),
                                      ('the new defcond says that it is 23.1.1, not 23.1.2', {'content': OLD}, {}), ('defcon-tx: not the program of the release', {'wrong': ('defcon-tx',)}, {}),
                                      ("a second signer's signature is missing", {'keys': (test_updater.OWNER,)}, {})):
            self.publish(**what)
            with self.subTest(reason=reason):
                self.assertEqual(self.plan(**summary), reason)
        self.publish(whole=False)
        self.assertIn('defcon-linux.tgz cannot be unpacked: ', self.plan())
        self.publish()
        (self.state / 'release' / test_updater.LINUX).write_bytes(b'x')
        self.assertIn('not the file of the release', self.plan())
        self.publish()
        self.get_release.side_effect = common.UpdaterError('the download failed')
        self.assertEqual(self.plan(), 'the download failed')
        self.get_release.side_effect = lambda *_: self.place('defcond', NEW)
        self.assertEqual(self.plan(), f'the programs of {self.name} were changed meanwhile: try again')
        self.place('defcond', OLD)
        self.get_release.side_effect = lambda *_: self.place('defcon-tx', NEW)
        self.assertEqual(self.plan(), f'the programs of {self.name} were changed meanwhile: try again')
        self.get_release.side_effect = None
        self.place('defcon-tx', OLD)
        self.replace(updater_node, 'CACHES', (4, 300, 1 << 40))
        conf = (self.data / 'defcon.conf').read_text(encoding='utf-8')
        (self.data / 'more.conf').write_text('[main]\nreindex = 1  # remove afterwards\n', encoding='utf-8')
        (self.data / 'defcon.conf').write_text(conf + 'includeconf=more.conf\n', encoding='utf-8')
        self.assertIn(f'because of "reindex = 1 # remove afterwards" in {self.data}/more.conf', self.plan())
        (self.data / 'defcon.conf').write_text(conf + 'dbcache=8000000 # for a very large machine\n#reindex=1\nreindex=0\n', encoding='utf-8')
        self.assertRegex(self.plan(), r'too little room on the disk of .*: \d+ MiB are free, and 1600\d{4} MiB have to be')
        (self.data / 'defcon.conf').write_text(conf, encoding='utf-8')
        self.nothing_was_done()
        self.assertEqual(len(self.log()), 1)

    def test_the_service(self):
        """What the updater has to understand of it."""
        for text, reason in (('ExecStart=/bin/sh -c "exec {bin}/defcond"', 'does not start defcond itself, with its full path, or starts more than that'),
                             ('Type=oneshot\nExecStart={bin}/defcond -a\nExecStart={bin}/defcond -b', 'or starts more than that'),
                             ('ExecStart={bin}/defcond "-datadir=/a b"', 'an option of defcond has a space in it'), ('Environment=WHERE={data}\nExecStart={bin}/defcond -datadir=${{WHERE}}', 'an option of defcond has a variable in it'),
                             ('ExecStart={bin}/defcond $OPTIONS', 'an option of defcond has a variable in it'), ('ExecStart={bin}/defcond -datadir=data', 'the data directory of the node has no full path in "-datadir=data" in '),
                             ('User=nobody-of-this-name\nExecStart={bin}/defcond', "runs as a user or in a group that this server does not have: getpwnam(): name not found: 'nobody-of-this-name'"),
                             ('User={user}\nGroup=nobody-of-this-name\nExecStart={bin}/defcond', "that this server does not have: getgrnam(): name not found: 'nobody-of-this-name'"),
                             ('ExecStart={bin}/defcond -a\nExecStart={bin}/defcond -b', f'systemd cannot use the file of {self.name} (bad-setting): see "systemctl status {self.name}"')):
            self.service(f'[Service]\n{text}\n', start=False)
            with self.subTest(text=text):
                self.assertIn(reason, self.plan())
        self.service(COMMUNITY.replace('/defcond ', '/defcond -reindex '))
        self.assertIn(f'because of "-reindex" in {self.name}', self.plan())
        self.unit_file.write_text(self.unit_file.read_text(encoding='utf-8').replace('-reindex ', ''), encoding='utf-8')
        os.utime(self.unit_file, (86400, 86400))
        self.assertIn('was changed, and systemd does not know it yet', self.plan())
        run('systemctl', 'stop', self.name)
        self.behave(stop=5)
        self.service(COMMUNITY.replace('TimeoutStopSec=2', 'TimeoutStopSec=60'))
        run('systemctl', 'stop', '--no-block', self.name)
        self.wait_for(lambda: self.facts()['ActiveState'] == 'deactivating')
        self.assertEqual(self.plan(), f'{self.name} is just stopping: try again when it has stopped')
        self.config.unit = 'nowhere-' + self.name
        self.assertEqual(self.plan(), f'there is no service nowhere-{self.name} here')

    def test_programs_that_are_replaced_while_it_looks(self):
        """Between the question for the version and the first look at the files."""
        self.service()
        real = updater_node.survey

        def survey(unit):
            result = real(unit)
            for name in ('defcond', 'defcon-cli', 'defcon-tx'):
                self.place(name, NEW)
            return result

        with mock.patch.object(updater_node, 'survey', survey):
            self.assertEqual(self.plan(), f'the programs of {self.name} were changed meanwhile: try again')

    def test_a_node_that_does_not_say_all(self):
        """What it has said counts, and what is not known is not taken for good."""
        self.publish(mandatory=[{'below': NEW, 'height': 900}])
        self.behave(forbidden='mnsync status')
        self.service()
        real = updater_node.Settings
        with mock.patch.object(updater_node, 'Settings', side_effect=real) as read:
            self.assertIsNone(self.plan(), self.said)
        self.assertEqual(read.call_count, 2)  # once for each look: what is looked at and what is asked with are the same
        self.assertRegex(self.said, r'block 1\d\d\d, NOT KNOWN whether in sync, masternode READY\n')
        self.assertIn('    - wait for a good moment between two quorum rounds', self.said)
        self.assertIn('the node is past it', self.said)

    def test_whose_programs_they_are(self):
        """A group may be able to change them if nobody is in it, as in Debian's "staff" where /usr/local is older than Debian 10."""
        self.service()
        self.bin.chmod(0o777)
        self.assertIn('can be changed by others than root', self.plan())
        self.bin.chmod(0o755)
        for path in (self.bin, self.bin / 'defcon-tx'):
            shutil.chown(path, USER)
            self.assertIn(f'{path} can be changed by others than root', self.plan())
            shutil.chown(path, 'root')
        self.place('defcon-tx', OLD)
        (self.bin / 'defcon-tx').rename(self.base / 'defcon-tx')
        (self.bin / 'defcon-tx').symlink_to(self.base / 'defcon-tx')
        self.assertIn('defcon-tx is a link', self.plan())
        (self.bin / 'defcon-tx').unlink()
        subprocess.run(['/usr/sbin/groupadd', '--system', 'upd-test-nobody'], check=False, stderr=subprocess.DEVNULL)
        for group, reason in (('upd-test-nobody', None), (USER, 'can be changed by others than root')):
            shutil.chown(self.bin, 'root', group)
            self.bin.chmod(0o2775)
            with self.subTest(group=group):
                self.assertIn(reason, self.plan()) if reason else self.assertIsNone(self.plan(), self.said)
        subprocess.run(['/usr/sbin/usermod', '--append', '--groups', 'upd-test-nobody', USER], check=True)
        shutil.chown(self.bin, 'root', 'upd-test-nobody')
        self.assertIn('can be changed by others than root', self.plan())
        subprocess.run(['/usr/sbin/usermod', '--groups', 'root', USER], check=True)
        subprocess.run(['/usr/sbin/groupdel', 'upd-test-nobody'], check=True)
        shutil.chown(self.bin, 'root', 'root')
        self.assertIn('can be changed by others than root', self.plan())
        subprocess.run(['/usr/sbin/usermod', '--groups', '', USER], check=True)
        self.assertIsNone(self.plan(), self.said)
        # an access list that names the user: owner, user, group, mask, others
        entries = ((1, 7, 0xffffffff), (2, 7, self.data.stat().st_uid), (4, 5, 0xffffffff), (16, 7, 0xffffffff), (32, 5, 0xffffffff))
        os.setxattr(self.bin, 'system.posix_acl_access', struct.pack('<I', 2) + b''.join(struct.pack('<HHI', *entry) for entry in entries))
        self.assertIn('can be changed by others than root', self.plan())

    def test_a_node_of_the_same_name(self):
        """A user's service, or one in a container, can have the name of the one that is updated, and the same program."""
        self.service()
        unit = updater_node.Unit(self.name)
        self.assertEqual((unit.processes(), unit.processes(inside=False)), ([int(self.pid())], []))
        theirs = self.base / 'theirs'
        theirs.mkdir()
        other = subprocess.Popen([str(self.bin / 'defcond'), f'-datadir={theirs}'])
        self.addCleanup(other.wait)
        self.addCleanup(other.kill)
        real = Path.read_text

        def read_text(path, *args, **kwargs):
            return f'0::/user.slice/user-1000.slice/user@1000.service/app.slice/{self.name}\n' if path == Path(f'/proc/{other.pid}/cgroup') else real(path, *args, **kwargs)

        with mock.patch.object(Path, 'read_text', read_text):
            self.assertEqual((unit.processes(), unit.processes(inside=False)), ([int(self.pid())], [other.pid]))
            self.assertIsNone(self.plan(), self.said)
        self.assertIn(f'process {other.pid} runs defcond outside of {self.name}', self.said)

    def test_where_the_settings_are(self):
        """In the data directory of the options, in the one that the settings name, or in the home directory that the service has."""
        conf = self.base / 'node.conf'
        conf.write_text(f'# a comment\ndatadir={self.data}\nincludeconf={self.base}/more.conf\n', encoding='utf-8')
        (self.base / 'more.conf').write_text('dbcache=8000000\n', encoding='utf-8')
        (self.data / 'defcon.conf').write_text('', encoding='utf-8')
        self.service('[Service]\nUser={user}\nExecStart={bin}/defcond -conf=' + str(conf) + '\n')
        self.replace(updater_node, 'CACHES', (4, 300, 1 << 40))
        self.assertEqual(updater_node.Unit(self.name).settings().data, self.data)
        self.assertIn('too little room on the disk of', self.plan())
        (self.base / 'more.conf').write_text('', encoding='utf-8')
        self.assertIsNone(self.plan(), self.said)
        self.assertIn('in sync, masternode READY', self.said)
        (self.base / 'more.conf').write_text('reindex=1\n', encoding='utf-8')
        (self.base / 'more.conf').chmod(0o600)  # of root: whoever writes the settings of the node can name any file
        self.assertRegex(self.plan(), f'^the settings of the node cannot be read as {USER}: .*cat: {self.base}/more.conf: Permission denied$')

    def test_a_node_of_root(self):
        """Its settings are in the home directory of root, if systemd gives it one."""
        self.data = Path('/root/.defcon')
        if os.path.lexists(self.data):
            self.skipTest(f'{self.data} is there, and somebody may need it')
        self.data.mkdir()
        self.addCleanup(shutil.rmtree, self.data)
        self.behave()
        for text in ('User=root', 'Environment=HOME=/root'):
            (self.data / 'defcon.conf').write_text('reindex=1\n', encoding='utf-8')
            self.service(f'[Service]\n{text}\n' + 'ExecStart={bin}/defcond\n', start=False)
            self.assertIn('because of "reindex=1" in /root/.defcon/defcon.conf', self.plan())
            (self.data / 'defcon.conf').write_text('', encoding='utf-8')
            run('systemctl', 'start', self.name)
            self.wait_for(self.log)
            with self.subTest(text=text):
                self.assertIsNone(self.plan(), self.said)
                self.assertIn('in sync, masternode READY', self.said)
            run('systemctl', 'stop', self.name)
            (self.data / 'debug.log').unlink()

    def test_what_the_settings_say(self):
        """As the node reads them: not those of another network, a word is no number, and of the lines the first one counts."""
        self.service(start=False)
        conf = self.data / 'defcon.conf'
        for text, found in (('reindex=false', False), ('reindex=0', False), ('reindex=0\nreindex=1', False), ('reindex=1\n[main]\nreindex=0', False), ('noreindex=0', True), ('[test]\nreindex=1', False), ('test.reindex=1', False), ('reindex=', True), ('[test]\n[main]\n reindex-chainstate = 2 # once', True), ('main.reindex=1', True)):
            conf.write_text(f'daemon=1\n{text}\n', encoding='utf-8')
            with self.subTest(text=text):
                reason = self.plan()
                self.assertIn(f'because of "{" ".join(text.splitlines()[-1].split())}" in {conf}', reason) if found else self.assertIsNone(reason, self.said)
        conf.write_text('daemon=1\n', encoding='utf-8')
        (self.data / 'settings.json').write_text('{"reindex": true}', encoding='utf-8')
        self.assertIn(f'because of "reindex" in {self.data}/settings.json', self.plan())

    def test_settings_for_a_group(self):
        """The node can read them in a group of its service or of its user, and so can the updater. If that is not so, it is in the way."""
        conf = self.base / 'node.conf'
        conf.write_text(f'datadir={self.data}\nreindex=1\n', encoding='utf-8')
        subprocess.run(['/usr/sbin/groupadd', '--system', 'upd-test-conf'], check=False, stderr=subprocess.DEVNULL)
        shutil.chown(conf, 'root', 'upd-test-conf')
        conf.chmod(0o640)
        for text in ('Group=upd-test-conf', 'SupplementaryGroups=upd-test-conf', ''):
            if not text:
                subprocess.run(['/usr/sbin/usermod', '--append', '--groups', 'upd-test-conf', USER], check=True)
            self.service('[Service]\nUser={user}\n' + text + '\nExecStart={bin}/defcond -conf=' + str(conf) + '\n', start=False)
            with self.subTest(text=text):
                self.assertIn(f'because of "reindex=1" in {conf}', self.plan())
        subprocess.run(['/usr/sbin/groupdel', 'upd-test-conf'], check=True)
        self.assertRegex(self.plan(), f'^the settings of the node cannot be read as {USER}: .*cat: {conf}: Permission denied$')
        (self.data / 'defcon.conf').chmod(0o600)
        self.service('[Service]\nUser={user}\nExecStart={bin}/defcond -datadir={data}\n', start=False)
        self.assertRegex(self.plan(), f'^the settings of the node cannot be read as {USER}: .*cat: {self.data}/defcon.conf: Permission denied$')

    def test_a_node_that_does_not_run_as_it_should(self):
        (self.data / 'defcon.conf').write_text('', encoding='utf-8')
        self.behave(crash=OLD)
        self.service('[Service]\nUser={user}\nExecStart={bin}/defcond -datadir={data}\n')
        self.wait_for(lambda: self.facts()['ActiveState'] == 'failed')
        self.assertIsNone(self.plan(), self.said)
        self.assertIn(f'  Node:     {self.name} does not run (failed)\n', self.said)
        self.assertIn('  The steps:\n    - replace the programs\n    - start the node\n', self.said)
        self.behave()
        self.service('[Service]\nUser={user}\nExecStart={bin}/defcond -datadir={data}\nExecStartPost=/bin/sleep 60\n', start=False)
        run('systemctl', 'start', '--no-block', self.name)
        self.wait_for(lambda: self.facts()['ActiveState'] == 'activating')
        self.assertIsNone(self.plan(), self.said)
        self.assertIn(f'  Node:     {self.name} is activating\n', self.said)
        self.assertIn('  The steps:\n    - stop the node, which can take many minutes and must not be interrupted\n', self.said)

    def test_two_at_once(self):
        self.service()
        self.plan()
        self.assertEqual((self.root_state / 'lock').stat().st_mode & 0o777, 0o600)  # or somebody without rights could hold it
        with (self.root_state / 'lock').open('a') as lock:
            fcntl.flock(lock, fcntl.LOCK_EX)
            self.assertEqual(self.plan(), 'the updater is at work already')


class Installed(Server):
    """The commands of the README, both services, and a plan with all of its parts. The release comes out of a directory."""

    def test_the_whole_way(self):
        places = [Path(path) for path in ('/usr/local/lib/defcon-updater', '/usr/local/bin/defcon-updater', '/etc/defcon-updater.conf', '/var/lib/defcon-updater', '/var/lib/defcon-updater-root')]
        if any(os.path.lexists(place) for place in places):
            self.skipTest('there is a defcon-updater on this machine')
        readme = (HERE / 'README.md').read_text(encoding='utf-8')

        def follow(mark):
            """Run the first block of commands after this line of the README."""
            commands = readme[readme.index(mark):].split('\n```\n')[1].replace('sudo ', '')
            ran = subprocess.run(['/bin/bash', '-exc', commands], cwd=HERE.parent.parent, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, check=False)
            self.assertEqual(ran.returncode, 0, ran.stdout.decode())

        def updater(command, expected=0):
            ran = subprocess.run(['/usr/local/bin/defcon-updater', command], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, check=False)
            self.assertEqual(ran.returncode, expected, ran.stdout.decode())
            return ran.stdout.decode()

        self.service()
        subprocess.run(['/usr/sbin/userdel', common.USER], check=True, stderr=subprocess.DEVNULL)  # the first command makes it
        self.addCleanup(make_users)
        follow('## Install it\n')
        config = Path('/etc/defcon-updater.conf')
        config.write_text(config.read_text(encoding='utf-8').replace('defcond.service', self.name), encoding='utf-8')
        self.assertIn('No check for new releases is known to have gone well.', updater('status'))
        shutil.copyfile(self.signers, '/usr/local/lib/defcon-updater/signers.json')
        drop_ins = [Path(f'/etc/systemd/system/defcon-updater-{name}.service.d') for name in ('fetch', 'download')]
        for name, directory in zip(('fetch', 'download'), drop_ins):
            directory.mkdir()
            (directory / 'test.conf').write_text(f'[Service]\nExecStart=\nExecStart=/usr/local/bin/defcon-updater {name} --from {self.state}/release\n', encoding='utf-8')
            self.addCleanup(shutil.rmtree, directory, ignore_errors=True)
            self.reload(directory / 'test.conf')
        said = updater('plan')
        self.assertIn('This server has DeFCoN 23.1.1. DeFCoN 23.1.2 is downloaded, and its signatures are checked.\n', said)
        self.assertIn(f'  Node:     {self.name}, block ', said)
        self.assertIn('in sync, masternode READY\n', said)
        self.assertIn('DeFCoN 23.1.2 is available, but NOT installed. This server has 23.1.1.', updater('status'))
        self.assertEqual(sorted(path.name for path in Path('/var/lib/defcon-updater-root').iterdir()), ['lock', 'summary-main'])
        (self.state / 'release' / test_updater.LINUX).write_bytes(b'x')
        shutil.rmtree('/var/lib/defcon-updater/release')
        self.assertIn('the download failed: defcon-linux.tgz: not the file of the release', updater('plan', 1))
        (self.state / 'release' / common.manifest.MANIFEST).unlink()
        self.assertIn('the check for a new release failed: the newest release has no release.json, and v23.1.2 had one', updater('plan', 1))
        for directory in drop_ins:
            shutil.rmtree(directory)
        follow('To remove it')
        self.assertEqual([place for place in places if os.path.lexists(place)], [])


if __name__ == '__main__':
    unittest.main()
