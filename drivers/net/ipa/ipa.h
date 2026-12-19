/* SPDX-License-Identifier: GPL-2.0 */

/* Copyright (c) 2012-2018, The Linux Foundation. All rights reserved.
 * Copyright (C) 2018-2024 Linaro Ltd.
 */
#ifndef _IPA_H_
#define _IPA_H_

#include <linux/notifier.h>
#include <linux/types.h>

#include "ipa_dma.h"
#include "ipa_endpoint.h"
#include "ipa_mem.h"
#include "ipa_qmi.h"
#include "ipa_version.h"

struct net_device;

struct ipa_interrupt;
struct ipa_power;
struct ipa_smp2p;

/**
 * struct ipa - IPA information
 * @dma_subsys:		Embedded DMA subsystem structure
 * @version:		IPA hardware version
 * @dev:		IPA device pointer
 * @completion:		Used to signal pipeline clear transfer complete
 * @nb:			Notifier block used for remoteproc SSR
 * @notifier:		Remoteproc SSR notifier
 * @smp2p:		SMP2P information
 * @power:		IPA power information
 * @table_addr:		DMA address of filter/route table content
 * @table_virt:		Virtual address of filter/route table content
 * @filter_table_addr:	DMA address of IPA v2.x IPv4 filter table content
 * @filter_table_virt:	Virtual address of IPA v2.x IPv4 filter table content
 * @filter_table_size:	Size (bytes) of IPA v2.x IPv4 filter table content
 * @filter_table_addr_v6:	DMA address of IPA v2.x IPv6 filter table content
 * @filter_table_virt_v6:	Virtual address of IPA v2.x IPv6 filter table content
 * @filter_table_size_v6:	Size (bytes) of IPA v2.x IPv6 filter table content
 * @ap_filter_rule_addr:	DMA address of the AP's match-all filter rule
 * @ap_filter_rule_virt:	Virtual address of the AP's match-all filter rule
 * @modem_flt_rule_virt:	Filter rule sets installed for the AP's uplink
 *				pipe, indexed by IP version
 * @modem_flt_rule_addr:	DMA addresses of the filter rule sets, indexed
 *				by IP version
 * @modem_flt_rule_size:	Sizes (bytes) of the filter rule sets, indexed
 *				by IP version
 * @dl_flt_rule_virt:	Virtual address of the match-all rule for the
 *			modem's TX pipe
 * @dl_flt_rule_addr:	DMA address of the match-all rule for the modem's
 *			TX pipe
 * @dl_flt_rule_size:	Size (bytes) of the match-all rule for the modem's
 *			TX pipe
 * @wan_route_rule_addr:	DMA address of the route rule that delivers
 *				downlink traffic to the AP WAN pipe
 * @wan_route_rule_virt:	Virtual address of the route rule that delivers
 *				downlink traffic to the AP WAN pipe
 * @hdr_table_virt:	Virtual address of the QMAP header template table
 * @hdr_table_addr:	DMA address of the QMAP header template table
 * @hdr_table_size:	Size (bytes) of the QMAP header template table
 * @proc_ctx_virt:	Virtual address of the WAN route processing context
 * @proc_ctx_addr:	DMA address of the WAN route processing context
 * @proc_ctx_size:	Size (bytes) of the WAN route processing context
 * @route_table_addr:	DMA address of IPA v2.x route table content
 * @route_table_virt:	Virtual address of IPA v2.x route table content
 * @route_table_size:	Size (bytes) of IPA v2.x route table content
 * @ap_route_rule_addr:	DMA address of the AP's match-all route rule
 * @ap_route_rule_virt:	Virtual address of the AP's match-all route rule
 * @route_count:	Total number of entries in a routing table
 * @modem_route_count:	Number of modem entries in a routing table
 * @filter_count:	Maximum number of entries in a filter table
 * @interrupt:		IPA Interrupt information
 * @uc_powered:		true if power is active by proxy for microcontroller
 * @uc_loaded:		true after microcontroller has reported it's ready
 * @reg_virt:		Virtual address used for IPA register access
 * @regs:		IPA register definitions
 * @mem_addr:		DMA address of IPA-local memory space
 * @mem_virt:		Virtual address of IPA-local memory space
 * @mem_offset:		Offset from @mem_virt used for access to IPA memory
 * @mem_size:		Total size (bytes) of memory at @mem_virt
 * @mem_count:		Number of entries in the mem array
 * @mem:		Array of IPA-local memory region descriptors
 * @imem_iova:		I/O virtual address of IPA region in IMEM
 * @imem_size:		Size of IMEM region
 * @smem_iova:		I/O virtual address of IPA region in SMEM
 * @smem_size:		Size of SMEM region
 * @zero_addr:		DMA address of preallocated zero-filled memory
 * @zero_virt:		Virtual address of preallocated zero-filled memory
 * @zero_size:		Size (bytes) of preallocated zero-filled memory
 * @system_hdr_addr:	DMA address of the IPA v2.x system header table
 * @system_hdr_virt:	Virtual address of the IPA v2.x system header table
 * @system_hdr_size:	Size (bytes) of the IPA v2.x system header table
 * @system_window_pages:	Pages for the zeroed window mapped at the IPA
 *			v2.x system table range
 * @endpoint_count:	Number of defined bits in most bitmaps below
 * @available_count:	Number of defined bits in the available bitmap
 * @defined:		Bitmap of endpoints defined in config data
 * @available:		Bitmap of endpoints supported by hardware
 * @filtered:		Bitmap of endpoints that support filtering
 * @set_up:		Bitmap of endpoints that are set up for use
 * @enabled:		Bitmap of currently enabled endpoints
 * @modem_tx_count:	Number of defined modem TX endoints
 * @endpoint:		Array of endpoint information
 * @channel_map:	Mapping of GSI channel to IPA endpoint
 * @name_map:		Mapping of IPA endpoint name to IPA endpoint
 * @setup_complete:	Flag indicating whether setup stage has completed
 * @modem_state:	State of modem (stopped, running)
 * @modem_netdev:	Network device structure used for modem
 * @qmi:		QMI information
 * @cmd_lock:		Mutex serializing users of the IPA command TX channel;
 *			its transaction allocator and pools are not locked
 */
struct ipa {
	struct ipa_dma dma_subsys;
	enum ipa_version version;
	struct device *dev;
	struct completion completion;
	struct notifier_block nb;
	void *notifier;
	struct ipa_smp2p *smp2p;
	struct ipa_power *power;
	struct mutex cmd_lock;

	dma_addr_t table_addr;
	void *table_virt;
	/* Separate filter/route table content used on IPA v2.x */
	dma_addr_t filter_table_addr;
	void *filter_table_virt;
	size_t filter_table_size;
	dma_addr_t filter_table_addr_v6;
	void *filter_table_virt_v6;
	size_t filter_table_size_v6;
	dma_addr_t ap_filter_rule_addr;
	void *ap_filter_rule_virt;
	/* Rule sets installed for the AP's uplink pipe, indexed by IP version */
	void *modem_flt_rule_virt[2];
	dma_addr_t modem_flt_rule_addr[2];
	size_t modem_flt_rule_size[2];
	/* Match-all rule set for the modem's TX (downlink to AP) pipe */
	void *dl_flt_rule_virt;
	dma_addr_t dl_flt_rule_addr;
	size_t dl_flt_rule_size;
	dma_addr_t wan_route_rule_addr;
	void *wan_route_rule_virt;
	/* QMAP header template table and processing context used by the
	 * WAN route (IPA v2.x); armed during filter rule installation.
	 */
	void *hdr_table_virt;
	dma_addr_t hdr_table_addr;
	size_t hdr_table_size;
	void *proc_ctx_virt;
	dma_addr_t proc_ctx_addr;
	size_t proc_ctx_size;
	/* True once the tables above have been armed in hardware.  A
	 * commit failure leaves them allocated but unarmed, so a later
	 * installation re-issues the commands with the same buffers
	 * (which must not be freed: hardware may reference them).
	 */
	bool hdr_table_armed;
	dma_addr_t route_table_addr;
	void *route_table_virt;
	size_t route_table_size;
	dma_addr_t ap_route_rule_addr;
	void *ap_route_rule_virt;
	u32 route_count;
	u32 modem_route_count;
	u32 filter_count;

	struct ipa_interrupt *interrupt;
	bool uc_powered;
	bool uc_loaded;

	void __iomem *reg_virt;
	const struct regs *regs;

	dma_addr_t mem_addr;
	void *mem_virt;
	u32 mem_offset;
	u32 mem_size;
	u32 mem_count;
	const struct ipa_mem *mem;

	unsigned long imem_iova;
	size_t imem_size;

	unsigned long smem_iova;
	size_t smem_size;

	dma_addr_t zero_addr;
	void *zero_virt;
	size_t zero_size;

	/* System (DRAM) header table used by IPA v2.x */
	dma_addr_t system_hdr_addr;
	void *system_hdr_virt;
	size_t system_hdr_size;

	/* Zeroed window mapped at the v2.x system table range */
	struct page **system_window_pages;

	/* Bitmaps indicating endpoint state */
	u32 endpoint_count;
	u32 available_count;
	unsigned long *defined;		/* Defined in configuration data */
	unsigned long *available;	/* Supported by hardware */
	u64 filtered;			/* Support filtering (AP and modem) */
	unsigned long *set_up;
	unsigned long *enabled;

	u32 modem_tx_count;
	struct ipa_endpoint endpoint[IPA_ENDPOINT_MAX];
	struct ipa_endpoint *channel_map[GSI_CHANNEL_COUNT_MAX];
	struct ipa_endpoint *name_map[IPA_ENDPOINT_COUNT];

	bool setup_complete;

	atomic_t modem_state;		/* enum ipa_modem_state */
	struct net_device *modem_netdev;
	struct ipa_qmi qmi;
};

/**
 * ipa_setup() - Perform IPA setup
 * @ipa:		IPA pointer
 *
 * IPA initialization is broken into stages:  init; config; and setup.
 * (These have inverses exit, deconfig, and teardown.)
 *
 * Activities performed at the init stage can be done without requiring
 * any access to IPA hardware.  Activities performed at the config stage
 * require IPA power, because they involve access to IPA registers.
 * The setup stage is performed only after the GSI hardware is ready
 * (more on this below).  The setup stage allows the AP to perform
 * more complex initialization by issuing "immediate commands" using
 * a special interface to the IPA.
 *
 * This function, @ipa_setup(), starts the setup stage.
 *
 * In order for the GSI hardware to be functional it needs firmware to be
 * loaded (in addition to some other low-level initialization).  This early
 * GSI initialization can be done either by Trust Zone on the AP or by the
 * modem.
 *
 * If it's done by Trust Zone, the AP loads the GSI firmware and supplies
 * it to Trust Zone to verify and install.  When this completes, if
 * verification was successful, the GSI layer is ready and ipa_setup()
 * implements the setup phase of initialization.
 *
 * If the modem performs early GSI initialization, the AP needs to know
 * when this has occurred.  An SMP2P interrupt is used for this purpose,
 * and receipt of that interrupt triggers the call to ipa_setup().
 */
int ipa_setup(struct ipa *ipa);

#endif /* _IPA_H_ */
