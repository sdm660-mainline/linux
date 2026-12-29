// SPDX-License-Identifier: GPL-2.0

/* Copyright (c) 2020, The Linux Foundation. All rights reserved.
 * Copyright (C) 2019-2024 Linaro Ltd.
 */

#include <linux/dma-mapping.h>
#include <linux/dma/qcom_bam_dma.h>
#include <linux/dmaengine.h>
#include <linux/mutex.h>
#include <linux/netdevice.h>
#include <linux/platform_device.h>
#include <linux/refcount.h>
#include <linux/types.h>

#include "ipa.h"
#include "ipa_cmd.h"
#include "ipa_data.h"
#include "ipa_dma.h"

/* The IPA BAM does not raise its completion interrupt on all SoCs, so
 * retire completed descriptors by polling instead.
 */
#define BAM_POLL_MS	2

#include "ipa_dma_private.h"
#include "ipa_endpoint.h"
#include "ipa_gsi.h"
#include "ipa_trans.h"

/* IPA v2.x uses BAM rather than GSI as its DMA transport; each channel
 * is one BAM pipe in system mode, with the descriptor FIFO in memory
 * owned by the AP.
 */

/* BAM_CNFG_BITS value for IPA v2.x: every bit set except BAM_FULL_PIPE
 * (bit 11), matching the vendor configuration for this hardware.
 */
#define IPA_BAM_CNFG_BITS	0xfffff7ff

/* IPA-specific BAM configuration (workaround bits, thresholds, RX
 * interrupt descriptors), passed as peripheral_config to
 * dmaengine_slave_config() for each channel.
 */
static struct bam_dma_config ipa_bam_config = {
	.ctrl_clr = BAM_DMA_CTRL_LOCAL_CLK_GATING |
		    BAM_DMA_CTRL_CACHE_MISS_ERR_RESP |
		    BAM_DMA_CTRL_MESS_ONLY_CANCEL_WB,
	.cnfg_bits = IPA_BAM_CNFG_BITS,
	.desc_threshold = 0x10,
	.event_threshold = 0x10,
	.rx_int_desc = true,
};

/* Retire transactions whose DMA completion callbacks have run */
static void bam_channel_update(struct ipa_channel *channel)
{
	struct ipa_trans_info *trans_info = &channel->trans_info;
	struct ipa_trans *trans;
	struct ipa_trans *last = NULL;
	u16 trans_id;

	/* Nothing to do if there are no pending transactions.  Acquire
	 * pairs with the release store in ipa_trans_move_pending().
	 */
	if (trans_info->pending_id ==
	    smp_load_acquire(&trans_info->committed_id))
		return;

	/* Retire consecutive ready transactions in one batch, reporting
	 * TX completions once for the batch (BQL requires
	 * netdev_tx_completed_queue() at most once per round; calling
	 * it per packet would clear prev_ovlimit prematurely and cap
	 * throughput).  gsi_trans_tx_completed() computes the delta
	 * from the last transaction's commit-time snapshot, so one
	 * call covers the whole batch.
	 */
	do {
		trans_id = trans_info->pending_id % channel->tre_count;
		trans = &trans_info->trans[trans_id];

		/* Only once DMA callbacks have run (they finalize RX
		 * residue/cancellation); cancelled ones need no callback.
		 */
		if (!smp_load_acquire(&trans->dma_done) &&
		    !smp_load_acquire(&trans->cancelled))
			return;

		/* Skip transactions never accounted at commit
		 * (trans_count == 0) when picking the batch's report
		 * transaction, to avoid underflowing cumulative counts.
		 */
		if (channel->toward_ipa && trans->trans_count)
			last = trans;

		ipa_trans_move_complete(trans);
	} while (trans_info->pending_id !=
		 smp_load_acquire(&trans_info->committed_id));

	if (last)
		gsi_trans_tx_completed(last);
}

static struct ipa_trans *bam_channel_poll_one(struct ipa_channel *channel)
{
	struct ipa_trans *trans;

	/* Get the first completed transaction */
	trans = ipa_channel_trans_complete(channel);
	if (trans)
		ipa_trans_move_polled(trans);

	return trans;
}

static int bam_channel_poll(struct napi_struct *napi, int budget)
{
	struct ipa_channel *channel;
	int count;

	channel = container_of(napi, struct ipa_channel, napi);
	for (count = 0; count < budget; count++) {
		struct ipa_trans *trans;

		trans = bam_channel_poll_one(channel);
		if (!trans)
			break;
		ipa_trans_complete(trans);
	}

	if (count < budget)
		napi_complete(napi);

	return count;
}

/* Get and configure the BAM DMA channel */
static int bam_channel_init_one(struct ipa_dma *bam,
				const struct ipa_gsi_endpoint_data *data,
				bool command)
{
	struct dma_slave_config bam_config = { };
	u32 channel_id = data->channel_id;
	struct ipa_channel *channel = &bam->channel[channel_id];
	u32 tre_max;
	int ret;

	channel->dma_subsys = bam;
	channel->dma_chan = dma_request_chan(bam->dev, data->channel_name);
	if (IS_ERR(channel->dma_chan)) {
		ret = PTR_ERR(channel->dma_chan);
		dev_err(bam->dev, "failed to request BAM channel %s: %d\n",
			data->channel_name, ret);
		goto err_clear_bam;
	}
	channel->toward_ipa = data->toward_ipa;
	channel->command = command;
	channel->trans_tre_max = data->channel.tlv_count;
	channel->tre_count = data->channel.tre_count;

	ret = ipa_channel_trans_init(bam, channel_id);
	if (ret)
		goto err_dma_chan_free;

	if (data->toward_ipa) {
		bam_config.direction = DMA_MEM_TO_DEV;
		bam_config.dst_maxburst = channel->trans_tre_max;
	} else {
		bam_config.direction = DMA_DEV_TO_MEM;
		bam_config.src_maxburst = channel->trans_tre_max;
	}

	bam_config.peripheral_config = &ipa_bam_config;
	bam_config.peripheral_size = sizeof(ipa_bam_config);

	ret = dmaengine_slave_config(channel->dma_chan, &bam_config);
	if (ret) {
		dev_err(bam->dev, "error %d configuring BAM channel %s\n",
			ret, data->channel_name);
		goto err_trans_exit;
	}

	if (command) {
		tre_max = ipa_channel_tre_max(bam, channel_id);

		ret = ipa_cmd_pool_init(channel, tre_max);
		if (ret)
			goto err_trans_exit;
	}

	return 0;

err_trans_exit:
	ipa_channel_trans_exit(channel);
err_dma_chan_free:
	dma_release_channel(channel->dma_chan);
err_clear_bam:
	channel->dma_chan = NULL;
	channel->dma_subsys = NULL;	/* Mark it not (fully) initialized */

	return ret;
}

/* Inverse of bam_channel_init_one() */
static void bam_channel_exit_one(struct ipa_channel *channel)
{
	if (!channel->dma_subsys)
		return;

	/* Terminate and release before freeing the pools: termination
	 * drains queued descriptors and - through device_synchronize -
	 * waits for completion callbacks, so nothing can touch the
	 * pools afterwards.
	 */
	dmaengine_terminate_sync(channel->dma_chan);
	dma_release_channel(channel->dma_chan);
	channel->dma_chan = NULL;

	if (channel->command)
		ipa_cmd_pool_exit(channel);

	ipa_channel_trans_exit(channel);
	channel->dma_subsys = NULL;
}

/* Get channels from BAM_DMA */
static int bam_channel_init(struct ipa_dma *bam, u32 count,
			    const struct ipa_gsi_endpoint_data *data)
{
	int ret = 0;
	u32 i;

	for (i = 0; i < count; ++i) {
		bool command = i == IPA_ENDPOINT_AP_COMMAND_TX;

		if (ipa_gsi_endpoint_data_empty(&data[i]) ||
		    data[i].ee_id == GSI_EE_MODEM)
			continue;

		ret = bam_channel_init_one(bam, &data[i], command);
		if (ret)
			goto err_unwind;
	}

	return ret;

err_unwind:
	while (i--) {
		if (ipa_gsi_endpoint_data_empty(&data[i]) ||
		    data[i].ee_id == GSI_EE_MODEM)
			continue;

		bam_channel_exit_one(&bam->channel[data[i].channel_id]);
	}

	return ret;
}

/* Inverse of bam_channel_init() */
static void bam_channel_exit(struct ipa_dma *bam)
{
	u32 channel_id = BAM_CHANNEL_COUNT_MAX - 1;

	do
		bam_channel_exit_one(&bam->channel[channel_id]);
	while (channel_id--);
}

/* Inverse of bam_init() */
static void bam_exit(struct ipa_dma *bam)
{
	mutex_destroy(&bam->mutex);
	bam_channel_exit(bam);
	free_netdev(bam->dummy_dev);
}

/* Setup function for a single channel */
static void bam_channel_setup_one(struct ipa_dma *bam, u32 channel_id)
{
	struct ipa_channel *channel = &bam->channel[channel_id];

	if (!channel->dma_subsys)
		return;		/* Ignore uninitialized channels */

	if (channel->toward_ipa)
		netif_napi_add_tx(bam->dummy_dev, &channel->napi,
				  bam_channel_poll);
	else
		netif_napi_add(bam->dummy_dev, &channel->napi,
			       bam_channel_poll);
}

static void bam_channel_teardown_one(struct ipa_dma *bam, u32 channel_id)
{
	struct ipa_channel *channel = &bam->channel[channel_id];
	struct ipa_trans *trans;

	if (!channel->dma_subsys)
		return;		/* Ignore uninitialized channels */

	/* Only disable NAPI if it is currently enabled.  In this kernel
	 * napi_disable() waits for the SCHED/NPSVC state bits to clear,
	 * which only napi_enable() (or a completing poll) does; calling it
	 * on a NAPI that was never enabled (fresh, SCHED/NPSVC still set by
	 * netif_napi_add()) or is already disabled would spin forever and
	 * hang ipa_remove() at shutdown.  Channels normally reach teardown
	 * already stopped (bam_channel_stop() cleared napi_enabled) or never
	 * started, so the disable is skipped; the drain loop below is still
	 * safe because a NAPI that is not enabled cannot be running.
	 */
	if (channel->napi_enabled) {
		napi_disable(&channel->napi);
		channel->napi_enabled = false;
	}

	/* Retire anything left over (e.g. transactions cancelled by a reset)
	 * before the pool goes away.  NAPI is disabled, so the normal retire
	 * path will not run again, and ipa_channel_trans_exit() frees the
	 * pool without draining individual transactions - their pages and
	 * DMA mappings would leak.  Replenish is already disabled by this
	 * point, so the RX completion path will not repost buffers here.
	 */
	while ((trans = bam_channel_poll_one(channel)))
		ipa_trans_complete(trans);

	netif_napi_del(&channel->napi);
}

/* Setup function for channels */
static int bam_channel_setup(struct ipa_dma *bam)
{
	u32 channel_id = 0;

	mutex_lock(&bam->mutex);

	do
		bam_channel_setup_one(bam, channel_id);
	while (++channel_id < BAM_CHANNEL_COUNT_MAX);

	mutex_unlock(&bam->mutex);

	return 0;
}

/* Inverse of bam_channel_setup() */
static void bam_channel_teardown(struct ipa_dma *bam)
{
	u32 channel_id;

	mutex_lock(&bam->mutex);

	channel_id = BAM_CHANNEL_COUNT_MAX;
	while (channel_id--)
		bam_channel_teardown_one(bam, channel_id);

	mutex_unlock(&bam->mutex);
}

static void bam_channel_trans_cancel(struct ipa_dma *bam,
				     struct ipa_channel *channel);

static void bam_poll_work(struct work_struct *work)
{
	struct ipa_dma *bam = container_of(to_delayed_work(work),
					   struct ipa_dma, poll_work);
	u32 channel_id;

	for (channel_id = 0; channel_id < bam->channel_count; channel_id++) {
		struct ipa_channel *channel = &bam->channel[channel_id];

		if (!channel->dma_chan)
			continue;

		/* A commit failed on this channel (flagged from
		 * softirq): terminate and retire in-flight transactions
		 * as cancelled.  Must run in process context -
		 * terminating may sleep, and the cancel takes the
		 * mutex.
		 */
		/* Skip recovery while stopping/suspending: stop,
		 * suspend and reset own the counters then, and
		 * terminating here would race them (and reset a
		 * paused pipe).  Acquire pairs with the release
		 * store in bam_trans_commit().
		 */
		if (smp_load_acquire(&channel->err_pending) &&
		    !smp_load_acquire(&channel->stopping) &&
		    !smp_load_acquire(&channel->suspending)) {
			/* Block new commits while terminating/cancelling,
			 * so producers cannot allocate or populate
			 * transactions underneath the recovery.
			 */
			smp_store_release(&channel->stopping, true);
			/* Best-effort: the pipe may still be active in
			 * the IPA engine, and bam_dma_terminate_all()'s
			 * contract asks callers to quiesce it first (a
			 * pipe reset under an active engine risks a
			 * fatal BAM error or corruption).  Quiescing IPA
			 * from here would mean tearing down the channel
			 * and netdev; the descriptors are orphaned by
			 * the failed commit anyway, so reclaiming them
			 * is the lesser risk.
			 */
			dmaengine_terminate_sync(channel->dma_chan);
			bam_channel_trans_cancel(bam, channel);
			/* Clear only once cleanup is done: the commit path
			 * bails while this is set, so it must stay set until
			 * the orphaned descriptors are terminated and the
			 * transactions cancelled.
			 */
			smp_store_release(&channel->err_pending, false);
			smp_store_release(&channel->stopping, false);
		}

		/* Skip stopped/suspended channels: polling them every
		 * 2 ms keeps BAM runtime PM awake (posted RX buffers
		 * never take the idle early return), and their
		 * completions are handled on restart.
		 */
		if (!smp_load_acquire(&channel->stopping) &&
		    !smp_load_acquire(&channel->suspending))
			bam_dma_poll(channel->dma_chan);
	}

	/* Re-arm under the mutex: suspend/teardown set poll_disabled
	 * under the mutex before cancelling, so a racing arming cannot
	 * survive the cancel.
	 */
	mutex_lock(&bam->mutex);
	if (!bam->poll_disabled)
		schedule_delayed_work(&bam->poll_work,
				      msecs_to_jiffies(BAM_POLL_MS));
	mutex_unlock(&bam->mutex);
}

static int bam_setup(struct ipa_dma *bam)
{
	int ret = bam_channel_setup(bam);

	if (ret)
		return ret;

	/* Clear a poll_disabled left by a previous teardown, and
	 * re-enable the work queue disabled there, so a setup retry
	 * after a failed ipa_setup() can poll again.
	 */
	/* enable_delayed_work() on a work that was never disabled
	 * underflows the disable count; only re-enable if a
	 * previous teardown/suspend actually disabled it.
	 */
	bool was_disabled;

	mutex_lock(&bam->mutex);
	was_disabled = bam->poll_disabled;
	bam->poll_disabled = false;
	mutex_unlock(&bam->mutex);
	if (was_disabled)
		enable_delayed_work(&bam->poll_work);

	schedule_delayed_work(&bam->poll_work, msecs_to_jiffies(BAM_POLL_MS));

	return 0;
}

static void bam_teardown(struct ipa_dma *bam)
{
	mutex_lock(&bam->mutex);
	bam->poll_disabled = true;
	mutex_unlock(&bam->mutex);

	disable_delayed_work_sync(&bam->poll_work);
	cancel_delayed_work_sync(&bam->poll_work);
	bam_channel_teardown(bam);
}

static u32 bam_channel_tre_max(struct ipa_dma *bam, u32 channel_id)
{
	struct ipa_channel *channel = &bam->channel[channel_id];

	/* Hardware limit is channel->tre_count - 1 */
	return channel->tre_count - (channel->trans_tre_max - 1);
}

static int bam_channel_start(struct ipa_dma *bam, u32 channel_id)
{
	struct ipa_channel *channel = &bam->channel[channel_id];
	int ret;

	/* Enable NAPI before resuming: completions retire through it, and
	 * bam_channel_stop() disables it again on the way down.
	 */
	napi_enable(&channel->napi);
	channel->napi_enabled = true;

	/* Channel stop pauses the DMA channel; restart it here.
	 * Resuming a channel that is not paused is harmless.
	 */
	ret = dmaengine_resume(channel->dma_chan);
	if (ret) {
		napi_disable(&channel->napi);
		channel->napi_enabled = false;
		return ret;
	}

	/* The channel is usable again: admit new commits. */
	smp_store_release(&channel->stopping, false);

	/* Re-wake NAPI: completions that finished while NAPI was
	 * disabled scheduled it as a no-op, so without this the
	 * transactions would stay unretired and RX replenishment
	 * would stall.
	 */
	napi_schedule(&channel->napi);

	return 0;
}

/* Wait for transaction activity on a channel to complete.  The wait is
 * bounded; the caller terminates the channel if the modem is gone.
 * Return -ETIMEDOUT if the wait expires: the suspend path must fail
 * rather than let the caller power down with DMA still in flight; the
 * stop path only warns (it pauses the channel regardless, and the
 * cleanup retires whatever is left).
 */
static int bam_channel_trans_quiesce(struct ipa_channel *channel)
{
	struct ipa_trans_info *trans_info = &channel->trans_info;
	struct ipa_trans *trans;
	u16 trans_id;
	int ret = 0;

	/* TX and command channels retire in order: waiting for the last
	 * un-retired transaction covers everything before it (all
	 * issued by this point).  RX channels are different: posted
	 * buffers complete only when the peer sends data, so an idle RX
	 * channel must wait only for completed-but-unretired
	 * transactions.
	 */
	/* Acquire loads in order (free_id, pending_id, polled_id), paired
	 * with the release stores in ipa_channel_trans_alloc(),
	 * ipa_trans_move_complete() and ipa_trans_free(), so the three
	 * counters are observed consistently.
	 */
	{
		u32 free_id = smp_load_acquire(&trans_info->free_id);
		u32 pending_id = smp_load_acquire(&trans_info->pending_id);
		u32 polled_id = smp_load_acquire(&trans_info->polled_id);
		u32 hi, lo;

		if (channel->toward_ipa && pending_id != free_id) {
			/* The last allocated/committed/pending transaction
			 * precedes the first free one.
			 */
			hi = free_id - 1;
			lo = pending_id;
		} else if (polled_id != pending_id) {
			/* Nothing pending: still wait for anything completed but
			 * not yet retired, as gsi_channel_trans_last() does.
			 */
			hi = pending_id - 1;
			lo = polled_id;
		} else {
			return 0;
		}

		for (trans_id = hi; ; trans_id--) {
			/* Take a reference for the caller's wait, unless the
			 * transaction was concurrently retired and released
			 * (a timed-out commit_wait() can leave one in flight);
			 * inc_not_zero avoids resurrecting it and
			 * double-freeing its TREs.  Scan backwards past
			 * freed-unused slots for an earlier live one.
			 */
			trans = &trans_info->trans[trans_id % channel->tre_count];
			if (refcount_inc_not_zero(&trans->refcount))
				break;
			if (trans_id == lo)
				return 0;
		}
	}

	if (!wait_for_completion_timeout(&trans->completion,
					 msecs_to_jiffies(1000))) {
		dev_warn(channel->dma_subsys->dev,
			 "channel %u transaction %u not completed\n",
			 trans->channel_id, trans_id);
		ret = -ETIMEDOUT;
	}

	ipa_trans_free(trans);

	return ret;
}

/* Retire all of a channel's transactions as cancelled.  Batching-
 * committed transactions were never issued; mark them pending so
 * cancel_pending() covers them too.  No completion callbacks will run
 * for any of them (descriptors terminated or never issued).
 */
static void bam_channel_trans_cancel(struct ipa_dma *bam,
				     struct ipa_channel *channel)
{
	struct ipa_trans_info *trans_info = &channel->trans_info;

	if (trans_info->committed_id != trans_info->free_id) {
		struct ipa_trans *trans;

		trans = &trans_info->trans[(trans_info->free_id - 1) %
					   channel->tre_count];

		/* A slot only allocated (used_count == 0) is still
		 * owned by its producer; do not advance committed_id
		 * past it here.
		 */
		if (!trans->used_count)
			goto cancel_pending;
		/* A batched transaction was never reported queued; account for
		 * it so retiring it does not report completions the network
		 * stack never saw queued (BQL underflow).
		 */
		if (channel->toward_ipa)
			gsi_trans_tx_queued(trans);

		ipa_trans_move_pending(trans);
	}
cancel_pending:
	mutex_lock(&bam->mutex);
	ipa_channel_trans_cancel_pending(channel);
	mutex_unlock(&bam->mutex);
}

/* Issue transactions committed for batching (not yet in hardware) so a
 * following quiesce can wait for them.  The cancel path mirrors this
 * but retires the transaction instead of issuing it.
 */
static void bam_channel_flush_batched(struct ipa_channel *channel)
{
	struct ipa_trans_info *trans_info = &channel->trans_info;
	struct ipa_trans *trans;

	if (trans_info->committed_id == trans_info->free_id)
		return;

	trans = &trans_info->trans[(trans_info->free_id - 1) %
				   channel->tre_count];

	/* Do not sweep a slot that is only allocated (used_count == 0,
	 * mapping/commit still in progress) or an err_pending
	 * channel's orphaned partial descriptors into hardware:
	 * advancing committed_id past it would corrupt the ring
	 * counters when the producer later frees it as unused.
	 */
	if (!trans->used_count || smp_load_acquire(&channel->err_pending))
		return;

	if (channel->toward_ipa)
		gsi_trans_tx_queued(trans);

	ipa_trans_move_pending(trans);
	dma_async_issue_pending(channel->dma_chan);
}

static int bam_channel_stop(struct ipa_dma *bam, u32 channel_id)
{
	struct ipa_channel *channel = &bam->channel[channel_id];
	int ret;

	/* Block new commits before touching the counters: a racing commit
	 * would otherwise advance committed_id concurrently with the flush
	 * below (a non-atomic update).  Cleared by bam_channel_start().
	 */
	smp_store_release(&channel->stopping, true);

	bam_channel_flush_batched(channel);

	/* Drain, then pause.  Pausing (rather than terminating) keeps
	 * posted RX descriptors alive across an interface down/up
	 * cycle - no transaction, DMA mapping, or TRE credit leaks -
	 * and bam_channel_start() resumes the pipe.
	 */
	bam_channel_trans_quiesce(channel);

	/* Drain the completion tasklet before disabling NAPI, so a
	 * callback scheduled just before pause does not lose its
	 * wakeup.
	 */
	dmaengine_synchronize(channel->dma_chan);

	ret = dmaengine_pause(channel->dma_chan);

	/* Stop NAPI before returning: the caller may clear endpoint->netdev
	 * and free the netdev right afterwards, and a NAPI run racing that
	 * would touch the freed netdev in ipa_endpoint_skb_build().  GSI
	 * disables NAPI in its stop as well.  Only disable it if it is
	 * actually enabled: on this kernel napi_disable() spins forever on a
	 * NAPI that is not enabled (see bam_channel_teardown_one()).
	 */
	if (channel->napi_enabled) {
		napi_disable(&channel->napi);
		channel->napi_enabled = false;
	}

	return ret;
}

static void bam_channel_reset(struct ipa_dma *bam, u32 channel_id, bool doorbell)
{
	struct ipa_channel *channel = &bam->channel[channel_id];

	dmaengine_terminate_sync(channel->dma_chan);

	/* A prior stop disabled NAPI, so cancel_pending()'s
	 * napi_schedule() would be a no-op and cancelled transactions
	 * would leak.  Re-enable NAPI just to drain them.
	 */
	if (!channel->napi_enabled)
		napi_enable(&channel->napi);
	bam_channel_trans_cancel(bam, channel);
	if (!channel->napi_enabled) {
		napi_synchronize(&channel->napi);
		napi_disable(&channel->napi);
	}
}

static int bam_channel_suspend(struct ipa_dma *bam, u32 channel_id)
{
	struct ipa_channel *channel = &bam->channel[channel_id];
	int ret;

	/* Block new commits before touching the counters, exactly as
	 * bam_channel_stop() does: a racing commit would otherwise
	 * advance committed_id concurrently with the flush below (a
	 * non-atomic update).  Cleared by bam_channel_resume().
	 */
	smp_store_release(&channel->suspending, true);

	/* Issue transactions committed for batching (not yet in hardware)
	 * so the quiesce below can wait for them, exactly as
	 * bam_channel_stop() does.
	 */
	bam_channel_flush_batched(channel);

	/* Drain, pause, then wait for NAPI: after ipa_power_disable()
	 * turns the IPA clocks off, no code may write to the IPA or BAM
	 * registers or hand packets to the endpoint layer.  A quiesce
	 * timeout means DMA may still be in flight: fail the suspend so
	 * the caller undoes the partial suspend and keeps the device
	 * powered instead of gating the clocks.
	 */
	ret = bam_channel_trans_quiesce(channel);
	if (ret)
		return ret;

	ret = dmaengine_pause(channel->dma_chan);

	/* Drain completion tasklets before synchronizing NAPI, so a
	 * callback scheduled after napi_synchronize() cannot run
	 * after power-off.
	 */
	dmaengine_synchronize(channel->dma_chan);

	/* Wait for NAPI to finish before the clocks go away.  Only synchronize
	 * a NAPI that is actually enabled: on this kernel napi_synchronize()
	 * spins forever on a NAPI that was never enabled or is already
	 * disabled (it waits for SCHED to clear, which only a completing poll
	 * does).  This endpoint is enabled here, so NAPI is enabled and the
	 * synchronize is real; the guard is a backstop against the endless
	 * -boot hazard class.
	 */
	if (channel->napi_enabled)
		napi_synchronize(&channel->napi);

	return ret;
}

static int bam_channel_resume(struct ipa_dma *bam, u32 channel_id)
{
	struct ipa_channel *channel = &bam->channel[channel_id];

	/* The channel is usable again: admit new commits (pairs with the
	 * gate bam_channel_suspend() sets).  A channel that was stopped
	 * rather than suspended still has stopping set, so its commits
	 * stay gated until bam_channel_start().
	 */
	smp_store_release(&channel->suspending, false);

	return dmaengine_resume(channel->dma_chan);
}

static void bam_suspend(struct ipa_dma *bam)
{
	u32 channel_id;

	/* Stop polling: the clock and power are going away; retiring
	 * descriptors after the clocks are off would hand transactions
	 * to the endpoint layer.
	 */
	mutex_lock(&bam->mutex);
	bam->poll_disabled = true;
	mutex_unlock(&bam->mutex);

	/* Disable before cancelling, so a commit failure racing
	 * cancel_delayed_work_sync() cannot re-arm poll_work
	 * after power-off.
	 */
	disable_delayed_work_sync(&bam->poll_work);
	cancel_delayed_work_sync(&bam->poll_work);

	/* Wait for any NAPI the final poll scheduled to finish before the
	 * clocks go away; a NAPI run after ipa_power_disable() would touch
	 * unclocked registers and hand packets to the endpoint layer.
	 */
	for (channel_id = 0; channel_id < bam->channel_count; channel_id++) {
		struct ipa_channel *channel = &bam->channel[channel_id];

		if (channel->dma_subsys && channel->napi_enabled) {
			/* Drain completion tasklets first: they schedule
			 * NAPI asynchronously, so napi_synchronize()
			 * alone can return before the wakeup lands.
			 */
			dmaengine_synchronize(channel->dma_chan);
			napi_synchronize(&channel->napi);
		}
	}
}

static void bam_resume(struct ipa_dma *bam)
{
	bool was_disabled;

	mutex_lock(&bam->mutex);
	was_disabled = bam->poll_disabled;
	bam->poll_disabled = false;
	mutex_unlock(&bam->mutex);
	if (was_disabled)
		enable_delayed_work(&bam->poll_work);

	schedule_delayed_work(&bam->poll_work, msecs_to_jiffies(BAM_POLL_MS));
}

static void bam_trans_callback(void *arg)
{
	struct ipa_trans *trans = arg;
	struct ipa_channel *channel =
		&trans->dma_subsys->channel[trans->channel_id];

	/* The transaction's DMA data is final; let NAPI retire it
	 * (see bam_channel_update()).
	 */
	smp_store_release(&trans->dma_done, true);
	napi_schedule(&channel->napi);
}

/* RX: subtract the DMA residue (bytes not received) from trans->len;
 * on failure the residue is undefined, so mark cancelled and let the
 * endpoint layer drop the uninitialized buffer.
 */
static void bam_rx_result_callback(void *arg,
				   const struct dmaengine_result *result)
{
	struct ipa_trans *trans = arg;

	if (result->result == DMA_TRANS_NOERROR)
		trans->len -= result->residue;
	else
		smp_store_release(&trans->cancelled, true);
}

/* RX, last descriptor: account for the residue and mark the DMA data
 * final (intermediate descriptors complete first, so trans->len is
 * final here); let NAPI retire it.
 */
static void bam_rx_last_result_callback(void *arg,
					const struct dmaengine_result *result)
{
	struct ipa_trans *trans = arg;
	struct ipa_channel *channel =
		&trans->dma_subsys->channel[trans->channel_id];

	/* Hold a reference across the stores below.  NAPI can retire and
	 * free this transaction as soon as cancelled is set and recycle the
	 * slot, so the dma_done store could otherwise land in a freshly
	 * allocated transaction.  inc_not_zero: the transaction may already
	 * be gone (cancelled and retired without a callback running).
	 */
	if (!refcount_inc_not_zero(&trans->refcount))
		return;

	bam_rx_result_callback(arg, result);
	/* Pair with the acquire loads in bam_channel_update() */
	smp_store_release(&trans->dma_done, true);
	napi_schedule(&channel->napi);

	ipa_trans_free(trans);
}

static void bam_trans_commit(struct ipa_trans *trans, bool ring_db)
{
	struct ipa_channel *channel =
		&trans->dma_subsys->channel[trans->channel_id];
	enum ipa_cmd_opcode opcode = IPA_CMD_NONE;
	enum dma_transfer_direction direction;
	struct scatterlist *sg;
	u32 byte_count = 0;
	u8 *cmd_opcode;
	u32 i;

	if (channel->toward_ipa)
		direction = DMA_MEM_TO_DEV;
	else
		direction = DMA_DEV_TO_MEM;

	/* Do not queue more descriptors while the channel is being stopped
	 * or suspended, or after a commit failed and cleanup is pending:
	 * they would be issued alongside the orphaned/cancelled ones, or
	 * race the stop's counter updates.  The caller's transaction never
	 * reaches hardware, so mark it cancelled: whichever cleanup runs
	 * (the stop/suspend flush or the cancel path) then retires it
	 * without waiting for a completion that will never come, and no
	 * quiesce is stalled on it.  Nothing was accounted, so retiring it
	 * reports nothing to the network stack; retirement frees its
	 * mapping, TREs and skb.
	 */
	if (smp_load_acquire(&channel->stopping) ||
	    smp_load_acquire(&channel->suspending) ||
	    smp_load_acquire(&channel->err_pending)) {
		/* Make the transaction visible to bam_channel_update()
		 * (pending_id != committed_id) and wake NAPI, or it
		 * would stay stranded: update() stops at
		 * pending_id == committed_id and flush/cancel only
		 * issue/schedule for pending transactions.
		 */
		smp_store_release(&trans->cancelled, true);
		ipa_trans_move_pending(trans);
		napi_schedule(&channel->napi);
		return;
	}

	/* A command channel's transaction supplies a command opcode in the
	 * transfer length field, and requires the immediate command flag.
	 */
	cmd_opcode = channel->command ? &trans->cmd_opcode[0] : NULL;

	/* Command channels are issued one command at a time below, so a
	 * transaction can complete before the loop submits its last
	 * descriptor.  Account for it and mark it pending first, so a
	 * completion is never observed before the counters cover it.
	 */
	if (channel->command) {
		struct scatterlist *s;
		u32 cmd_byte_count = 0;

		for_each_sg(trans->sgl, s, trans->used_count, i)
			cmd_byte_count += sg_dma_len(s);

		trans->len = cmd_byte_count;
		if (channel->toward_ipa) {
			gsi_trans_tx_committed(trans);
			gsi_trans_tx_queued(trans);
		}

		ipa_trans_move_pending(trans);
	}

	/* RX: publish the full buffer length before submitting any
	 * descriptor.  Each completion callback subtracts the DMA residue
	 * from trans->len, so it must not observe len == 0 (which would
	 * underflow) nor have the length overwritten by a store racing a
	 * fast completion.
	 */
	if (direction == DMA_DEV_TO_MEM) {
		struct scatterlist *s;
		u32 rx_len = 0;

		for_each_sg(trans->sgl, s, trans->used_count, i)
			rx_len += sg_dma_len(s);

		trans->len = rx_len;
	}

	for_each_sg(trans->sgl, sg, trans->used_count, i) {
		bool last_tre = i == trans->used_count - 1;
		dma_addr_t addr = sg_dma_address(sg);
		u32 len = sg_dma_len(sg);
		unsigned long dma_flags = 0;
		struct dma_async_tx_descriptor *desc;

		if (upper_32_bits(addr))
			dev_err_ratelimited(trans->dma_subsys->dev,
					    "BAM address 0x%llx exceeds 32 bits (channel %u)\n",
					    (u64)addr, trans->channel_id);

		byte_count += len;
		if (cmd_opcode)
			opcode = *cmd_opcode++;

		if (opcode != IPA_CMD_NONE) {
			len = opcode;
			dma_flags |= BAM_DMA_PREP_IMM_CMD;
		}

		/* Immediate commands are each a complete BAM transfer (never
		 * batched), so mark every command descriptor end-of-transfer;
		 * only the last one carries the callback.
		 */
		if (last_tre || channel->command)
			dma_flags |= DMA_PREP_INTERRUPT;

		desc = dmaengine_prep_slave_single(channel->dma_chan, addr, len,
						   direction, dma_flags);
		if (!desc) {
			dev_err_ratelimited(trans->dma_subsys->dev,
					    "BAM prep failed: channel %u, %u bytes, flags 0x%lx\n",
					    trans->channel_id, len, dma_flags);
			goto err;
		}

		if (direction == DMA_DEV_TO_MEM) {
			/* RX: the result callbacks account for the residue */
			desc->callback_result = last_tre ?
				bam_rx_last_result_callback :
				bam_rx_result_callback;
			desc->callback_param = trans;
		} else if (last_tre) {
			desc->callback = bam_trans_callback;
			desc->callback_param = trans;
		}

		desc->cookie = dmaengine_submit(desc);
		if (dma_submit_error(desc->cookie)) {
			dev_err_ratelimited(trans->dma_subsys->dev,
					    "BAM submit failed: channel %u, error %d\n",
					    trans->channel_id, desc->cookie);
			goto err;
		}

		if (last_tre)
			trans->cookie = desc->cookie;

		/* Ring the command channel for every immediate command. */
		if (channel->command)
			dma_async_issue_pending(channel->dma_chan);
	}

	/* TX: trans->len is the bytes submitted; account for it (BQL).
	 * RX: trans->len was set to the full buffer before submitting and
	 * the completion callbacks subtract the DMA residue, so it ends up
	 * as the bytes received - leave it alone here.  Command channels
	 * were accounted for above.
	 */
	if (!channel->command && channel->toward_ipa) {
		trans->len = byte_count;
		gsi_trans_tx_committed(trans);
	}

	/* Mark pending and issue the queued descriptors.  Like the GSI
	 * transport, batching-committed transactions are issued with the
	 * batch's last transaction or when TRE credits run out.
	 */
	if (!channel->command &&
	    (ring_db || !atomic_read(&channel->trans_info.tre_avail))) {
		if (channel->toward_ipa)
			gsi_trans_tx_queued(trans);

		ipa_trans_move_pending(trans);
		dma_async_issue_pending(channel->dma_chan);
	}

	return;

err:
	/* Descriptors submitted before the failure are orphaned.
	 * Cleanup (terminate + retire as cancelled) may sleep and takes
	 * the mutex, and a commit can fail in softirq, so flag the
	 * channel and let the polling work clean up; the transaction
	 * stays pending until then.  Do not arm the work if suspend or
	 * teardown already disabled it: it has been (or is being) cancelled,
	 * and arming it now could run it after the channels are gone.
	 */
	smp_store_release(&channel->err_pending, true);
	if (!READ_ONCE(channel->dma_subsys->poll_disabled))
		schedule_delayed_work(&channel->dma_subsys->poll_work, 0);
}

/* BAM transport operations */
static const struct ipa_dma_ops bam_dma_ops = {
	.setup			= bam_setup,
	.teardown		= bam_teardown,
	.exit			= bam_exit,
	.suspend		= bam_suspend,
	.resume			= bam_resume,
	.channel_tre_max	= bam_channel_tre_max,
	.channel_start		= bam_channel_start,
	.channel_stop		= bam_channel_stop,
	.channel_reset		= bam_channel_reset,
	.channel_suspend	= bam_channel_suspend,
	.channel_resume	= bam_channel_resume,
	.channel_update		= bam_channel_update,
	.trans_commit		= bam_trans_commit,
};

/* Initialize the BAM DMA channels.
 * Actual hardware initialization is handled by the BAM_DMA driver.
 */
int bam_init(struct ipa_dma *bam, struct platform_device *pdev,
	     enum ipa_version version, u32 count,
	     const struct ipa_gsi_endpoint_data *data)
{
	struct device *dev = &pdev->dev;
	int ret;

	bam->dev = dev;
	bam->version = version;
	bam->channel_count = BAM_CHANNEL_COUNT_MAX;

	/* Assign the ops first: bam_channel_init() below dispatches
	 * through them (via ipa_channel_trans_init()).
	 */
	bam->ops = &bam_dma_ops;

	/* Dummy netdev for the channel NAPI contexts. */
	bam->dummy_dev = alloc_netdev_dummy(0);
	if (!bam->dummy_dev)
		return -ENOMEM;

	ret = bam_channel_init(bam, count, data);
	if (ret)
		goto err_free_netdev;

	/* The IPA-specific config is applied per channel by
	 * bam_channel_init_one() via dmaengine_slave_config().
	 */
	mutex_init(&bam->mutex);
	INIT_DELAYED_WORK(&bam->poll_work, bam_poll_work);

	return 0;

err_free_netdev:
	free_netdev(bam->dummy_dev);

	return ret;
}
