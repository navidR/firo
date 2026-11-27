// Copyright (c) 2026 The Firo Core Developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef FIRO_HELSING_STAKE_H
#define FIRO_HELSING_STAKE_H

#include "bls/bls.h"
#include "helsing/types.h"
#include "netaddress.h"
#include "pubkey.h"

namespace spark {
struct InputCoinData;
}

namespace helsing {

struct NodeContext {
    CService service;
    CBLSPublicKey operatorKey;
    CPubKey updateKey;
    CKeyID votingKey;
    std::string payoutAddress;
    uint32_t sequence{0};

    ADD_SERIALIZE_METHODS;

    template <typename Stream, typename Operation>
    void SerializationOp(Stream& s, Operation ser_action)
    {
        READWRITE(service);
        READWRITE(operatorKey);
        READWRITE(updateKey);
        READWRITE(votingKey);
        READWRITE(LIMITED_STRING(payoutAddress, 160));
        READWRITE(sequence);
    }
};

StakeContext EncodeNodeContext(const NodeContext& context);
bool DecodeNodeContext(const StakeContext& encoded, unsigned char network, NodeContext& context);

std::vector<unsigned char> EncodeStake(const StakeTx& stake);
bool DecodeStake(const std::vector<unsigned char>& payload, StakeTx& stake);
uint256 StakeId(const StakeTx& stake);

std::vector<unsigned char> EncodeStakeUpdate(const StakeUpdateTx& update);
bool DecodeStakeUpdate(const std::vector<unsigned char>& payload, StakeUpdateTx& update);
uint256 UpdateSignatureHash(const StakeUpdateTx& update);
bool VerifyUpdate(const StakeUpdateTx& update, const NodeContext& current,
                  unsigned char network, NodeContext& replacement);

/** Cover entries are ordered by outpoint, and the witness index refers to this order. */
StakeTx ProveStake(const uint256& chainId, const StakeContext& context,
                  const std::vector<SparkOutputRecord>& cover, const spark::InputCoinData& witness,
                  const spark::FullViewKey& viewKey, const spark::SpendKey& spendKey);

/** Verify proofs against commitments already resolved from the parent ledger. */
bool VerifyStakeProofs(const uint256& chainId, const StakeTx& stake,
                      const std::vector<SparkOutputRecord>& cover);

} // namespace helsing

#endif // FIRO_HELSING_STAKE_H
