# Helsing private masternode staking

Helsing extends Spark with private collateral and deterministic masternode payouts. The revised Helsing specification governs the implementation.

## Version 1 integration decisions

- A stake uses Grootle with radix 8 and four digits. It lists exactly 4,096 distinct ledger outpoints in `OutputId` order. The IDs occupy 147,456 bytes, which leaves room for the proof and context in an ordinary v3 special transaction under the active 230,000-byte payload and 1,000,000-weight relay limits. Spark's five-digit geometry would require 1,179,648 bytes for the IDs alone. Keeping the explicit list avoids adding a compressed reference format or changing relay limits. The wallet will take its decoys from the collateral's native Spark group so the later Spark spend can include them all.
- A payout uses the Spark mint envelope with coin type 2 and a fixed `Helsing/payout-serial/v1` serial context. Its serial commitment uses Spark's contextual `Hser` with this dedicated context. Its deterministic recipient data uses the `Helsing/payout-recipient/v1` AEAD label. This gives the wallet the existing Spark identify and recover path, including the nonce needed for a standard spend, while the coin type distinguishes payouts from copies of the same commitments submitted as ordinary mints. The mint and spend parsers reject that type in their ordinary output paths. The coinbase must provide the exact recomputed output and its public amount.
- Helsing hashes use SHA256d over Firo serialization with a CompactSize-prefixed ASCII domain. Fixed-size integers are little-endian, hashes use their 32 wire bytes, and points use Spark's 34-byte encoding. Lists and byte strings use minimal CompactSize lengths. Hash-to-field appends a little-endian 32-bit counter starting at zero and uses the first digest that is a canonical nonzero scalar, interpreting the digest as big-endian. The chain ID is the genesis hash. Payout IDs bind height, parent hash, payout ordinal and stake ID, independently of the candidate coinbase or block hash.
- Collateral is exactly 1,000 FIRO in atomic units, matching the existing deterministic masternode collateral. The exclusive integer value limit is `MAX_MONEY + 1`, well below the secp256k1 scalar order. The wallet will fund registration with confirmed transparent inputs so the transaction fits the existing mempool ancestor policy.
- The registration and update payloads start with a little-endian 16-bit version. Registration encodes the sorted IDs, serial and value offsets, tag, context bytes, and three proof byte strings in that order. `stake_id` hashes the versioned registration payload. The parameter hash commits to Spark's four commitment and tag generators plus the Helsing-specific Grootle generators and geometry. The Grootle, Schnorr, and one-input Chaum transcripts have distinct domains and bind the same complete statement. Validation checks the Grootle equations individually so its result is deterministic.
- A node context encodes the service, operator BLS key, compressed update key, voting key ID, canonical Spark payout address and 32-bit sequence. The service uses the existing Firo IPv4 service encoding, including its network-order port. The update key also identifies the owner in the deterministic masternode list. Registration starts at sequence zero. Each update increments the sequence and uses a strict low-S DER signature from the current update key. The new context becomes effective in the next block and can rotate any context key while retaining the stake ID and tag.
- The ledger uses the active UTXO view for commitments, plus a per-block index of output IDs from accepted Spark mint, V2 spend and payout transactions. Eligibility starts at activation so that every cover entry has validated transaction provenance. The cover is drawn from one native Spark group and applies Spark's confirmation rule. Spark retains these outputs in its anonymity sets after a private spend.
- EvoDB stores stake records, active-tag lookups, cover IDs, eligible output IDs and per-block undo in the existing chainstate transaction. Spark supplies used tags, including historical spends. The deterministic masternode list keeps the registration transaction as the node identifier and uses the stake ID with a reserved output index for its collateral reference.
- Payment selection uses Firo's last-paid ordering, filtering private registrations by maturity and all valid Spark spends in the candidate block. The winning private node receives the existing masternode share as the single payout with ordinal zero. The validator recomputes the exact coinbase output. Eligible transparent nodes use the existing payout split.

## Regtest activation

Pass `-helsingheight=<height>` on each node of a fresh regtest chain. Select a height at or after DIP3 enforcement and Spark Chaum V2. Generate eligible Spark outputs at or after that height for registrations. Public network activation is unscheduled.

## Wallet RPCs

Mint exactly 1,000 FIRO to a Spark address in your wallet. Wait until the mint is confirmed and its native Spark group has 4,096 eligible outputs. Find the mint's `lTagHash` with `listsparkmints` and fund a separate transparent address with confirmed inputs for the transaction fee.

```text
helsing register "lTagHash" "ip:port" "ownerAddress" "operatorPubKey" "votingAddress" "payoutSparkAddress" "feeSourceAddress"
helsing update "stakeId" "ip:port" "ownerAddress" "operatorPubKey" "votingAddress" "payoutSparkAddress" "feeSourceAddress"
helsing get "stakeId"
```

Use a wallet address with a compressed owner key and a BLS operator public key. An empty voting address uses the owner address. The wallet signs an update with the current owner key, even when the new context changes ownership. The `get` command reports the confirmation height, sequence, payout address, cover size, and spend status of a stake.

Registration locks the collateral output before broadcast. The lock survives wallet reloads. To spend the collateral deliberately, find its outpoint in `listlockunspent` and temporarily unlock it with `lockunspent true` for that output.

The wallet saves the registration cover before broadcasting. A retry uses the same outpoints, or fails if that cover is no longer valid. A Spark spend uses the recorded group when it still contains the collateral, even if the registration is unconfirmed or disconnected.

The wallet recovers coinbase payouts through Spark and spends them with `spendspark`. A confirmed collateral spend deactivates the stake. The two-node functional test exercises the full lifecycle. [helsing.py](../../qa/rpc-tests/helsing.py)

## Revised specification checklist

- [x] Enforce unique active tags across the parent ledger and new stakes in a block. Use validated Spark spend tags for deactivation and same-block payout exclusion.
- [x] Resolve exactly 4,096 sorted, distinct and mature Spark outpoints through the ledger. Restrict eligibility to indexed outputs consumed by tag-revealing Spark spends.
- [x] Prove the exact collateral value and pay the fee with transparent inputs. Check monetary values before converting them to scalars, within an exclusive limit below the curve order.
- [x] Bind all three proofs to the chain, version, parameter hash, cover IDs, offsets, tag, context and collateral amount. Enforce canonical payload and proof encodings.
- [x] Recompute each payout using its registered address, integer amount and non-circular identifier. Identify payouts by ledger outpoint and isolate their coin type from ordinary mint and spend output creation.
- [x] Authenticate updates with the current key and persist the original cover for later spending. Restore the stake, cover and output index during chain rollback.
- [x] Exercise registration, update, payout, payout spend, collateral spend, restart and reorg on regtest. Exercise ordinary Spark minting and spending with Helsing disabled.

## Historical skeleton inventory

This inventory describes the starting skeleton and its fixtures.

- `OutputId` models the revised spec identity `output_id = (txid, vout)`.
- `StakeTx` models `HelsingStakeTx = {InCoinIDs, S_prime, C_prime, T, m, Pi_par, Pi_val, Pi_tag}`.
- `StakeUpdateTx` models the revised spec fields `{stake_id, m_new, sig_update}` as a byte-carrying data structure only.
- `PayoutTxSkeleton` models the revised spec fields `{selected_stake_id, payout_index, addr_pk, V_PAYOUT, Coin}` as a byte-carrying data structure only.
- `CheckHelsingTransactionWiringSkeleton` is an explicit blocker for wiring the section 9, 14, and 15 payloads into real Firo consensus transactions and section 12 block extraction. It has no accepting result and does not parse `CTransaction`.
- `CheckStakeNonConsumingRegistrationSkeleton` is an explicit blocker for revised spec section 9 non-consuming staking registration semantics. It requires an accepted `StakeVerify` result, then blocks before defining the Firo transaction-carrier policy, proving staking registration does not mark collateral spent, preserving owner spendability, wiring later moved-collateral detection, or treating the policy as consensus-enforced.
- `CheckHelsingConsensusActivationSkeleton` is an explicit blocker for real Firo deployment activation. Section 30 lists Spark compatibility questions, but the revised spec does not define activation parameters, chainparams/versionbits wiring, historical-state bootstrap, or enforcement points; this helper has no accepting result.
- `CheckHelsingMasternodeLifecycleSkeleton` is an explicit blocker for integrating accepted Helsing stakes, updates, and payouts with Firo deterministic masternode lifecycle state. The revised spec defines public staking context and selected-stake checks, but not Firo masternode-list registration, update propagation, or payment wiring; this helper has no accepting result.
- `CheckStakeStatusLifecycleSkeleton` is an explicit blocker for revised spec section 6 stake status lifecycle support. It blocks canonical status encoding, expiration rules, deactivation rules, `ActiveTags` consistency, and consensus wiring; it has no accepting result and does not change the current in-memory enum.
- `CheckStakeContextTimingFieldsSkeleton` is an explicit blocker for revised spec section 7 optional activation/expiration fields in public context `m`. It blocks before defining the field grammar, activation-field semantics, expiration-field semantics, or consensus wiring; it has no accepting result and does not parse context bytes or mutate state.
- `CheckCollateralMovementStatusPolicySkeleton` is an explicit blocker for moved-collateral status semantics. Revised spec section 12 step 6 says block application sets the matching stake record status to `spent`, while sections 13 and 24 describe the same collateral movement as deactivation; this helper blocks before choosing a canonical status mapping or wiring it into consensus.
- `CheckHelsingCanonicalTranscriptSkeleton` is an explicit blocker for the revised spec section 5/5.1 canonical transcript setup. It blocks before canonical encoding grammar, consensus hash-to-field method, domain-separation strings, proof transcript labels, and consensus wiring; it has no accepting result and does not hash transcripts.
- `CheckHelsingPublicParametersHashSkeleton` is an explicit blocker for the revised spec section 5.2 `pp_hash` input to `stake_stmt`. It blocks before defining the Spark parameter snapshot, Helsing generator set, proof-system parameter binding, canonical parameter encoding, and hash construction; it has no accepting result and does not construct `pp_hash`.
- `PayoutBlockContextSkeleton` models the revised spec section 16 payout-id input fields `{chain_id, block_height, prev_block_hash, payout_index, selected_stake_id}` without defining or computing `j`.
- `IsCompletePayoutBlockContextSkeleton` checks that caller-supplied section 16 payout-id input fields are populated before any future `j` construction; it does not define canonical `chain_id` or `enc_*` grammar.
- `DoesPayoutContextMatchTxSkeleton` checks that caller-supplied payout tx and block-context skeletons agree on `payout_index` and `selected_stake_id`; it does not construct `j`.
- `ArePayoutIdInputsCompleteSkeleton` checks only that section 16 payout-id inputs are available across the block context and tx identity fields before any future `j` construction.
- `CheckPayoutIdConstructionSkeleton` is an explicit blocker for revised spec section 16 payout identifier `j` construction. It does not define canonical `chain_id`/`enc_*` grammar, hash the inputs, or return `j`.
- `CheckPayoutIdSourcePolicySkeleton` is an explicit blocker for revised spec section 16 payout-id source policy. It blocks before proving the deterministic source set, excluding current block hash/coinbase/payout-coin-dependent inputs, reviewing non-circularity, or wiring those rules into consensus.
- `CheckPayoutAlgorithmSkeleton` is an explicit blocker for revised spec section 17 payout coin recomputation and section 18 steps 11-13. It preserves incomplete payout tx failures, then blocks missing payout identifier, address parsing, key derivation, coin construction, and coin comparison; it has no acceptance result.
- `CheckPayoutAddressParsingSkeleton` is an explicit blocker for revised spec section 17 `addr_pk = (d, Q1, Q2)` parsing and section 5.1 `enc_addr(d,Q1,Q2)` binding. It blocks before canonical payout-address encoding, diversifier validation, public-key validation, `enc_addr` binding, and consensus wiring; it has no accepting result.
- `CheckPayoutCoinFormulaSkeleton` is an explicit blocker for revised spec section 17 deterministic payout coin formula. It requires prior algorithm inputs, then blocks `H_PAYOUT` derivation, recovery key derivation, serial commitment derivation, value commitment derivation, payout coin encoding, and consensus wiring; it has no accepting result.
- `IsCompleteStakeTxSkeleton` checks that caller-supplied `StakeTx` cover-set, context, and proof fields are populated before future staking verification; it does not define context grammar or verify proofs.
- `IsCompleteStakeUpdateTxSkeleton` checks that caller-supplied `StakeUpdateTx` fields are populated before any future signature verification; it does not define context grammar or verify `sig_update`.
- `SparkOutputRecord` models the validator view of Spark outputs used by `InCoinIDs`.
- `SparkOutputType::PAYOUT` models the revised spec section 6 payout-output type label for `SparkOutputs`; it does not parse payout coins or make payout outputs eligible for staking.
- `ExtractSparkOutputRecords` builds a consensus-inert `(txid, vout) -> SparkOutputRecord` view from valid Spark mint and spend-created output scripts.
- `IsHelsingEligibleOutputCandidateSkeleton` checks the revised spec section 13 rule that outputs with any non-tag-revealing spend path must not be marked `helsing_eligible`; the caller supplies spend-path analysis.
- `CheckHelsingEligibleOutputMarkingSkeleton` is an explicit blocker for real section 13 eligibility marking. It requires a valid Spark output record, then blocks before Spark spend-path analysis, persistent eligibility marking, undo data, and consensus wiring; it has no accepting result and does not mark outputs.
- `MarkHelsingEligibleOutputCandidatesSkeleton` marks caller-selected in-memory `SparkOutputs` entries as `helsing_eligible` only after the section 13 candidate predicate passes.
- `CheckPayoutOutputRecordConstructionSkeleton` is an explicit blocker for constructing revised spec step 9 `SparkOutputs` records from accepted payout transactions. It requires a real `(txid, vout)` output identifier and blocks before parsing payout coin blobs into Spark fields.
- `ApplyAcceptedPayoutOutputRecordsSkeleton` applies already accepted payout output records to `SparkOutputs` by `(txid, vout)` only; it does not recompute payout coins or decide Helsing eligibility.
- `CheckHelsingDuplicateSerialCompatibilitySkeleton` is an explicit blocker for revised spec section 19 and deployment section 30 duplicate-serial compatibility. It blocks before the Spark serial-uniqueness audit, any required payout-output domain separation, serial-index all-output-id behavior, and consensus wiring.
- `IsSparkSerialCommitmentIndexCompleteSkeleton` checks revised spec section 19 serial-index completeness over caller-supplied `SparkOutputs` and serial-index snapshots; duplicate serial commitments are valid only when the index returns every matching `(txid, vout)`.
- `CheckHelsingSparkTagLinkabilityCompatibilitySkeleton` is an explicit blocker for revised spec sections 13 and 21 plus deployment section 30 Spark tag-linkability compatibility. It blocks before deployed Spark tag-linkability review, Spark spend-soundness review, eligible-output tag-reveal tests, and consensus wiring.
- `ApplyAcceptedBlockWithPayoutOutputsSkeleton` applies revised spec section 12 steps 6-9 to in-memory Helsing state and `SparkOutputs` atomically for already accepted block data.
- `IsValidCoverSetCardinality` checks the revised spec formula `len(InCoinIDs) = N = n^m` for caller-supplied public parameters.
- `IsStakeMatureForPayout` checks the revised spec payout maturity inequality for caller-supplied heights and `STAKE_MATURITY`.
- `IsHelsingValueInRange` checks the revised spec integer-domain bound `0 <= value < V_MAX` for caller-supplied values.
- `AreHelsingValueParametersInRangeSkeleton` checks revised spec section 20 integer-domain bounds for caller-supplied `V_STAKE`, `V_PAYOUT`, and `V_MAX`, plus a caller-supplied `V_MAX < q` result; it does not expose the scalar order or perform scalar conversion.
- `CheckHelsingValueScalarConversionSkeleton` is an explicit blocker for revised spec section 20 scalar conversion. It preserves integer-domain and caller-supplied `V_MAX < q` precedence, then blocks before defining the integer-to-scalar encoding, proving injectivity/no-wraparound over `[0,V_MAX)`, or wiring conversion into commitments and proof verification.
- `CheckHelsingStakeFeeHandlingSkeleton` is an explicit blocker for the revised spec section 3 fee/proof boundary. It requires exact `V_STAKE` proof acceptance first, then blocks before ordinary fee-mechanism handling, fee/collateral-proof separation, consensus fee policy, and transaction wiring.
- `CheckStakeAlgorithmSkeleton` is an explicit blocker for revised spec section 10 wallet/prover staking transaction construction. It blocks before Spark witness extraction, inherited Spark coin-equation validation, `H_SER2`/`H_VAL2` offset hashing, offset commitment construction, `stake_stmt` binding, proof generation, and final transaction emission.
- `CheckHelsingWalletCoverSetMetadataSkeleton` is an explicit wallet-side blocker for revised spec section 27 privacy guidance and section 28 checklist coverage. It blocks before staking cover-set metadata persistence, privacy-preserving metadata storage, later spend overlap policy, and wallet integration; it has no accepting result and does not change consensus behavior.
- `IsStakeValueParameterInRangeSkeleton` checks revised spec `StakeVerify` step 3 for caller-supplied `V_STAKE`, `V_MAX`, and `V_MAX < q`; it does not expose the scalar order, perform scalar conversion, or verify the collateral proof.
- `CheckStakeVerificationPrefixSkeleton` checks revised spec `StakeVerify` steps 1-3 only: field presence, a caller-supplied canonical-encoding result, and caller-supplied `V_STAKE` value parameters. It deliberately stops before tag-state, context, cover-set, statement-hash, and proof verification.
- `CheckStakeTagStateSkeleton` checks revised spec `StakeVerify` step 4 against parent state only: reject if `T` is already spent, then reject if `T` is already active. It does not inspect same-block `BlockSpentTags`.
- `IsStakeContextValidSkeleton` checks revised spec `StakeVerify` step 5 only as a predicate over caller-supplied context-validation facts: non-empty context, canonical context, valid payout address, valid update key, and valid node signing key material. It does not define `enc_context(m)` or any concrete address/key grammar.
- `CheckStakeContextValidationBlockedSkeleton` is an explicit blocker for revised spec section 7 and `StakeVerify` step 5 context validation. It blocks before canonical context encoding, payout address validation, update public-key validation, node signing-key validation, and implementation-specific masternode context rules; it has no acceptance result.
- `CheckStakeVerificationContextSkeleton` composes revised spec `StakeVerify` steps 1-5 only: field presence, caller-supplied canonical encodings, caller-supplied value parameters, parent-state tag checks, and caller-supplied context facts. It deliberately stops before same-block `BlockSpentTags`, cover-set lookup, statement hashes, and proof verification.
- `CheckStakeCoverSetIdentifiersSkeleton` checks revised spec `StakeVerify` step 6 only: `len(InCoinIDs) = N = n^m` and strictly sorted distinct output identifiers. It deliberately stops before output lookup, output eligibility, Spark maturity, statement hashes, and proof verification.
- `CheckStakeVerificationCoverSetSkeleton` composes revised spec `StakeVerify` steps 1-6 only using caller-supplied canonical/context facts and public cover-set parameters. It deliberately stops before output lookup, output eligibility, Spark maturity, statement hashes, and proof verification.
- `CheckStakeCoverSetLedgerSourceSkeleton` is an explicit blocker for revised spec section 8 cover-set source-of-truth rules. It preserves step-1-through-6 prefix failures, then blocks before using a consensus Spark output index, rejecting/trapping any prover-supplied raw commitment carrier, reconstructing public commitments from `SparkOutputs`, and binding those reconstructed inputs into the staking statement; it has no accepting result.
- `CheckStakeCoverSetOutputRulesSkeleton` checks revised spec `StakeVerify` step 7 explicit predicates only: each `output_id` exists in `SparkOutputs`, the found record is well formed and matches that `output_id`, `helsing_eligible` is true, and caller-supplied Spark maturity/cover-set rules pass. It assumes `SparkOutputs` records already came from ordinary Spark consensus validation and does not define those Spark rules.
- `CheckStakeCoverSetSparkRulesBlockedSkeleton` is an explicit blocker for revised spec `StakeVerify` step 7 real Spark maturity and cover-set rules. It preserves per-output lookup, record consistency, and `helsing_eligible` precedence across the full cover set, then stops before accepting caller-supplied Spark-rule facts as consensus.
- `CheckStakeVerificationOutputsSkeleton` composes revised spec `StakeVerify` steps 1-7 only using caller-supplied canonical/context/Spark facts. It deliberately stops before `incoins_root`, `context_hash`, `stake_stmt`, `ParVerify`, `RepVerify`, and `TagVerify`.
- `CheckStakeStatementConstructionSkeleton` is an explicit blocker for revised spec section 5.2 and `StakeVerify` step 8 statement construction. It preserves step-1-through-7 prefix failures, then blocks `incoins_root`, `context_hash`, and `stake_stmt` construction in spec order.
- `CheckStakeStatementProtocolBindingSkeleton` is an explicit blocker for revised spec section 5.2 stake-statement protocol binding. It preserves step-1-through-7 prefix failures, then blocks before binding `chain_id`, `protocol_version`, `pp_hash`, and `V_STAKE`; it has no accepting result and does not construct `stake_stmt`.
- `CheckStakeStatementPublicInputBindingSkeleton` is an explicit blocker for revised spec section 5.2 stake-statement public-input binding. It preserves step-1-through-7 prefix failures, then blocks before binding `incoins_root`, public offsets, public tag, and `context_hash`; it has no accepting result and does not construct `stake_stmt`.
- `CheckStakeProofVerificationSkeleton` is an explicit blocker for revised spec `StakeVerify` steps 9-11. It preserves earlier prefix failures, requires a caller-supplied available `stake_stmt`, then blocks `ParVerify`, `RepVerify`, and `TagVerify` in spec order; it has no acceptance result.
- `CheckStakeProofTranscriptBindingSkeleton` is an explicit blocker for revised spec section 5.2 proof transcript binding. It requires an available `stake_stmt`, then blocks before proving that `ParVerify`, `RepVerify`, and `TagVerify` each bind the full staking statement; it has no accepting result and does not build transcripts.
- `CheckStakeVerificationBlockedSkeleton` composes revised spec `StakeVerify` without an accepting path: it runs the step-1-through-6 prefix and stops at the real step-7 Spark maturity/cover-set blocker before statement construction or proof verification.
- `CheckStakeIdConstructionSkeleton` is an explicit blocker for post-acceptance `stake_id = H("Helsing/stake-id/v1" || canonical(tx))` construction. It does not hash caller-supplied bytes or return a stake ID.
- `CheckAcceptedStakeRecordConstructionSkeleton` is an explicit blocker for revised spec section 11 post-acceptance record construction. It requires accepted `StakeVerify`, stake-id construction, block-application height, `ActiveTags[T]` insertion, and `StakeRecords[stake_id]` field construction before consensus wiring; it has no accepting result and does not mutate state.
- `IsExpectedPayoutAmountInRangeSkeleton` checks the revised spec `PayoutVerify` step 10 equality and integer range for caller-supplied values.
- `IsPayoutValueParameterInRangeSkeleton` checks revised spec `PayoutVerify` step 10 for caller-supplied `V_PAYOUT`, expected amount, `V_MAX`, and `V_MAX < q`; it does not expose the scalar order, perform scalar conversion, or recompute payout amounts.
- `CheckPayoutAmountDerivationSkeleton` is an explicit blocker for revised spec `PayoutVerify` step 10 real expected-payout derivation. It requires prior payout selection success, then blocks before Firo consensus reward rules, amount derivation, amount comparison, and value-domain consensus parameters; it has no accepting result.
- `CheckPayoutDeterministicSelectionSkeleton` is an explicit blocker for revised spec `PayoutVerify` step 9. It requires prior payout-address checking, then blocks before deriving the active stake set from `state_at_parent`, defining the chain deterministic masternode selection rule, binding the payout position, comparing `selected_stake_id`, or wiring selection into consensus.
- `IsCompletePayoutTxSkeleton` checks that caller-supplied `PayoutTxSkeleton` identity/address/coin fields are populated before future payout verification; it does not define payout address or coin encodings.
- `CheckPayoutVerificationPrefixSkeleton` checks revised spec `PayoutVerify` steps 1-2 only: field presence and a caller-supplied canonical-encoding result. It deliberately stops before stake lookup, registered address extraction, deterministic selection, value checks, payout-id construction, and payout coin recomputation.
- `CheckPayoutRegisteredAddressExtractionSkeleton` is an explicit blocker for revised spec `PayoutVerify` step 8. It requires step-1-through-7 eligibility first, then blocks before selecting the effective context, defining payout-address grammar, extracting the registered address from `record.m`, or wiring that extraction into consensus.
- `DoesPayoutAddressMatchRegisteredSkeleton` checks revised spec `PayoutVerify` step 8 byte equality against a caller-supplied, already extracted registered payout address.
- `DoesPayoutStakeMatchExpectedSkeleton` checks revised spec `PayoutVerify` step 9 equality against a caller-supplied, already recomputed deterministic selected stake.
- `DoesPayoutCoinMatchExpectedSkeleton` checks revised spec `PayoutVerify` step 13 byte equality against a caller-supplied, already recomputed payout coin.
- `CheckPayoutPublicFieldsSkeleton` composes caller-supplied payout public-field checks in revised spec `PayoutVerify` step 8, 9, 10, 11, and 13 order, including the caller-supplied `V_MAX < q` fact required by sections 18 and 20; it does not compute deterministic selection, `j`, or payout coins.
- `IsHelsingStakeValueWithMarginInRangeSkeleton` checks the revised spec optional collateral-margin integer sum rule for caller-supplied `V_STAKE`, `margin`, and `V_MAX`.
- `CHelsingState` models `SpentTags`, `ActiveTags`, and `StakeRecords`.
- `IsActiveTagIndexConsistentSkeleton` checks the revised spec section 6 invariant that `ActiveTags` contains exactly the tags backing active `StakeRecords`, with at most one active stake per tag, over caller-supplied snapshots only.
- `BuildBlockSpentTagsSkeleton` models the revised spec block pre-pass minimum rule for duplicate Spark spend tags and tags already in `SpentTags`; it assumes ordinary Spark spend validation supplied valid revealed tags.
- `CheckCoverSetOutputsSkeleton` performs revised spec cover-set output checks for caller-supplied public parameters: `N = n^m`, sorted distinct output identifiers, output lookup, output record consistency, and `helsing_eligible`.
- `CheckStakeSkeleton` performs structural checks only: sorted distinct `InCoinIDs`, non-infinity public group elements, non-empty proof blobs, tag conflicts, output existence, output record consistency, and `helsing_eligible`.
- `CheckStakeBlockSkeleton` performs non-mutating block-level tag-state checks before per-stake skeleton validation, including duplicate new stake tags in the same block.
- `CheckPayoutEligibilitySkeleton` performs revised spec `PayoutVerify` steps 3-7 only: stake record lookup, active status, spent-tag checks, and payout maturity.
- `CheckPayoutBlockEligibilitySkeleton` performs revised spec `ValidateBlock` step 5 and `PayoutVerify` steps 3-7 only for caller-supplied payout transactions; it deliberately stops before payout index policy, address extraction, deterministic selection, payout amount derivation, payout identifier construction, and payout coin recomputation.
- `CheckPayoutVerificationEligibilitySkeleton` composes revised spec `PayoutVerify` steps 1-7 only: payout tx prefix checks, stake record lookup, active status, spent-tag checks, and maturity. It deliberately stops before registered address extraction, deterministic selection, payout amount derivation, payout identifier construction, and payout coin recomputation.
- `CheckPayoutVerificationSuffixSkeleton` is an explicit blocker for revised spec `PayoutVerify` steps 8-13. It preserves failed step-1-through-7 eligibility, then blocks registered payout-address extraction, deterministic selection, expected payout amount derivation, payout identifier construction, payout algorithm execution, and payout coin comparison; it has no acceptance result.
- `CheckPayoutVerificationBlockedSkeleton` composes revised spec `PayoutVerify` steps 1-13 without an accepting path: it runs the step-1-through-7 eligibility checks, then the step-8-through-13 suffix blocker.
- `CheckPayoutVerificationSkeleton` composes revised spec `PayoutVerify` steps 3-13 using existing eligibility checks and caller-supplied expected public values; it deliberately does not parse contexts, select masternodes, compute `j`, run `Payout`, or verify payout coins.
- `ArePayoutIndexesDistinctSkeleton` checks the revised spec section 16 duplicate-`payout_index` rule for a caller-supplied payout set.
- `CheckPayoutOrdinalSelectionSkeleton` is an explicit blocker for the revised spec section 16 deterministic `payout_index` ordinal rule. It preserves duplicate-index rejection, then blocks before Firo ordinal selection, payout-position validation, and consensus wiring; it has no accepting result.
- `CheckStakeUpdateEligibilitySkeleton` performs revised spec `StakeUpdateVerify` steps 1-3 only: stake record lookup, active status, and spent-tag checks.
- `CheckStakeUpdateVerificationSkeleton` composes `StakeUpdateTx` field presence with revised spec `StakeUpdateVerify` steps 1-3; it deliberately stops before context parsing, `update_pk` extraction, `enc_context(m_new)`, signature verification, and update effective-height rules.
- `CheckStakeUpdateAuthorizationSkeleton` is an explicit blocker for revised spec `StakeUpdateVerify` steps 4-6. It preserves failed field/eligibility prefixes, then blocks missing `update_pk` extraction, canonical `m_new` validation, update-message hashing, and signature verification; it has no acceptance result.
- `CheckStakeUpdateSignatureMessageSkeleton` is an explicit blocker for revised spec `StakeUpdateVerify` step 6 message construction `H("Helsing/update/v1" || stake_id || H(enc_context(m_new)))`. It preserves failed field/eligibility prefixes, then blocks `update_pk` extraction, canonical `m_new` validation, `enc_context(m_new)` hashing, stake-id binding, update-message hashing, and consensus wiring; it has no accepting result.
- `CheckStakeUpdateSignatureVerificationSkeleton` is an explicit blocker for revised spec `StakeUpdateVerify` step 6 signature verification. It preserves failed field/eligibility prefixes, then blocks update-message construction, canonical `sig_update` encoding, `update_pk` validation, signature-scheme binding, real signature verification, and consensus wiring; it has no accepting result.
- `CheckStakeUpdateCurrentContextKeySkeleton` is an explicit blocker for revised spec `StakeUpdateVerify` step 4 `update_pk` extraction from the current registered context `m`. It preserves failed field/eligibility prefixes, then blocks current-context canonical encoding, key extraction, key validation, current-context authority binding, and consensus wiring; it has no accepting result.
- `CheckStakeUpdateNewContextValidationSkeleton` is an explicit blocker for revised spec `StakeUpdateVerify` step 5 `m_new` validation. It preserves failed field/eligibility prefixes, then blocks canonical `m_new` encoding, payout-address validation, update-key validation, node signing-key validation, implementation-specific masternode context rules, and consensus wiring; it has no accepting result.
- `CheckStakeUpdateVerificationBlockedSkeleton` composes revised spec `StakeUpdateVerify` steps 1-6 without an accepting path: it runs field/eligibility checks, then the authorization blocker.
- `CheckStakeUpdateEffectiveHeightSkeleton` is an explicit blocker for revised spec section 14 effective-height handling after an accepted update. It requires a prior accepted `StakeUpdateVerify` result, then blocks before choosing the consensus effective-height rule or applying an update under that rule.
- `CheckStakeUpdateSameBlockPolicySkeleton` is an explicit blocker for the undefined policy when multiple accepted `StakeUpdate` transactions target the same `stake_id` in one block. It requires prior accepted updates, reports duplicate-target ambiguity before application-order ambiguity, has no accepting result, and does not apply updates.
- `CheckStakeUpdateContextMutationPolicySkeleton` is an explicit blocker for revised spec section 14 post-acceptance update mutation policy. It requires a prior accepted `StakeUpdateVerify` result, then blocks before extracting context diffs, proving the `stake_id`/tag invariant, choosing permitted mutable context fields, or wiring the policy into consensus.
- `DoesStakeUpdatePreserveStakeIdentitySkeleton` checks the revised spec section 14 invariant that an accepted update must not change `stake_id` or tag `T`, over caller-supplied record snapshots only.
- `CheckStakeUpdateBlockSkeleton` performs revised spec `ValidateBlock` step 4 and `StakeUpdateVerify` field-presence plus steps 1-3 only for a caller-supplied update set; it deliberately stops before context parsing, signature verification, effective-height rules, and same-block duplicate-update policy.
- `CheckBlockValidationPrefixSkeleton` composes the existing stake, stake-update, and payout skeleton prefix checks in revised spec `ValidateBlock` steps 3-5 order; the caller must supply already collected `BlockSpentTags`.
- `CheckBlockValidationPrefixWithSpentTagsSkeleton` composes revised spec `ValidateBlock` steps 2-5 without mutation: it builds `BlockSpentTags` from caller-supplied valid Spark-spend tags, copies them into a validation view, then runs the existing stake/update/payout prefix checks.
- `CheckBlockValidationSparkPrepassSkeleton` is an explicit blocker for revised spec `ValidateBlock` step 1. It blocks ordinary Spark spend validation before any revealed-tag extraction and has no acceptance result.
- `CheckBlockValidationBlockedSkeleton` composes full revised spec `ValidateBlock` without an accepting path by stopping at the step-1 Spark pre-pass blocker; it does not trust caller-supplied spend tags as consensus-valid block evidence.
- `CheckBlockValidationTransactionVerificationSkeleton` is an explicit blocker for revised spec `ValidateBlock` steps 3-5 full transaction verification after same-block prefix checks pass. It blocks `StakeVerify`, `StakeUpdateVerify`, `PayoutVerify`, and consensus wiring in order; it has no accepting result and does not validate transactions.
- `CheckPersistentBlockApplicationSkeleton` is an explicit blocker for persistent integration of revised spec section 6 state and section 12 mutation. It requires accepted block data, Helsing-state storage, `SparkOutputs` storage, undo serialization, and disconnect replay before any persistent path can be treated as complete.
- `ApplyAcceptedStakesSkeleton` applies already accepted new stakes to in-memory `ActiveTags` and `StakeRecords`; it takes caller-supplied `stake_id` values because canonical stake-id hashing is not implemented.
- `ApplyAcceptedStakeUpdateSkeleton` applies an already accepted update to `StakeRecords` by changing only `m` and `last_update_height`; it does not validate contexts or signatures.
- `ApplyAcceptedStakeUpdatesSkeleton` applies already accepted stake updates as an all-or-nothing batch; duplicate updates for the same `stake_id` are rejected by the unwired skeleton because the revised spec does not define same-block duplicate-update ordering.
- `ApplyBlockSpentTagsSkeleton` applies an already validated `BlockSpentTags` set to in-memory `SpentTags`, `ActiveTags`, and matching `StakeRecords`.
- `ApplyAcceptedBlockSkeleton` applies revised spec section 12 steps 6-8 to already accepted block data in order: block spent tags, accepted new stakes, then accepted stake updates. It is in-memory only and stops before accepted payout outputs.

Not implemented yet:

- canonical `stake_stmt`, `incoins_root`, context hashing, and any accepting `StakeVerify` proof path
- consensus binding of `chain_id`, `protocol_version`, `pp_hash`, and `V_STAKE` into `stake_stmt`
- consensus `pp_hash` construction from the deployed Spark parameter snapshot, Helsing generators, and proof-system parameters
- consensus binding of `incoins_root`, public offsets, public tag, and `context_hash` into `stake_stmt`
- global canonical encoding grammar, hash-to-field method, domain strings, proof transcript labels, and transcript consensus wiring
- proof transcripts that bind the full `stake_stmt` for `ParVerify`, `RepVerify`, and `TagVerify`
- canonical `stake_id = H("Helsing/stake-id/v1" || canonical(tx))` construction
- consensus post-acceptance construction of `ActiveTags[T]` and `StakeRecords[stake_id]` from `StakeVerify` results during deterministic block application
- final `StakeVerify` steps 8-12 after statement hashes and proof verification are implemented
- replacing caller-supplied Spark maturity/cover-set facts with concrete Spark consensus checks without changing the step-1-through-7 helper into a full verifier
- consensus rejection or non-authoritative handling of any prover-supplied raw cover-set commitments, plus ledger reconstruction of cover-set commitments from `SparkOutputs`
- Spark maturity and cover-set eligibility rules using current height, Spark ledger state, and consensus maturity/eligibility parameters
- real scalar-order access, integer-to-scalar encoding, injectivity/no-wraparound proof, and value-conversion wiring into commitments and proof verification
- wiring value-domain checks for `V_STAKE`, `V_PAYOUT`, and `V_MAX < q`
- ordinary transaction-fee handling outside the collateral proof
- consensus transaction-carrier policy proving Helsing staking registration does not consume the hidden Spark collateral and leaves owner spendability to ordinary Spark spends
- real wallet/prover staking algorithm support for Spark witness extraction, offset hashing, offset commitment construction, statement-bound proof generation, and staking transaction emission
- wallet persistence of staking cover sets and overlap-aware later spending policy
- deployed Spark serial-commitment uniqueness compatibility audit, all-output-id serial indexes, and any required domain-separated payout-output class
- deployed Spark tag-linkability and spend-soundness compatibility review, eligible-output tag-reveal tests, and consensus wiring for those guarantees
- any decision to reintroduce an optional collateral margin as a consensus policy
- real expected payout amount derivation from consensus reward rules
- `ParVerify`, `RepVerify`, and `TagVerify`
- consensus block-level ordinary Spark spend validation and `BlockSpentTags` extraction/integration
- full per-transaction block verification after same-block prefix checks, including real `StakeVerify`, `StakeUpdateVerify`, and `PayoutVerify`
- real Spark transaction-type spend-path analysis for deciding when every spend path reveals a Spark tag
- consensus wiring, persistence, and undo data for marking `SparkOutputs` as `helsing_eligible`
- persistent block undo data for Helsing state mutations
- persistent block disconnect/replay integration for Helsing state and `SparkOutputs`
- consensus block-level duplicate new stake tag integration
- consensus wiring for applying accepted new stakes during deterministic block application
- any full block-acceptance path before real `StakeVerify`, `StakeUpdateVerify`, and `PayoutVerify` exist
- full payout verification, including registered payout address extraction, stake selection, payout amount, payout identifier, payout address parsing, deterministic Spark payout coin construction, and payout coin comparison
- consensus effective-context selection and payout-address extraction from `record.m`
- consensus active-stake snapshot, deterministic masternode selection rule, payout-position binding, and selected-stake comparison
- real payout-output extraction from accepted payout transactions after `PayoutVerify`
- real deterministic payout ordinal selection and payout identifier `j` construction
- consensus source-set, forbidden-dependency, and non-circularity checks for payout identifier `j`
- real `H_PAYOUT` derivation, payout recovery key derivation, payout serial/value commitment construction, and payout coin encoding
- canonical payout-address grammar, diversifier validation, public-key validation, and `enc_addr(d,Q1,Q2)` binding
- canonical `chain_id`, `enc_int`, `enc_hash`, and `enc_bytes` encodings for payout-id construction
- real payout address and payout coin encodings for `PayoutTxSkeleton`
- canonical stake context grammar, including payout address, update key, node signing material, and implementation-specific masternode context rules
- context timing-field grammar and consensus semantics for optional section 7 activation/expiration fields
- current-context `update_pk` extraction and validation for `StakeUpdateVerify` step 4, including proof that authorization is bound to the current registered context `m` rather than `m_new`
- canonical `m_new` validation for `StakeUpdateVerify` step 5, including payout address, update key, node signing material, and implementation-specific masternode context rules
- exact section 14 update-signature message construction `H("Helsing/update/v1" || stake_id || H(enc_context(m_new)))`, including `enc_context(m_new)`, stake-id byte binding, and final message hashing
- canonical `sig_update` encoding, `update_pk` validation, signature-scheme binding, and real `Verify(update_pk, message, sig_update)` execution for stake updates
- full stake update verification, including real `update_pk` extraction, canonical `m_new` validation, `enc_context(m_new)`, update-message hashing, canonical `sig_update`, update signature verification, and update effective-height rules
- consensus wiring for applying accepted stake updates during deterministic block application
- consensus effective-height rule for applying accepted stake updates
- consensus policy for multiple `StakeUpdate` transactions targeting the same `stake_id` in one block
- consensus context-diff extraction, immutable `stake_id`/tag checks, and allowed mutable-field policy for accepted stake updates
- masternode lifecycle integration for registration, update propagation, deterministic selection, and payment wiring
- canonical stake status lifecycle support for active, spent, expired, and deactivated records, including expiration/deactivation rules and `ActiveTags` consistency
- canonical moved-collateral status mapping between section 12 `spent` and sections 13/24 deactivation wording
- real consensus activation height/versionbits/chainparams wiring, Spark-compatibility gates, historical-state bootstrap, and activation enforcement

The important implementation decision left open by the revised spec is how to migrate Spark output identity from the current serialized `spark::Coin` state key toward `(txid, vout)` without changing existing Spark behavior accidentally.
