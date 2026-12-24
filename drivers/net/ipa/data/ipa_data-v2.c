// SPDX-License-Identifier: GPL-2.0

/* Copyright (c) 2012-2018, The Linux Foundation. All rights reserved.
 * Copyright (C) 2019-2024 Linaro Ltd.
 */

#include <linux/array_size.h>
#include <linux/log2.h>

#include "../ipa_data.h"
#include "../ipa_endpoint.h"
#include "../ipa_mem.h"
#include "../ipa_version.h"

/* Shared IPA v2.x endpoint, interconnect, and power tables. */

/* Endpoint configuration for the IPA v2.x hardware. */
const struct ipa_gsi_endpoint_data ipa_gsi_endpoint_data_v2[] = {
	[IPA_ENDPOINT_AP_COMMAND_TX] = {
		.ee_id		= GSI_EE_AP,
		.channel_id	= 3,
		.endpoint_id	= 3,
		.channel_name	= "cmd_tx",
		.toward_ipa	= true,
		.channel = {
			.tre_count	= 256,
			.event_count	= 256,
			.tlv_count	= 20,
		},
		.endpoint = {
			.config = {
				.dma_mode	= true,
				.dma_endpoint	= IPA_ENDPOINT_AP_LAN_RX,
			},
		},
	},
	[IPA_ENDPOINT_AP_LAN_RX] = {
		.ee_id		= GSI_EE_AP,
		.channel_id	= 2,
		.endpoint_id	= 2,
		.channel_name	= "ap_lan_rx",
		.channel = {
			.tre_count	= 256,
			.event_count	= 256,
			.tlv_count	= 8,
		},
		.endpoint	= {
			.config	= {
				.aggregation	= true,
				.status_enable	= true,
				.rx = {
					.buffer_size	= 8192,
					.pad_align	= ilog2(sizeof(u32)),
					.aggr_time_limit = 500,
				},
			},
		},
	},
	[IPA_ENDPOINT_AP_MODEM_TX] = {
		.ee_id		= GSI_EE_AP,
		.channel_id	= 4,
		.endpoint_id	= 4,
		.channel_name	= "ap_modem_tx",
		.toward_ipa	= true,
		.channel = {
			.tre_count	= 256,
			.event_count	= 256,
			.tlv_count	= 8,
		},
		.endpoint	= {
			.config	= {
				.checksum	= false,
				.qmap		= true,
				.status_enable	= true,
				.tx = {
					/* v2.x firmware: status generation
					 * to the AP LAN consumer only.
					 * The vendor stack consumes these
					 * statuses as TX completions;
					 * this driver discards them
					 * harmlessly (its TX completion
					 * accounting runs through the
					 * channel event path instead).
					 */
					.status_endpoint =
						IPA_ENDPOINT_AP_LAN_RX,
				},
			},
		},
	},
	[IPA_ENDPOINT_AP_MODEM_RX] = {
		.ee_id		= GSI_EE_AP,
		.channel_id	= 5,
		.endpoint_id	= 5,
		.channel_name	= "ap_modem_rx",
		.toward_ipa	= false,
		.channel = {
			.tre_count	= 256,
			.event_count	= 256,
			.tlv_count	= 8,
		},
		.endpoint	= {
			.config = {
				.checksum	= false,
				.qmap		= true,
				.aggregation	= false,
				/* Parse the prepended statuses; this also
				 * recognizes tag-process (IPA_COOKIE) packets.
				 */
				.status_enable	= true,
				.rx = {
					/* Modem maximum aggregate (63 * 512). */
					.buffer_size	= 32768,
				},
			},
		},
	},
	[IPA_ENDPOINT_MODEM_LAN_TX] = {
		.ee_id		= GSI_EE_MODEM,
		.channel_id	= 6,
		.endpoint_id	= 6,
		.toward_ipa	= true,
	},
	[IPA_ENDPOINT_MODEM_COMMAND_TX] = {
		.ee_id		= GSI_EE_MODEM,
		.channel_id	= 7,
		.endpoint_id	= 7,
		.toward_ipa	= true,
	},
	[IPA_ENDPOINT_MODEM_LAN_RX] = {
		.ee_id		= GSI_EE_MODEM,
		.channel_id	= 8,
		.endpoint_id	= 8,
		.toward_ipa	= false,
	},
	[IPA_ENDPOINT_MODEM_AP_RX] = {
		.ee_id		= GSI_EE_MODEM,
		.channel_id	= 9,
		.endpoint_id	= 9,
		.toward_ipa	= false,
	},
};

/* Interconnect bandwidths are in 1000 byte/second units */
const struct ipa_interconnect_data ipa_interconnect_data_v2[] = {
	{
		.name			= "memory",
		.peak_bandwidth		= 1200000,	/* 1200 MBps */
		.average_bandwidth	= 100000,	/* 100 MBps */
	},
	{
		.name			= "imem",
		.peak_bandwidth		= 350000,	/* 350 MBps */
		.average_bandwidth	= 0,		/* unused */
	},
	{
		.name			= "config",
		.peak_bandwidth		= 40000,	/* 40 MBps */
		.average_bandwidth	= 0,		/* unused */
	},
};

/* Clock and interconnect configuration data for IPA v2.x */
const struct ipa_power_data ipa_power_data_v2 = {
	.core_clock_rate	= 200 * 1000 * 1000,	/* Hz */
	.interconnect_count	= ARRAY_SIZE(ipa_interconnect_data_v2),
	.interconnect_data	= ipa_interconnect_data_v2,
};

