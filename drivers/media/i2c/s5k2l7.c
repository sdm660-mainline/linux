// SPDX-License-Identifier: GPL-2.0
/*
 * Samsung S5K2L7 12MP Dual-Pixel image sensor driver
 *
 * Mainline Linux V4L2 CSI-2 sensor driver for Motorola Moto X4 (payton).
 */

#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/pm_runtime.h>
#include <linux/regulator/consumer.h>
#include <linux/units.h>
#include <media/v4l2-cci.h>
#include <media/v4l2-ctrls.h>
#include <media/v4l2-device.h>
#include <media/v4l2-fwnode.h>

#define S5K2L7_MCLK_FREQ_24MHZ		(24 * HZ_PER_MHZ)
#define S5K2L7_DATA_LANES			4
#define S5K2L7_REG_CHIP_ID			CCI_REG16(0x0000)
#define S5K2L7_CHIP_ID			0x20c7
#define S5K2L7_REG_EXPOSURE		CCI_REG16(0x0202)
#define S5K2L7_REG_AGAIN			CCI_REG16(0x0204)
#define S5K2L7_REG_VTS			CCI_REG16(0x0340)
#define S5K2L7_REG_TEST_PATTERN		CCI_REG16(0x0600)
#define S5K2L7_VTS_MAX			0xffff
#define S5K2L7_EXPOSURE_MIN		4
#define S5K2L7_EXPOSURE_MARGIN		8
#define S5K2L7_AGAIN_MIN			0x0020
#define S5K2L7_AGAIN_MAX			0x0200
#define S5K2L7_AGAIN_DEFAULT		0x0080

#define to_s5k2l7(_sd)			container_of(_sd, struct s5k2l7, sd)

static const s64 s5k2l7_link_freq_menu[] = {
	666000000ULL,
	351000000ULL,
};

static const char * const s5k2l7_supply_names[] = {
	"afvdd",
	"vdda",
	"vddd",
	"vddio",
};
#define S5K2L7_NUM_SUPPLIES	ARRAY_SIZE(s5k2l7_supply_names)

static const char * const s5k2l7_test_pattern_menu[] = {
	"Disabled",
	"Solid Color",
	"Color Bars",
	"Fade to Grey Color Bars",
	"PN9",
};

struct s5k2l7_mode {
	u32 width;
	u32 height;
	u32 hts;
	u32 vts;
	u32 link_freq_idx;
	u64 pixel_rate;
	const struct cci_reg_sequence *regs;
	unsigned int num_regs;
};

struct s5k2l7 {
	struct device *dev;
	struct regmap *regmap;
	struct clk *mclk;
	struct gpio_desc *reset_gpio;
	struct regulator_bulk_data supplies[S5K2L7_NUM_SUPPLIES];
	struct v4l2_subdev sd;
	struct media_pad pad;
	struct v4l2_ctrl_handler ctrl_handler;
	struct v4l2_ctrl *link_freq;
	struct v4l2_ctrl *pixel_rate;
	struct v4l2_ctrl *hblank;
	struct v4l2_ctrl *vblank;
	struct v4l2_ctrl *exposure;
	struct i2c_client *vcm_client;
	struct v4l2_ctrl *focus;
	u16 vcm_pos;
	bool vcm_active;
	const struct s5k2l7_mode *mode;
};

static const struct cci_reg_sequence s5k2l7_init_seg0[] = {
	{ CCI_REG16(0x6028), 0x2000 },
	{ CCI_REG16(0x602a), 0xbbf4 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x6028), 0x4000 },
	{ CCI_REG16(0x6010), 0x0001 },
};

static const struct cci_reg_sequence s5k2l7_init_seg1[] = {
	{ CCI_REG16(0x6214), 0x7970 },
	{ CCI_REG16(0x6218), 0x7150 },
	{ CCI_REG16(0x6028), 0x2000 },
	{ CCI_REG16(0x602a), 0x877c },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x6f12), 0x0449 },
	{ CCI_REG16(0x6f12), 0x0348 },
	{ CCI_REG16(0x6f12), 0x044a },
	{ CCI_REG16(0x6f12), 0x4860 },
	{ CCI_REG16(0x6f12), 0x101a },
	{ CCI_REG16(0x6f12), 0x0881 },
	{ CCI_REG16(0x6f12), 0x00f0 },
	{ CCI_REG16(0x6f12), 0x36b8 },
	{ CCI_REG16(0x6f12), 0x2000 },
	{ CCI_REG16(0x6f12), 0x8844 },
	{ CCI_REG16(0x6f12), 0x2000 },
	{ CCI_REG16(0x6f12), 0x5bf0 },
	{ CCI_REG16(0x6f12), 0x2000 },
	{ CCI_REG16(0x6f12), 0xafd4 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x6f12), 0x10b5 },
	{ CCI_REG16(0x6f12), 0x1b4b },
	{ CCI_REG16(0x6f12), 0x0022 },
	{ CCI_REG16(0x6f12), 0x0270 },
	{ CCI_REG16(0x6f12), 0x9979 },
	{ CCI_REG16(0x6f12), 0x4170 },
	{ CCI_REG16(0x6f12), 0x19b1 },
	{ CCI_REG16(0x6f12), 0x8270 },
	{ CCI_REG16(0x6f12), 0xc270 },
	{ CCI_REG16(0x6f12), 0x4271 },
	{ CCI_REG16(0x6f12), 0x16e0 },
	{ CCI_REG16(0x6f12), 0x174a },
	{ CCI_REG16(0x6f12), 0x1168 },
	{ CCI_REG16(0x6f12), 0x91f8 },
	{ CCI_REG16(0x6f12), 0xd410 },
	{ CCI_REG16(0x6f12), 0x8170 },
	{ CCI_REG16(0x6f12), 0x1168 },
	{ CCI_REG16(0x6f12), 0x91f8 },
	{ CCI_REG16(0x6f12), 0xd510 },
	{ CCI_REG16(0x6f12), 0xc170 },
	{ CCI_REG16(0x6f12), 0x93f8 },
	{ CCI_REG16(0x6f12), 0x5330 },
	{ CCI_REG16(0x6f12), 0x1bb1 },
	{ CCI_REG16(0x6f12), 0x1268 },
	{ CCI_REG16(0x6f12), 0x92f8 },
	{ CCI_REG16(0x6f12), 0xd620 },
	{ CCI_REG16(0x6f12), 0x00e0 },
	{ CCI_REG16(0x6f12), 0x0022 },
	{ CCI_REG16(0x6f12), 0x4271 },
	{ CCI_REG16(0x6f12), 0x19b1 },
	{ CCI_REG16(0x6f12), 0x491e },
	{ CCI_REG16(0x6f12), 0x0122 },
	{ CCI_REG16(0x6f12), 0x8a40 },
	{ CCI_REG16(0x6f12), 0x00e0 },
	{ CCI_REG16(0x6f12), 0x0022 },
	{ CCI_REG16(0x6f12), 0x0271 },
	{ CCI_REG16(0x6f12), 0x00f0 },
	{ CCI_REG16(0x6f12), 0x1af8 },
	{ CCI_REG16(0x6f12), 0x08b1 },
	{ CCI_REG16(0x6f12), 0x0120 },
	{ CCI_REG16(0x6f12), 0x10bd },
	{ CCI_REG16(0x6f12), 0x3c20 },
	{ CCI_REG16(0x6f12), 0x00f0 },
	{ CCI_REG16(0x6f12), 0x19f8 },
	{ CCI_REG16(0x6f12), 0x0020 },
	{ CCI_REG16(0x6f12), 0x10bd },
	{ CCI_REG16(0x6f12), 0x10b5 },
	{ CCI_REG16(0x6f12), 0x0022 },
	{ CCI_REG16(0x6f12), 0xaff2 },
	{ CCI_REG16(0x6f12), 0x6301 },
	{ CCI_REG16(0x6f12), 0x0448 },
	{ CCI_REG16(0x6f12), 0x00f0 },
	{ CCI_REG16(0x6f12), 0x15f8 },
	{ CCI_REG16(0x6f12), 0x0449 },
	{ CCI_REG16(0x6f12), 0x0860 },
	{ CCI_REG16(0x6f12), 0x10bd },
	{ CCI_REG16(0x6f12), 0x2000 },
	{ CCI_REG16(0x6f12), 0x0a40 },
	{ CCI_REG16(0x6f12), 0x2000 },
	{ CCI_REG16(0x6f12), 0x08a0 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x6f12), 0x3a9d },
	{ CCI_REG16(0x6f12), 0x2000 },
	{ CCI_REG16(0x6f12), 0x8840 },
	{ CCI_REG16(0x6f12), 0x43f6 },
	{ CCI_REG16(0x6f12), 0xc11c },
	{ CCI_REG16(0x6f12), 0xc0f2 },
	{ CCI_REG16(0x6f12), 0x000c },
	{ CCI_REG16(0x6f12), 0x6047 },
	{ CCI_REG16(0x6f12), 0x40f6 },
	{ CCI_REG16(0x6f12), 0x0f6c },
	{ CCI_REG16(0x6f12), 0xc0f2 },
	{ CCI_REG16(0x6f12), 0x000c },
	{ CCI_REG16(0x6f12), 0x6047 },
	{ CCI_REG16(0x6f12), 0x43f2 },
	{ CCI_REG16(0x6f12), 0xb75c },
	{ CCI_REG16(0x6f12), 0xc0f2 },
	{ CCI_REG16(0x6f12), 0x000c },
	{ CCI_REG16(0x6f12), 0x6047 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x6028), 0x4000 },
	{ CCI_REG16(0xf466), 0x000c },
	{ CCI_REG16(0xf468), 0x000d },
	{ CCI_REG16(0xf488), 0x0008 },
	{ CCI_REG16(0xf414), 0x0007 },
	{ CCI_REG16(0xf416), 0x0004 },
	{ CCI_REG16(0x30c6), 0x0100 },
	{ CCI_REG16(0x30ca), 0x0300 },
	{ CCI_REG16(0x30c8), 0x05dc },
	{ CCI_REG16(0x6b36), 0x5200 },
	{ CCI_REG16(0x6b38), 0x0000 },
	{ CCI_REG16(0x0b04), 0x0101 },
	{ CCI_REG16(0x3094), 0x2800 },
	{ CCI_REG16(0x3096), 0x5400 },
	{ CCI_REG16(0x303e), 0x0000 },
	{ CCI_REG16(0x6028), 0x2000 },
	{ CCI_REG16(0x602a), 0x16c0 },
	{ CCI_REG16(0x6f12), 0x0046 },
	{ CCI_REG16(0x6f12), 0x0046 },
	{ CCI_REG16(0x602a), 0x09e4 },
	{ CCI_REG16(0x6f12), 0xf484 },
	{ CCI_REG16(0x602a), 0x16ba },
	{ CCI_REG16(0x6f12), 0x2608 },
	{ CCI_REG16(0x602a), 0x16be },
	{ CCI_REG16(0x6f12), 0x2608 },
	{ CCI_REG16(0x602a), 0x15f4 },
	{ CCI_REG16(0x6f12), 0x0001 },
	{ CCI_REG16(0x602a), 0x127a },
	{ CCI_REG16(0x6f12), 0x0009 },
	{ CCI_REG16(0x602a), 0x1282 },
	{ CCI_REG16(0x6f12), 0x0013 },
	{ CCI_REG16(0x602a), 0x15f6 },
	{ CCI_REG16(0x6f12), 0x0101 },
	{ CCI_REG16(0x602a), 0x14c8 },
	{ CCI_REG16(0x6f12), 0x00be },
	{ CCI_REG16(0x602a), 0x15ee },
	{ CCI_REG16(0x6f12), 0x0107 },
	{ CCI_REG16(0x602a), 0x4c64 },
	{ CCI_REG16(0x6f12), 0x0101 },
	{ CCI_REG16(0x602a), 0x4c6a },
	{ CCI_REG16(0x6f12), 0x0011 },
	{ CCI_REG16(0x602a), 0x09a2 },
	{ CCI_REG16(0x6f12), 0x00f8 },
	{ CCI_REG16(0x6f12), 0x007f },
	{ CCI_REG16(0x6f12), 0x00ff },
	{ CCI_REG16(0x6f12), 0x0084 },
	{ CCI_REG16(0x602a), 0x09b0 },
	{ CCI_REG16(0x6f12), 0x0011 },
	{ CCI_REG16(0x6f12), 0x0013 },
	{ CCI_REG16(0x6f12), 0xd0d0 },
	{ CCI_REG16(0x6f12), 0x0011 },
	{ CCI_REG16(0x6f12), 0x0013 },
	{ CCI_REG16(0x6f12), 0xd8d0 },
	{ CCI_REG16(0x602a), 0x09da },
	{ CCI_REG16(0x6f12), 0x0004 },
	{ CCI_REG16(0x6f12), 0x000d },
	{ CCI_REG16(0x602a), 0x09e0 },
	{ CCI_REG16(0x6f12), 0x0004 },
	{ CCI_REG16(0x6f12), 0x000d },
	{ CCI_REG16(0x602a), 0x09e6 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x6f12), 0x0101 },
	{ CCI_REG16(0x6f12), 0xd004 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x6f12), 0x0101 },
	{ CCI_REG16(0x6f12), 0xd804 },
	{ CCI_REG16(0x602a), 0x0af4 },
	{ CCI_REG16(0x6f12), 0x0004 },
	{ CCI_REG16(0x602a), 0x4b2e },
	{ CCI_REG16(0x6f12), 0x00cc },
	{ CCI_REG16(0x602a), 0x4b60 },
	{ CCI_REG16(0x6f12), 0x0133 },
	{ CCI_REG16(0x602a), 0x4b92 },
	{ CCI_REG16(0x6f12), 0x00cc },
	{ CCI_REG16(0x602a), 0x4b56 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x602a), 0x4b88 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x602a), 0x4b4c },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x602a), 0x4b7e },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x602a), 0x4b42 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x602a), 0x4b74 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x602a), 0x0c32 },
	{ CCI_REG16(0x6f12), 0x000a },
	{ CCI_REG16(0x602a), 0x11e2 },
	{ CCI_REG16(0x6f12), 0x0258 },
	{ CCI_REG16(0x602a), 0x128a },
	{ CCI_REG16(0x6f12), 0x01b5 },
	{ CCI_REG16(0x602a), 0x1292 },
	{ CCI_REG16(0x6f12), 0x01bf },
	{ CCI_REG16(0x602a), 0x129a },
	{ CCI_REG16(0x6f12), 0x01c9 },
	{ CCI_REG16(0x602a), 0x12a2 },
	{ CCI_REG16(0x6f12), 0x01d3 },
	{ CCI_REG16(0x602a), 0x12aa },
	{ CCI_REG16(0x6f12), 0x01dd },
	{ CCI_REG16(0x602a), 0x12b2 },
	{ CCI_REG16(0x6f12), 0x01e7 },
	{ CCI_REG16(0x602a), 0x12ba },
	{ CCI_REG16(0x6f12), 0x01f1 },
	{ CCI_REG16(0x602a), 0x12c2 },
	{ CCI_REG16(0x6f12), 0x01fb },
	{ CCI_REG16(0x602a), 0x12ca },
	{ CCI_REG16(0x6f12), 0x0205 },
	{ CCI_REG16(0x602a), 0x12d2 },
	{ CCI_REG16(0x6f12), 0x020f },
	{ CCI_REG16(0x602a), 0x12da },
	{ CCI_REG16(0x6f12), 0x0219 },
	{ CCI_REG16(0x602a), 0x12e2 },
	{ CCI_REG16(0x6f12), 0x0223 },
	{ CCI_REG16(0x602a), 0x12ea },
	{ CCI_REG16(0x6f12), 0x022d },
	{ CCI_REG16(0x602a), 0x12f2 },
	{ CCI_REG16(0x6f12), 0x0237 },
	{ CCI_REG16(0x602a), 0x12fa },
	{ CCI_REG16(0x6f12), 0x0241 },
	{ CCI_REG16(0x602a), 0x1302 },
	{ CCI_REG16(0x6f12), 0x024b },
	{ CCI_REG16(0x602a), 0x130a },
	{ CCI_REG16(0x6f12), 0x0255 },
	{ CCI_REG16(0x602a), 0x1312 },
	{ CCI_REG16(0x6f12), 0x025f },
	{ CCI_REG16(0x602a), 0x131a },
	{ CCI_REG16(0x6f12), 0x0269 },
	{ CCI_REG16(0x602a), 0x1322 },
	{ CCI_REG16(0x6f12), 0x0273 },
	{ CCI_REG16(0x602a), 0x132a },
	{ CCI_REG16(0x6f12), 0x027d },
	{ CCI_REG16(0x602a), 0x1332 },
	{ CCI_REG16(0x6f12), 0x0287 },
	{ CCI_REG16(0x602a), 0x133a },
	{ CCI_REG16(0x6f12), 0x0291 },
	{ CCI_REG16(0x602a), 0x1342 },
	{ CCI_REG16(0x6f12), 0x029b },
	{ CCI_REG16(0x602a), 0x134a },
	{ CCI_REG16(0x6f12), 0x01b0 },
	{ CCI_REG16(0x602a), 0x1352 },
	{ CCI_REG16(0x6f12), 0x01c4 },
	{ CCI_REG16(0x602a), 0x135a },
	{ CCI_REG16(0x6f12), 0x01d8 },
	{ CCI_REG16(0x602a), 0x1362 },
	{ CCI_REG16(0x6f12), 0x01ec },
	{ CCI_REG16(0x602a), 0x136a },
	{ CCI_REG16(0x6f12), 0x0200 },
	{ CCI_REG16(0x602a), 0x1372 },
	{ CCI_REG16(0x6f12), 0x0214 },
	{ CCI_REG16(0x602a), 0x137a },
	{ CCI_REG16(0x6f12), 0x0228 },
	{ CCI_REG16(0x602a), 0x1382 },
	{ CCI_REG16(0x6f12), 0x023c },
	{ CCI_REG16(0x602a), 0x138a },
	{ CCI_REG16(0x6f12), 0x0250 },
	{ CCI_REG16(0x602a), 0x1392 },
	{ CCI_REG16(0x6f12), 0x0264 },
	{ CCI_REG16(0x602a), 0x139a },
	{ CCI_REG16(0x6f12), 0x0278 },
	{ CCI_REG16(0x602a), 0x13a2 },
	{ CCI_REG16(0x6f12), 0x028c },
	{ CCI_REG16(0x602a), 0x13aa },
	{ CCI_REG16(0x6f12), 0x02a0 },
	{ CCI_REG16(0x602a), 0x357c },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x602a), 0x4040 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x602a), 0x4b04 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG8(0x0101), 0x00 },
};

static const struct cci_reg_sequence s5k2l7_mode_4032x3024_30fps_regs[] = {
	{ CCI_REG16(0x6028), 0x4000 },
	{ CCI_REG16(0x6214), 0x7970 },
	{ CCI_REG16(0x6218), 0x7150 },
	{ CCI_REG16(0x0344), 0x0000 },
	{ CCI_REG16(0x0346), 0x0000 },
	{ CCI_REG16(0x0348), 0x1fbf },
	{ CCI_REG16(0x034a), 0x0bdf },
	{ CCI_REG16(0x034c), 0x0fc0 },
	{ CCI_REG16(0x034e), 0x0bd0 },
	{ CCI_REG16(0x0408), 0x0010 },
	{ CCI_REG16(0x040a), 0x0008 },
	{ CCI_REG16(0x0900), 0x0011 },
	{ CCI_REG16(0x0380), 0x0001 },
	{ CCI_REG16(0x0382), 0x0001 },
	{ CCI_REG16(0x0384), 0x0001 },
	{ CCI_REG16(0x0386), 0x0001 },
	{ CCI_REG16(0x0400), 0x0000 },
	{ CCI_REG16(0x0404), 0x0010 },
	{ CCI_REG16(0x3060), 0x0000 },
	{ CCI_REG16(0x0114), 0x0300 },
	{ CCI_REG16(0x0110), 0x1002 },
	{ CCI_REG16(0x0136), 0x1800 },
	{ CCI_REG16(0x0304), 0x0006 },
	{ CCI_REG16(0x0306), 0x01e0 },
	{ CCI_REG16(0x0302), 0x0001 },
	{ CCI_REG16(0x0300), 0x0004 },
	{ CCI_REG16(0x030c), 0x0001 },
	{ CCI_REG16(0x030e), 0x0004 },
	{ CCI_REG16(0x0310), 0x00de },
	{ CCI_REG16(0x0312), 0x0000 },
	{ CCI_REG16(0x030a), 0x0001 },
	{ CCI_REG16(0x0308), 0x0008 },
	{ CCI_REG16(0x0342), 0x27b0 },
	{ CCI_REG16(0x0340), 0x0c54 },
	{ CCI_REG16(0x021e), 0x0000 },
	{ CCI_REG16(0x3098), 0x0300 },
	{ CCI_REG16(0x309a), 0x0102 },
	{ CCI_REG16(0x30bc), 0x0131 },
	{ CCI_REG16(0x30a6), 0x0010 },
	{ CCI_REG16(0x30a8), 0x0002 },
	{ CCI_REG16(0x30aa), 0x0fc0 },
	{ CCI_REG16(0x30ac), 0x02f4 },
	{ CCI_REG16(0x30a0), 0x0000 },
	{ CCI_REG16(0x30a4), 0x0000 },
	{ CCI_REG16(0xf41e), 0x2180 },
	{ CCI_REG16(0x6a0c), 0xffff },
	{ CCI_REG16(0x6028), 0x2000 },
	{ CCI_REG16(0x602a), 0x1638 },
	{ CCI_REG16(0x6f12), 0x0408 },
	{ CCI_REG16(0x602a), 0x1630 },
	{ CCI_REG16(0x6f12), 0x0408 },
	{ CCI_REG16(0x602a), 0x160e },
	{ CCI_REG16(0x6f12), 0x0001 },
	{ CCI_REG16(0x602a), 0x16ce },
	{ CCI_REG16(0x6f12), 0x06c0 },
	{ CCI_REG16(0x6f12), 0x0101 },
	{ CCI_REG16(0x602a), 0x0bd8 },
	{ CCI_REG16(0x6f12), 0x06e0 },
	{ CCI_REG16(0x602a), 0x0af8 },
	{ CCI_REG16(0x6f12), 0x0004 },
	{ CCI_REG16(0x602a), 0x27b8 },
	{ CCI_REG16(0x6f12), 0x0100 },
	{ CCI_REG16(0x602a), 0x2aa8 },
	{ CCI_REG16(0x6f12), 0x0001 },
	{ CCI_REG16(0x602a), 0x09ac },
	{ CCI_REG16(0x6f12), 0x1e7f },
	{ CCI_REG16(0x602a), 0x09aa },
	{ CCI_REG16(0x6f12), 0x1e7f },
	{ CCI_REG16(0x602a), 0x0b02 },
	{ CCI_REG16(0x6f12), 0x0100 },
	{ CCI_REG16(0x602a), 0x1698 },
	{ CCI_REG16(0x6f12), 0x00a2 },
	{ CCI_REG16(0x602a), 0x16c6 },
	{ CCI_REG16(0x6f12), 0x122f },
	{ CCI_REG16(0x6f12), 0x4328 },
	{ CCI_REG16(0x602a), 0x1604 },
	{ CCI_REG16(0x6f12), 0x0004 },
	{ CCI_REG16(0x602a), 0x14ca },
	{ CCI_REG16(0x6f12), 0x0096 },
	{ CCI_REG16(0x602a), 0x0daa },
	{ CCI_REG16(0x6f12), 0x028a },
	{ CCI_REG16(0x602a), 0x0c12 },
	{ CCI_REG16(0x6f12), 0x0019 },
	{ CCI_REG16(0x602a), 0x0d6a },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x602a), 0x0d8a },
	{ CCI_REG16(0x6f12), 0x0007 },
	{ CCI_REG16(0x602a), 0x0d7a },
	{ CCI_REG16(0x6f12), 0x028a },
	{ CCI_REG16(0x602a), 0x0c22 },
	{ CCI_REG16(0x6f12), 0x028a },
	{ CCI_REG16(0x602a), 0x0b16 },
	{ CCI_REG16(0x6f12), 0x0200 },
	{ CCI_REG16(0x602a), 0x15ec },
	{ CCI_REG16(0x6f12), 0x0001 },
	{ CCI_REG16(0x602a), 0x0aec },
	{ CCI_REG16(0x6f12), 0x0207 },
	{ CCI_REG16(0x602a), 0x0c20 },
	{ CCI_REG16(0x6f12), 0x0361 },
	{ CCI_REG16(0x602a), 0x0d78 },
	{ CCI_REG16(0x6f12), 0x0361 },
	{ CCI_REG16(0x602a), 0x0d98 },
	{ CCI_REG16(0x6f12), 0x0361 },
	{ CCI_REG16(0x602a), 0x0da8 },
	{ CCI_REG16(0x6f12), 0x0361 },
	{ CCI_REG16(0x602a), 0x0bb0 },
	{ CCI_REG16(0x6f12), 0x0800 },
	{ CCI_REG16(0x602a), 0x0ae4 },
	{ CCI_REG16(0x6f12), 0x0fe0 },
	{ CCI_REG16(0x602a), 0x29e6 },
	{ CCI_REG16(0x6f12), 0x0fe0 },
	{ CCI_REG16(0x602a), 0x29f0 },
	{ CCI_REG16(0x6f12), 0x0fe0 },
	{ CCI_REG16(0x602a), 0x2966 },
	{ CCI_REG16(0x6f12), 0x0fe0 },
	{ CCI_REG16(0x602a), 0x29a6 },
	{ CCI_REG16(0x6f12), 0x0fe0 },
	{ CCI_REG16(0x602a), 0x2970 },
	{ CCI_REG16(0x6f12), 0x0fe0 },
	{ CCI_REG16(0x602a), 0x29b0 },
	{ CCI_REG16(0x6f12), 0x0fe0 },
	{ CCI_REG16(0x602a), 0x0ae6 },
	{ CCI_REG16(0x6f12), 0x0be0 },
	{ CCI_REG16(0x602a), 0x29e8 },
	{ CCI_REG16(0x6f12), 0x0be0 },
	{ CCI_REG16(0x602a), 0x29f2 },
	{ CCI_REG16(0x6f12), 0x0be0 },
	{ CCI_REG16(0x602a), 0x2968 },
	{ CCI_REG16(0x6f12), 0x0be0 },
	{ CCI_REG16(0x602a), 0x29a8 },
	{ CCI_REG16(0x6f12), 0x0be0 },
	{ CCI_REG16(0x602a), 0x2972 },
	{ CCI_REG16(0x6f12), 0x0be0 },
	{ CCI_REG16(0x602a), 0x29b2 },
	{ CCI_REG16(0x6f12), 0x0be0 },
	{ CCI_REG16(0x602a), 0x0b62 },
	{ CCI_REG16(0x6f12), 0x0142 },
	{ CCI_REG16(0x602a), 0x5160 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x602a), 0x09f2 },
	{ CCI_REG16(0x6f12), 0x0180 },
	{ CCI_REG16(0x6f12), 0x2180 },
	{ CCI_REG16(0x602a), 0x56e6 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x602a), 0x56e4 },
	{ CCI_REG16(0x6f12), 0x0240 },
	{ CCI_REG16(0x602a), 0x56e2 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x602a), 0x56e0 },
	{ CCI_REG16(0x6f12), 0x010a },
	{ CCI_REG16(0x602a), 0x56d8 },
	{ CCI_REG16(0x6f12), 0xffc0 },
	{ CCI_REG16(0x602a), 0x56a2 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x602a), 0x56a0 },
	{ CCI_REG16(0x6f12), 0x0240 },
	{ CCI_REG16(0x602a), 0x569e },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x602a), 0x569c },
	{ CCI_REG16(0x6f12), 0x010a },
	{ CCI_REG16(0x602a), 0x5694 },
	{ CCI_REG16(0x6f12), 0xffc0 },
	{ CCI_REG16(0x6028), 0x4000 },
	{ CCI_REG16(0x6214), 0x79f0 },
	{ CCI_REG16(0x6218), 0x79f0 },
};

static const struct cci_reg_sequence s5k2l7_mode_2016x1136_60fps_regs[] = {
	{ CCI_REG16(0x6028), 0x4000 },
	{ CCI_REG16(0x6214), 0x7970 },
	{ CCI_REG16(0x6218), 0x7150 },
	{ CCI_REG16(0x0344), 0x0000 },
	{ CCI_REG16(0x0346), 0x0170 },
	{ CCI_REG16(0x0348), 0x1fbf },
	{ CCI_REG16(0x034a), 0x0a5f },
	{ CCI_REG16(0x034c), 0x07e0 },
	{ CCI_REG16(0x034e), 0x0470 },
	{ CCI_REG16(0x0408), 0x0008 },
	{ CCI_REG16(0x040a), 0x0004 },
	{ CCI_REG16(0x0900), 0x0122 },
	{ CCI_REG16(0x0380), 0x0001 },
	{ CCI_REG16(0x0382), 0x0003 },
	{ CCI_REG16(0x0384), 0x0001 },
	{ CCI_REG16(0x0386), 0x0003 },
	{ CCI_REG16(0x0400), 0x0000 },
	{ CCI_REG16(0x0404), 0x0010 },
	{ CCI_REG16(0x3060), 0x0000 },
	{ CCI_REG16(0x0114), 0x0300 },
	{ CCI_REG16(0x0110), 0x1002 },
	{ CCI_REG16(0x0136), 0x1800 },
	{ CCI_REG16(0x0304), 0x0006 },
	{ CCI_REG16(0x0306), 0x01e0 },
	{ CCI_REG16(0x0302), 0x0001 },
	{ CCI_REG16(0x0300), 0x0004 },
	{ CCI_REG16(0x030c), 0x0001 },
	{ CCI_REG16(0x030e), 0x0004 },
	{ CCI_REG16(0x0310), 0x00ea },
	{ CCI_REG16(0x0312), 0x0001 },
	{ CCI_REG16(0x030a), 0x0001 },
	{ CCI_REG16(0x0308), 0x0008 },
	{ CCI_REG16(0x0342), 0x27b0 },
	{ CCI_REG16(0x0340), 0x0626 },
	{ CCI_REG16(0x021e), 0x0000 },
	{ CCI_REG16(0x3098), 0x0300 },
	{ CCI_REG16(0x309a), 0x0102 },
	{ CCI_REG16(0x30bc), 0x0131 },
	{ CCI_REG16(0x30a6), 0x0008 },
	{ CCI_REG16(0x30a8), 0x0000 },
	{ CCI_REG16(0x30aa), 0x07e0 },
	{ CCI_REG16(0x30ac), 0x0000 },
	{ CCI_REG16(0x30a0), 0x0001 },
	{ CCI_REG16(0x30a4), 0x011c },
	{ CCI_REG16(0xf41e), 0x2180 },
	{ CCI_REG16(0x6a0c), 0xffff },
	{ CCI_REG16(0x6028), 0x2000 },
	{ CCI_REG16(0x602a), 0x1638 },
	{ CCI_REG16(0x6f12), 0x0408 },
	{ CCI_REG16(0x602a), 0x1630 },
	{ CCI_REG16(0x6f12), 0x0408 },
	{ CCI_REG16(0x602a), 0x160e },
	{ CCI_REG16(0x6f12), 0x0001 },
	{ CCI_REG16(0x602a), 0x16ce },
	{ CCI_REG16(0x6f12), 0x06c0 },
	{ CCI_REG16(0x6f12), 0x0101 },
	{ CCI_REG16(0x602a), 0x0bd8 },
	{ CCI_REG16(0x6f12), 0x06e0 },
	{ CCI_REG16(0x602a), 0x0af8 },
	{ CCI_REG16(0x6f12), 0x0008 },
	{ CCI_REG16(0x602a), 0x27b8 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x602a), 0x2aa8 },
	{ CCI_REG16(0x6f12), 0x0001 },
	{ CCI_REG16(0x602a), 0x09ac },
	{ CCI_REG16(0x6f12), 0x1e7f },
	{ CCI_REG16(0x602a), 0x09aa },
	{ CCI_REG16(0x6f12), 0x1e7f },
	{ CCI_REG16(0x602a), 0x0b02 },
	{ CCI_REG16(0x6f12), 0x0100 },
	{ CCI_REG16(0x602a), 0x1698 },
	{ CCI_REG16(0x6f12), 0x00a0 },
	{ CCI_REG16(0x602a), 0x16c6 },
	{ CCI_REG16(0x6f12), 0x12af },
	{ CCI_REG16(0x6f12), 0x0328 },
	{ CCI_REG16(0x602a), 0x1604 },
	{ CCI_REG16(0x6f12), 0x0004 },
	{ CCI_REG16(0x602a), 0x14ca },
	{ CCI_REG16(0x6f12), 0x0096 },
	{ CCI_REG16(0x602a), 0x0daa },
	{ CCI_REG16(0x6f12), 0x028a },
	{ CCI_REG16(0x602a), 0x0c12 },
	{ CCI_REG16(0x6f12), 0x0019 },
	{ CCI_REG16(0x602a), 0x0d6a },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x602a), 0x0d8a },
	{ CCI_REG16(0x6f12), 0x0007 },
	{ CCI_REG16(0x602a), 0x0d7a },
	{ CCI_REG16(0x6f12), 0x028a },
	{ CCI_REG16(0x602a), 0x0c22 },
	{ CCI_REG16(0x6f12), 0x028a },
	{ CCI_REG16(0x602a), 0x0b16 },
	{ CCI_REG16(0x6f12), 0x0100 },
	{ CCI_REG16(0x602a), 0x15ec },
	{ CCI_REG16(0x6f12), 0x0001 },
	{ CCI_REG16(0x602a), 0x0aec },
	{ CCI_REG16(0x6f12), 0x0207 },
	{ CCI_REG16(0x602a), 0x0c20 },
	{ CCI_REG16(0x6f12), 0x0361 },
	{ CCI_REG16(0x602a), 0x0d78 },
	{ CCI_REG16(0x6f12), 0x0361 },
	{ CCI_REG16(0x602a), 0x0d98 },
	{ CCI_REG16(0x6f12), 0x0361 },
	{ CCI_REG16(0x602a), 0x0da8 },
	{ CCI_REG16(0x6f12), 0x0361 },
	{ CCI_REG16(0x602a), 0x0bb0 },
	{ CCI_REG16(0x6f12), 0x0800 },
	{ CCI_REG16(0x602a), 0x0ae4 },
	{ CCI_REG16(0x6f12), 0x0fe0 },
	{ CCI_REG16(0x602a), 0x29e6 },
	{ CCI_REG16(0x6f12), 0x0fe0 },
	{ CCI_REG16(0x602a), 0x29f0 },
	{ CCI_REG16(0x6f12), 0x0fe0 },
	{ CCI_REG16(0x602a), 0x2966 },
	{ CCI_REG16(0x6f12), 0x0fe0 },
	{ CCI_REG16(0x602a), 0x29a6 },
	{ CCI_REG16(0x6f12), 0x0fe0 },
	{ CCI_REG16(0x602a), 0x2970 },
	{ CCI_REG16(0x6f12), 0x0fe0 },
	{ CCI_REG16(0x602a), 0x29b0 },
	{ CCI_REG16(0x6f12), 0x0fe0 },
	{ CCI_REG16(0x602a), 0x0ae6 },
	{ CCI_REG16(0x6f12), 0x0bd0 },
	{ CCI_REG16(0x602a), 0x29e8 },
	{ CCI_REG16(0x6f12), 0x0bd0 },
	{ CCI_REG16(0x602a), 0x29f2 },
	{ CCI_REG16(0x6f12), 0x0bd0 },
	{ CCI_REG16(0x602a), 0x2968 },
	{ CCI_REG16(0x6f12), 0x0bd0 },
	{ CCI_REG16(0x602a), 0x29a8 },
	{ CCI_REG16(0x6f12), 0x0bd0 },
	{ CCI_REG16(0x602a), 0x2972 },
	{ CCI_REG16(0x6f12), 0x0bd0 },
	{ CCI_REG16(0x602a), 0x29b2 },
	{ CCI_REG16(0x6f12), 0x0bd0 },
	{ CCI_REG16(0x602a), 0x0b62 },
	{ CCI_REG16(0x6f12), 0x0166 },
	{ CCI_REG16(0x602a), 0x5160 },
	{ CCI_REG16(0x6f12), 0x0100 },
	{ CCI_REG16(0x602a), 0x09f2 },
	{ CCI_REG16(0x6f12), 0x0180 },
	{ CCI_REG16(0x6f12), 0x2180 },
	{ CCI_REG16(0x602a), 0x56e6 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x602a), 0x56e4 },
	{ CCI_REG16(0x6f12), 0x0240 },
	{ CCI_REG16(0x602a), 0x56e2 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x602a), 0x56e0 },
	{ CCI_REG16(0x6f12), 0x010a },
	{ CCI_REG16(0x602a), 0x56d8 },
	{ CCI_REG16(0x6f12), 0xffc0 },
	{ CCI_REG16(0x602a), 0x56a2 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x602a), 0x56a0 },
	{ CCI_REG16(0x6f12), 0x0240 },
	{ CCI_REG16(0x602a), 0x569e },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x602a), 0x569c },
	{ CCI_REG16(0x6f12), 0x010a },
	{ CCI_REG16(0x602a), 0x5694 },
	{ CCI_REG16(0x6f12), 0xffc0 },
	{ CCI_REG16(0x6028), 0x4000 },
	{ CCI_REG16(0x6214), 0x79f0 },
	{ CCI_REG16(0x6218), 0x79f0 },
};

static const struct s5k2l7_mode s5k2l7_supported_modes[] = {
	{
		.width = 4032,
		.height = 3024,
		.hts = 10160,
		.vts = 3156,
		.link_freq_idx = 0,
		.pixel_rate = 961948800ULL,
		.regs = s5k2l7_mode_4032x3024_30fps_regs,
		.num_regs = ARRAY_SIZE(s5k2l7_mode_4032x3024_30fps_regs),
	},
	{
		.width = 2016,
		.height = 1136,
		.hts = 10160,
		.vts = 1574,
		.link_freq_idx = 1,
		.pixel_rate = 959510400ULL,
		.regs = s5k2l7_mode_2016x1136_60fps_regs,
		.num_regs = ARRAY_SIZE(s5k2l7_mode_2016x1136_60fps_regs),
	},
};

static int s5k2l7_vcm_write(struct s5k2l7 *sensor, u8 addr, u16 data, u8 size)
{
	u8 buf[3];
	int ret;

	if (!sensor->vcm_client)
		return 0;
	buf[0] = addr;
	if (size == 1) {
		buf[1] = data & 0xff;
	} else {
		buf[1] = (data >> 8) & 0xff;
		buf[2] = data & 0xff;
	}
	ret = i2c_master_send(sensor->vcm_client, (const char *)buf, size + 1);
	return (ret == size + 1) ? 0 : (ret < 0 ? ret : -EIO);
}

static int s5k2l7_vcm_set_pos(struct s5k2l7 *sensor, u16 target)
{
	int cur = sensor->vcm_pos;
	int tgt = min_t(int, target, 1023);
	int ret = 0;

	if (!sensor->vcm_client || !sensor->vcm_active)
		return 0;

	while (cur != tgt) {
		if (abs(tgt - cur) > 32)
			cur += (tgt > cur) ? 32 : -32;
		else
			cur = tgt;
		ret = s5k2l7_vcm_write(sensor, 0x00, (u16)(cur << 6), 2);
		if (ret)
			return ret;
		if (cur != tgt)
			usleep_range(1000, 1500);
	}
	sensor->vcm_pos = (u16)tgt;
	return 0;
}

static int s5k2l7_set_ctrl(struct v4l2_ctrl *ctrl)
{
	struct s5k2l7 *sensor = container_of(ctrl->handler, struct s5k2l7, ctrl_handler);
	const struct s5k2l7_mode *mode = sensor->mode;
	s64 exposure_max;
	int ret = 0;

	if (ctrl->id == V4L2_CID_VBLANK) {
		exposure_max = mode->height + ctrl->val - S5K2L7_EXPOSURE_MARGIN;
		__v4l2_ctrl_modify_range(sensor->exposure, S5K2L7_EXPOSURE_MIN,
					 exposure_max, 1,
					 min_t(s64, sensor->exposure->val, exposure_max));
	}

	if (ctrl->id == V4L2_CID_LINK_FREQ ||
	    ctrl->id == V4L2_CID_PIXEL_RATE ||
	    ctrl->id == V4L2_CID_HBLANK)
		return 0;

	if (pm_runtime_get_if_active(sensor->dev) <= 0)
		return 0;

	switch (ctrl->id) {
	case V4L2_CID_ANALOGUE_GAIN:
		ret = cci_write(sensor->regmap, S5K2L7_REG_AGAIN, ctrl->val, NULL);
		break;
	case V4L2_CID_EXPOSURE:
		ret = cci_write(sensor->regmap, S5K2L7_REG_EXPOSURE, ctrl->val, NULL);
		break;
	case V4L2_CID_VBLANK:
		ret = cci_write(sensor->regmap, S5K2L7_REG_VTS, ctrl->val + mode->height, NULL);
		break;
	case V4L2_CID_TEST_PATTERN:
		ret = cci_write(sensor->regmap, S5K2L7_REG_TEST_PATTERN, ctrl->val, NULL);
		break;
	case V4L2_CID_FOCUS_ABSOLUTE:
		ret = s5k2l7_vcm_set_pos(sensor, (u16)ctrl->val);
		break;
	default:
		ret = -EINVAL;
		break;
	}

	pm_runtime_put_autosuspend(sensor->dev);
	return ret;
}

static const struct v4l2_ctrl_ops s5k2l7_ctrl_ops = {
	.s_ctrl = s5k2l7_set_ctrl,
};

static int s5k2l7_init_controls(struct s5k2l7 *sensor)
{
	struct v4l2_ctrl_handler *hdlr = &sensor->ctrl_handler;
	const struct s5k2l7_mode *mode = sensor->mode;
	struct v4l2_fwnode_device_properties props;
	s64 hblank, vblank, exp_max, exp_def;
	int ret;

	v4l2_ctrl_handler_init(hdlr, 10);

	sensor->link_freq = v4l2_ctrl_new_int_menu(hdlr, &s5k2l7_ctrl_ops,
						   V4L2_CID_LINK_FREQ,
						   ARRAY_SIZE(s5k2l7_link_freq_menu) - 1,
						   mode->link_freq_idx,
						   s5k2l7_link_freq_menu);
	if (sensor->link_freq)
		sensor->link_freq->flags |= V4L2_CTRL_FLAG_READ_ONLY;

	sensor->pixel_rate = v4l2_ctrl_new_std(hdlr, &s5k2l7_ctrl_ops,
					       V4L2_CID_PIXEL_RATE,
					       mode->pixel_rate, mode->pixel_rate,
					       1, mode->pixel_rate);
	if (sensor->pixel_rate)
		sensor->pixel_rate->flags |= V4L2_CTRL_FLAG_READ_ONLY;

	hblank = mode->hts - mode->width;
	sensor->hblank = v4l2_ctrl_new_std(hdlr, &s5k2l7_ctrl_ops, V4L2_CID_HBLANK,
					   hblank, hblank, 1, hblank);
	if (sensor->hblank)
		sensor->hblank->flags |= V4L2_CTRL_FLAG_READ_ONLY;

	vblank = mode->vts - mode->height;
	sensor->vblank = v4l2_ctrl_new_std(hdlr, &s5k2l7_ctrl_ops, V4L2_CID_VBLANK,
					   vblank, S5K2L7_VTS_MAX - mode->height, 1, vblank);

	v4l2_ctrl_new_std(hdlr, &s5k2l7_ctrl_ops, V4L2_CID_ANALOGUE_GAIN,
			  S5K2L7_AGAIN_MIN, S5K2L7_AGAIN_MAX, 1, S5K2L7_AGAIN_DEFAULT);

	exp_max = mode->vts - S5K2L7_EXPOSURE_MARGIN;
	exp_def = min_t(s64, exp_max, max_t(s64, 512, mode->vts / 2));
	sensor->exposure = v4l2_ctrl_new_std(hdlr, &s5k2l7_ctrl_ops, V4L2_CID_EXPOSURE,
					     S5K2L7_EXPOSURE_MIN, exp_max, 1, exp_def);

	v4l2_ctrl_new_std_menu_items(hdlr, &s5k2l7_ctrl_ops, V4L2_CID_TEST_PATTERN,
				     ARRAY_SIZE(s5k2l7_test_pattern_menu) - 1, 0, 0,
				     s5k2l7_test_pattern_menu);

	if (sensor->vcm_client)
		sensor->focus = v4l2_ctrl_new_std(hdlr, &s5k2l7_ctrl_ops,
						  V4L2_CID_FOCUS_ABSOLUTE,
						  0, 1023, 1, 280);
	ret = v4l2_fwnode_device_parse(sensor->dev, &props);
	if (!ret)
		v4l2_ctrl_new_fwnode_properties(hdlr, &s5k2l7_ctrl_ops, &props);

	if (hdlr->error) {
		ret = hdlr->error;
		goto err_free;
	}

	sensor->sd.ctrl_handler = hdlr;
	return 0;

err_free:
	v4l2_ctrl_handler_free(hdlr);
	return ret;
}

static int s5k2l7_power_on(struct device *dev)
{
	struct v4l2_subdev *sd = dev_get_drvdata(dev);
	struct s5k2l7 *sensor = to_s5k2l7(sd);
	int ret;

	if (sensor->vcm_client)
		regulator_set_load(sensor->supplies[0].consumer, 100000);
	gpiod_set_value_cansleep(sensor->reset_gpio, 1);
	usleep_range(1000, 2000);

	ret = regulator_bulk_enable(S5K2L7_NUM_SUPPLIES, sensor->supplies);
	if (ret)
		return ret;
	usleep_range(2000, 3000);

	gpiod_set_value_cansleep(sensor->reset_gpio, 0);
	usleep_range(1000, 2000);

	ret = clk_set_rate(sensor->mclk, S5K2L7_MCLK_FREQ_24MHZ);
	if (ret)
		goto disable_regulators;

	ret = clk_prepare_enable(sensor->mclk);
	if (ret)
		goto disable_regulators;

	usleep_range(5000, 7000);
	if (sensor->vcm_client)
		regulator_set_load(sensor->supplies[0].consumer, 100000);
	return 0;

disable_regulators:
	gpiod_set_value_cansleep(sensor->reset_gpio, 1);
	regulator_bulk_disable(S5K2L7_NUM_SUPPLIES, sensor->supplies);
	return ret;
}

static int s5k2l7_power_off(struct device *dev)
{
	struct v4l2_subdev *sd = dev_get_drvdata(dev);
	struct s5k2l7 *sensor = to_s5k2l7(sd);

	if (sensor->vcm_client && sensor->vcm_active) {
		s5k2l7_vcm_set_pos(sensor, 0);
		s5k2l7_vcm_write(sensor, 0x02, 0x40, 1);
		sensor->vcm_active = false;
	}
	gpiod_set_value_cansleep(sensor->reset_gpio, 1);
	clk_disable_unprepare(sensor->mclk);
	regulator_bulk_disable(S5K2L7_NUM_SUPPLIES, sensor->supplies);
	if (sensor->vcm_client)
		regulator_set_load(sensor->supplies[0].consumer, 0);
	return 0;
}

static int s5k2l7_enable_streams(struct v4l2_subdev *sd,
				struct v4l2_subdev_state *state, u32 pad,
				u64 streams_mask)
{
	struct s5k2l7 *sensor = to_s5k2l7(sd);
	const struct s5k2l7_mode *mode = sensor->mode;
	int ret = 0;

	ret = pm_runtime_resume_and_get(sensor->dev);
	if (ret)
		return ret;

	cci_multi_reg_write(sensor->regmap, s5k2l7_init_seg0, ARRAY_SIZE(s5k2l7_init_seg0), &ret);
	if (ret)
		goto err_put;
	usleep_range(5000, 7000);
	cci_multi_reg_write(sensor->regmap, s5k2l7_init_seg1, ARRAY_SIZE(s5k2l7_init_seg1), &ret);
	cci_multi_reg_write(sensor->regmap, mode->regs, mode->num_regs, &ret);
	if (ret)
		goto err_put;

	/* Program VTS before ctrl_handler_setup so long EXPOSURE > default VTS isn't clamped */
	ret = cci_write(sensor->regmap, S5K2L7_REG_VTS,
			sensor->vblank->val + mode->height, NULL);
	if (ret)
		goto err_put;

	if (sensor->vcm_client && !sensor->vcm_active) {
		s5k2l7_vcm_write(sensor, 0x02, 0x00, 1);
		usleep_range(1000, 1500);
		sensor->vcm_pos = 0;
		sensor->vcm_active = true;
	}
	ret = __v4l2_ctrl_handler_setup(sensor->sd.ctrl_handler);
	if (ret)
		goto err_put;


	cci_write(sensor->regmap, CCI_REG8(0x0100), 0x01, &ret);
	if (ret)
		goto err_put;

	return 0;

err_put:
	dev_err(sensor->dev, "failed to start streaming: %d\n", ret);
	pm_runtime_put_autosuspend(sensor->dev);
	return ret;
}

static int s5k2l7_disable_streams(struct v4l2_subdev *sd,
				 struct v4l2_subdev_state *state, u32 pad,
				 u64 streams_mask)
{
	struct s5k2l7 *sensor = to_s5k2l7(sd);
	int ret = 0;


	cci_write(sensor->regmap, CCI_REG8(0x0100), 0, &ret);
	if (ret) {
		dev_err(sensor->dev, "failed to stop streaming: %d\n", ret);
	} else {
		/* Wait for Samsung ISOCELL FRM_CNT (0x0005) == 0xff (SW_STANDBY) */
		unsigned int tries;
		u64 frm_cnt = 0;

		for (tries = 0; tries < 60; ++tries) {
			if (cci_read(sensor->regmap, CCI_REG8(0x0005),
				     &frm_cnt, NULL) ||
			    (frm_cnt & 0xff) == 0xff)
				break;
			usleep_range(2000, 2500);
		}
		usleep_range(2000, 3000);
	}

	pm_runtime_put_autosuspend(sensor->dev);
	return ret;
}

static void s5k2l7_fill_fmt(const struct s5k2l7_mode *mode,
			   struct v4l2_mbus_framefmt *fmt)
{
	fmt->code = MEDIA_BUS_FMT_SGRBG10_1X10;
	fmt->width = mode->width;
	fmt->height = mode->height;
	fmt->field = V4L2_FIELD_NONE;
	fmt->colorspace = V4L2_COLORSPACE_RAW;
	fmt->ycbcr_enc = V4L2_YCBCR_ENC_DEFAULT;
	fmt->quantization = V4L2_QUANTIZATION_FULL_RANGE;
	fmt->xfer_func = V4L2_XFER_FUNC_NONE;
}

static int s5k2l7_set_pad_format(struct v4l2_subdev *sd,
				const struct v4l2_subdev_client_info *ci,
				struct v4l2_subdev_state *state,
				struct v4l2_subdev_format *fmt)
{
	struct s5k2l7 *sensor = to_s5k2l7(sd);
	const struct s5k2l7_mode *mode;
	s64 hblank, vblank, exp_max, exp_def;

	if (fmt->which == V4L2_SUBDEV_FORMAT_ACTIVE &&
	    v4l2_subdev_is_streaming(sd))
		return -EBUSY;

	mode = v4l2_find_nearest_size(s5k2l7_supported_modes,
				      ARRAY_SIZE(s5k2l7_supported_modes),
				      width, height,
				      fmt->format.width, fmt->format.height);

	s5k2l7_fill_fmt(mode, &fmt->format);

	if (fmt->which == V4L2_SUBDEV_FORMAT_ACTIVE && sensor->mode != mode) {
		sensor->mode = mode;
		__v4l2_ctrl_s_ctrl(sensor->link_freq, mode->link_freq_idx);
		__v4l2_ctrl_modify_range(sensor->pixel_rate, mode->pixel_rate,
					 mode->pixel_rate, 1, mode->pixel_rate);
		hblank = mode->hts - mode->width;
		__v4l2_ctrl_modify_range(sensor->hblank, hblank, hblank, 1, hblank);
		vblank = mode->vts - mode->height;
		__v4l2_ctrl_modify_range(sensor->vblank, vblank,
					 S5K2L7_VTS_MAX - mode->height, 1, vblank);
		__v4l2_ctrl_s_ctrl(sensor->vblank, vblank);
		exp_max = mode->vts - S5K2L7_EXPOSURE_MARGIN;
		exp_def = min_t(s64, exp_max, max_t(s64, 512, mode->vts / 2));
		__v4l2_ctrl_modify_range(sensor->exposure, S5K2L7_EXPOSURE_MIN,
					 exp_max, 1, exp_def);
		__v4l2_ctrl_s_ctrl(sensor->exposure, exp_def);
	}

	*v4l2_subdev_state_get_format(state, 0) = fmt->format;
	return 0;
}

static int s5k2l7_enum_mbus_code(struct v4l2_subdev *sd,
				struct v4l2_subdev_state *state,
				struct v4l2_subdev_mbus_code_enum *code)
{
	if (code->index > 0)
		return -EINVAL;
	code->code = MEDIA_BUS_FMT_SGRBG10_1X10;
	return 0;
}

static int s5k2l7_enum_frame_size(struct v4l2_subdev *sd,
				 struct v4l2_subdev_state *state,
				 struct v4l2_subdev_frame_size_enum *fse)
{
	if (fse->index >= ARRAY_SIZE(s5k2l7_supported_modes))
		return -EINVAL;
	if (fse->code != MEDIA_BUS_FMT_SGRBG10_1X10)
		return -EINVAL;

	fse->min_width = s5k2l7_supported_modes[fse->index].width;
	fse->max_width = fse->min_width;
	fse->min_height = s5k2l7_supported_modes[fse->index].height;
	fse->max_height = fse->min_height;
	return 0;
}

static int s5k2l7_init_state(struct v4l2_subdev *sd,
			    struct v4l2_subdev_state *state)
{
	struct v4l2_subdev_format fmt = {
		.which = V4L2_SUBDEV_FORMAT_TRY,
		.pad = 0,
		.format = {
			.width = s5k2l7_supported_modes[0].width,
			.height = s5k2l7_supported_modes[0].height,
		},
	};

	return s5k2l7_set_pad_format(sd, NULL, state, &fmt);
}

static const struct v4l2_subdev_video_ops s5k2l7_video_ops = {
	.s_stream = v4l2_subdev_s_stream_helper,
};

static const struct v4l2_subdev_pad_ops s5k2l7_pad_ops = {
	.set_fmt = s5k2l7_set_pad_format,
	.get_fmt = v4l2_subdev_get_fmt,
	.enum_mbus_code = s5k2l7_enum_mbus_code,
	.enum_frame_size = s5k2l7_enum_frame_size,
	.enable_streams = s5k2l7_enable_streams,
	.disable_streams = s5k2l7_disable_streams,
};

static const struct v4l2_subdev_ops s5k2l7_subdev_ops = {
	.video = &s5k2l7_video_ops,
	.pad = &s5k2l7_pad_ops,
};

static const struct v4l2_subdev_internal_ops s5k2l7_internal_ops = {
	.init_state = s5k2l7_init_state,
};

static const struct media_entity_operations s5k2l7_entity_ops = {
	.link_validate = v4l2_subdev_link_validate,
};

static int s5k2l7_identify_sensor(struct s5k2l7 *sensor)
{
	u64 val = 0;
	int ret;

	ret = cci_read(sensor->regmap, S5K2L7_REG_CHIP_ID, &val, NULL);
	if (ret)
		return dev_err_probe(sensor->dev, ret, "failed to read chip ID\n");

	if (val != S5K2L7_CHIP_ID) {
		dev_err(sensor->dev, "chip ID mismatch: expected 0x%04x, got 0x%04llx\n",
			S5K2L7_CHIP_ID, val);
		return -ENODEV;
	}

	dev_info(sensor->dev, "detected S5K2L7 camera sensor (chip ID 0x%04llx)\n", val);
	return 0;
}

static int s5k2l7_probe(struct i2c_client *client)
{
	struct s5k2l7 *sensor;
	unsigned int i;
	int ret;

	sensor = devm_kzalloc(&client->dev, sizeof(*sensor), GFP_KERNEL);
	if (!sensor)
		return -ENOMEM;

	sensor->dev = &client->dev;
	v4l2_i2c_subdev_init(&sensor->sd, client, &s5k2l7_subdev_ops);

	sensor->regmap = devm_cci_regmap_init_i2c(client, 16);
	if (IS_ERR(sensor->regmap))
		return dev_err_probe(sensor->dev, PTR_ERR(sensor->regmap),
				     "failed to init CCI regmap\n");

	sensor->mclk = devm_clk_get(sensor->dev, NULL);
	if (IS_ERR(sensor->mclk))
		return dev_err_probe(sensor->dev, PTR_ERR(sensor->mclk),
				     "failed to get MCLK\n");

	sensor->reset_gpio = devm_gpiod_get_optional(sensor->dev, "reset",
						     GPIOD_OUT_HIGH);
	if (IS_ERR(sensor->reset_gpio))
		return dev_err_probe(sensor->dev, PTR_ERR(sensor->reset_gpio),
				     "failed to get reset GPIO\n");

	for (i = 0; i < S5K2L7_NUM_SUPPLIES; i++)
		sensor->supplies[i].supply = s5k2l7_supply_names[i];

	ret = devm_regulator_bulk_get(sensor->dev, S5K2L7_NUM_SUPPLIES,
				      sensor->supplies);
	if (ret)
		return dev_err_probe(sensor->dev, ret, "failed to get regulators\n");

	sensor->vcm_client = i2c_new_ancillary_device(client, "vcm", 0x0c);
	if (IS_ERR(sensor->vcm_client)) {
		dev_warn(sensor->dev, "AK7371 VCM unavailable: %ld\n", PTR_ERR(sensor->vcm_client));
		sensor->vcm_client = NULL;
	} else {
		dev_info(sensor->dev, "bound AK7371 VCM autofocus actuator at 0x0c\n");
	}

	ret = s5k2l7_power_on(sensor->dev);
	if (ret) {
		if (sensor->vcm_client)
			i2c_unregister_device(sensor->vcm_client);
		return ret;
	}

	ret = s5k2l7_identify_sensor(sensor);
	if (ret)
		goto err_power_off;

	sensor->mode = &s5k2l7_supported_modes[0];
	ret = s5k2l7_init_controls(sensor);
	if (ret)
		goto err_power_off;

	sensor->sd.state_lock = sensor->ctrl_handler.lock;
	sensor->sd.internal_ops = &s5k2l7_internal_ops;
	sensor->sd.flags |= V4L2_SUBDEV_FL_HAS_DEVNODE;
	sensor->sd.entity.ops = &s5k2l7_entity_ops;
	sensor->sd.entity.function = MEDIA_ENT_F_CAM_SENSOR;
	sensor->pad.flags = MEDIA_PAD_FL_SOURCE;

	ret = media_entity_pads_init(&sensor->sd.entity, 1, &sensor->pad);
	if (ret)
		goto err_ctrl_free;

	ret = v4l2_subdev_init_finalize(&sensor->sd);
	if (ret < 0)
		goto err_media_cleanup;

	pm_runtime_set_active(sensor->dev);
	pm_runtime_enable(sensor->dev);

	ret = v4l2_async_register_subdev_sensor(&sensor->sd);
	if (ret < 0)
		goto err_subdev_cleanup;

	pm_runtime_set_autosuspend_delay(sensor->dev, 1000);
	pm_runtime_use_autosuspend(sensor->dev);
	pm_runtime_idle(sensor->dev);
	return 0;

err_subdev_cleanup:
	v4l2_subdev_cleanup(&sensor->sd);
	pm_runtime_disable(sensor->dev);
	pm_runtime_set_suspended(sensor->dev);
err_media_cleanup:
	media_entity_cleanup(&sensor->sd.entity);
err_ctrl_free:
	v4l2_ctrl_handler_free(sensor->sd.ctrl_handler);
err_power_off:
	s5k2l7_power_off(sensor->dev);
	if (sensor->vcm_client)
		i2c_unregister_device(sensor->vcm_client);
	return ret;
}

static void s5k2l7_remove(struct i2c_client *client)
{
	struct v4l2_subdev *sd = i2c_get_clientdata(client);
	struct s5k2l7 *sensor = to_s5k2l7(sd);

	v4l2_async_unregister_subdev(sd);
	v4l2_subdev_cleanup(sd);
	media_entity_cleanup(&sd->entity);
	v4l2_ctrl_handler_free(sd->ctrl_handler);
	pm_runtime_disable(sensor->dev);
	if (!pm_runtime_status_suspended(sensor->dev)) {
		s5k2l7_power_off(sensor->dev);
		pm_runtime_set_suspended(sensor->dev);
	}
	if (sensor->vcm_client)
		i2c_unregister_device(sensor->vcm_client);
}

static const struct dev_pm_ops s5k2l7_pm_ops = {
	SET_RUNTIME_PM_OPS(s5k2l7_power_off, s5k2l7_power_on, NULL)
};

static const struct of_device_id s5k2l7_of_match[] = {
	{ .compatible = "samsung,s5k2l7" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, s5k2l7_of_match);

static struct i2c_driver s5k2l7_i2c_driver = {
	.driver = {
		.name = "s5k2l7",
		.pm = &s5k2l7_pm_ops,
		.of_match_table = s5k2l7_of_match,
	},
	.probe = s5k2l7_probe,
	.remove = s5k2l7_remove,
};

module_i2c_driver(s5k2l7_i2c_driver);

MODULE_DESCRIPTION("Samsung S5K2L7 12MP Dual-Pixel image sensor driver");
MODULE_LICENSE("GPL");
