// Copyright (c) 2026 The Firo Core Developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include "helsing/chain.h"

#include <chain.h>
#include "chainparams.h"
#include "coins.h"
#include "consensus/validation.h"
#include "evo/deterministicmns.h"
#include "evo/evodb.h"
#include "evo/providertx.h"
#include "evo/specialtx.h"
#include "firo_params.h"
#include "helsing/protocol.h"
#include "helsing/stake.h"
#include "primitives/block.h"
#include "spark/state.h"
#include "txmempool.h"
#include "util.h"

namespace helsing {
namespace {

const std::string DB_STAKE{"helsing-stake"};
const std::string DB_TAG{"helsing-tag"};
const std::string DB_COVER{"helsing-cover"};
const std::string DB_BLOCK{"helsing-block"};

struct ConnectedBlock {
    std::vector<OutputId> outputs;
    OutputId payout;
    std::vector<uint256> registrations;
    std::vector<StakeRecord> priorRecords;

    ADD_SERIALIZE_METHODS;

    template <typename Stream, typename Operation>
    void SerializationOp(Stream& s, Operation ser_action)
    {
        READWRITE(outputs);
        READWRITE(payout);
        READWRITE(registrations);
        READWRITE(priorRecords);
    }
};

bool Reject(CValidationState& state, const char* reason)
{
    return state.Invalid(false, REJECT_INVALID, reason);
}

bool IsAlreadySpent(const GroupElement& tag)
{
    if (auto* verify = spark::CSparkVerifyDBContext::GetActive()) {
        return verify->GetSparkState().IsUsedLTag(tag);
    }
    return spark::CSparkState::GetState()->IsUsedLTag(tag);
}

bool DecodeRegistration(const CTransaction& tx, StakeTx& stake, NodeContext& context)
{
    return DecodeStake(tx.vExtraPayload, stake) &&
        DecodeNodeContext(stake.m, spark::GetNetworkType(), context) && context.sequence == 0;
}

bool HasContextConflict(const CDeterministicMNList& list, const NodeContext& context, const uint256& self)
{
    const auto belongsToOther = [&](const auto& property) {
        const auto node = list.GetUniquePropertyMN(property);
        return node && node->proTxHash != self;
    };
    return belongsToOther(context.service) || belongsToOther(context.operatorKey) ||
        belongsToOther(context.updateKey.GetID());
}

struct ContextClaims {
    CService service;
    CBLSPublicKey operatorKey;
    CKeyID owner;
    GroupElement stakeTag;
    uint256 updateId;
};

bool GetContextClaims(const CTransaction& tx, ContextClaims& claims)
{
    switch (tx.nType) {
    case TRANSACTION_PROVIDER_REGISTER: {
        CProRegTx registration;
        if (!GetTxPayload(tx, registration)) return false;
        claims.service = registration.addr;
        claims.operatorKey = registration.pubKeyOperator;
        claims.owner = registration.keyIDOwner;
        return true;
    }
    case TRANSACTION_PROVIDER_UPDATE_SERVICE: {
        CProUpServTx update;
        if (!GetTxPayload(tx, update)) return false;
        claims.service = update.addr;
        return true;
    }
    case TRANSACTION_PROVIDER_UPDATE_REGISTRAR: {
        CProUpRegTx update;
        if (!GetTxPayload(tx, update)) return false;
        claims.operatorKey = update.pubKeyOperator;
        return true;
    }
    case STAKE_TX_TYPE: {
        StakeTx stake;
        NodeContext context;
        if (!DecodeRegistration(tx, stake, context)) return false;
        claims.service = context.service;
        claims.operatorKey = context.operatorKey;
        claims.owner = context.updateKey.GetID();
        claims.stakeTag = stake.T;
        return true;
    }
    case UPDATE_TX_TYPE: {
        StakeUpdateTx update;
        NodeContext context;
        if (!DecodeStakeUpdate(tx.vExtraPayload, update) ||
                !DecodeNodeContext(update.m_new, spark::GetNetworkType(), context)) return false;
        claims.service = context.service;
        claims.operatorKey = context.operatorKey;
        claims.owner = context.updateKey.GetID();
        claims.updateId = update.stake_id;
        return true;
    }
    default:
        return false;
    }
}

bool ValidateOperation(const CTransaction& tx, const CBlockIndex& parent, const CCoinsViewCache& view,
                       const SpendTags& spends, bool verifyProofs, BlockChanges& changes, CValidationState& state)
{
    const auto& params = Params().GetConsensus();
    const int height = parent.nHeight + 1;
    if (!IsActive(params, height) || tx.nVersion != 3 || tx.IsCoinBase() || tx.HasNoRegularInputs()) {
        return Reject(state, "bad-helsing-carrier");
    }

    if (tx.nType == STAKE_TX_TYPE) {
        StakeTx stake;
        NodeContext context;
        if (!DecodeRegistration(tx, stake, context)) {
            return Reject(state, "bad-helsing-stake-payload");
        }
        StakeRecord record;
        if (spends.count(stake.T) || IsAlreadySpent(stake.T) || ReadActiveStake(stake.T, record) ||
                std::any_of(changes.registrations.begin(), changes.registrations.end(), [&](const auto& other) {
                    return other.record.T == stake.T;
                })) {
            return Reject(state, "bad-helsing-stake-tag");
        }
        const uint256 id = StakeId(stake);
        if (ReadStake(id, record) || HasContextConflict(deterministicMNManager->GetListForBlock(&parent), context, {})) {
            return Reject(state, "bad-helsing-stake-duplicate");
        }
        std::vector<SparkOutputRecord> cover;
        int group = 0;
        if (!ResolveCover(parent, view, stake.inCoinIDs, cover, group)) {
            return Reject(state, "bad-helsing-stake-cover");
        }
        if (verifyProofs && !VerifyStakeProofs(params.hashGenesisBlock, stake, cover)) {
            return Reject(state, "bad-helsing-stake-proof");
        }
        record = {};
        record.stake_id = id;
        record.T = stake.T;
        record.m = std::move(stake.m);
        record.nHeight = height;
        record.nLastUpdateHeight = height;
        record.registrationTx = tx.GetHash();
        record.coverGroup = group;
        changes.registrations.push_back({std::move(record), std::move(stake.inCoinIDs)});
        return true;
    }

    StakeUpdateTx update;
    StakeRecord record;
    if (!DecodeStakeUpdate(tx.vExtraPayload, update) || !ReadStake(update.stake_id, record) ||
            record.status != StakeStatus::ACTIVE || spends.count(record.T) || IsAlreadySpent(record.T) ||
            std::any_of(changes.revisions.begin(), changes.revisions.end(), [&](const auto& other) {
                return other.first.stake_id == update.stake_id;
            })) {
        return Reject(state, "bad-helsing-update-target");
    }
    NodeContext current, replacement;
    const auto network = spark::GetNetworkType();
    const auto list = deterministicMNManager->GetListForBlock(&parent);
    if (!DecodeNodeContext(record.m, network, current) || !VerifyUpdate(update, current, network, replacement) ||
            HasContextConflict(list, replacement, record.registrationTx)) {
        return Reject(state, "bad-helsing-update-context");
    }
    StakeRecord updated = record;
    updated.m = std::move(update.m_new);
    updated.nLastUpdateHeight = height;
    changes.revisions.emplace_back(std::move(record), std::move(updated));
    return true;
}

void WriteRecord(const StakeRecord& record)
{
    evoDb->Write(std::make_pair(DB_STAKE, record.stake_id), record);
    const auto tagKey = std::make_pair(DB_TAG, record.T);
    if (record.status == StakeStatus::ACTIVE) {
        evoDb->Write(tagKey, record.stake_id);
    } else {
        evoDb->Erase(tagKey);
    }
}

void CollectOutputs(const CBlock& block, ConnectedBlock& data)
{
    for (const auto& tx : block.vtx) {
        for (uint32_t i = 0; i < tx->vout.size(); ++i) {
            const auto& script = tx->vout[i].scriptPubKey;
            const OutputId id(tx->GetHash(), i);
            if (tx->IsCoinBase()) {
                if (IsPayoutScript(script)) {
                    data.outputs.push_back(id);
                    data.payout = id;
                }
            } else if (script.IsSparkMint() || (tx->IsSparkSpendV2() && script.IsSparkSMint())) {
                data.outputs.push_back(id);
            }
        }
    }
    std::sort(data.outputs.begin(), data.outputs.end());
}

void WriteMasternodeContext(CDeterministicMNState& state, const NodeContext& context)
{
    state.addr = context.service;
    state.pubKeyOperator.Set(context.operatorKey);
    state.keyIDOwner = context.updateKey.GetID();
    state.keyIDVoting = context.votingKey;
    state.scriptPayout = CScript() << OP_RETURN << std::vector<unsigned char>(context.payoutAddress.begin(), context.payoutAddress.end());
}

} // namespace

bool IsActive(const Consensus::Params& params, int height)
{
    return params.IsRegtest() && height >= params.DIP0003EnforcementHeight && height >= params.nSparkChaumV2StartBlock &&
        height >= GetArg("-helsingheight", int64_t{INT_MAX});
}

bool IsPayoutScript(const CScript& script)
{
    return script.IsSparkMint() && script.size() >= 2 && script[1] == spark::COIN_TYPE_PAYOUT;
}

bool IsPrivateMasternode(const CDeterministicMN& masternode)
{
    return masternode.collateralOutpoint.n == std::numeric_limits<uint32_t>::max();
}

std::string GetSparkPayee(const CDeterministicMN& masternode)
{
    const auto& script = masternode.pdmnState->scriptPayout;
    auto pc = script.begin();
    opcodetype opcode;
    std::vector<unsigned char> address;
    if (!script.GetOp(pc, opcode) || opcode != OP_RETURN || !script.GetOp(pc, opcode, address) || pc != script.end()) {
        throw std::logic_error("Invalid stored Helsing payout address");
    }
    return {address.begin(), address.end()};
}

bool ReadStake(const uint256& id, StakeRecord& record)
{
    return evoDb->Read(std::make_pair(DB_STAKE, id), record);
}

bool ReadActiveStake(const GroupElement& tag, StakeRecord& record)
{
    uint256 id;
    return evoDb->Read(std::make_pair(DB_TAG, tag), id) && ReadStake(id, record) && record.status == StakeStatus::ACTIVE;
}

bool ReadStakeCover(const uint256& id, std::vector<OutputId>& outputs)
{
    return evoDb->Read(std::make_pair(DB_COVER, id), outputs);
}

bool ReadBlockOutputs(const CBlockIndex& index, std::vector<OutputId>& outputs)
{
    ConnectedBlock data;
    if (!evoDb->Read(std::make_pair(DB_BLOCK, index.GetBlockHash()), data)) {
        return false;
    }
    outputs = std::move(data.outputs);
    return true;
}

bool ReadBlockPayout(const CBlockIndex& index, OutputId& output)
{
    ConnectedBlock data;
    if (!evoDb->Read(std::make_pair(DB_BLOCK, index.GetBlockHash()), data) || data.payout.txid.IsNull()) {
        return false;
    }
    output = data.payout;
    return true;
}

bool ResolveCover(const CBlockIndex& parent, const CCoinsViewCache& view,
                  const std::vector<OutputId>& ids, std::vector<SparkOutputRecord>& outputs, int& group)
{
    struct Origin {
        int group;
        std::vector<OutputId> outputs;
    };
    std::map<int, Origin> origins;
    group = 0;
    outputs.clear();
    outputs.reserve(ids.size());
    for (const auto& id : ids) {
        const Coin& entry = view.AccessCoin(COutPoint(id.txid, id.vout));
        const int originHeight = static_cast<int>(entry.nHeight);
        if (entry.IsSpent() || originHeight > parent.nHeight - ZC_MINT_CONFIRMATIONS + 1) {
            return false;
        }
        auto origin = origins.find(originHeight);
        if (origin == origins.end()) {
            const CBlockIndex* index = parent.GetAncestor(originHeight);
            if (!index || index->privacyData().sparkMintedCoins.size() != 1) {
                return false;
            }
            Origin found{index->privacyData().sparkMintedCoins.begin()->first, {}};
            if (!ReadBlockOutputs(*index, found.outputs)) {
                return false;
            }
            origin = origins.emplace(originHeight, std::move(found)).first;
        }
        const auto& recorded = origin->second;
        if ((group != 0 && group != recorded.group) || !std::binary_search(recorded.outputs.begin(), recorded.outputs.end(), id)) {
            return false;
        }
        group = recorded.group;

        spark::Coin coin;
        try {
            spark::ParseSparkMintCoin(entry.out.scriptPubKey, coin);
        } catch (const std::bad_alloc&) {
            throw;
        } catch (const std::exception&) {
            return false;
        }
        SparkOutputType type = SparkOutputType::MINT;
        if (coin.type == spark::COIN_TYPE_PAYOUT) {
            type = SparkOutputType::PAYOUT;
        } else if (coin.type == spark::COIN_TYPE_SPEND) {
            type = SparkOutputType::SPEND;
        }
        outputs.push_back({id, coin.S, coin.C, coin.K, originHeight, type, true});
    }
    return true;
}

SpendTags GetBlockSpendTags(const CBlock& block)
{
    SpendTags spends;
    if (block.sparkTxInfo) {
        for (const auto& entry : block.sparkTxInfo->spentLTags) {
            spends.insert(entry.first);
        }
    } else {
        // Mining templates have mempool-verified transactions before Spark block info is built.
        for (const auto& tx : block.vtx) {
            if (tx && tx->IsSparkSpend()) {
                for (const auto& tag : spark::GetSparkUsedTags(*tx)) {
                    spends.insert(tag);
                }
            }
        }
    }
    return spends;
}

template <typename IsEligible>
static CDeterministicMNCPtr SelectEligiblePayee(const CDeterministicMNList& parentList, IsEligible isEligible)
{
    const auto first = parentList.GetMNPayee();
    if (!first || isEligible(first)) {
        return first;
    }
    for (const auto& node : parentList.GetProjectedMNPayees(parentList.GetValidMNsCount())) {
        if (isEligible(node)) {
            return node;
        }
    }
    return {};
}

CDeterministicMNCPtr SelectPayee(const CDeterministicMNList& parentList, int height, const SpendTags& spends)
{
    const int maturity = std::max(1, Params().GetConsensus().nEvoZnodeMinimumConfirmations);
    return SelectEligiblePayee(parentList, [&](const auto& node) {
        if (!IsPrivateMasternode(*node)) {
            return true;
        }
        StakeRecord record;
        return ReadStake(node->collateralOutpoint.hash, record) && record.status == StakeStatus::ACTIVE &&
            height - record.nHeight >= maturity && !spends.count(record.T) && !IsAlreadySpent(record.T);
    });
}

CDeterministicMNCPtr SelectHistoricalPayee(const CDeterministicMNList& parentList, const CBlockIndex& block)
{
    const int maturity = std::max(1, Params().GetConsensus().nEvoZnodeMinimumConfirmations);
    return SelectEligiblePayee(parentList, [&](const auto& node) {
        if (!IsPrivateMasternode(*node)) {
            return true;
        }
        // The parent list supplies the historical context. A later spend does not change this payee.
        StakeRecord record;
        return ReadStake(node->collateralOutpoint.hash, record) && block.nHeight - record.nHeight >= maturity &&
            (record.status == StakeStatus::ACTIVE || record.nSpentHeight > block.nHeight) &&
            !block.privacyData().spentLTags.count(record.T);
    });
}

bool UpdateMasternodeList(const CTransaction& tx, CDeterministicMNList& list, int height,
                          CValidationState& state)
{
    NodeContext context;
    if (tx.nType == STAKE_TX_TYPE) {
        StakeTx stake;
        if (!DecodeRegistration(tx, stake, context) || HasContextConflict(list, context, {})) {
            return Reject(state, "bad-helsing-mn-registration");
        }
        auto node = std::make_shared<CDeterministicMN>();
        node->proTxHash = tx.GetHash();
        node->nOperatorReward = 0;
        node->collateralOutpoint = COutPoint(StakeId(stake), std::numeric_limits<uint32_t>::max());
        if (list.HasMNByCollateral(node->collateralOutpoint)) {
            return Reject(state, "bad-helsing-mn-duplicate");
        }
        auto nodeState = std::make_shared<CDeterministicMNState>();
        WriteMasternodeContext(*nodeState, context);
        nodeState->nRegisteredHeight = height;
        node->pdmnState = std::move(nodeState);
        node->internalId = list.GetTotalRegisteredCount();
        list.SetTotalRegisteredCount(node->internalId + 1);
        list.AddMN(node);
        return true;
    }

    StakeUpdateTx update;
    StakeRecord record;
    if (!DecodeStakeUpdate(tx.vExtraPayload, update) || !ReadStake(update.stake_id, record) ||
            !DecodeNodeContext(update.m_new, spark::GetNetworkType(), context) ||
            HasContextConflict(list, context, record.registrationTx)) {
        return Reject(state, "bad-helsing-mn-update");
    }
    const auto node = list.GetMN(record.registrationTx);
    if (!node) {
        return Reject(state, "bad-helsing-mn-missing");
    }
    auto nodeState = std::make_shared<CDeterministicMNState>(*node->pdmnState);
    WriteMasternodeContext(*nodeState, context);
    if (nodeState->nPoSeBanHeight != -1 &&
            (nodeState->addr != node->pdmnState->addr || nodeState->pubKeyOperator.Get() != node->pdmnState->pubKeyOperator.Get())) {
        nodeState->nPoSePenalty = 0;
        nodeState->nPoSeBanHeight = -1;
        nodeState->nPoSeRevivedHeight = height;
    }
    list.UpdateMN(node->proTxHash, nodeState);
    return true;
}

void RemoveSpentMasternodes(CDeterministicMNList& list, const SpendTags& spends)
{
    for (const auto& tag : spends) {
        StakeRecord record;
        if (ReadActiveStake(tag, record) && list.HasMN(record.registrationTx)) {
            list.RemoveMN(record.registrationTx);
        }
    }
}

bool CheckBlock(const CBlock& block, const CBlockIndex& parent, const CCoinsViewCache& view,
                const SpendTags& spends, BlockChanges& changes, CValidationState& state)
{
    for (const auto& tx : block.vtx) {
        if (IsStakeType(tx->nType) && !ValidateOperation(*tx, parent, view, spends, true, changes, state)) {
            return false;
        }
    }
    for (const auto& tag : spends) {
        StakeRecord record;
        if (ReadActiveStake(tag, record)) {
            StakeRecord spent = record;
            spent.status = StakeStatus::SPENT;
            spent.nSpentHeight = parent.nHeight + 1;
            changes.revisions.emplace_back(std::move(record), std::move(spent));
        }
    }
    return true;
}

void ConnectBlock(const CBlock& block, const CBlockIndex& index, const BlockChanges& changes)
{
    ConnectedBlock data;
    CollectOutputs(block, data);
    for (const auto& change : changes.revisions) {
        data.priorRecords.push_back(change.first);
        WriteRecord(change.second);
    }
    for (const auto& registration : changes.registrations) {
        WriteRecord(registration.record);
        data.registrations.push_back(registration.record.stake_id);
        evoDb->Write(std::make_pair(DB_COVER, registration.record.stake_id), registration.cover);
    }
    if (!data.outputs.empty() || !data.registrations.empty() || !data.priorRecords.empty()) {
        evoDb->Write(std::make_pair(DB_BLOCK, index.GetBlockHash()), data);
    }
}

bool DisconnectBlock(const CBlockIndex& index)
{
    const auto blockKey = std::make_pair(DB_BLOCK, index.GetBlockHash());
    ConnectedBlock data;
    if (!evoDb->Read(blockKey, data)) {
        return true;
    }
    for (const uint256& id : data.registrations) {
        StakeRecord record;
        if (!ReadStake(id, record)) {
            return false;
        }
        evoDb->Erase(std::make_pair(DB_TAG, record.T));
        evoDb->Erase(std::make_pair(DB_STAKE, id));
        evoDb->Erase(std::make_pair(DB_COVER, id));
    }
    for (const StakeRecord& record : data.priorRecords) {
        WriteRecord(record);
    }
    evoDb->Erase(blockKey);
    return true;
}

bool CheckMempoolTx(const CTransaction& tx, const CBlockIndex* parent, const CCoinsViewCache& view,
                    CTxMemPool& pool, CValidationState& state)
{
    if (!parent) {
        return Reject(state, "bad-helsing-parent");
    }
    const bool isHelsing = IsStakeType(tx.nType);
    LOCK(pool.cs);
    if (isHelsing) {
        BlockChanges changes;
        if (!ValidateOperation(tx, *parent, view, {}, true, changes, state)) {
            return false;
        }
        const auto& record = changes.registrations.empty() ? changes.revisions.front().second : changes.registrations.front().record;
        if (pool.sparkState.HasLTag(record.T)) {
            return Reject(state, "bad-helsing-pending-spend");
        }
    }

    ContextClaims requested;
    if (!GetContextClaims(tx, requested)) {
        return Reject(state, "bad-helsing-context");
    }
    for (const auto& item : pool.mapTx) {
        const auto& pending = item.GetTx();
        if (!isHelsing && !IsStakeType(pending.nType)) {
            continue;
        }
        ContextClaims other;
        if (GetContextClaims(pending, other) &&
                ((requested.service != CService() && requested.service == other.service) ||
                 (requested.operatorKey.IsValid() && requested.operatorKey == other.operatorKey) ||
                 (!requested.owner.IsNull() && requested.owner == other.owner) ||
                 (!requested.stakeTag.isInfinity() && requested.stakeTag == other.stakeTag) ||
                 (!requested.updateId.IsNull() && requested.updateId == other.updateId))) {
            return Reject(state, "bad-helsing-pending-context");
        }
    }
    return true;
}

void RemoveStaleMempoolTxs(CTxMemPool& pool, const CBlockIndex& parent, const CCoinsViewCache& view)
{
    LOCK(pool.cs);
    std::vector<CTransactionRef> discard;
    for (const auto& item : pool.mapTx) {
        const auto& tx = item.GetTx();
        if (!IsStakeType(tx.nType)) {
            continue;
        }
        BlockChanges changes;
        CValidationState state;
        if (!ValidateOperation(tx, parent, view, {}, false, changes, state) ||
                pool.sparkState.HasLTag(changes.registrations.empty() ? changes.revisions.front().second.T : changes.registrations.front().record.T)) {
            discard.push_back(item.GetSharedTx());
        }
    }
    for (const auto& tx : discard) {
        pool.removeRecursive(*tx, MemPoolRemovalReason::CONFLICT);
    }
}

} // namespace helsing
