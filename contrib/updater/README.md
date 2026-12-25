# defcon-updater

It tells the operator of a masternode, or of any other DeFCoN node on a Linux server, about new releases. Once a day it asks the
project's GitHub page for the signed [manifest](../release-manifest/README.md) of the newest release, and checks its signatures.
When that release is newer than the one the server has, `defcon-updater status` says so, and on Debian and Ubuntu the message at
login as well:

```
DeFCoN 23.2.0 is available, but NOT installed. This server has 23.1.2.
The update is MANDATORY: 23.1.2 has to be replaced before block 250000.
```

**It does not install the release.** That is still done by hand, as the release notes describe. `sudo defcon-updater plan` looks
for a new release, gets it, checks it, and says what an update of this node would do and what is in its way. What the updater calls
installed is the program on the disk: a node that was not started again after an update still runs the old one.

It needs

- an x86-64 server with systemd, Python 3.8 or later and the CA certificates of the system (package `ca-certificates`);
- a systemd service that starts `defcond` itself, by its full path. For any other way to start the node, write the directory of the
  programs into `/etc/defcon-updater.conf`, as below;
- a release of DeFCoN there. A program that was built from another commit can have the same version number, and the updater takes
  it for the release;
- the addresses of the project's release signers in [`signers.json`](../release-manifest/signers.json): while that list is empty,
  no release is accepted;
- for `plan`, programs that nobody but root can change, and a service that starts `defcond` and nothing else, without
  variables in its options.

## Install it

Take the updater from a source you already trust: a checkout of this repository at the tag of a release. The signed manifest of
the release names the commit. The commands are for a server that has no defcon-updater yet: they make its user, and they write a
new `/etc/defcon-updater.conf`. From the repository root:

```
sudo useradd --system --user-group --no-create-home --home-dir /nonexistent --shell /usr/sbin/nologin defcon-updater
sudo install -d -m 755 /usr/local/lib/defcon-updater /var/lib/defcon-updater-root
sudo install -m 644 contrib/updater/defcon_updater.py contrib/updater/updater_common.py contrib/updater/updater_fetch.py /usr/local/lib/defcon-updater/
sudo install -m 644 contrib/updater/updater_node.py /usr/local/lib/defcon-updater/
sudo install -m 644 contrib/release-manifest/release_manifest.py contrib/release-manifest/signed_message.py /usr/local/lib/defcon-updater/
sudo install -m 644 contrib/release-manifest/ripemd160.py contrib/release-manifest/signers.json /usr/local/lib/defcon-updater/
sudo install -m 755 contrib/updater/defcon-updater /usr/local/bin/
sudo install -m 644 contrib/updater/defcon-updater-fetch.service contrib/updater/defcon-updater-fetch.timer /etc/systemd/system/
sudo install -m 644 contrib/updater/defcon-updater-download.service /etc/systemd/system/
sudo install -m 644 contrib/updater/defcon-updater.conf /etc/
sudo systemctl daemon-reload
sudo systemctl enable --now defcon-updater-fetch.timer
```

Then

- change `/etc/defcon-updater.conf` if the service of the node is not `defcond.service`;
- see whether `defcon-updater status` shows the version of the node, and whether `sudo defcon-updater check` goes well;
- compare the addresses in `/usr/local/lib/defcon-updater/signers.json` with those on the project's website: releases signed by the
  owner and one other of them are accepted. While that list is empty, no release is.

For the login message, where the server runs what is in `/etc/update-motd.d` at a login, as Debian and Ubuntu do:

```
sudo install -m 755 contrib/updater/98-defcon-updater /etc/update-motd.d/
```

To put a newer updater in the place of an older one, run the third to the ninth command and `sudo systemctl daemon-reload` again.
A check that runs just then can fail, and the next one is good again.

To remove it:

```
sudo systemctl disable --now defcon-updater-fetch.timer
sudo systemctl stop defcon-updater-fetch.service defcon-updater-download.service
sudo rm -f /etc/systemd/system/defcon-updater-fetch.timer /etc/systemd/system/defcon-updater-fetch.service
sudo rm -f /etc/systemd/system/defcon-updater-download.service
sudo rm -f /etc/update-motd.d/98-defcon-updater /usr/local/bin/defcon-updater
sudo systemctl daemon-reload
sudo systemctl reset-failed 'defcon-updater-*'
sudo rm -rf /usr/local/lib/defcon-updater /var/lib/defcon-updater /var/lib/defcon-updater-root /etc/defcon-updater.conf
sudo userdel defcon-updater
```

The last `rm` deletes these directories with everything that is in them.

## Use it

```
defcon-updater status        # what this server has, and what the newest signed release is
sudo defcon-updater check    # look for a new release now
sudo defcon-updater plan     # what an update of the node would do, and what is in its way
```

`journalctl -u defcon-updater-fetch` shows the daily checks. If none has gone well for seven days by the clock of the server, or
none that is known, the login message says so, and so it does if the updater cannot tell which version the server has. One thing
it cannot notice: a server that keeps showing an older release, which is signed just as well. The node can warn of a mandatory
release by itself, if that was [announced on the chain](../release-signal/README.md) and its version knows the address for that.

`/etc/defcon-updater.conf`, which only root may be able to change and everybody has to be able to read:

```
[updater]
network = main
unit = defcond.service
# Only for a service that does not start defcond itself: the directory with defcond and defcon-cli.
#programs = /usr/local/bin
# A program to start when there is a release that was not seen before, with the version as its argument.
#hook = /usr/local/bin/tell-me
```

The hook runs as the user `defcon-updater`, within the limits of the service, and has a minute. The service does not see `/home`
and `/root`, so a good place for it is `/usr/local/bin`. If it fails, only the journal says so. It is started once for a release as
a rule, but again if the updater could not write down that it has seen the release, so it has to stand being told twice.

## Who does what

| Part | Runs as | What it does |
| --- | --- | --- |
| `fetch` | the user `defcon-updater`, without other rights | Asks the server over HTTPS, and puts the manifest into a directory in memory when its signatures are good. |
| `record` | root, without network code | Copies the manifest out of there and checks the copy. It writes down the version of the newest release, the versions that release withdraws, its mandatory rules and how the check went, in one small file in `/var/lib/defcon-updater-root`. |
| `download` | the user `defcon-updater`, without other rights | Gets the files of the newest release, for `plan`, into `/var/lib/defcon-updater`, and leaves a note there of how it went. They stay there until there is a newer one. |
| `plan` | root, without network code | Works with a copy of those files, and checks its signatures and hashes again. It looks at the node and its service, and changes neither how they run nor what is in their files: at most the node writes into its log that it was asked. |
| `login` | root, at a login | Prints fixed texts with those versions and numbers, or nothing. |
| `status` | anybody | Prints what is installed, what is known of it, and how the last check went. Where the programs of the node are in a private directory, it needs `sudo` to see them. |

That file is replaced as a whole after each check, and it is all that a check leaves on the disk. Its first line is the hash of the
rest: when the file is damaged, nothing in it is believed, and `status` asks for its removal. The next check then begins anew. The
empty file `lock` beside it is there from the first plan on.

Root checks the signatures of the manifest again, follows no link in the directories of `fetch` and `download`, and never runs the
node's programs under its own name, unless the node itself runs as root. What root takes over unchecked is whether the server had a
manifest at all, and why a check or a download failed. That reason, and root's own when it refuses a file, can have words in it that
come from the other side. It is shown as one line without control characters, and not at the login.

The updater reads the settings of the node by the node's own rules, as far as it needs them. With unusual ones it can be wrong about
what is in the way of an update. `defcon-cli` gets none of these files, only where the node listens and how to log in.

## Tests

```
python3 contrib/updater/test_updater.py
```

`test_systemd.py` installs the updater with the commands above, and looks at a small stand-in for the node, on a real systemd. It
needs root, `gcc`, and a machine that may be thrown away: its first lines say more.
