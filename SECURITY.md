# DeFCoN Core security policy

## Supported versions

DeFCoN Core maintains the 23.x release series. For mainnet, use the latest published stable release. Version 23.0.x stops following the mainnet chain from block 191,232 on, and the withdrawn 23.1.0 from block 187,200 on; upgrade to 23.1.1 or later before the block that applies to you, as described in the [v23.1.1 release notes](doc/release-notes.md#what-you-must-do-and-by-when). The 22.x series and earlier versions are unsupported: 22.x nodes stopped receiving the mainnet chain at block 144,768. See [upgrading from 22.x](doc/release-notes/release-notes-23.0.0.md#upgrading-downgrading-and-going-back). [Official DeFCoN Core releases](https://github.com/defcon-project/defcon/releases)

## Report a vulnerability

[Report a vulnerability privately to DeFCoN Core](https://github.com/defcon-project/defcon/security/advisories/new). This form goes to the maintainers of the official repository, including when you follow the link from a fork. Keep the details private until disclosure is coordinated.

Include the affected version or commit, the observed behavior, the conditions under which it occurs and the potential impact. Remove credentials, private keys and wallet data from any attachments.

The maintainers will acknowledge the report, keep you informed as they investigate and coordinate disclosure with you. If an issue also affects an upstream project, coordinate with the DeFCoN maintainers when reporting it privately to the upstream maintainers.
