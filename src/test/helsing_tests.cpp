// Copyright (c) 2026 The Firo Core Developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include "helsing/chain.h"
#include "helsing/protocol.h"
#include "helsing/stake.h"
#include "chain.h"
#include "coins.h"
#include "consensus/consensus.h"
#include "evo/evodb.h"
#include "key.h"
#include "libspark/mint_transaction.h"
#include "netbase.h"
#include "policy/policy.h"
#include "spark/state.h"
#include "streams.h"
#include "test/fixtures.h"
#include "test/test_bitcoin.h"
#include "validation.h"

#include <boost/test/unit_test.hpp>

BOOST_FIXTURE_TEST_SUITE(helsing_tests, BasicTestingSetup)

namespace {

helsing::NodeContext MakeContext(const CKey& updateKey, const spark::Address& payout)
{
    CBLSSecretKey operatorKey;
    operatorKey.MakeNewKey();
    helsing::NodeContext context;
    context.service = LookupNumeric("127.0.0.1", 12345);
    context.operatorKey = operatorKey.GetPublicKey();
    context.updateKey = updateKey.GetPubKey();
    context.votingKey = context.updateKey.GetID();
    context.payoutAddress = payout.encode(spark::ADDRESS_NETWORK_REGTEST);
    return context;
}

} // namespace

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

BOOST_AUTO_TEST_CASE(canonical_stake_and_statement_binding)
{
    const auto* params = spark::Params::get_default();
    const spark::SpendKey spendKey(params, Scalar(uint64_t{7}));
    const spark::FullViewKey viewKey(spendKey);
    const spark::IncomingViewKey incoming(viewKey);
    const spark::Address address(incoming, 42);
    CKey updateKey;
    updateKey.MakeNewKey(true);
    auto context = MakeContext(updateKey, address);
    const auto encodedContext = helsing::EncodeNodeContext(context);
    BOOST_CHECK(helsing::DecodeNodeContext(encodedContext, spark::ADDRESS_NETWORK_REGTEST, context));
    BOOST_CHECK(!helsing::DecodeNodeContext(encodedContext, spark::ADDRESS_NETWORK_MAINNET, context));

    constexpr size_t collateralIndex = 1234;
    const uint64_t amount = helsing::STAKE_VALUE;
    spark::Coin collateral(params, spark::COIN_TYPE_MINT, Scalar(uint64_t{8}), address, amount, "", {1});
    const auto identified = collateral.identify(incoming);
    const auto recovered = collateral.recover(viewKey, identified);
    const spark::InputCoinData witness{1, collateralIndex, recovered.s, recovered.T, amount, identified.k};
    const spark::Coin decoy(params, spark::COIN_TYPE_MINT, Scalar(uint64_t{9}), address, 5, "", {1});

    const uint256 txid = uint256S("01");
    std::vector<helsing::SparkOutputRecord> cover;
    for (uint32_t i = 0; i < helsing::COVER_SET_SIZE; ++i) {
        const auto& coin = i == collateralIndex ? collateral : decoy;
        cover.push_back({{txid, 2 * i}, coin.S, coin.C, coin.K, 100, helsing::SparkOutputType::MINT, true});
    }

    const uint256 chain = uint256S("01");
    const auto stake = helsing::ProveStake(chain, encodedContext, cover, witness, viewKey, spendKey);
    const auto bytes = helsing::EncodeStake(stake);
    helsing::StakeTx decoded;
    BOOST_REQUIRE(helsing::DecodeStake(bytes, decoded));
    BOOST_CHECK(helsing::EncodeStake(decoded) == bytes);
    BOOST_CHECK(helsing::StakeId(decoded) == helsing::StakeId(stake));
    BOOST_CHECK(helsing::VerifyStakeProofs(chain, decoded, cover));

    CMutableTransaction carrier;
    carrier.nVersion = 3;
    carrier.nType = helsing::STAKE_TX_TYPE;
    carrier.vExtraPayload = bytes;
    carrier.vin.emplace_back(COutPoint(txid, 0), CScript() << OP_1);
    carrier.vout.emplace_back(1, CScript() << OP_1);
    BOOST_CHECK_LT(bytes.size(), NEW_MAX_TX_EXTRA_PAYLOAD);
    BOOST_CHECK_LT(GetTransactionWeight(CTransaction(carrier)), MAX_NEW_TX_WEIGHT);

    auto changed = stake;
    changed.m.bytes.back() ^= 1;
    BOOST_CHECK(!helsing::VerifyStakeProofs(chain, changed, cover));
    BOOST_CHECK(!helsing::VerifyStakeProofs(uint256S("02"), stake, cover));

    changed = stake;
    ++cover.front().output_id.vout;
    ++changed.inCoinIDs.front().vout;
    BOOST_CHECK(!helsing::VerifyStakeProofs(chain, changed, cover));
    --cover.front().output_id.vout;

    auto brokenPayload = bytes;
    brokenPayload.push_back(0);
    BOOST_CHECK(!helsing::DecodeStake(brokenPayload, decoded));
    brokenPayload = bytes;
    brokenPayload[2] = 254;
    BOOST_CHECK(!helsing::DecodeStake(brokenPayload, decoded));
    changed = stake;
    changed.inCoinIDs[1] = changed.inCoinIDs[0];
    BOOST_CHECK(!helsing::DecodeStake(helsing::EncodeStake(changed), decoded));

    changed = stake;
    changed.pi_par.bytes.back() ^= 1;
    BOOST_CHECK(!helsing::VerifyStakeProofs(chain, changed, cover));
    changed = stake;
    std::fill_n(changed.pi_val.bytes.end() - Scalar::memoryRequired(), Scalar::memoryRequired(), 0xff);
    BOOST_CHECK(!helsing::VerifyStakeProofs(chain, changed, cover));
    changed = stake;
    changed.pi_tag.bytes[33] = 1;
    BOOST_CHECK(!helsing::VerifyStakeProofs(chain, changed, cover));

    cover[collateralIndex].C += params->get_G();
    BOOST_CHECK(!helsing::VerifyStakeProofs(chain, stake, cover));
    BOOST_CHECK_THROW(helsing::ProveStake(chain, encodedContext, cover, witness, viewKey, spendKey), std::invalid_argument);
}

BOOST_AUTO_TEST_CASE(stake_update_current_key_and_sequence)
{
    const auto* params = spark::Params::get_default();
    const spark::IncomingViewKey incoming(spark::FullViewKey(spark::SpendKey(params, Scalar(uint64_t{7}))));
    CKey owner, replacementKey;
    owner.MakeNewKey(true);
    replacementKey.MakeNewKey(true);
    const auto original = MakeContext(owner, spark::Address(incoming, 1));
    auto replacement = MakeContext(replacementKey, spark::Address(incoming, 2));
    replacement.sequence = 1;
    const auto network = spark::ADDRESS_NETWORK_REGTEST;

    helsing::StakeUpdateTx update;
    update.stake_id = uint256S("01");
    update.m_new = helsing::EncodeNodeContext(replacement);
    BOOST_REQUIRE(replacementKey.Sign(helsing::UpdateSignatureHash(update), update.sig_update.bytes));
    helsing::NodeContext parsed;
    BOOST_CHECK(!helsing::VerifyUpdate(update, original, network, parsed));

    BOOST_REQUIRE(owner.Sign(helsing::UpdateSignatureHash(update), update.sig_update.bytes));
    const auto bytes = helsing::EncodeStakeUpdate(update);
    helsing::StakeUpdateTx roundTrip;
    BOOST_REQUIRE(helsing::DecodeStakeUpdate(bytes, roundTrip));
    BOOST_CHECK(helsing::VerifyUpdate(roundTrip, original, network, parsed));
    BOOST_CHECK(parsed.updateKey == replacement.updateKey);
    BOOST_CHECK_EQUAL(parsed.payoutAddress, replacement.payoutAddress);
    BOOST_CHECK(!helsing::VerifyUpdate(roundTrip, replacement, network, parsed));
    roundTrip.stake_id = uint256S("02");
    BOOST_CHECK(!helsing::VerifyUpdate(roundTrip, original, network, parsed));
    roundTrip = update;
    roundTrip.sig_update.bytes.push_back(0);
    BOOST_CHECK(!helsing::VerifyUpdate(roundTrip, original, network, parsed));
}

BOOST_FIXTURE_TEST_CASE(stake_registry_undo_and_cover_index, TestingSetup)
{
    LOCK(cs_main);
    const auto* params = spark::Params::get_default();
    const spark::SpendKey key(params, Scalar(uint64_t{7}));
    const spark::FullViewKey viewKey(key);
    const spark::Address address(spark::IncomingViewKey(viewKey), 1);
    const uint256 chainId = uint256S("01");
    const uint256 paidBlockHash = uint256S("02");
    const uint256 spentBlockHash = uint256S("03");
    const auto payout = helsing::MakePayoutCoin(chainId, uint256S("04"), address, 5 * COIN);
    CDataStream encoded(SER_NETWORK, 0);
    encoded << payout;
    CScript script = CScript() << OP_SPARKMINT;
    script.insert(script.end(), encoded.begin(), encoded.end());

    CMutableTransaction coinbase;
    coinbase.vin.resize(1);
    coinbase.vout.emplace_back(5 * COIN, script);
    CBlock paidBlock;
    paidBlock.vtx.push_back(MakeTransactionRef(coinbase));
    CBlockIndex paidIndex;
    paidIndex.phashBlock = &paidBlockHash;
    paidIndex.nHeight = 1;
    paidIndex.ensurePrivacyData().sparkMintedCoins[1].push_back(payout);

    helsing::StakeRecord registered;
    registered.stake_id = uint256S("05");
    registered.T = params->get_U();
    registered.nHeight = 1;
    registered.nLastUpdateHeight = 1;
    const helsing::OutputId paidId(paidBlock.vtx.front()->GetHash(), 0);
    helsing::BlockChanges first;
    first.registrations.push_back({registered, {paidId}});
    {
        auto batch = evoDb->BeginTransaction();
        helsing::ConnectBlock(paidBlock, paidIndex, first);
        batch->Commit();
    }
    BOOST_REQUIRE(evoDb->CommitRootTransaction());

    helsing::StakeRecord actual;
    BOOST_REQUIRE(helsing::ReadActiveStake(registered.T, actual));
    BOOST_CHECK(actual.stake_id == registered.stake_id);
    helsing::OutputId storedPayout;
    BOOST_REQUIRE(helsing::ReadBlockPayout(paidIndex, storedPayout));
    BOOST_CHECK(storedPayout == paidId);
    CCoinsView dummy;
    CCoinsViewCache coins(&dummy);
    AddCoins(coins, *paidBlock.vtx.front(), 1);
    int group = 0;
    std::vector<helsing::SparkOutputRecord> resolved;
    BOOST_REQUIRE(helsing::ResolveCover(paidIndex, coins, {paidId}, resolved, group));
    BOOST_CHECK_EQUAL(group, 1);
    BOOST_CHECK(resolved.front().S == payout.S);
    BOOST_CHECK(!helsing::ResolveCover(paidIndex, coins, {{paidId.txid, 1}}, resolved, group));

    helsing::BlockChanges spending;
    auto spent = registered;
    spent.status = helsing::StakeStatus::SPENT;
    spent.nSpentHeight = 2;
    spending.revisions.emplace_back(registered, spent);
    CBlockIndex spentIndex;
    spentIndex.phashBlock = &spentBlockHash;
    spentIndex.nHeight = 2;
    {
        auto batch = evoDb->BeginTransaction();
        helsing::ConnectBlock(CBlock{}, spentIndex, spending);
        batch->Commit();
    }
    BOOST_CHECK(!helsing::ReadActiveStake(registered.T, actual));
    BOOST_REQUIRE(helsing::ReadStake(registered.stake_id, actual));
    BOOST_CHECK(actual.status == helsing::StakeStatus::SPENT);

    auto rollback = evoDb->BeginTransaction();
    BOOST_REQUIRE(helsing::DisconnectBlock(spentIndex));
    BOOST_REQUIRE(helsing::ReadActiveStake(registered.T, actual));
    std::vector<helsing::OutputId> cover;
    BOOST_REQUIRE(helsing::ReadStakeCover(registered.stake_id, cover));
    BOOST_CHECK(cover == std::vector<helsing::OutputId>{paidId});
    BOOST_REQUIRE(helsing::DisconnectBlock(paidIndex));
    BOOST_CHECK(!helsing::ReadStake(registered.stake_id, actual));
    BOOST_CHECK(!helsing::ReadBlockPayout(paidIndex, storedPayout));
    rollback->Commit();
}

BOOST_AUTO_TEST_SUITE_END()
