#!/usr/bin/env python3
# Copyright (c) 2026 The DeFCoN Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""Make and check the signed list of a release's files (release.json).

  release_manifest.py make   --dir DIR --network main --version 23.1.2 --commit HASH --previous DIR ...
  release_manifest.py text   --dir DIR
  release_manifest.py verify --dir DIR --network main --version 23.1.2

README.md beside this file describes the files and the steps. Exit status: 0 when the check passes, 1 when it does not.
"""

import argparse
import hashlib
import json
from pathlib import Path
import re
import stat
import sys

from signed_message import BadSignature, P2PKH_VERSION, verify_message

MANIFEST = 'release.json'
SIGNATURES = 'release.signatures.json'
SCHEMA = 1
NOTES = 'https://github.com/defcon-project/defcon/releases/tag/'
MAX_JSON = 1 << 20

VERSION_RE = re.compile(r'(0|[1-9][0-9]{0,2})\.(0|[1-9][0-9]{0,2})\.(0|[1-9][0-9]{0,2})')
HASH_RE = re.compile(r'[0-9a-f]{64}')
COMMIT_RE = re.compile(r'[0-9a-f]{40}')
RULE_RE = re.compile(r'([0-9.]+)@([0-9]{1,10})')
# A plain file name: no directory, no drive, no leading dot or dash.
NAME_RE = re.compile(r'[A-Za-z0-9][A-Za-z0-9._+-]{0,127}')


class BadRelease(Exception):
    """The release does not pass the check."""


def fail(text):
    raise BadRelease(text)


def version_key(version):
    """The version as three numbers, each of which fits the byte the on-chain release signal has for it."""
    match = VERSION_RE.fullmatch(version) if isinstance(version, str) else None
    if not match or max(map(int, match.groups())) > 255:
        fail(f'{version!r} is not a version')
    return tuple(map(int, match.groups()))


def read_json(path):
    """A JSON file as bytes and as data. A key given twice is refused: two readers could take different ones."""
    def unique(pairs):
        data = dict(pairs)
        if len(data) != len(pairs):
            fail(f'{path.name}: a key is given twice')
        return data

    def no_constant(name):
        fail(f'{path.name}: {name} is not a number')

    raw = read_file(path)
    try:
        return raw, json.loads(raw.decode('utf-8'), object_pairs_hook=unique, parse_constant=no_constant)
    except (ValueError, RecursionError) as e:  # ValueError: not UTF-8, not JSON, or a number with too many digits
        raise BadRelease(f'{path.name}: not JSON ({e})') from e


def regular_file(path):
    """The size of a file that is one: not a link, a directory or a device."""
    try:
        info = path.lstat()
    except OSError as e:
        raise BadRelease(f'{path.name}: {e.strerror}') from e
    if not stat.S_ISREG(info.st_mode):
        fail(f'{path.name}: not a regular file')
    return info.st_size


def read_file(path):
    if regular_file(path) > MAX_JSON:
        fail(f'{path.name}: too large')
    return path.read_bytes()


def hash_file(path):
    regular_file(path)
    digest = hashlib.sha256()
    with path.open('rb') as f:
        for block in iter(lambda: f.read(1 << 20), b''):
            digest.update(block)
    return digest.hexdigest()


def check_keys(what, data, keys):
    if not isinstance(data, dict):
        fail(f'{what}: not an object')
    if set(data) != set(keys):
        fail(f'{what}: the keys are not the expected ones ({", ".join(sorted(set(data) ^ set(keys)))})')


def check_pattern(what, value, pattern):
    if not isinstance(value, str) or not pattern.fullmatch(value):
        fail(f'{what}: {value!r} is not allowed')


def check_versions(what, versions):
    if not isinstance(versions, list):
        fail(f'{what}: not a list')
    keys = [version_key(v) for v in versions]
    if len(set(keys)) != len(keys):
        fail(f'{what}: a version is listed twice')
    return keys


def check_manifest(data):
    """Raise BadRelease unless the data is a well-formed manifest."""
    check_keys(MANIFEST, data, ('schema', 'network', 'version', 'tag', 'commit', 'mandatory', 'withdrawn', 'rollback_to', 'notes',
                                'packages'))
    if type(data['schema']) is not int or data['schema'] != SCHEMA:
        fail(f'schema {data["schema"]!r} is not known to this version of the tool')
    if not isinstance(data['network'], str) or data['network'] not in P2PKH_VERSION:
        fail(f'network {data["network"]!r} is not known')
    version = version_key(data['version'])
    if data['tag'] != 'v' + data['version'] or data['notes'] != NOTES + data['tag']:
        fail('the tag or the notes are those of another version')
    check_pattern('commit', data['commit'], COMMIT_RE)
    withdrawn = check_versions('withdrawn', data['withdrawn'])
    rollback = check_versions('rollback_to', data['rollback_to'])
    if version in withdrawn:
        fail('withdrawn: the release withdraws itself')
    if not isinstance(data['mandatory'], list):
        fail('mandatory: not a list')
    below = (0, 0, 0)
    for rule in data['mandatory']:
        check_keys('mandatory', rule, ('below', 'height'))
        if type(rule['height']) is not int or not 0 < rule['height'] < 2**32:
            fail('mandatory: a rule needs its block height')
        if version_key(rule['below']) <= below:
            fail('mandatory: each rule has to be for a higher version than the one before')
        below = version_key(rule['below'])
        if below in withdrawn:
            fail(f'mandatory: {rule["below"]} is withdrawn, and its rule with it')
    if below > version:
        fail('mandatory: the release does not meet its own rule')
    if any(v >= version for v in rollback) or set(rollback) & set(withdrawn):
        fail('rollback_to: only older versions that are not withdrawn')
    if not isinstance(data['packages'], list) or not data['packages']:
        fail('packages: none')
    for package in data['packages']:
        check_keys('package', package, ('platform', 'file', 'size', 'sha256', 'binaries'))
        check_pattern('platform', package['platform'], NAME_RE)
        check_pattern('file', package['file'], NAME_RE)
        if type(package['size']) is not int or package['size'] <= 0:
            fail(f'{package["file"]}: the size is not allowed')
        check_pattern(f'{package["file"]}: sha256', package['sha256'], HASH_RE)
        if not isinstance(package['binaries'], dict):
            fail(f'{package["file"]}: binaries: not an object')
        for name, digest in package['binaries'].items():
            check_pattern('binary', name, NAME_RE)
            check_pattern(f'{name}: sha256', digest, HASH_RE)
    for key in ('platform', 'file'):
        values = [p[key].lower() for p in data['packages']]
        if len(set(values)) != len(values):
            fail(f'packages: a {key} is listed twice')
    if {MANIFEST, SIGNATURES} & {p['file'].lower() for p in data['packages']}:
        fail('packages: the manifest lists itself')


def signed_text(raw, data):
    """What the signers sign with signmessage: the version, for them to read, and the hash of the whole manifest."""
    return f'DeFCoN release manifest {data["tag"]} sha256 {hashlib.sha256(raw).hexdigest()}'


def load_signers(path, network):
    """The addresses this copy of the tool trusts: the owner's and the other signers'."""
    if network not in P2PKH_VERSION:
        fail(f'network {network!r} is not known')
    _, data = read_json(path)
    check_keys(path.name, data, P2PKH_VERSION)
    signers = data[network]
    check_keys(f'{path.name}: {network}', signers, ('owner', 'others'))
    for role, addresses in signers.items():
        if not isinstance(addresses, list) or not all(isinstance(a, str) for a in addresses):
            fail(f'{path.name}: {role}: not a list of addresses')
    if set(signers['owner']) & set(signers['others']):
        fail(f'{path.name}: an address is the owner\'s and another signer\'s at once')
    if not signers['owner'] or not signers['others']:
        fail(f'{path.name}: no release signers are set for {network}')
    return signers


def check_signatures(data, text, signers, network):
    """The trusted addresses that signed: the owner's and at least one other are needed.

    A signature of an address this copy does not know counts for nothing: a later release may add a signer. One that
    claims a trusted address and is wrong is refused, and so is a second one of the same: each takes its time to check."""
    check_keys(SIGNATURES, data, ('schema', 'signatures'))
    if type(data['schema']) is not int or data['schema'] != SCHEMA or not isinstance(data['signatures'], list):
        fail(f'{SIGNATURES}: not known to this version of the tool')
    valid = set()
    for entry in data['signatures']:
        check_keys(f'{SIGNATURES}: signature', entry, ('name', 'address', 'signature'))
        if not all(isinstance(value, str) for value in entry.values()):
            fail(f'{SIGNATURES}: a value is not a string')
        if entry['address'] in signers['owner'] + signers['others']:
            if entry['address'] in valid:
                fail(f'{SIGNATURES}: {entry["address"]} is listed twice')
            try:
                verify_message(entry['address'], entry['signature'], text, network)
            except BadSignature as e:
                raise BadRelease(f'{SIGNATURES}: {e}') from e
            valid.add(entry['address'])
    if not valid & set(signers['owner']):
        fail('the owner\'s signature is missing')
    if not valid & set(signers['others']):
        fail('a second signer\'s signature is missing')
    return valid


def replace_before(data, version):
    """The block before which a node of this version has to be replaced, as the manifest says: 0 for at once, as the version is
    withdrawn, and None if nothing asks for it."""
    if version in data['withdrawn']:
        return 0
    return min((rule['height'] for rule in data['mandatory'] if version_key(version) < version_key(rule['below'])), default=None)


def verify_manifest(directory, network, signers_path):
    """Raise BadRelease unless the directory holds a signed manifest for the network. Returns it, its bytes and the addresses
    that signed it. The archives are not looked at, and need not be there yet.

    Which version it is, is for the caller to judge: an older release is signed just as well."""
    signers = load_signers(signers_path, network)
    raw, data = read_json(directory / MANIFEST)
    _, signatures = read_json(directory / SIGNATURES)
    check_manifest(data)
    if data['network'] != network:
        fail(f'the manifest is of {data["version"]} for {data["network"]}, not for {network}')
    return data, raw, sorted(check_signatures(signatures, signed_text(raw, data), signers, network))


def verify(directory, network, version, signers_path, platform=None, binaries=None):
    """Raise BadRelease unless the directory holds this release, signed and unchanged. Returns the manifest and what was
    checked.

    The network and the version are the caller's, not the manifest's: an older release is signed just as well."""
    data, _, checked = verify_manifest(directory, network, signers_path)
    if data['version'] != version:
        fail(f'the manifest is of {data["version"]} for {data["network"]}, not of {version}')
    packages = [p for p in data['packages'] if platform in (None, p['platform'])]
    if not packages:
        fail(f'there is no package for {platform}')
    for package in packages:
        path = directory / package['file']
        if regular_file(path) != package['size'] or hash_file(path) != package['sha256']:
            fail(f'{package["file"]}: not the file of the release')
        checked.append(package['file'])
    if binaries is not None:
        if platform is None:
            fail('the platform of the binaries is needed')
        if not packages[0]['binaries']:
            fail(f'the manifest lists no binaries for {platform}')
        for name, digest in packages[0]['binaries'].items():
            if hash_file(binaries / name) != digest:
                fail(f'{name}: not the binary of the release')
            checked.append(name)
    return data, checked


def rules(args):
    """The mandatory rules and the withdrawn versions of a new release: those of the release before, and what is new.

    The rule of a release goes when that is withdrawn. What holds instead has to be said, or that nothing does."""
    before, withdrawn = [], []
    if args.previous:
        last, _, _ = verify_manifest(args.previous, args.network, args.signers)
        if version_key(last['version']) >= version_key(args.version):
            fail(f'{args.previous}: the manifest is of {last["version"]}, not of an older release')
        before, withdrawn = last['mandatory'], last['withdrawn']
    withdrawn = withdrawn + [v for v in args.withdrawn if v not in withdrawn]
    mandatory = [rule for rule in before if rule['below'] not in withdrawn]
    if mandatory != before and not args.mandatory and not args.rule_cancelled:
        fail('a release with a mandatory rule is withdrawn: give the rule that holds now with --mandatory, or --rule-cancelled')
    if mandatory == before and args.rule_cancelled:
        fail('--rule-cancelled: no release with a mandatory rule is withdrawn, so all the rules still hold')
    for rule in args.mandatory:
        match = RULE_RE.fullmatch(rule)
        if not match:
            fail(f'--mandatory {rule}: has to be a version and a block, as 23.2.0@250000')
        mandatory.append({'below': match.group(1), 'height': int(match.group(2))})
    return sorted(mandatory, key=lambda rule: version_key(rule['below'])), withdrawn


def make(args):
    """Write release.json for the packages in the directory."""
    mandatory, withdrawn = rules(args)
    packages = []
    for spec in args.package:
        platform, _, rest = spec.partition('=')
        name, _, binaries = rest.partition('=')
        path = args.dir / name
        package = {'platform': platform, 'file': name, 'size': regular_file(path), 'sha256': hash_file(path), 'binaries': {}}
        if binaries:
            package['binaries'] = {p.name: hash_file(p) for p in sorted(Path(binaries).iterdir())}
        packages.append(package)
    data = {
        'schema': SCHEMA, 'network': args.network, 'version': args.version, 'tag': 'v' + args.version, 'commit': args.commit,
        'mandatory': mandatory, 'withdrawn': withdrawn, 'rollback_to': args.rollback_to, 'notes': NOTES + 'v' + args.version,
        'packages': packages,
    }
    check_manifest(data)
    raw = (json.dumps(data, indent=2) + '\n').encode('utf-8')
    if len(raw) > MAX_JSON:
        fail(f'{MANIFEST}: too large')
    with (args.dir / MANIFEST).open('xb') as f:
        f.write(raw)
    print(signed_text(raw, data))


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest='command', required=True)
    for name in ('make', 'text', 'verify'):
        command = commands.add_parser(name)
        command.add_argument('--dir', type=Path, required=True, help='the directory of the downloaded or published files')
        if name != 'text':
            command.add_argument('--network', choices=sorted(P2PKH_VERSION), required=True)
            command.add_argument('--version', required=True, help='the version that is wanted, as 23.1.2')
        if name == 'make':
            command.add_argument('--commit', required=True)
            before = command.add_mutually_exclusive_group(required=True)
            before.add_argument('--previous', type=Path, metavar='DIR',
                                help='the directory with the signed manifest of the release just before: its rules and withdrawn versions go on')
            before.add_argument('--first', action='store_true', help='no release of the network has a manifest yet')
            command.add_argument('--mandatory', action='append', default=[], metavar='VERSION@HEIGHT',
                                 help='versions below VERSION have to be replaced before block HEIGHT')
            command.add_argument('--rule-cancelled', action='store_true', help='nothing takes the place of the rule of a withdrawn release')
            command.add_argument('--withdrawn', action='extend', nargs='*', default=[], help='versions to replace at once, besides those before')
            command.add_argument('--rollback-to', action='extend', nargs='*', default=[])
            command.add_argument('--package', action='append', required=True, metavar='PLATFORM=FILE[=BINARIES]',
                                 help='a package, and the directory with its unpacked binaries')
        if name != 'text':
            command.add_argument('--signers', type=Path, default=Path(__file__).resolve().parent / 'signers.json')
        if name == 'verify':
            command.add_argument('--platform', help='check this platform\'s package only')
            command.add_argument('--binaries', type=Path, help='also check the unpacked binaries in this directory')
    args = parser.parse_args(argv)
    try:
        if args.command == 'make':
            make(args)
        elif args.command == 'text':
            raw, data = read_json(args.dir / MANIFEST)
            check_manifest(data)
            print(signed_text(raw, data))
        else:
            data, checked = verify(args.dir, args.network, args.version, args.signers, args.platform, args.binaries)
            for name in checked:
                print(f'ok  {name}')
            print(f'{data["tag"]} for {data["network"]}: signed and unchanged')
    except (BadRelease, OSError) as e:
        print(f'REFUSED: {e}', file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
