// Copyright (c) 2026 The Firo Core Developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef FIRO_HELSING_CHAIN_H
#define FIRO_HELSING_CHAIN_H

#include "helsing/types.h"

class CBlock;
class CBlockIndex;
class CCoinsViewCache;
class CDeterministicMN;
class CDeterministicMNList;
class CScript;
class CTransaction;
class CTxMemPool;
class CValidationState;
namespace Consensus { struct Params; }

#include <memory>
#include <unordered_set>

namespace helsing {

inline constexpr int STAKE_TX_TYPE = 12;
inline constexpr int UPDATE_TX_TYPE = 13;

inline bool IsStakeType(int type)
{
    return type == STAKE_TX_TYPE || type == UPDATE_TX_TYPE;
}

bool IsActive(const Consensus::Params& params, int height);
bool IsPayoutScript(const CScript& script);
bool IsPrivateMasternode(const CDeterministicMN& masternode);

using SpendTags = std::unordered_set<GroupElement, spark::CLTagHash>;
SpendTags GetBlockSpendTags(const CBlock& block);
std::shared_ptr<const CDeterministicMN> SelectPayee(const CDeterministicMNList& parentList,
                                                   int height, const SpendTags& spends);
std::shared_ptr<const CDeterministicMN> SelectHistoricalPayee(const CDeterministicMNList& parentList,
                                                             const CBlockIndex& block);
bool UpdateMasternodeList(const CTransaction& tx, CDeterministicMNList& list, int height,
                          CValidationState& state);
void RemoveSpentMasternodes(CDeterministicMNList& list, const SpendTags& spends);
std::string GetSparkPayee(const CDeterministicMN& masternode);

bool ReadStake(const uint256& id, StakeRecord& record);
bool ReadActiveStake(const GroupElement& tag, StakeRecord& record);
bool ReadStakeCover(const uint256& id, std::vector<OutputId>& outputs);
bool ReadBlockOutputs(const CBlockIndex& index, std::vector<OutputId>& outputs);
bool ReadBlockPayout(const CBlockIndex& index, OutputId& output);

/** Resolve mature outpoints proved to be Spark outputs by their originating block. */
bool ResolveCover(const CBlockIndex& parent, const CCoinsViewCache& view,
                  const std::vector<OutputId>& ids, std::vector<SparkOutputRecord>& outputs, int& group);

struct BlockChanges {
    struct Registration {
        StakeRecord record;
        std::vector<OutputId> cover;
    };

    std::vector<Registration> registrations;
    std::vector<std::pair<StakeRecord, StakeRecord>> revisions;
};

bool CheckBlock(const CBlock& block, const CBlockIndex& parent, const CCoinsViewCache& view,
                const SpendTags& spends, BlockChanges& changes, CValidationState& state);
void ConnectBlock(const CBlock& block, const CBlockIndex& index, const BlockChanges& changes);
bool DisconnectBlock(const CBlockIndex& index);

bool CheckMempoolTx(const CTransaction& tx, const CBlockIndex* parent, const CCoinsViewCache& view,
                    CTxMemPool& pool, CValidationState& state);
void RemoveStaleMempoolTxs(CTxMemPool& pool, const CBlockIndex& parent, const CCoinsViewCache& view);

} // namespace helsing

#endif // FIRO_HELSING_CHAIN_H
