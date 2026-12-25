# Signed release manifest

`release.json` lists the files of one release: the version, the commit it was built from, the size and SHA-256 of every
archive, and the SHA-256 of the binaries inside. `release.signatures.json` holds the signatures of it. With both next to the
archives, anyone can check that a download is the release the project published. `SHA256SUMS` alone cannot show that: whoever
can replace an archive on the releases page can replace the checksum file too.

A release needs two signatures: the owner's and one other signer's. Unless told otherwise, `verify` trusts the addresses in
[`signers.json`](signers.json) beside the tool. `--signers FILE` names another list instead; take it only from a source you
already trust, never from the files you are checking. While the list in use is empty for a network, `verify` refuses every
release for it. The list in this repository is still empty for every network.

The tool needs Python 3.8 or later and nothing else.

## Check a download

Put `release.json`, `release.signatures.json` and the archive in one directory. Take this tool from a source tree you already
trust, not from the release you are checking.

```
contrib/release-manifest/release_manifest.py verify --dir ~/Downloads/defcon --network main --version 23.1.2 --platform linux64
```

Give the version you want to install. The tool does not choose one, because an older release is signed just as well.
Without `--platform` every archive of the release has to be there.

The archives' hashes do not cover what was unpacked from them before. `--binaries DIR` also checks the binaries in `DIR`, one
platform at a time, so it needs `--platform`:

```
contrib/release-manifest/release_manifest.py verify --dir ~/Downloads/defcon --network main --version 23.1.2 \
  --platform linux64 --binaries ~/Downloads/defcon/unpacked
```

The exit status is 0 only when the signatures and the files are right. Otherwise the reason follows `REFUSED:`.

## Make the manifest of a release

1. Put the final archives in one directory, and unpack the binaries of each platform into a directory of their own.
2. Write `release.json`:

   ```
   contrib/release-manifest/release_manifest.py make --dir release --network main --version 23.1.2 --commit <40 hex digits> \
     --first --mandatory 23.0.0@144768 --mandatory 23.1.1@191232 --withdrawn 23.1.0 \
     --package linux64=defcon-linux.tgz=unpacked/linux64 \
     --package win64=defcon-windows.zip=unpacked/win64 \
     --package macos=defcon-apple.tgz=unpacked/macos
   ```

   `--mandatory 23.1.1@191232` is a rule: every version below 23.1.1 has to be replaced before block 191232. The earliest
   block of the rules that a version falls under counts. A version under `--withdrawn` has to be replaced at once, whatever
   the rules say. `--rollback-to` lists older versions that are safe to return to; after the block of a rule, a version below
   it is not.

   `--first` is for the first manifest of a network only. Later ones have `--previous DIR`: the directory with `release.json`
   and `release.signatures.json` of the release just before, as downloaded from its page. Its rules and its withdrawn versions
   go on in the new manifest. A server that has missed a release only ever sees the newest one, so that has to say all that
   still holds. A new rule may also be for a version between those that have one: the rules are put into the order of their
   versions.

   When a mandatory release is withdrawn, its rule goes with it. Give the rule that holds now, for example with a later block:
   `--withdrawn 23.2.0 --mandatory 23.2.1@260000`. If the change it was for does not happen at all, say so with
   `--rule-cancelled`, which is refused where no rule goes.
3. The command prints the text to sign. `text --dir release` prints it again. Each signer first reads `release.json`, above
   all the rules and the version lists, and compares the archives with their own copy, then signs the text with their own key:

   ```
   defcon-cli signmessage <address> "DeFCoN release manifest v23.1.2 sha256 <hash>"
   ```
4. Collect the signatures in `release.signatures.json`, one of each address:

   ```json
   {
     "schema": 1,
     "signatures": [
       {"name": "owner", "address": "<address>", "signature": "<base64>"},
       {"name": "second signer", "address": "<address>", "signature": "<base64>"}
     ]
   }
   ```
5. Run `verify` on the directory, and once more for each platform with `--platform` and `--binaries`. Then publish both files
   with the archives.

Any change of an archive or of `release.json` needs new signatures.

A tool refuses a manifest with a field it does not know. So once a manifest of this form is signed, every later release has one
of this form; if another form is needed one day, it gets a file name of its own.

## Change the signers

A signer is a pay-to-public-key-hash address whose key is used for nothing else. Change `signers.json` in a pull request of its
own. Copies of the tool already in use keep their list, so a release that replaces a signer should still carry the signatures
the previous list accepts.

## Tests

```
python3 contrib/release-manifest/test_release_manifest.py
```
