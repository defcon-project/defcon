# defcon-updater

It tells the operator of a masternode, or of any other DeFCoN node on a Linux server, about new releases. Once a day it asks the
project's GitHub page for the signed [manifest](../release-manifest/README.md) of the newest release, and checks its signatures.
When that release is newer than the one the server has, `defcon-updater status` says so, and on Debian and Ubuntu the message at
login as well:

```
DeFCoN 23.2.0 is available, but NOT installed. This server has 23.1.2.
The update is MANDATORY: 23.1.2 has to be replaced before block 250000.
```

**It does not download or install the release.** That is still done by hand, as the release notes describe. What it calls
installed is the program on the disk: a node that was not started again after an update still runs the old one.

It needs

- an x86-64 server with systemd, Python 3.8 or later and the CA certificates of the system (package `ca-certificates`);
- a systemd service that starts `defcond` itself, by its full path. For any other way to start the node, write
  the directory of the programs into `/etc/defcon-updater.conf`, as below;
- a release of DeFCoN there. A program that was built from another commit can have the same version number, and the updater takes
  it for the release;
- the addresses of the project's release signers in [`signers.json`](../release-manifest/signers.json): while that list is empty,
  no release is accepted.

## Use it

```
defcon-updater status        # what this server has, and what the newest signed release is
sudo defcon-updater check    # look for a new release now
```

`journalctl -u defcon-updater-fetch` shows the daily checks. If none has gone well for seven days by the clock of the server, or
none that is known, the login message says so, and so it does if the updater cannot tell which version the server has. One thing
it cannot notice: a server that keeps showing an older release, which is signed just as well. The node can warn of a mandatory
release by itself, if that was [announced on the chain](../release-signal/README.md) and its version knows the address for that.

`/etc/defcon-updater.conf`, which only root may be able to change:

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
| `login` | root, at a login | Prints fixed texts with those versions and numbers, or nothing. |
| `status` | anybody | Prints what is installed, what is known of it, and how the last check went. Where the programs of the node are in a private directory, it needs `sudo` to see them. |

That file is replaced as a whole after each check, and it is all that a check leaves on the disk. Its first line is the hash of the
rest: when the file is damaged, nothing in it is believed, and `status` asks for its removal. The next check then begins anew.

Root checks the signatures of the manifest again, follows no link in the directory of `fetch`, and never runs the node's programs
under its own name. What root takes over unchecked is whether the server had a manifest at all, and why a check failed. That
reason, and root's own when it refuses a file, can have words in it that come from the other side. `status` and the journal show it,
as one line without control characters. The login message does not.

## Tests

```
python3 contrib/updater/test_updater.py
```
