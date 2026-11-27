// Copyright (c) 2026 The Firo Core Developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include "helsing/protocol.h"
#include "libspark/mint_transaction.h"
#include "spark/state.h"
#include "streams.h"
#include "test/fixtures.h"

#include <boost/test/unit_test.hpp>

BOOST_FIXTURE_TEST_SUITE(helsing_tests, BasicTestingSetup)

BOOST_AUTO_TEST_CASE(payout_coin_recovery)
{
    const auto* params = spark::Params::get_default();
    const spark::SpendKey spendKey(params, Scalar(uint64_t{7}));
    const spark::FullViewKey viewKey(spendKey);
    const spark::IncomingViewKey incoming(viewKey);
    const spark::Address address(incoming, 42);
    const uint256 chain = uint256S("01");
    const uint256 parent = uint256S("02");
    const uint256 stake = uint256S("03");
    const uint256 id = helsing::PayoutIdentifier(chain, 100, parent, 0, stake);
    const CAmount value = 2 * COIN;

    const auto payout = helsing::MakePayoutCoin(chain, id, address, value);
    BOOST_CHECK(payout == helsing::MakePayoutCoin(chain, id, address, value));
    BOOST_CHECK(payout != helsing::MakePayoutCoin(chain, id, address, value + 1));
    BOOST_CHECK(payout != helsing::MakePayoutCoin(chain,
        helsing::PayoutIdentifier(chain, 100, parent, 1, stake), address, value));
    BOOST_CHECK(payout != helsing::MakePayoutCoin(chain,
        helsing::PayoutIdentifier(chain, 100, uint256S("04"), 0, stake), address, value));
    BOOST_CHECK_THROW(helsing::MakePayoutCoin(chain, id, address, -1), std::invalid_argument);
    BOOST_CHECK_THROW(helsing::MakePayoutCoin(chain, id, address, helsing::VALUE_LIMIT), std::invalid_argument);

    CDataStream serialized(SER_NETWORK, 0);
    serialized << payout;
    CScript script = CScript() << OP_SPARKMINT;
    script.insert(script.end(), serialized.begin(), serialized.end());
    spark::Coin parsed(params);
    spark::ParseSparkMintCoin(script, parsed);
    parsed.setSerialContext({1, 2, 3});
    BOOST_CHECK(parsed == payout);
    const auto data = parsed.identify(incoming);
    const auto recovered = parsed.recover(viewKey, data);
    BOOST_CHECK_EQUAL(data.v, value);
    BOOST_CHECK_EQUAL(data.i, 42U);
    BOOST_CHECK(parsed.S == params->get_F() * recovered.s + viewKey.get_D());
    BOOST_CHECK(params->get_U() == recovered.T * recovered.s + viewKey.get_D());
    BOOST_CHECK(parsed.C == params->get_G() * helsing::ValueScalar(value) +
        params->get_H() * spark::SparkUtils::hash_val(data.k));
    BOOST_CHECK(parsed.K == spark::SparkUtils::hash_div(address.get_d()) * spark::SparkUtils::hash_k(data.k));

    const spark::FullViewKey otherView(spark::SpendKey(params, Scalar(uint64_t{8})));
    BOOST_CHECK_THROW(parsed.identify(spark::IncomingViewKey(otherView)), std::runtime_error);

    const spark::Coin decoy(params, spark::COIN_TYPE_MINT, Scalar(uint64_t{9}), address, 5, "", {1});
    const std::unordered_map<uint64_t, std::vector<spark::Coin>> coverSets{{1, {decoy, parsed}}};
    const std::unordered_map<uint64_t, spark::CoverSetData> coverData{{1, {2, {42}}}};
    const spark::InputCoinData input{1, 1, recovered.s, recovered.T, data.v, data.k};
    const spark::OutputCoinData output{address, data.v - 1, ""};
    const spark::SpendTransaction spend(params, viewKey, spendKey, {input}, coverData, coverSets,
        1, 0, {output}, spark::SpendTransactionVersion::V2, {}, {{1, parent}});
    BOOST_CHECK(spark::SpendTransaction::verify(spend, coverSets));
    BOOST_REQUIRE_EQUAL(spend.getUsedLTags().size(), 1U);
    BOOST_CHECK(spend.getUsedLTags().front() == recovered.T);

    // Both regular output carriers reject the payout type even with a well-formed coin body.
    spark::MintTransaction mint(params);
    BOOST_CHECK_THROW(spark::ParseSparkMintTransaction({script}, mint), std::invalid_argument);
    script[0] = OP_SPARKSMINT;
    BOOST_CHECK_THROW(spark::ParseSparkMintCoin(script, parsed), std::invalid_argument);
}

BOOST_AUTO_TEST_SUITE_END()
