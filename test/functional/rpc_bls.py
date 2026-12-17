#!/usr/bin/env python3
# Copyright (c) 2026 The DeFCoN Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""Test BLS key generation with and without compiled wallet support."""

from test_framework.test_framework import BitcoinTestFramework
from test_framework.util import assert_equal, assert_raises_rpc_error, softfork_active


class BLSRPCTest(BitcoinTestFramework):
    def set_test_params(self):
        self.num_nodes = 1
        self.setup_clean_chain = True

    def skip_test_if_missing_module(self):
        if self.is_wallet_compiled():
            if self.options.descriptors:
                self.skip_if_no_sqlite()
            else:
                self.skip_if_no_bdb()

    def run_test(self):
        node = self.nodes[0]
        # These registered RPCs keep the same empty-registry contract in both builds.
        for command in ("getstakinginfo", "liststakingwallets", "setstaking"):
            assert command in node.help(command)
        assert_equal(node.getstakinginfo(), {})
        assert_equal(node.liststakingwallets(), {})
        for wallet_id in (-1, 0, 1, None):
            assert_equal(node.setstaking(wallet_id), None)
        assert_raises_rpc_error(-1, "JSON value is not an integer", node.setstaking, "invalid")
        for wallet_id in (1.5, 2**31):
            assert_raises_rpc_error(-1, "JSON integer out of range", node.setstaking, wallet_id)
        assert_raises_rpc_error(-1, "setstaking", node.setstaking)

        if self.is_wallet_compiled():
            node.createwallet("bls", descriptors=self.options.descriptors, load_on_startup=True)
            self.wait_until(lambda: any(wallet["name"] == "bls" for wallet in node.liststakingwallets().values()))
            assert_equal(node.getstakinginfo()["0"]["name"], "bls")
            assert_equal(node.setstaking(0), True)
            assert_equal(node.setstaking(0), False)

        assert "generate" in node.help("bls")
        assert "BLS secret/public key pair" in node.help("bls generate")
        for args, scheme in [((), "basic"), ((False,), "basic"), ((True,), "legacy")]:
            key = node.bls("generate", *args)
            assert_equal(set(key), {"secret", "public", "scheme"})
            assert_equal(len(key["secret"]), 64)
            assert_equal(len(key["public"]), 96)
            assert_equal(key["scheme"], scheme)
            assert_equal(node.bls("fromsecret", key["secret"], scheme == "legacy"), key)

        assert_raises_rpc_error(-8, "bls_legacy_scheme must be", node.bls, "generate", "invalid")
        if self.is_wallet_compiled():
            assert_equal(len(node.listblsaddresses()), 3)
            # The answer is an object of addresses, each under its position in the wallet, and the help says so
            # (it used to describe nested arrays)
            for position, address in node.listblsaddresses().items():
                assert position.isdigit(), position
                assert isinstance(address, str) and address, address
            bls_help = node.help("listblsaddresses")
            result_help = bls_help[bls_help.index("Result:"):bls_help.index("Examples:")]
            assert "each under its position in the wallet" in result_help, result_help
            assert "[" not in result_help, result_help
            # ... and that its keys are not a fixed set: the help of an object of any keys ends its list with "..."
            assert "..." in result_help, result_help
            # The help of listunspent gives the 576 blocks before the DFCN-scale amounts are mixed as the default
            # they are, not as the height on every network, and says what regtest may set (cj4use: from the
            # activation height on, or never)
            unspent_help = " ".join(node.help("listunspent").split())
            assert "by default 576 blocks after the v23.1 activation height" in unspent_help, unspent_help
            assert "regtest can set it to the activation height or any later one, or to never" in unspent_help, unspent_help
            self.restart_node(0)
            assert_equal(len(node.listblsaddresses()), 3)

            # A wallet made without private keys takes no BLS secret key: the call fails, and the
            # wallet holds no key, now or after it is loaded again.
            node.createwallet("nokeys", disable_private_keys=True, descriptors=self.options.descriptors)
            nokeys = node.get_wallet_rpc("nokeys")
            assert_raises_rpc_error(-4, "Cannot generate a BLS key in a wallet with private keys disabled", nokeys.bls, "generate")
            assert_equal(nokeys.listblsaddresses(), {})
            node.unloadwallet("nokeys")
            node.loadwallet("nokeys")
            assert_equal(nokeys.listblsaddresses(), {})
            node.unloadwallet("nokeys")
            assert_equal(len(node.listblsaddresses()), 3)

        # A configuration written for a wallet build does not stop a build without
        # one: both accept the wallet's staking and HD options.
        self.restart_node(0, extra_args=["-stakecombinescope=key", "-mnemonicbits=256"])
        assert_equal(node.getblockcount(), 0)

        self.log.info("Until V19 is active, the commands of the basic scheme say so; the keys keep the basic scheme by default")
        self.restart_node(0, extra_args=["-testactivationheight=v19@3"])
        for scheme in ("legacy", "basic"):
            assert_equal(softfork_active(node, "v19"), scheme == "basic")
            # the default scheme of a key is the basic one on either side of V19: a script or a payment built from it
            # keeps working
            key = node.bls("generate")
            assert_equal(key["scheme"], "basic")
            assert_equal(node.bls("fromsecret", key["secret"]), key)
            legacy = node.bls("fromsecret", key["secret"], True)
            assert_equal((legacy["secret"], legacy["scheme"]), (key["secret"], "legacy"))
            if self.is_wallet_compiled():
                address = node.getnewaddress()
                register = ["127.0.0.1:1000", address, key["public"], address, 0, address]
                for command, args in [
                    ("register", ["00" * 31 + "01", 0, *register]),
                    ("register_fund", [address, *register]),
                    ("register_prepare", ["00" * 31 + "01", 0, *register]),
                    ("update_registrar", ["00" * 31 + "01", key["public"], address, address]),
                ]:
                    if scheme == "legacy":
                        assert_raises_rpc_error(-1, f'"protx {command}" uses the basic BLS scheme, which this chain does not take before V19 '
                                                    f'is active. Use "protx {command}_legacy", with the operator public key in the legacy '
                                                    f'scheme ("bls fromsecret <secret> true" shows it).', node.protx, command, *args)
                    else:
                        # It gets as far as its coins, its collateral or its masternode
                        assert_raises_rpc_error(None, {"update_registrar": "not found"}.get(command, "No funds at specified address"), node.protx, command, *args)
            if scheme == "legacy":
                self.generate(node, 2, sync_fun=self.no_op)


if __name__ == "__main__":
    BLSRPCTest().main()
