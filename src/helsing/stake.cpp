// Copyright (c) 2026 The Firo Core Developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include "helsing/stake.h"

#include "helsing/protocol.h"
#include "helsing/validation.h"
#include "libspark/encoding.h"
#include "libspark/spend_transaction.h"
#include "script/interpreter.h"
#include "streams.h"

namespace helsing {
namespace {

constexpr size_t MAX_CONTEXT_SIZE = 512;
constexpr size_t MAX_SIGNATURE_SIZE = 72;
constexpr size_t PAR_SCALARS = COVER_SET_DIGITS * (COVER_SET_RADIX - 1);
constexpr size_t PAR_PROOF_SIZE = (2 + 2 * COVER_SET_DIGITS) * GroupElement::memoryRequired() +
    (PAR_SCALARS + 3) * Scalar::memoryRequired() + 3;
constexpr size_t VALUE_PROOF_SIZE = GroupElement::memoryRequired() + Scalar::memoryRequired();
constexpr size_t TAG_PROOF_SIZE = 2 * GroupElement::memoryRequired() + 3 * Scalar::memoryRequired() + 2;
constexpr char PAR_DOMAIN[] = "Helsing/par-proof/v1";
constexpr char TAG_DOMAIN[] = "Helsing/tag-proof/v1";

struct StakeParameters {
    const spark::Params& coins = *spark::Params::get_default();
    std::vector<GroupElement> Gi;
    std::vector<GroupElement> Hi;
    uint256 hash;

    StakeParameters()
    {
        for (uint32_t i = 0; i < COVER_SET_RADIX * COVER_SET_DIGITS; ++i) {
            Gi.push_back(spark::SparkUtils::hash_generator("Helsing/grootle-G/v1 " + std::to_string(i)));
            Hi.push_back(spark::SparkUtils::hash_generator("Helsing/grootle-H/v1 " + std::to_string(i)));
        }
        hash = HashWriter("Helsing/parameters/v1", coins.get_F(), coins.get_G(), coins.get_H(), coins.get_U(),
                          COVER_SET_RADIX, COVER_SET_DIGITS, Gi, Hi).GetHash();
    }
};

const StakeParameters& Parameters()
{
    static const StakeParameters parameters;
    return parameters;
}

GroupElement ReadPoint(CDataStream& stream)
{
    std::array<unsigned char, GroupElement::serialize_size> raw;
    stream.read(reinterpret_cast<char*>(raw.data()), raw.size());
    return spark::DecodeNonzeroPoint(raw.data());
}

std::vector<GroupElement> ReadPoints(CDataStream& stream, size_t count)
{
    if (ReadCompactSize(stream) != count) {
        throw std::invalid_argument("Wrong Helsing proof point count");
    }
    std::vector<GroupElement> points;
    points.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        points.push_back(ReadPoint(stream));
    }
    return points;
}

std::vector<Scalar> ReadScalars(CDataStream& stream, size_t count)
{
    if (ReadCompactSize(stream) != count) {
        throw std::invalid_argument("Wrong Helsing proof scalar count");
    }
    std::vector<Scalar> scalars(count);
    for (auto& scalar : scalars) {
        stream >> scalar;
    }
    return scalars;
}

std::vector<unsigned char> ReadBytes(CDataStream& stream, size_t limit)
{
    const size_t size = ReadCompactSize(stream);
    if (size == 0 || size > limit || size > stream.size()) {
        throw std::invalid_argument("Wrong Helsing byte string length");
    }
    std::vector<unsigned char> bytes(size);
    stream.read(reinterpret_cast<char*>(bytes.data()), bytes.size());
    return bytes;
}

bool ReadVersion(CDataStream& stream)
{
    uint16_t version;
    stream >> version;
    return version == HELSING_VERSION;
}

template <typename... Fields>
std::vector<unsigned char> Encode(const Fields&... fields)
{
    CDataStream stream(SER_NETWORK, 0);
    (stream << ... << fields);
    return {stream.begin(), stream.end()};
}

uint256 StakeStatement(const uint256& chainId, const StakeTx& stake)
{
    const uint256 root = HashWriter("Helsing/incoins/v1", stake.inCoinIDs).GetHash();
    const uint256 context = HashWriter("Helsing/context/v1", stake.m.bytes).GetHash();
    return HashWriter("Helsing/stake-statement/v1", chainId, HELSING_VERSION, Parameters().hash, STAKE_VALUE,
                      root, stake.S_prime, stake.C_prime, stake.T, context).GetHash();
}

bool CoverPoints(const std::vector<SparkOutputRecord>& cover, const std::vector<OutputId>& ids,
                 std::vector<GroupElement>& serials, std::vector<GroupElement>& values)
{
    if (cover.size() != COVER_SET_SIZE || ids.size() != COVER_SET_SIZE || !IsStrictlySortedAndDistinct(ids)) {
        return false;
    }

    serials.reserve(cover.size());
    values.reserve(cover.size());
    for (size_t i = 0; i < cover.size(); ++i) {
        const auto& entry = cover[i];
        if (entry.output_id != ids[i] || !entry.helsing_eligible ||
                !entry.S.isMember() || entry.S.isInfinity() || !entry.C.isMember() || entry.C.isInfinity()) {
            return false;
        }
        serials.push_back(entry.S);
        values.push_back(entry.C);
    }
    return true;
}

Scalar ValueChallenge(const uint256& statement, const GroupElement& commitment)
{
    return HashToScalar(HashWriter("Helsing/value-proof/v1", statement, commitment));
}

Scalar TagStatement(const uint256& statement)
{
    return HashToScalar(HashWriter("Helsing/tag-statement/v1", statement));
}

} // namespace

StakeContext EncodeNodeContext(const NodeContext& context)
{
    return {Encode(context)};
}

bool DecodeNodeContext(const StakeContext& encoded, unsigned char network, NodeContext& context)
{
    if (encoded.bytes.empty() || encoded.bytes.size() > MAX_CONTEXT_SIZE) {
        return false;
    }
    try {
        CDataStream stream(encoded.bytes, SER_NETWORK, 0);
        stream >> context;
        if (!stream.empty() || Encode(context) != encoded.bytes ||
                !context.service.IsValid() || !context.service.IsIPv4() || context.service.GetPort() == 0 ||
                (network != spark::ADDRESS_NETWORK_REGTEST && !context.service.IsRoutable()) ||
                !context.operatorKey.IsValid() || !context.updateKey.IsCompressed() ||
                !context.updateKey.IsFullyValid() || context.votingKey.IsNull()) {
            return false;
        }
        return spark::IsCanonicalAddress(context.payoutAddress, network);
    } catch (const std::bad_alloc&) {
        throw;
    } catch (const std::exception&) {
        return false;
    }
}

std::vector<unsigned char> EncodeStake(const StakeTx& stake)
{
    return Encode(HELSING_VERSION, stake);
}

bool DecodeStake(const std::vector<unsigned char>& payload, StakeTx& stake)
{
    try {
        CDataStream stream(payload, SER_NETWORK, 0);
        if (!ReadVersion(stream) || ReadCompactSize(stream) != COVER_SET_SIZE) {
            return false;
        }
        stake.inCoinIDs.resize(COVER_SET_SIZE);
        for (auto& id : stake.inCoinIDs) {
            stream >> id;
        }
        if (!IsStrictlySortedAndDistinct(stake.inCoinIDs)) {
            return false;
        }
        stake.S_prime = ReadPoint(stream);
        stake.C_prime = ReadPoint(stream);
        stake.T = ReadPoint(stream);
        stake.m.bytes = ReadBytes(stream, MAX_CONTEXT_SIZE);
        stake.pi_par.bytes = ReadBytes(stream, PAR_PROOF_SIZE);
        stake.pi_val.bytes = ReadBytes(stream, VALUE_PROOF_SIZE);
        stake.pi_tag.bytes = ReadBytes(stream, TAG_PROOF_SIZE);
        return stream.empty() && stake.pi_par.bytes.size() == PAR_PROOF_SIZE &&
            stake.pi_val.bytes.size() == VALUE_PROOF_SIZE && stake.pi_tag.bytes.size() == TAG_PROOF_SIZE;
    } catch (const std::bad_alloc&) {
        throw;
    } catch (const std::exception&) {
        return false;
    }
}

uint256 StakeId(const StakeTx& stake)
{
    return HashWriter("Helsing/stake-id/v1", HELSING_VERSION, stake).GetHash();
}

std::vector<unsigned char> EncodeStakeUpdate(const StakeUpdateTx& update)
{
    return Encode(HELSING_VERSION, update);
}

bool DecodeStakeUpdate(const std::vector<unsigned char>& payload, StakeUpdateTx& update)
{
    try {
        CDataStream stream(payload, SER_NETWORK, 0);
        if (!ReadVersion(stream)) {
            return false;
        }
        stream >> update.stake_id;
        update.m_new.bytes = ReadBytes(stream, MAX_CONTEXT_SIZE);
        update.sig_update.bytes = ReadBytes(stream, MAX_SIGNATURE_SIZE);
        return stream.empty() && !update.stake_id.IsNull();
    } catch (const std::bad_alloc&) {
        throw;
    } catch (const std::exception&) {
        return false;
    }
}

uint256 UpdateSignatureHash(const StakeUpdateTx& update)
{
    const auto& bytes = update.m_new.bytes;
    const uint256 contextHash = Hash(bytes.begin(), bytes.end());
    return HashWriter("Helsing/update/v1", update.stake_id, contextHash).GetHash();
}

bool VerifyUpdate(const StakeUpdateTx& update, const NodeContext& current,
                  unsigned char network, NodeContext& replacement)
{
    if (!DecodeNodeContext(update.m_new, network, replacement) ||
            replacement.sequence <= current.sequence || replacement.sequence - current.sequence != 1 ||
            update.sig_update.bytes.empty() || update.sig_update.bytes.size() > MAX_SIGNATURE_SIZE) {
        return false;
    }

    // CheckSignatureEncoding expects the trailing script hash type byte.
    auto scriptSignature = update.sig_update.bytes;
    scriptSignature.push_back(SIGHASH_ALL);
    return CheckSignatureEncoding(scriptSignature, SCRIPT_VERIFY_DERSIG | SCRIPT_VERIFY_LOW_S, nullptr) &&
        current.updateKey.Verify(UpdateSignatureHash(update), update.sig_update.bytes);
}

StakeTx ProveStake(const uint256& chainId, const StakeContext& context,
                  const std::vector<SparkOutputRecord>& cover, const spark::InputCoinData& witness,
                  const spark::FullViewKey& viewKey, const spark::SpendKey& spendKey)
{
    StakeTx stake;
    stake.m = context;
    for (const auto& output : cover) {
        stake.inCoinIDs.push_back(output.output_id);
    }

    std::vector<GroupElement> serials, values;
    if (witness.v != static_cast<uint64_t>(STAKE_VALUE) || witness.index >= cover.size() ||
            !CoverPoints(cover, stake.inCoinIDs, serials, values)) {
        throw std::invalid_argument("Invalid Helsing staking witness or cover set");
    }

    const auto& params = Parameters();
    const auto& sparkParams = params.coins;
    const auto& D = viewKey.get_D();
    const Scalar a = HashToScalar(HashWriter("Helsing/serial-offset/v1", chainId, D, witness.s));
    const Scalar b = HashToScalar(HashWriter("Helsing/value-offset/v1", chainId, D, witness.s));
    const auto& H = sparkParams.get_H();
    stake.S_prime = sparkParams.get_F() * witness.s + D + H * a.negate();
    stake.C_prime = sparkParams.get_G() * ValueScalar(STAKE_VALUE) + H * b;
    stake.T = witness.T;
    const uint256 statement = StakeStatement(chainId, stake);

    const std::vector<unsigned char> root(statement.begin(), statement.end());
    spark::Grootle grootle(H, params.Gi, params.Hi, COVER_SET_RADIX, COVER_SET_DIGITS, PAR_DOMAIN);
    spark::GrootleProof parallel;
    grootle.prove(witness.index, a, serials, stake.S_prime,
                  spark::SparkUtils::hash_val(witness.k) - b, values, stake.C_prime, root, parallel);
    stake.pi_par.bytes = Encode(parallel);

    Scalar nonce;
    nonce.randomize();
    spark::SchnorrProof value;
    value.A = H * nonce;
    value.t = nonce - b * ValueChallenge(statement, value.A);
    stake.pi_val.bytes = Encode(value);

    spark::Chaum chaum(sparkParams.get_F(), sparkParams.get_G(), H, sparkParams.get_U());
    spark::ChaumProofV1 tag;
    chaum.prove_v1(TagStatement(statement), {witness.s}, {spendKey.get_r()}, {a.negate()},
                   {stake.S_prime}, {stake.T}, tag, TAG_DOMAIN);
    stake.pi_tag.bytes = Encode(tag);
    return stake;
}

bool VerifyStakeProofs(const uint256& chainId, const StakeTx& stake,
                      const std::vector<SparkOutputRecord>& cover)
{
    try {
        std::vector<GroupElement> serials, values;
        if (!CoverPoints(cover, stake.inCoinIDs, serials, values) ||
                !stake.S_prime.isMember() || stake.S_prime.isInfinity() ||
                !stake.C_prime.isMember() || stake.C_prime.isInfinity() ||
                !stake.T.isMember() || stake.T.isInfinity() ||
                stake.pi_par.bytes.size() != PAR_PROOF_SIZE ||
                stake.pi_val.bytes.size() != VALUE_PROOF_SIZE || stake.pi_tag.bytes.size() != TAG_PROOF_SIZE) {
            return false;
        }

        const auto& params = Parameters();
        const auto& sparkParams = params.coins;
        const auto& H = sparkParams.get_H();
        const uint256 statement = StakeStatement(chainId, stake);

        CDataStream valueStream(stake.pi_val.bytes, SER_NETWORK, 0);
        const GroupElement commitment = ReadPoint(valueStream);
        Scalar response;
        valueStream >> response;
        const GroupElement target = stake.C_prime + (sparkParams.get_G() * ValueScalar(STAKE_VALUE)).inverse();
        if (target.isInfinity() || H * response + target * ValueChallenge(statement, commitment) != commitment) {
            return false;
        }

        CDataStream tagStream(stake.pi_tag.bytes, SER_NETWORK, 0);
        spark::ChaumProofV1 tag;
        tag.A1 = ReadPoint(tagStream);
        tag.A2 = ReadPoints(tagStream, 1);
        tag.t1 = ReadScalars(tagStream, 1);
        tagStream >> tag.t2 >> tag.t3;
        spark::Chaum chaum(sparkParams.get_F(), sparkParams.get_G(), H, sparkParams.get_U());
        if (!chaum.verify_single_input(TagStatement(statement), {stake.S_prime}, {stake.T}, tag, TAG_DOMAIN)) {
            return false;
        }

        CDataStream parallelStream(stake.pi_par.bytes, SER_NETWORK, 0);
        spark::GrootleProof parallel;
        parallel.A = ReadPoint(parallelStream);
        parallel.B = ReadPoint(parallelStream);
        parallel.X = ReadPoints(parallelStream, COVER_SET_DIGITS);
        parallel.X1 = ReadPoints(parallelStream, COVER_SET_DIGITS);
        parallel.f = ReadScalars(parallelStream, PAR_SCALARS);
        parallelStream >> parallel.z >> parallel.zS >> parallel.zV;
        const std::vector<unsigned char> root(statement.begin(), statement.end());
        const spark::Grootle grootle(H, params.Gi, params.Hi, COVER_SET_RADIX, COVER_SET_DIGITS, PAR_DOMAIN);
        return grootle.verify_exact(serials, stake.S_prime, values, stake.C_prime, root, parallel);
    } catch (const std::bad_alloc&) {
        throw;
    } catch (const std::exception&) {
        return false;
    }
}

} // namespace helsing
