// Copyright (c) 2026 The Firo Core Developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef FIRO_HELSING_PROTOCOL_H
#define FIRO_HELSING_PROTOCOL_H

#include "amount.h"
#include "hash.h"
#include "libspark/coin.h"

namespace helsing {

inline constexpr uint16_t HELSING_VERSION = 1;
inline constexpr uint32_t COVER_SET_RADIX = 8;
inline constexpr uint32_t COVER_SET_DIGITS = 4;
inline constexpr size_t COVER_SET_SIZE = 4096;
inline constexpr CAmount STAKE_VALUE = 1000 * COIN;
inline constexpr CAmount VALUE_LIMIT = MAX_MONEY + 1;

template <typename... Fields>
CHashWriter HashWriter(const char* domain, const Fields&... fields)
{
    CHashWriter writer(SER_GETHASH, 0);
    writer << std::string(domain);
    (writer << ... << fields);
    return writer;
}

// Rejection sample a nonzero secp256k1 scalar from the digest and a LE32 counter.
Scalar HashToScalar(const CHashWriter& writer);
Scalar ValueScalar(CAmount value);

uint256 PayoutIdentifier(const uint256& chainId, uint32_t height, const uint256& parent,
                         uint32_t index, const uint256& stakeId);
spark::Coin MakePayoutCoin(const uint256& chainId, const uint256& payoutId,
                          const spark::Address& address, CAmount value);

} // namespace helsing

#endif // FIRO_HELSING_PROTOCOL_H
