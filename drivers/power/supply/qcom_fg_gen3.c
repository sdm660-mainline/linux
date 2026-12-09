// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2016-2020, The Linux Foundation. All rights reserved.
 * Copyright David Heidelberg.
 */

#include <linux/bitfield.h>
#include <linux/bitops.h>
#include <linux/completion.h>
#include <linux/debugfs.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/iio/consumer.h>
#include <linux/interrupt.h>
#include <linux/limits.h>
#include <linux/lockdep.h>
#include <linux/math64.h>
#include <linux/minmax.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/pm.h>
#include <linux/power_supply.h>
#include <linux/property.h>
#include <linux/regmap.h>
#include <linux/seq_file.h>
#include <linux/unaligned.h>
#include <linux/units.h>
#include <linux/workqueue.h>

#include <soc/qcom/qcom-spmi-pmic.h>

/* Common peripheral registers */
#define FG_PERPH_SUBTYPE			0x05
#define FG_SEC_ACCESS				0xD0
#define FG_SEC_ACCESS_MAGIC			0xA5
#define FG_SEC_ACCESS_THRESHOLD			0xB8

#define FG_SUBTYPE_BATT_SOC			0x10
#define FG_SUBTYPE_BATT_INFO			0x11
#define FG_SUBTYPE_MEM_IF			0x0D

/* FG_BATT_SOC registers (0x4000) */
#define BATT_SOC_MONOTONIC_SOC			0x09
#define BATT_SOC_INT_RT_STS			0x10
#define BATT_SOC_MSOC_EMPTY_BIT			BIT(5)

/* FG_BATT_INFO registers (0x4100) */
#define BATT_INFO_BATT_TEMP_STS			0x06
#define BATT_INFO_JEITA_TOO_HOT_BIT		BIT(7)
#define BATT_INFO_JEITA_HOT_BIT			BIT(6)
#define BATT_INFO_JEITA_COLD_BIT		BIT(5)
#define BATT_INFO_JEITA_TOO_COLD_BIT		BIT(4)

#define BATT_INFO_INT_RT_STS			0x10
#define BATT_INFO_BT_MISS_BIT			BIT(3)

#define BATT_INFO_BATT_TEMP_LSB			0x50
#define BATT_INFO_BATT_TEMP_MSB_MASK		GENMASK(2, 0)

#define BATT_INFO_THERM_C1			0x5C

#define BATT_INFO_JEITA_TOO_COLD		0x62
#define BATT_INFO_JEITA_COLD			0x63
#define BATT_INFO_JEITA_HOT			0x64
#define BATT_INFO_JEITA_TOO_HOT			0x65

#define BATT_INFO_BATT_MISS_CFG			0x6B
#define BATT_INFO_BM_FROM_BATT_ID_BIT		BIT(0)

#define BATT_INFO_IBATT_SENSING_CFG		0x73
#define BATT_INFO_SOURCE_SELECT_MASK		GENMASK(1, 0)
#define BATT_INFO_SRC_SEL_BATFET		0x0
#define BATT_INFO_SRC_SEL_EXT_RSENSE		0x1
#define BATT_INFO_SRC_SEL_BATFET_SMB		0x2

/* Shadow V/I registers: little-endian on v2+, big-endian on PMI8998 v1 */
#define BATT_INFO_VBATT_LSB			0xA0
#define BATT_INFO_IBATT_LSB			0xA2
#define BATT_INFO_VBATT_LSB_CP			0xA6
#define BATT_INFO_IBATT_LSB_CP			0xA8

/* FG_MEM_IF registers (0x4400) */
#define MEM_IF_INT_RT_STS			0x10
#define MEM_IF_MEM_XCP_BIT			BIT(1)
#define MEM_IF_MEM_GNT_BIT			BIT(2)

#define MEM_IF_MEM_ARB_CFG			0x40
#define MEM_IF_MEM_CLR_LOG_BIT			BIT(2)
#define MEM_IF_MEM_ARB_LO_LATENCY_EN_BIT	BIT(1)
#define MEM_IF_MEM_ARB_REQ_BIT			BIT(0)

#define MEM_IF_MEM_INTF_CFG			0x50
#define MEM_IF_MEM_ACCESS_REQ_BIT		BIT(7)
#define MEM_IF_IACS_SLCT_BIT			BIT(5)

#define MEM_IF_IMA_CTL				0x51
#define MEM_IF_MEM_ACS_BURST_BIT		BIT(7)
#define MEM_IF_IMA_WR_EN_BIT			BIT(6)
#define MEM_IF_IMA_CTL_MASK			GENMASK(7, 6)

#define MEM_IF_IMA_CFG				0x52
#define MEM_IF_STATIC_CLK_EN_BIT		BIT(4)
#define MEM_IF_IACS_INTR_SRC_SLCT_BIT		BIT(3)
#define MEM_IF_IACS_CLR_BIT			BIT(2)

#define MEM_IF_IMA_OPR_STS			0x54
#define MEM_IF_IACS_RDY_BIT			BIT(1)

#define MEM_IF_IMA_EXP_STS			0x55
#define MEM_IF_IMA_EXP_ERR_MASK			(BIT(0) | BIT(1) | BIT(3) | \
						 BIT(4) | BIT(5) | BIT(7))

#define MEM_IF_IMA_HW_STS			0x56
#define MEM_IF_FG_BEAT_COUNT			0x57
#define MEM_IF_BEAT_COUNT_MASK			GENMASK(3, 0)
#define MEM_IF_IMA_ERR_STS			0x5F
#define MEM_IF_IMA_BYTE_EN			0x60
#define MEM_IF_ADDR_LSB				0x61
#define MEM_IF_ADDR_MSB				0x62
#define MEM_IF_WR_DATA0				0x63
#define MEM_IF_WR_DATA3				0x66
#define MEM_IF_RD_DATA0				0x67
#define MEM_IF_RD_DATA3				0x6A

#define MEM_IF_DMA_STS				0x70
#define MEM_IF_DMA_WRITE_ERR_BIT		BIT(1)
#define MEM_IF_DMA_READ_ERR_BIT			BIT(2)

#define MEM_IF_DMA_CTL				0x71
#define MEM_IF_ADDR_KIND_BIT			BIT(1)
#define MEM_IF_DMA_CLEAR_LOG_BIT		BIT(0)

/* SRAM constants */
#define FG_SRAM_BYTES_PER_WORD			4
#define FG_SRAM_ADDRESS_MAX			255
#define FG_SRAM_DMA_PARTITIONS			3
#define FG_SRAM_DMA_ADDR_OFFSET			0x20
#define FG_SRAM_DUMP_WORDS			126
#define FG_SRAM_DUMP_LEN			(FG_SRAM_DUMP_WORDS * FG_SRAM_BYTES_PER_WORD)

#define FG_SRAM_ESR_EXTRACT_WORD		19
#define FG_SRAM_ESR_EXTRACT_OFFSET		0
#define FG_SRAM_ESR_EXTRACT_EN_BIT		BIT(0)
#define FG_SRAM_VOLT_MODE_SAT_CLR_BIT		BIT(3)

#define FG_SRAM_NOM_CAP_WORD			58
#define FG_SRAM_ACT_BATT_CAP_BKUP_WORD		74
#define FG_SRAM_CYCLE_COUNT_WORD		75
#define FG_SRAM_CYCLE_BUCKETS			8
#define FG_SRAM_FULL_SOC_WORD			93
#define FG_SRAM_FULL_SOC_OFFSET			2
#define FG_SRAM_MONOTONIC_SOC_WORD		94
#define FG_SRAM_MONOTONIC_SOC_OFFSET		2
#define FG_SRAM_ACT_BATT_CAP_WORD		117

/* Scaling & algorithm constants */
#define FG_FULL_CAPACITY			100
#define FG_FULL_SOC_RAW				255
#define FG_CC_SOC_30BIT				BIT(30)
#define FG_SHADOW_READ_RETRIES			5
#define FG_IMA_RETRY_COUNT			3
#define FG_IMA_IACS_RETRIES			250
#define FG_DMA_GNT_RETRIES			50
#define FG_DMA_GNT_WAIT_US			10000
#define FG_BMD_EN_DELAY_MS			200
#define FG_AUTO_RECHG_VOLT_LOW_MV		3700
#define FG_DEFAULT_RECHARGE_SOC_PCT		98
#define FG_DEFAULT_ESR_CLAMP_UOHM		20000

/* Capacity learning bounds & step limits */
#define FG_CL_START_SOC				15
#define FG_CL_MIN_TEMP_DECIDEGC			150
#define FG_CL_MAX_TEMP_DECIDEGC			500
#define FG_CL_MIN_DELTA_PCT			50
#define FG_CL_MAX_INC_DECIPCT			5
#define FG_CL_MAX_DEC_DECIPCT			100

/* Cutoff voltage safety bounds to guard against inaccurate board DTS */
#define FG_CUTOFF_VOLT_MIN_UV			2800000
#define FG_CUTOFF_VOLT_MAX_UV			3500000
#define FG_EMPTY_VOLT_MIN_MV			2600
#define FG_EMPTY_VOLT_OFFSET_MV			300
#define FG_FLOAT_VOLT_MIN_UV			3600000
#define FG_FLOAT_VOLT_MAX_UV			4600000
#define FG_RECHARGE_VOLT_MIN_UV			3500000
#define FG_RECHARGE_VOLT_MAX_UV			4500000

#define FG_JEITA_MIN_DEGC			(-30)
#define FG_JEITA_MAX_DEGC			97

#define FG_VBATT_NUMR				122070
#define FG_IBATT_NUMR				488281
#define FG_SCALE_DENR				1000

/* Workaround flags */
#define FG_WA_PMI8998_V1_REV			BIT(0)
#define FG_WA_PM660_TSMC_OSC			BIT(1)

/* SRAM access flags */
#define FG_SRAM_DEFAULT				0
#define FG_SRAM_ATOMIC				BIT(0)
#define FG_SRAM_NO_WLOCK			BIT(1)

enum qcom_fg_irq_id {
	FG_IRQ_SOC_UPDATE,
	FG_IRQ_BSOC_DELTA,
	FG_IRQ_MSOC_DELTA,
	FG_IRQ_MSOC_EMPTY,
	FG_IRQ_BATT_MISSING,
	FG_IRQ_BATT_TEMP_DELTA,
	FG_IRQ_MEM_XCP,
	FG_IRQ_MAX,
};

enum qcom_fg_sram_param_id {
	FG_SRAM_BATT_SOC = 0,
	FG_SRAM_OCV,
	FG_SRAM_ESR,
	FG_SRAM_RSLOW,
	FG_SRAM_ALG_FLAGS,
	FG_SRAM_CC_SOC_SW,
	FG_SRAM_TIMEBASE,
	FG_SRAM_CUTOFF_VOLT,
	FG_SRAM_EMPTY_VOLT,
	FG_SRAM_FLOAT_VOLT,
	FG_SRAM_VBATT_FULL,
	FG_SRAM_SYS_TERM_CURR,
	FG_SRAM_CHG_TERM_CURR,
	FG_SRAM_DELTA_MSOC_THR,
	FG_SRAM_DELTA_BSOC_THR,
	FG_SRAM_RECHARGE_VBATT_THR,
	FG_SRAM_ESR_TIMER_DISCHG_MAX,
	FG_SRAM_ESR_TIMER_DISCHG_INIT,
	FG_SRAM_ESR_TIMER_CHG_MAX,
	FG_SRAM_ESR_TIMER_CHG_INIT,
	FG_SRAM_MAX,
};

enum qcom_fg_sram_codec {
	FG_CODEC_NONE = 0,
	FG_CODEC_DEFAULT,
	FG_CODEC_VOLTAGE_15B,
	FG_CODEC_VALUE_16B,
	FG_CODEC_CC_SOC,
	FG_CODEC_ENC_VOLTAGE,
	FG_CODEC_ENC_CURRENT,
	FG_CODEC_ENC_DEFAULT,
};

struct qcom_fg_sram_param {
	u16 addr_word;
	u8 addr_byte;
	u8 len;
	int numrtr;
	int denmtr;
	int offset;
	enum qcom_fg_sram_codec encode;
	enum qcom_fg_sram_codec decode;
};

#define FG_PARAM(_id, _word, _byte, _len, _num, _den, _off, _enc, _dec) \
	[FG_SRAM_##_id] = {						\
		.addr_word	= _word,				\
		.addr_byte	= _byte,				\
		.len		= _len,					\
		.numrtr		= _num,					\
		.denmtr		= _den,					\
		.offset		= _off,					\
		.encode		= _enc,					\
		.decode		= _dec,					\
	}

static const struct qcom_fg_sram_param pmi8998_v1_sram_params[FG_SRAM_MAX] = {
	FG_PARAM(BATT_SOC, 91, 0, 4, 1, 1, 0, FG_CODEC_NONE, FG_CODEC_DEFAULT),
	FG_PARAM(OCV, 97, 2, 2, 1000, 244141, 0, FG_CODEC_NONE, FG_CODEC_VOLTAGE_15B),
	FG_PARAM(ESR, 99, 0, 2, 1000, 244141, 0, FG_CODEC_ENC_DEFAULT, FG_CODEC_VALUE_16B),
	FG_PARAM(RSLOW, 101, 0, 2, 1000, 244141, 0, FG_CODEC_NONE, FG_CODEC_VALUE_16B),
	FG_PARAM(ALG_FLAGS, 120, 1, 1, 1, 1, 0, FG_CODEC_NONE, FG_CODEC_DEFAULT),
	FG_PARAM(CC_SOC_SW, 96, 0, 4, 1, 1, 0, FG_CODEC_NONE, FG_CODEC_CC_SOC),
	FG_PARAM(CUTOFF_VOLT, 5, 0, 2, 1000000, 244141, 0, FG_CODEC_ENC_VOLTAGE, FG_CODEC_NONE),
	FG_PARAM(EMPTY_VOLT, 15, 0, 1, 100000, 390625, -2500, FG_CODEC_ENC_VOLTAGE, FG_CODEC_NONE),
	FG_PARAM(VBATT_FULL, 7, 0, 2, 1000, 244141, 0, FG_CODEC_ENC_VOLTAGE, FG_CODEC_VOLTAGE_15B),
	FG_PARAM(SYS_TERM_CURR, 6, 0, 3, 1000000, 122070, 0, FG_CODEC_ENC_CURRENT, FG_CODEC_NONE),
	FG_PARAM(CHG_TERM_CURR, 14, 1, 1, 100000, 390625, 0, FG_CODEC_ENC_CURRENT, FG_CODEC_NONE),
	FG_PARAM(DELTA_MSOC_THR, 12, 3, 1, 2048, 100, 0, FG_CODEC_ENC_DEFAULT, FG_CODEC_NONE),
	FG_PARAM(DELTA_BSOC_THR, 13, 2, 1, 2048, 100, 0, FG_CODEC_ENC_DEFAULT, FG_CODEC_NONE),
	FG_PARAM(ESR_TIMER_DISCHG_MAX, 17, 0, 2, 1, 1, 0, FG_CODEC_ENC_DEFAULT, FG_CODEC_NONE),
	FG_PARAM(ESR_TIMER_DISCHG_INIT, 17, 2, 2, 1, 1, 0, FG_CODEC_ENC_DEFAULT, FG_CODEC_NONE),
	FG_PARAM(ESR_TIMER_CHG_MAX, 18, 0, 2, 1, 1, 0, FG_CODEC_ENC_DEFAULT, FG_CODEC_NONE),
	FG_PARAM(ESR_TIMER_CHG_INIT, 18, 2, 2, 1, 1, 0, FG_CODEC_ENC_DEFAULT, FG_CODEC_NONE),
};

static const struct qcom_fg_sram_param pmi8998_v2_sram_params[FG_SRAM_MAX] = {
	FG_PARAM(BATT_SOC, 91, 0, 4, 1, 1, 0, FG_CODEC_NONE, FG_CODEC_DEFAULT),
	FG_PARAM(OCV, 97, 2, 2, 1000, 244141, 0, FG_CODEC_NONE, FG_CODEC_VOLTAGE_15B),
	FG_PARAM(ESR, 99, 0, 2, 1000, 244141, 0, FG_CODEC_ENC_DEFAULT, FG_CODEC_VALUE_16B),
	FG_PARAM(RSLOW, 101, 0, 2, 1000, 244141, 0, FG_CODEC_NONE, FG_CODEC_VALUE_16B),
	FG_PARAM(ALG_FLAGS, 120, 1, 1, 1, 1, 0, FG_CODEC_NONE, FG_CODEC_DEFAULT),
	FG_PARAM(CC_SOC_SW, 96, 0, 4, 1, 1, 0, FG_CODEC_NONE, FG_CODEC_CC_SOC),
	FG_PARAM(TIMEBASE, 9, 1, 2, 1000, 61000, 0, FG_CODEC_ENC_DEFAULT, FG_CODEC_NONE),
	FG_PARAM(CUTOFF_VOLT, 5, 0, 2, 1000000, 244141, 0, FG_CODEC_ENC_VOLTAGE, FG_CODEC_NONE),
	FG_PARAM(EMPTY_VOLT, 15, 3, 1, 1000, 15625, -2000, FG_CODEC_ENC_VOLTAGE, FG_CODEC_NONE),
	FG_PARAM(FLOAT_VOLT, 16, 2, 1, 1000, 15625, -2000, FG_CODEC_ENC_VOLTAGE, FG_CODEC_NONE),
	FG_PARAM(VBATT_FULL, 7, 0, 2, 1000, 244141, 0, FG_CODEC_ENC_VOLTAGE, FG_CODEC_VOLTAGE_15B),
	FG_PARAM(SYS_TERM_CURR, 6, 0, 3, 1000000, 122070, 0, FG_CODEC_ENC_CURRENT, FG_CODEC_NONE),
	FG_PARAM(CHG_TERM_CURR, 15, 1, 1, 100000, 390625, 0, FG_CODEC_ENC_CURRENT, FG_CODEC_NONE),
	FG_PARAM(DELTA_MSOC_THR, 13, 0, 1, 2048, 100, 0, FG_CODEC_ENC_DEFAULT, FG_CODEC_NONE),
	FG_PARAM(DELTA_BSOC_THR, 12, 3, 1, 2048, 100, 0, FG_CODEC_ENC_DEFAULT, FG_CODEC_NONE),
	FG_PARAM(RECHARGE_VBATT_THR, 16, 1, 1, 1000, 15625, -2000,
		 FG_CODEC_ENC_VOLTAGE, FG_CODEC_NONE),
	FG_PARAM(ESR_TIMER_DISCHG_MAX, 17, 0, 2, 1, 1, 0, FG_CODEC_ENC_DEFAULT, FG_CODEC_NONE),
	FG_PARAM(ESR_TIMER_DISCHG_INIT, 17, 2, 2, 1, 1, 0, FG_CODEC_ENC_DEFAULT, FG_CODEC_NONE),
	FG_PARAM(ESR_TIMER_CHG_MAX, 18, 0, 2, 1, 1, 0, FG_CODEC_ENC_DEFAULT, FG_CODEC_NONE),
	FG_PARAM(ESR_TIMER_CHG_INIT, 18, 2, 2, 1, 1, 0, FG_CODEC_ENC_DEFAULT, FG_CODEC_NONE),
};

struct qcom_fg_alg_flag {
	const char *name;
	u8 bit;
};

static const struct qcom_fg_alg_flag pmi8998_v1_alg_flags[] = {
	{ "SOC_LT_OTG_MIN",	BIT(0) },
	{ "SOC_LT_RECHARGE",	BIT(1) },
	{ "IBATT_LT_ITERM",	BIT(2) },
	{ "IBATT_GT_HPM",	BIT(3) },
	{ "IBATT_GT_UPM",	BIT(4) },
	{ "VBATT_LT_RECHARGE",	BIT(5) },
};

static const struct qcom_fg_alg_flag pmi8998_v2_alg_flags[] = {
	{ "SOC_LT_OTG_MIN",	BIT(0) },
	{ "SOC_LT_RECHARGE",	BIT(1) },
	{ "IBATT_LT_ITERM",	BIT(2) },
	{ "IBATT_GT_HPM",	BIT(4) },
	{ "IBATT_GT_UPM",	BIT(5) },
	{ "VBATT_LT_RECHARGE",	BIT(6) },
	{ "VBATT_GT_VFLOAT",	BIT(7) },
};

struct qcom_fg_dma_partition {
	u16 start_word;
	u16 end_word;
};

static const struct qcom_fg_dma_partition qcom_fg_gen3_dma_parts[FG_SRAM_DMA_PARTITIONS] = {
	{ .start_word = 0,  .end_word = 23 },	/* System */
	{ .start_word = 24, .end_word = 79 },	/* Battery profile */
	{ .start_word = 80, .end_word = 125 },	/* Scratch pad */
};

struct qcom_fg_pt {
	s32 x;
	s32 y;
};

/* PM660 TSMC oscillator calibration: <die_temp degC, timebase> */
static const struct qcom_fg_pt pm660_tsmc_osc_table[] = {
	{ -20, 395064 },
	{ -10, 398114 },
	{   0, 401669 },
	{  10, 404641 },
	{  20, 408856 },
	{  25, 412449 },
	{  30, 416532 },
	{  40, 420289 },
	{  50, 425020 },
	{  60, 430160 },
	{  70, 434175 },
	{  80, 439475 },
	{  90, 444992 },
};

struct qcom_fg_chip_data {
	const char *name;
	bool has_dma;
	u16 esr_timer_awake[2];
	u16 esr_timer_asleep[2];
	u16 esr_timer_charging[2];
};

static const struct qcom_fg_chip_data pmi8998_fg_data = {
	.name = "pmi8998",
	.has_dma = true,
	.esr_timer_awake = { 96, 96 },
	.esr_timer_asleep = { 256, 256 },
	.esr_timer_charging = { 0, 96 },
};

static const struct qcom_fg_chip_data pm660_fg_data = {
	.name = "pm660",
	.has_dma = false,
	.esr_timer_awake = { 64, 96 },
	.esr_timer_asleep = { 224, 256 },
	.esr_timer_charging = { 0, 96 },
};

struct qcom_fg_cap_learning {
	/* Protects capacity learning state and SRAM persistence */
	struct mutex lock;
	bool active;
	bool last_input_present;
	int last_chg_status;
	u32 init_cc_soc_sw;
	s64 nom_cap_uah;
	s64 learned_cc_uah;
	s64 init_cc_uah;
	s64 final_cc_uah;
};

struct qcom_fg_gen3 {
	struct device *dev;
	struct regmap *regmap;
	const struct qcom_fg_chip_data *data;
	const struct qcom_spmi_pmic *pmic;
	const struct qcom_fg_sram_param *sp;
	const struct qcom_fg_alg_flag *alg_flags;
	size_t num_alg_flags;

	u16 batt_soc_base;
	u16 batt_info_base;
	u16 mem_if_base;
	u16 dma_base[FG_SRAM_DMA_PARTITIONS];

	u32 wa_flags;
	bool use_dma;
	bool use_ima_single_mode;

	/* Lock hierarchy: charge_full_lock -> cl.lock -> batt_id_lock -> sram_lock -> bus_lock */
	/* Serializes SEC_ACCESS + SPMI RMW */
	struct mutex bus_lock;

	/* Serializes MEMIF DMA/IMA SRAM I/O */
	struct mutex sram_lock;

	 /* Serializes BMD disable + BATT_ID ADC read */
	struct mutex batt_id_lock;

	/* Protects charge_full/done & bsoc IRQ state */
	struct mutex charge_full_lock;

	struct completion soc_update_comp;

	struct power_supply *batt_psy;
	struct power_supply_battery_info *batt_info;
	struct delayed_work status_change_work;

	struct iio_channel *batt_id_chan;
	struct iio_channel *die_temp_chan;

	int irqs[FG_IRQ_MAX];
	bool bsoc_irq_enabled;
	bool wake_irqs_enabled;

	/* Optional board hardware DT overrides */
	bool has_therm_coeffs;
	u8 therm_coeffs[3];
	int rsense_sel;

	/* Runtime battery state */
	bool battery_missing;
	bool charge_done;
	bool charge_full;
	bool input_present;
	int chg_status;
	int batt_id_ohms;
	int cutoff_volt_mv;
	int recharge_volt_mv;
	int last_recharge_volt_mv;

	struct qcom_fg_cap_learning cl;

	struct dentry *debugfs_root;
};

/*
 * Per-peripheral SPMI register accessors.
 *
 * Register offsets are restricted to u8 so each peripheral stays strictly
 * within its 0x100-byte SPMI window. SEC_ACCESS (0xD0 = 0xA5) is applied only
 * to control peripherals (BATT_SOC, BATT_INFO, MEM_IF) for offsets > 0xB8 and
 * is never applied to FG_DMA0..2 windows.
 */

/**
 * qcom_fg_read() - Read registers from a single FG SPMI peripheral.
 * @fg: Fuel gauge device instance.
 * @base: Peripheral base address on the SPMI bus.
 * @reg: 8-bit register offset within the peripheral's 0x100 window.
 * @val: Destination buffer.
 * @len: Number of consecutive bytes to read.
 *
 * Return: %0 on success, negative errno on regmap failure.
 */
static int qcom_fg_read(struct qcom_fg_gen3 *fg, u16 base, u8 reg, u8 *val,
			size_t len)
{
	return regmap_bulk_read(fg->regmap, base + reg, val, len);
}

/**
 * qcom_fg_write_unlocked() - Write peripheral registers with SEC_ACCESS unlock.
 * @fg: Fuel gauge device instance.
 * @base: Control peripheral base address (BATT_SOC, BATT_INFO, or MEM_IF).
 * @reg: 8-bit register offset within the peripheral.
 * @val: Data buffer to write.
 * @len: Number of consecutive bytes to write.
 *
 * Unlocks secure registers (offset > 0xB8) by writing 0xA5 to SEC_ACCESS (0xD0)
 * immediately prior to the register write. Must not be used on FG_DMA0..2.
 *
 * Context: Process context. Expects @fg->bus_lock to be held.
 * Return: %0 on success, negative errno on regmap failure.
 */
static int qcom_fg_write_unlocked(struct qcom_fg_gen3 *fg, u16 base, u8 reg,
				  const u8 *val, size_t len)
{
	int ret;

	if (reg > FG_SEC_ACCESS_THRESHOLD) {
		ret = regmap_write(fg->regmap, base + FG_SEC_ACCESS,
				   FG_SEC_ACCESS_MAGIC);
		if (ret)
			return ret;
	}

	if (len == 1)
		return regmap_write(fg->regmap, base + reg, *val);

	return regmap_bulk_write(fg->regmap, base + reg, val, len);
}

/**
 * qcom_fg_write() - Serialized write to a control peripheral.
 * @fg: Fuel gauge device instance.
 * @base: Control peripheral base address.
 * @reg: 8-bit register offset within the peripheral.
 * @val: Data buffer to write.
 * @len: Number of consecutive bytes to write.
 *
 * Context: Process context. Takes and releases @fg->bus_lock.
 * Return: %0 on success, negative errno on failure.
 */
static int qcom_fg_write(struct qcom_fg_gen3 *fg, u16 base, u8 reg,
			 const u8 *val, size_t len)
{
	int ret;

	mutex_lock(&fg->bus_lock);
	ret = qcom_fg_write_unlocked(fg, base, reg, val, len);
	mutex_unlock(&fg->bus_lock);

	return ret;
}

/**
 * qcom_fg_masked_write() - Atomic read-modify-write on a control peripheral.
 * @fg: Fuel gauge device instance.
 * @base: Control peripheral base address.
 * @reg: 8-bit register offset within the peripheral.
 * @mask: Bitmask of bits to update.
 * @val: New bit values (masked by @mask).
 *
 * Context: Process context. Takes and releases @fg->bus_lock.
 * Return: %0 on success, negative errno on failure.
 */
static int qcom_fg_masked_write(struct qcom_fg_gen3 *fg, u16 base, u8 reg,
				u8 mask, u8 val)
{
	u8 tmp;
	int ret;

	mutex_lock(&fg->bus_lock);
	ret = qcom_fg_read(fg, base, reg, &tmp, 1);
	if (ret)
		goto out;

	tmp &= ~mask;
	tmp |= val & mask;
	ret = qcom_fg_write_unlocked(fg, base, reg, &tmp, 1);
out:
	mutex_unlock(&fg->bus_lock);
	return ret;
}

/*
 * MEMIF SRAM Transport Layer (DMA or IMA)
 */
/**
 * qcom_fg_clear_dma_errors() - Clear latched MEM_IF DMA read/write error flags.
 * @fg: Fuel gauge device instance.
 *
 * Return: %0 on success, negative errno on failure.
 */
static int qcom_fg_clear_dma_errors(struct qcom_fg_gen3 *fg)
{
	u8 dma_sts;
	bool err;
	int ret;

	ret = qcom_fg_read(fg, fg->mem_if_base, MEM_IF_DMA_STS, &dma_sts, 1);
	if (ret)
		return ret;

	err = dma_sts & (MEM_IF_DMA_WRITE_ERR_BIT | MEM_IF_DMA_READ_ERR_BIT);
	return qcom_fg_masked_write(fg, fg->mem_if_base, MEM_IF_DMA_CTL,
				    MEM_IF_DMA_CLEAR_LOG_BIT,
				    err ? MEM_IF_DMA_CLEAR_LOG_BIT : 0);
}

static int qcom_fg_dma_release(struct qcom_fg_gen3 *fg)
{
	int ret;

	ret = qcom_fg_masked_write(fg, fg->mem_if_base, MEM_IF_MEM_INTF_CFG,
				   MEM_IF_MEM_ACCESS_REQ_BIT | MEM_IF_IACS_SLCT_BIT,
				   0);
	if (ret)
		return ret;

	return qcom_fg_masked_write(fg, fg->mem_if_base, MEM_IF_MEM_ARB_CFG,
				    MEM_IF_MEM_ARB_REQ_BIT, 0);
}

/**
 * qcom_fg_dma_request() - Arbitrate and acquire direct SRAM DMA access.
 * @fg: Fuel gauge device instance.
 *
 * Asserts arbiter and memory access requests
 *
 * Context: Process context. Expects @fg->sram_lock to be held.
 * Return: %0 on success, %-ETIMEDOUT if grant timed out, or negative errno.
 */
static int qcom_fg_dma_request(struct qcom_fg_gen3 *fg)
{
	u8 val;
	int ret, rel_ret;

	ret = qcom_fg_masked_write(fg, fg->mem_if_base, MEM_IF_MEM_ARB_CFG,
				   MEM_IF_MEM_ARB_REQ_BIT,
				   MEM_IF_MEM_ARB_REQ_BIT);
	if (ret)
		return ret;

	ret = qcom_fg_masked_write(fg, fg->mem_if_base, MEM_IF_MEM_INTF_CFG,
				   MEM_IF_MEM_ACCESS_REQ_BIT | MEM_IF_IACS_SLCT_BIT,
				   MEM_IF_MEM_ACCESS_REQ_BIT);
	if (ret)
		goto release;

	/* Hardware requires 5 cycles of the 200 kHz clock (~25 us) to grant DMA */
	usleep_range(40, 50);

	for (int i = 0; i < FG_DMA_GNT_RETRIES; i++) {
		ret = qcom_fg_read(fg, fg->mem_if_base, MEM_IF_INT_RT_STS, &val, 1);
		if (ret)
			goto release;

		if (val & MEM_IF_MEM_GNT_BIT)
			return 0;

		usleep_range(FG_DMA_GNT_WAIT_US, FG_DMA_GNT_WAIT_US + 100);
	}

	dev_err(fg->dev, "Timed out waiting for DMA grant (rt_sts=0x%02x)\n", val);
	ret = -ETIMEDOUT;

release:
	rel_ret = qcom_fg_dma_release(fg);
	return rel_ret ? rel_ret : ret;
}

/**
 * qcom_fg_dma_rw() - Read or write Gen3 SRAM via direct-mapped DMA partitions.
 * @fg: Fuel gauge device instance.
 * @word: Starting 32-bit SRAM word index (0..125).
 * @offset: Starting byte offset within @word (0..3).
 * @buf: Source or destination buffer.
 * @len: Transfer length in bytes.
 * @is_write: %true to write SRAM, %false to read SRAM.
 *
 * Splits transfers that cross partition boundaries across FG_DMA0..2 and
 * accesses SPMI directly without SEC_ACCESS unlocking.
 *
 * Context: Process context. Expects @fg->sram_lock to be held.
 * Return: %0 on success, %-EINVAL/%-ENXIO on bad range, or negative errno.
 */
static int qcom_fg_dma_rw(struct qcom_fg_gen3 *fg, u16 word, u8 offset,
			  u8 *buf, size_t len, bool is_write)
{
	size_t cur_byte, rem = len;
	u8 *ptr = buf;
	int ret, rel_ret;

	if (offset >= FG_SRAM_BYTES_PER_WORD)
		return -EINVAL;

	cur_byte = word * FG_SRAM_BYTES_PER_WORD + offset;
	if (cur_byte + len > FG_SRAM_DUMP_LEN)
		return -ENXIO;

	ret = qcom_fg_dma_request(fg);
	if (ret)
		return ret;

	while (rem > 0) {
		const struct qcom_fg_dma_partition *part = NULL;
		u16 cur_word = cur_byte / FG_SRAM_BYTES_PER_WORD;
		size_t part_start_byte, part_end_byte, chunk;
		unsigned int spmi_addr;
		int i;

		for (i = 0; i < FG_SRAM_DMA_PARTITIONS; i++) {
			if (cur_word >= qcom_fg_gen3_dma_parts[i].start_word &&
			    cur_word <= qcom_fg_gen3_dma_parts[i].end_word) {
				part = &qcom_fg_gen3_dma_parts[i];
				break;
			}
		}
		if (!part) {
			ret = -ENXIO;
			break;
		}

		part_start_byte = part->start_word * FG_SRAM_BYTES_PER_WORD;
		part_end_byte = (part->end_word + 1) * FG_SRAM_BYTES_PER_WORD;
		chunk = min(rem, part_end_byte - cur_byte);
		spmi_addr = fg->dma_base[i] + FG_SRAM_DMA_ADDR_OFFSET +
			    (cur_byte - part_start_byte);

		/*
		 * Direct SRAM DMA partitions contain raw SRAM data across
		 * offsets 0x20..0xFF; bypass SEC_ACCESS unlocking completely.
		 */
		if (is_write)
			ret = regmap_bulk_write(fg->regmap, spmi_addr, ptr, chunk);
		else
			ret = regmap_bulk_read(fg->regmap, spmi_addr, ptr, chunk);
		if (ret)
			break;

		cur_byte += chunk;
		ptr += chunk;
		rem -= chunk;
	}

	rel_ret = qcom_fg_dma_release(fg);
	return ret ? ret : rel_ret;
}

/**
 * qcom_fg_dma_init() - Initialize MEM_IF for partitioned DMA SRAM access.
 * @fg: Fuel gauge device instance.
 *
 * Clears stale DMA errors, selects partition-based addressing, releases any
 * residual DMA grant, and enables low-latency arbitration.
 *
 * Return: %0 on success, negative errno on failure.
 */
static int qcom_fg_dma_init(struct qcom_fg_gen3 *fg)
{
	int ret;

	ret = qcom_fg_clear_dma_errors(fg);
	if (ret)
		return ret;

	ret = qcom_fg_masked_write(fg, fg->mem_if_base, MEM_IF_DMA_CTL,
				   MEM_IF_ADDR_KIND_BIT, MEM_IF_ADDR_KIND_BIT);
	if (ret)
		return ret;

	ret = qcom_fg_dma_release(fg);
	if (ret)
		return ret;

	return qcom_fg_masked_write(fg, fg->mem_if_base, MEM_IF_MEM_ARB_CFG,
				    MEM_IF_MEM_ARB_LO_LATENCY_EN_BIT |
				    MEM_IF_MEM_CLR_LOG_BIT,
				    MEM_IF_MEM_ARB_LO_LATENCY_EN_BIT);
}

static int qcom_fg_ima_set_addr(struct qcom_fg_gen3 *fg, u16 word)
{
	u8 buf[2] = { word & 0xFF, 0x00 };

	return qcom_fg_write(fg, fg->mem_if_base, MEM_IF_ADDR_LSB, buf, 2);
}

static int qcom_fg_ima_config_mode(struct qcom_fg_gen3 *fg, bool is_write,
				   bool burst)
{
	u8 ctl = (is_write ? MEM_IF_IMA_WR_EN_BIT : 0) |
		 (burst ? MEM_IF_MEM_ACS_BURST_BIT : 0);

	return qcom_fg_masked_write(fg, fg->mem_if_base, MEM_IF_IMA_CTL,
				    MEM_IF_IMA_CTL_MASK, ctl);
}

/**
 * qcom_fg_ima_clear_seq() - Run hardware IACS exception recovery sequence.
 * @fg: Fuel gauge device instance.
 *
 * Forces static clock and IACS_CLR, issues dummy ADDR_MSB/WR_DATA3/RD_DATA3
 * transactions until IMA_HW_STS and IMA_EXP_STS clear, then releases IMA.
 *
 * Context: Process context. Expects @fg->sram_lock to be held.
 * Return: %0 on success, negative errno on SPMI I/O failure.
 */
static int qcom_fg_ima_clear_seq(struct qcom_fg_gen3 *fg)
{
	u8 val, hw_sts = 0, exp_sts = 0;
	int ret, tries = FG_IMA_IACS_RETRIES;

	ret = qcom_fg_masked_write(fg, fg->mem_if_base, MEM_IF_IMA_CFG,
				   MEM_IF_IACS_CLR_BIT | MEM_IF_STATIC_CLK_EN_BIT,
				   MEM_IF_IACS_CLR_BIT | MEM_IF_STATIC_CLK_EN_BIT);
	if (ret)
		return ret;

	ret = qcom_fg_ima_config_mode(fg, false, false);
	if (ret)
		return ret;

	ret = qcom_fg_masked_write(fg, fg->mem_if_base, MEM_IF_MEM_INTF_CFG,
				   MEM_IF_MEM_ACCESS_REQ_BIT | MEM_IF_IACS_SLCT_BIT,
				   MEM_IF_MEM_ACCESS_REQ_BIT | MEM_IF_IACS_SLCT_BIT);
	if (ret)
		return ret;

	usleep_range(35, 45);

	while (tries--) {
		val = 0;
		ret = qcom_fg_write(fg, fg->mem_if_base, MEM_IF_ADDR_MSB, &val, 1);
		if (ret)
			return ret;

		ret = qcom_fg_write(fg, fg->mem_if_base, MEM_IF_WR_DATA3, &val, 1);
		if (ret)
			return ret;

		ret = qcom_fg_read(fg, fg->mem_if_base, MEM_IF_RD_DATA3, &val, 1);
		if (ret)
			return ret;

		usleep_range(35, 45);

		ret = qcom_fg_read(fg, fg->mem_if_base, MEM_IF_IMA_HW_STS,
				   &hw_sts, 1);
		if (ret)
			return ret;
		if (hw_sts != 0)
			continue;

		ret = qcom_fg_read(fg, fg->mem_if_base, MEM_IF_IMA_EXP_STS,
				   &exp_sts, 1);
		if (ret)
			return ret;
		if (exp_sts == 0)
			break;
	}

	if (hw_sts || exp_sts)
		dev_err(fg->dev, "IMA clear incomplete: hw_sts=0x%02x exp_sts=0x%02x\n",
			hw_sts, exp_sts);

	ret = qcom_fg_masked_write(fg, fg->mem_if_base, MEM_IF_IMA_CFG,
				   MEM_IF_IACS_CLR_BIT, 0);
	if (ret)
		return ret;

	udelay(5);

	ret = qcom_fg_masked_write(fg, fg->mem_if_base, MEM_IF_MEM_INTF_CFG,
				   MEM_IF_MEM_ACCESS_REQ_BIT | MEM_IF_IACS_SLCT_BIT,
				   0);
	if (ret)
		return ret;

	usleep_range(35, 45);
	return 0;
}

/**
 * qcom_fg_clear_ima_errors() - Inspect IMA status and recover from exceptions.
 * @fg: Fuel gauge device instance.
 * @check_hw_sts: Also verify IMA_HW_STS upper/lower nibble symmetry.
 *
 * Context: Process context. Expects @fg->sram_lock to be held.
 * Return: %0 if clean, %-EAGAIN if an exception was cleared and the caller
 *         should retry the transaction, or negative errno on failure.
 */
static int qcom_fg_clear_ima_errors(struct qcom_fg_gen3 *fg, bool check_hw_sts)
{
	u8 exp_sts, hw_sts, err_sts;
	bool need_clear = false;
	int ret;

	ret = qcom_fg_read(fg, fg->mem_if_base, MEM_IF_IMA_EXP_STS, &exp_sts, 1);
	if (ret)
		return ret;

	ret = qcom_fg_read(fg, fg->mem_if_base, MEM_IF_IMA_HW_STS, &hw_sts, 1);
	if (ret)
		return ret;

	ret = qcom_fg_read(fg, fg->mem_if_base, MEM_IF_IMA_ERR_STS, &err_sts, 1);
	if (ret)
		return ret;

	if (check_hw_sts && (hw_sts & 0x0F) != (hw_sts >> 4)) {
		dev_dbg(fg->dev, "IMA HW state mismatch: hw_sts=0x%02x\n", hw_sts);
		need_clear = true;
	}

	if (exp_sts & MEM_IF_IMA_EXP_ERR_MASK) {
		dev_dbg(fg->dev, "IMA exception: exp_sts=0x%02x err_sts=0x%02x\n",
			exp_sts, err_sts);
		need_clear = true;
	}

	if (need_clear) {
		ret = qcom_fg_ima_clear_seq(fg);
		if (ret)
			return ret;
		return -EAGAIN;
	}

	return 0;
}

/**
 * qcom_fg_check_iacs_ready() - Poll MEM_IF until IACS_RDY_BIT is asserted.
 * @fg: Fuel gauge device instance.
 *
 * Context: Process context. Expects @fg->sram_lock to be held.
 * Return: %0 when ready, %-EAGAIN if an IMA exception was cleared, %-EBUSY on
 *         timeout without exception, or negative errno.
 */
static int qcom_fg_check_iacs_ready(struct qcom_fg_gen3 *fg)
{
	u8 opr_sts = 0;
	int ret, tries = FG_IMA_IACS_RETRIES;

	usleep_range(30, 35);

	while (tries--) {
		ret = qcom_fg_read(fg, fg->mem_if_base, MEM_IF_IMA_OPR_STS,
				   &opr_sts, 1);
		if (ret)
			return ret;

		if (opr_sts & MEM_IF_IACS_RDY_BIT)
			return 0;

		usleep_range(5000, 7000);
	}

	dev_err_ratelimited(fg->dev, "IACS_RDY timeout (opr_sts=0x%02x)\n", opr_sts);
	ret = qcom_fg_clear_ima_errors(fg, false);
	return ret ? ret : -EBUSY;
}

/**
 * qcom_fg_ima_prepare() - Acquire IMA access and program starting SRAM address.
 * @fg: Fuel gauge device instance.
 * @word: Starting 32-bit SRAM word index.
 * @offset: Starting byte offset within @word.
 * @len: Planned transfer length in bytes.
 * @is_write: %true for write mode, %false for read mode.
 *
 * Context: Process context. Expects @fg->sram_lock to be held.
 * Return: %0 on success, %-EBUSY if MEM_ACCESS_REQ stays asserted, or negative errno.
 */
static int qcom_fg_ima_prepare(struct qcom_fg_gen3 *fg, u16 word, u8 offset,
			       size_t len, bool is_write)
{
	bool burst;
	u8 cfg;
	int ret;

	for (int i = 0; i < 5; i++) {
		ret = qcom_fg_read(fg, fg->mem_if_base, MEM_IF_MEM_INTF_CFG,
				   &cfg, 1);
		if (ret)
			return ret;
		if (!(cfg & MEM_IF_MEM_ACCESS_REQ_BIT))
			break;
		usleep_range(4000, 4100);
	}
	if (cfg & MEM_IF_MEM_ACCESS_REQ_BIT)
		return -EBUSY;

	ret = qcom_fg_masked_write(fg, fg->mem_if_base, MEM_IF_MEM_INTF_CFG,
				   MEM_IF_MEM_ACCESS_REQ_BIT | MEM_IF_IACS_SLCT_BIT,
				   MEM_IF_MEM_ACCESS_REQ_BIT | MEM_IF_IACS_SLCT_BIT);
	if (ret)
		return ret;

	burst = !fg->use_ima_single_mode &&
		(offset + len > FG_SRAM_BYTES_PER_WORD);
	ret = qcom_fg_ima_config_mode(fg, is_write, burst);
	if (ret)
		return ret;

	ret = qcom_fg_check_iacs_ready(fg);
	if (ret)
		return ret;

	ret = qcom_fg_ima_set_addr(fg, word);
	if (ret)
		return ret;

	if (!is_write)
		return qcom_fg_check_iacs_ready(fg);

	return 0;
}

/**
 * qcom_fg_ima_read_words() - Stream SRAM bytes via IMA RD_DATA0..3 registers.
 * @fg: Fuel gauge device instance.
 * @word: Starting 32-bit SRAM word index.
 * @offset: Starting byte offset within @word (0..3).
 * @buf: Destination buffer.
 * @len: Number of bytes to read.
 *
 * Advances addresses explicitly in single-word mode or drops from
 * burst to single mode for trailing partial words.
 *
 * Context: Process context. Expects @fg->sram_lock to be held.
 * Return: %0 on success, %-EAGAIN if an IMA exception was cleared, or negative errno.
 */
static int qcom_fg_ima_read_words(struct qcom_fg_gen3 *fg, u16 word, u8 offset,
				  u8 *buf, size_t len)
{
	u8 *ptr = buf;
	size_t rem = len;
	int ret;

	while (rem > 0) {
		size_t chunk = min_t(size_t, rem, FG_SRAM_BYTES_PER_WORD - offset);

		ret = qcom_fg_read(fg, fg->mem_if_base, MEM_IF_RD_DATA0 + offset,
				   ptr, chunk);
		if (ret)
			return ret;

		ptr += chunk;
		rem -= chunk;
		offset = 0;

		ret = qcom_fg_clear_ima_errors(fg, false);
		if (ret)
			return ret;

		if (rem > 0) {
			if (fg->use_ima_single_mode) {
				word++;
				ret = qcom_fg_ima_set_addr(fg, word);
				if (ret)
					return ret;
			} else if (rem < FG_SRAM_BYTES_PER_WORD) {
				ret = qcom_fg_ima_config_mode(fg, false, false);
				if (ret)
					return ret;
			}
		}

		ret = qcom_fg_check_iacs_ready(fg);
		if (ret)
			return ret;
	}

	return 0;
}

/**
 * qcom_fg_ima_write_words() - Stream SRAM bytes via IMA WR_DATA0..3 registers.
 * @fg: Fuel gauge device instance.
 * @word: Starting 32-bit SRAM word index.
 * @offset: Starting byte offset within @word (0..3).
 * @buf: Source data buffer.
 * @len: Number of bytes to write.
 *
 * Sets IMA_BYTE_EN per word and emits a dummy write to WR_DATA3 whenever
 * byte 3 is masked off so hardware commits the word.
 *
 * Context: Process context. Expects @fg->sram_lock to be held.
 * Return: %0 on success, %-EAGAIN if an IMA exception was cleared, or negative errno.
 */
static int qcom_fg_ima_write_words(struct qcom_fg_gen3 *fg, u16 word, u8 offset,
				   const u8 *buf, size_t len)
{
	const u8 *ptr = buf;
	size_t rem = len;
	u8 dummy = 0;
	int ret;

	while (rem > 0) {
		size_t chunk = min_t(size_t, rem, FG_SRAM_BYTES_PER_WORD - offset);
		u8 byte_en = GENMASK(offset + chunk - 1, offset);

		ret = qcom_fg_write(fg, fg->mem_if_base, MEM_IF_IMA_BYTE_EN,
				    &byte_en, 1);
		if (ret)
			return ret;

		ret = qcom_fg_write(fg, fg->mem_if_base, MEM_IF_WR_DATA0 + offset,
				    ptr, chunk);
		if (ret)
			return ret;

		/*
		 * Writing WR_DATA3 kicks the Gen3 IMA SRAM commit. Emit a dummy
		 * write when byte 3 is masked off by byte_en.
		 */
		if (!(byte_en & BIT(3))) {
			ret = qcom_fg_write(fg, fg->mem_if_base,
					    MEM_IF_WR_DATA3, &dummy, 1);
			if (ret)
				return ret;
		}

		ret = qcom_fg_clear_ima_errors(fg, false);
		if (ret)
			return ret;

		ptr += chunk;
		rem -= chunk;
		offset = 0;

		if (fg->use_ima_single_mode && rem > 0) {
			word++;
			ret = qcom_fg_ima_set_addr(fg, word);
			if (ret)
				return ret;
		}

		ret = qcom_fg_check_iacs_ready(fg);
		if (ret)
			return ret;
	}

	return 0;
}

/**
 * qcom_fg_ima_rw() - Perform a coherent IMA SRAM read or write with retries.
 * @fg: Fuel gauge device instance.
 * @word: Starting 32-bit SRAM word index.
 * @offset: Starting byte offset within @word (0..3).
 * @buf: Data buffer.
 * @len: Transfer length in bytes.
 * @is_write: %true to write, %false to read.
 * @atomic: %true if caller synchronized the write with SOC_UPDATE.
 *
 * Verifies FG_BEAT_COUNT before and after the transfer and retries up to
 * FG_IMA_RETRY_COUNT times on beat mismatch or recovered IMA exceptions.
 *
 * Context: Process context. Expects @fg->sram_lock to be held.
 * Return: %0 on success, negative errno on failure.
 */
static int qcom_fg_ima_rw(struct qcom_fg_gen3 *fg, u16 word, u8 offset,
			  u8 *buf, size_t len, bool is_write, bool atomic)
{
	u8 beat_start, beat_end;
	int ret = 0, rel_ret, attempt;

	if (offset >= FG_SRAM_BYTES_PER_WORD)
		return -EINVAL;

	for (attempt = 0; attempt < FG_IMA_RETRY_COUNT; attempt++) {
		ret = qcom_fg_ima_prepare(fg, word, offset, len, is_write);
		if (ret)
			goto release;

		ret = qcom_fg_read(fg, fg->mem_if_base, MEM_IF_FG_BEAT_COUNT,
				   &beat_start, 1);
		if (ret)
			goto release;
		beat_start &= MEM_IF_BEAT_COUNT_MASK;

		if (is_write)
			ret = qcom_fg_ima_write_words(fg, word, offset, buf, len);
		else
			ret = qcom_fg_ima_read_words(fg, word, offset, buf, len);
		if (ret == -EAGAIN)
			continue;
		if (ret)
			goto release;

		ret = qcom_fg_read(fg, fg->mem_if_base, MEM_IF_FG_BEAT_COUNT,
				   &beat_end, 1);
		if (ret)
			goto release;
		beat_end &= MEM_IF_BEAT_COUNT_MASK;

		if (!is_write && beat_start != beat_end) {
			ret = -EAGAIN;
			goto release;
		}

		if (is_write && atomic && beat_start != beat_end)
			dev_warn(fg->dev, "IMA atomic write beat mismatch (%u vs %u)\n",
				 beat_start, beat_end);

		ret = 0;
release:
		rel_ret = qcom_fg_masked_write(fg, fg->mem_if_base,
					       MEM_IF_MEM_INTF_CFG,
					       MEM_IF_MEM_ACCESS_REQ_BIT |
					       MEM_IF_IACS_SLCT_BIT, 0);
		if (rel_ret)
			return rel_ret;
		if (!ret)
			return 0;
	}

	return ret;
}

/**
 * qcom_fg_ima_init() - Initialize MEM_IF for Interleaved Memory Access (IMA).
 * @fg: Fuel gauge device instance.
 *
 * Configures IACS_READY interrupt selection and clears any latched DMA or IMA
 * exceptions before SRAM transactions begin.
 *
 * Return: %0 on success, negative errno on failure.
 */
static int qcom_fg_ima_init(struct qcom_fg_gen3 *fg)
{
	int ret;

	/* Track IACS_READY rather than end-of-transaction */
	ret = qcom_fg_masked_write(fg, fg->mem_if_base, MEM_IF_IMA_CFG,
				   MEM_IF_IACS_INTR_SRC_SLCT_BIT,
				   MEM_IF_IACS_INTR_SRC_SLCT_BIT);
	if (ret)
		return ret;

	ret = qcom_fg_clear_dma_errors(fg);
	if (ret)
		return ret;

	ret = qcom_fg_clear_ima_errors(fg, true);
	if (ret && ret != -EAGAIN)
		return ret;

	return 0;
}

static int qcom_fg_memif_init(struct qcom_fg_gen3 *fg)
{
	lockdep_assert_held(&fg->sram_lock);

	if (fg->battery_missing)
		return 0;

	if (fg->use_dma)
		return qcom_fg_dma_init(fg);

	return qcom_fg_ima_init(fg);
}

/**
 * qcom_fg_sram_read() - Read bytes from FG SRAM via DMA or IMA.
 * @fg: Fuel gauge device instance.
 * @word: Starting 32-bit SRAM word index (0..255).
 * @offset: Starting byte offset within @word (0..3).
 * @buf: Destination buffer.
 * @len: Number of bytes to read.
 * @flags: Combination of FG_SRAM_* flags (e.g. %FG_SRAM_NO_WLOCK).
 *
 * Context: Process context. Takes and releases @fg->sram_lock.
 * Return: %0 on success, %-ENODATA if battery is missing, or negative errno.
 */
static int qcom_fg_sram_read(struct qcom_fg_gen3 *fg, u16 word, u8 offset,
			     u8 *buf, size_t len, unsigned int flags)
{
	int ret;

	if (word > FG_SRAM_ADDRESS_MAX || offset >= FG_SRAM_BYTES_PER_WORD || !len)
		return -EINVAL;

	mutex_lock(&fg->sram_lock);
	if (fg->battery_missing) {
		ret = -ENODATA;
		goto out_unlock;
	}

	if (!(flags & FG_SRAM_NO_WLOCK))
		pm_stay_awake(fg->dev);

	if (fg->use_dma)
		ret = qcom_fg_dma_rw(fg, word, offset, buf, len, false);
	else
		ret = qcom_fg_ima_rw(fg, word, offset, buf, len, false, false);

	if (!(flags & FG_SRAM_NO_WLOCK))
		pm_relax(fg->dev);
out_unlock:
	mutex_unlock(&fg->sram_lock);

	return ret;
}

/**
 * qcom_fg_sram_write() - Write up to 16 bytes to FG SRAM via DMA or IMA.
 * @fg: Fuel gauge device instance.
 * @word: Starting 32-bit SRAM word index (0..255).
 * @offset: Starting byte offset within @word (0..3).
 * @buf: Source buffer.
 * @len: Number of bytes to write (1..16).
 * @flags: Combination of FG_SRAM_* flags (%FG_SRAM_ATOMIC, %FG_SRAM_NO_WLOCK).
 *
 * When %FG_SRAM_ATOMIC is requested in IMA mode, synchronizes against the
 * SOC_UPDATE interrupt to land immediately after an FG algorithm cycle.
 * DMA mode skips the wait because DMA arbitration is already cycle-safe.
 *
 * Context: Process context. Takes and releases @fg->sram_lock.
 * Return: %0 on success, %-ENODATA if battery is missing, or negative errno.
 */
static int qcom_fg_sram_write(struct qcom_fg_gen3 *fg, u16 word, u8 offset,
			      const u8 *buf, size_t len, unsigned int flags)
{
	bool atomic = !fg->use_dma && (flags & FG_SRAM_ATOMIC) &&
		      fg->irqs[FG_IRQ_SOC_UPDATE] > 0;
	u8 tmp_buf[16];
	int ret;

	if (word > FG_SRAM_ADDRESS_MAX || offset >= FG_SRAM_BYTES_PER_WORD ||
	    !len || len > sizeof(tmp_buf))
		return -EINVAL;

	memcpy(tmp_buf, buf, len);

	mutex_lock(&fg->sram_lock);
	if (fg->battery_missing) {
		ret = -ENODATA;
		goto out_unlock;
	}

	if (!(flags & FG_SRAM_NO_WLOCK))
		pm_stay_awake(fg->dev);

	if (atomic) {
		reinit_completion(&fg->soc_update_comp);
		enable_irq(fg->irqs[FG_IRQ_SOC_UPDATE]);
		if (!wait_for_completion_timeout(&fg->soc_update_comp,
						 msecs_to_jiffies(3000))) {
			dev_warn(fg->dev, "Timed out waiting for SOC_UPDATE\n");
			ret = -ETIMEDOUT;
			goto out_irq;
		}
	}

	if (fg->use_dma)
		ret = qcom_fg_dma_rw(fg, word, offset, tmp_buf, len, true);
	else
		ret = qcom_fg_ima_rw(fg, word, offset, tmp_buf, len, true, atomic);

out_irq:
	if (atomic)
		disable_irq(fg->irqs[FG_IRQ_SOC_UPDATE]);
	if (!(flags & FG_SRAM_NO_WLOCK))
		pm_relax(fg->dev);
out_unlock:
	mutex_unlock(&fg->sram_lock);

	return ret;
}

/**
 * qcom_fg_sram_masked_write() - Read-modify-write a single byte in FG SRAM.
 * @fg: Fuel gauge device instance.
 * @word: 32-bit SRAM word index.
 * @offset: Byte offset within @word (0..3).
 * @mask: Bitmask of bits to modify.
 * @val: New bit values (masked by @mask).
 * @flags: Combination of FG_SRAM_* flags.
 *
 * Context: Process context. Takes and releases @fg->sram_lock.
 * Return: %0 on success, negative errno on failure.
 */
static int qcom_fg_sram_masked_write(struct qcom_fg_gen3 *fg, u16 word,
				     u8 offset, u8 mask, u8 val,
				     unsigned int flags)
{
	u8 buf[FG_SRAM_BYTES_PER_WORD];
	int ret;

	if (offset >= FG_SRAM_BYTES_PER_WORD)
		return -EINVAL;

	ret = qcom_fg_sram_read(fg, word, 0, buf, sizeof(buf), flags);
	if (ret)
		return ret;

	buf[offset] &= ~mask;
	buf[offset] |= val & mask;

	return qcom_fg_sram_write(fg, word, 0, buf, sizeof(buf), flags);
}

/*
 * SRAM Parameter Encode / Decode
 */
/**
 * qcom_fg_decode_param() - Decode a raw little-endian SRAM parameter value.
 * @p: SRAM parameter descriptor specifying codec and rational scaling.
 * @raw: Raw little-endian bytes assembled into a 32-bit integer.
 *
 * Return: Decoded value in the parameter's physical unit, or %-EINVAL.
 */
static int qcom_fg_decode_param(const struct qcom_fg_sram_param *p, u32 raw)
{
	switch (p->decode) {
	case FG_CODEC_VOLTAGE_15B:
		return div_u64((u64)(raw & GENMASK(14, 0)) * p->denmtr, p->numrtr);
	case FG_CODEC_VALUE_16B:
		return div_u64((u64)(u16)raw * p->denmtr, p->numrtr);
	case FG_CODEC_CC_SOC:
		return sign_extend32(div_s64((s64)(s32)raw * p->denmtr, p->numrtr), 31);
	case FG_CODEC_DEFAULT:
		return (int)raw;
	default:
		return -EINVAL;
	}
}

/**
 * qcom_fg_encode_param() - Encode a physical value into little-endian SRAM bytes.
 * @p: SRAM parameter descriptor specifying codec, offset, and rational scaling.
 * @val: Input value in the parameter's physical unit.
 * @buf: Destination byte buffer (at least @p->len bytes).
 *
 * Return: %0 on success, %-EINVAL if unsupported codec or underflowed voltage.
 */
static int qcom_fg_encode_param(const struct qcom_fg_sram_param *p, int val,
				u8 *buf)
{
	s64 raw;

	switch (p->encode) {
	case FG_CODEC_ENC_VOLTAGE:
		val += p->offset;
		if (val < 0)
			return -EINVAL;
		raw = div_u64((u64)val * p->numrtr, p->denmtr);
		break;
	case FG_CODEC_ENC_CURRENT:
	case FG_CODEC_ENC_DEFAULT:
		raw = div_s64((s64)val * p->numrtr, p->denmtr);
		break;
	default:
		return -EINVAL;
	}

	for (int i = 0; i < p->len; i++) {
		buf[i] = raw & 0xFF;
		raw >>= 8;
	}

	return 0;
}

/**
 * qcom_fg_get_sram_prop() - Read and decode an indexed SRAM parameter.
 * @fg: Fuel gauge device instance.
 * @id: Parameter identifier from &enum qcom_fg_sram_param_id.
 * @val: Output pointer for the decoded parameter value.
 *
 * Return: %0 on success, negative errno on invalid parameter or SRAM error.
 */
static int qcom_fg_get_sram_prop(struct qcom_fg_gen3 *fg,
				 enum qcom_fg_sram_param_id id, int *val)
{
	const struct qcom_fg_sram_param *p = &fg->sp[id];
	u8 buf[4] = {};
	u32 raw = 0;
	int ret;

	if (!p->len || p->len > sizeof(buf) || p->decode == FG_CODEC_NONE)
		return -EINVAL;

	ret = qcom_fg_sram_read(fg, p->addr_word, p->addr_byte, buf, p->len,
				FG_SRAM_DEFAULT);
	if (ret)
		return ret;

	for (int i = 0; i < p->len; i++)
		raw |= (u32)buf[i] << (8 * i);

	*val = qcom_fg_decode_param(p, raw);
	return 0;
}

/**
 * qcom_fg_set_sram_prop() - Encode and write an indexed SRAM parameter.
 * @fg: Fuel gauge device instance.
 * @id: Parameter identifier from &enum qcom_fg_sram_param_id.
 * @val: Value to encode in the parameter's physical unit.
 * @flags: Combination of FG_SRAM_* flags.
 *
 * Return: %0 on success, negative errno on invalid parameter or SRAM error.
 */
static int qcom_fg_set_sram_prop(struct qcom_fg_gen3 *fg,
				 enum qcom_fg_sram_param_id id, int val,
				 unsigned int flags)
{
	const struct qcom_fg_sram_param *p = &fg->sp[id];
	u8 buf[4] = {};
	int ret;

	if (!p->len || p->len > sizeof(buf) || p->encode == FG_CODEC_NONE)
		return -EINVAL;

	ret = qcom_fg_encode_param(p, val, buf);
	if (ret)
		return ret;

	return qcom_fg_sram_write(fg, p->addr_word, p->addr_byte, buf, p->len,
				  flags);
}

/*
 * Hardware Measurement Helpers
 */
/**
 * qcom_fg_get_msoc_raw() - Read monotonic SOC with shadow register verification.
 * @fg: Fuel gauge device instance.
 * @val: Output raw SOC byte (0..255).
 *
 * Reads BATT_SOC_MONOTONIC_SOC and its adjacent shadow copy up to five times
 * until both bytes match.
 *
 * Return: %0 on success, %-EIO if shadow registers fail to converge, or negative errno.
 */
static int qcom_fg_get_msoc_raw(struct qcom_fg_gen3 *fg, int *val)
{
	u8 cap[2];
	int ret;

	for (int i = 0; i < FG_SHADOW_READ_RETRIES; i++) {
		ret = qcom_fg_read(fg, fg->batt_soc_base,
				   BATT_SOC_MONOTONIC_SOC, cap, 2);
		if (ret)
			return ret;

		if (cap[0] == cap[1]) {
			*val = cap[0];
			return 0;
		}
	}

	dev_err(fg->dev, "MSOC shadow registers did not converge\n");
	return -EIO;
}

/**
 * qcom_fg_get_msoc() - Read monotonic state of charge scaled to 0..100%.
 * @fg: Fuel gauge device instance.
 * @msoc: Output percentage in [0, 100].
 *
 * Maps raw 0 and 255 directly to 0% and 100%, scaling intermediate values
 * 1..254 across 1..99% to keep crisp empty/full endpoints.
 *
 * Return: %0 on success, negative errno on failure.
 */
static int qcom_fg_get_msoc(struct qcom_fg_gen3 *fg, int *msoc)
{
	int raw, ret;

	ret = qcom_fg_get_msoc_raw(fg, &raw);
	if (ret)
		return ret;

	if (raw == FG_FULL_SOC_RAW)
		*msoc = FG_FULL_CAPACITY;
	else if (raw == 0)
		*msoc = 0;
	else
		*msoc = DIV_ROUND_CLOSEST((raw - 1) * (FG_FULL_CAPACITY - 2),
					  FG_FULL_SOC_RAW - 2) + 1;

	return 0;
}

/**
 * qcom_fg_get_voltage() - Read battery voltage with shadow register verification.
 * @fg: Fuel gauge device instance.
 * @val: Output battery voltage in microvolts.
 *
 * Retries up to five times until VBATT and its shadow copy match, handling
 * big-endian byte order on PMI8998 v1 silicon.
 *
 * Return: %0 on success, %-EIO on convergence failure, or negative errno.
 */
static int qcom_fg_get_voltage(struct qcom_fg_gen3 *fg, int *val)
{
	u8 buf[2], buf_cp[2];
	u16 raw;
	int i, ret;

	for (i = 0; i < FG_SHADOW_READ_RETRIES; i++) {
		ret = qcom_fg_read(fg, fg->batt_info_base, BATT_INFO_VBATT_LSB,
				   buf, 2);
		if (ret)
			return ret;

		ret = qcom_fg_read(fg, fg->batt_info_base, BATT_INFO_VBATT_LSB_CP,
				   buf_cp, 2);
		if (ret)
			return ret;

		if (buf[0] == buf_cp[0] && buf[1] == buf_cp[1])
			break;
	}
	if (i == FG_SHADOW_READ_RETRIES) {
		dev_err(fg->dev, "VBATT shadow registers did not converge\n");
		return -EIO;
	}

	if (fg->wa_flags & FG_WA_PMI8998_V1_REV)
		raw = get_unaligned_be16(buf);
	else
		raw = get_unaligned_le16(buf);

	*val = div_u64((u64)raw * FG_VBATT_NUMR, FG_SCALE_DENR);
	return 0;
}

/**
 * qcom_fg_get_current() - Read battery current with shadow register verification.
 * @fg: Fuel gauge device instance.
 * @val: Output battery current in microamps (positive while charging, negative
 *       while discharging).
 *
 * Retries up to five times until IBATT and its shadow copy match, handles
 * PMI8998 v1 big-endian byte order, and negates the hardware sign convention.
 *
 * Return: %0 on success, %-EIO on convergence failure, or negative errno.
 */
static int qcom_fg_get_current(struct qcom_fg_gen3 *fg, int *val)
{
	u8 buf[2], buf_cp[2];
	s32 raw;
	int i, ret;

	for (i = 0; i < FG_SHADOW_READ_RETRIES; i++) {
		ret = qcom_fg_read(fg, fg->batt_info_base, BATT_INFO_IBATT_LSB,
				   buf, 2);
		if (ret)
			return ret;

		ret = qcom_fg_read(fg, fg->batt_info_base, BATT_INFO_IBATT_LSB_CP,
				   buf_cp, 2);
		if (ret)
			return ret;

		if (buf[0] == buf_cp[0] && buf[1] == buf_cp[1])
			break;
	}
	if (i == FG_SHADOW_READ_RETRIES) {
		dev_err(fg->dev, "IBATT shadow registers did not converge\n");
		return -EIO;
	}

	if (fg->wa_flags & FG_WA_PMI8998_V1_REV)
		raw = sign_extend32(get_unaligned_be16(buf), 15);
	else
		raw = sign_extend32(get_unaligned_le16(buf), 15);

	/*
	 * Hardware reports positive current for discharging and negative for
	 * charging; negate to match Linux power_supply sign convention.
	 */
	*val = -div_s64((s64)raw * FG_IBATT_NUMR, FG_SCALE_DENR);
	return 0;
}

/**
 * qcom_fg_get_temperature() - Read battery thermistor temperature.
 * @fg: Fuel gauge device instance.
 * @val: Output temperature in tenths of a degree Celsius.
 *
 * Converts the 11-bit 0.25 K Kelvin register directly to deci-degrees Celsius
 * to preserve sub-degree resolution.
 *
 * Return: %0 on success, negative errno on failure.
 */
static int qcom_fg_get_temperature(struct qcom_fg_gen3 *fg, int *val)
{
	u8 buf[2];
	int raw, ret;

	ret = qcom_fg_read(fg, fg->batt_info_base, BATT_INFO_BATT_TEMP_LSB,
			   buf, 2);
	if (ret)
		return ret;

	/* 11-bit unsigned Kelvin in 0.25 K steps -> deci-degrees Celsius */
	raw = ((buf[1] & BATT_INFO_BATT_TEMP_MSB_MASK) << 8) | buf[0];
	*val = DIV_ROUND_CLOSEST((raw - 273 * 4) * 10, 4);
	return 0;
}

/**
 * qcom_fg_get_health() - Decode battery thermal health from JEITA status bits.
 * @fg: Fuel gauge device instance.
 * @val: Output POWER_SUPPLY_HEALTH_* value.
 *
 * Return: %0 on success, negative errno on failure.
 */
static int qcom_fg_get_health(struct qcom_fg_gen3 *fg, int *val)
{
	u8 sts;
	int ret;

	if (fg->battery_missing) {
		*val = POWER_SUPPLY_HEALTH_NO_BATTERY;
		return 0;
	}

	ret = qcom_fg_read(fg, fg->batt_info_base, BATT_INFO_BATT_TEMP_STS,
			   &sts, 1);
	if (ret)
		return ret;

	if (sts & BATT_INFO_JEITA_TOO_HOT_BIT)
		*val = POWER_SUPPLY_HEALTH_OVERHEAT;
	else if (sts & BATT_INFO_JEITA_HOT_BIT)
		*val = POWER_SUPPLY_HEALTH_WARM;
	else if (sts & BATT_INFO_JEITA_TOO_COLD_BIT)
		*val = POWER_SUPPLY_HEALTH_COLD;
	else if (sts & BATT_INFO_JEITA_COLD_BIT)
		*val = POWER_SUPPLY_HEALTH_COOL;
	else
		*val = POWER_SUPPLY_HEALTH_GOOD;

	return 0;
}

/**
 * qcom_fg_get_jeita_threshold() - Read a hardware JEITA temperature threshold.
 * @fg: Fuel gauge device instance.
 * @psp: Temperature threshold property (TEMP_MIN, TEMP_ALERT_MIN/MAX, TEMP_MAX).
 * @val: Output threshold in tenths of a degree Celsius.
 *
 * Return: %0 on success, %-EINVAL for unsupported @psp, or negative errno.
 */
static int qcom_fg_get_jeita_threshold(struct qcom_fg_gen3 *fg,
				       enum power_supply_property psp, int *val)
{
	u8 reg, raw;
	int ret;

	switch (psp) {
	case POWER_SUPPLY_PROP_TEMP_MIN:
		reg = BATT_INFO_JEITA_TOO_COLD;
		break;
	case POWER_SUPPLY_PROP_TEMP_ALERT_MIN:
		reg = BATT_INFO_JEITA_COLD;
		break;
	case POWER_SUPPLY_PROP_TEMP_ALERT_MAX:
		reg = BATT_INFO_JEITA_HOT;
		break;
	case POWER_SUPPLY_PROP_TEMP_MAX:
		reg = BATT_INFO_JEITA_TOO_HOT;
		break;
	default:
		return -EINVAL;
	}

	ret = qcom_fg_read(fg, fg->batt_info_base, reg, &raw, 1);
	if (ret)
		return ret;

	/* 0.5 degC resolution, base -30 degC -> deci-degrees Celsius */
	*val = (int)raw * 5 - 300;
	return 0;
}

/**
 * qcom_fg_set_jeita_threshold() - Program a hardware JEITA temperature register.
 * @fg: Fuel gauge device instance.
 * @reg: BATT_INFO_JEITA_* register offset.
 * @degc: Threshold temperature in degrees Celsius ([-30, 97]).
 *
 * Return: %0 on success, %-EINVAL if out of range, or negative errno.
 */
static int qcom_fg_set_jeita_threshold(struct qcom_fg_gen3 *fg, u8 reg,
				       int degc)
{
	u8 raw;

	if (degc < FG_JEITA_MIN_DEGC || degc > FG_JEITA_MAX_DEGC)
		return -EINVAL;

	raw = (degc - FG_JEITA_MIN_DEGC) * 2;
	return qcom_fg_write(fg, fg->batt_info_base, reg, &raw, 1);
}

/**
 * qcom_fg_get_batt_id() - Read and cache battery ID resistance via RRADC.
 * @fg: Fuel gauge device instance.
 * @ohms: Output battery ID resistance in ohms.
 *
 * Temporarily disables battery-missing detection from BATT_ID during the RRADC
 * conversion and waits FG_BMD_EN_DELAY_MS before re-enabling it to prevent
 * spurious battery-missing interrupts. Result is cached until battery removal.
 *
 * Context: Process context. May sleep. Takes and releases @fg->batt_id_lock.
 * Return: %0 on success, negative errno on failure.
 */
static int qcom_fg_get_batt_id(struct qcom_fg_gen3 *fg, int *ohms)
{
	int ret, re_ret;

	mutex_lock(&fg->batt_id_lock);
	if (fg->batt_id_ohms > 0) {
		*ohms = fg->batt_id_ohms;
		mutex_unlock(&fg->batt_id_lock);
		return 0;
	}

	/* Disable BMD during BATT_ID ADC conversion to avoid false missing IRQ */
	ret = qcom_fg_masked_write(fg, fg->batt_info_base,
				   BATT_INFO_BATT_MISS_CFG,
				   BATT_INFO_BM_FROM_BATT_ID_BIT, 0);
	if (ret)
		goto unlock;

	ret = iio_read_channel_processed(fg->batt_id_chan, ohms);
	msleep(FG_BMD_EN_DELAY_MS);

	re_ret = qcom_fg_masked_write(fg, fg->batt_info_base,
				      BATT_INFO_BATT_MISS_CFG,
				      BATT_INFO_BM_FROM_BATT_ID_BIT,
				      BATT_INFO_BM_FROM_BATT_ID_BIT);
	if (!ret && !re_ret && *ohms > 0)
		fg->batt_id_ohms = *ohms;
	if (!ret)
		ret = re_ret;

unlock:
	mutex_unlock(&fg->batt_id_lock);
	return ret;
}

/**
 * qcom_fg_is_batt_empty() - Check whether hardware reports an empty battery.
 * @fg: Fuel gauge device instance.
 *
 * Requires MSOC_EMPTY_BIT to be latched and, when a cutoff voltage is known,
 * verifies that live battery voltage has dropped below cutoff.
 *
 * Return: %true if the battery should be reported as 0%, %false otherwise.
 */
static bool qcom_fg_is_batt_empty(struct qcom_fg_gen3 *fg)
{
	u8 sts;
	int vbatt_uv, ret;

	ret = qcom_fg_read(fg, fg->batt_soc_base, BATT_SOC_INT_RT_STS, &sts, 1);
	if (ret || !(sts & BATT_SOC_MSOC_EMPTY_BIT))
		return false;

	if (fg->cutoff_volt_mv <= 0)
		return true;

	ret = qcom_fg_get_voltage(fg, &vbatt_uv);
	if (ret)
		return false;

	return vbatt_uv < fg->cutoff_volt_mv * 1000;
}

/**
 * qcom_fg_get_charge_full_design() - Read nominal design capacity in uAh.
 * @fg: Fuel gauge device instance.
 * @uah: Output design capacity in microamp-hours.
 *
 * Reads SRAM NOM_CAP_WORD (mAh) first and falls back to monitored-battery
 * charge-full-design-microamp-hours if unavailable.
 *
 * Return: %0 on success, %-ENODATA or negative errno on failure.
 */
static int qcom_fg_get_charge_full_design(struct qcom_fg_gen3 *fg, int *uah)
{
	u8 buf[2];
	u16 nom_mah;
	int ret;

	ret = qcom_fg_sram_read(fg, FG_SRAM_NOM_CAP_WORD, 0, buf, sizeof(buf),
				FG_SRAM_DEFAULT);
	if (!ret) {
		nom_mah = get_unaligned_le16(buf);
		if (nom_mah > 0) {
			*uah = nom_mah * 1000;
			return 0;
		}
	}

	if (fg->batt_info && fg->batt_info->charge_full_design_uah > 0) {
		*uah = fg->batt_info->charge_full_design_uah;
		return 0;
	}

	return ret ? ret : -ENODATA;
}

/**
 * qcom_fg_cap_within_bounds() - Check whether a learned capacity is plausible.
 * @cap_uah: Candidate battery capacity in microamp-hours.
 * @nom_uah: Nominal design capacity in microamp-hours (0 if unknown).
 *
 * Matches downstream's +/-50% guard around nominal capacity so corrupted or
 * uninitialized SRAM backup words are ignored.
 *
 * Return: %true if @cap_uah is positive and within 50% of @nom_uah.
 */
static bool qcom_fg_cap_within_bounds(int cap_uah, int nom_uah)
{
	if (cap_uah <= 0)
		return false;

	if (nom_uah > 0 && abs(cap_uah - nom_uah) > nom_uah / 2)
		return false;

	return true;
}

/**
 * qcom_fg_get_charge_full() - Read learned/active full charge capacity in uAh.
 * @fg: Fuel gauge device instance.
 * @uah: Output full capacity in microamp-hours.
 *
 * Checks backup ACT_BATT_CAP_BKUP_WORD (word 74) first because bootloaders
 * reset runtime ACT_BATT_CAP_WORD (word 117) to nominal capacity on warm
 * reboot while preserving word 74 in battery-backed SRAM. Falls back to
 * ACT_BATT_CAP_WORD and finally nominal design capacity.
 *
 * Return: %0 on success, negative errno on failure.
 */
static int qcom_fg_get_charge_full(struct qcom_fg_gen3 *fg, int *uah)
{
	int nom_uah = 0;
	u8 buf[2];
	u16 act_mah;
	int ret;

	mutex_lock(&fg->cl.lock);
	if (fg->cl.learned_cc_uah > 0) {
		*uah = fg->cl.learned_cc_uah;
		mutex_unlock(&fg->cl.lock);
		return 0;
	}
	mutex_unlock(&fg->cl.lock);

	qcom_fg_get_charge_full_design(fg, &nom_uah);

	ret = qcom_fg_sram_read(fg, FG_SRAM_ACT_BATT_CAP_BKUP_WORD, 0, buf,
				sizeof(buf), FG_SRAM_DEFAULT);
	if (!ret) {
		act_mah = get_unaligned_le16(buf);
		if (qcom_fg_cap_within_bounds(act_mah * 1000, nom_uah)) {
			*uah = act_mah * 1000;
			return 0;
		}
	}

	ret = qcom_fg_sram_read(fg, FG_SRAM_ACT_BATT_CAP_WORD, 0, buf,
				sizeof(buf), FG_SRAM_DEFAULT);
	if (!ret) {
		act_mah = get_unaligned_le16(buf);
		if (act_mah > 0) {
			*uah = act_mah * 1000;
			return 0;
		}
	}

	return qcom_fg_get_charge_full_design(fg, uah);
}

/**
 * qcom_fg_get_charge_counter() - Compute coulomb-counted remaining charge in uAh.
 * @fg: Fuel gauge device instance.
 * @uah: Output remaining charge in microamp-hours.
 *
 * Scales the 30-bit fixed-point SRAM CC_SOC_SW value against full capacity.
 *
 * Return: %0 on success, negative errno on failure.
 */
static int qcom_fg_get_charge_counter(struct qcom_fg_gen3 *fg, int *uah)
{
	int cc_soc, full_uah, ret;

	ret = qcom_fg_get_sram_prop(fg, FG_SRAM_CC_SOC_SW, &cc_soc);
	if (ret)
		return ret;

	ret = qcom_fg_get_charge_full(fg, &full_uah);
	if (ret)
		return ret;

	*uah = div_s64((s64)cc_soc * full_uah, FG_CC_SOC_30BIT);
	return 0;
}

/**
 * qcom_fg_get_resistance() - Read total battery internal resistance (ESR + Rslow).
 * @fg: Fuel gauge device instance.
 * @uohm: Output internal resistance in microohms.
 *
 * Return: %0 on success, negative errno on failure.
 */
static int qcom_fg_get_resistance(struct qcom_fg_gen3 *fg, int *uohm)
{
	int esr, rslow, ret;

	ret = qcom_fg_get_sram_prop(fg, FG_SRAM_ESR, &esr);
	if (ret)
		return ret;

	ret = qcom_fg_get_sram_prop(fg, FG_SRAM_RSLOW, &rslow);
	if (ret)
		return ret;

	*uohm = esr + rslow;
	return 0;
}

/**
 * qcom_fg_get_cycle_count() - Read aggregate charge cycle count from SRAM.
 * @fg: Fuel gauge device instance.
 * @cycles: Output average cycle count across all eight SOC buckets.
 *
 * Return: %0 on success, negative errno on failure.
 */
static int qcom_fg_get_cycle_count(struct qcom_fg_gen3 *fg, int *cycles)
{
	__le16 buckets[FG_SRAM_CYCLE_BUCKETS];
	unsigned int sum = 0;
	int ret;

	ret = qcom_fg_sram_read(fg, FG_SRAM_CYCLE_COUNT_WORD, 0,
				(u8 *)buckets, sizeof(buckets), FG_SRAM_DEFAULT);
	if (ret)
		return ret;

	for (int i = 0; i < FG_SRAM_CYCLE_BUCKETS; i++)
		sum += le16_to_cpu(buckets[i]);

	*cycles = sum / FG_SRAM_CYCLE_BUCKETS;
	return 0;
}

/*
 * Hardware Configuration, ESR & PM660 Calibration
 */
/**
 * qcom_fg_set_esr_timer() - Configure ESR extraction cycle timers in SRAM.
 * @fg: Fuel gauge device instance.
 * @cycles_init: Initial retry cycle count (skipped if negative).
 * @cycles_max: Maximum cycle interval (skipped if negative).
 * @charging: %true to program charging timers, %false for discharging timers.
 * @flags: Combination of FG_SRAM_* flags.
 *
 * Return: %0 on success, negative errno on SRAM write failure.
 */
static int qcom_fg_set_esr_timer(struct qcom_fg_gen3 *fg, int cycles_init,
				 int cycles_max, bool charging,
				 unsigned int flags)
{
	enum qcom_fg_sram_param_id max_id, init_id;
	int ret;

	if (cycles_init < 0 || cycles_max < 0)
		return 0;

	max_id = charging ? FG_SRAM_ESR_TIMER_CHG_MAX : FG_SRAM_ESR_TIMER_DISCHG_MAX;
	init_id = charging ? FG_SRAM_ESR_TIMER_CHG_INIT : FG_SRAM_ESR_TIMER_DISCHG_INIT;

	ret = qcom_fg_set_sram_prop(fg, max_id, cycles_max, flags);
	if (ret)
		return ret;

	return qcom_fg_set_sram_prop(fg, init_id, cycles_init, flags);
}

/**
 * qcom_fg_esr_validate() - Clamp SRAM ESR to a minimum floor.
 * @fg: Fuel gauge device instance.
 *
 * Prevents unrealistically low ESR readings from distorting OCV/SOC estimation.
 *
 * Return: %0 on success, negative errno on SRAM access failure.
 */
static int qcom_fg_esr_validate(struct qcom_fg_gen3 *fg)
{
	const struct qcom_fg_sram_param *p = &fg->sp[FG_SRAM_ESR];
	int esr_uohm, clamp_uohm, ret;
	u64 raw;

	ret = qcom_fg_get_sram_prop(fg, FG_SRAM_ESR, &esr_uohm);
	if (ret)
		return ret;

	if (esr_uohm >= FG_DEFAULT_ESR_CLAMP_UOHM)
		return 0;

	/* Round up to the next representable SRAM step so decode >= floor */
	raw = DIV_ROUND_UP_ULL((u64)FG_DEFAULT_ESR_CLAMP_UOHM * p->numrtr,
			       p->denmtr);
	clamp_uohm = DIV_ROUND_UP_ULL(raw * p->denmtr, p->numrtr);

	return qcom_fg_set_sram_prop(fg, FG_SRAM_ESR, clamp_uohm,
				     FG_SRAM_DEFAULT);
}

/**
 * qcom_fg_lerp() - Piecewise linear interpolation over an ascending table.
 * @pts: Sorted array of (x, y) calibration points.
 * @n: Number of entries in @pts (must be >= 1).
 * @x: Input coordinate, clamped to the table endpoints.
 *
 * Return: Interpolated y value.
 */
static s32 qcom_fg_lerp(const struct qcom_fg_pt *pts, size_t n, s32 x)
{
	if (x <= pts[0].x)
		return pts[0].y;
	if (x >= pts[n - 1].x)
		return pts[n - 1].y;

	for (size_t i = 1; i < n; i++) {
		if (x < pts[i].x) {
			s64 num = (s64)(pts[i].y - pts[i - 1].y) *
				  (x - pts[i - 1].x);
			return pts[i - 1].y + div_s64(num, pts[i].x - pts[i - 1].x);
		}
	}

	return pts[n - 1].y;
}

/**
 * qcom_fg_adjust_timebase() - Calibrate PM660 TSMC oscillator timebase.
 * @fg: Fuel gauge device instance.
 *
 * Implements PM660_TSMC_OSC_WA by reading the PMIC die temperature via RRADC,
 * interpolating pm660_tsmc_osc_table, and updating FG_SRAM_TIMEBASE. No-op on
 * unaffected PMICs.
 *
 * Return: %0 on success, negative errno on IIO or SRAM error.
 */
static int qcom_fg_adjust_timebase(struct qcom_fg_gen3 *fg)
{
	int die_temp_mc, ret;
	s32 timebase;

	if (!(fg->wa_flags & FG_WA_PM660_TSMC_OSC) || !fg->die_temp_chan)
		return 0;

	ret = iio_read_channel_processed(fg->die_temp_chan, &die_temp_mc);
	if (ret) {
		dev_err(fg->dev, "Failed to read PM660 die temp: %d\n", ret);
		return ret;
	}

	timebase = qcom_fg_lerp(pm660_tsmc_osc_table,
				ARRAY_SIZE(pm660_tsmc_osc_table),
				die_temp_mc / 1000);

	return qcom_fg_set_sram_prop(fg, FG_SRAM_TIMEBASE, timebase,
				     FG_SRAM_DEFAULT);
}

/**
 * qcom_fg_set_recharge_voltage() - Program hardware recharge voltage threshold.
 * @fg: Fuel gauge device instance.
 * @volt_mv: Recharge threshold in millivolts.
 * @flags: Combination of FG_SRAM_* flags.
 *
 * Skips redundant writes via @fg->last_recharge_volt_mv and is a no-op on
 * PMI8998 v1 where RECHARGE_VBATT_THR is absent.
 *
 * Context: Process context. Expects @fg->charge_full_lock to be held.
 * Return: %0 on success, negative errno on SRAM write failure.
 */
static int qcom_fg_set_recharge_voltage(struct qcom_fg_gen3 *fg, int volt_mv,
					unsigned int flags)
{
	int ret;

	lockdep_assert_held(&fg->charge_full_lock);

	if (fg->wa_flags & FG_WA_PMI8998_V1_REV)
		return 0;

	if (volt_mv <= 0 || volt_mv == fg->last_recharge_volt_mv)
		return 0;

	ret = qcom_fg_set_sram_prop(fg, FG_SRAM_RECHARGE_VBATT_THR, volt_mv,
				    flags);
	if (!ret)
		fg->last_recharge_volt_mv = volt_mv;

	return ret;
}

/*
 * Hold-SOC-While-Full, Capacity Learning & Charger Status Synchronization
 */
/**
 * qcom_fg_get_charger_state() - Query status and online state from linked charger.
 * @fg: Fuel gauge device instance.
 * @status: Output POWER_SUPPLY_STATUS_* value.
 * @online: Output whether an external power source is online.
 *
 * Acquires and immediately releases the referenced power-supplies handle so
 * the charger module is not pinned across probe order or dynamic reloads.
 */
static void qcom_fg_get_charger_state(struct qcom_fg_gen3 *fg, int *status,
				      bool *online)
{
	struct power_supply *chg_psy;
	union power_supply_propval val;
	int ret;

	*status = POWER_SUPPLY_STATUS_UNKNOWN;
	*online = false;

	chg_psy = power_supply_get_by_reference(dev_fwnode(fg->dev),
						"power-supplies");
	if (IS_ERR_OR_NULL(chg_psy))
		return;

	ret = power_supply_get_property(chg_psy, POWER_SUPPLY_PROP_STATUS, &val);
	if (!ret)
		*status = val.intval;

	ret = power_supply_get_property(chg_psy, POWER_SUPPLY_PROP_ONLINE, &val);
	if (!ret)
		*online = !!val.intval;
	else
		*online = (*status == POWER_SUPPLY_STATUS_CHARGING ||
			   *status == POWER_SUPPLY_STATUS_FULL);

	power_supply_put(chg_psy);
}

/**
 * qcom_fg_prime_cc_soc_sw() - Write a reference value into SRAM CC_SOC_SW.
 * @fg: Fuel gauge device instance.
 * @cc_soc_sw: 30-bit fixed-point coulomb-counter SOC value.
 *
 * Return: %0 on success, negative errno on SRAM write failure.
 */
static int qcom_fg_prime_cc_soc_sw(struct qcom_fg_gen3 *fg, u32 cc_soc_sw)
{
	const struct qcom_fg_sram_param *p = &fg->sp[FG_SRAM_CC_SOC_SW];
	u8 buf[4];

	put_unaligned_le32(cc_soc_sw, buf);
	return qcom_fg_sram_write(fg, p->addr_word, p->addr_byte, buf, p->len,
				  FG_SRAM_ATOMIC);
}

/**
 * qcom_fg_save_learned_cap() - Persist learned capacity to backup and active SRAM.
 * @fg: Fuel gauge device instance.
 *
 * Writes the learned capacity in mAh to both ACT_BATT_CAP_BKUP_WORD (word 74,
 * preserved across warm reboots) and ACT_BATT_CAP_WORD (word 117, consumed by
 * the hardware coulomb counter).
 *
 * Context: Process context. Expects @fg->cl.lock to be held.
 * Return: %0 on success, negative errno on invalid state or SRAM write failure.
 */
static int qcom_fg_save_learned_cap(struct qcom_fg_gen3 *fg)
{
	u8 buf[2];
	u16 cc_mah;
	int ret;

	lockdep_assert_held(&fg->cl.lock);

	if (fg->battery_missing || fg->cl.learned_cc_uah <= 0)
		return -EPERM;

	cc_mah = div_u64(fg->cl.learned_cc_uah, 1000);
	put_unaligned_le16(cc_mah, buf);

	ret = qcom_fg_sram_write(fg, FG_SRAM_ACT_BATT_CAP_BKUP_WORD, 0,
				 buf, sizeof(buf), FG_SRAM_DEFAULT);
	if (ret)
		return ret;

	return qcom_fg_sram_write(fg, FG_SRAM_ACT_BATT_CAP_WORD, 0,
				  buf, sizeof(buf), FG_SRAM_DEFAULT);
}

/**
 * qcom_fg_cap_learning_init() - Load nominal and backed-up learned capacity.
 * @fg: Fuel gauge device instance.
 *
 * Initializes @fg->cl from NOM_CAP_WORD / monitored-battery and restores a
 * valid learned capacity from ACT_BATT_CAP_BKUP_WORD (word 74) into runtime
 * ACT_BATT_CAP_WORD (word 117). Leaves word 74 untouched when unlearned (0).
 *
 * Context: Process context. Takes and releases @fg->cl.lock.
 * Return: %0 on success, negative errno on SRAM error.
 */
static int qcom_fg_cap_learning_init(struct qcom_fg_gen3 *fg)
{
	int nom_uah = 0, ret;
	s64 learned_uah;
	u8 buf[2];
	u16 bkup_mah;

	if (fg->battery_missing)
		return 0;

	ret = qcom_fg_get_charge_full_design(fg, &nom_uah);
	if (ret)
		return ret;

	mutex_lock(&fg->cl.lock);
	if (fg->battery_missing) {
		ret = 0;
		goto out_unlock;
	}

	ret = qcom_fg_sram_read(fg, FG_SRAM_ACT_BATT_CAP_BKUP_WORD, 0,
				buf, sizeof(buf), FG_SRAM_DEFAULT);
	if (ret)
		goto out_unlock;

	learned_uah = nom_uah;
	bkup_mah = get_unaligned_le16(buf);
	if (qcom_fg_cap_within_bounds(bkup_mah * 1000, nom_uah)) {
		learned_uah = (s64)bkup_mah * 1000;
		ret = qcom_fg_sram_write(fg, FG_SRAM_ACT_BATT_CAP_WORD,
					 0, buf, sizeof(buf),
					 FG_SRAM_DEFAULT);
	}

	fg->cl.nom_cap_uah = nom_uah;
	fg->cl.learned_cc_uah = learned_uah;
	fg->cl.active = false;
	fg->cl.init_cc_uah = 0;
	fg->cl.final_cc_uah = 0;
	fg->cl.last_chg_status = POWER_SUPPLY_STATUS_UNKNOWN;
	fg->cl.last_input_present = false;

out_unlock:
	mutex_unlock(&fg->cl.lock);

	return ret;
}

static bool qcom_fg_cl_temp_valid(struct qcom_fg_gen3 *fg)
{
	int temp;

	if (qcom_fg_get_temperature(fg, &temp))
		return false;

	return temp >= FG_CL_MIN_TEMP_DECIDEGC &&
	       temp <= FG_CL_MAX_TEMP_DECIDEGC;
}

/**
 * qcom_fg_cap_learning_begin() - Start a capacity learning cycle.
 * @fg: Fuel gauge device instance.
 * @batt_soc: 32-bit SRAM BATT_SOC value at charge start.
 *
 * Only starts when battery SOC is at or below %FG_CL_START_SOC so the cycle
 * spans a deep charge. Primes CC_SOC_SW to match @batt_soc as the integration
 * baseline.
 *
 * Context: Process context. Expects @fg->cl.lock to be held.
 * Return: %0 if learning started, %-EINVAL if SOC is too high, or negative errno.
 */
static int qcom_fg_cap_learning_begin(struct qcom_fg_gen3 *fg, u32 batt_soc)
{
	u32 batt_soc_msb = batt_soc >> 24;
	s64 init_cc_uah;
	u32 cc_soc_sw;
	int ret;

	lockdep_assert_held(&fg->cl.lock);

	if (DIV_ROUND_CLOSEST(batt_soc_msb * FG_FULL_CAPACITY,
			      FG_FULL_SOC_RAW) > FG_CL_START_SOC)
		return -EINVAL;

	init_cc_uah = div_u64((u64)fg->cl.learned_cc_uah * batt_soc_msb,
			      FG_FULL_SOC_RAW);
	cc_soc_sw = div_u64((u64)batt_soc * FG_CC_SOC_30BIT, U32_MAX);

	ret = qcom_fg_prime_cc_soc_sw(fg, cc_soc_sw);
	if (ret)
		return ret;

	fg->cl.init_cc_uah = init_cc_uah;
	fg->cl.init_cc_soc_sw = cc_soc_sw;
	dev_dbg(fg->dev, "Capacity learning started at SOC=%u%% (init_cc=%lld uAh)\n",
		DIV_ROUND_CLOSEST(batt_soc_msb * FG_FULL_CAPACITY, FG_FULL_SOC_RAW),
		fg->cl.init_cc_uah);
	return 0;
}

/**
 * qcom_fg_cap_learning_done() - Finalize a completed capacity learning cycle.
 * @fg: Fuel gauge device instance.
 *
 * Computes the integrated charge across the cycle from CC_SOC_SW, rejects
 * cycles with less than %FG_CL_MIN_DELTA_PCT delta, clamps per-cycle change to
 * [-10%, +0.5%] and +/-50% of nominal capacity, and persists the updated
 * learned capacity to SRAM.
 *
 * Context: Process context. Expects @fg->cl.lock to be held.
 * Return: %0 on success, %-ERANGE if delta is too small, or negative errno.
 */
static int qcom_fg_cap_learning_done(struct qcom_fg_gen3 *fg)
{
	s64 cc_soc_delta_pct, delta_cc_uah, max_inc, min_dec, old_cap;
	int cc_soc_sw, ret;

	lockdep_assert_held(&fg->cl.lock);

	ret = qcom_fg_get_sram_prop(fg, FG_SRAM_CC_SOC_SW, &cc_soc_sw);
	if (ret)
		return ret;

	cc_soc_delta_pct = div64_s64(((s64)cc_soc_sw - (s64)fg->cl.init_cc_soc_sw) *
				     FG_FULL_CAPACITY, FG_CC_SOC_30BIT);
	if (cc_soc_delta_pct < FG_CL_MIN_DELTA_PCT) {
		dev_dbg(fg->dev, "Capacity learning skipped: cc_soc_delta=%lld%%\n",
			cc_soc_delta_pct);
		return -ERANGE;
	}

	delta_cc_uah = div64_s64(fg->cl.learned_cc_uah * cc_soc_delta_pct,
				 FG_FULL_CAPACITY);
	fg->cl.final_cc_uah = fg->cl.init_cc_uah + delta_cc_uah;

	ret = qcom_fg_prime_cc_soc_sw(fg, FG_CC_SOC_30BIT);
	if (ret)
		return ret;

	old_cap = fg->cl.learned_cc_uah;
	max_inc = div64_s64(old_cap * (1000 + FG_CL_MAX_INC_DECIPCT), 1000);
	min_dec = div64_s64(old_cap * (1000 - FG_CL_MAX_DEC_DECIPCT), 1000);
	fg->cl.learned_cc_uah = clamp(fg->cl.final_cc_uah, min_dec, max_inc);

	if (fg->cl.nom_cap_uah > 0) {
		s64 nom_half = fg->cl.nom_cap_uah / 2;
		s64 nom_min = DIV_ROUND_UP_ULL(nom_half, 1000) * 1000;
		s64 nom_max = fg->cl.nom_cap_uah + nom_half;

		fg->cl.learned_cc_uah = clamp(fg->cl.learned_cc_uah,
					      nom_min, nom_max);
	}

	ret = qcom_fg_save_learned_cap(fg);
	if (ret) {
		fg->cl.learned_cc_uah = old_cap;
		return ret;
	}

	dev_dbg(fg->dev, "Learned capacity updated: %lld -> %lld uAh (raw=%lld)\n",
		old_cap, fg->cl.learned_cc_uah, fg->cl.final_cc_uah);
	return 0;
}

/**
 * qcom_fg_cap_learning_update() - Advance software capacity learning state machine.
 * @fg: Fuel gauge device instance.
 *
 * Tracks deep charge cycles (<= 15% SOC to full termination within 15-50 degC)
 * to refine learned battery full capacity in SRAM, and keeps CC_SOC_SW primed
 * across discharge/termination transitions when learning is inactive.
 *
 * Context: Process context. Takes and releases @fg->cl.lock.
 */
static void qcom_fg_cap_learning_update(struct qcom_fg_gen3 *fg)
{
	bool input_present, charge_done, prime_cc = false;
	int status, raw_bsoc, ret;
	u32 batt_soc, cc_soc_sw;

	mutex_lock(&fg->charge_full_lock);
	status = fg->chg_status;
	charge_done = fg->charge_done;
	input_present = fg->input_present;
	mutex_lock(&fg->cl.lock);
	mutex_unlock(&fg->charge_full_lock);

	if (fg->battery_missing || fg->cl.learned_cc_uah <= 0 ||
	    !qcom_fg_cl_temp_valid(fg)) {
		fg->cl.active = false;
		fg->cl.init_cc_uah = 0;
		goto out;
	}

	if (status == fg->cl.last_chg_status &&
	    input_present == fg->cl.last_input_present)
		goto out;

	ret = qcom_fg_get_sram_prop(fg, FG_SRAM_BATT_SOC, &raw_bsoc);
	if (ret)
		goto out;

	fg->cl.last_chg_status = status;
	fg->cl.last_input_present = input_present;
	batt_soc = (u32)raw_bsoc;

	if (!fg->cl.active) {
		if (status == POWER_SUPPLY_STATUS_CHARGING) {
			ret = qcom_fg_cap_learning_begin(fg, batt_soc);
			fg->cl.active = (ret == 0);
		} else if (status == POWER_SUPPLY_STATUS_DISCHARGING ||
			   charge_done) {
			prime_cc = true;
		}
	} else {
		if (charge_done) {
			qcom_fg_cap_learning_done(fg);
			fg->cl.active = false;
			fg->cl.init_cc_uah = 0;
		} else if ((status == POWER_SUPPLY_STATUS_DISCHARGING &&
			    !input_present) ||
			   status == POWER_SUPPLY_STATUS_NOT_CHARGING) {
			dev_dbg(fg->dev, "Capacity learning aborted at status=%d\n",
				status);
			fg->cl.active = false;
			fg->cl.init_cc_uah = 0;
			prime_cc = true;
		}
	}

	if (prime_cc) {
		if (charge_done)
			cc_soc_sw = FG_CC_SOC_30BIT;
		else
			cc_soc_sw = div_u64((u64)batt_soc * FG_CC_SOC_30BIT,
					    U32_MAX);
		qcom_fg_prime_cc_soc_sw(fg, cc_soc_sw);
	}

out:
	mutex_unlock(&fg->cl.lock);
}

/**
 * qcom_fg_set_bsoc_irq() - Enable or disable the bsoc-delta interrupt safely.
 * @fg: Fuel gauge device instance.
 * @enable: %true to enable, %false to disable without waiting for completion.
 *
 * Uses disable_irq_nosync() so it can be called safely from the bsoc-delta
 * threaded IRQ handler without self-deadlocking.
 *
 * Context: Process context. Expects @fg->charge_full_lock to be held.
 */
static void qcom_fg_set_bsoc_irq(struct qcom_fg_gen3 *fg, bool enable)
{
	int irq = fg->irqs[FG_IRQ_BSOC_DELTA];

	lockdep_assert_held(&fg->charge_full_lock);

	if (irq <= 0 || fg->bsoc_irq_enabled == enable)
		return;

	if (enable)
		enable_irq(irq);
	else
		disable_irq_nosync(irq);

	fg->bsoc_irq_enabled = enable;
}

/**
 * qcom_fg_configure_full_soc() - Re-align FULL_SOC and MONOTONIC_SOC in SRAM.
 * @fg: Fuel gauge device instance.
 * @bsoc_hi: Upper 16 bits of SRAM BATT_SOC to latch as the new FULL_SOC.
 * @flags: Additional FG_SRAM_* flags (e.g. %FG_SRAM_NO_WLOCK).
 *
 * Called when releasing the full-SOC hold after charging ends so monotonic
 * SOC resumes smoothly from 100%.
 *
 * Context: Process context. Expects @fg->charge_full_lock to be held.
 * Return: %0 on success, negative errno on SRAM write failure.
 */
static int qcom_fg_configure_full_soc(struct qcom_fg_gen3 *fg, u16 bsoc_hi,
				      unsigned int flags)
{
	u8 bsoc_buf[2];
	static const u8 full_soc[2] = { 0xFF, 0xFF };
	int ret;

	lockdep_assert_held(&fg->charge_full_lock);

	put_unaligned_le16(bsoc_hi, bsoc_buf);

	ret = qcom_fg_sram_write(fg, FG_SRAM_FULL_SOC_WORD,
				 FG_SRAM_FULL_SOC_OFFSET, bsoc_buf, 2,
				 FG_SRAM_ATOMIC | flags);
	if (ret)
		return ret;

	return qcom_fg_sram_write(fg, FG_SRAM_MONOTONIC_SOC_WORD,
				  FG_SRAM_MONOTONIC_SOC_OFFSET, full_soc, 2,
				  FG_SRAM_ATOMIC | flags);
}

/**
 * qcom_fg_charge_full_update() - Manage hold-soc-while-full state machine.
 * @fg: Fuel gauge device instance.
 *
 * Enables bsoc-delta monitoring while charge_done is asserted, latches
 * charge_full at >= 99% under GOOD/COOL/WARM health (temporarily lowering the
 * recharge threshold to avoid premature recharge cycles), and re-aligns
 * FULL_SOC when discharging resumes.
 *
 * Context: Process context. Takes and releases @fg->charge_full_lock.
 * Return: %0 on success, negative errno on register or SRAM error.
 */
static int qcom_fg_charge_full_update(struct qcom_fg_gen3 *fg)
{
	int health, bsoc, msoc_raw, msoc, recharge_soc_raw, ret = 0;

	if (fg->battery_missing)
		return 0;

	mutex_lock(&fg->charge_full_lock);

	qcom_fg_set_bsoc_irq(fg, fg->charge_done);

	ret = qcom_fg_get_health(fg, &health);
	if (ret)
		goto out;

	ret = qcom_fg_get_sram_prop(fg, FG_SRAM_BATT_SOC, &bsoc);
	if (ret)
		goto out;

	ret = qcom_fg_get_msoc_raw(fg, &msoc_raw);
	if (ret)
		goto out;

	msoc = DIV_ROUND_CLOSEST(msoc_raw * FG_FULL_CAPACITY, FG_FULL_SOC_RAW);
	recharge_soc_raw = DIV_ROUND_CLOSEST(FG_DEFAULT_RECHARGE_SOC_PCT *
					     FG_FULL_SOC_RAW, FG_FULL_CAPACITY);

	if (fg->charge_done && !fg->charge_full) {
		/*
		 * Accept GOOD, COOL, or WARM health so minor overnight
		 * temperature drift after charge termination does not break
		 * full-SoC latching.
		 */
		if (msoc >= 99 && (health == POWER_SUPPLY_HEALTH_GOOD ||
				   health == POWER_SUPPLY_HEALTH_COOL ||
				   health == POWER_SUPPLY_HEALTH_WARM)) {
			fg->charge_full = true;
			if (fg->recharge_volt_mv > 0)
				ret = qcom_fg_set_recharge_voltage(fg,
								   FG_AUTO_RECHG_VOLT_LOW_MV,
								   FG_SRAM_DEFAULT);
		}
	} else if (fg->charge_full &&
		   (msoc_raw <= recharge_soc_raw || !fg->charge_done)) {
		if (fg->recharge_volt_mv > 0) {
			ret = qcom_fg_set_recharge_voltage(fg, fg->recharge_volt_mv,
							   FG_SRAM_DEFAULT);
			if (ret)
				goto out;
		}

		if (fg->charge_done)
			goto out;

		ret = qcom_fg_configure_full_soc(fg, (u32)bsoc >> 16,
						 FG_SRAM_DEFAULT);
		if (ret)
			goto out;

		fg->charge_full = false;
	}

out:
	mutex_unlock(&fg->charge_full_lock);
	return ret;
}

static void qcom_fg_status_change_work(struct work_struct *work)
{
	struct qcom_fg_gen3 *fg = container_of(work, struct qcom_fg_gen3,
					       status_change_work.work);
	bool online;
	int status;

	qcom_fg_get_charger_state(fg, &status, &online);

	mutex_lock(&fg->charge_full_lock);
	fg->chg_status = status;
	fg->input_present = online;
	fg->charge_done = (status == POWER_SUPPLY_STATUS_FULL);
	mutex_unlock(&fg->charge_full_lock);

	if (!fg->battery_missing && fg->batt_id_ohms < 0) {
		int ohms;

		if (!qcom_fg_get_batt_id(fg, &ohms))
			dev_dbg(fg->dev, "Battery ID resistance: %d ohms\n", ohms);
	}

	qcom_fg_cap_learning_update(fg);
	qcom_fg_charge_full_update(fg);
	power_supply_changed(fg->batt_psy);
}

static void qcom_fg_status_work_disable(void *data)
{
	struct qcom_fg_gen3 *fg = data;

	disable_delayed_work_sync(&fg->status_change_work);
}

static void qcom_fg_external_power_changed(struct power_supply *psy)
{
	struct qcom_fg_gen3 *fg = power_supply_get_drvdata(psy);

	mod_delayed_work(system_freezable_wq, &fg->status_change_work,
			 msecs_to_jiffies(100));
}

/**
 * qcom_fg_hw_init() - Program fuel gauge thresholds and board parameters.
 * @fg: Fuel gauge device instance.
 *
 * Applies validated monitored-battery limits (cutoff/empty, float, recharge,
 * termination current, JEITA) and optional DT thermistor/current-sensing
 * overrides while preserving bootloader settings whenever a property is
 * absent or outside safe bounds.
 *
 * Return: %0 on success, negative errno on hardware configuration error.
 */
static int qcom_fg_hw_init(struct qcom_fg_gen3 *fg)
{
	struct power_supply_battery_info *info = fg->batt_info;
	int float_uv, ret;

	if (fg->battery_missing)
		return 0;

	/* Cutoff and empty voltages with safety bounds */
	if (info && info->voltage_min_design_uv > 0) {
		if (info->voltage_min_design_uv >= FG_CUTOFF_VOLT_MIN_UV &&
		    info->voltage_min_design_uv <= FG_CUTOFF_VOLT_MAX_UV) {
			int cutoff_mv = info->voltage_min_design_uv / 1000;
			int empty_mv = max(cutoff_mv - FG_EMPTY_VOLT_OFFSET_MV,
					   FG_EMPTY_VOLT_MIN_MV);

			ret = qcom_fg_set_sram_prop(fg, FG_SRAM_CUTOFF_VOLT,
						    cutoff_mv, FG_SRAM_DEFAULT);
			if (ret)
				return ret;

			ret = qcom_fg_set_sram_prop(fg, FG_SRAM_EMPTY_VOLT,
						    empty_mv, FG_SRAM_DEFAULT);
			if (ret)
				return ret;

			fg->cutoff_volt_mv = cutoff_mv;
		} else {
			dev_warn(fg->dev,
				 "voltage-min-design-microvolt (%d uV) outside safe cutoff range; preserving HW setting\n",
				 info->voltage_min_design_uv);
		}
	}

	/* Float and full battery voltage */
	float_uv = -EINVAL;
	if (info) {
		if (info->constant_charge_voltage_max_uv > 0)
			float_uv = info->constant_charge_voltage_max_uv;
		else if (info->voltage_max_design_uv > 0)
			float_uv = info->voltage_max_design_uv;
	}
	if (float_uv >= FG_FLOAT_VOLT_MIN_UV && float_uv <= FG_FLOAT_VOLT_MAX_UV) {
		ret = qcom_fg_set_sram_prop(fg, FG_SRAM_VBATT_FULL, float_uv,
					    FG_SRAM_DEFAULT);
		if (ret)
			return ret;

		if (!(fg->wa_flags & FG_WA_PMI8998_V1_REV)) {
			ret = qcom_fg_set_sram_prop(fg, FG_SRAM_FLOAT_VOLT,
						    float_uv / 1000,
						    FG_SRAM_DEFAULT);
			if (ret)
				return ret;
		}
	}

	/* Recharge voltage threshold (v2+) */
	if (info && info->charge_restart_voltage_uv >= FG_RECHARGE_VOLT_MIN_UV &&
	    info->charge_restart_voltage_uv <= FG_RECHARGE_VOLT_MAX_UV) {
		mutex_lock(&fg->charge_full_lock);
		fg->recharge_volt_mv = info->charge_restart_voltage_uv / 1000;
		ret = qcom_fg_set_recharge_voltage(fg, fg->recharge_volt_mv,
						   FG_SRAM_DEFAULT);
		mutex_unlock(&fg->charge_full_lock);
		if (ret)
			return ret;
	}

	/* Charge termination current */
	if (info && info->charge_term_current_ua > 0) {
		int term_ma = info->charge_term_current_ua / 1000;

		ret = qcom_fg_set_sram_prop(fg, FG_SRAM_CHG_TERM_CURR, term_ma,
					    FG_SRAM_DEFAULT);
		if (ret)
			return ret;

		ret = qcom_fg_set_sram_prop(fg, FG_SRAM_SYS_TERM_CURR,
					    -(term_ma + 25), FG_SRAM_DEFAULT);
		if (ret)
			return ret;
	}

	/* 1% MSOC and BSOC delta interrupt thresholds */
	ret = qcom_fg_set_sram_prop(fg, FG_SRAM_DELTA_MSOC_THR, 1, FG_SRAM_DEFAULT);
	if (ret)
		return ret;

	ret = qcom_fg_set_sram_prop(fg, FG_SRAM_DELTA_BSOC_THR, 1, FG_SRAM_DEFAULT);
	if (ret)
		return ret;

	/* Optional NTC thermistor coefficients (preserve XBL defaults if omitted) */
	if (fg->has_therm_coeffs) {
		ret = qcom_fg_write(fg, fg->batt_info_base, BATT_INFO_THERM_C1,
				    fg->therm_coeffs, sizeof(fg->therm_coeffs));
		if (ret)
			return ret;
	}

	/* Optional current-sensing path (preserve XBL defaults if omitted) */
	if (fg->rsense_sel >= 0) {
		ret = qcom_fg_masked_write(fg, fg->batt_info_base,
					   BATT_INFO_IBATT_SENSING_CFG,
					   BATT_INFO_SOURCE_SELECT_MASK,
					   fg->rsense_sel);
		if (ret)
			return ret;
	}

	/* JEITA thresholds from monitored-battery when provided */
	if (info && info->temp_min != INT_MIN && info->temp_max != INT_MAX) {
		ret = qcom_fg_set_jeita_threshold(fg, BATT_INFO_JEITA_TOO_COLD,
						  info->temp_min);
		if (ret)
			return ret;

		ret = qcom_fg_set_jeita_threshold(fg, BATT_INFO_JEITA_TOO_HOT,
						  info->temp_max);
		if (ret)
			return ret;
	}
	if (info && info->temp_alert_min != INT_MIN && info->temp_alert_max != INT_MAX) {
		ret = qcom_fg_set_jeita_threshold(fg, BATT_INFO_JEITA_COLD,
						  info->temp_alert_min);
		if (ret)
			return ret;

		ret = qcom_fg_set_jeita_threshold(fg, BATT_INFO_JEITA_HOT,
						  info->temp_alert_max);
		if (ret)
			return ret;
	}

	/* Enable hardware ESR extraction and voltage-mode saturation clear */
	ret = qcom_fg_sram_masked_write(fg, FG_SRAM_ESR_EXTRACT_WORD,
					FG_SRAM_ESR_EXTRACT_OFFSET,
					FG_SRAM_ESR_EXTRACT_EN_BIT |
					FG_SRAM_VOLT_MODE_SAT_CLR_BIT,
					FG_SRAM_ESR_EXTRACT_EN_BIT |
					FG_SRAM_VOLT_MODE_SAT_CLR_BIT,
					FG_SRAM_DEFAULT);
	if (ret)
		return ret;

	/* Configure awake and charging ESR timers */
	ret = qcom_fg_set_esr_timer(fg, fg->data->esr_timer_awake[0],
				    fg->data->esr_timer_awake[1], false,
				    FG_SRAM_DEFAULT);
	if (ret)
		return ret;

	ret = qcom_fg_set_esr_timer(fg, fg->data->esr_timer_charging[0],
				    fg->data->esr_timer_charging[1], true,
				    FG_SRAM_DEFAULT);
	if (ret)
		return ret;

	/* Initialize software capacity learning and restore word 74 -> word 117 */
	ret = qcom_fg_cap_learning_init(fg);
	if (ret)
		dev_warn(fg->dev, "Failed to initialize capacity learning: %d\n", ret);

	return qcom_fg_adjust_timebase(fg);
}

/*
 * Power Supply Interface
 */
static enum power_supply_property qcom_fg_props[] = {
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_HEALTH,
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_TECHNOLOGY,
	POWER_SUPPLY_PROP_CAPACITY,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_VOLTAGE_OCV,
	POWER_SUPPLY_PROP_CURRENT_NOW,
	POWER_SUPPLY_PROP_TEMP,
	POWER_SUPPLY_PROP_TEMP_MIN,
	POWER_SUPPLY_PROP_TEMP_ALERT_MIN,
	POWER_SUPPLY_PROP_TEMP_ALERT_MAX,
	POWER_SUPPLY_PROP_TEMP_MAX,
	POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN,
	POWER_SUPPLY_PROP_CHARGE_FULL,
	POWER_SUPPLY_PROP_CHARGE_COUNTER,
	POWER_SUPPLY_PROP_INTERNAL_RESISTANCE,
	POWER_SUPPLY_PROP_CYCLE_COUNT,
};

static int qcom_fg_get_status(struct qcom_fg_gen3 *fg, int *val)
{
	int cur, cap, ret;

	if (fg->battery_missing) {
		*val = POWER_SUPPLY_STATUS_UNKNOWN;
		return 0;
	}

	if (fg->chg_status != POWER_SUPPLY_STATUS_UNKNOWN) {
		*val = fg->chg_status;
		return 0;
	}

	ret = qcom_fg_get_current(fg, &cur);
	if (ret) {
		*val = POWER_SUPPLY_STATUS_UNKNOWN;
		return 0;
	}

	if (cur > 0)
		*val = POWER_SUPPLY_STATUS_CHARGING;
	else if (cur < 0)
		*val = POWER_SUPPLY_STATUS_DISCHARGING;
	else if (!qcom_fg_get_msoc(fg, &cap) && cap == FG_FULL_CAPACITY)
		*val = POWER_SUPPLY_STATUS_FULL;
	else
		*val = POWER_SUPPLY_STATUS_NOT_CHARGING;

	return 0;
}

static int qcom_fg_get_property(struct power_supply *psy,
				enum power_supply_property psp,
				union power_supply_propval *val)
{
	struct qcom_fg_gen3 *fg = power_supply_get_drvdata(psy);

	switch (psp) {
	case POWER_SUPPLY_PROP_STATUS:
		return qcom_fg_get_status(fg, &val->intval);
	case POWER_SUPPLY_PROP_HEALTH:
		return qcom_fg_get_health(fg, &val->intval);
	case POWER_SUPPLY_PROP_PRESENT:
		val->intval = !fg->battery_missing;
		return 0;
	case POWER_SUPPLY_PROP_TECHNOLOGY:
		if (fg->batt_info &&
		    fg->batt_info->technology != POWER_SUPPLY_TECHNOLOGY_UNKNOWN)
			val->intval = fg->batt_info->technology;
		else
			val->intval = POWER_SUPPLY_TECHNOLOGY_LION;
		return 0;
	case POWER_SUPPLY_PROP_CAPACITY:
		if (fg->battery_missing)
			return -ENODATA;
		if (qcom_fg_is_batt_empty(fg)) {
			val->intval = 0;
			return 0;
		}
		if (fg->charge_full) {
			val->intval = FG_FULL_CAPACITY;
			return 0;
		}
		return qcom_fg_get_msoc(fg, &val->intval);
	case POWER_SUPPLY_PROP_VOLTAGE_NOW:
		return qcom_fg_get_voltage(fg, &val->intval);
	case POWER_SUPPLY_PROP_VOLTAGE_OCV:
		return qcom_fg_get_sram_prop(fg, FG_SRAM_OCV, &val->intval);
	case POWER_SUPPLY_PROP_CURRENT_NOW:
		return qcom_fg_get_current(fg, &val->intval);
	case POWER_SUPPLY_PROP_TEMP:
		return qcom_fg_get_temperature(fg, &val->intval);
	case POWER_SUPPLY_PROP_TEMP_MIN:
	case POWER_SUPPLY_PROP_TEMP_ALERT_MIN:
	case POWER_SUPPLY_PROP_TEMP_ALERT_MAX:
	case POWER_SUPPLY_PROP_TEMP_MAX:
		return qcom_fg_get_jeita_threshold(fg, psp, &val->intval);
	case POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN:
		return qcom_fg_get_charge_full_design(fg, &val->intval);
	case POWER_SUPPLY_PROP_CHARGE_FULL:
		return qcom_fg_get_charge_full(fg, &val->intval);
	case POWER_SUPPLY_PROP_CHARGE_COUNTER:
		return qcom_fg_get_charge_counter(fg, &val->intval);
	case POWER_SUPPLY_PROP_INTERNAL_RESISTANCE:
		return qcom_fg_get_resistance(fg, &val->intval);
	case POWER_SUPPLY_PROP_CYCLE_COUNT:
		return qcom_fg_get_cycle_count(fg, &val->intval);
	default:
		return -EINVAL;
	}
}

static int qcom_fg_psy_init(struct power_supply *psy)
{
	struct qcom_fg_gen3 *fg = power_supply_get_drvdata(psy);
	int ret;

	if (!psy->battery_info)
		return dev_err_probe(fg->dev, -ENODEV,
				     "Missing monitored-battery info\n");

	fg->batt_info = psy->battery_info;

	ret = qcom_fg_hw_init(fg);
	if (ret)
		return dev_err_probe(fg->dev, ret,
				     "Failed to initialize FG hardware\n");

	return 0;
}

static const struct power_supply_desc qcom_fg_psy_desc = {
	.type = POWER_SUPPLY_TYPE_BATTERY,
	.properties = qcom_fg_props,
	.num_properties = ARRAY_SIZE(qcom_fg_props),
	.get_property = qcom_fg_get_property,
	.external_power_changed = qcom_fg_external_power_changed,
	.init = qcom_fg_psy_init,
};

/*
 * Interrupt Handlers
 */
static irqreturn_t qcom_fg_soc_update_irq(int irq, void *data)
{
	struct qcom_fg_gen3 *fg = data;

	complete_all(&fg->soc_update_comp);
	return IRQ_HANDLED;
}

static irqreturn_t qcom_fg_bsoc_delta_irq(int irq, void *data)
{
	struct qcom_fg_gen3 *fg = data;

	qcom_fg_charge_full_update(fg);
	return IRQ_HANDLED;
}

static irqreturn_t qcom_fg_msoc_delta_irq(int irq, void *data)
{
	struct qcom_fg_gen3 *fg = data;

	qcom_fg_cap_learning_update(fg);
	qcom_fg_charge_full_update(fg);
	qcom_fg_esr_validate(fg);
	qcom_fg_adjust_timebase(fg);
	power_supply_changed(fg->batt_psy);

	return IRQ_HANDLED;
}

static irqreturn_t qcom_fg_msoc_empty_irq(int irq, void *data)
{
	struct qcom_fg_gen3 *fg = data;

	power_supply_changed(fg->batt_psy);
	return IRQ_HANDLED;
}

static irqreturn_t qcom_fg_batt_missing_irq(int irq, void *data)
{
	struct qcom_fg_gen3 *fg = data;
	bool missing;
	u8 sts;
	int ret;

	ret = qcom_fg_read(fg, fg->batt_info_base, BATT_INFO_INT_RT_STS, &sts, 1);
	if (ret)
		return IRQ_HANDLED;

	missing = !!(sts & BATT_INFO_BT_MISS_BIT);

	mutex_lock(&fg->charge_full_lock);
	fg->charge_full = false;
	fg->last_recharge_volt_mv = -EINVAL;
	if (missing)
		qcom_fg_set_bsoc_irq(fg, false);
	mutex_unlock(&fg->charge_full_lock);

	mutex_lock(&fg->batt_id_lock);
	fg->batt_id_ohms = -EINVAL;
	mutex_unlock(&fg->batt_id_lock);

	mutex_lock(&fg->cl.lock);
	fg->cl.active = false;
	fg->cl.init_cc_uah = 0;
	fg->cl.final_cc_uah = 0;
	fg->cl.learned_cc_uah = 0;
	fg->cl.last_chg_status = POWER_SUPPLY_STATUS_UNKNOWN;
	fg->cl.last_input_present = false;
	mutex_unlock(&fg->cl.lock);

	mutex_lock(&fg->sram_lock);
	fg->battery_missing = missing;
	if (!missing) {
		ret = qcom_fg_memif_init(fg);
		if (ret)
			dev_warn(fg->dev, "Failed to initialize MEMIF: %d\n", ret);
	}
	mutex_unlock(&fg->sram_lock);

	if (!missing && !ret) {
		ret = qcom_fg_hw_init(fg);
		if (ret)
			dev_warn(fg->dev, "Failed to initialize FG hardware: %d\n",
				 ret);
	}

	power_supply_changed(fg->batt_psy);
	return IRQ_HANDLED;
}

static irqreturn_t qcom_fg_batt_temp_delta_irq(int irq, void *data)
{
	struct qcom_fg_gen3 *fg = data;

	qcom_fg_cap_learning_update(fg);
	qcom_fg_adjust_timebase(fg);
	power_supply_changed(fg->batt_psy);
	return IRQ_HANDLED;
}

static irqreturn_t qcom_fg_mem_xcp_irq(int irq, void *data)
{
	struct qcom_fg_gen3 *fg = data;
	u8 sts;
	int ret;

	ret = qcom_fg_read(fg, fg->mem_if_base, MEM_IF_INT_RT_STS, &sts, 1);
	if (ret)
		return IRQ_HANDLED;

	mutex_lock(&fg->sram_lock);
	qcom_fg_clear_dma_errors(fg);
	if (sts & MEM_IF_MEM_XCP_BIT)
		qcom_fg_clear_ima_errors(fg, true);
	mutex_unlock(&fg->sram_lock);

	return IRQ_HANDLED;
}

/*
 * DebugFS (Read-Only SRAM & Diagnostics)
 */
#ifdef CONFIG_DEBUG_FS
static int qcom_fg_sram_dump_show(struct seq_file *m, void *unused)
{
	struct qcom_fg_gen3 *fg = m->private;
	u8 *buf;
	int word, ret;

	buf = kzalloc(FG_SRAM_DUMP_LEN, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;

	ret = qcom_fg_sram_read(fg, 0, 0, buf, FG_SRAM_DUMP_LEN, FG_SRAM_DEFAULT);
	if (ret) {
		kfree(buf);
		return ret;
	}

	for (word = 0; word < FG_SRAM_DUMP_WORDS; word++) {
		u8 *w = &buf[word * FG_SRAM_BYTES_PER_WORD];

		seq_printf(m, "%03d: %02x %02x %02x %02x\n",
			   word, w[0], w[1], w[2], w[3]);
	}

	kfree(buf);
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(qcom_fg_sram_dump);

static int qcom_fg_alg_flags_show(struct seq_file *m, void *unused)
{
	struct qcom_fg_gen3 *fg = m->private;
	int flags, ret;

	ret = qcom_fg_get_sram_prop(fg, FG_SRAM_ALG_FLAGS, &flags);
	if (ret)
		return ret;

	for (size_t i = 0; i < fg->num_alg_flags; i++)
		seq_printf(m, "%s: %d\n", fg->alg_flags[i].name,
			   !!(flags & fg->alg_flags[i].bit));

	return 0;
}
DEFINE_SHOW_ATTRIBUTE(qcom_fg_alg_flags);

static int qcom_fg_cycle_counts_show(struct seq_file *m, void *unused)
{
	struct qcom_fg_gen3 *fg = m->private;
	__le16 buckets[FG_SRAM_CYCLE_BUCKETS];
	int ret;

	ret = qcom_fg_sram_read(fg, FG_SRAM_CYCLE_COUNT_WORD, 0,
				(u8 *)buckets, sizeof(buckets), FG_SRAM_DEFAULT);
	if (ret)
		return ret;

	for (int i = 0; i < FG_SRAM_CYCLE_BUCKETS; i++)
		seq_printf(m, "bucket%d: %u\n", i, le16_to_cpu(buckets[i]));

	return 0;
}
DEFINE_SHOW_ATTRIBUTE(qcom_fg_cycle_counts);

static int qcom_fg_batt_id_show(struct seq_file *m, void *unused)
{
	struct qcom_fg_gen3 *fg = m->private;
	int ohms, ret;

	ret = qcom_fg_get_batt_id(fg, &ohms);
	if (ret)
		return ret;

	seq_printf(m, "%d\n", ohms);
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(qcom_fg_batt_id);

static int qcom_fg_cap_learning_show(struct seq_file *m, void *unused)
{
	struct qcom_fg_gen3 *fg = m->private;

	mutex_lock(&fg->cl.lock);
	seq_printf(m, "active: %d\n", fg->cl.active);
	seq_printf(m, "nom_cap_uah: %lld\n", fg->cl.nom_cap_uah);
	seq_printf(m, "learned_cc_uah: %lld\n", fg->cl.learned_cc_uah);
	seq_printf(m, "init_cc_uah: %lld\n", fg->cl.init_cc_uah);
	seq_printf(m, "final_cc_uah: %lld\n", fg->cl.final_cc_uah);
	mutex_unlock(&fg->cl.lock);

	return 0;
}
DEFINE_SHOW_ATTRIBUTE(qcom_fg_cap_learning);

static void qcom_fg_debugfs_remove(void *data)
{
	struct qcom_fg_gen3 *fg = data;

	debugfs_remove_recursive(fg->debugfs_root);
}

static void qcom_fg_debugfs_init(struct qcom_fg_gen3 *fg)
{
	fg->debugfs_root = debugfs_create_dir(dev_name(fg->dev), NULL);
	if (IS_ERR_OR_NULL(fg->debugfs_root))
		return;

	debugfs_create_file("sram", 0400, fg->debugfs_root, fg,
			    &qcom_fg_sram_dump_fops);
	debugfs_create_file("alg_flags", 0400, fg->debugfs_root, fg,
			    &qcom_fg_alg_flags_fops);
	debugfs_create_file("cycle_counts", 0400, fg->debugfs_root, fg,
			    &qcom_fg_cycle_counts_fops);
	debugfs_create_file("batt_id_ohms", 0400, fg->debugfs_root, fg,
			    &qcom_fg_batt_id_fops);
	debugfs_create_file("cap_learning", 0400, fg->debugfs_root, fg,
			    &qcom_fg_cap_learning_fops);

	devm_add_action_or_reset(fg->dev, qcom_fg_debugfs_remove, fg);
}
#else
static void qcom_fg_debugfs_init(struct qcom_fg_gen3 *fg) {}
#endif

/**
 * qcom_fg_parse_regs() - Parse per-peripheral SPMI base addresses from DT.
 * @fg: Fuel gauge device instance.
 *
 * Reads 6 named regions (batt-soc, batt-info, mem-if, dma0..2) on PMI8998
 * or 3 control regions on PM660.
 *
 * Return: %0 on success, negative errno if required reg entries are missing.
 */
static int qcom_fg_parse_regs(struct qcom_fg_gen3 *fg)
{
	static const char *const reg_names[6] = {
		"batt-soc", "batt-info", "mem-if", "dma0", "dma1", "dma2",
	};
	unsigned int expected = fg->data->has_dma ? 6 : 3;
	u32 regs[6];
	int idx, ret;

	ret = device_property_read_u32_array(fg->dev, "reg", regs, expected);
	if (ret)
		return dev_err_probe(fg->dev, ret, "Failed to read %u reg entries\n",
				     expected);

	for (int i = 0; i < expected; i++) {
		idx = device_property_match_string(fg->dev, "reg-names",
						   reg_names[i]);
		if (idx < 0 || idx >= expected)
			return dev_err_probe(fg->dev, -EINVAL,
					     "Missing reg-name '%s'\n",
					     reg_names[i]);

		switch (i) {
		case 0:
			fg->batt_soc_base = regs[idx];
			break;
		case 1:
			fg->batt_info_base = regs[idx];
			break;
		case 2:
			fg->mem_if_base = regs[idx];
			break;
		default:
			fg->dma_base[i - 3] = regs[idx];
			break;
		}
	}

	return 0;
}

/**
 * qcom_fg_verify_subtypes() - Verify SPMI peripheral subtypes match Gen3 FG.
 * @fg: Fuel gauge device instance.
 *
 * Return: %0 if all three control peripherals match, %-ENODEV on mismatch,
 *         or negative errno on read failure.
 */
static int qcom_fg_verify_subtypes(struct qcom_fg_gen3 *fg)
{
	const struct {
		const char *name;
		u16 base;
		u8 expected;
	} perphs[] = {
		{ "batt-soc",  fg->batt_soc_base,  FG_SUBTYPE_BATT_SOC },
		{ "batt-info", fg->batt_info_base, FG_SUBTYPE_BATT_INFO },
		{ "mem-if",    fg->mem_if_base,    FG_SUBTYPE_MEM_IF },
	};
	u8 subtype;
	int ret;

	for (int i = 0; i < ARRAY_SIZE(perphs); i++) {
		ret = qcom_fg_read(fg, perphs[i].base, FG_PERPH_SUBTYPE,
				   &subtype, 1);
		if (ret)
			return dev_err_probe(fg->dev, ret,
					     "Failed to read %s subtype\n",
					     perphs[i].name);

		if (subtype != perphs[i].expected)
			return dev_err_probe(fg->dev, -ENODEV,
					     "Unexpected %s subtype 0x%02x (expected 0x%02x)\n",
					     perphs[i].name, subtype,
					     perphs[i].expected);
	}

	return 0;
}

/**
 * qcom_fg_parse_dt() - Parse optional board-specific hardware DT properties.
 * @fg: Fuel gauge device instance.
 *
 * Return: %0 on success, %-EINVAL on malformed property values.
 */
static int qcom_fg_parse_dt(struct qcom_fg_gen3 *fg)
{
	const char *rsense;
	int ret;

	fg->rsense_sel = -EINVAL;

	ret = device_property_read_u8_array(fg->dev,
					    "qcom,battery-thermal-coefficients",
					    fg->therm_coeffs,
					    sizeof(fg->therm_coeffs));
	if (!ret)
		fg->has_therm_coeffs = true;
	else if (ret != -EINVAL)
		return dev_err_probe(fg->dev, ret,
				     "Invalid qcom,battery-thermal-coefficients\n");

	ret = device_property_read_string(fg->dev, "qcom,ibatt-sensing-source",
					  &rsense);
	if (!ret) {
		if (!strcmp(rsense, "batfet"))
			fg->rsense_sel = BATT_INFO_SRC_SEL_BATFET;
		else if (!strcmp(rsense, "external-rsense"))
			fg->rsense_sel = BATT_INFO_SRC_SEL_EXT_RSENSE;
		else if (!strcmp(rsense, "batfet-smb"))
			fg->rsense_sel = BATT_INFO_SRC_SEL_BATFET_SMB;
		else
			return dev_err_probe(fg->dev, -EINVAL,
					     "Unknown qcom,ibatt-sensing-source '%s'\n",
					     rsense);
	} else if (ret != -EINVAL) {
		return dev_err_probe(fg->dev, ret,
				     "Failed to read qcom,ibatt-sensing-source\n");
	}

	return 0;
}

static const enum qcom_fg_irq_id qcom_fg_wake_irqs[] = {
	FG_IRQ_MSOC_DELTA,
	FG_IRQ_MSOC_EMPTY,
	FG_IRQ_BATT_MISSING,
	FG_IRQ_BATT_TEMP_DELTA,
};

/**
 * qcom_fg_request_irqs() - Request threaded fuel gauge IRQs.
 * @pdev: Platform device instance.
 * @fg: Fuel gauge device instance.
 *
 * Keeps soc-update and bsoc-delta initially disabled (%IRQF_NO_AUTOEN) so they
 * are only armed during atomic IMA writes and charge-done tracking.
 *
 * Return: %0 on success, negative errno on IRQ lookup or request failure.
 */
static int qcom_fg_request_irqs(struct platform_device *pdev,
				struct qcom_fg_gen3 *fg)
{
	static const struct {
		enum qcom_fg_irq_id id;
		const char *name;
		irq_handler_t handler;
		unsigned long flags;
	} irq_desc[] = {
		{ FG_IRQ_SOC_UPDATE, "soc-update", qcom_fg_soc_update_irq,
		  IRQF_ONESHOT | IRQF_NO_AUTOEN },
		{ FG_IRQ_BSOC_DELTA, "bsoc-delta", qcom_fg_bsoc_delta_irq,
		  IRQF_ONESHOT | IRQF_NO_AUTOEN },
		{ FG_IRQ_MSOC_DELTA, "msoc-delta", qcom_fg_msoc_delta_irq,
		  IRQF_ONESHOT },
		{ FG_IRQ_MSOC_EMPTY, "msoc-empty", qcom_fg_msoc_empty_irq,
		  IRQF_ONESHOT },
		{ FG_IRQ_BATT_MISSING, "batt-missing", qcom_fg_batt_missing_irq,
		  IRQF_ONESHOT },
		{ FG_IRQ_BATT_TEMP_DELTA, "batt-temp-delta", qcom_fg_batt_temp_delta_irq,
		  IRQF_ONESHOT },
		{ FG_IRQ_MEM_XCP, "mem-xcp", qcom_fg_mem_xcp_irq,
		  IRQF_ONESHOT },
	};
	int irq, ret;

	for (int i = 0; i < ARRAY_SIZE(irq_desc); i++) {
		irq = platform_get_irq_byname(pdev, irq_desc[i].name);
		if (irq < 0)
			return dev_err_probe(fg->dev, irq,
					     "Failed to get IRQ '%s'\n",
					     irq_desc[i].name);

		ret = devm_request_threaded_irq(fg->dev, irq, NULL,
						irq_desc[i].handler,
						irq_desc[i].flags,
						irq_desc[i].name, fg);
		if (ret)
			return dev_err_probe(fg->dev, ret,
					     "Failed to request IRQ '%s'\n",
					     irq_desc[i].name);

		fg->irqs[irq_desc[i].id] = irq;
	}

	return 0;
}

static int qcom_fg_probe(struct platform_device *pdev)
{
	struct power_supply_config psy_cfg = {};
	struct power_supply_desc *desc;
	struct device *dev = &pdev->dev;
	struct qcom_fg_gen3 *fg;
	u8 rt_sts;
	int ret;

	fg = devm_kzalloc_obj(dev, *fg);
	if (!fg)
		return -ENOMEM;

	fg->dev = dev;
	fg->data = device_get_match_data(dev);
	if (!fg->data)
		return -EINVAL;

	fg->regmap = dev_get_regmap(dev->parent, NULL);
	if (!fg->regmap)
		return dev_err_probe(dev, -ENODEV, "Failed to locate parent regmap\n");

	fg->pmic = qcom_pmic_get(dev);
	if (IS_ERR(fg->pmic))
		return dev_err_probe(dev, PTR_ERR(fg->pmic),
				     "Failed to get SPMI PMIC revision\n");

	mutex_init(&fg->bus_lock);
	mutex_init(&fg->sram_lock);
	mutex_init(&fg->batt_id_lock);
	mutex_init(&fg->charge_full_lock);
	mutex_init(&fg->cl.lock);
	init_completion(&fg->soc_update_comp);

	fg->chg_status = POWER_SUPPLY_STATUS_UNKNOWN;
	fg->cl.last_chg_status = POWER_SUPPLY_STATUS_UNKNOWN;
	fg->batt_id_ohms = -EINVAL;
	fg->cutoff_volt_mv = -EINVAL;
	fg->recharge_volt_mv = -EINVAL;
	fg->last_recharge_volt_mv = -EINVAL;

	switch (fg->pmic->subtype) {
	case PMI8998_SUBTYPE:
		if (fg->pmic->major < 2) {
			fg->wa_flags |= FG_WA_PMI8998_V1_REV;
			fg->sp = pmi8998_v1_sram_params;
			fg->alg_flags = pmi8998_v1_alg_flags;
			fg->num_alg_flags = ARRAY_SIZE(pmi8998_v1_alg_flags);
		} else if (fg->pmic->major == 2) {
			fg->sp = pmi8998_v2_sram_params;
			fg->alg_flags = pmi8998_v2_alg_flags;
			fg->num_alg_flags = ARRAY_SIZE(pmi8998_v2_alg_flags);
		} else {
			return dev_err_probe(dev, -EINVAL,
					     "Unsupported PMI8998 rev %u.%u\n",
					     fg->pmic->major, fg->pmic->minor);
		}
		fg->use_dma = fg->data->has_dma;
		break;
	case PM660_SUBTYPE:
		fg->sp = pmi8998_v2_sram_params;
		fg->alg_flags = pmi8998_v2_alg_flags;
		fg->num_alg_flags = ARRAY_SIZE(pmi8998_v2_alg_flags);
		fg->use_dma = false;
		fg->use_ima_single_mode = true;
		if (fg->pmic->fab_id == PM660_FAB_ID_TSMC)
			fg->wa_flags |= FG_WA_PM660_TSMC_OSC;
		break;
	default:
		return dev_err_probe(dev, -ENODEV,
				     "Unsupported PMIC subtype 0x%02x\n",
				     fg->pmic->subtype);
	}

	ret = qcom_fg_parse_regs(fg);
	if (ret)
		return ret;

	ret = qcom_fg_verify_subtypes(fg);
	if (ret)
		return ret;

	ret = qcom_fg_parse_dt(fg);
	if (ret)
		return ret;

	fg->batt_id_chan = devm_iio_channel_get(dev, "batt-id");
	if (IS_ERR(fg->batt_id_chan))
		return dev_err_probe(dev, PTR_ERR(fg->batt_id_chan),
				     "Failed to get batt-id IIO channel\n");

	if (!fg->data->has_dma) {
		fg->die_temp_chan = devm_iio_channel_get(dev, "die-temp");
		if (IS_ERR(fg->die_temp_chan))
			return dev_err_probe(dev, PTR_ERR(fg->die_temp_chan),
					     "Failed to get die-temp IIO channel\n");
	}

	ret = qcom_fg_read(fg, fg->batt_info_base, BATT_INFO_INT_RT_STS,
			   &rt_sts, 1);
	if (ret)
		return dev_err_probe(dev, ret, "Failed to read battery status\n");

	fg->battery_missing = !!(rt_sts & BATT_INFO_BT_MISS_BIT);

	mutex_lock(&fg->sram_lock);
	ret = qcom_fg_memif_init(fg);
	mutex_unlock(&fg->sram_lock);
	if (ret)
		return dev_err_probe(dev, ret, "Failed to initialize MEMIF\n");

	ret = devm_device_init_wakeup(dev);
	if (ret)
		return ret;

	INIT_DELAYED_WORK(&fg->status_change_work, qcom_fg_status_change_work);
	disable_delayed_work(&fg->status_change_work);

	desc = devm_kzalloc_obj(dev, *desc);
	if (!desc)
		return -ENOMEM;

	*desc = qcom_fg_psy_desc;
	desc->name = devm_kasprintf(dev, GFP_KERNEL, "%s-battery", fg->data->name);
	if (!desc->name)
		return -ENOMEM;

	psy_cfg.drv_data = fg;
	psy_cfg.fwnode = dev_fwnode(dev);

	fg->batt_psy = devm_power_supply_register(dev, desc, &psy_cfg);
	if (IS_ERR(fg->batt_psy))
		return dev_err_probe(dev, PTR_ERR(fg->batt_psy),
				     "Failed to register battery power supply\n");

	ret = qcom_fg_request_irqs(pdev, fg);
	if (ret)
		return ret;

	ret = devm_add_action_or_reset(dev, qcom_fg_status_work_disable, fg);
	if (ret)
		return ret;

	platform_set_drvdata(pdev, fg);
	qcom_fg_debugfs_init(fg);

	enable_delayed_work(&fg->status_change_work);
	queue_delayed_work(system_freezable_wq, &fg->status_change_work, 0);

	return 0;
}

/**
 * qcom_fg_shutdown() - Re-align full SOC and recharge voltage prior to power-off.
 * @pdev: Platform device instance.
 *
 * When hold-soc-while-full is active, restores the normal recharge voltage
 * threshold and re-aligns FULL_SOC/MONOTONIC_SOC without acquiring wakeup
 * locks so SOC does not jump across reboot or power-off.
 */
static void qcom_fg_shutdown(struct platform_device *pdev)
{
	struct qcom_fg_gen3 *fg = platform_get_drvdata(pdev);
	const struct qcom_fg_sram_param *p;
	u8 buf[4];
	u32 bsoc;
	int ret;

	if (!fg || fg->battery_missing)
		return;

	mutex_lock(&fg->charge_full_lock);
	if (fg->charge_full) {
		if (fg->recharge_volt_mv > 0)
			qcom_fg_set_recharge_voltage(fg, fg->recharge_volt_mv,
						     FG_SRAM_NO_WLOCK);

		p = &fg->sp[FG_SRAM_BATT_SOC];
		ret = qcom_fg_sram_read(fg, p->addr_word, p->addr_byte,
					buf, p->len, FG_SRAM_NO_WLOCK);
		if (!ret) {
			bsoc = get_unaligned_le32(buf);
			qcom_fg_configure_full_soc(fg, bsoc >> 16,
						   FG_SRAM_NO_WLOCK);
		}
	}
	mutex_unlock(&fg->charge_full_lock);
}

static int qcom_fg_suspend(struct device *dev)
{
	struct qcom_fg_gen3 *fg = dev_get_drvdata(dev);
	int ret;

	if (device_may_wakeup(dev)) {
		for (int i = 0; i < ARRAY_SIZE(qcom_fg_wake_irqs); i++)
			enable_irq_wake(fg->irqs[qcom_fg_wake_irqs[i]]);
		fg->wake_irqs_enabled = true;
	}

	if (fg->battery_missing)
		return 0;

	ret = qcom_fg_set_esr_timer(fg, fg->data->esr_timer_asleep[0],
				    fg->data->esr_timer_asleep[1], false,
				    FG_SRAM_NO_WLOCK);
	if (ret)
		dev_warn(dev, "Failed to configure asleep ESR timer: %d\n", ret);

	return 0;
}

static int qcom_fg_resume(struct device *dev)
{
	struct qcom_fg_gen3 *fg = dev_get_drvdata(dev);
	int ret;

	if (fg->wake_irqs_enabled) {
		for (int i = 0; i < ARRAY_SIZE(qcom_fg_wake_irqs); i++)
			disable_irq_wake(fg->irqs[qcom_fg_wake_irqs[i]]);
		fg->wake_irqs_enabled = false;
	}

	if (fg->battery_missing)
		return 0;

	ret = qcom_fg_set_esr_timer(fg, fg->data->esr_timer_awake[0],
				    fg->data->esr_timer_awake[1], false,
				    FG_SRAM_NO_WLOCK);
	if (ret)
		dev_warn(dev, "Failed to configure awake ESR timer: %d\n", ret);

	return 0;
}

static DEFINE_SIMPLE_DEV_PM_OPS(qcom_fg_pm_ops, qcom_fg_suspend, qcom_fg_resume);

static const struct of_device_id qcom_fg_of_match[] = {
	{ .compatible = "qcom,pmi8998-fg", .data = &pmi8998_fg_data },
	{ .compatible = "qcom,pm660-fg", .data = &pm660_fg_data },
	{ }
};
MODULE_DEVICE_TABLE(of, qcom_fg_of_match);

static struct platform_driver qcom_fg_gen3_driver = {
	.probe = qcom_fg_probe,
	.shutdown = qcom_fg_shutdown,
	.driver = {
		.name = "qcom-fg-gen3",
		.of_match_table = qcom_fg_of_match,
		.pm = pm_sleep_ptr(&qcom_fg_pm_ops),
	},
};
module_platform_driver(qcom_fg_gen3_driver);

MODULE_AUTHOR("David Heidelberg <david@ixit.cz>");
MODULE_DESCRIPTION("Qualcomm Gen3 SPMI PMIC Fuel Gauge Driver");
MODULE_LICENSE("GPL");
MODULE_IMPORT_NS("IIO_CONSUMER");
