// SPDX-License-Identifier: GPL-2.0-only
/*
 * Qualcomm SDM660 LPASS WSA Digital Codec driver
 *
 * Manages the paged MMIO speaker digital codec block and acts as the parent
 * AHB-to-SoundWire bridge and CCF swr_clk provider for the child SoundWire
 * controller.
 */

#include <linux/bitfield.h>
#include <linux/bits.h>
#include <linux/clk.h>
#include <linux/clk-provider.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/regmap.h>
#include <sound/pcm.h>
#include <sound/pcm_params.h>
#include <sound/soc.h>
#include <sound/soc-dapm.h>
#include <sound/tlv.h>

#define SDM660_WSA_PAGE_REG			0x0000
#define SDM660_WSA_PAGE_B			0x0b
#define SDM660_WSA_PAGE_C			0x0c
#define SDM660_WSA_PAGE_D			0x0d
#define SDM660_WSA_PAGE_INVALID			0xff

/* Page 0x0b registers */
#define SDM660_WSA_COMPANDER7_CTL0		0x0024
#define SDM660_WSA_COMPANDER7_CTL1		0x0028
#define SDM660_WSA_COMPANDER7_CTL2		0x002c
#define SDM660_WSA_COMPANDER7_CTL3		0x0030
#define SDM660_WSA_COMPANDER7_CTL4		0x0034
#define SDM660_WSA_COMPANDER7_CTL5		0x0038
#define SDM660_WSA_COMPANDER7_CTL6		0x003c
#define SDM660_WSA_COMPANDER7_CTL7		0x0040
#define SDM660_WSA_COMPANDER8_CTL0		0x0044
#define SDM660_WSA_COMPANDER8_CTL1		0x0048
#define SDM660_WSA_COMPANDER8_CTL2		0x004c
#define SDM660_WSA_COMPANDER8_CTL3		0x0050
#define SDM660_WSA_COMPANDER8_CTL4		0x0054
#define SDM660_WSA_COMPANDER8_CTL5		0x0058
#define SDM660_WSA_COMPANDER8_CTL6		0x005c
#define SDM660_WSA_COMPANDER8_CTL7		0x0060
#define SDM660_WSA_RX7_RX_PATH_CTL		0x01a4
#define SDM660_WSA_RX7_RX_PATH_CFG0		0x01a8
#define SDM660_WSA_RX7_RX_PATH_CFG1		0x01ac
#define SDM660_WSA_RX7_RX_PATH_CFG2		0x01b0
#define SDM660_WSA_RX7_RX_VOL_CTL		0x01b4
#define SDM660_WSA_RX7_RX_PATH_MIX_CTL		0x01b8
#define SDM660_WSA_RX7_RX_PATH_MIX_CFG		0x01bc
#define SDM660_WSA_RX7_RX_VOL_MIX_CTL		0x01c0
#define SDM660_WSA_RX7_RX_PATH_SEC0		0x01c4
#define SDM660_WSA_RX7_RX_PATH_SEC1		0x01c8
#define SDM660_WSA_RX7_RX_PATH_SEC2		0x01cc
#define SDM660_WSA_RX7_RX_PATH_SEC3		0x01d0
#define SDM660_WSA_RX7_RX_PATH_SEC5		0x01d8
#define SDM660_WSA_RX7_RX_PATH_SEC6		0x01dc
#define SDM660_WSA_RX7_RX_PATH_SEC7		0x01e0
#define SDM660_WSA_RX7_RX_PATH_MIX_SEC0		0x01e4
#define SDM660_WSA_RX7_RX_PATH_MIX_SEC1		0x01e8
#define SDM660_WSA_RX8_RX_PATH_CTL		0x0384
#define SDM660_WSA_RX8_RX_PATH_CFG0		0x0388
#define SDM660_WSA_RX8_RX_PATH_CFG1		0x038c
#define SDM660_WSA_RX8_RX_PATH_CFG2		0x0390
#define SDM660_WSA_RX8_RX_VOL_CTL		0x0394
#define SDM660_WSA_RX8_RX_PATH_MIX_CTL		0x0398
#define SDM660_WSA_RX8_RX_PATH_MIX_CFG		0x039c
#define SDM660_WSA_RX8_RX_VOL_MIX_CTL		0x03a0
#define SDM660_WSA_RX8_RX_PATH_SEC0		0x03a4
#define SDM660_WSA_RX8_RX_PATH_SEC1		0x03a8
#define SDM660_WSA_RX8_RX_PATH_SEC2		0x03ac
#define SDM660_WSA_RX8_RX_PATH_SEC3		0x03b0
#define SDM660_WSA_RX8_RX_PATH_SEC5		0x03b8
#define SDM660_WSA_RX8_RX_PATH_SEC6		0x03bc
#define SDM660_WSA_RX8_RX_PATH_SEC7		0x03c0
#define SDM660_WSA_RX8_RX_PATH_MIX_SEC0		0x03c4
#define SDM660_WSA_RX8_RX_PATH_MIX_SEC1		0x03c8

/* Page 0x0c registers */
#define SDM660_WSA_BOOST0_BOOST_PATH_CTL	0x0064
#define SDM660_WSA_BOOST0_BOOST_CTL		0x0068
#define SDM660_WSA_BOOST0_BOOST_CFG1		0x006c
#define SDM660_WSA_BOOST0_BOOST_CFG2		0x0070
#define SDM660_WSA_BOOST1_BOOST_PATH_CTL	0x0084
#define SDM660_WSA_BOOST1_BOOST_CTL		0x0088
#define SDM660_WSA_BOOST1_BOOST_CFG1		0x008c
#define SDM660_WSA_BOOST1_BOOST_CFG2		0x0090
#define SDM660_WSA_AHB_BRIDGE_WR_DATA_0		0x00a4
#define SDM660_WSA_AHB_BRIDGE_WR_DATA_1		0x00a8
#define SDM660_WSA_AHB_BRIDGE_WR_DATA_2		0x00ac
#define SDM660_WSA_AHB_BRIDGE_WR_DATA_3		0x00b0
#define SDM660_WSA_AHB_BRIDGE_WR_ADDR_0		0x00b4
#define SDM660_WSA_AHB_BRIDGE_WR_ADDR_1		0x00b8
#define SDM660_WSA_AHB_BRIDGE_WR_ADDR_2		0x00bc
#define SDM660_WSA_AHB_BRIDGE_WR_ADDR_3		0x00c0
#define SDM660_WSA_AHB_BRIDGE_RD_ADDR_0		0x00c4
#define SDM660_WSA_AHB_BRIDGE_RD_ADDR_1		0x00c8
#define SDM660_WSA_AHB_BRIDGE_RD_ADDR_2		0x00cc
#define SDM660_WSA_AHB_BRIDGE_RD_ADDR_3		0x00d0
#define SDM660_WSA_AHB_BRIDGE_RD_DATA_0		0x00d4
#define SDM660_WSA_AHB_BRIDGE_RD_DATA_1		0x00d8
#define SDM660_WSA_AHB_BRIDGE_RD_DATA_2		0x00dc
#define SDM660_WSA_AHB_BRIDGE_RD_DATA_3		0x00e0
#define SDM660_WSA_AHB_BRIDGE_ACCESS_CFG	0x00e4
#define SDM660_WSA_AHB_BRIDGE_ACCESS_STATUS	0x00e8

/* Page 0x0d registers */
#define SDM660_WSA_CLK_RST_CTRL_MCLK_CONTROL	0x0104
#define SDM660_WSA_CLK_RST_CTRL_FS_CNT_CONTROL	0x0108
#define SDM660_WSA_CLK_RST_CTRL_SWR_CONTROL	0x010c
#define SDM660_WSA_TOP_TOP_CFG0			0x0204
#define SDM660_WSA_TOP_TOP_CFG1			0x0208
#define SDM660_WSA_TOP_RX_I2S_CTL		0x020c
#define SDM660_WSA_TOP_TX_I2S_CTL		0x0210
#define SDM660_WSA_TOP_I2S_CLK			0x0214
#define SDM660_WSA_TOP_RX7_PATH_INPUT0_MUX	0x0218
#define SDM660_WSA_TOP_RX7_PATH_INPUT1_MUX	0x021c
#define SDM660_WSA_TOP_RX8_PATH_INPUT0_MUX	0x0220
#define SDM660_WSA_TOP_RX8_PATH_INPUT1_MUX	0x0224
#define SDM660_WSA_TOP_FREQ_MCLK		0x0228
#define SDM660_WSA_TOP_DEBUG_BUS_SEL		0x022c
#define SDM660_WSA_TOP_DEBUG_EN			0x0230
#define SDM660_WSA_TOP_I2S_RESET		0x0234
#define SDM660_WSA_TOP_BLOCKS_RESET		0x0238

#define SDM660_WSA_MAX_REGISTER			0x03fc

/* Bit definitions */
#define SDM660_WSA_MCLK_EN_MASK			BIT(0)
#define SDM660_WSA_FS_CNT_EN_MASK		BIT(0)
#define SDM660_WSA_SWR_CLK_EN_MASK		BIT(0)
#define SDM660_WSA_TOP_FREQ_MCLK_9P6_MASK	BIT(0)

#define SDM660_WSA_RX_I2S_FS_MASK		GENMASK(4, 2)
#define SDM660_WSA_RX_I2S_WORD_LEN_16		BIT(5)
#define SDM660_WSA_RX_PATH_FS_MASK		GENMASK(3, 0)
#define SDM660_WSA_RX_PATH_PGA_MUTE_MASK	BIT(4)
#define SDM660_WSA_RX_PATH_CLK_EN_MASK		BIT(5)
#define SDM660_WSA_RX_PATH_RESET_MASK		BIT(6)

#define SDM660_WSA_RX_PATH_COMP_EN_MASK		BIT(1)
#define SDM660_WSA_RX_PATH_HD2_EN_MASK		BIT(2)
#define SDM660_WSA_RX_PATH_HD2_SCALE_MASK	GENMASK(1, 0)
#define SDM660_WSA_RX_PATH_HD2_ALPHA_MASK	GENMASK(5, 2)
#define SDM660_WSA_RX_PATH_SMART_BST_EN_MASK	BIT(0)
#define SDM660_WSA_BOOST_PATH_EN_MASK		BIT(4)

#define SDM660_WSA_COMP_CLK_EN_MASK		BIT(0)
#define SDM660_WSA_COMP_SOFT_RST_MASK		BIT(1)
#define SDM660_WSA_COMP_HALT_MASK		BIT(2)

#define SDM660_WSA_MCLK_FREQ			9600000
#define SDM660_WSA_AUTOSUSPEND_MS		3000

#define SDM660_WSA_RATES (SNDRV_PCM_RATE_8000 | SNDRV_PCM_RATE_16000 | \
			  SNDRV_PCM_RATE_32000 | SNDRV_PCM_RATE_48000 | \
			  SNDRV_PCM_RATE_96000 | SNDRV_PCM_RATE_192000)
#define SDM660_WSA_FORMATS (SNDRV_PCM_FMTBIT_S16_LE | SNDRV_PCM_FMTBIT_S24_LE)

enum {
	SDM660_WSA_COMP1 = 0,
	SDM660_WSA_COMP2,
	SDM660_WSA_COMP_MAX,
};

struct sdm660_wsa_reg_mask_val {
	u16 reg;
	u8 mask;
	u8 val;
};

struct sdm660_wsa_priv {
	struct device *dev;
	void __iomem *base;
	struct regmap *regmap;
	struct clk *mclk;
	struct clk *npl;
	struct clk_hw hw;
	struct mutex mclk_lock; /* protects mclk_users and MCLK gate writes */
	unsigned int mclk_users;
	u8 cur_page;
	bool comp_enabled[SDM660_WSA_COMP_MAX];
};

static inline struct sdm660_wsa_priv *to_sdm660_wsa(struct clk_hw *hw)
{
	return container_of(hw, struct sdm660_wsa_priv, hw);
}

/* Power-on defaults for regcache across pages 0x0b, 0x0c, and 0x0d */
static const struct reg_default sdm660_wsa_defaults[] = {
	/* Page 0x0b */
	{ SDM660_WSA_COMPANDER7_CTL0, 0x60 },
	{ SDM660_WSA_COMPANDER7_CTL1, 0xdb },
	{ SDM660_WSA_COMPANDER7_CTL2, 0xff },
	{ SDM660_WSA_COMPANDER7_CTL3, 0x35 },
	{ SDM660_WSA_COMPANDER7_CTL4, 0xff },
	{ SDM660_WSA_COMPANDER7_CTL5, 0x00 },
	{ SDM660_WSA_COMPANDER7_CTL6, 0x01 },
	{ SDM660_WSA_COMPANDER8_CTL0, 0x60 },
	{ SDM660_WSA_COMPANDER8_CTL1, 0xdb },
	{ SDM660_WSA_COMPANDER8_CTL2, 0xff },
	{ SDM660_WSA_COMPANDER8_CTL3, 0x35 },
	{ SDM660_WSA_COMPANDER8_CTL4, 0xff },
	{ SDM660_WSA_COMPANDER8_CTL5, 0x00 },
	{ SDM660_WSA_COMPANDER8_CTL6, 0x01 },
	/* Page 0x0c */
	{ SDM660_WSA_BOOST0_BOOST_PATH_CTL, 0x00 },
	{ SDM660_WSA_BOOST0_BOOST_CTL, 0xb2 },
	{ SDM660_WSA_BOOST0_BOOST_CFG1, 0x00 },
	{ SDM660_WSA_BOOST0_BOOST_CFG2, 0x00 },
	{ SDM660_WSA_BOOST1_BOOST_PATH_CTL, 0x00 },
	{ SDM660_WSA_BOOST1_BOOST_CTL, 0xb2 },
	{ SDM660_WSA_BOOST1_BOOST_CFG1, 0x00 },
	{ SDM660_WSA_BOOST1_BOOST_CFG2, 0x00 },
	{ SDM660_WSA_AHB_BRIDGE_ACCESS_CFG, 0x0f },
	/* Page 0x0d */
	{ SDM660_WSA_CLK_RST_CTRL_SWR_CONTROL, 0x00 },
	/* Page 0x0b */
	{ SDM660_WSA_RX7_RX_PATH_CTL, 0x04 },
	{ SDM660_WSA_RX7_RX_PATH_CFG0, 0x00 },
	{ SDM660_WSA_RX7_RX_PATH_CFG2, 0x8f },
	{ SDM660_WSA_RX7_RX_VOL_CTL, 0x00 },
	{ SDM660_WSA_RX7_RX_PATH_MIX_CTL, 0x04 },
	{ SDM660_WSA_RX7_RX_VOL_MIX_CTL, 0x00 },
	{ SDM660_WSA_RX7_RX_PATH_SEC2, 0x00 },
	{ SDM660_WSA_RX7_RX_PATH_SEC3, 0x00 },
	{ SDM660_WSA_RX7_RX_PATH_SEC5, 0x00 },
	{ SDM660_WSA_RX7_RX_PATH_SEC6, 0x00 },
	{ SDM660_WSA_RX7_RX_PATH_SEC7, 0x00 },
	{ SDM660_WSA_RX7_RX_PATH_MIX_SEC1, 0x00 },
	/* Page 0x0d */
	{ SDM660_WSA_TOP_TOP_CFG0, 0x00 },
	{ SDM660_WSA_TOP_TOP_CFG1, 0x00 },
	{ SDM660_WSA_TOP_RX_I2S_CTL, 0x0c },
	{ SDM660_WSA_TOP_TX_I2S_CTL, 0x00 },
	{ SDM660_WSA_TOP_I2S_CLK, 0x00 },
	{ SDM660_WSA_TOP_RX7_PATH_INPUT0_MUX, 0x00 },
	{ SDM660_WSA_TOP_RX7_PATH_INPUT1_MUX, 0x00 },
	{ SDM660_WSA_TOP_RX8_PATH_INPUT0_MUX, 0x00 },
	{ SDM660_WSA_TOP_RX8_PATH_INPUT1_MUX, 0x00 },
	{ SDM660_WSA_TOP_FREQ_MCLK, 0x00 },
	{ SDM660_WSA_TOP_DEBUG_BUS_SEL, 0x00 },
	{ SDM660_WSA_TOP_DEBUG_EN, 0x00 },
	{ SDM660_WSA_TOP_I2S_RESET, 0x00 },
	{ SDM660_WSA_TOP_BLOCKS_RESET, 0x00 },
	/* Page 0x0b */
	{ SDM660_WSA_RX8_RX_PATH_CTL, 0x04 },
	{ SDM660_WSA_RX8_RX_PATH_CFG0, 0x00 },
	{ SDM660_WSA_RX8_RX_PATH_CFG2, 0x8f },
	{ SDM660_WSA_RX8_RX_VOL_CTL, 0x00 },
	{ SDM660_WSA_RX8_RX_PATH_MIX_CTL, 0x04 },
	{ SDM660_WSA_RX8_RX_VOL_MIX_CTL, 0x00 },
	{ SDM660_WSA_RX8_RX_PATH_SEC2, 0x00 },
	{ SDM660_WSA_RX8_RX_PATH_SEC3, 0x00 },
	{ SDM660_WSA_RX8_RX_PATH_SEC5, 0x00 },
	{ SDM660_WSA_RX8_RX_PATH_SEC6, 0x00 },
	{ SDM660_WSA_RX8_RX_PATH_SEC7, 0x00 },
	{ SDM660_WSA_RX8_RX_PATH_MIX_SEC1, 0x00 },
};

/* Base boost, compander, RX path, and top-level config applied at probe */
static const struct sdm660_wsa_reg_mask_val sdm660_wsa_reg_init[] = {
	{ SDM660_WSA_BOOST0_BOOST_CFG1, 0x3f, 0x12 },
	{ SDM660_WSA_BOOST0_BOOST_CFG2, 0x1c, 0x08 },
	{ SDM660_WSA_COMPANDER7_CTL7, 0x1e, 0x18 },
	{ SDM660_WSA_BOOST1_BOOST_CFG1, 0x3f, 0x12 },
	{ SDM660_WSA_BOOST1_BOOST_CFG2, 0x1c, 0x08 },
	{ SDM660_WSA_COMPANDER8_CTL7, 0x1e, 0x18 },
	{ SDM660_WSA_RX7_RX_PATH_CFG1, 0x08, 0x08 },
	{ SDM660_WSA_RX8_RX_PATH_CFG1, 0x08, 0x08 },
	{ SDM660_WSA_TOP_TOP_CFG1, 0x03, 0x03 },
	{ SDM660_WSA_RX7_RX_PATH_CFG0, 0x01, 0x01 },
	{ SDM660_WSA_RX8_RX_PATH_CFG0, 0x01, 0x01 },
	{ SDM660_WSA_RX7_RX_PATH_MIX_CFG, 0x01, 0x01 },
	{ SDM660_WSA_RX8_RX_PATH_MIX_CFG, 0x01, 0x01 },
};

/* Speaker amplifier (WSA8815) compander and boost tuning applied at probe */
static const struct sdm660_wsa_reg_mask_val sdm660_wsa_spkr_wsa8815[] = {
	{ SDM660_WSA_COMPANDER7_CTL3, 0x80, 0x80 },
	{ SDM660_WSA_COMPANDER8_CTL3, 0x80, 0x80 },
	{ SDM660_WSA_COMPANDER7_CTL7, 0x01, 0x01 },
	{ SDM660_WSA_COMPANDER8_CTL7, 0x01, 0x01 },
	{ SDM660_WSA_BOOST0_BOOST_CTL, 0x7c, 0x58 },
	{ SDM660_WSA_BOOST1_BOOST_CTL, 0x7c, 0x58 },
};

/*
 * Registers are 8-bit wide at 4-byte strides (low byte of each MMIO word)
 * and selected via page register 0x0000: page 0x0b holds companders and
 * RX7/RX8 paths, 0x0c holds boost and the AHB bridge, and 0x0d holds clock
 * and top-level controls.
 */
static int sdm660_wsa_reg_page(unsigned int reg)
{
	if (!IS_ALIGNED(reg, 4))
		return -EINVAL;

	switch (reg) {
	case SDM660_WSA_COMPANDER7_CTL0 ... SDM660_WSA_COMPANDER8_CTL7:
	case SDM660_WSA_RX7_RX_PATH_CTL ... SDM660_WSA_RX7_RX_PATH_SEC3:
	case SDM660_WSA_RX7_RX_PATH_SEC5 ... SDM660_WSA_RX7_RX_PATH_MIX_SEC1:
	case SDM660_WSA_RX8_RX_PATH_CTL ... SDM660_WSA_RX8_RX_PATH_SEC3:
	case SDM660_WSA_RX8_RX_PATH_SEC5 ... SDM660_WSA_RX8_RX_PATH_MIX_SEC1:
		return SDM660_WSA_PAGE_B;
	case SDM660_WSA_BOOST0_BOOST_PATH_CTL ... SDM660_WSA_BOOST0_BOOST_CFG2:
	case SDM660_WSA_BOOST1_BOOST_PATH_CTL ... SDM660_WSA_BOOST1_BOOST_CFG2:
	case SDM660_WSA_AHB_BRIDGE_WR_DATA_0 ... SDM660_WSA_AHB_BRIDGE_ACCESS_STATUS:
		return SDM660_WSA_PAGE_C;
	case SDM660_WSA_CLK_RST_CTRL_MCLK_CONTROL ... SDM660_WSA_CLK_RST_CTRL_SWR_CONTROL:
	case SDM660_WSA_TOP_TOP_CFG0 ... SDM660_WSA_TOP_BLOCKS_RESET:
		return SDM660_WSA_PAGE_D;
	default:
		return -EINVAL;
	}
}

static bool sdm660_wsa_readable_reg(struct device *dev, unsigned int reg)
{
	return sdm660_wsa_reg_page(reg) >= 0;
}

static bool sdm660_wsa_writeable_reg(struct device *dev, unsigned int reg)
{
	switch (reg) {
	case SDM660_WSA_COMPANDER7_CTL6:
	case SDM660_WSA_COMPANDER8_CTL6:
	case SDM660_WSA_AHB_BRIDGE_RD_DATA_0 ... SDM660_WSA_AHB_BRIDGE_RD_DATA_3:
	case SDM660_WSA_AHB_BRIDGE_ACCESS_STATUS:
		return false;
	default:
		return sdm660_wsa_reg_page(reg) >= 0;
	}
}

static bool sdm660_wsa_volatile_reg(struct device *dev, unsigned int reg)
{
	switch (reg) {
	case SDM660_WSA_AHB_BRIDGE_WR_DATA_0 ... SDM660_WSA_AHB_BRIDGE_RD_DATA_3:
	case SDM660_WSA_AHB_BRIDGE_ACCESS_STATUS:
	case SDM660_WSA_CLK_RST_CTRL_MCLK_CONTROL:
	case SDM660_WSA_CLK_RST_CTRL_FS_CNT_CONTROL:
		return true;
	default:
		return false;
	}
}

/*
 * Switch the active hardware page when needed. Caller accesses are serialized
 * by the regmap lock, which protects priv->cur_page.
 */
static int sdm660_wsa_select_page(struct sdm660_wsa_priv *priv,
				  unsigned int reg)
{
	int page;

	page = sdm660_wsa_reg_page(reg);
	if (page < 0)
		return page;

	if (page != priv->cur_page) {
		writel(page, priv->base + SDM660_WSA_PAGE_REG);
		priv->cur_page = page;
	}

	return 0;
}

static int sdm660_wsa_reg_read(void *context, unsigned int reg,
			       unsigned int *val)
{
	struct sdm660_wsa_priv *priv = context;
	int ret;

	ret = sdm660_wsa_select_page(priv, reg);
	if (ret)
		return ret;

	*val = readl(priv->base + reg) & 0xff;

	return 0;
}

static int sdm660_wsa_reg_write(void *context, unsigned int reg,
				unsigned int val)
{
	struct sdm660_wsa_priv *priv = context;
	int ret;

	ret = sdm660_wsa_select_page(priv, reg);
	if (ret)
		return ret;

	writel(val & 0xff, priv->base + reg);

	return 0;
}

static const struct regmap_config sdm660_wsa_regmap_config = {
	.name = "sdm660-lpass-wsa-codec",
	.reg_bits = 16,
	.val_bits = 8,
	.reg_stride = 4,
	.max_register = SDM660_WSA_MAX_REGISTER,
	.fast_io = true,
	.cache_type = REGCACHE_MAPLE,
	.reg_defaults = sdm660_wsa_defaults,
	.num_reg_defaults = ARRAY_SIZE(sdm660_wsa_defaults),
	.reg_read = sdm660_wsa_reg_read,
	.reg_write = sdm660_wsa_reg_write,
	.readable_reg = sdm660_wsa_readable_reg,
	.writeable_reg = sdm660_wsa_writeable_reg,
	.volatile_reg = sdm660_wsa_volatile_reg,
};

static int sdm660_wsa_apply_reg_table(struct sdm660_wsa_priv *priv,
				      const struct sdm660_wsa_reg_mask_val *regs,
				      size_t count)
{
	size_t i;
	int ret;

	for (i = 0; i < count; i++) {
		ret = regmap_update_bits(priv->regmap, regs[i].reg,
					 regs[i].mask, regs[i].val);
		if (ret)
			return ret;
	}

	return 0;
}

static int sdm660_wsa_init_regs(struct sdm660_wsa_priv *priv)
{
	int ret;

	ret = sdm660_wsa_apply_reg_table(priv, sdm660_wsa_reg_init,
					 ARRAY_SIZE(sdm660_wsa_reg_init));
	if (ret)
		return ret;

	return sdm660_wsa_apply_reg_table(priv, sdm660_wsa_spkr_wsa8815,
					  ARRAY_SIZE(sdm660_wsa_spkr_wsa8815));
}

/*
 * Reference-count the internal 9.6 MHz MCLK gate and frame-sync counter
 * shared between the DAPM INT_MCLK1 supply and the child SoundWire clock.
 */
static int sdm660_wsa_mclk_enable(struct sdm660_wsa_priv *priv, bool enable)
{
	int ret = 0;

	mutex_lock(&priv->mclk_lock);
	if (enable) {
		if (priv->mclk_users == 0) {
			ret = regmap_update_bits(priv->regmap,
						 SDM660_WSA_CLK_RST_CTRL_FS_CNT_CONTROL,
						 SDM660_WSA_FS_CNT_EN_MASK,
						 SDM660_WSA_FS_CNT_EN_MASK);
			if (ret)
				goto out_unlock;

			ret = regmap_update_bits(priv->regmap,
						 SDM660_WSA_CLK_RST_CTRL_MCLK_CONTROL,
						 SDM660_WSA_MCLK_EN_MASK,
						 SDM660_WSA_MCLK_EN_MASK);
			if (ret) {
				regmap_update_bits(priv->regmap,
						   SDM660_WSA_CLK_RST_CTRL_FS_CNT_CONTROL,
						   SDM660_WSA_FS_CNT_EN_MASK, 0);
				goto out_unlock;
			}

			/* Configure 9.6 MHz MCLK frequency */
			ret = regmap_update_bits(priv->regmap,
						 SDM660_WSA_TOP_FREQ_MCLK,
						 SDM660_WSA_TOP_FREQ_MCLK_9P6_MASK,
						 SDM660_WSA_TOP_FREQ_MCLK_9P6_MASK);
			if (ret) {
				regmap_update_bits(priv->regmap,
						   SDM660_WSA_CLK_RST_CTRL_MCLK_CONTROL,
						   SDM660_WSA_MCLK_EN_MASK, 0);
				regmap_update_bits(priv->regmap,
						   SDM660_WSA_CLK_RST_CTRL_FS_CNT_CONTROL,
						   SDM660_WSA_FS_CNT_EN_MASK, 0);
				goto out_unlock;
			}
		}
		priv->mclk_users++;
	} else {
		if (WARN_ON_ONCE(priv->mclk_users == 0))
			goto out_unlock;

		priv->mclk_users--;
		if (priv->mclk_users == 0) {
			regmap_update_bits(priv->regmap,
					   SDM660_WSA_CLK_RST_CTRL_FS_CNT_CONTROL,
					   SDM660_WSA_FS_CNT_EN_MASK, 0);
			regmap_update_bits(priv->regmap,
					   SDM660_WSA_CLK_RST_CTRL_MCLK_CONTROL,
					   SDM660_WSA_MCLK_EN_MASK, 0);
		}
	}

out_unlock:
	mutex_unlock(&priv->mclk_lock);
	return ret;
}

/*
 * Expose swr_clk as a sleeping CCF clock to the SoundWire child so enabling
 * it keeps runtime PM active while bringing up the 9.6 MHz MCLK gate, the
 * SoundWire clock control bit, and the 153.6 MHz NPL clock together.
 */
static int sdm660_wsa_swr_clk_prepare(struct clk_hw *hw)
{
	struct sdm660_wsa_priv *priv = to_sdm660_wsa(hw);
	struct device *dev = priv->dev;
	int ret;

	ret = pm_runtime_resume_and_get(dev);
	if (ret < 0)
		return ret;

	ret = sdm660_wsa_mclk_enable(priv, true);
	if (ret)
		goto err_rpm;

	ret = regmap_update_bits(priv->regmap,
				 SDM660_WSA_CLK_RST_CTRL_SWR_CONTROL,
				 SDM660_WSA_SWR_CLK_EN_MASK,
				 SDM660_WSA_SWR_CLK_EN_MASK);
	if (ret)
		goto err_mclk;

	ret = clk_prepare_enable(priv->npl);
	if (ret)
		goto err_swr_ctl;

	return 0;

err_swr_ctl:
	regmap_update_bits(priv->regmap, SDM660_WSA_CLK_RST_CTRL_SWR_CONTROL,
			   SDM660_WSA_SWR_CLK_EN_MASK, 0);
err_mclk:
	sdm660_wsa_mclk_enable(priv, false);
err_rpm:
	pm_runtime_put_autosuspend(dev);
	return ret;
}

static void sdm660_wsa_swr_clk_unprepare(struct clk_hw *hw)
{
	struct sdm660_wsa_priv *priv = to_sdm660_wsa(hw);
	struct device *dev = priv->dev;

	regmap_update_bits(priv->regmap, SDM660_WSA_CLK_RST_CTRL_SWR_CONTROL,
			   SDM660_WSA_SWR_CLK_EN_MASK, 0);
	sdm660_wsa_mclk_enable(priv, false);
	clk_disable_unprepare(priv->npl);
	pm_runtime_mark_last_busy(dev);
	pm_runtime_put_autosuspend(dev);
}

static int sdm660_wsa_swr_clk_is_prepared(struct clk_hw *hw)
{
	struct sdm660_wsa_priv *priv = to_sdm660_wsa(hw);
	unsigned int val = 0;
	int ret;

	if (IS_ENABLED(CONFIG_PM) && pm_runtime_get_if_in_use(priv->dev) <= 0)
		return 0;

	ret = regmap_read(priv->regmap, SDM660_WSA_CLK_RST_CTRL_SWR_CONTROL,
			  &val);
	if (IS_ENABLED(CONFIG_PM))
		pm_runtime_put_autosuspend(priv->dev);
	if (ret)
		return 0;

	return !!(val & SDM660_WSA_SWR_CLK_EN_MASK);
}

static unsigned long sdm660_wsa_swr_clk_recalc_rate(struct clk_hw *hw,
						    unsigned long parent_rate)
{
	return parent_rate ? parent_rate : SDM660_WSA_MCLK_FREQ;
}

static const struct clk_ops sdm660_wsa_swr_clk_ops = {
	.prepare = sdm660_wsa_swr_clk_prepare,
	.unprepare = sdm660_wsa_swr_clk_unprepare,
	.is_prepared = sdm660_wsa_swr_clk_is_prepared,
	.recalc_rate = sdm660_wsa_swr_clk_recalc_rate,
};

static int sdm660_wsa_register_swr_clk(struct sdm660_wsa_priv *priv)
{
	struct device *dev = priv->dev;
	struct clk_parent_data parent_data = { .fw_name = "mclk" };
	struct clk_init_data init = {
		.name = "swr_clk",
		.ops = &sdm660_wsa_swr_clk_ops,
		.parent_data = &parent_data,
		.num_parents = 1,
	};
	int ret;

	of_property_read_string(dev_of_node(dev), "clock-output-names",
				&init.name);
	priv->hw.init = &init;

	ret = devm_clk_hw_register(dev, &priv->hw);
	if (ret)
		return ret;

	return devm_of_clk_add_hw_provider(dev, of_clk_hw_simple_get,
					   &priv->hw);
}

static int sdm660_wsa_int_mclk1_event(struct snd_soc_dapm_widget *w,
				      struct snd_kcontrol *kcontrol, int event)
{
	struct snd_soc_component *component = snd_soc_dapm_to_component(w->dapm);
	struct sdm660_wsa_priv *priv = snd_soc_component_get_drvdata(component);
	int ret;

	switch (event) {
	case SND_SOC_DAPM_PRE_PMU:
		ret = pm_runtime_resume_and_get(priv->dev);
		if (ret < 0)
			return ret;

		ret = sdm660_wsa_mclk_enable(priv, true);
		if (ret) {
			pm_runtime_put_autosuspend(priv->dev);
			return ret;
		}
		break;
	case SND_SOC_DAPM_POST_PMD:
		sdm660_wsa_mclk_enable(priv, false);
		pm_runtime_mark_last_busy(priv->dev);
		pm_runtime_put_autosuspend(priv->dev);
		break;
	default:
		return -EINVAL;
	}

	return 0;
}

static void sdm660_wsa_hd2_control(struct snd_soc_component *component,
				   u16 reg, int event)
{
	u16 hd2_scale_reg;
	u16 hd2_enable_reg;

	if (reg == SDM660_WSA_RX7_RX_PATH_CTL) {
		hd2_scale_reg = SDM660_WSA_RX7_RX_PATH_SEC3;
		hd2_enable_reg = SDM660_WSA_RX7_RX_PATH_CFG0;
	} else if (reg == SDM660_WSA_RX8_RX_PATH_CTL) {
		hd2_scale_reg = SDM660_WSA_RX8_RX_PATH_SEC3;
		hd2_enable_reg = SDM660_WSA_RX8_RX_PATH_CFG0;
	} else {
		return;
	}

	if (SND_SOC_DAPM_EVENT_ON(event)) {
		snd_soc_component_update_bits(component, hd2_scale_reg,
					      SDM660_WSA_RX_PATH_HD2_ALPHA_MASK,
					      0x10);
		snd_soc_component_update_bits(component, hd2_scale_reg,
					      SDM660_WSA_RX_PATH_HD2_SCALE_MASK,
					      0x01);
		snd_soc_component_update_bits(component, hd2_enable_reg,
					      SDM660_WSA_RX_PATH_HD2_EN_MASK,
					      SDM660_WSA_RX_PATH_HD2_EN_MASK);
	} else if (SND_SOC_DAPM_EVENT_OFF(event)) {
		snd_soc_component_update_bits(component, hd2_enable_reg,
					      SDM660_WSA_RX_PATH_HD2_EN_MASK,
					      0);
		snd_soc_component_update_bits(component, hd2_scale_reg,
					      SDM660_WSA_RX_PATH_HD2_SCALE_MASK,
					      0);
		snd_soc_component_update_bits(component, hd2_scale_reg,
					      SDM660_WSA_RX_PATH_HD2_ALPHA_MASK,
					      0);
	}
}

static void sdm660_wsa_config_compander(struct snd_soc_component *component,
					int comp, int event)
{
	struct sdm660_wsa_priv *priv = snd_soc_component_get_drvdata(component);
	u16 comp_ctl0_reg, rx_path_cfg0_reg;

	if (comp < SDM660_WSA_COMP1 || comp >= SDM660_WSA_COMP_MAX)
		return;

	if (!priv->comp_enabled[comp])
		return;

	comp_ctl0_reg = SDM660_WSA_COMPANDER7_CTL0 + (comp * 0x20);
	rx_path_cfg0_reg = SDM660_WSA_RX7_RX_PATH_CFG0 + (comp * 0x1e0);

	if (SND_SOC_DAPM_EVENT_ON(event)) {
		snd_soc_component_update_bits(component, comp_ctl0_reg,
					      SDM660_WSA_COMP_CLK_EN_MASK,
					      SDM660_WSA_COMP_CLK_EN_MASK);
		snd_soc_component_update_bits(component, comp_ctl0_reg,
					      SDM660_WSA_COMP_SOFT_RST_MASK,
					      SDM660_WSA_COMP_SOFT_RST_MASK);
		snd_soc_component_update_bits(component, comp_ctl0_reg,
					      SDM660_WSA_COMP_SOFT_RST_MASK, 0);
		snd_soc_component_update_bits(component, rx_path_cfg0_reg,
					      SDM660_WSA_RX_PATH_COMP_EN_MASK,
					      SDM660_WSA_RX_PATH_COMP_EN_MASK);
	} else if (SND_SOC_DAPM_EVENT_OFF(event)) {
		snd_soc_component_update_bits(component, comp_ctl0_reg,
					      SDM660_WSA_COMP_HALT_MASK,
					      SDM660_WSA_COMP_HALT_MASK);
		snd_soc_component_update_bits(component, rx_path_cfg0_reg,
					      SDM660_WSA_RX_PATH_COMP_EN_MASK,
					      0);
		snd_soc_component_update_bits(component, comp_ctl0_reg,
					      SDM660_WSA_COMP_SOFT_RST_MASK,
					      SDM660_WSA_COMP_SOFT_RST_MASK);
		snd_soc_component_update_bits(component, comp_ctl0_reg,
					      SDM660_WSA_COMP_SOFT_RST_MASK, 0);
		snd_soc_component_update_bits(component, comp_ctl0_reg,
					      SDM660_WSA_COMP_CLK_EN_MASK, 0);
		snd_soc_component_update_bits(component, comp_ctl0_reg,
					      SDM660_WSA_COMP_HALT_MASK, 0);
	}
}

/*
 * Anti-pop power-up sequence for the RX interpolator path: mute the PGA in
 * PRE_PMU before enabling the clock, then reset the compander and rewrite
 * the digital volume in POST_PMU while muted. The following CHAIN widget
 * releases the mute once the boost path is ready.
 */
static int sdm660_wsa_enable_interpolator(struct snd_soc_dapm_widget *w,
					  struct snd_kcontrol *kcontrol,
					  int event)
{
	struct snd_soc_component *component = snd_soc_dapm_to_component(w->dapm);
	unsigned int val;
	u16 reg, gain_reg;

	switch (w->shift) {
	case SDM660_WSA_COMP1:
		reg = SDM660_WSA_RX7_RX_PATH_CTL;
		gain_reg = SDM660_WSA_RX7_RX_VOL_CTL;
		break;
	case SDM660_WSA_COMP2:
		reg = SDM660_WSA_RX8_RX_PATH_CTL;
		gain_reg = SDM660_WSA_RX8_RX_VOL_CTL;
		break;
	default:
		return -EINVAL;
	}

	switch (event) {
	case SND_SOC_DAPM_PRE_PMU:
		snd_soc_component_update_bits(component, reg,
					      SDM660_WSA_RX_PATH_PGA_MUTE_MASK,
					      SDM660_WSA_RX_PATH_PGA_MUTE_MASK);
		sdm660_wsa_hd2_control(component, reg, event);
		snd_soc_component_update_bits(component, reg,
					      SDM660_WSA_RX_PATH_CLK_EN_MASK,
					      SDM660_WSA_RX_PATH_CLK_EN_MASK);
		break;
	case SND_SOC_DAPM_POST_PMU:
		sdm660_wsa_config_compander(component, w->shift, event);
		/* Re-write volume after the interpolator clock is enabled */
		val = snd_soc_component_read(component, gain_reg);
		snd_soc_component_write(component, gain_reg, val);
		break;
	case SND_SOC_DAPM_POST_PMD:
		snd_soc_component_update_bits(component, reg,
					      SDM660_WSA_RX_PATH_CLK_EN_MASK,
					      0);
		snd_soc_component_update_bits(component, reg,
					      SDM660_WSA_RX_PATH_RESET_MASK,
					      SDM660_WSA_RX_PATH_RESET_MASK);
		snd_soc_component_update_bits(component, reg,
					      SDM660_WSA_RX_PATH_RESET_MASK,
					      0);
		sdm660_wsa_hd2_control(component, reg, event);
		sdm660_wsa_config_compander(component, w->shift, event);
		break;
	default:
		return -EINVAL;
	}

	return 0;
}

/*
 * Enable the speaker boost path in PRE_PMU and clear PGA_MUTE in POST_PMU
 * after the upstream INTERP widget finishes compander reset and gain setup.
 */
static int sdm660_wsa_spk_boost_event(struct snd_soc_dapm_widget *w,
				      struct snd_kcontrol *kcontrol, int event)
{
	struct snd_soc_component *component = snd_soc_dapm_to_component(w->dapm);
	u16 boost_path_ctl, rx_cfg1, rx_ctl;

	switch (w->shift) {
	case SDM660_WSA_COMP1:
		boost_path_ctl = SDM660_WSA_BOOST0_BOOST_PATH_CTL;
		rx_cfg1 = SDM660_WSA_RX7_RX_PATH_CFG1;
		rx_ctl = SDM660_WSA_RX7_RX_PATH_CTL;
		break;
	case SDM660_WSA_COMP2:
		boost_path_ctl = SDM660_WSA_BOOST1_BOOST_PATH_CTL;
		rx_cfg1 = SDM660_WSA_RX8_RX_PATH_CFG1;
		rx_ctl = SDM660_WSA_RX8_RX_PATH_CTL;
		break;
	default:
		return -EINVAL;
	}

	switch (event) {
	case SND_SOC_DAPM_PRE_PMU:
		snd_soc_component_update_bits(component, boost_path_ctl,
					      SDM660_WSA_BOOST_PATH_EN_MASK,
					      SDM660_WSA_BOOST_PATH_EN_MASK);
		snd_soc_component_update_bits(component, rx_cfg1,
					      SDM660_WSA_RX_PATH_SMART_BST_EN_MASK,
					      SDM660_WSA_RX_PATH_SMART_BST_EN_MASK);
		break;
	case SND_SOC_DAPM_POST_PMU:
		snd_soc_component_update_bits(component, rx_ctl,
					      SDM660_WSA_RX_PATH_PGA_MUTE_MASK,
					      0);
		break;
	case SND_SOC_DAPM_POST_PMD:
		snd_soc_component_update_bits(component, rx_cfg1,
					      SDM660_WSA_RX_PATH_SMART_BST_EN_MASK,
					      0);
		snd_soc_component_update_bits(component, boost_path_ctl,
					      SDM660_WSA_BOOST_PATH_EN_MASK, 0);
		break;
	default:
		return -EINVAL;
	}

	return 0;
}

static int sdm660_wsa_get_compander(struct snd_kcontrol *kcontrol,
				    struct snd_ctl_elem_value *ucontrol)
{
	struct snd_soc_component *component = snd_kcontrol_chip(kcontrol);
	struct soc_mixer_control *mc =
		(struct soc_mixer_control *)kcontrol->private_value;
	struct sdm660_wsa_priv *priv = snd_soc_component_get_drvdata(component);

	if (mc->shift >= SDM660_WSA_COMP_MAX)
		return -EINVAL;

	ucontrol->value.integer.value[0] = priv->comp_enabled[mc->shift];

	return 0;
}

static int sdm660_wsa_set_compander(struct snd_kcontrol *kcontrol,
				    struct snd_ctl_elem_value *ucontrol)
{
	struct snd_soc_component *component = snd_kcontrol_chip(kcontrol);
	struct soc_mixer_control *mc =
		(struct soc_mixer_control *)kcontrol->private_value;
	struct sdm660_wsa_priv *priv = snd_soc_component_get_drvdata(component);
	long value = ucontrol->value.integer.value[0];

	if (mc->shift >= SDM660_WSA_COMP_MAX || value < 0 || value > 1)
		return -EINVAL;

	if (priv->comp_enabled[mc->shift] == value)
		return 0;

	priv->comp_enabled[mc->shift] = value;

	return 1;
}

static int sdm660_wsa_hw_params(struct snd_pcm_substream *substream,
				struct snd_pcm_hw_params *params,
				struct snd_soc_dai *dai)
{
	struct snd_soc_component *component = dai->component;
	u8 clk_fs_rate, fs_rate;
	unsigned int word_len;

	switch (params_rate(params)) {
	case 8000:
		clk_fs_rate = 0x00;
		fs_rate = 0x00;
		break;
	case 16000:
		clk_fs_rate = 0x01;
		fs_rate = 0x01;
		break;
	case 32000:
		clk_fs_rate = 0x02;
		fs_rate = 0x03;
		break;
	case 48000:
		clk_fs_rate = 0x03;
		fs_rate = 0x04;
		break;
	case 96000:
		clk_fs_rate = 0x04;
		fs_rate = 0x05;
		break;
	case 192000:
		clk_fs_rate = 0x05;
		fs_rate = 0x06;
		break;
	default:
		dev_err(component->dev, "unsupported sampling rate %u\n",
			params_rate(params));
		return -EINVAL;
	}

	switch (params_format(params)) {
	case SNDRV_PCM_FORMAT_S16_LE:
		word_len = SDM660_WSA_RX_I2S_WORD_LEN_16;
		break;
	case SNDRV_PCM_FORMAT_S24_LE:
		word_len = 0;
		break;
	default:
		dev_err(component->dev, "unsupported format %d\n",
			params_format(params));
		return -EINVAL;
	}

	snd_soc_component_update_bits(component, SDM660_WSA_TOP_RX_I2S_CTL,
				      SDM660_WSA_RX_I2S_FS_MASK |
				      SDM660_WSA_RX_I2S_WORD_LEN_16,
				      FIELD_PREP(SDM660_WSA_RX_I2S_FS_MASK,
						 clk_fs_rate) | word_len);
	snd_soc_component_update_bits(component, SDM660_WSA_RX7_RX_PATH_CTL,
				      SDM660_WSA_RX_PATH_FS_MASK, fs_rate);
	snd_soc_component_update_bits(component, SDM660_WSA_RX8_RX_PATH_CTL,
				      SDM660_WSA_RX_PATH_FS_MASK, fs_rate);

	return 0;
}

static const struct snd_soc_dai_ops sdm660_wsa_dai_ops = {
	.hw_params = sdm660_wsa_hw_params,
};

static struct snd_soc_dai_driver sdm660_wsa_dai[] = {
	{
		.name = "sdm660_lpass_wsa_rx1",
		.id = 0,
		.playback = {
			.stream_name = "AIF1_SDW Playback",
			.rates = SDM660_WSA_RATES,
			.formats = SDM660_WSA_FORMATS,
			.rate_min = 8000,
			.rate_max = 192000,
			.channels_min = 1,
			.channels_max = 2,
		},
		.ops = &sdm660_wsa_dai_ops,
	},
};

/* Signed 8-bit two's complement: -84..+40 dB (ALSA value 84 = 0 dB) */
static const DECLARE_TLV_DB_SCALE(digital_gain, -8400, 100, 0);

static const char * const rx_mix1_text[] = {
	"ZERO", "RX4", "RX5"
};

static SOC_ENUM_SINGLE_DECL(rx4_mix1_inp1_enum,
			    SDM660_WSA_TOP_RX7_PATH_INPUT0_MUX, 0,
			    rx_mix1_text);
static SOC_ENUM_SINGLE_DECL(rx4_mix1_inp2_enum,
			    SDM660_WSA_TOP_RX7_PATH_INPUT1_MUX, 0,
			    rx_mix1_text);
static SOC_ENUM_SINGLE_DECL(rx5_mix1_inp1_enum,
			    SDM660_WSA_TOP_RX8_PATH_INPUT0_MUX, 0,
			    rx_mix1_text);
static SOC_ENUM_SINGLE_DECL(rx5_mix1_inp2_enum,
			    SDM660_WSA_TOP_RX8_PATH_INPUT1_MUX, 0,
			    rx_mix1_text);

static const struct snd_kcontrol_new rx4_mix1_inp1_mux =
	SOC_DAPM_ENUM("RX4 MIX1 INP1 Mux", rx4_mix1_inp1_enum);
static const struct snd_kcontrol_new rx4_mix1_inp2_mux =
	SOC_DAPM_ENUM("RX4 MIX1 INP2 Mux", rx4_mix1_inp2_enum);
static const struct snd_kcontrol_new rx5_mix1_inp1_mux =
	SOC_DAPM_ENUM("RX5 MIX1 INP1 Mux", rx5_mix1_inp1_enum);
static const struct snd_kcontrol_new rx5_mix1_inp2_mux =
	SOC_DAPM_ENUM("RX5 MIX1 INP2 Mux", rx5_mix1_inp2_enum);

static const struct snd_kcontrol_new sdm660_wsa_snd_controls[] = {
	SOC_SINGLE_S8_TLV("RX4 Digital Volume", SDM660_WSA_RX7_RX_VOL_CTL,
			  -84, 40, digital_gain),
	SOC_SINGLE_S8_TLV("RX5 Digital Volume", SDM660_WSA_RX8_RX_VOL_CTL,
			  -84, 40, digital_gain),
	SOC_SINGLE_EXT("COMP1 Switch", SND_SOC_NOPM, SDM660_WSA_COMP1, 1, 0,
		       sdm660_wsa_get_compander, sdm660_wsa_set_compander),
	SOC_SINGLE_EXT("COMP2 Switch", SND_SOC_NOPM, SDM660_WSA_COMP2, 1, 0,
		       sdm660_wsa_get_compander, sdm660_wsa_set_compander),
};

static const struct snd_soc_dapm_widget sdm660_wsa_dapm_widgets[] = {
	SND_SOC_DAPM_AIF_IN("I2S RX4", "AIF1_SDW Playback", 0,
			    SND_SOC_NOPM, 0, 0),
	SND_SOC_DAPM_AIF_IN("I2S RX5", "AIF1_SDW Playback", 0,
			    SND_SOC_NOPM, 0, 0),

	SND_SOC_DAPM_MUX("RX4 MIX1 INP1", SND_SOC_NOPM, 0, 0,
			 &rx4_mix1_inp1_mux),
	SND_SOC_DAPM_MUX("RX4 MIX1 INP2", SND_SOC_NOPM, 0, 0,
			 &rx4_mix1_inp2_mux),
	SND_SOC_DAPM_MUX("RX5 MIX1 INP1", SND_SOC_NOPM, 0, 0,
			 &rx5_mix1_inp1_mux),
	SND_SOC_DAPM_MUX("RX5 MIX1 INP2", SND_SOC_NOPM, 0, 0,
			 &rx5_mix1_inp2_mux),

	SND_SOC_DAPM_MIXER("RX4 MIX1", SND_SOC_NOPM, 0, 0, NULL, 0),
	SND_SOC_DAPM_MIXER("RX5 MIX1", SND_SOC_NOPM, 0, 0, NULL, 0),

	SND_SOC_DAPM_MIXER_E("RX INT4 INTERP", SND_SOC_NOPM,
			     SDM660_WSA_COMP1, 0, NULL, 0,
			     sdm660_wsa_enable_interpolator,
			     SND_SOC_DAPM_PRE_PMU | SND_SOC_DAPM_POST_PMU |
			     SND_SOC_DAPM_POST_PMD),
	SND_SOC_DAPM_MIXER_E("RX INT5 INTERP", SND_SOC_NOPM,
			     SDM660_WSA_COMP2, 0, NULL, 0,
			     sdm660_wsa_enable_interpolator,
			     SND_SOC_DAPM_PRE_PMU | SND_SOC_DAPM_POST_PMU |
			     SND_SOC_DAPM_POST_PMD),

	SND_SOC_DAPM_MIXER_E("RX INT4 CHAIN", SND_SOC_NOPM,
			     SDM660_WSA_COMP1, 0, NULL, 0,
			     sdm660_wsa_spk_boost_event,
			     SND_SOC_DAPM_PRE_PMU | SND_SOC_DAPM_POST_PMU |
			     SND_SOC_DAPM_POST_PMD),
	SND_SOC_DAPM_MIXER_E("RX INT5 CHAIN", SND_SOC_NOPM,
			     SDM660_WSA_COMP2, 0, NULL, 0,
			     sdm660_wsa_spk_boost_event,
			     SND_SOC_DAPM_PRE_PMU | SND_SOC_DAPM_POST_PMU |
			     SND_SOC_DAPM_POST_PMD),

	SND_SOC_DAPM_OUTPUT("SPK1 OUT"),
	SND_SOC_DAPM_OUTPUT("SPK2 OUT"),

	SND_SOC_DAPM_SUPPLY_S("INT_MCLK1", -2, SND_SOC_NOPM, 0, 0,
			      sdm660_wsa_int_mclk1_event,
			      SND_SOC_DAPM_PRE_PMU | SND_SOC_DAPM_POST_PMD),
	SND_SOC_DAPM_SUPPLY_S("SDW_CONN", -1, SDM660_WSA_TOP_I2S_CLK, 0, 0,
			      NULL, 0),
	SND_SOC_DAPM_SUPPLY("SDW_RX_I2S_CLK", SDM660_WSA_TOP_RX_I2S_CTL, 0, 0,
			    NULL, 0),
};

static const struct snd_soc_dapm_route sdm660_wsa_dapm_routes[] = {
	{ "SDW_RX_I2S_CLK", NULL, "INT_MCLK1" },
	{ "SDW_RX_I2S_CLK", NULL, "SDW_CONN" },
	{ "I2S RX4", NULL, "SDW_RX_I2S_CLK" },
	{ "I2S RX5", NULL, "SDW_RX_I2S_CLK" },

	{ "RX4 MIX1 INP1", "RX4", "I2S RX4" },
	{ "RX4 MIX1 INP1", "RX5", "I2S RX5" },
	{ "RX4 MIX1 INP2", "RX4", "I2S RX4" },
	{ "RX4 MIX1 INP2", "RX5", "I2S RX5" },
	{ "RX5 MIX1 INP1", "RX4", "I2S RX4" },
	{ "RX5 MIX1 INP1", "RX5", "I2S RX5" },
	{ "RX5 MIX1 INP2", "RX4", "I2S RX4" },
	{ "RX5 MIX1 INP2", "RX5", "I2S RX5" },

	{ "RX4 MIX1", NULL, "RX4 MIX1 INP1" },
	{ "RX4 MIX1", NULL, "RX4 MIX1 INP2" },
	{ "RX5 MIX1", NULL, "RX5 MIX1 INP1" },
	{ "RX5 MIX1", NULL, "RX5 MIX1 INP2" },

	{ "RX INT4 INTERP", NULL, "RX4 MIX1" },
	{ "RX INT4 CHAIN", NULL, "RX INT4 INTERP" },
	{ "SPK1 OUT", NULL, "RX INT4 CHAIN" },

	{ "RX INT5 INTERP", NULL, "RX5 MIX1" },
	{ "RX INT5 CHAIN", NULL, "RX INT5 INTERP" },
	{ "SPK2 OUT", NULL, "RX INT5 CHAIN" },
};

static const struct snd_soc_component_driver sdm660_wsa_component_drv = {
	.name = "sdm660-lpass-wsa-codec",
	.controls = sdm660_wsa_snd_controls,
	.num_controls = ARRAY_SIZE(sdm660_wsa_snd_controls),
	.dapm_widgets = sdm660_wsa_dapm_widgets,
	.num_dapm_widgets = ARRAY_SIZE(sdm660_wsa_dapm_widgets),
	.dapm_routes = sdm660_wsa_dapm_routes,
	.num_dapm_routes = ARRAY_SIZE(sdm660_wsa_dapm_routes),
	.endianness = 1,
};

static int sdm660_wsa_runtime_suspend(struct device *dev)
{
	struct sdm660_wsa_priv *priv = dev_get_drvdata(dev);

	regcache_cache_only(priv->regmap, true);
	regcache_mark_dirty(priv->regmap);
	clk_disable_unprepare(priv->mclk);

	return 0;
}

static int sdm660_wsa_runtime_resume(struct device *dev)
{
	struct sdm660_wsa_priv *priv = dev_get_drvdata(dev);
	int ret;

	ret = clk_prepare_enable(priv->mclk);
	if (ret)
		return ret;

	/* Hardware may have lost page selection while suspended */
	priv->cur_page = SDM660_WSA_PAGE_INVALID;
	regcache_cache_only(priv->regmap, false);
	ret = regcache_sync(priv->regmap);
	if (ret) {
		regcache_cache_only(priv->regmap, true);
		regcache_mark_dirty(priv->regmap);
		clk_disable_unprepare(priv->mclk);
		return ret;
	}

	return 0;
}

static void sdm660_wsa_rpm_disable(void *data)
{
	struct device *dev = data;
	struct sdm660_wsa_priv *priv = dev_get_drvdata(dev);

	pm_runtime_dont_use_autosuspend(dev);
	pm_runtime_disable(dev);
	if (!pm_runtime_status_suspended(dev)) {
		clk_disable_unprepare(priv->mclk);
		pm_runtime_set_suspended(dev);
	}
}

static int sdm660_wsa_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct sdm660_wsa_priv *priv;
	int ret;

	priv = devm_kzalloc(dev, sizeof(*priv), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;

	priv->dev = dev;
	priv->cur_page = SDM660_WSA_PAGE_INVALID;
	mutex_init(&priv->mclk_lock);

	priv->base = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(priv->base))
		return PTR_ERR(priv->base);

	priv->mclk = devm_clk_get(dev, "mclk");
	if (IS_ERR(priv->mclk))
		return dev_err_probe(dev, PTR_ERR(priv->mclk),
				     "failed to get mclk clock\n");

	priv->npl = devm_clk_get(dev, "npl");
	if (IS_ERR(priv->npl))
		return dev_err_probe(dev, PTR_ERR(priv->npl),
				     "failed to get npl clock\n");

	priv->regmap = devm_regmap_init(dev, NULL, priv,
					&sdm660_wsa_regmap_config);
	if (IS_ERR(priv->regmap))
		return PTR_ERR(priv->regmap);

	dev_set_drvdata(dev, priv);

	ret = clk_prepare_enable(priv->mclk);
	if (ret)
		return dev_err_probe(dev, ret, "failed to enable mclk clock\n");

	ret = sdm660_wsa_init_regs(priv);
	if (ret)
		goto err_disable_mclk;

	pm_runtime_set_active(dev);
	pm_runtime_get_noresume(dev);
	pm_runtime_set_autosuspend_delay(dev, SDM660_WSA_AUTOSUSPEND_MS);
	pm_runtime_use_autosuspend(dev);
	pm_runtime_enable(dev);
	ret = devm_add_action_or_reset(dev, sdm660_wsa_rpm_disable, dev);
	if (ret) {
		pm_runtime_put_noidle(dev);
		return ret;
	}

	ret = sdm660_wsa_register_swr_clk(priv);
	if (ret)
		goto err_rpm_put;

	ret = devm_of_platform_populate(dev);
	if (ret)
		goto err_rpm_put;

	ret = devm_snd_soc_register_component(dev, &sdm660_wsa_component_drv,
					      sdm660_wsa_dai,
					      ARRAY_SIZE(sdm660_wsa_dai));
	if (ret)
		goto err_rpm_put;

	pm_runtime_mark_last_busy(dev);
	pm_runtime_put_autosuspend(dev);

	return 0;

err_rpm_put:
	pm_runtime_put_noidle(dev);
	return ret;

err_disable_mclk:
	clk_disable_unprepare(priv->mclk);
	return ret;
}

static const struct dev_pm_ops sdm660_wsa_pm_ops = {
	RUNTIME_PM_OPS(sdm660_wsa_runtime_suspend, sdm660_wsa_runtime_resume,
		       NULL)
};

static const struct of_device_id sdm660_wsa_dt_match[] = {
	{ .compatible = "qcom,sdm660-lpass-wsa-codec" },
	{}
};
MODULE_DEVICE_TABLE(of, sdm660_wsa_dt_match);

static struct platform_driver sdm660_wsa_driver = {
	.driver = {
		.name = "sdm660-lpass-wsa-codec",
		.of_match_table = sdm660_wsa_dt_match,
		.pm = pm_ptr(&sdm660_wsa_pm_ops),
	},
	.probe = sdm660_wsa_probe,
};
module_platform_driver(sdm660_wsa_driver);

MODULE_DESCRIPTION("Qualcomm SDM660 LPASS WSA Digital Codec driver");
MODULE_LICENSE("GPL");
