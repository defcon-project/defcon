# Copyright (c) 2026 The DeFCoN Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""What the parts of defcon-updater share: places, the configuration, and texts that are safe to print."""

import configparser
import contextlib
import os
from pathlib import Path
import pwd
import re
import selectors
import signal
import subprocess
import sys
import time

try:
    import release_manifest as manifest
except ImportError:  # in the source tree the manifest tool has a directory of its own; installed, the files are together
    sys.path.insert(1, str(Path(__file__).resolve().parent.parent / 'release-manifest'))
    import release_manifest as manifest

VERSION = 1                     # of the updater itself, one higher with every change of it that is published
CONFIG = Path('/etc/defcon-updater.conf')
USER = 'defcon-updater'         # who asks the server
# What that user has found, for root. It is in memory: systemd makes the directory for a check, and removes it after root was there.
HANDOVER = Path('/run/defcon-updater-fetch')
RESULT = 'result.json'          # in there: how the check went
SEEN = 'seen.json'              # in there: the manifest of the newest release and its signatures, as one file: they belong together
SIGNERS = Path(manifest.__file__).resolve().parent / 'signers.json'
PAIR = (manifest.MANIFEST, manifest.SIGNATURES)
OUTPUT = 1 << 16                # bytes that are kept of what a program prints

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


def run(command, user=None, timeout=60):
    """Run a program. Returns its exit status and the first 64 KiB of what it prints. As root, `user` is who it runs as: programs
    that read files of the node, or that only have to say something, never run as root."""
    become = None
    if user and os.geteuid() == 0:
        try:
            entry = pwd.getpwnam(user)
        except KeyError as e:
            raise UpdaterError(f'{command[0]}: there is no user {user} to run it') from e

        def become():
            os.setgroups([])
            os.setgid(entry.pw_gid)
            os.setuid(entry.pw_uid)

    try:
        process = subprocess.Popen([str(c) for c in command], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                   env=ENVIRONMENT, cwd='/', start_new_session=True, preexec_fn=become)
    except (OSError, subprocess.SubprocessError) as e:
        raise UpdaterError(f'{command[0]}: {plain(e)}') from e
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
                said += block[:OUTPUT - len(said)]
        left = end - time.monotonic()
        if left <= 0:
            raise subprocess.TimeoutExpired(command[0], timeout)
        process.wait(left)
    except BaseException as e:
        with contextlib.suppress(ProcessLookupError):
            os.killpg(process.pid, signal.SIGKILL)  # and all it has started: it has a session of its own
        process.wait()
        if isinstance(e, subprocess.TimeoutExpired):
            raise UpdaterError(f'{command[0]}: it did not end within {timeout} seconds') from e
        if isinstance(e, OSError):
            raise UpdaterError(f'{command[0]}: {plain(e)}') from e
        raise
    return process.returncode, said.decode('utf-8', 'replace')


class Config:
    """/etc/defcon-updater.conf: written by the installer, for root to change."""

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
