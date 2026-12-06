/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Copyright (c) 2016-2017, The Linux Foundation. All rights reserved.
 */

#ifndef _QCOM_BAM_DMA_H
#define _QCOM_BAM_DMA_H

#include <asm/byteorder.h>
#include <linux/bits.h>
#include <linux/dmaengine.h>

struct dma_chan;
struct dma_device;

/*
 * BAM_CTRL workaround bits, for clients that configure a BAM instance at
 * runtime via bam_dma_set_config().
 */
#define BAM_DMA_CTRL_LOCAL_CLK_GATING	   (BIT(17) | BIT(18))
#define BAM_DMA_CTRL_CACHE_MISS_ERR_RESP	   BIT(19)
#define BAM_DMA_CTRL_MESS_ONLY_CANCEL_WB	   BIT(20)

/*
 * BAM_CNFG_BITS workaround bits, for clients that configure a BAM
 * instance at runtime via bam_dma_set_config().
 */
#define BAM_PIPE_CNFG		BIT(2)
#define BAM_FULL_PIPE		BIT(11)
#define BAM_NO_EXT_P_RST	BIT(12)
#define BAM_IBC_DISABLE		BIT(13)
#define BAM_SB_CLK_REQ		BIT(14)
#define BAM_PSM_CSW_REQ		BIT(15)
#define BAM_PSM_P_RES		BIT(16)
#define BAM_AU_P_RES		BIT(17)
#define BAM_SI_P_RES		BIT(18)
#define BAM_WB_P_RES		BIT(19)
#define BAM_WB_BLK_CSW		BIT(20)
#define BAM_WB_CSW_ACK_IDL	BIT(21)
#define BAM_WB_RETR_SVPNT	BIT(22)
#define BAM_WB_DSC_AVL_P_RST	BIT(23)
#define BAM_REG_P_EN		BIT(24)
#define BAM_PSM_P_HD_DATA	BIT(25)
#define BAM_AU_ACCUMED		BIT(26)
#define BAM_CMD_ENABLE		BIT(27)

#define BAM_CNFG_BITS_DEFAULT	(BAM_PIPE_CNFG |	\
				 BAM_NO_EXT_P_RST |	\
				 BAM_IBC_DISABLE |	\
				 BAM_SB_CLK_REQ |	\
				 BAM_PSM_CSW_REQ |	\
				 BAM_PSM_P_RES |	\
				 BAM_AU_P_RES |		\
				 BAM_SI_P_RES |		\
				 BAM_WB_P_RES |		\
				 BAM_WB_BLK_CSW |	\
				 BAM_WB_CSW_ACK_IDL |	\
				 BAM_WB_RETR_SVPNT |	\
				 BAM_WB_DSC_AVL_P_RST |	\
				 BAM_REG_P_EN |		\
				 BAM_PSM_P_HD_DATA |	\
				 BAM_AU_ACCUMED |	\
				 BAM_CMD_ENABLE)

/*
 * Runtime configuration for a BAM instance.  A DMA client that needs a
 * non-default hardware configuration fills this in and hands it to
 * bam_dma_set_config() before queuing transfers; the engine applies the
 * values as given and stays agnostic of which client it serves.  Fields
 * left at zero keep the engine or hardware defaults.
 */
struct bam_dma_config {
	u32 ctrl_clr;		/* BAM_DMA_CTRL_* workaround bits to clear */
	u32 cnfg_bits;		/* BAM_CNFG_BITS value (0 = engine default) */
	u32 desc_threshold;	/* BAM_DESC_CNT_TRSHLD (0 = engine default) */
	u32 event_threshold;	/* per-pipe BAM_P_EVNT_GEN_TRSHLD (0 = hw default) */
	bool rx_int_desc;	/* RX pipes use interrupt descriptors, not EOT */
};

#if IS_REACHABLE(CONFIG_QCOM_BAM_DMA)
void bam_dma_poll(struct dma_chan *chan);

int bam_dma_set_config(struct dma_device *dma_dev,
		       const struct bam_dma_config *config);
#else
/*
 * The engine is not built, or is a module that built-in code cannot
 * link against: provide stubs so that clients treating BAM as an
 * optional transport still compile and link.  A built-in client that
 * requires the engine at runtime must have CONFIG_QCOM_BAM_DMA=y;
 * otherwise the stubs report failure.
 */
static inline void bam_dma_poll(struct dma_chan *chan) { }

static inline int bam_dma_set_config(struct dma_device *dma_dev,
				     const struct bam_dma_config *config)
{
	return -EOPNOTSUPP;
}
#endif

/*
 * This data type corresponds to the native Command Element
 * supported by BAM DMA Engine.
 *
 * @cmd_and_addr - upper 8 bits command and lower 24 bits register address.
 * @data - For write command: content to be written into peripheral register.
 *	   For read command: lower 32 bits of destination address.
 * @mask - For write command: register write mask.
 *	   For read command on BAM v1.6.0+: upper 4 bits of destination address.
 *	   For read command on BAM < v1.6.0: ignored by hardware.
 *	   Setting to 0 ensures 32-bit addressing compatibility.
 * @reserved - for future usage.
 *
 */
struct bam_cmd_element {
	__le32 cmd_and_addr;
	__le32 data;
	__le32 mask;
	__le32 reserved;
};

/*
 * This enum indicates the command type in a command element
 */
enum bam_command_type {
	BAM_WRITE_COMMAND = 0,
	BAM_READ_COMMAND,
};

/*
 * prep_bam_ce_le32 - Wrapper function to prepare a single BAM command
 * element with the data already in le32 format.
 *
 * @bam_ce: bam command element
 * @addr: target address
 * @cmd: BAM command
 * @data: actual data for write and dest addr for read in le32
 *
 * For BAM v1.6.0+, the mask field behavior depends on command type:
 * - Write commands: mask = write mask (typically 0xffffffff)
 * - Read commands: mask = upper 4 bits of destination address (0 for 32-bit)
 */
static inline void
bam_prep_ce_le32(struct bam_cmd_element *bam_ce, u32 addr,
		 enum bam_command_type cmd, __le32 data)
{
	bam_ce->cmd_and_addr =
		cpu_to_le32((addr & 0xffffff) | ((cmd & 0xff) << 24));
	bam_ce->data = data;
	if (cmd == BAM_READ_COMMAND)
		bam_ce->mask = cpu_to_le32(0x0); /* 32-bit addressing */
	else
		bam_ce->mask = cpu_to_le32(0xffffffff); /* Write mask */
	bam_ce->reserved = 0;
}

/*
 * bam_prep_ce - Wrapper function to prepare a single BAM command element
 * with the data.
 *
 * @bam_ce: BAM command element
 * @addr: target address
 * @cmd: BAM command
 * @data: actual data for write and destination address for read
 */
static inline void
bam_prep_ce(struct bam_cmd_element *bam_ce, u32 addr,
	    enum bam_command_type cmd, u32 data)
{
	bam_prep_ce_le32(bam_ce, addr, cmd, cpu_to_le32(data));
}

/*
 * The BAM DMA engine, like the mxs DMA engine (see include/linux/dma/
 * mxs-dma.h), can pass control words to a peripheral instead of moving
 * data.  These control-word preparation flags are private to the bam_dma
 * driver: clients pass them to dmaengine_prep_slave_sg(), which forwards
 * them unchanged, and only the bam_dma driver interprets them.  They are
 * defined starting from DMA_PREP_VENDOR, the bit at which the generic API
 * reserves space for controller-specific preparation flags.
 */
#define BAM_DMA_PREP_CMD	DMA_PREP_VENDOR
#define BAM_DMA_PREP_IMM_CMD	(DMA_PREP_VENDOR << 1)
#endif
