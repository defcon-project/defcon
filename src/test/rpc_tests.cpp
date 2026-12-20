// Copyright (c) 2012-2020 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#if defined(HAVE_CONFIG_H)
#include <config/bitcoin-config.h>
#endif

#include <addressindex.h>
#include <bls/bls.h>
#include <context.h>
#include <core_io.h>
#include <interfaces/chain.h>
#include <key_io.h>
#include <node/blockstorage.h>
#include <node/context.h>
#include <rpc/blockchain.h>
#include <rpc/client.h>
#include <rpc/commandflags.h>
#include <rpc/server.h>
#include <rpc/util.h>
#include <test/util/setup_common.h>
#include <txdb.h>
#include <univalue.h>
#include <util/strencodings.h>
#include <util/string.h>
#include <util/time.h>
#include <validation.h>
#ifdef ENABLE_WALLET
#include <wallet/rpcwallet.h>
#endif
#if ENABLE_ZMQ
#include <zmq/zmqrpc.h>
#endif

#include <algorithm>
#include <limits>
#include <optional>
#include <set>

#include <boost/test/unit_test.hpp>

static UniValue JSON(std::string_view json)
{
    UniValue value;
    BOOST_CHECK(value.read(json.data(), json.size()));
    return value;
}

class HasJSON
{
public:
    explicit HasJSON(std::string json) : m_json(std::move(json)) {}
    bool operator()(const UniValue& value) const
    {
        std::string json{value.write()};
        BOOST_CHECK_EQUAL(json, m_json);
        return json == m_json;
    };

private:
    const std::string m_json;
};

class RPCTestingSetup : public TestingSetup
{
public:
    UniValue TransformParams(const UniValue& params, std::vector<std::string> arg_names);
    UniValue CallRPC(std::string args);
};

UniValue RPCTestingSetup::TransformParams(const UniValue& params, std::vector<std::string> arg_names)
{
    UniValue transformed_params;
    CRPCTable table;
    CRPCCommand command{"category", "method", [&](const JSONRPCRequest& request, UniValue&, bool) -> bool { transformed_params = request.params; return true; }, arg_names, /*unique_id=*/0};
    table.appendCommand("method", &command);
    CoreContext context{m_node};
    JSONRPCRequest request;
    request.context = context;
    request.strMethod = "method";
    request.params = params;
    if (RPCIsInWarmup(nullptr)) SetRPCWarmupFinished();
    table.execute(request);
    return transformed_params;
}

UniValue RPCTestingSetup::CallRPC(std::string args)
{
    std::vector<std::string> vArgs{SplitString(args, ' ')};
    std::string strMethod = vArgs[0];
    vArgs.erase(vArgs.begin());
    CoreContext context{m_node};
    JSONRPCRequest request;
    request.context = context;
    request.strMethod = strMethod;
    request.params = RPCConvertValues(strMethod, vArgs);
    if (RPCIsInWarmup(nullptr)) SetRPCWarmupFinished();
    try {
        UniValue result = tableRPC.execute(request);
        return result;
    }
    catch (const UniValue& objError) {
        throw std::runtime_error(find_value(objError, "message").get_str());
    }
}


BOOST_FIXTURE_TEST_SUITE(rpc_tests, RPCTestingSetup)

BOOST_AUTO_TEST_CASE(rpc_namedparams)
{
    const std::vector<std::string> arg_names{"arg1", "arg2", "arg3", "arg4", "arg5"};

    // Make sure named arguments are transformed into positional arguments in correct places separated by nulls
    BOOST_CHECK_EQUAL(TransformParams(JSON(R"({"arg2": 2, "arg4": 4})"), arg_names).write(), "[null,2,null,4]");

    // Make sure named argument specified multiple times raises an exception
    BOOST_CHECK_EXCEPTION(TransformParams(JSON(R"({"arg2": 2, "arg2": 4})"), arg_names), UniValue,
                          HasJSON(R"({"code":-8,"message":"Parameter arg2 specified multiple times"})"));

    // Make sure named and positional arguments can be combined.
    BOOST_CHECK_EQUAL(TransformParams(JSON(R"({"arg5": 5, "args": [1, 2], "arg4": 4})"), arg_names).write(), "[1,2,null,4,5]");

    // Make sure a unknown named argument raises an exception
    BOOST_CHECK_EXCEPTION(TransformParams(JSON(R"({"arg2": 2, "unknown": 6})"), arg_names), UniValue,
                          HasJSON(R"({"code":-8,"message":"Unknown named parameter unknown"})"));

    // Make sure an overlap between a named argument and positional argument raises an exception
    BOOST_CHECK_EXCEPTION(TransformParams(JSON(R"({"args": [1,2,3], "arg4": 4, "arg2": 2})"), arg_names), UniValue,
                          HasJSON(R"({"code":-8,"message":"Parameter arg2 specified twice both as positional and named argument"})"));

    // Make sure extra positional arguments can be passed through to the method implementation, as long as they don't overlap with named arguments.
    BOOST_CHECK_EQUAL(TransformParams(JSON(R"({"args": [1,2,3,4,5,6,7,8,9,10]})"), arg_names).write(), "[1,2,3,4,5,6,7,8,9,10]");
    BOOST_CHECK_EQUAL(TransformParams(JSON(R"([1,2,3,4,5,6,7,8,9,10])"), arg_names).write(), "[1,2,3,4,5,6,7,8,9,10]");
}

BOOST_AUTO_TEST_CASE(rpc_rawparams)
{
    // Test raw transaction API argument handling
    UniValue r;

    BOOST_CHECK_THROW(CallRPC("getrawtransaction"), std::runtime_error);
    BOOST_CHECK_THROW(CallRPC("getrawtransaction not_hex"), std::runtime_error);
    BOOST_CHECK_THROW(CallRPC("getrawtransaction a3b807410df0b60fcb9736768df5823938b2f838694939ba45f3c0a1bff150ed not_int"), std::runtime_error);

    BOOST_CHECK_THROW(CallRPC("gettxchainlocks"), std::runtime_error);
    BOOST_CHECK_THROW(CallRPC("gettxchainlocks not_array"), std::runtime_error);
    BOOST_CHECK_THROW(CallRPC("gettxchainlocks [] extra"), std::runtime_error);

    BOOST_CHECK_THROW(CallRPC("createrawtransaction"), std::runtime_error);
    BOOST_CHECK_THROW(CallRPC("createrawtransaction null null"), std::runtime_error);
    BOOST_CHECK_THROW(CallRPC("createrawtransaction not_array"), std::runtime_error);
    BOOST_CHECK_THROW(CallRPC("createrawtransaction {} {}"), std::runtime_error);
    BOOST_CHECK_NO_THROW(CallRPC("createrawtransaction [] {}"));
    BOOST_CHECK_THROW(CallRPC("createrawtransaction [] {} extra"), std::runtime_error);

    BOOST_CHECK_THROW(CallRPC("decoderawtransaction"), std::runtime_error);
    BOOST_CHECK_THROW(CallRPC("decoderawtransaction null"), std::runtime_error);
    BOOST_CHECK_THROW(CallRPC("decoderawtransaction DEADBEEF"), std::runtime_error);
    std::string rawtx = "0100000001a15d57094aa7a21a28cb20b59aab8fc7d1149a3bdbcddba9c622e4f5f6a99ece010000006c493046022100f93bb0e7d8db7bd46e40132d1f8242026e045f03a0efe71bbb8e3f475e970d790221009337cd7f1f929f00cc6ff01f03729b069a7c21b59b1736ddfee5db5946c5da8c0121033b9b137ee87d5a812d6f506efdd37f0affa7ffc310711c06c7f3e097c9447c52ffffffff0100e1f505000000001976a9140389035a9225b3839e2bbf32d826a1e222031fd888ac00000000";
    BOOST_CHECK_NO_THROW(r = CallRPC(std::string("decoderawtransaction ")+rawtx));
    BOOST_CHECK_EQUAL(find_value(r.get_obj(), "size").get_int(), 193);
    BOOST_CHECK_EQUAL(find_value(r.get_obj(), "version").get_int(), 1);
    BOOST_CHECK_EQUAL(find_value(r.get_obj(), "locktime").get_int(), 0);
    BOOST_CHECK_THROW(r = CallRPC(std::string("decoderawtransaction ")+rawtx+" extra"), std::runtime_error);

    // Only check failure cases for sendrawtransaction, there's no network to send to...
    BOOST_CHECK_THROW(CallRPC("sendrawtransaction"), std::runtime_error);
    BOOST_CHECK_THROW(CallRPC("sendrawtransaction null"), std::runtime_error);
    BOOST_CHECK_THROW(CallRPC("sendrawtransaction DEADBEEF"), std::runtime_error);
    BOOST_CHECK_THROW(CallRPC(std::string("sendrawtransaction ")+rawtx+" extra"), std::runtime_error);
}

BOOST_AUTO_TEST_CASE(rpc_togglenetwork)
{
    UniValue r;

    r = CallRPC("getnetworkinfo");
    bool netState = find_value(r.get_obj(), "networkactive").get_bool();
    BOOST_CHECK_EQUAL(netState, true);

    BOOST_CHECK_NO_THROW(CallRPC("setnetworkactive false"));
    r = CallRPC("getnetworkinfo");
    int numConnection = find_value(r.get_obj(), "connections").get_int();
    BOOST_CHECK_EQUAL(numConnection, 0);

    netState = find_value(r.get_obj(), "networkactive").get_bool();
    BOOST_CHECK_EQUAL(netState, false);

    BOOST_CHECK_NO_THROW(CallRPC("setnetworkactive true"));
    r = CallRPC("getnetworkinfo");
    netState = find_value(r.get_obj(), "networkactive").get_bool();
    BOOST_CHECK_EQUAL(netState, true);
}

BOOST_AUTO_TEST_CASE(rpc_rawsign)
{
    UniValue r;
    // input is a 1-of-2 multisig (so is output):
    std::string prevout =
      "[{\"txid\":\"b4cc287e58f87cdae59417329f710f3ecd75a4ee1d2872b7248f50977c8493f3\","
      "\"vout\":1,\"scriptPubKey\":\"a914b10c9df5f7edf436c697f02f1efdba4cf399615187\","
      "\"redeemScript\":\"512103debedc17b3df2badbcdd86d5feb4562b86fe182e5998abd8bcd4f122c6155b1b21027e940bb73ab8732bfdf7f9216ecefca5b94d6df834e77e108f68e66f126044c052ae\"}]";
    // The address and the two keys use this chain's mainnet prefixes (script 22, secret 158).
    r = CallRPC(std::string("createrawtransaction ")+prevout+" "+
      "{\"A8aRNzQnSFcgn2iXd7CzkbRHu9raZFHSkT\":11}");
    std::string notsigned = r.get_str();
    std::string privkey1 = "\"QSGT8Sd8z8aBcc3o7HAGqeEicLjTCU8JzbVmUZcvp4hCx66fsLPE\"";
    std::string privkey2 = "\"QR6Yov9ta4v5JD38kFRx56Z5dYm4TsCLACrEXeeF5AdeBCNKeB44\"";
    r = CallRPC(std::string("signrawtransactionwithkey ")+notsigned+" [] "+prevout);
    BOOST_CHECK(find_value(r.get_obj(), "complete").get_bool() == false);
    r = CallRPC(std::string("signrawtransactionwithkey ")+notsigned+" ["+privkey1+","+privkey2+"] "+prevout);
    BOOST_CHECK(find_value(r.get_obj(), "complete").get_bool() == true);
}

BOOST_AUTO_TEST_CASE(rpc_createraw_op_return)
{
    BOOST_CHECK_NO_THROW(CallRPC("createrawtransaction [{\"txid\":\"a3b807410df0b60fcb9736768df5823938b2f838694939ba45f3c0a1bff150ed\",\"vout\":0}] {\"data\":\"68656c6c6f776f726c64\"}"));

    // Key not "data" (bad address)
    BOOST_CHECK_THROW(CallRPC("createrawtransaction [{\"txid\":\"a3b807410df0b60fcb9736768df5823938b2f838694939ba45f3c0a1bff150ed\",\"vout\":0}] {\"somedata\":\"68656c6c6f776f726c64\"}"), std::runtime_error);

    // Bad hex encoding of data output
    BOOST_CHECK_THROW(CallRPC("createrawtransaction [{\"txid\":\"a3b807410df0b60fcb9736768df5823938b2f838694939ba45f3c0a1bff150ed\",\"vout\":0}] {\"data\":\"12345\"}"), std::runtime_error);
    BOOST_CHECK_THROW(CallRPC("createrawtransaction [{\"txid\":\"a3b807410df0b60fcb9736768df5823938b2f838694939ba45f3c0a1bff150ed\",\"vout\":0}] {\"data\":\"12345g\"}"), std::runtime_error);

    // Data 81 bytes long
    BOOST_CHECK_NO_THROW(CallRPC("createrawtransaction [{\"txid\":\"a3b807410df0b60fcb9736768df5823938b2f838694939ba45f3c0a1bff150ed\",\"vout\":0}] {\"data\":\"010203040506070809101112131415161718192021222324252627282930313233343536373839404142434445464748495051525354555657585960616263646566676869707172737475767778798081\"}"));
}

BOOST_AUTO_TEST_CASE(rpc_format_monetary_values)
{
    BOOST_CHECK(ValueFromAmount(0LL).write() == "0.00000000");
    BOOST_CHECK(ValueFromAmount(1LL).write() == "0.00000001");
    BOOST_CHECK(ValueFromAmount(17622195LL).write() == "0.17622195");
    BOOST_CHECK(ValueFromAmount(50000000LL).write() == "0.50000000");
    BOOST_CHECK(ValueFromAmount(89898989LL).write() == "0.89898989");
    BOOST_CHECK(ValueFromAmount(100000000LL).write() == "1.00000000");
    BOOST_CHECK(ValueFromAmount(2099999999999990LL).write() == "20999999.99999990");
    BOOST_CHECK(ValueFromAmount(2099999999999999LL).write() == "20999999.99999999");

    BOOST_CHECK_EQUAL(ValueFromAmount(0).write(), "0.00000000");
    BOOST_CHECK_EQUAL(ValueFromAmount((COIN/10000)*123456789).write(), "12345.67890000");
    BOOST_CHECK_EQUAL(ValueFromAmount(-COIN).write(), "-1.00000000");
    BOOST_CHECK_EQUAL(ValueFromAmount(-COIN/10).write(), "-0.10000000");

    BOOST_CHECK_EQUAL(ValueFromAmount(COIN*100000000).write(), "100000000.00000000");
    BOOST_CHECK_EQUAL(ValueFromAmount(COIN*10000000).write(), "10000000.00000000");
    BOOST_CHECK_EQUAL(ValueFromAmount(COIN*1000000).write(), "1000000.00000000");
    BOOST_CHECK_EQUAL(ValueFromAmount(COIN*100000).write(), "100000.00000000");
    BOOST_CHECK_EQUAL(ValueFromAmount(COIN*10000).write(), "10000.00000000");
    BOOST_CHECK_EQUAL(ValueFromAmount(COIN*1000).write(), "1000.00000000");
    BOOST_CHECK_EQUAL(ValueFromAmount(COIN*100).write(), "100.00000000");
    BOOST_CHECK_EQUAL(ValueFromAmount(COIN*10).write(), "10.00000000");
    BOOST_CHECK_EQUAL(ValueFromAmount(COIN).write(), "1.00000000");
    BOOST_CHECK_EQUAL(ValueFromAmount(COIN/10).write(), "0.10000000");
    BOOST_CHECK_EQUAL(ValueFromAmount(COIN/100).write(), "0.01000000");
    BOOST_CHECK_EQUAL(ValueFromAmount(COIN/1000).write(), "0.00100000");
    BOOST_CHECK_EQUAL(ValueFromAmount(COIN/10000).write(), "0.00010000");
    BOOST_CHECK_EQUAL(ValueFromAmount(COIN/100000).write(), "0.00001000");
    BOOST_CHECK_EQUAL(ValueFromAmount(COIN/1000000).write(), "0.00000100");
    BOOST_CHECK_EQUAL(ValueFromAmount(COIN/10000000).write(), "0.00000010");
    BOOST_CHECK_EQUAL(ValueFromAmount(COIN/100000000).write(), "0.00000001");

    BOOST_CHECK_EQUAL(ValueFromAmount(std::numeric_limits<CAmount>::max()).write(), "92233720368.54775807");
    BOOST_CHECK_EQUAL(ValueFromAmount(std::numeric_limits<CAmount>::max() - 1).write(), "92233720368.54775806");
    BOOST_CHECK_EQUAL(ValueFromAmount(std::numeric_limits<CAmount>::max() - 2).write(), "92233720368.54775805");
    BOOST_CHECK_EQUAL(ValueFromAmount(std::numeric_limits<CAmount>::max() - 3).write(), "92233720368.54775804");
    // ...
    BOOST_CHECK_EQUAL(ValueFromAmount(std::numeric_limits<CAmount>::min() + 3).write(), "-92233720368.54775805");
    BOOST_CHECK_EQUAL(ValueFromAmount(std::numeric_limits<CAmount>::min() + 2).write(), "-92233720368.54775806");
    BOOST_CHECK_EQUAL(ValueFromAmount(std::numeric_limits<CAmount>::min() + 1).write(), "-92233720368.54775807");
    BOOST_CHECK_EQUAL(ValueFromAmount(std::numeric_limits<CAmount>::min()).write(), "-92233720368.54775808");
}

static UniValue ValueFromString(const std::string &str)
{
    UniValue value;
    BOOST_CHECK(value.setNumStr(str));
    return value;
}

BOOST_AUTO_TEST_CASE(rpc_parse_monetary_values)
{
    BOOST_CHECK_THROW(AmountFromValue(ValueFromString("-0.00000001")), UniValue);
    BOOST_CHECK_EQUAL(AmountFromValue(ValueFromString("0")), 0LL);
    BOOST_CHECK_EQUAL(AmountFromValue(ValueFromString("0.00000000")), 0LL);
    BOOST_CHECK_EQUAL(AmountFromValue(ValueFromString("0.00000001")), 1LL);
    BOOST_CHECK_EQUAL(AmountFromValue(ValueFromString("0.17622195")), 17622195LL);
    BOOST_CHECK_EQUAL(AmountFromValue(ValueFromString("0.5")), 50000000LL);
    BOOST_CHECK_EQUAL(AmountFromValue(ValueFromString("0.50000000")), 50000000LL);
    BOOST_CHECK_EQUAL(AmountFromValue(ValueFromString("0.89898989")), 89898989LL);
    BOOST_CHECK_EQUAL(AmountFromValue(ValueFromString("1.00000000")), 100000000LL);
    BOOST_CHECK_EQUAL(AmountFromValue(ValueFromString("20999999.9999999")), 2099999999999990LL);
    BOOST_CHECK_EQUAL(AmountFromValue(ValueFromString("20999999.99999999")), 2099999999999999LL);

    BOOST_CHECK_EQUAL(AmountFromValue(ValueFromString("1e-8")), COIN/100000000);
    BOOST_CHECK_EQUAL(AmountFromValue(ValueFromString("0.1e-7")), COIN/100000000);
    BOOST_CHECK_EQUAL(AmountFromValue(ValueFromString("0.01e-6")), COIN/100000000);
    BOOST_CHECK_EQUAL(AmountFromValue(ValueFromString("0.0000000000000000000000000000000000000000000000000000000000000000000000000001e+68")), COIN/100000000);
    BOOST_CHECK_EQUAL(AmountFromValue(ValueFromString("10000000000000000000000000000000000000000000000000000000000000000e-64")), COIN);
    BOOST_CHECK_EQUAL(AmountFromValue(ValueFromString("0.000000000000000000000000000000000000000000000000000000000000000100000000000000000000000000000000000000000000000000000e64")), COIN);

    BOOST_CHECK_THROW(AmountFromValue(ValueFromString("1e-9")), UniValue); //should fail
    BOOST_CHECK_THROW(AmountFromValue(ValueFromString("0.000000019")), UniValue); //should fail
    BOOST_CHECK_EQUAL(AmountFromValue(ValueFromString("0.00000001000000")), 1LL); //should pass, cut trailing 0
    BOOST_CHECK_THROW(AmountFromValue(ValueFromString("19e-9")), UniValue); //should fail
    BOOST_CHECK_EQUAL(AmountFromValue(ValueFromString("0.19e-6")), 19); //should pass, leading 0 is present

    BOOST_CHECK_THROW(AmountFromValue(ValueFromString("92233720368.54775808")), UniValue); //overflow error
    BOOST_CHECK_THROW(AmountFromValue(ValueFromString("1e+11")), UniValue); //overflow error
    BOOST_CHECK_THROW(AmountFromValue(ValueFromString("1e11")), UniValue); //overflow error signless
    BOOST_CHECK_THROW(AmountFromValue(ValueFromString("93e+9")), UniValue); //overflow error
}

BOOST_AUTO_TEST_CASE(json_parse_errors)
{
    // Valid
    BOOST_CHECK_EQUAL(ParseNonRFCJSONValue("1.0").get_real(), 1.0);
    // Valid, with leading or trailing whitespace
    BOOST_CHECK_EQUAL(ParseNonRFCJSONValue(" 1.0").get_real(), 1.0);
    BOOST_CHECK_EQUAL(ParseNonRFCJSONValue("1.0 ").get_real(), 1.0);

    BOOST_CHECK_THROW(AmountFromValue(ParseNonRFCJSONValue(".19e-6")), std::runtime_error); //should fail, missing leading 0, therefore invalid JSON
    BOOST_CHECK_EQUAL(AmountFromValue(ParseNonRFCJSONValue("0.00000000000000000000000000000000000001e+30 ")), 1);
    // Invalid, initial garbage
    BOOST_CHECK_THROW(ParseNonRFCJSONValue("[1.0"), std::runtime_error);
    BOOST_CHECK_THROW(ParseNonRFCJSONValue("a1.0"), std::runtime_error);
    // Invalid, trailing garbage
    BOOST_CHECK_THROW(ParseNonRFCJSONValue("1.0sds"), std::runtime_error);
    BOOST_CHECK_THROW(ParseNonRFCJSONValue("1.0]"), std::runtime_error);
    // BTC addresses should fail parsing
    BOOST_CHECK_THROW(ParseNonRFCJSONValue("175tWpb8K1S7NmH4Zx6rewF9WQrcZv245W"), std::runtime_error);
    BOOST_CHECK_THROW(ParseNonRFCJSONValue("3J98t1WpEZ73CNmQviecrnyiWrnqRhWNL"), std::runtime_error);
}

BOOST_AUTO_TEST_CASE(rpc_ban)
{
    BOOST_CHECK_NO_THROW(CallRPC(std::string("clearbanned")));

    UniValue r;
    BOOST_CHECK_NO_THROW(r = CallRPC(std::string("setban 127.0.0.0 add")));
    BOOST_CHECK_THROW(r = CallRPC(std::string("setban 127.0.0.0:8334")), std::runtime_error); //portnumber for setban not allowed
    BOOST_CHECK_NO_THROW(r = CallRPC(std::string("listbanned")));
    UniValue ar = r.get_array();
    UniValue o1 = ar[0].get_obj();
    UniValue adr = find_value(o1, "address");
    BOOST_CHECK_EQUAL(adr.get_str(), "127.0.0.0/32");
    BOOST_CHECK_NO_THROW(CallRPC(std::string("setban 127.0.0.0 remove")));
    BOOST_CHECK_NO_THROW(r = CallRPC(std::string("listbanned")));
    ar = r.get_array();
    BOOST_CHECK_EQUAL(ar.size(), 0U);

    BOOST_CHECK_NO_THROW(r = CallRPC(std::string("setban 127.0.0.0/24 add 9907731200 true")));
    BOOST_CHECK_NO_THROW(r = CallRPC(std::string("listbanned")));
    ar = r.get_array();
    o1 = ar[0].get_obj();
    adr = find_value(o1, "address");
    int64_t banned_until{find_value(o1, "banned_until").get_int64()};
    BOOST_CHECK_EQUAL(adr.get_str(), "127.0.0.0/24");
    BOOST_CHECK_EQUAL(banned_until, 9907731200); // absolute time check

    BOOST_CHECK_NO_THROW(CallRPC(std::string("clearbanned")));

    auto now = 10'000s;
    SetMockTime(now);
    BOOST_CHECK_NO_THROW(r = CallRPC(std::string("setban 127.0.0.0/24 add 200")));
    SetMockTime(now += 2s);
    const int64_t time_remaining_expected{198};
    BOOST_CHECK_NO_THROW(r = CallRPC(std::string("listbanned")));
    ar = r.get_array();
    o1 = ar[0].get_obj();
    adr = find_value(o1, "address");
    banned_until = find_value(o1, "banned_until").get_int64();
    const int64_t ban_created{find_value(o1, "ban_created").get_int64()};
    const int64_t ban_duration{find_value(o1, "ban_duration").get_int64()};
    const int64_t time_remaining{find_value(o1, "time_remaining").get_int64()};
    BOOST_CHECK_EQUAL(adr.get_str(), "127.0.0.0/24");
    BOOST_CHECK_EQUAL(banned_until, time_remaining_expected + now.count());
    BOOST_CHECK_EQUAL(ban_duration, banned_until - ban_created);
    BOOST_CHECK_EQUAL(time_remaining, time_remaining_expected);

    // must throw an exception because 127.0.0.1 is in already banned subnet range
    BOOST_CHECK_THROW(r = CallRPC(std::string("setban 127.0.0.1 add")), std::runtime_error);

    BOOST_CHECK_NO_THROW(CallRPC(std::string("setban 127.0.0.0/24 remove")));
    BOOST_CHECK_NO_THROW(r = CallRPC(std::string("listbanned")));
    ar = r.get_array();
    BOOST_CHECK_EQUAL(ar.size(), 0U);

    BOOST_CHECK_NO_THROW(r = CallRPC(std::string("setban 127.0.0.0/255.255.0.0 add")));
    BOOST_CHECK_THROW(r = CallRPC(std::string("setban 127.0.1.1 add")), std::runtime_error);

    BOOST_CHECK_NO_THROW(CallRPC(std::string("clearbanned")));
    BOOST_CHECK_NO_THROW(r = CallRPC(std::string("listbanned")));
    ar = r.get_array();
    BOOST_CHECK_EQUAL(ar.size(), 0U);


    BOOST_CHECK_THROW(r = CallRPC(std::string("setban test add")), std::runtime_error); //invalid IP

    //IPv6 tests
    BOOST_CHECK_NO_THROW(r = CallRPC(std::string("setban FE80:0000:0000:0000:0202:B3FF:FE1E:8329 add")));
    BOOST_CHECK_NO_THROW(r = CallRPC(std::string("listbanned")));
    ar = r.get_array();
    o1 = ar[0].get_obj();
    adr = find_value(o1, "address");
    BOOST_CHECK_EQUAL(adr.get_str(), "fe80::202:b3ff:fe1e:8329/128");

    BOOST_CHECK_NO_THROW(CallRPC(std::string("clearbanned")));
    BOOST_CHECK_NO_THROW(r = CallRPC(std::string("setban 2001:db8::/ffff:fffc:0:0:0:0:0:0 add")));
    BOOST_CHECK_NO_THROW(r = CallRPC(std::string("listbanned")));
    ar = r.get_array();
    o1 = ar[0].get_obj();
    adr = find_value(o1, "address");
    BOOST_CHECK_EQUAL(adr.get_str(), "2001:db8::/30");

    BOOST_CHECK_NO_THROW(CallRPC(std::string("clearbanned")));
    BOOST_CHECK_NO_THROW(r = CallRPC(std::string("setban 2001:4d48:ac57:400:cacf:e9ff:fe1d:9c63/128 add")));
    BOOST_CHECK_NO_THROW(r = CallRPC(std::string("listbanned")));
    ar = r.get_array();
    o1 = ar[0].get_obj();
    adr = find_value(o1, "address");
    BOOST_CHECK_EQUAL(adr.get_str(), "2001:4d48:ac57:400:cacf:e9ff:fe1d:9c63/128");
}

#if ENABLE_MINER
BOOST_AUTO_TEST_CASE(rpc_convert_values_generatetoaddress)
{
    UniValue result;

    BOOST_CHECK_NO_THROW(result = RPCConvertValues("generatetoaddress", {"101", "yhq7ifNCtTKEpY4Yu5XPCcztQco6Fh6JsZ"}));
    BOOST_CHECK_EQUAL(result[0].get_int(), 101);
    BOOST_CHECK_EQUAL(result[1].get_str(), "yhq7ifNCtTKEpY4Yu5XPCcztQco6Fh6JsZ");

    BOOST_CHECK_NO_THROW(result = RPCConvertValues("generatetoaddress", {"101", "yTretFTpoi3oQ3maZk5QadGaDWPiKnmDBc"}));
    BOOST_CHECK_EQUAL(result[0].get_int(), 101);
    BOOST_CHECK_EQUAL(result[1].get_str(), "yTretFTpoi3oQ3maZk5QadGaDWPiKnmDBc");

    BOOST_CHECK_NO_THROW(result = RPCConvertValues("generatetoaddress", {"1", "yNbNZyCiTYSFtDwEXt7jChV7tZVYX862ua", "9"}));
    BOOST_CHECK_EQUAL(result[0].get_int(), 1);
    BOOST_CHECK_EQUAL(result[1].get_str(), "yNbNZyCiTYSFtDwEXt7jChV7tZVYX862ua");
    BOOST_CHECK_EQUAL(result[2].get_int(), 9);

    BOOST_CHECK_NO_THROW(result = RPCConvertValues("generatetoaddress", {"1", "yTG8jLL3MvteKXgbEcHyaN7JvTPCejQpSh", "9"}));
    BOOST_CHECK_EQUAL(result[0].get_int(), 1);
    BOOST_CHECK_EQUAL(result[1].get_str(), "yTG8jLL3MvteKXgbEcHyaN7JvTPCejQpSh");
    BOOST_CHECK_EQUAL(result[2].get_int(), 9);
}
#endif // ENABLE_MINER

BOOST_AUTO_TEST_CASE(rpc_getblockstats_calculate_percentiles_by_size)
{
    int64_t total_size = 200;
    std::vector<std::pair<CAmount, int64_t>> feerates;
    CAmount result[NUM_GETBLOCKSTATS_PERCENTILES] = { 0 };

    for (int64_t i = 0; i < 100; i++) {
        feerates.emplace_back(std::make_pair(1 ,1));
    }

    for (int64_t i = 0; i < 100; i++) {
        feerates.emplace_back(std::make_pair(2 ,1));
    }

    CalculatePercentilesBySize(result, feerates, total_size);
    BOOST_CHECK_EQUAL(result[0], 1);
    BOOST_CHECK_EQUAL(result[1], 1);
    BOOST_CHECK_EQUAL(result[2], 1);
    BOOST_CHECK_EQUAL(result[3], 2);
    BOOST_CHECK_EQUAL(result[4], 2);

    // Test with more pairs, and two pairs overlapping 2 percentiles.
    total_size = 100;
    CAmount result2[NUM_GETBLOCKSTATS_PERCENTILES] = { 0 };
    feerates.clear();

    feerates.emplace_back(std::make_pair(1, 9));
    feerates.emplace_back(std::make_pair(2 , 16)); //10th + 25th percentile
    feerates.emplace_back(std::make_pair(4 ,50)); //50th + 75th percentile
    feerates.emplace_back(std::make_pair(5 ,10));
    feerates.emplace_back(std::make_pair(9 ,15));  // 90th percentile

    CalculatePercentilesBySize(result2, feerates, total_size);

    BOOST_CHECK_EQUAL(result2[0], 2);
    BOOST_CHECK_EQUAL(result2[1], 2);
    BOOST_CHECK_EQUAL(result2[2], 4);
    BOOST_CHECK_EQUAL(result2[3], 4);
    BOOST_CHECK_EQUAL(result2[4], 9);

    // Same test as above, but one of the percentile-overlapping pairs is split in 2.
    total_size = 100;
    CAmount result3[NUM_GETBLOCKSTATS_PERCENTILES] = { 0 };
    feerates.clear();

    feerates.emplace_back(std::make_pair(1, 9));
    feerates.emplace_back(std::make_pair(2 , 11)); // 10th percentile
    feerates.emplace_back(std::make_pair(2 , 5)); // 25th percentile
    feerates.emplace_back(std::make_pair(4 ,50)); //50th + 75th percentile
    feerates.emplace_back(std::make_pair(5 ,10));
    feerates.emplace_back(std::make_pair(9 ,15)); // 90th percentile

    CalculatePercentilesBySize(result3, feerates, total_size);

    BOOST_CHECK_EQUAL(result3[0], 2);
    BOOST_CHECK_EQUAL(result3[1], 2);
    BOOST_CHECK_EQUAL(result3[2], 4);
    BOOST_CHECK_EQUAL(result3[3], 4);
    BOOST_CHECK_EQUAL(result3[4], 9);

    // Test with one transaction spanning all percentiles.
    total_size = 104;
    CAmount result4[NUM_GETBLOCKSTATS_PERCENTILES] = { 0 };
    feerates.clear();

    feerates.emplace_back(std::make_pair(1, 100));
    feerates.emplace_back(std::make_pair(2, 1));
    feerates.emplace_back(std::make_pair(3, 1));
    feerates.emplace_back(std::make_pair(3, 1));
    feerates.emplace_back(std::make_pair(999999, 1));

    CalculatePercentilesBySize(result4, feerates, total_size);

    for (int64_t i = 0; i < NUM_GETBLOCKSTATS_PERCENTILES; i++) {
        BOOST_CHECK_EQUAL(result4[i], 1);
    }
}

BOOST_AUTO_TEST_CASE(help_example)
{
    // test different argument types
    const RPCArgList& args = {{"foo", "bar"}, {"b", true}, {"n", 1}};
    BOOST_CHECK_EQUAL(HelpExampleCliNamed("test", args), "> defcon-cli -named test foo=bar b=true n=1\n");
    BOOST_CHECK_EQUAL(HelpExampleRpcNamed("test", args), "> curl --user myusername --data-binary '{\"jsonrpc\": \"1.0\", \"id\": \"curltest\", \"method\": \"test\", \"params\": {\"foo\":\"bar\",\"b\":true,\"n\":1}}' -H 'content-type: text/plain;' http://127.0.0.1:8193/\n");

    // test shell escape
    BOOST_CHECK_EQUAL(HelpExampleCliNamed("test", {{"foo", "b'ar"}}), "> defcon-cli -named test foo='b'''ar'\n");
    BOOST_CHECK_EQUAL(HelpExampleCliNamed("test", {{"foo", "b\"ar"}}), "> defcon-cli -named test foo='b\"ar'\n");
    BOOST_CHECK_EQUAL(HelpExampleCliNamed("test", {{"foo", "b ar"}}), "> defcon-cli -named test foo='b ar'\n");

    // test object params
    UniValue obj_value(UniValue::VOBJ);
    obj_value.pushKV("foo", "bar");
    obj_value.pushKV("b", false);
    obj_value.pushKV("n", 1);
    BOOST_CHECK_EQUAL(HelpExampleCliNamed("test", {{"name", obj_value}}), "> defcon-cli -named test name='{\"foo\":\"bar\",\"b\":false,\"n\":1}'\n");
    BOOST_CHECK_EQUAL(HelpExampleRpcNamed("test", {{"name", obj_value}}), "> curl --user myusername --data-binary '{\"jsonrpc\": \"1.0\", \"id\": \"curltest\", \"method\": \"test\", \"params\": {\"name\":{\"foo\":\"bar\",\"b\":false,\"n\":1}}}' -H 'content-type: text/plain;' http://127.0.0.1:8193/\n");

    // test array params
    UniValue arr_value(UniValue::VARR);
    arr_value.push_back("bar");
    arr_value.push_back(false);
    arr_value.push_back(1);
    BOOST_CHECK_EQUAL(HelpExampleCliNamed("test", {{"name", arr_value}}), "> defcon-cli -named test name='[\"bar\",false,1]'\n");
    BOOST_CHECK_EQUAL(HelpExampleRpcNamed("test", {{"name", arr_value}}), "> curl --user myusername --data-binary '{\"jsonrpc\": \"1.0\", \"id\": \"curltest\", \"method\": \"test\", \"params\": {\"name\":[\"bar\",false,1]}}' -H 'content-type: text/plain;' http://127.0.0.1:8193/\n");

    // test types don't matter for shell
    BOOST_CHECK_EQUAL(HelpExampleCliNamed("foo", {{"arg", true}}), HelpExampleCliNamed("foo", {{"arg", "true"}}));

    // test types matter for Rpc
    BOOST_CHECK_NE(HelpExampleRpcNamed("foo", {{"arg", true}}), HelpExampleRpcNamed("foo", {{"arg", "true"}}));
}

BOOST_AUTO_TEST_CASE(rpc_bls)
{
    UniValue r;

#ifdef ENABLE_WALLET
    // With the wallet built in, bls generate stores the new secret in the loaded wallet's BLS key store, so it
    // refuses here, where no wallet is loaded; rpc_bls.py covers it with a wallet. The fromsecret checks below
    // take a key pair made here in each scheme instead.
    BOOST_CHECK_EXCEPTION(CallRPC(std::string("bls generate")), std::runtime_error, HasReason("No wallet is loaded"));
    CBLSSecretKey sk_legacy;
    sk_legacy.MakeNewKey();
    std::string secret_legacy = sk_legacy.ToString();
    std::string public_legacy = sk_legacy.GetPublicKey().ToString(/*specificLegacyScheme=*/true);
    CBLSSecretKey sk_basic;
    sk_basic.MakeNewKey();
    std::string secret_basic = sk_basic.ToString();
    std::string public_basic = sk_basic.GetPublicKey().ToString(/*specificLegacyScheme=*/false);
#else
    BOOST_CHECK_NO_THROW(r = CallRPC(std::string("bls generate")));
    BOOST_CHECK_EQUAL(find_value(r.get_obj(), "scheme").get_str(), "basic");

    BOOST_CHECK_NO_THROW(r = CallRPC(std::string("bls generate 1")));
    BOOST_CHECK_EQUAL(find_value(r.get_obj(), "scheme").get_str(), "legacy");
    std::string secret_legacy = find_value(r.get_obj(), "secret").get_str();
    std::string public_legacy = find_value(r.get_obj(), "public").get_str();

    BOOST_CHECK_NO_THROW(r = CallRPC(std::string("bls generate 0")));
    BOOST_CHECK_EQUAL(find_value(r.get_obj(), "scheme").get_str(), "basic");
    std::string secret_basic = find_value(r.get_obj(), "secret").get_str();
    std::string public_basic = find_value(r.get_obj(), "public").get_str();
#endif

    BOOST_CHECK_NO_THROW(r = CallRPC(std::string("bls fromsecret ") + secret_basic));
    BOOST_CHECK_EQUAL(find_value(r.get_obj(), "scheme").get_str(), "basic");
    BOOST_CHECK_EQUAL(find_value(r.get_obj(), "public").get_str(), public_basic);

    BOOST_CHECK_NO_THROW(r = CallRPC(std::string("bls fromsecret ") + secret_legacy + std::string(" 1")));
    BOOST_CHECK_EQUAL(find_value(r.get_obj(), "scheme").get_str(), "legacy");
    BOOST_CHECK_EQUAL(find_value(r.get_obj(), "public").get_str(), public_legacy);

    BOOST_CHECK_NO_THROW(r = CallRPC(std::string("bls fromsecret ") + secret_basic + std::string(" 0")));
    BOOST_CHECK_EQUAL(find_value(r.get_obj(), "scheme").get_str(), "basic");
    BOOST_CHECK(find_value(r.get_obj(), "public").get_str() != public_legacy);

    BOOST_CHECK_NO_THROW(r = CallRPC(std::string("bls fromsecret ") + secret_basic + std::string(" 0")));
    BOOST_CHECK_EQUAL(find_value(r.get_obj(), "scheme").get_str(), "basic");
    BOOST_CHECK_EQUAL(find_value(r.get_obj(), "public").get_str(), public_basic);

    BOOST_CHECK_NO_THROW(r = CallRPC(std::string("bls fromsecret ") + secret_basic + std::string(" 1")));
    BOOST_CHECK_EQUAL(find_value(r.get_obj(), "scheme").get_str(), "legacy");
    BOOST_CHECK(find_value(r.get_obj(), "public").get_str() != public_basic);

    std::string secret = "0b072b1b8b28335b0460aa695ee8ce1f60dc01e6eb12655ece2a877379dfdb51";
    BOOST_CHECK_NO_THROW(r = CallRPC(std::string("bls fromsecret ") + secret + " 1"));
    BOOST_CHECK_EQUAL(find_value(r.get_obj(), "scheme").get_str(), "legacy");
    BOOST_CHECK_EQUAL(find_value(r.get_obj(), "public").get_str(), "9379c28e0f50546906fe733f1222c8f7e39574d513790034f1fec1476286eb652a350c8c0e630cd2cc60d10c26d6f6ee");
    BOOST_CHECK_NO_THROW(r = CallRPC(std::string("bls fromsecret ") + secret));
    BOOST_CHECK_EQUAL(find_value(r.get_obj(), "scheme").get_str(), "basic");
    BOOST_CHECK_EQUAL(find_value(r.get_obj(), "public").get_str(), "b379c28e0f50546906fe733f1222c8f7e39574d513790034f1fec1476286eb652a350c8c0e630cd2cc60d10c26d6f6ee");
}

BOOST_AUTO_TEST_CASE(rpc_command_lists)
{
    // The main help groups the commands by topic. The topics come in
    // alphabetical order whatever their case, and a topic that begins with
    // another one's name comes after it. The Qt console test measures the
    // lists of subcommands and the completion against the same rule.
    const std::string help{CallRPC("help").get_str()};
    std::vector<std::string> titles;
    std::set<std::string> in_help;
    for (const std::string& line : SplitString(help, '\n')) {
        if (line.rfind("== ", 0) == 0) {
            titles.push_back(line.substr(3, line.size() - 6));
        } else if (!line.empty()) {
            in_help.insert(line.substr(0, line.find(' ')));
        }
    }
    std::vector<std::string> sorted{titles};
    std::sort(sorted.begin(), sorted.end(), [](const std::string& a, const std::string& b) { return ToLower(a) < ToLower(b); });
    BOOST_CHECK(titles == sorted);
    const auto has_title = [&titles](const std::string& title) { return std::count(titles.begin(), titles.end(), title) == 1; };
    for (const char* topic : {"CoinJoin", "Governance", "Keys and signatures", "Masternodes", "Network", "Network security", "Sentinel", "Staking"}) {
        BOOST_CHECK_MESSAGE(has_title(topic), topic);
    }
    for (const char* gone : {"Evo", "DeFCoN", "Hidden"}) {
        BOOST_CHECK_MESSAGE(std::count(titles.begin(), titles.end(), gone) == 0, gone);
    }

    // The main help lists every listed command that is not a subcommand, and
    // nothing else.
    const std::vector<std::string> listed{tableRPC.listedCommands()};
    std::set<std::string> expected;
    for (const std::string& name : listed) {
        if (name.find(' ') == std::string::npos) expected.insert(name);
    }
    BOOST_CHECK(in_help == expected);
    const auto is_listed = [&listed](const std::string& name) { return std::count(listed.begin(), listed.end(), name) == 1; };
    for (const char* name : {"help", "getblockcount", "quorum", "quorum list", "masternode connect", "protx info", "bls generate", "dslstatus", "getcoinjoininfo", "getstakinginfo"}) {
        BOOST_CHECK_MESSAGE(is_listed(name), name);
    }

    // Developer, deprecated and hidden commands are left out of the lists, and
    // "help <command>" still describes them.
    for (const std::string name : {"faultinject", "faultinject set", "quorum dkgsimerror", "quorum platformsign", "getassetunlockstatuses", "masternode current", "masternode winner", "setmocktime"}) {
        BOOST_CHECK_MESSAGE(!is_listed(name), name);
        BOOST_CHECK_MESSAGE(CallRPC("help " + name).get_str().rfind(name, 0) == 0, name);
    }
}

BOOST_AUTO_TEST_CASE(rpc_command_flags)
{
    // The flag table (rpc/commandflags.h) has a row for exactly the commands the
    // command lists offer: the node's, the wallet's and the ZMQ ones, as this
    // build registers them. A listed command without a row fails here, and so
    // does a row whose command is gone or no longer listed.
    std::set<std::string> listed;
    for (const std::string& name : tableRPC.listedCommands()) listed.insert(name);
#if ENABLE_ZMQ
    {
        // init.cpp registers these when the node starts; this fixture does not.
        CRPCTable zmq;
        RegisterZMQRPCCommands(zmq);
        for (const std::string& name : zmq.listedCommands()) listed.insert(name);
    }
#endif
    std::set<std::string> wallet_listed;
#ifdef ENABLE_WALLET
    for (const CRPCCommand& command : GetWalletRPCCommands()) {
        if (command.listed()) wallet_listed.insert(command.name);
    }
    listed.insert(wallet_listed.begin(), wallet_listed.end());
#endif

    const std::vector<std::pair<std::string, uint8_t>> table{RPCCommandFlagTable()};
    std::set<std::string> rows;
    for (size_t i = 0; i < table.size(); ++i) {
        // In name order without repeats, which the lookup's binary search needs.
        if (i > 0) BOOST_CHECK_MESSAGE(table[i - 1].first < table[i].first, table[i].first);
        rows.insert(table[i].first);
    }
    std::string missing, stale;
    for (const std::string& name : listed) {
        if (rows.count(name) == 0) missing += " " + name;
    }
    for (const std::string& name : rows) {
        if (listed.count(name) == 0) stale += " " + name;
    }
    BOOST_CHECK_MESSAGE(missing.empty(), "listed without a row:" + missing);
    BOOST_CHECK_MESSAGE(stale.empty(), "rows without a listed command:" + stale);

    for (const auto& [name, flags] : table) {
        BOOST_CHECK_MESSAGE(GetRPCCommandFlags(name) == flags, name);
        // A parent is exactly a command with listed subcommands, and says nothing else.
        const bool parent = std::any_of(listed.begin(), listed.end(), [&name = name](const std::string& other) { return other.rfind(name + " ", 0) == 0; });
        BOOST_CHECK_MESSAGE(((flags & CMDFLAG_SUBCOMMANDS) != 0) == parent, name);
        if (flags & CMDFLAG_SUBCOMMANDS) BOOST_CHECK_MESSAGE(flags == CMDFLAG_SUBCOMMANDS, name);
        if (flags & CMDFLAG_UNLOCK) BOOST_CHECK_MESSAGE((flags & CMDFLAG_WALLET) != 0, name);
        if (flags & CMDFLAG_BEFORE_POS) BOOST_CHECK_MESSAGE((flags & CMDFLAG_CHANGES) != 0, name);
        if (flags & CMDFLAG_MASTERNODE_NO_WALLET) BOOST_CHECK_MESSAGE((flags & CMDFLAG_WALLET) != 0, name);
    }
    BOOST_CHECK(!GetRPCCommandFlags("nosuchcommand"));
#ifdef ENABLE_WALLET
    // A locked wallet whose key pool is empty refuses new addresses until it is unlocked;
    // "protx list wallet" refuses without a wallet (a doubtful case errs towards caution).
    BOOST_CHECK(GetRPCCommandFlags("getnewaddress") == (CMDFLAG_CHANGES | CMDFLAG_WALLET | CMDFLAG_UNLOCK));
    BOOST_CHECK(GetRPCCommandFlags("getrawchangeaddress") == (CMDFLAG_CHANGES | CMDFLAG_WALLET | CMDFLAG_UNLOCK));
    BOOST_CHECK(GetRPCCommandFlags("protx list") == CMDFLAG_WALLET);
#else
    BOOST_CHECK(GetRPCCommandFlags("protx list") == 0);
#endif
    BOOST_CHECK(!GetRPCCommandFlags("protx "));

#ifdef ENABLE_WALLET
    // The wallet's commands need a loaded wallet, except the five that manage
    // wallets and work with none loaded.
    std::set<std::string> without_wallet;
    for (const std::string& name : wallet_listed) {
        const std::optional<uint8_t> flags{GetRPCCommandFlags(name)};
        if (flags && (*flags & CMDFLAG_WALLET) == 0) without_wallet.insert(name);
    }
    const std::set<std::string> wallet_management{"createwallet", "listwalletdir", "listwallets", "loadwallet", "restorewallet"};
    BOOST_CHECK(without_wallet == wallet_management);
#endif

    // The rows with the rarer flags, by name, so that a change to them is deliberate.
    std::set<std::string> before_pos, masternode_no_wallet;
    for (const auto& [name, flags] : table) {
        if (flags & CMDFLAG_BEFORE_POS) before_pos.insert(name);
        if (flags & CMDFLAG_MASTERNODE_NO_WALLET) masternode_no_wallet.insert(name);
    }
    std::set<std::string> expected_before_pos;
#if ENABLE_MINER
    for (const char* name : {"generateblock", "generatetoaddress", "generatetodescriptor"}) expected_before_pos.insert(name);
#endif
    BOOST_CHECK(before_pos == expected_before_pos);
#ifdef ENABLE_WALLET
    BOOST_CHECK(masternode_no_wallet == std::set<std::string>{"getcoinjoininfo"});
#else
    BOOST_CHECK(masternode_no_wallet.empty());
#endif

    BOOST_CHECK(GetRPCCommandFlags("getblockcount") == uint8_t{0});
    BOOST_CHECK(GetRPCCommandFlags("stop") == uint8_t{CMDFLAG_CHANGES});
    BOOST_CHECK(GetRPCCommandFlags("protx") == uint8_t{CMDFLAG_SUBCOMMANDS});
    // Changes that are easy to miss: "gobject list" and "gobject diff" set where
    // the next "gobject diff" starts, "scantxoutset abort" stops another
    // caller's scan, getblocktemplate keeps its template for later calls (and
    // is not "before proof of stake": its proposal mode checks a given block).
    BOOST_CHECK(GetRPCCommandFlags("gobject list") == uint8_t{CMDFLAG_CHANGES});
    BOOST_CHECK(GetRPCCommandFlags("gobject diff") == uint8_t{CMDFLAG_CHANGES});
    BOOST_CHECK(GetRPCCommandFlags("scantxoutset") == uint8_t{CMDFLAG_CHANGES});
    BOOST_CHECK(GetRPCCommandFlags("getblocktemplate") == uint8_t{CMDFLAG_CHANGES});
    // Housekeeping the node also does on its own is not a change: listbanned
    // drops expired bans, savemempool writes mempool.dat.
    BOOST_CHECK(GetRPCCommandFlags("listbanned") == uint8_t{0});
    BOOST_CHECK(GetRPCCommandFlags("savemempool") == uint8_t{0});
#ifdef ENABLE_WALLET
    // A node that is not a masternode refuses without a loaded wallet; a masternode answers without one.
    BOOST_CHECK(GetRPCCommandFlags("getcoinjoininfo") == uint8_t{CMDFLAG_WALLET | CMDFLAG_MASTERNODE_NO_WALLET});
#else
    BOOST_CHECK(GetRPCCommandFlags("getcoinjoininfo") == uint8_t{0});
#endif
}

// getaddressbalance over an address index written by hand, for what a chain of blocks does not produce:
// - an entry above the tip (the index is written with every block, the tip that a node loads can be behind it): without
//   a height every entry counts, as it always did; with a height the entries above it are left out;
// - sums at the limit of an amount: the largest amount is still given, one more stops the call, for what was received
//   and for what was spent; what was spent cannot be the lowest number either (it goes out above zero).
BOOST_AUTO_TEST_CASE(rpc_getaddressbalance_over_an_index_written_by_hand)
{
    const bool index_was_on{fAddressIndex};
    fAddressIndex = true;
    const int tip{WITH_LOCK(::cs_main, return m_node.chainman->ActiveChain().Height())};
    const CAmount most{std::numeric_limits<CAmount>::max()};
    uint32_t next_tx{0};
    // One entry of an ordinary transaction (not a generated output), each of a transaction of its own
    const auto entry = [&](const uint160& of, int height, CAmount amount) {
        ++next_tx;
        return CAddressIndexEntry{CAddressIndexKey{AddressType::P2PK_OR_P2PKH, of, height, /*block_tx_pos=*/2,
                                                   uint256S(ToString(1000 + next_tx)), /*tx_index=*/0, /*tx_spent=*/amount < 0},
                                  amount};
    };
    const auto name = [](const uint160& of) { return EncodeDestination(PKHash{of}); };
    const auto ask = [&](const uint160& of, const std::string& more = "") {
        return CallRPC("getaddressbalance {\"addresses\":[\"" + name(of) + "\"]" + more + "}");
    };
    const auto stops = [&](const uint160& of, const std::string& message) {
        try {
            ask(of);
        } catch (const std::runtime_error& e) {
            return std::string{e.what()} == message;
        }
        return false;
    };
    const std::string too_much{"An amount of the address(es) is more than a number of duffs can hold"};

    const auto address = [](unsigned char n) { return uint160{std::vector<unsigned char>(20, n)}; };
    const uint160 ahead{address(1)}, received_most{address(2)}, received_more{address(3)};
    const uint160 spent_most{address(4)}, spent_more{address(5)}, spent_lowest{address(6)}, apart{address(7)};
    const std::vector<CAddressIndexEntry> entries{
        // at the tip and one block above it
        entry(ahead, tip, 10), entry(ahead, tip + 1, 7),
        // received: the largest amount, and one more
        entry(received_most, tip, most - 5), entry(received_most, tip, -(most - 5)), entry(received_most, tip, 5),
        entry(received_more, tip, most - 5), entry(received_more, tip, -(most - 5)), entry(received_more, tip, 6),
        // spent, with nothing received (what an index that lost entries can hold): the largest amount; the lowest
        // number, which every sum can hold and which has no counterpart above zero; and one beyond it
        entry(spent_most, tip, -(most - 5)), entry(spent_most, tip, -5),
        entry(spent_lowest, tip, -(most - 5)), entry(spent_lowest, tip, -6),
        entry(spent_more, tip, -(most - 5)), entry(spent_more, tip, -7),
        // generated outputs that are not mature and the rest are added up apart: neither sum is too much here
        CAddressIndexEntry{CAddressIndexKey{AddressType::P2PK_OR_P2PKH, apart, tip, /*block_tx_pos=*/0, uint256S("f1"), 0, false}, most - 5},
        entry(apart, tip, -(most - 5)),
        CAddressIndexEntry{CAddressIndexKey{AddressType::P2PK_OR_P2PKH, apart, tip, /*block_tx_pos=*/0, uint256S("f2"), 0, false}, 4},
    };
    BOOST_REQUIRE(WITH_LOCK(::cs_main, return m_node.chainman->m_blockman.m_block_tree_db->WriteAddressIndex(entries)));

    // Without a height the entry above the tip counts ...
    UniValue all{ask(ahead)};
    BOOST_CHECK_EQUAL(all["balance"].get_int64(), 17);
    BOOST_CHECK_EQUAL(all["received"].get_int64(), 17);
    BOOST_CHECK_EQUAL(all["txcount"].get_int64(), 2);
    BOOST_CHECK_EQUAL(all["first_height"].get_int(), tip);
    BOOST_CHECK_EQUAL(all["last_height"].get_int(), tip + 1);
    // ... and with the tip's height it does not
    UniValue at_tip{ask(ahead, ",\"height\":" + ToString(tip))};
    BOOST_CHECK_EQUAL(at_tip["balance"].get_int64(), 10);
    BOOST_CHECK_EQUAL(at_tip["received"].get_int64(), 10);
    BOOST_CHECK_EQUAL(at_tip["txcount"].get_int64(), 1);
    BOOST_CHECK_EQUAL(at_tip["last_height"].get_int(), tip);
    BOOST_CHECK_THROW(ask(ahead, ",\"height\":" + ToString(tip + 1)), std::runtime_error);

    // The largest amount received is given; one more stops the call
    BOOST_CHECK_EQUAL(ask(received_most)["received"].get_int64(), most);
    BOOST_CHECK(stops(received_more, too_much));
    // The same for what was spent ...
    BOOST_CHECK_EQUAL(ask(spent_most)["sent"].get_int64(), most);
    BOOST_CHECK_EQUAL(ask(spent_most)["balance"].get_int64(), -most);
    // ... which cannot be the lowest number (every sum can hold it, its counterpart above zero cannot), nor beyond it
    BOOST_CHECK(stops(spent_lowest, too_much));
    BOOST_CHECK(stops(spent_more, too_much));
    // The balance's sums lie between what was spent and what was received, so they fit where those two do: here close
    // to the limit on both sides
    BOOST_CHECK_EQUAL(ask(apart)["received"].get_int64(), most - 1);
    BOOST_CHECK_EQUAL(ask(apart)["balance_immature"].get_int64(), most - 1);
    BOOST_CHECK_EQUAL(ask(apart)["balance_spendable"].get_int64(), -(most - 5));
    BOOST_CHECK_EQUAL(ask(apart)["balance"].get_int64(), 4);

    fAddressIndex = index_was_on;
}

BOOST_AUTO_TEST_CASE(rpc_address_index_pages_over_an_index_written_by_hand)
{
    CBlockTreeDB& db{*m_node.chainman->m_blockman.m_block_tree_db};
    const AddressType pkh{AddressType::P2PK_OR_P2PKH};
    const auto address = [](unsigned char n) { return uint160{std::vector<unsigned char>(20, n)}; };
    const uint160 mine{address(0x22)};
    const auto key = [](const uint160& of, int height, uint32_t pos, const std::string& tx, uint32_t index, bool spending,
                        AddressType type = AddressType::P2PK_OR_P2PKH) {
        return CAddressIndexKey{type, of, height, pos, uint256S(tx), index, spending};
    };
    std::vector<CAddressIndexEntry> entries;
    CAmount amount{0};
    const auto add = [&](const CAddressIndexKey& k) { ++amount; entries.emplace_back(k, k.m_tx_spent ? -amount : amount); };
    // Neighbours in the index on both sides of the address, and the same bytes under the other type (after them all)
    add(key(address(0x21), 5, 1, "a1", 0, false));
    add(key(address(0x23), 1, 1, "a2", 0, false));
    add(key(mine, 7, 1, "a3", 0, false, AddressType::P2SH));
    // The address: in block 10 two transactions, the second with an input and an output of index 0 and outputs 1,
    // 255 and 256 (an index is stored little-endian: its order is 0, 256, 1, 255); one transaction in block 11, two in
    // block 12
    add(key(mine, 10, 1, "b1", 0, false));
    add(key(mine, 10, 2, "b2", 0, true));
    add(key(mine, 10, 2, "b2", 0, false));
    add(key(mine, 10, 2, "b2", 1, false));
    add(key(mine, 10, 2, "b2", 255, false));
    add(key(mine, 10, 2, "b2", 256, false));
    add(key(mine, 11, 0, "c1", 0, false));
    add(key(mine, 12, 3, "d1", 1, true));
    add(key(mine, 12, 4, "d2", 0, false));
    BOOST_REQUIRE(WITH_LOCK(::cs_main, return db.WriteAddressIndex(entries)));

    const auto same_tx = [](const CAddressIndexKey& a, const CAddressIndexKey& b) {
        return a.m_block_height == b.m_block_height && a.m_block_tx_pos == b.m_block_tx_pos;
    };
    const auto same = [](const std::vector<CAddressIndexEntry>& a, const std::vector<CAddressIndexEntry>& b) {
        return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](const auto& x, const auto& y) {
            return x.first.m_address_type == y.first.m_address_type && x.first.m_address_bytes == y.first.m_address_bytes &&
                   x.first.m_block_height == y.first.m_block_height && x.first.m_block_tx_pos == y.first.m_block_tx_pos &&
                   x.first.m_tx_hash == y.first.m_tx_hash && x.first.m_tx_index == y.first.m_tx_index &&
                   x.first.m_tx_spent == y.first.m_tx_spent && x.second == y.second;
        });
    };
    const auto read_page = [&](int start, int end, const std::optional<CAddressIndexKey>& after, bool reverse, bool group,
                               size_t limit, bool& more) {
        std::vector<CAddressIndexEntry> page;
        more = true;
        BOOST_REQUIRE(WITH_LOCK(::cs_main, return db.ReadAddressIndexPage(mine, pkh, start, end, after, reverse, group, limit, page, more)));
        return page;
    };

    std::vector<CAddressIndexEntry> all;
    BOOST_REQUIRE(WITH_LOCK(::cs_main, return db.ReadAddressIndex(mine, pkh, all, 0, 0)));
    BOOST_REQUIRE_EQUAL(all.size(), 9U);
    // The second transaction's entries in the index's order
    std::vector<std::pair<uint32_t, bool>> second;
    for (const auto& [k, _] : all) {
        if (k.m_block_height == 10 && k.m_block_tx_pos == 2) second.emplace_back(k.m_tx_index, k.m_tx_spent);
    }
    BOOST_CHECK(second == (std::vector<std::pair<uint32_t, bool>>{{0, false}, {0, true}, {256, false}, {1, false}, {255, false}}));

    // Every range (start counts only with an end above zero, an end of zero is no end), both ways, entries and
    // transactions, every limit: the pages joined are the entries in range, a full page before each next one
    for (const auto& [start, end] : std::vector<std::pair<int, int>>{{0, 0}, {11, 12}, {0, 10}, {11, 0}, {10, 10}, {13, 20}}) {
        std::vector<CAddressIndexEntry> in_range;
        for (const auto& e : all) {
            if (end > 0 && e.first.m_block_height > end) continue;
            if (start > 0 && end > 0 && e.first.m_block_height < start) continue;
            in_range.push_back(e);
        }
        for (const bool reverse : {false, true}) {
            std::vector<CAddressIndexEntry> want{in_range};
            if (reverse) std::reverse(want.begin(), want.end());
            for (const bool group : {false, true}) {
                for (size_t limit{1}; limit <= want.size() + 1; ++limit) {
                    std::vector<CAddressIndexEntry> got;
                    std::optional<CAddressIndexKey> after;
                    bool more{true};
                    for (int pages{0}; more && pages < 20; ++pages) {
                        const std::vector<CAddressIndexEntry> page{read_page(start, end, after, reverse, group, limit, more)};
                        size_t items{0};
                        for (size_t i{0}; i < page.size(); ++i) {
                            if (!group || i == 0 || !same_tx(page[i - 1].first, page[i].first)) ++items;
                        }
                        BOOST_CHECK_MESSAGE(items <= limit && (!more || items == limit),
                                            strprintf("page size: start %d end %d reverse %d group %d limit %d", start, end, reverse, group, limit));
                        got.insert(got.end(), page.begin(), page.end());
                        BOOST_CHECK_MESSAGE(more == (got.size() < want.size()),
                                            strprintf("more is whether items follow: start %d end %d reverse %d group %d limit %d", start, end, reverse, group, limit));
                        if (more && !page.empty()) {
                            const CAddressIndexKey& last{page.back().first};
                            after = group ? CAddressIndexKey{pkh, mine, last.m_block_height, last.m_block_tx_pos, uint256{}, 0, false} : last;
                        }
                    }
                    BOOST_CHECK_MESSAGE(same(got, want),
                                        strprintf("pages differ: start %d end %d reverse %d group %d limit %d", start, end, reverse, group, limit));
                }
            }
        }
    }

    // An after that is no entry: the page starts at the next entry in the direction of the walk
    bool more{false};
    const CAddressIndexKey between{key(mine, 10, 2, "b2", 2, false)};
    std::vector<CAddressIndexEntry> page{read_page(0, 0, between, false, false, 1, more)};
    BOOST_CHECK_MESSAGE(page.size() == 1 && page[0].first.m_tx_index == 255 && more, "an after between entries, forwards");
    page = read_page(0, 0, between, true, false, 1, more);
    BOOST_CHECK_MESSAGE(page.size() == 1 && page[0].first.m_tx_index == 1 && more, "an after between entries, backwards");
    // A transaction named by the whole key of one of its entries: all its entries are passed over all the same
    page = read_page(0, 0, key(mine, 10, 2, "b2", 1, false), true, true, 1, more);
    BOOST_CHECK_MESSAGE(page.size() == 1 && page[0].first.m_block_tx_pos == 1 && !more, "a transaction named by an entry's key, backwards");
    page = read_page(0, 0, key(mine, 10, 2, "b2", 1, false), false, true, 1, more);
    BOOST_CHECK_MESSAGE(page.size() == 1 && page[0].first.m_block_height == 11 && more, "a transaction named by an entry's key, forwards");
    // An after beyond the range in the direction the walk comes from: the walk starts at the bound
    page = read_page(11, 12, key(mine, 10, 2, "b2", 0, false), false, false, 10, more);
    BOOST_CHECK_MESSAGE(page.size() == 3 && page.front().first.m_block_height == 11 && !more, "an after below the range");
    page = read_page(10, 11, key(mine, 12, 4, "d2", 0, false), true, false, 10, more);
    BOOST_CHECK_MESSAGE(page.size() == 7 && page.front().first.m_block_height == 11 && !more, "an after above the range");
    // ... and with the address's last entry as after, backwards from the end of the index's entries of the address
    page = read_page(0, 0, all.back().first, true, true, 1, more);
    BOOST_CHECK_MESSAGE(page.size() == 1 && page[0].first.m_block_tx_pos == 3 && more, "backwards from the last entry");
    // The address in an after is not read: the walk is on the address asked for, whatever the after's address
    for (const bool reverse : {false, true}) {
        for (const bool group : {false, true}) {
            const CAddressIndexKey at{key(mine, 11, 0, "c1", 0, false)};
            const std::vector<CAddressIndexEntry> want{read_page(0, 0, at, reverse, group, 10, more)};
            BOOST_REQUIRE_EQUAL(want.size(), reverse ? 6U : 2U);
            for (const auto& [type, bytes] : {std::make_pair(pkh, address(0x21)), std::make_pair(AddressType::P2SH, mine)}) {
                CAddressIndexKey elsewhere{at};
                elsewhere.m_address_type = type;
                elsewhere.m_address_bytes = bytes;
                BOOST_CHECK_MESSAGE(same(read_page(0, 0, elsewhere, reverse, group, 10, more), want),
                                    strprintf("an after of another address: type %d reverse %d group %d", static_cast<int>(type), reverse, group));
            }
        }
    }
    // The page is cleared first: what the vector held does not count
    {
        std::vector<CAddressIndexEntry> held{all.front()};
        bool more_items{false};
        BOOST_REQUIRE(WITH_LOCK(::cs_main, return db.ReadAddressIndexPage(mine, pkh, 0, 0, std::nullopt, false, true, 1, held, more_items)));
        BOOST_CHECK_MESSAGE(held.size() == 1 && held[0].first.m_block_tx_pos == 1 && more_items, "a page read into a vector that held an entry");
    }

    // The same bytes under both types with nothing between them, the second type's keys the last of the database:
    // each type's walk stops at the other one, both ways, and backwards from the end of the database the walk starts
    // at its last key
    {
        CBlockTreeDB bare{1 << 20, /*fMemory=*/true, /*fWipe=*/true};
        const AddressType sh{AddressType::P2SH};
        const std::vector<CAddressIndexEntry> two_types{{key(mine, 10, 1, "e1", 0, false), 1}, {key(mine, 11, 1, "e2", 0, false), 2},
                                                        {key(mine, 5, 1, "e3", 0, false, sh), 3}, {key(mine, 6, 1, "e4", 0, false, sh), 4}};
        BOOST_REQUIRE(WITH_LOCK(::cs_main, return bare.WriteAddressIndex(two_types)));
        for (const auto& [type, first, last] : {std::make_tuple(pkh, 10, 11), std::make_tuple(sh, 5, 6)}) {
            for (const bool reverse : {false, true}) {
                std::vector<CAddressIndexEntry> got;
                bool more_items{true};
                BOOST_REQUIRE(WITH_LOCK(::cs_main, return bare.ReadAddressIndexPage(mine, type, 0, 0, std::nullopt, reverse, false, 10, got, more_items)));
                const bool right{got.size() == 2 && !more_items &&
                                 got.front().first.m_block_height == (reverse ? last : first) &&
                                 got.back().first.m_block_height == (reverse ? first : last) &&
                                 got.front().first.m_address_type == type && got.back().first.m_address_type == type};
                BOOST_CHECK_MESSAGE(right, strprintf("one type beside the other with the same bytes: type %d reverse %d, %u entries",
                                                     static_cast<int>(type), reverse, got.size()));
            }
        }
    }
}

BOOST_AUTO_TEST_SUITE_END()
