// Copyright (c) 2014-2019 The Dash Core developers
// Distributed under the MIT/X11 software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include "activemasternode.h"
#include "consensus/validation.h"
#include "base58.h"
#include "script/standard.h"
#include "init.h"
#include "masternode-payments.h"
#include "helsing/chain.h"
#include "helsing/protocol.h"
#include "spark/state.h"
#include "util.h"
#include "validation.h"

#include "evo/deterministicmns.h"

#include <string>

CMasternodePayments mnpayments;

/**
* IsBlockValueValid
*
*   Determine if coinbase outgoing created money is the correct value
*
*   Why is this needed?
*   - In Dash some blocks are superblocks, which output much higher amounts of coins
*   - Otherblocks are 10% lower in outgoing value, so in total, no extra coins are created
*   - When non-superblocks are detected, the normal schedule should be maintained
*/

bool IsBlockValueValid(const CBlock& block, int nBlockHeight, CAmount blockReward, std::string& strErrorRet)
{
    FIRO_UNUSED const Consensus::Params& consensusParams = Params().GetConsensus();
    bool isBlockRewardValueMet = (block.vtx[0]->GetValueOut() <= blockReward);
   
    return isBlockRewardValueMet;
}

bool IsBlockPayeeValid(const CTransaction& txNew, int nBlockHeight, int nTime, CAmount blockReward)
{
    if(fLiteMode) {
        //there is no budget data to use to check anything, let's just accept the longest chain
        if(fDebug) LogPrintf("%s -- WARNING: Not enough data, skipping block payee checks\n", __func__);
        return true;
    }

    // we are still using budgets, but we have no data about them anymore,
    // we can only check masternode payments

    FIRO_UNUSED const Consensus::Params& consensusParams = Params().GetConsensus();

    // Check for correct masternode payment
    if(mnpayments.IsTransactionValid(txNew, nBlockHeight, nTime, blockReward)) {
        LogPrint("mnpayments", "%s -- Valid znode payment at height %d: %s", __func__, nBlockHeight, txNew.ToString());
        return true;
    }

    LogPrintf("%s -- ERROR: Invalid znode payment detected at height %d: %s", __func__, nBlockHeight, txNew.ToString());
    return false;
}

static void PaymentsForPayee(const CDeterministicMNCPtr& payee, const CBlockIndex& parent, int nTime,
                            CAmount blockReward, std::vector<CTxOut>& outputs)
{
    outputs.clear();
    const int height = parent.nHeight + 1;
    CAmount reward = GetMasternodePayment(height, nTime, blockReward);
    if (!payee || reward <= 0) {
        return;
    }

    if (helsing::IsPrivateMasternode(*payee)) {
        const auto& chain = Params().GetConsensus().hashGenesisBlock;
        const uint256 id = helsing::PayoutIdentifier(chain, height, parent.GetBlockHash(), 0, payee->collateralOutpoint.hash);
        spark::Address address(spark::Params::get_default());
        address.decode(helsing::GetSparkPayee(*payee));
        const auto coin = helsing::MakePayoutCoin(chain, id, address, reward);
        CDataStream encoded(SER_NETWORK, 0);
        encoded << coin;
        CScript script = CScript() << OP_SPARKMINT;
        script.insert(script.end(), encoded.begin(), encoded.end());
        outputs.emplace_back(reward, std::move(script));
        return;
    }

    CAmount operatorReward = 0;
    if (payee->nOperatorReward != 0 && !payee->pdmnState->scriptOperatorPayout.empty()) {
        operatorReward = (reward * payee->nOperatorReward) / 10000;
        reward -= operatorReward;
    }
    if (reward > 0) {
        outputs.emplace_back(reward, payee->pdmnState->scriptPayout);
    }
    if (operatorReward > 0) {
        outputs.emplace_back(operatorReward, payee->pdmnState->scriptOperatorPayout);
    }
}

bool CheckHelsingBlockPayments(const CBlock& block, const CBlockIndex& parent, CAmount blockReward)
{
    const auto list = deterministicMNManager->GetListForBlock(&parent);
    const auto payee = helsing::SelectPayee(list, parent.nHeight + 1, helsing::GetBlockSpendTags(block));
    std::vector<CTxOut> expected;
    PaymentsForPayee(payee, parent, block.nTime, blockReward, expected);

    const auto& actual = block.vtx[0]->vout;
    const auto isPayout = [](const CTxOut& out) { return helsing::IsPayoutScript(out.scriptPubKey); };
    if (std::count_if(actual.begin(), actual.end(), isPayout) != std::count_if(expected.begin(), expected.end(), isPayout)) {
        return false;
    }
    for (const auto& output : expected) {
        if (std::find(actual.begin(), actual.end(), output) == actual.end()) {
            return false;
        }
        if (isPayout(output)) {
            spark::Coin coin;
            spark::ParseSparkMintCoin(output.scriptPubKey, coin);
            block.sparkTxInfo->mints.push_back(std::move(coin));
        }
    }
    return true;
}

void FillBlockPayments(CMutableTransaction& txNew, int nBlockHeight, int nTime, CAmount blockReward, std::vector<CTxOut>& voutMasternodePaymentsRet, std::vector<CTxOut>& /*voutSuperblockPaymentsRet*/, const CBlock* candidate)
{
    if (candidate && helsing::IsActive(Params().GetConsensus(), nBlockHeight)) {
        const auto& parent = *chainActive[nBlockHeight - 1];
        const auto list = deterministicMNManager->GetListForBlock(&parent);
        auto payee = helsing::SelectPayee(list, nBlockHeight, helsing::GetBlockSpendTags(*candidate));
        PaymentsForPayee(payee, parent, nTime, blockReward, voutMasternodePaymentsRet);
    } else if (!mnpayments.GetMasternodeTxOuts(nBlockHeight, nTime, blockReward, voutMasternodePaymentsRet)) {
        LogPrint("mnpayments", "%s -- no znode to pay (MN list probably empty)\n", __func__);
    }

    txNew.vout.insert(txNew.vout.end(), voutMasternodePaymentsRet.begin(), voutMasternodePaymentsRet.end());

    std::string voutMasternodeStr;
    for (const auto& txout : voutMasternodePaymentsRet) {
        // subtract MN payment from miner reward
        txNew.vout[0].nValue -= txout.nValue;
        if (!voutMasternodeStr.empty())
            voutMasternodeStr += ",";
        voutMasternodeStr += txout.ToString();
    }

    LogPrint("mnpayments", "%s -- nBlockHeight %d blockReward %lld voutMasternodePaymentsRet \"%s\" txNew %s", __func__,
                            nBlockHeight, blockReward, voutMasternodeStr, txNew.ToString());
}

std::string GetRequiredPaymentsString(int nBlockHeight, const CDeterministicMNCPtr &payee)
{
    std::string strPayee = "Unknown";
    if (payee) {
        if (helsing::IsPrivateMasternode(*payee)) {
            return helsing::GetSparkPayee(*payee);
        }
        CTxDestination dest;
        if (!ExtractDestination(payee->pdmnState->scriptPayout, dest))
            assert(false);
        strPayee = CBitcoinAddress(dest).ToString();
    }
    /*
    if (CSuperblockManager::IsSuperblockTriggered(nBlockHeight)) {
        strPayee += ", " + CSuperblockManager::GetRequiredPaymentsString(nBlockHeight);
    }
    */
    return strPayee;
}

std::map<int, std::string> GetRequiredPaymentsStrings(int nStartHeight, int nEndHeight)
{
    std::map<int, std::string> mapPayments;

    if (nStartHeight < 1) {
        nStartHeight = 1;
    }

    LOCK(cs_main);
    int nChainTipHeight = chainActive.Height();

    bool doProjection = false;
    for(int h = nStartHeight; h < nEndHeight; h++) {
        if (h <= nChainTipHeight) {
            const auto list = deterministicMNManager->GetListForBlock(chainActive[h - 1]);
            const auto payee = helsing::IsActive(Params().GetConsensus(), h)
                ? helsing::SelectHistoricalPayee(list, *chainActive[h])
                : list.GetMNPayee();
            mapPayments.emplace(h, GetRequiredPaymentsString(h, payee));
        } else {
            doProjection = true;
            break;
        }
    }
    if (doProjection) {
        auto projection = deterministicMNManager->GetListAtChainTip().GetProjectedMNPayees(nEndHeight - nChainTipHeight);
        for (size_t i = 0; i < projection.size(); i++) {
            auto payee = projection[i];
            int h = nChainTipHeight + 1 + i;
            mapPayments.emplace(h, GetRequiredPaymentsString(h, payee));
        }
    }

    return mapPayments;
}

/**
*   GetMasternodeTxOuts
*
*   Get masternode payment tx outputs
*/

bool CMasternodePayments::GetMasternodeTxOuts(int nBlockHeight, int nTime, CAmount blockReward, std::vector<CTxOut>& voutMasternodePaymentsRet) const
{
    // make sure it's not filled yet
    voutMasternodePaymentsRet.clear();

    if(!GetBlockTxOuts(nBlockHeight, nTime, blockReward, voutMasternodePaymentsRet)) {
        LogPrintf("CMasternodePayments::%s -- no payee (deterministic znode list empty)\n", __func__);
        return false;
    }

    for (const auto& txout : voutMasternodePaymentsRet) {
        CTxDestination address1;
        ExtractDestination(txout.scriptPubKey, address1);
        CBitcoinAddress address2(address1);

        LogPrintf("CMasternodePayments::%s -- Znode payment %lld to %s\n", __func__, txout.nValue, address2.ToString());
    }

    return true;
}

bool CMasternodePayments::GetBlockTxOuts(int nBlockHeight, int nTime, CAmount blockReward, std::vector<CTxOut>& voutMasternodePaymentsRet) const
{
    voutMasternodePaymentsRet.clear();
    if (nBlockHeight == 0) {
        return false;
    }

    const CBlockIndex* pindex;
    {
        LOCK(cs_main);
        pindex = chainActive[nBlockHeight - 1];
    }
    uint256 proTxHash;
    auto dmnPayee = deterministicMNManager->GetListForBlock(pindex).GetMNPayee();
    if (!dmnPayee) {
        return false;
    }

    PaymentsForPayee(dmnPayee, *pindex, nTime, blockReward, voutMasternodePaymentsRet);
    return true;
}

// Is this masternode scheduled to get paid soon?
// -- Only look ahead up to 8 blocks to allow for propagation of the latest 2 blocks of votes
bool CMasternodePayments::IsScheduled(const CDeterministicMNCPtr& dmnIn, int nNotBlockHeight) const
{
    auto projectedPayees = deterministicMNManager->GetListAtChainTip().GetProjectedMNPayees(8);
    for (const auto &dmn : projectedPayees) {
        if (dmn->proTxHash == dmnIn->proTxHash) {
            return true;
        }
    }
    return false;
}

bool CMasternodePayments::IsTransactionValid(const CTransaction& txNew, int nBlockHeight, int nTime, CAmount blockReward) const
{
    if (!deterministicMNManager->IsDIP3Enforced(nBlockHeight)) {
        // can't verify historical blocks here
        return true;
    }

    std::vector<CTxOut> voutMasternodePayments;
    if (!GetBlockTxOuts(nBlockHeight, nTime, blockReward, voutMasternodePayments)) {
        LogPrintf("CMasternodePayments::%s -- ERROR failed to get payees for block at height %s\n", __func__, nBlockHeight);
        return true;
    }

    for (const auto& txout : voutMasternodePayments) {
        bool found = false;
        for (const auto& txout2 : txNew.vout) {
            if (txout == txout2) {
                found = true;
                break;
            }
        }
        if (!found) {
            CTxDestination dest;
            if (!ExtractDestination(txout.scriptPubKey, dest))
                assert(false);
            LogPrintf("CMasternodePayments::%s -- ERROR failed to find expected payee %s in block at height %s\n", __func__, CBitcoinAddress(dest).ToString(), nBlockHeight);
            return false;
        }
    }
    return true;
}
