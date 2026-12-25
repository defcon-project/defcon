# Copyright (c) 2026 The DeFCoN Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""The node as defcon-updater finds it on the server, and what an update of it would do. Nothing in here changes the node.

This part runs as root and uses no network. What the running node says is shown, but it decides nothing about versions, files or
users: the node belongs to another user, who may not be trusted with that."""

import contextlib
import fcntl
import grp
import json
import os
from pathlib import Path, PurePosixPath
import pwd
import re
import shutil
import stat
import tarfile
import time
import zlib

from updater_common import (CONFIG, PAIR, PLATFORM, RELEASE, RESULT, SYSTEMCTL, USER, UpdaterError, installed_version, manifest, newer, not_loaded,
                            plain, run, take)

WORK = 'work'                   # in ROOT_STATE: root's own copy of the release, and the programs out of it
DOWNLOAD_UNIT = 'defcon-updater-download.service'
NEEDED, OTHERS = ('defcond', 'defcon-cli'), ('defcon-tx', 'defcon-wallet', 'defcon-qt')
FACTS = ('LoadState', 'ActiveState', 'NeedDaemonReload', 'User', 'Group', 'SupplementaryGroups', 'ExecStart', 'ControlGroup', 'Environment')
EXEC_RE = re.compile(r'\{ path=(/\S*/defcond) ; argv\[\]=(.*) ; ignore_errors=(?:yes|no) ; .*\}')
LOOK = 5                        # seconds from one look at the node to the next
GIB, MIB = 1 << 30, 1 << 20
CACHES = 4, 300, 16384          # MiB: the least dbcache of the node, what it is if nothing is said, and the most
NETWORKS = {'main': '', 'test': 'testnet3', 'regtest': 'regtest', 'devnet': 'devnet'}  # and where in its data directory a node keeps what is of one
OPTION, SAVED = 'an option', 'settings.json'  # where a setting can be, besides the sections of a file and '' for what is before them
NOT_KNOWN = 'NOT KNOWN'


class Silent(UpdaterError):
    """The node gives no answer, or none that is understood."""


class Loading(Silent):
    """The node is starting. The text is what it is doing."""


class Unit:
    """The service of the node, as systemd has it."""

    def __init__(self, name, network='main'):
        self.name, self.network, self.cgroup = name, network, ''
        facts = self.facts()
        if facts['LoadState'] != 'loaded':
            raise UpdaterError(not_loaded(name, facts['LoadState']))
        if facts['NeedDaemonReload'] != 'no':
            raise UpdaterError(f'the file of {name} was changed, and systemd does not know it yet: check the change, then run "systemctl daemon-reload"')
        start = EXEC_RE.fullmatch(facts['ExecStart'])
        if not start:
            raise UpdaterError(f'{name} does not start defcond itself, with its full path, or starts more than that')
        self.options = start.group(2).split()[1:]
        if any('$' in option for option in self.options):
            raise UpdaterError(f'{name}: an option of defcond has a variable in it, which this updater does not understand')
        if not all(option.startswith('-') for option in self.options):
            raise UpdaterError(f'{name}: an option of defcond has a space in it, which this updater does not understand')
        self.programs = Path(start.group(1)).parent.resolve()
        self.user, self.groups, home = None, (), ''  # without User= the node runs as root, and systemd sets no HOME: then it looks into /
        if facts['User']:
            try:
                entry = pwd.getpwuid(int(facts['User'])) if facts['User'].isdigit() else pwd.getpwnam(facts['User'])
                main, *more = [int(group) if group.isdigit() else grp.getgrnam(group).gr_gid
                               for group in (facts['Group'] or str(entry.pw_gid), *facts['SupplementaryGroups'].split())]
            except KeyError as e:
                raise UpdaterError(f'{name} runs as a user or in a group that this server does not have: {plain(e.args[0])}') from e
            self.user, home = entry.pw_name, entry.pw_dir
            self.groups = [main, *os.getgrouplist(self.user, main), *more]  # as systemd does it
        given = re.search(r'(?:^|\s)"?HOME=([^\s"]+)', facts['Environment'])
        self.home = given.group(1) if given else home

    def facts(self):
        """What systemd says now. ExecStart is empty if there are several: that is not understood. An update must not break off
        because systemd was busy for a moment, so it is asked more than once."""
        reason = None
        for _ in range(5):
            try:
                code, said = run([SYSTEMCTL, 'show', *(f'--property={name}' for name in FACTS), '--', self.name])
                pairs = [line.partition('=')[::2] for line in said.splitlines()]
                found = {name: value for name, value in pairs if name in FACTS}
                if code == 0 and 'ActiveState' in found:
                    self.cgroup = found.get('ControlGroup') or self.cgroup  # not every systemd knows it when the service is stopped
                    several = len([name for name, _ in pairs if name == 'ExecStart']) > 1
                    return {**dict.fromkeys(FACTS, ''), **found, **({'ExecStart': ''} if several else {})}
                reason = plain(said)
            except UpdaterError as e:
                reason = str(e)
            time.sleep(LOOK)
        raise UpdaterError(f'systemctl show {self.name}: {reason}')

    def run(self, command, timeout=60, whole=False, line=None):
        """Run a program with the rights that the node has. Below this home directory nobody can make anything, not even root: a
        defcon-cli that falls back to it leaves nothing behind."""
        return run(command, self.user, timeout, self.groups, whole, line, home='/dev/null')

    def settings(self):
        return Settings(self)

    def processes(self, inside=True):
        """The processes that run the node's program, in the service or outside of it. The service counts with its whole path: a
        user or a container can have one of the same name."""
        found = []
        for process in Path('/proc').glob('[0-9]*'):
            try:
                program = os.readlink(process / 'exe')
                groups = [line.split(':', 2)[2] for line in (process / 'cgroup').read_text(encoding='utf-8', errors='replace').splitlines()]
            except PermissionError as e:
                raise UpdaterError('root cannot see on this server which programs run') from e
            except OSError:
                continue  # it has ended, or it is the kernel's
            ours = bool(self.cgroup) and any(f'{group}/'.startswith(f'{self.cgroup}/') for group in groups)
            if program in (f'{self.programs}/defcond', f'{self.programs}/defcond (deleted)') and inside == ours:
                found.append(int(process.name))
        return sorted(found)


def number(value, bits=32):
    """A value as the node reads it where a number belongs. What does not begin with one, or with one too large, is 0."""
    found = re.match(r'([-+]?)0*([0-9]{1,20})(?![0-9])', value.strip())
    result = int(''.join(found.groups())) if found else 0
    return result if -(1 << bits - 1) <= result < 1 << bits - 1 else 0


def is_on(value):
    """Whether the node takes a switch with this value for on. Without a value it is."""
    return isinstance(value, str) and (value == '' or number(value) != 0)


class Settings:
    """The settings of the node, by its own rules (src/util/system.cpp and settings.cpp): an option counts before what is saved in
    settings.json, that before the section of the network in the files, and that before what is there for all networks. The files are
    read with the rights of the node."""

    def __init__(self, unit):
        self.unit, self.lines, self.base, self.lists = unit, [], None, {}  # (where, name, value, how it is written there), and what is a list in settings.json
        for option in unit.options:
            name, _, value = option.lstrip('-').partition('=')
            self.add(OPTION, name, value, f'"{plain(option)}" in {unit.name}')
        conf, _ = self.get('conf', [OPTION])
        self.read(conf or 'defcon.conf', conf is not None)
        if not self.values(OPTION, 'includeconf'):  # an option can only forbid it
            for value, _ in self.values(self.chain(), 'includeconf') + self.values('', 'includeconf'):
                if value:
                    self.read(value, True)
        self.network = self.chain()
        self.chain(self.network)  # the node looks once more when it knows its network, and does not start if there is another one in that section
        self.data = self.directory([OPTION, self.network, ''])
        name = self.text('devnet')
        self.own = self.data / (NETWORKS[self.network] + (f'-{name}' if self.network == 'devnet' and name else ''))
        self.read_saved()
        if self.network == 'devnet' and len(self.every('devnet')) > 1:
            raise UpdaterError('the node would not start again, because its settings name more than one devnet')

    def add(self, where, name, value, text):
        if name.startswith('no'):  # -noX is X=0, and -noX=0 is X=1
            name, value = name[2:], not is_on(value) and '1'
        self.lines.append((where, name, value, text))

    def cat(self, path, needed=False):
        """What is in a file, or None if it is not there. The node does not start without one that is needed."""
        try:
            code, said = self.unit.run(['/bin/cat', '--', path], whole=True)
        except UpdaterError as e:
            code, said = 1, f'{path}: {e}'
        if code != 0 and (needed or os.path.exists(path)):
            raise UpdaterError(f'the settings of the node cannot be read as {self.unit.user or "root"}: {plain(said)}')
        return said if code == 0 else None

    def read(self, name, needed):
        """Take the lines of a file."""
        if not name.startswith('/'):
            self.base = self.base or self.directory([OPTION, ''])  # where the first one of these names was looked for, all others are
        path, section = (self.base or Path('/')) / name, ''
        for line in (self.cat(path, needed) or '').split('\n'):
            text = line.partition('#')[0].strip()
            if text.startswith('[') and text.endswith(']'):
                section = f'{text[1:-1]}.'
            elif text:
                key, there, value = text.partition('=')
                if not there or text.startswith('-') or '#' in line and 'rpcpassword' in key:  # what is in the line may be secret
                    raise UpdaterError(f'the node would not start again, because it does not take the line "{plain(key.split()[0])}..." in {plain(path)}')
                where, dot, name = f'{section}{key.strip()}'.partition('.')
                self.add(where if dot else '', name if dot else where, value.strip(), f'"{plain(line)}" in {plain(path)}')

    def read_saved(self):
        """Take what the node has saved itself. A "no..." has no meaning there, and a null stands for what the node does if nothing is said."""
        name, _ = self.get('settings')
        path = Path(os.path.normpath(self.own / (name or 'settings.json')))
        said = None if name is False else self.cat(path)
        try:
            saved = json.loads(said, object_pairs_hook=tuple) if said else ()  # the pairs of an object
            if not isinstance(saved, tuple) or len(dict(saved)) != len(saved):
                raise ValueError('no object, or one with the same name twice')
        except (ValueError, RecursionError) as e:
            raise UpdaterError(f'the node would not start again, because of {plain(path)}: {plain(e)}') from e
        for name, values in saved:
            if isinstance(values, list):
                self.lists[name] = f'"{plain(name)}" in {plain(path)}'
            for value in values if isinstance(values, list) else [values]:
                if value is None or isinstance(value, (str, int, float)):
                    self.lines.append((SAVED, name, value if value is None or value is False else '1' if value is True else str(value), f'"{plain(name)}" in {plain(path)}'))

    def values(self, where, name):
        """What is said of a setting in one place. A "no..." makes void what comes before it, and counts itself if it is the last."""
        found = [(value, text) for there, key, value, text in self.lines if (there, key) == (where, name)]
        last = max((i for i, (value, _) in enumerate(found) if value is False), default=-1)
        return found[last + 1:] or found[last:]

    def get(self, name, places=None):
        """The value that counts, and how it is written. It is False after a "no...", and None if there is nothing."""
        for where in places or [OPTION, SAVED, self.network, '']:
            if where == SAVED and name in self.lists:
                raise UpdaterError(f'the node would not start again, because {self.lists[name]} is a list')
            values = self.values(where, name)
            if values:
                return values[-1 if where in (OPTION, SAVED) else 0]  # of the lines in the files it is the first one
        return None, None

    def every(self, name, places=None):
        """The values of a setting that can be there more than once. After a "no..." only those of the files count, if there was one before."""
        found, complete, emptied = [], False, False
        for where in places or [OPTION, SAVED, self.network, '']:
            values = [value for value, _ in self.values(where, name)]
            if not complete or where not in (OPTION, SAVED) and not emptied:
                found += [value for value in values if value not in (None, False)]
            complete = complete or any((there, key) == (where, name) and value is False for there, key, value, _ in self.lines)
            emptied = emptied or values[-1:] == [False] and not found
        return found

    def text(self, name, otherwise=''):
        value, _ = self.get(name)
        return otherwise if value is None else value or ('0' if value is False else '')

    def addresses(self):
        """Where the node may listen for questions, for defcon-cli: on this server alone, or, if others are allowed to ask, where rpcbind
        says. Those on this server itself come first. The node goes on if it cannot listen at one of them."""
        places = [OPTION, SAVED, self.network, *([''] if self.network == 'main' else [])]  # these are not for every network
        port, binds = self.get('rpcport', places)[0], [value for value in self.every('rpcbind', places) if value]
        if not binds or 'rpcallowip' not in self.lists and self.get('rpcallowip')[0] is None:
            binds = ['127.0.0.1']
        found = []
        for bind in binds:
            parts = re.fullmatch(r'\[(.*)\](?::([0-9]+))?|([^:]*)(?::([0-9]+))?|(.*)', bind)
            host, own = parts[1] or parts[3] or parts[5] or '', parts[2] or parts[4]
            host = {'0.0.0.0': '127.0.0.1', '::': '::1'}.get(host, host)
            found.append((not host.startswith('127.') and host not in ('::1', 'localhost'), len(found), f'[{host}]' if ':' in host else host, own or port))
        return [[f'-rpcconnect={host}', *([f'-rpcport={port}'] if port else [])] for _, _, host, port in sorted(found)]

    def directory(self, places):
        value, text = self.get('datadir', places)
        path = value or f'{self.unit.home}/.defcon'
        if not path.startswith('/'):
            raise UpdaterError(f'the data directory of the node has no full path in {text if value else f"the HOME of {self.unit.name}"}, which this updater does not understand')
        return Path(os.path.normpath(path))

    def chain(self, *more):
        """The network, from the options and from what is there for all. Here the last line of the files counts, and no "no..." among the options."""
        def last(name):
            for where in (OPTION, ''):
                value = (self.values(where, name) or [(None, None)])[-1][0]
                if value is not None and not (value is False and where == OPTION):
                    return value
            return None

        chain, _ = self.get('chain', [OPTION, *more, ''])
        named = ['devnet'] if last('devnet') not in (None, False) else []
        named += [name for name, there in (('regtest', is_on(last('regtest'))), ('test', is_on(last('testnet'))), (chain, chain is not None)) if there]
        if len(named) > 1 or named and named[0] not in NETWORKS or chain == 'devnet':
            raise UpdaterError(f'the node would not start again, because its settings do not name one network, but {plain(" and ".join(map(str, named)))}')
        return named[0] if named else 'main'


def numbers(answer, *names):
    values = [answer.get(name) for name in names]
    if not all(type(value) is int and 0 <= value < 1 << 32 for value in values):
        raise Silent(f'an answer without {" and ".join(names)}')
    return values


class Node:
    """What the node says about itself. defcon-cli reads the settings of the node otherwise: it writes that file if it is not there,
    and does what is in it. So it is told that there is none, and all that it has to know."""

    def __init__(self, unit, settings=None):
        self.unit, settings = unit, settings or unit.settings()
        self.password, self.cookie = settings.text('rpcpassword') or None, settings.own / settings.text('rpccookiefile', '.cookie')
        if self.password and '\n' in self.password:
            raise UpdaterError('the rpcpassword of the node has a line break in it, which this updater does not understand')
        self.places, self.answered = settings.addresses(), False
        self.command = [unit.programs / 'defcon-cli', '-conf=/dev/null', '-rpcclienttimeout=20',
                        *({'main': [], 'test': ['-testnet'], 'regtest': ['-regtest'], 'devnet': [f'-devnet={settings.text("devnet")}']}[settings.network]), f'-rpccookiefile={self.cookie}',
                        *([f'-rpcuser={settings.text("rpcuser")}', '-stdinrpcpass'] if self.password else [])]

    def ask(self, *question):
        for _ in tuple(self.places):
            try:
                code, said = self.unit.run([*self.command, *self.places[0], *question], timeout=30, line=self.password)
            except UpdaterError as e:  # on a server that is very busy
                raise Silent(str(e)) from e
            if code == 0 or 'Could not connect' not in said or self.answered:  # at the next address there may be another node
                break
            self.places.append(self.places.pop(0))
        if code == 28:
            raise Loading(plain(said.partition('error message:')[2]) or 'starting')
        if 'Could not locate RPC credentials' in said:  # it would name /dev/null as the file of settings
            raise Silent(f'it wants a login, but its settings have no rpcpassword, and {self.cookie} cannot be read')
        if code != 0:
            raise Silent(plain(said) or 'no answer')
        try:
            answer = json.loads(said)
        except (ValueError, RecursionError) as e:
            raise Silent(f'{question[0]}: {plain(e)}') from e
        if not isinstance(answer, dict):
            raise Silent(f'{question[0]}: an answer that is not understood')
        self.answered = True
        return answer

    def state(self):
        """The height, whether the node is in sync (None if it does not say so), and the state of its masternode: None if it has none."""
        about, network = self.ask('getblockchaininfo'), self.unit.network
        [height] = numbers(about, 'blocks')
        chain = plain(about.get('chain'), 40)
        if chain != network and not (network == 'devnet' and chain.startswith('devnet')):
            raise UpdaterError(f'the node that answers is one of the network {chain}, and {CONFIG} says {network}')
        try:
            synced = self.ask('mnsync', 'status').get('IsSynced')
            synced = synced if isinstance(synced, bool) else None
        except Loading:
            raise
        except Silent:
            synced = None
        try:
            state = plain(self.ask('masternode', 'status').get('state'), 40)
        except Loading:
            raise
        except Silent as e:
            state = None if 'does not run an active masternode' in str(e) else f'{NOT_KNOWN}: {e}'
        return height, synced, state


def only_root_in(group):
    """Whether nobody else belongs to the group. Debian's "staff" owns /usr/local on servers that were installed long ago."""
    try:
        members = grp.getgrgid(group).gr_mem
    except KeyError:
        members = []
    return not set(members) - {'root'} and all(user.pw_uid == 0 or user.pw_gid != group for user in pwd.getpwall())


def has_list(path):
    """Whether there is an access list. Then the permissions of the group stand for everybody who is named in it."""
    try:
        return 'system.posix_acl_access' in os.listxattr(path)
    except OSError:  # a file system that has none
        return False


def only_roots(path):
    """Refuse a program that somebody other than root could change: whoever can do that would be the one who starts it."""
    for part in (path, *path.parents):
        try:
            info = part.lstat()
        except OSError as e:
            raise UpdaterError(f'{part}: {e.strerror}') from e
        if stat.S_ISLNK(info.st_mode):
            raise UpdaterError(f'{part} is a link, and only programs that are there themselves can be replaced')
        if info.st_uid != 0 or info.st_mode & stat.S_IWOTH or info.st_mode & stat.S_IWGRP and (has_list(part) or not only_root_in(info.st_gid)):
            raise UpdaterError(f'{part} can be changed by others than root (owner {info.st_uid}, group {info.st_gid}, mode {stat.S_IMODE(info.st_mode):o}), '
                               'and only programs that belong to root alone can be replaced')


def check_rooms(wanted):
    """Refuse when a disk has too little room for all that is wanted there: a list of (directory, bytes)."""
    disks = {}
    for directory, size in wanted:
        if directory.exists():
            place = disks.setdefault(os.stat(directory).st_dev, [directory, 0])
            place[1] += size
    for directory, needed in disks.values():
        free = shutil.disk_usage(directory).free
        if free < needed:
            raise UpdaterError(f'too little room on the disk of {directory}: {free // MIB} MiB are free, and {-(-needed // MIB)} MiB have to be')


def reserve(settings):
    """The bytes the node may ask for at once when it stops: it writes its caches out, and it breaks off if there is no room."""
    least, usual, most = CACHES
    return GIB + 2 * MIB * min(max(number(settings.text('dbcache', str(usual)), 64), least), most)


def get_release(state, root_state, say):
    """Have the newest release downloaded, by the service that does it without rights."""
    say('Getting the newest release. This can take some minutes.')
    run(['/bin/rm', '-f', '--', state / RESULT], USER)  # of an earlier time. Root itself does nothing in that directory
    code, said = run([SYSTEMCTL, 'start', DOWNLOAD_UNIT], timeout=3700)
    try:
        take(state, RESULT, 1 << 16, root_state / WORK / RESULT)
        said = manifest.read_json(root_state / WORK / RESULT)[1]['text']
    except (UpdaterError, manifest.BadRelease, KeyError, TypeError):
        pass  # then there is only what systemd says
    if code != 0:
        raise UpdaterError(f'{plain(said)}. See "journalctl -u {DOWNLOAD_UNIT}"')


def unpack(config, state, root_state, signers, installed, summary):
    """Root's own copy of the release that was downloaded, checked, with its programs unpacked and tried. Returns the manifest
    and the hashes of the programs."""
    work = root_state / WORK
    for name in PAIR:
        take(state / RELEASE, name, manifest.MAX_JSON, work / name)
    data, _, _ = manifest.verify_manifest(work, config.network, signers)
    version = data['version']
    if not newer(version, installed):
        raise UpdaterError(f'there is nothing to install: this server has {installed}, and the newest release that is downloaded is {version}')
    if newer(summary['version'], version):
        raise UpdaterError(f'the newest release is {version} now, but {summary["version"]} was seen before')
    if version in summary['withdrawn']:
        raise UpdaterError(f'the newest release is {version}, which was withdrawn')
    package = [p for p in data['packages'] if p['platform'] == PLATFORM][:1]
    binaries = package[0]['binaries'] if package else {}
    names = [name for name in NEEDED + OTHERS if name in binaries]
    if not set(NEEDED) <= set(names):
        raise UpdaterError(f'{version} does not list {" and ".join(NEEDED)} for {PLATFORM}')
    check_rooms([(work, 6 * package[0]['size'])])
    take(state / RELEASE, package[0]['file'], package[0]['size'], work / package[0]['file'])
    manifest.verify(work, config.network, version, signers, PLATFORM)
    try:
        with tarfile.open(work / package[0]['file'], 'r:gz') as archive:
            for member in archive:
                path = PurePosixPath(member.name)
                if len(path.parts) == 2 and path.name in names and member.isreg():
                    with archive.extractfile(member) as program, (work / path.name).open('xb') as copy:
                        shutil.copyfileobj(program, copy, 1 << 20)
                    (work / path.name).chmod(0o755)
    except (tarfile.TarError, EOFError, zlib.error, OSError) as e:
        raise UpdaterError(f'{package[0]["file"]} cannot be unpacked: {plain(e)}') from e
    for name in names:
        if manifest.hash_file(work / name) != binaries[name]:
            raise UpdaterError(f'{name}: not the program of the release')
    tried = installed_version(work)
    if tried != version:
        raise UpdaterError(f'the new defcond says that it is {tried}, not {version}')
    return data, {name: binaries[name] for name in names}


def ask_state(unit, settings):
    """What the node says of itself, or why it does not. One that was just started, or is busy, may need a moment. An answer without
    all of it is better than none."""
    part = reason = None
    for _ in range(3):
        try:
            says = Node(unit, settings).state()
            if says[1] is not None:
                return says
            part = says
        except Silent as e:
            reason = plain(e)
        time.sleep(LOOK)
    return part or reason


def has_to_wait(says):
    """Whether a masternode is in service, for which a moment between two quorum rounds has to be found."""
    return isinstance(says, tuple) and says[1] is not False and says[2] is not None and says[2].startswith(('READY', NOT_KNOWN))


def survey(unit):
    """The programs that are there, whether the node runs, what it says, its data directory and the room it may need there. Raises
    UpdaterError if its programs cannot be replaced."""
    present = [name for name in NEEDED + OTHERS if name in NEEDED or os.path.lexists(unit.programs / name)]
    for name in present:
        only_roots(unit.programs / name)
    active = unit.facts()['ActiveState']
    if active == 'deactivating':
        raise UpdaterError(f'{unit.name} is just stopping: try again when it has stopped')
    settings = unit.settings()
    if settings.network != unit.network:
        raise UpdaterError(f'the node is one of the network {settings.network}, and {CONFIG} says {unit.network}')
    for name in ('reindex', 'reindex-chainstate'):
        value, where = settings.get(name)
        if is_on(value):
            raise UpdaterError(f'at its next start the node would build its database anew, for many hours, because of {where}. Remove that first')
    return present, active, ask_state(unit, settings) if active == 'active' else None, (settings.data, reserve(settings))


def show(unit, names, active, says, waits, starts, say):
    """The node as it is, and the steps of an update."""
    runs = active not in ('inactive', 'failed')
    if isinstance(says, tuple):
        height, synced, state = says
        say(f'  Node:     {unit.name}, block {height}, {"in sync" if synced else "NOT in sync" if synced is False else "NOT KNOWN whether in sync"}, ' + (f'masternode {state}' if state else 'no masternode'))
    elif active == 'active':
        say(f'  Node:     {unit.name} runs, but does not answer: {says}')
    elif runs:
        say(f'  Node:     {unit.name} is {active}')
    else:
        say(f'  Node:     {unit.name} does not run ({active})')
    say(f'  Programs: {", ".join(names)}, in {unit.programs}')
    for process in unit.processes(inside=False):
        say(f'  Note:     process {process} runs defcond outside of {unit.name}. It goes on with the program it has until it is started again.')
    say('  The steps:')
    if waits:
        say('    - wait for a good moment between two quorum rounds')
    if runs:
        say('    - stop the node, which can take many minutes and must not be interrupted')
    say('    - replace the programs')
    if starts:
        say('    - start the node')
    else:
        say('    - leave the node stopped, as it is')


def plan(config, state, root_state, signers, summary, say):
    """Look at everything an update depends on, and say what it would do. Raises UpdaterError with what is in the way."""
    unit = Unit(config.unit, config.network)
    installed = installed_version(unit.programs)
    if not summary['version']:
        raise UpdaterError('there is nothing to install: the newest release has no signed manifest')
    if not newer(summary['version'], installed):
        raise UpdaterError(f'there is nothing to install: this server has {installed}, and the newest signed release is {summary["version"]}')
    present, _, _, room = survey(unit)  # what is in the way is said before anything is downloaded
    hashes = {name: manifest.hash_file(unit.programs / name) for name in present}
    work = root_state / WORK
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir()
    work.chmod(0o755)
    check_rooms([room, (state.parent, GIB)])
    get_release(state, root_state, say)
    data, binaries = unpack(config, state, root_state, signers, installed, summary)
    unit, before = Unit(config.unit, config.network), unit  # all that may have taken a while
    present, active, says, room = survey(unit)
    if unit.programs != before.programs or installed_version(unit.programs) != installed or hashes != {name: manifest.hash_file(unit.programs / name) for name in present}:
        raise UpdaterError(f'the programs of {unit.name} were changed meanwhile: try again')
    names = [name for name in present if name in binaries]
    new, old = sum((work / name).stat().st_size for name in names), sum((unit.programs / name).stat().st_size for name in names)
    check_rooms([room, (unit.programs, new + 16 * MIB), (root_state, old + 16 * MIB)])
    before = says if isinstance(says, tuple) else None
    waits, starts = has_to_wait(says), active != 'inactive'
    say(f'This server has DeFCoN {installed}. DeFCoN {data["version"]} is downloaded, and its signatures are checked.')
    show(unit, names, active, says, waits, starts, say)
    left_out = [name for name in present if name not in binaries]
    if left_out:
        say(f'  Note:     {", ".join(left_out)} is not in this release and stays as it is.')
    block = manifest.replace_before(data, installed)
    if block and before and before[0] >= block:
        say(f'  WARNING:  {installed} had to be replaced before block {block}, and the node is past it. After the update it may ask for "-reindex", which takes many hours.')


@contextlib.contextmanager
def alone(root_state):
    """One at a time. What was unpacked goes at the end."""
    # only root can open the file: whoever can do that can hold the lock
    with open(os.open(root_state / 'lock', os.O_RDWR | os.O_CREAT | os.O_NOFOLLOW | os.O_CLOEXEC, 0o600), 'w', encoding='utf-8') as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError as e:
            raise UpdaterError('the updater is at work already') from e
        try:
            yield
        finally:
            shutil.rmtree(root_state / WORK, ignore_errors=True)


def only_plan(config, state, root_state, signers, summary):
    """Say what an update would do. Raises UpdaterError with what is in its way. Returns the exit status, 0."""
    def say(text):
        print(text, flush=True)  # what is in the way goes to the other stream, and comes after this

    with alone(root_state):
        plan(config, state, root_state, signers, summary, say)
    say('Nothing was changed. The update itself is done by hand, as the release notes describe.')
    return 0
