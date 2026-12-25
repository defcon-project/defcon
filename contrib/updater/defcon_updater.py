#!/usr/bin/env python3
# Copyright (c) 2026 The DeFCoN Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""Tell the operator of a DeFCoN node about new signed releases.

  defcon-updater status        what is installed on this server, and what the newest signed release is
  sudo defcon-updater check    look for a new release now; a timer does it every day
  sudo defcon-updater plan     what an update of the node would do, and what is in its way

https://github.com/defcon-project/defcon/blob/v22.1.x/contrib/updater/README.md describes the rest.
"""

import argparse
import os
from pathlib import Path
import sys
import tempfile
import time

from updater_common import (CONFIG, HANDOVER, MEMORY, RESULT, ROOT_STATE, SEEN, SIGNERS, STATE, SYSTEMCTL, Config, UpdaterError, installed_version,
                            manifest, newer, node_programs, plain, read_back, run, take, unfold, write_down)

FETCH_UNIT = 'defcon-updater-fetch.service'
CANNOT_TELL = 'defcon-updater cannot tell whether this server needs a newer DeFCoN. To see why: defcon-updater status'
DAY = 86400
SILENT_DAYS = 7                 # without a check that went well, before the login message says so
NOTHING = {'version': None, 'withdrawn': [], 'mandatory': [], 'good': 0, 'error': None}  # what is known before the first check


class Summary:
    """What root has written down for a network after the last check: the version of the newest release that was seen, the versions
    which that one withdraws, its mandatory rules, when a check last went well (0: that is not known), and why the last one did not,
    if it did not."""

    def __init__(self, network, directory=ROOT_STATE):
        self.path = directory / f'summary-{network}'

    def read(self, now):
        summary = read_back(self.path) or NOTHING
        return summary if summary['good'] < now + DAY else {**summary, 'good': 0}  # a time in the future is from a clock that was wrong

    def write(self, summary):
        write_down(self.path, summary)


def learn(summary, config, handover, signers, work):
    """What is known after a check: from our own copy, in `work`, of what the other part has handed over. Raises an error if that
    says that the check failed, or if it is not good."""
    take(handover, RESULT, 1 << 16, work / RESULT)
    _, said = manifest.read_json(work / RESULT)
    version, error = said['version'], said['error']
    if error is not None:
        raise UpdaterError(plain(error) or 'the check failed')
    if version is None:
        if summary['version']:
            raise UpdaterError(f'the newest release has no {manifest.MANIFEST}, and v{summary["version"]} had one')
        return summary
    take(handover, SEEN, manifest.MAX_JSON, work / SEEN)
    unfold(work / SEEN, work)
    data, _, _ = manifest.verify_manifest(work, config.network, signers)
    if summary['version'] and newer(summary['version'], data['version']):
        raise UpdaterError(f'the newest release is {data["tag"]}, but v{summary["version"]} was there before')
    return {**summary, 'version': data['version'], 'withdrawn': data['withdrawn'], 'mandatory': data['mandatory']}


def record(config, handover, book, signers, now, result='success', memory=MEMORY):
    """Root, after each check: write down what is true of what the other part has found. `result` is how that part ended, as systemd
    says."""
    summary, error = book.read(now), None
    with tempfile.TemporaryDirectory(dir=memory) as work:
        try:
            summary = learn(summary, config, handover, signers, Path(work))
        except (UpdaterError, manifest.BadRelease, KeyError, TypeError, OSError) as e:
            error = plain(e) or 'the check failed'
    if result not in ('success', 'exit-code') or result == 'exit-code' and error is None:
        error = f'the check did not end well ({plain(result, 40)}): see "journalctl -u {FETCH_UNIT}"' + (f'. {error}' if error else '')
    if error is not None:
        print(f'Root says: {error}')  # for the journal of the service
    book.write({**summary, 'error': error, **({'good': now} if error is None else {})})


def attention(summary, installed, now):
    """What the operator has to know, from fixed texts, versions and numbers only: the login message has no others. The installed
    version is None if it is not known."""
    lines = []
    newest = summary['version']
    if installed is None:
        lines += [f'Every DeFCoN below {rule["below"]} has to be replaced before block {rule["height"]}.' for rule in summary['mandatory']]
        lines += [f'DeFCoN {version} was WITHDRAWN. Where it runs, it has to be replaced now.' for version in summary['withdrawn']]
    else:
        block = manifest.replace_before(summary, installed)
        if block == 0:
            lines.append(f'DeFCoN {installed}, which this server has, was WITHDRAWN. It has to be replaced now.')
        if newest and newer(newest, installed):
            lines.append(f'DeFCoN {newest} is available, but NOT installed. This server has {installed}.')
            if block:
                lines.append(f'The update is MANDATORY: {installed} has to be replaced before block {block}.')
    if not summary['good']:
        lines.append('No check for new releases is known to have gone well. To see why: defcon-updater status')
    elif now - summary['good'] > SILENT_DAYS * DAY:
        lines.append(f'The last check for new releases that went well was on {time.strftime("%Y-%m-%d", time.gmtime(summary["good"]))}.')
    return lines


def login(config, summary, now):
    """The login message: nothing if all is well. Nothing that goes wrong here gets in the way of the login."""
    try:
        installed = installed_version(node_programs(config, timeout=10), timeout=10)
    except (UpdaterError, manifest.BadRelease, OSError):
        installed = None
    return [*([CANNOT_TELL] if installed is None else []), *attention(summary, installed, now)]


def status(config, summary, now):
    try:
        programs = node_programs(config)
        installed = installed_version(programs)
        shown = f'{installed}, in {programs}'
    except (UpdaterError, manifest.BadRelease, OSError) as e:
        installed, shown = None, f'not known: {plain(e)}'
    good = summary['good'] and time.strftime('%Y-%m-%d %H:%M UTC', time.gmtime(summary['good']))
    return [f'Installed:             {shown}',
            f'Newest signed release: {summary["version"] or "none yet"}',
            f'Last good check:       {good or "not known"}',
            *([f'The last check says:   {summary["error"]}'] if summary['error'] else []), *attention(summary, installed, now)]


def look(book):
    """Have the service look for a new release now. Returns what is known after that, and what systemd says if the check failed."""
    code, said = run([SYSTEMCTL, 'start', FETCH_UNIT], timeout=700)
    return book.read(int(time.time())), (plain(said) or f'{FETCH_UNIT} failed') if code else None  # only now: a check takes its time


def tell(hook, version):
    """Start the operator's program for a release that root has not written down yet."""
    try:
        code, said = run([hook, version])
        if code != 0:
            print(f'The hook ended with {code}: {plain(said)}')
    except UpdaterError as e:
        print(f'The hook failed: {e}')


def main(argv=None, config_path=CONFIG, handover=HANDOVER, root_state=ROOT_STATE, memory=MEMORY, signers=SIGNERS, state=STATE):
    parser = argparse.ArgumentParser(prog='defcon-updater', description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest='command', required=True, metavar='COMMAND')
    commands.add_parser('status', help='what is installed on this server, and what the newest signed release is')
    commands.add_parser('check', help='look for a new release now (root)')
    commands.add_parser('plan', help='what an update of the node would do, and what is in its way (root)')
    for name, text in (('fetch', 'ask the server, as the service of the timer does it'), ('download', 'get the files of the newest release, as the service for that does it')):
        command = commands.add_parser(name, help=text)
        command.add_argument('--from', dest='source', type=Path, help='take the files from this directory instead of the server')
    commands.add_parser('record', help='what root does after "fetch"')
    commands.add_parser('login', help='the lines for the login message, if there is something to say')
    args = parser.parse_args(argv)
    failed = None
    try:
        config = Config(config_path)
        book = Summary(config.network, root_state)
        if args.command in ('fetch', 'download'):
            if os.geteuid() == 0:
                raise UpdaterError('root does not ask the server itself: use "defcon-updater check" or "plan", which start a service for it')
            import updater_fetch  # the only part that uses the network, and only here
            if args.command == 'download':
                return updater_fetch.download(config, state, signers, updater_fetch.Files(args.source) if args.source else updater_fetch.Site(updater_fetch.LONG_DEADLINE))
            site = updater_fetch.Files(args.source) if args.source else updater_fetch.Site(updater_fetch.DEADLINE)
            version, error = updater_fetch.check(config, handover, signers, site)
            known = book.read(int(time.time()))['version']
            if config.hook and version and (known is None or newer(version, known)):
                tell(config.hook, version)
            return 1 if error else 0
        if args.command in ('check', 'record', 'plan') and os.geteuid() != 0:
            raise UpdaterError(f'"defcon-updater {args.command}" needs root: use sudo')
        if args.command == 'record':
            if 'SERVICE_RESULT' not in os.environ:  # systemd sets it, and lets only one check run at a time
                raise UpdaterError(f'"record" is what {FETCH_UNIT} does after a check: use "defcon-updater check"')
            record(config, handover, book, signers, int(time.time()), os.environ['SERVICE_RESULT'], memory)
            return 0
        if args.command == 'plan':
            import updater_node
            summary, failed = look(book)
            if failed or summary['error']:
                raise UpdaterError(f'the check for a new release failed: {summary["error"] or failed}')
            return updater_node.only_plan(config, state, root_state, signers, summary)
        if args.command == 'check':
            summary, failed = look(book)
            failed = failed or summary['error']
        else:
            summary = book.read(int(time.time()))
        for line in (login if args.command == 'login' else status)(config, summary, int(time.time())):
            print(line)
    except (UpdaterError, manifest.BadRelease, OSError) as e:
        if args.command == 'login':
            print(CANNOT_TELL)
            return 0
        failed = plain(e)
    except KeyboardInterrupt:
        failed = 'interrupted'
    if failed:
        print(f'defcon-updater: {failed}', file=sys.stderr)
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
