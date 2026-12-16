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
     --kind recommended \
     --package linux64=defcon-linux.tgz=unpacked/linux64 \
     --package win64=defcon-windows.zip=unpacked/win64 \
     --package macos=defcon-apple.tgz=unpacked/macos
   ```

   A mandatory release is `--kind mandatory --mandatory-height <block>`. `--withdrawn` lists versions nobody should run any
   more, `--rollback-to` older versions that are safe to return to.
3. The command prints the text to sign. `text --dir release` prints it again. Each signer compares the archives with their own
   copy first, then signs the text with their own key:

   ```
   defcon-cli signmessage <address> "DeFCoN release manifest v23.1.2 sha256 <hash>"
   ```
4. Collect the signatures in `release.signatures.json`:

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

## Change the signers

A signer is a pay-to-public-key-hash address whose key is used for nothing else. Change `signers.json` in a pull request of its
own. Copies of the tool already in use keep their list, so a release that replaces a signer should still carry the signatures
the previous list accepts.

## Tests

```
python3 contrib/release-manifest/test_release_manifest.py
```
