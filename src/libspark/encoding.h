// Copyright (c) 2026 The Firo Core Developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef FIRO_LIBSPARK_ENCODING_H
#define FIRO_LIBSPARK_ENCODING_H

#include "pubkey.h"

#include <secp256k1/include/GroupElement.h>

#include <algorithm>
#include <array>
#include <stdexcept>

namespace spark {

bool IsCanonicalAddress(const std::string& encoded, unsigned char network);

/** Decode a canonical Spark point from 34 bytes and exclude the identity. */
inline secp_primitives::GroupElement DecodeNonzeroPoint(const unsigned char* bytes)
{
    if (bytes[32] > 1 || bytes[33] != 0) {
        throw std::invalid_argument("Invalid Spark point flags");
    }
    std::array<unsigned char, CPubKey::COMPRESSED_PUBLIC_KEY_SIZE> compressed;
    compressed[0] = 2 + bytes[32];
    std::copy_n(bytes, 32, compressed.begin() + 1);
    if (!CPubKey(compressed.begin(), compressed.end()).IsFullyValid()) {
        throw std::invalid_argument("Invalid Spark point coordinate");
    }

    secp_primitives::GroupElement point;
    point.deserialize(bytes);
    return point;
}

} // namespace spark

#endif // FIRO_LIBSPARK_ENCODING_H
