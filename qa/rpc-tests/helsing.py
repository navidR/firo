#!/usr/bin/env python3
# Copyright (c) 2026 The Firo Core Developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.

from decimal import Decimal

from test_framework.mininode import wait_until
from test_framework.test_framework import BitcoinTestFramework
from test_framework.util import (
    assert_equal,
    assert_raises_jsonrpc,
    connect_nodes_bi,
    start_nodes,
    stop_nodes,
    sync_blocks,
    sync_mempools,
)


class HelsingTest(BitcoinTestFramework):
    def set_test_params(self):
        self.num_nodes = 2
        self.setup_clean_chain = True
        self.node_args = ['-sparkchaumv2height=550', '-helsingheight=550']

    def setup_network(self):
        # The full-size cover can take longer than the default RPC deadline to spend.
        self.nodes = start_nodes(self.num_nodes, self.options.tmpdir, [self.node_args] * self.num_nodes, timewait=120)
        connect_nodes_bi(self.nodes, 0, 1)
        sync_blocks(self.nodes)

    def restart(self):
        stop_nodes(self.nodes)
        self.setup_network()

    @staticmethod
    def payout(node, block_hash):
        coinbase = node.getblock(block_hash, 2)['tx'][0]
        outputs = [out for out in coinbase['vout'] if out['scriptPubKey']['hex'].startswith('d102')]
        assert len(outputs) <= 1
        return coinbase['txid'], outputs

    @staticmethod
    def find_mint(node, txid, value):
        return next((mint for mint in node.listsparkmints()
                     if mint['txid'] == txid and mint['amount'] == value and mint['nHeight'] > 0), None)

    def run_test(self):
        staker, recipient = self.nodes
        staker.generate(551)
        sync_blocks(self.nodes)
        stake_address = staker.getsparkdefaultaddress()[0]
        collateral = staker.mintspark({stake_address: {'amount': 1000}})[0]

        self.log.info('Building a full 4096-output Spark group for registration')
        for offset in range(0, 4095, 128):
            count = min(128, 4095 - offset)
            outputs = {staker.getnewsparkaddress()[0]: {'amount': Decimal('0.01')} for _ in range(count)}
            staker.mintspark(outputs)
            staker.generate(1)
        fee_address = staker.getnewaddress()
        staker.sendtoaddress(fee_address, 2)
        staker.generate(1)
        sync_blocks(self.nodes)
        wait_until(lambda: self.find_mint(staker, collateral, 1000), timeout=30)
        collateral_tag_hash = self.find_mint(staker, collateral, 1000)['lTagHash']

        owner = staker.getnewaddress()
        operator = staker.bls('generate')['public']
        original_address = recipient.getsparkdefaultaddress()[0]
        replacement_address = staker.getnewsparkaddress()[0]
        service = '127.0.0.1:18501'
        registration = staker.helsing('register', collateral_tag_hash, service, owner, operator, '', original_address, fee_address)
        stake_id = registration['stakeId']
        collateral_locks = [output for output in staker.listlockunspent() if output['txid'] == collateral]
        assert_equal(len(collateral_locks), 1)
        registration_block = staker.generate(1)[0]
        sync_blocks(self.nodes)
        assert registration['txid'] in staker.getblock(registration_block)['tx']
        active = staker.helsing('get', stake_id)
        assert_equal(active['status'], 'active')
        assert_equal(active['coverSize'], 4096)
        assert_equal(active['sequence'], 0)
        assert_equal(active['payoutAddress'], original_address)
        assert_equal(self.payout(staker, registration_block)[1], [])
        assert registration['txid'] in staker.protx('list', 'registered')

        assert_raises_jsonrpc(-4, 'already staked', staker.helsing, 'register', collateral_tag_hash,
                              service, owner, operator, '', original_address, fee_address)
        staker.invalidateblock(registration_block)
        assert_raises_jsonrpc(-5, 'Helsing stake not found', staker.helsing, 'get', stake_id)
        assert collateral_locks[0] in staker.listlockunspent()
        staker.reconsiderblock(registration_block)
        assert_equal(staker.helsing('get', stake_id), active)
        sync_blocks(self.nodes)

        payout_block = staker.generate(1)[0]
        sync_blocks(self.nodes)
        payout_txid, outputs = self.payout(staker, payout_block)
        assert_equal(len(outputs), 1)
        payout_amount = outputs[0]['value']
        wait_until(lambda: self.find_mint(recipient, payout_txid, payout_amount), timeout=30)
        wait_until(lambda: payout_txid in [tx['txid'] for tx in recipient.listtransactions()], timeout=30)
        assert_equal(recipient.getwalletinfo()['immature_balance'], 0)
        payout_spend = recipient.spendspark({recipient.getnewaddress(): {'amount': Decimal('0.25'), 'subtractFee': False}})
        sync_mempools(self.nodes)
        staker.generate(1)
        sync_blocks(self.nodes)
        assert_equal(recipient.gettransaction(payout_spend)['confirmations'], 1)
        assert_equal(staker.helsing('get', stake_id)['status'], 'active')

        replacement_service = '127.0.0.1:18502'
        update = staker.helsing('update', stake_id, replacement_service, owner, operator, '', replacement_address, fee_address)
        update_block = staker.generate(1)[0]
        assert update['txid'] in staker.getblock(update_block)['tx']
        next_block = staker.generate(1)[0]
        sync_blocks(self.nodes)
        old_txid, old_outputs = self.payout(staker, update_block)
        new_txid, new_outputs = self.payout(staker, next_block)
        assert_equal(len(old_outputs), 1)
        assert_equal(len(new_outputs), 1)
        wait_until(lambda: self.find_mint(recipient, old_txid, old_outputs[0]['value']), timeout=30)
        wait_until(lambda: self.find_mint(staker, new_txid, new_outputs[0]['value']), timeout=30)
        updated = staker.helsing('get', stake_id)
        assert_equal(updated['payoutAddress'], replacement_address)
        assert_equal(updated['service'], replacement_service)
        assert_equal(updated['sequence'], 1)
        assert_equal(updated['coverSize'], active['coverSize'])

        self.restart()
        staker, recipient = self.nodes
        assert_equal(staker.helsing('get', stake_id), updated)
        assert staker.verifychain(4, 12)

        assert collateral_locks[0] in staker.listlockunspent()
        spend = {staker.getnewaddress(): {'amount': 999, 'subtractFee': False}}
        assert_raises_jsonrpc(-4, 'Spark spend creation failed', staker.spendspark, spend)
        assert staker.lockunspent(True, collateral_locks)
        collateral_spend = staker.spendspark(spend)
        spend_block = staker.generate(1)[0]
        assert collateral_spend in staker.getblock(spend_block)['tx']
        assert_equal(self.payout(staker, spend_block)[1], [])
        spent = staker.helsing('get', stake_id)
        assert_equal(spent['status'], 'spent')
        assert_equal(spent['spentHeight'], staker.getblockcount())
        assert_equal(spent['coverSize'], 4096)
        assert registration['txid'] not in staker.protx('list', 'registered')
        winners = staker.znode('winners', '2')
        assert_equal(winners[str(spent['spentHeight'])], 'Unknown')
        assert_equal(winners[str(staker.getblock(next_block)['height'])], replacement_address)

        staker.invalidateblock(spend_block)
        assert_equal(staker.helsing('get', stake_id), updated)
        assert registration['txid'] in staker.protx('list', 'registered')
        staker.reconsiderblock(spend_block)
        assert_equal(staker.helsing('get', stake_id), spent)
        sync_blocks(self.nodes)
        self.restart()
        staker = self.nodes[0]
        assert_equal(staker.helsing('get', stake_id), spent)
        assert staker.verifychain(4, 12)


if __name__ == '__main__':
    HelsingTest().main()
