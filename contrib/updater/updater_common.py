# Copyright (c) 2026 The DeFCoN Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""What the parts of defcon-updater share: places, the configuration, the installed version and texts that are safe to print."""

import configparser
import contextlib
import hashlib
import json
import os
from pathlib import Path
import pwd
import re
import selectors
import signal
import stat
import subprocess
import sys
import tempfile
import time

try:
    import release_manifest as manifest
except ImportError:  # in the source tree the manifest tool has a directory of its own; installed, the files are together
    sys.path.insert(1, str(Path(__file__).resolve().parent.parent / 'release-manifest'))
    import release_manifest as manifest

CONFIG = Path('/etc/defcon-updater.conf')
USER = 'defcon-updater'         # who asks the server
# What that user has found, for root. It is in memory: systemd makes the directory for a check, and removes it after root was there.
HANDOVER = Path('/run/defcon-updater-fetch')
RESULT = 'result.json'          # in there: how the check went
SEEN = 'seen.json'              # in there: the manifest of the newest release and its signatures, as one file: they belong together
ROOT_STATE = Path('/var/lib/defcon-updater-root')  # written by root only: what is known of the releases
STATE = Path('/var/lib/defcon-updater')            # of the user of the updater
RELEASE = 'release'             # in there: the files of the newest release, once they were asked for
PLATFORM = 'linux64'            # the name of the Linux archive in the manifest
MEMORY = Path('/run')           # where root makes its own copies of what it checks
SIGNERS = Path(manifest.__file__).resolve().parent / 'signers.json'
PAIR = (manifest.MANIFEST, manifest.SIGNATURES)
OUTPUT = 1 << 16                # bytes that are kept of what a program prints

SYSTEMCTL = '/usr/bin/systemctl'
# Programs are started by their full path, with this environment only, without a terminal.
ENVIRONMENT = {'PATH': '/usr/sbin:/usr/bin:/sbin:/bin', 'LC_ALL': 'C', 'HOME': '/'}
UNIT_RE = re.compile(r'[A-Za-z0-9][A-Za-z0-9:_.@\\-]{0,200}\.service')


class UpdaterError(Exception):
    """The updater cannot go on; the text says why."""


def plain(text, limit=300):
    """A text from elsewhere (the network, a program, a file) for a terminal or a log: one short line, no control characters."""
    text = ''.join(c if c.isprintable() else ' ' for c in str(text)[:4 * limit])
    text = ' '.join(text.split())
    return text if len(text) <= limit else text[:limit] + '...'


def run(command, user=None, timeout=60, groups=(), whole=False, line=None, home='/'):
    """Run a program. Returns its exit status and the first 64 KiB of what it prints; if the whole of it is asked for, more is an
    error. As root, `user` is who it runs as, in the groups with these numbers, the main one first, or only in the user's main one:
    programs that read files of the node, or that only have to say something, never run as root unless the node does. `line` is what
    it can read from its input, where nobody else sees it."""
    become, given = None, subprocess.DEVNULL
    if user and os.geteuid() == 0:
        try:
            entry = pwd.getpwnam(user)
        except KeyError as e:
            raise UpdaterError(f'{command[0]}: there is no user {user} to run it') from e

        def become():
            os.setgroups(list(groups))
            os.setgid(groups[0] if groups else entry.pw_gid)
            os.setuid(entry.pw_uid)

    try:
        if line is not None:
            given = os.memfd_create('line')  # it is in memory only
            os.write(given, line.encode('utf-8', 'surrogateescape') + b'\n')
            os.lseek(given, 0, os.SEEK_SET)
        process = subprocess.Popen([str(c) for c in command], stdin=given, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                   env={**ENVIRONMENT, 'HOME': home}, cwd='/', start_new_session=True, preexec_fn=become)
    except (OSError, subprocess.SubprocessError) as e:
        raise UpdaterError(f'{command[0]}: {plain(e)}') from e
    finally:
        if given != subprocess.DEVNULL:
            os.close(given)
    said, end = b'', time.monotonic() + timeout
    try:
        with process.stdout as pipe, selectors.DefaultSelector() as ready:
            ready.register(pipe, selectors.EVENT_READ)
            while True:
                left = end - time.monotonic()
                if left <= 0 or not ready.select(left):
                    raise subprocess.TimeoutExpired(command[0], timeout)
                block = os.read(pipe.fileno(), OUTPUT)
                if not block:
                    break
                if whole and len(said) + len(block) > OUTPUT:
                    raise UpdaterError(f'{command[0]}: it prints more than {OUTPUT >> 10} KiB')
                said += block[:OUTPUT - len(said)]
        left = end - time.monotonic()
        if left <= 0:
            raise subprocess.TimeoutExpired(command[0], timeout)
        process.wait(left)
        if time.monotonic() > end:
            raise subprocess.TimeoutExpired(command[0], timeout)
    except BaseException as e:
        with contextlib.suppress(ProcessLookupError):
            os.killpg(process.pid, signal.SIGKILL)  # with what it has started, unless that has left its group
        process.wait()
        if isinstance(e, subprocess.TimeoutExpired):
            raise UpdaterError(f'{command[0]}: it did not end within {timeout} seconds') from e
        if isinstance(e, OSError):
            raise UpdaterError(f'{command[0]}: {plain(e)}') from e
        raise
    return process.returncode, said.decode('utf-8', 'surrogateescape' if whole else 'replace')


class Config:
    """/etc/defcon-updater.conf, which is for root to change."""

    def __init__(self, path=CONFIG):
        parser = configparser.ConfigParser(interpolation=None)
        try:
            with open(path, encoding='utf-8') as f:
                parser.read_file(f)
            section = parser['updater']
            self.network, self.unit = section['network'], section['unit']
            self.programs, self.hook = section.get('programs'), section.get('hook')
        except (OSError, UnicodeDecodeError, configparser.Error, KeyError) as e:
            raise UpdaterError(f'{path}: {plain(e)}') from e
        if self.network not in manifest.P2PKH_VERSION:
            raise UpdaterError(f'{path}: network {self.network!r} is not known')
        if not UNIT_RE.fullmatch(self.unit):
            raise UpdaterError(f'{path}: unit {self.unit!r} is not a service')
        if not all(value is None or Path(value).is_absolute() for value in (self.programs, self.hook)):
            raise UpdaterError(f'{path}: a path has to be a full one')


def not_loaded(unit, state):
    """Why there is no such service to work with."""
    return f'there is no service {unit} here' if state == 'not-found' else f'systemd cannot use the file of {unit} ({plain(state)}): see "systemctl status {unit}"'


def node_programs(config, timeout=60):
    """The directory of the node's programs: that of the configuration if it has one, or else the one the service has now."""
    if config.programs:
        return Path(config.programs)
    status, said = run([SYSTEMCTL, 'show', '--property=LoadState', '--property=ExecStart', '--', config.unit], timeout=timeout)
    state = re.search('^LoadState=(.*)$', said, re.MULTILINE)
    if status != 0 or not state:
        raise UpdaterError(f'systemctl show {config.unit}: {plain(said)}')
    if state.group(1) != 'loaded':
        raise UpdaterError(not_loaded(config.unit, state.group(1)))
    programs = re.findall(r'^ExecStart=\{ path=(.*?) ; argv\[\]=', said, re.MULTILINE)
    if len(programs) != 1 or not re.fullmatch('/(.*/)?defcond', programs[0]):
        raise UpdaterError(f'{config.unit} does not start defcond itself, with its full path, but {plain(", ".join(programs)) or "nothing"}')
    return Path(programs[0]).parent


@contextlib.contextmanager
def within_reach(daemon):
    """Root gives a program a place where the user of the updater can start it, for as long as that takes: with a second name, or as
    a copy if it is on another disk or not for everybody. Others may be able to write where the program is, so root follows no link
    to anywhere else, and lets out nothing that is not a program."""
    directory = daemon.parent.resolve()
    program = directory / os.readlink(daemon) if daemon.is_symlink() else directory / daemon.name
    if program.parent != directory:
        raise UpdaterError(f'{daemon} is a link to {plain(program)}: name that directory in {CONFIG}, as "programs"')
    with tempfile.TemporaryDirectory(prefix='ask-', dir=ROOT_STATE) as place:
        group, there = pwd.getpwnam(USER).pw_gid, Path(place) / 'defcond'
        os.chown(place, -1, group)
        os.chmod(place, 0o750)
        with contextlib.suppress(OSError):
            os.link(program, there, follow_symlinks=False)
            mode = there.lstat().st_mode
            if not stat.S_ISREG(mode) or mode & 0o005 != 0o005:
                there.unlink()
        if not there.exists():
            take(directory, program.name, 1 << 28, there, 0o100)
            os.chown(there, -1, group)
            there.chmod(0o750)
        yield there


def installed_version(programs, timeout=60):
    """The version of the daemon in the directory, as it says itself. Root lets the user of the updater ask it."""
    daemon = programs / 'defcond'
    try:
        status, said = run([daemon, '-version'], USER, timeout)
    except UpdaterError as e:
        if os.geteuid() != 0 or not isinstance(e.__cause__, PermissionError):
            raise
        with within_reach(daemon) as program:  # that user cannot go there, as in /root
            status, said = run([program, '-version'], USER, timeout)
    first = said.partition('\n')[0]
    match = re.fullmatch(r'DeFCoN version v([0-9.]+)', first)
    if status != 0 or not match:
        raise UpdaterError(f'{daemon} -version does not give the version of a release: {plain(first)}')
    manifest.version_key(match.group(1))
    return match.group(1)


def newer(version, than):
    return manifest.version_key(version) > manifest.version_key(than)


def write_down(path, data):
    """Write a file of root's own, for everybody to read. It is replaced as a whole: a power cut leaves the old one or the new one.
    The first line is the hash of the rest."""
    content = json.dumps(data, indent=1).encode('ascii')
    temporary = path.with_name(path.name + '.new')
    try:
        with temporary.open('wb') as f:
            f.write(hashlib.sha256(content).hexdigest().encode('ascii') + b'\n' + content)
            os.fchmod(f.fileno(), 0o644)
            f.flush()
            os.fsync(f.fileno())
        temporary.replace(path)
    finally:
        temporary.unlink(missing_ok=True)
    directory = os.open(path.parent, os.O_RDONLY | os.O_DIRECTORY)
    try:
        os.fsync(directory)
    finally:
        os.close(directory)


def read_back(path):
    """What write_down() has written there, or None if there is no such file. A damaged one is refused, whatever it says."""
    try:
        digest, _, content = path.read_bytes().partition(b'\n')
    except FileNotFoundError:
        return None
    if digest != hashlib.sha256(content).hexdigest().encode('ascii'):
        raise UpdaterError(f'{path} is damaged. Remove it to begin anew')
    return json.loads(content)


def unfold(path, directory):
    """Write the manifest and its signatures out of the file that holds both, as the two files they were."""
    _, pair = manifest.read_json(path)
    try:
        if set(pair) != set(PAIR):
            raise ValueError('other names')
        for name in PAIR:
            (directory / name).write_bytes(pair[name].encode('utf-8'))
    except (TypeError, AttributeError, ValueError) as e:
        raise UpdaterError(f'{path.name}: not a manifest with its signatures') from e


def take(directory, name, limit, target, mode=0):
    """Copy a file out of a directory that somebody else can write to. Follows no link, also not in the place of the directory,
    waits for nothing, and takes only a regular file with these permissions and of at most `limit` bytes. What is in the copy is
    still to be checked."""
    flags = os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK | os.O_CLOEXEC
    try:
        folder = os.open(directory, flags | os.O_DIRECTORY)
        try:
            source = os.open(name, flags, dir_fd=folder)
        finally:
            os.close(folder)
    except OSError as e:
        raise UpdaterError(f'{name}: {e.strerror}') from e
    with os.fdopen(source, 'rb') as f, target.open('xb') as copy:
        found = os.fstat(source).st_mode
        if not stat.S_ISREG(found):
            raise UpdaterError(f'{name}: not a regular file')
        if found & mode != mode:
            raise UpdaterError(f'{name}: not a program')
        while limit >= 0:
            block = f.read(min(1 << 20, limit + 1))
            if not block:
                return
            limit -= len(block)
            copy.write(block)
    raise UpdaterError(f'{name}: too large')
