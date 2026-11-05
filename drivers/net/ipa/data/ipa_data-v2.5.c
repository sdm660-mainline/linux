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

/* IPA-resident memory region data for an SoC having IPA v2.5 */
static const struct ipa_mem ipa_mem_local_data_v2_5[] = {
	{
		.id		= IPA_MEM_UC_SHARED,
		.offset		= 0x0000,
		.size		= 0x0080,
		.canary_count	= 0,
	},
	{
		.id		= IPA_MEM_UC_INFO,
		.offset		= 0x0080,
		.size		= 0x0200,
		.canary_count	= 0,
	},
	{
		.id		= IPA_MEM_V4_FILTER,
		.offset		= 0x0288,
		.size		= 0x0058,
		.canary_count	= 2,
	},
	{
		.id		= IPA_MEM_V6_FILTER,
		.offset		= 0x02e8,
		.size		= 0x0058,
		.canary_count	= 2,
	},
	{
		.id		= IPA_MEM_V4_ROUTE,
		.offset		= 0x0348,
		.size		= 0x003c,
		.canary_count	= 2,
	},
	{
		.id		= IPA_MEM_V6_ROUTE,
		.offset		= 0x0388,
		.size		= 0x003c,
		.canary_count	= 1,
	},
	{
		.id		= IPA_MEM_MODEM_HEADER,
		.offset		= 0x03c8,
		.size		= 0x0140,
		.canary_count	= 1,
	},
	{
		.id		= IPA_MEM_MODEM_PROC_CTX,
		.offset		= 0x0510,
		.size		= 0x0200,
		.canary_count	= 2,
	},
	{
		.id		= IPA_MEM_AP_PROC_CTX,
		.offset		= 0x0710,
		.size		= 0x0200,
		.canary_count	= 0,
	},
	{
		.id		= IPA_MEM_MODEM,
		.offset		= 0x0914,
		.size		= 0x16a8,
		.canary_count	= 1,
	},
};

/* Memory configuration data for an SoC having IPA v2.5 */
static const struct ipa_mem_data ipa_mem_data_v2_5 = {
	.local_count	= ARRAY_SIZE(ipa_mem_local_data_v2_5),
	.local		= ipa_mem_local_data_v2_5,
	.smem_size	= 0x00002000,
};

/* Configuration data for an SoC having IPA v2.5 */
const struct ipa_data ipa_data_v2_5 = {
	.version		= IPA_VERSION_2_5,
	/* The vendor v2 stack applies this BCR value for all versions >= v2.5 */
	.backward_compat	= 0x1fff7f,
	/* The modem owns route entries 0..6, the AP owns 7..14.  This is
	 * IPA_MEM_v2_5_V4_MODEM_RT_INDEX_HI / V4_APPS_RT_INDEX_LO.
	 */
	.modem_route_count	= 7,
	.endpoint_count		= 9, /* IPA_ENDPOINT_MODEM_AP_RX + 1 */
	.endpoint_data		= ipa_gsi_endpoint_data_v2,
	.mem_data		= &ipa_mem_data_v2_5,
	.power_data		= &ipa_power_data_v2,
};

