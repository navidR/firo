// Copyright (c) 2026 The Firo Core Developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include "helsing/protocol.h"

namespace helsing {

Scalar HashToScalar(const CHashWriter& writer)
{
    for (uint32_t counter = 0;; ++counter) {
        CHashWriter candidateWriter = writer;
        const uint256 digest = (candidateWriter << counter).GetHash();
        Scalar candidate;
        try {
            candidate.deserialize(digest.begin());
        } catch (const std::runtime_error&) {
            continue;
        }
        if (!candidate.isZero()) {
            return candidate;
        }
    }
}

Scalar ValueScalar(CAmount value)
{
    // All nonnegative CAmount values fit in 63 bits, below the secp256k1 order.
    if (value < 0 || value >= VALUE_LIMIT) {
        throw std::invalid_argument("Helsing amount out of range");
    }
    return Scalar(static_cast<uint64_t>(value));
}

uint256 PayoutIdentifier(const uint256& chainId, uint32_t height, const uint256& parent,
                         uint32_t index, const uint256& stakeId)
{
    const std::vector<unsigned char> stakeBytes(stakeId.begin(), stakeId.end());
    return HashWriter("Helsing/payout-id/v1", chainId, height, parent, index, stakeBytes).GetHash();
}

spark::Coin MakePayoutCoin(const uint256& chainId, const uint256& payoutId,
                          const spark::Address& address, CAmount value)
{
    if (value < 0 || value >= VALUE_LIMIT) {
        throw std::invalid_argument("Helsing payout amount out of range");
    }
    if (address.get_d().size() != AES_BLOCKSIZE ||
            !address.get_Q1().isMember() || address.get_Q1().isInfinity() ||
            !address.get_Q2().isMember() || address.get_Q2().isInfinity()) {
        throw std::invalid_argument("Invalid Helsing payout address");
    }
    const std::vector<unsigned char> payoutBytes(payoutId.begin(), payoutId.end());
    const Scalar nonce = HashToScalar(HashWriter("Helsing/payout-k/v1", chainId, payoutBytes,
                                                address.get_d(), address.get_Q1(), address.get_Q2()));
    return spark::Coin(spark::Params::get_default(), spark::COIN_TYPE_PAYOUT, nonce, address,
                       static_cast<uint64_t>(value), "", {});
}

} // namespace helsing
