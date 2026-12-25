# Copyright (c) 2026 The DeFCoN Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""The part of defcon-updater that uses the network. It runs without privileges.

Once a day it asks for the manifest of the newest release, and hands it over when its signatures are good, without writing anything to
the disk. When the operator asks for it, it gets the files of that release as well, and keeps them until there is a newer one. Which releases it has seen it does not remember: root checks all of it again, and judges whether the release is older than one before."""

import http.client
import json
import os
from pathlib import Path
import shutil
import ssl
import tempfile
import time
import urllib.error
import urllib.request

from updater_common import PAIR, PLATFORM, RELEASE, RESULT, SEEN, UpdaterError, manifest, plain

SITE = 'https://github.com/defcon-project/defcon/releases'
DEADLINE = 5 * 60               # seconds for a whole check, looked at with every block; systemd ends the service after ten minutes
LONG_DEADLINE = 45 * 60         # the same with an archive, and there after an hour
BLOCK = 1 << 16
SMALL = 200 << 10               # bytes the manifest and the signatures may have each: as one file they have to fit into MAX_JSON


class NotThere(UpdaterError):
    """The server has no such file."""


class HttpsOnly(urllib.request.HTTPRedirectHandler):
    def http_error_302(self, req, fp, code, msg, headers):
        fp.read = lambda *_: b''  # urllib would read whatever comes with a redirect, without a limit
        return super().http_error_302(req, fp, code, msg, headers)

    http_error_301 = http_error_303 = http_error_307 = http_error_308 = http_error_302

    def redirect_request(self, req, fp, code, msg, headers, newurl):
        if not newurl.startswith('https://'):
            raise UpdaterError('the server redirects to an address without https')
        return super().redirect_request(req, fp, code, msg, headers, newurl)


class Site:
    """The project's releases. All that is taken from here is checked afterwards."""

    def __init__(self, deadline):
        self.deadline = time.monotonic() + deadline
        os.environ.pop('SSLKEYLOGFILE', None)
        self.opener = urllib.request.build_opener(urllib.request.ProxyHandler({}), HttpsOnly,
                                                  urllib.request.HTTPSHandler(context=ssl.create_default_context()))
        self.opener.addheaders = [('User-Agent', 'defcon-updater')]

    def get(self, name, path, limit, tag=None):
        """Write this file of the release with the tag, or of the newest one, to the path. More than the limit is refused."""
        try:
            with self.opener.open(f'{SITE}/download/{tag}/{name}' if tag else f'{SITE}/latest/download/{name}', timeout=60) as answer, path.open('xb') as f:
                left = limit
                while True:
                    block = answer.read1(min(BLOCK, left + 1))  # what there is: a slow server does not hold up the look at the clock
                    if time.monotonic() > self.deadline:
                        raise UpdaterError(f'{name}: the download takes too long')
                    if not block:
                        if getattr(answer, 'length', None):  # what is still to come, if the server has said how much there is
                            raise UpdaterError(f'{name}: the connection ended early')
                        return
                    if len(block) > left:
                        raise UpdaterError(f'{name}: more than the {limit} bytes it may have')
                    left -= len(block)
                    f.write(block)
        except urllib.error.HTTPError as e:
            if time.monotonic() > self.deadline:
                raise UpdaterError(f'{name}: the download takes too long') from e
            if e.code == 404:
                raise NotThere(f'{name}: not on the server') from e
            raise UpdaterError(f'{name}: the server answers {e.code}') from e
        except (OSError, ValueError, http.client.HTTPException) as e:  # URLError, a timeout, a certificate that is not trusted
            raise UpdaterError(f'{name}: {plain(e)}') from e


class Files:
    """The files of a release that somebody has put into a directory, in the place of the server."""

    def __init__(self, directory):
        self.directory = directory

    def get(self, name, path, limit, tag=None):
        try:
            with (self.directory / name).open('rb') as f:
                content = f.read(limit + 1)
        except FileNotFoundError as e:
            raise NotThere(f'{name}: not in {self.directory}') from e
        if len(content) > limit:
            raise UpdaterError(f'{name}: more than the {limit} bytes it may have')
        path.write_bytes(content)


def look(handover, network, signers, site):
    """Fetch the signed manifest of the newest release, and put it into the directory together with its signatures. Returns the
    version, or None if the newest release has no manifest."""
    with tempfile.TemporaryDirectory(dir=handover) as new:
        new = Path(new)
        try:
            site.get(manifest.MANIFEST, new / manifest.MANIFEST, SMALL)
        except NotThere:
            return None
        site.get(manifest.SIGNATURES, new / manifest.SIGNATURES, SMALL)
        data, _, _ = manifest.verify_manifest(new, network, signers)
        pair = {name: (new / name).read_bytes().decode('utf-8') for name in PAIR}
        (new / SEEN).write_text(json.dumps(pair, ensure_ascii=False), encoding='utf-8')
        (new / SEEN).replace(handover / SEEN)
    return data['version']


def check(config, handover, signers, site):
    """One check, as the timer starts it. Returns the version of the newest release, None if there is none, and why the check failed,
    None if it did not. Both are written down for root as well."""
    version = error = None
    try:
        version = look(handover, config.network, signers, site)
        print(f'The newest release has no {manifest.MANIFEST}.' if version is None else f'v{version} is the newest release, and its signatures are good.')
    except (UpdaterError, manifest.BadRelease, OSError) as e:
        error = plain(e)
        print(f'The check failed: {error}')
    (handover / RESULT).write_text(json.dumps({'version': version, 'error': error}), encoding='utf-8')
    return version, error


def get_release(release, new, network, signers, site):
    """Get the manifest of the newest release and its Linux archive into `new`, checked, and put that in the place of `release`.
    Returns the version, and whether its files were there already."""
    for name in PAIR:
        site.get(name, new / name, SMALL)
    data, raw, _ = manifest.verify_manifest(new, network, signers)
    version, package = data['version'], [p for p in data['packages'] if p['platform'] == PLATFORM][:1]
    if not package:
        raise UpdaterError(f'v{version} has no package for {PLATFORM}')
    try:
        if (release / manifest.MANIFEST).read_bytes() == raw:
            manifest.verify(release, network, version, signers, PLATFORM)
            return version, True
    except (OSError, manifest.BadRelease):
        pass
    shutil.rmtree(release, ignore_errors=True)  # older or damaged: of no use any more
    site.get(package[0]['file'], new / package[0]['file'], package[0]['size'], data['tag'])
    manifest.verify(new, network, version, signers, PLATFORM)
    new.rename(release)
    return version, False


def download(config, state, signers, site):
    """Get the files of the newest release, for root to take. How it went is for root to read. Returns the exit status."""
    new, failed = state / 'new', 0
    shutil.rmtree(new, ignore_errors=True)
    new.mkdir(mode=0o755)
    try:
        version, there = get_release(state / RELEASE, new, config.network, signers, site)
        text = f'v{version} is {"here already" if there else "downloaded"}, and its signatures and hashes are good.'
    except (UpdaterError, manifest.BadRelease, OSError) as e:
        text, failed = f'the download failed: {plain(e)}', 1
    finally:
        shutil.rmtree(new, ignore_errors=True)
    print(text)
    (state / RESULT).write_text(json.dumps({'text': text}), encoding='utf-8')
    return failed
