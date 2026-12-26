// SPDX-License-Identifier: GPL-2.0
/*
 * Samsung S5K4H8 8MP image sensor driver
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

#define S5K4H8_MCLK_FREQ_24MHZ		(24 * HZ_PER_MHZ)
#define S5K4H8_DATA_LANES			4
#define S5K4H8_REG_CHIP_ID			CCI_REG16(0x0000)
#define S5K4H8_CHIP_ID			0x4088
#define S5K4H8_REG_EXPOSURE		CCI_REG16(0x0202)
#define S5K4H8_REG_AGAIN			CCI_REG16(0x0204)
#define S5K4H8_REG_VTS			CCI_REG16(0x0340)
#define S5K4H8_REG_TEST_PATTERN		CCI_REG16(0x0600)
#define S5K4H8_VTS_MAX			0xffff
#define S5K4H8_EXPOSURE_MIN		4
#define S5K4H8_EXPOSURE_MARGIN		8
#define S5K4H8_AGAIN_MIN			0x0020
#define S5K4H8_AGAIN_MAX			0x0200
#define S5K4H8_AGAIN_DEFAULT		0x0080

#define to_s5k4h8(_sd)			container_of(_sd, struct s5k4h8, sd)

static const s64 s5k4h8_link_freq_menu[] = {
	350000000ULL,
};

static const char * const s5k4h8_supply_names[] = {
	"vdda",
	"vddd",
	"vddio",
};
#define S5K4H8_NUM_SUPPLIES	ARRAY_SIZE(s5k4h8_supply_names)

static const char * const s5k4h8_test_pattern_menu[] = {
	"Disabled",
	"Solid Color",
	"Color Bars",
	"Fade to Grey Color Bars",
	"PN9",
};

struct s5k4h8_mode {
	u32 width;
	u32 height;
	u32 hts;
	u32 vts;
	u32 link_freq_idx;
	u64 pixel_rate;
	const struct cci_reg_sequence *regs;
	unsigned int num_regs;
};

struct s5k4h8 {
	struct device *dev;
	struct regmap *regmap;
	struct clk *mclk;
	struct gpio_desc *reset_gpio;
	struct regulator_bulk_data supplies[S5K4H8_NUM_SUPPLIES];
	struct v4l2_subdev sd;
	struct media_pad pad;
	struct v4l2_ctrl_handler ctrl_handler;
	struct v4l2_ctrl *link_freq;
	struct v4l2_ctrl *pixel_rate;
	struct v4l2_ctrl *hblank;
	struct v4l2_ctrl *vblank;
	struct v4l2_ctrl *exposure;
	const struct s5k4h8_mode *mode;
};

static const struct cci_reg_sequence s5k4h8_init_seg0[] = {
	{ CCI_REG16(0x6028), 0x4000 },
	{ CCI_REG16(0x602a), 0x6214 },
	{ CCI_REG16(0x6f12), 0x7971 },
	{ CCI_REG16(0x602a), 0x6218 },
	{ CCI_REG16(0x6f12), 0x7150 },
	{ CCI_REG16(0x6028), 0x2000 },
	{ CCI_REG16(0x602a), 0x1fd0 },
	{ CCI_REG16(0x6f12), 0x0448 },
	{ CCI_REG16(0x6f12), 0x0349 },
	{ CCI_REG16(0x6f12), 0x0160 },
	{ CCI_REG16(0x6f12), 0xc26a },
	{ CCI_REG16(0x6f12), 0x511a },
	{ CCI_REG16(0x6f12), 0x8180 },
	{ CCI_REG16(0x6f12), 0x00f0 },
	{ CCI_REG16(0x6f12), 0x60b8 },
	{ CCI_REG16(0x6f12), 0x2000 },
	{ CCI_REG16(0x6f12), 0x20e8 },
	{ CCI_REG16(0x6f12), 0x2000 },
	{ CCI_REG16(0x6f12), 0x13a0 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x6f12), 0x38b5 },
	{ CCI_REG16(0x6f12), 0x0021 },
	{ CCI_REG16(0x6f12), 0x0446 },
	{ CCI_REG16(0x6f12), 0x8df8 },
	{ CCI_REG16(0x6f12), 0x0010 },
	{ CCI_REG16(0x6f12), 0x00f5 },
	{ CCI_REG16(0x6f12), 0xb470 },
	{ CCI_REG16(0x6f12), 0x0122 },
	{ CCI_REG16(0x6f12), 0x6946 },
	{ CCI_REG16(0x6f12), 0x00f0 },
	{ CCI_REG16(0x6f12), 0x59f8 },
	{ CCI_REG16(0x6f12), 0x9df8 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x6f12), 0xff28 },
	{ CCI_REG16(0x6f12), 0x05d0 },
	{ CCI_REG16(0x6f12), 0x0020 },
	{ CCI_REG16(0x6f12), 0x08b1 },
	{ CCI_REG16(0x6f12), 0x04f2 },
	{ CCI_REG16(0x6f12), 0x6914 },
	{ CCI_REG16(0x6f12), 0x2046 },
	{ CCI_REG16(0x6f12), 0x38bd },
	{ CCI_REG16(0x6f12), 0x0120 },
	{ CCI_REG16(0x6f12), 0xf8e7 },
	{ CCI_REG16(0x6f12), 0x10b5 },
	{ CCI_REG16(0x6f12), 0x92b0 },
	{ CCI_REG16(0x6f12), 0x0c46 },
	{ CCI_REG16(0x6f12), 0x4822 },
	{ CCI_REG16(0x6f12), 0x6946 },
	{ CCI_REG16(0x6f12), 0x00f0 },
	{ CCI_REG16(0x6f12), 0x46f8 },
	{ CCI_REG16(0x6f12), 0x0020 },
	{ CCI_REG16(0x6f12), 0x6946 },
	{ CCI_REG16(0x6f12), 0x04eb },
	{ CCI_REG16(0x6f12), 0x4003 },
	{ CCI_REG16(0x6f12), 0x0a5c },
	{ CCI_REG16(0x6f12), 0x02f0 },
	{ CCI_REG16(0x6f12), 0x0f02 },
	{ CCI_REG16(0x6f12), 0x04f8 },
	{ CCI_REG16(0x6f12), 0x1020 },
	{ CCI_REG16(0x6f12), 0x0a5c },
	{ CCI_REG16(0x6f12), 0x401c },
	{ CCI_REG16(0x6f12), 0x1209 },
	{ CCI_REG16(0x6f12), 0x5a70 },
	{ CCI_REG16(0x6f12), 0x4828 },
	{ CCI_REG16(0x6f12), 0xf2d3 },
	{ CCI_REG16(0x6f12), 0x12b0 },
	{ CCI_REG16(0x6f12), 0x10bd },
	{ CCI_REG16(0x6f12), 0x2de9 },
	{ CCI_REG16(0x6f12), 0xf041 },
	{ CCI_REG16(0x6f12), 0x164e },
	{ CCI_REG16(0x6f12), 0x0f46 },
	{ CCI_REG16(0x6f12), 0x06f1 },
	{ CCI_REG16(0x6f12), 0x1105 },
	{ CCI_REG16(0x6f12), 0xa236 },
	{ CCI_REG16(0x6f12), 0xb0b1 },
	{ CCI_REG16(0x6f12), 0x1449 },
	{ CCI_REG16(0x6f12), 0x1248 },
	{ CCI_REG16(0x6f12), 0x0968 },
	{ CCI_REG16(0x6f12), 0x0078 },
	{ CCI_REG16(0x6f12), 0xb1f8 },
	{ CCI_REG16(0x6f12), 0x6a10 },
	{ CCI_REG16(0x6f12), 0xc007 },
	{ CCI_REG16(0x6f12), 0x0ed0 },
	{ CCI_REG16(0x6f12), 0x0846 },
	{ CCI_REG16(0x6f12), 0xfff7 },
	{ CCI_REG16(0x6f12), 0xbeff },
	{ CCI_REG16(0x6f12), 0x84b2 },
	{ CCI_REG16(0x6f12), 0x2946 },
	{ CCI_REG16(0x6f12), 0x2046 },
	{ CCI_REG16(0x6f12), 0xfff7 },
	{ CCI_REG16(0x6f12), 0xd0ff },
	{ CCI_REG16(0x6f12), 0x4ff4 },
	{ CCI_REG16(0x6f12), 0x9072 },
	{ CCI_REG16(0x6f12), 0x3146 },
	{ CCI_REG16(0x6f12), 0x04f1 },
	{ CCI_REG16(0x6f12), 0x4800 },
	{ CCI_REG16(0x6f12), 0x00f0 },
	{ CCI_REG16(0x6f12), 0x16f8 },
	{ CCI_REG16(0x6f12), 0x002f },
	{ CCI_REG16(0x6f12), 0x05d0 },
	{ CCI_REG16(0x6f12), 0x3146 },
	{ CCI_REG16(0x6f12), 0x2846 },
	{ CCI_REG16(0x6f12), 0xbde8 },
	{ CCI_REG16(0x6f12), 0xf041 },
	{ CCI_REG16(0x6f12), 0x00f0 },
	{ CCI_REG16(0x6f12), 0x13b8 },
	{ CCI_REG16(0x6f12), 0xbde8 },
	{ CCI_REG16(0x6f12), 0xf081 },
	{ CCI_REG16(0x6f12), 0x0022 },
	{ CCI_REG16(0x6f12), 0xaff2 },
	{ CCI_REG16(0x6f12), 0x5501 },
	{ CCI_REG16(0x6f12), 0x0348 },
	{ CCI_REG16(0x6f12), 0x00f0 },
	{ CCI_REG16(0x6f12), 0x10b8 },
	{ CCI_REG16(0x6f12), 0x2000 },
	{ CCI_REG16(0x6f12), 0x0c40 },
	{ CCI_REG16(0x6f12), 0x2000 },
	{ CCI_REG16(0x6f12), 0x0560 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x6f12), 0x152d },
	{ CCI_REG16(0x6f12), 0x48f6 },
	{ CCI_REG16(0x6f12), 0x296c },
	{ CCI_REG16(0x6f12), 0xc0f2 },
	{ CCI_REG16(0x6f12), 0x000c },
	{ CCI_REG16(0x6f12), 0x6047 },
	{ CCI_REG16(0x6f12), 0x41f2 },
	{ CCI_REG16(0x6f12), 0x950c },
	{ CCI_REG16(0x6f12), 0xc0f2 },
	{ CCI_REG16(0x6f12), 0x000c },
	{ CCI_REG16(0x6f12), 0x6047 },
	{ CCI_REG16(0x6f12), 0x49f2 },
	{ CCI_REG16(0x6f12), 0x514c },
	{ CCI_REG16(0x6f12), 0xc0f2 },
	{ CCI_REG16(0x6f12), 0x000c },
	{ CCI_REG16(0x6f12), 0x6047 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x6f12), 0x4088 },
	{ CCI_REG16(0x6f12), 0x0166 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0x6f12), 0x0002 },
	{ CCI_REG16(0x5360), 0x0004 },
	{ CCI_REG16(0x3078), 0x0059 },
	{ CCI_REG16(0x307c), 0x0025 },
	{ CCI_REG16(0x36d0), 0x00dd },
	{ CCI_REG16(0x36d2), 0x0100 },
	{ CCI_REG16(0x306a), 0x00ef },
};

static const struct cci_reg_sequence s5k4h8_mode_3264x2448_30fps_regs[] = {
	{ CCI_REG16(0x6028), 0x4000 },
	{ CCI_REG16(0x602a), 0x6214 },
	{ CCI_REG16(0x6f12), 0x7971 },
	{ CCI_REG16(0x602a), 0x6218 },
	{ CCI_REG16(0x6f12), 0x7150 },
	{ CCI_REG16(0x6028), 0x2000 },
	{ CCI_REG16(0x602a), 0x0ec6 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0xf490), 0x0030 },
	{ CCI_REG16(0xf47a), 0x0012 },
	{ CCI_REG16(0xf428), 0x0200 },
	{ CCI_REG16(0xf48e), 0x0010 },
	{ CCI_REG16(0xf45c), 0x0004 },
	{ CCI_REG16(0x0b04), 0x0101 },
	{ CCI_REG16(0x0b00), 0x0080 },
	{ CCI_REG16(0x6028), 0x2000 },
	{ CCI_REG16(0x602a), 0x0c40 },
	{ CCI_REG16(0x6f12), 0x0140 },
	{ CCI_REG16(0x0200), 0x0618 },
	{ CCI_REG16(0x0202), 0x0676 },
	{ CCI_REG16(0x31aa), 0x0004 },
	{ CCI_REG16(0x1006), 0x0006 },
	{ CCI_REG16(0x31fa), 0x0000 },
	{ CCI_REG16(0x0204), 0x0020 },
	{ CCI_REG16(0x020e), 0x0100 },
	{ CCI_REG16(0x0344), 0x0008 },
	{ CCI_REG16(0x0348), 0x0cc7 },
	{ CCI_REG16(0x0346), 0x0008 },
	{ CCI_REG16(0x034a), 0x0997 },
	{ CCI_REG16(0x034c), 0x0cc0 },
	{ CCI_REG16(0x034e), 0x0990 },
	{ CCI_REG16(0x0342), 0x0ea0 },
	{ CCI_REG16(0x0340), 0x09c2 },
	{ CCI_REG16(0x0900), 0x0111 },
	{ CCI_REG16(0x0380), 0x0001 },
	{ CCI_REG16(0x0382), 0x0001 },
	{ CCI_REG16(0x0384), 0x0001 },
	{ CCI_REG16(0x0386), 0x0001 },
	{ CCI_REG16(0x0400), 0x0002 },
	{ CCI_REG16(0x0404), 0x0010 },
	{ CCI_REG16(0x0114), 0x0330 },
	{ CCI_REG16(0x0136), 0x1800 },
	{ CCI_REG16(0x0300), 0x0005 },
	{ CCI_REG16(0x0302), 0x0001 },
	{ CCI_REG16(0x0304), 0x0006 },
	{ CCI_REG16(0x0306), 0x00af },
	{ CCI_REG16(0x030c), 0x0006 },
	{ CCI_REG16(0x030e), 0x00af },
	{ CCI_REG16(0x3008), 0x0000 },
	{ CCI_REG16(0x317a), 0x0101 },
};

static const struct cci_reg_sequence s5k4h8_mode_1920x1080_60fps_regs[] = {
	{ CCI_REG16(0x6028), 0x4000 },
	{ CCI_REG16(0x602a), 0x6214 },
	{ CCI_REG16(0x6f12), 0x7971 },
	{ CCI_REG16(0x602a), 0x6218 },
	{ CCI_REG16(0x6f12), 0x7150 },
	{ CCI_REG16(0x6028), 0x2000 },
	{ CCI_REG16(0x602a), 0x0ec6 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0xf490), 0x0030 },
	{ CCI_REG16(0xf47a), 0x0012 },
	{ CCI_REG16(0xf428), 0x0200 },
	{ CCI_REG16(0xf48e), 0x0010 },
	{ CCI_REG16(0xf45c), 0x0004 },
	{ CCI_REG16(0x0b04), 0x0101 },
	{ CCI_REG16(0x0b00), 0x0080 },
	{ CCI_REG16(0x6028), 0x2000 },
	{ CCI_REG16(0x602a), 0x0c40 },
	{ CCI_REG16(0x6f12), 0x0140 },
	{ CCI_REG16(0x0200), 0x0618 },
	{ CCI_REG16(0x0202), 0x026c },
	{ CCI_REG16(0x31aa), 0x0004 },
	{ CCI_REG16(0x1006), 0x0006 },
	{ CCI_REG16(0x31fa), 0x0000 },
	{ CCI_REG16(0x0204), 0x0020 },
	{ CCI_REG16(0x020e), 0x0100 },
	{ CCI_REG16(0x0344), 0x02a8 },
	{ CCI_REG16(0x0348), 0x0a27 },
	{ CCI_REG16(0x0346), 0x02b4 },
	{ CCI_REG16(0x034a), 0x06eb },
	{ CCI_REG16(0x034c), 0x0780 },
	{ CCI_REG16(0x034e), 0x0438 },
	{ CCI_REG16(0x0342), 0x0ea0 },
	{ CCI_REG16(0x0340), 0x04de },
	{ CCI_REG16(0x0900), 0x0111 },
	{ CCI_REG16(0x0380), 0x0001 },
	{ CCI_REG16(0x0382), 0x0001 },
	{ CCI_REG16(0x0384), 0x0001 },
	{ CCI_REG16(0x0386), 0x0001 },
	{ CCI_REG16(0x0400), 0x0002 },
	{ CCI_REG16(0x0404), 0x0010 },
	{ CCI_REG16(0x0114), 0x0330 },
	{ CCI_REG16(0x0136), 0x1800 },
	{ CCI_REG16(0x0300), 0x0005 },
	{ CCI_REG16(0x0302), 0x0001 },
	{ CCI_REG16(0x0304), 0x0006 },
	{ CCI_REG16(0x0306), 0x00af },
	{ CCI_REG16(0x030c), 0x0006 },
	{ CCI_REG16(0x030e), 0x00af },
	{ CCI_REG16(0x3008), 0x0000 },
	{ CCI_REG16(0x317a), 0x0101 },
};

static const struct cci_reg_sequence s5k4h8_mode_816x612_120fps_regs[] = {
	{ CCI_REG16(0x6028), 0x4000 },
	{ CCI_REG16(0x602a), 0x6214 },
	{ CCI_REG16(0x6f12), 0x7971 },
	{ CCI_REG16(0x602a), 0x6218 },
	{ CCI_REG16(0x6f12), 0x7150 },
	{ CCI_REG16(0x6028), 0x2000 },
	{ CCI_REG16(0x602a), 0x0ec6 },
	{ CCI_REG16(0x6f12), 0x0000 },
	{ CCI_REG16(0xf490), 0x0030 },
	{ CCI_REG16(0xf47a), 0x0012 },
	{ CCI_REG16(0xf428), 0x0200 },
	{ CCI_REG16(0xf48e), 0x0010 },
	{ CCI_REG16(0xf45c), 0x0004 },
	{ CCI_REG16(0x0b04), 0x0101 },
	{ CCI_REG16(0x0b00), 0x0080 },
	{ CCI_REG16(0x6028), 0x2000 },
	{ CCI_REG16(0x602a), 0x0c40 },
	{ CCI_REG16(0x6f12), 0x0140 },
	{ CCI_REG16(0x0200), 0x0618 },
	{ CCI_REG16(0x0202), 0x0465 },
	{ CCI_REG16(0x31aa), 0x0004 },
	{ CCI_REG16(0x1006), 0x0006 },
	{ CCI_REG16(0x31fa), 0x0000 },
	{ CCI_REG16(0x0204), 0x0020 },
	{ CCI_REG16(0x020e), 0x0100 },
	{ CCI_REG16(0x0344), 0x0008 },
	{ CCI_REG16(0x0348), 0x0cc7 },
	{ CCI_REG16(0x0346), 0x0008 },
	{ CCI_REG16(0x034a), 0x0997 },
	{ CCI_REG16(0x034c), 0x0330 },
	{ CCI_REG16(0x034e), 0x0264 },
	{ CCI_REG16(0x0342), 0x0ea0 },
	{ CCI_REG16(0x0340), 0x0280 },
	{ CCI_REG16(0x0900), 0x0214 },
	{ CCI_REG16(0x0380), 0x0001 },
	{ CCI_REG16(0x0382), 0x0001 },
	{ CCI_REG16(0x0384), 0x0001 },
	{ CCI_REG16(0x0386), 0x0007 },
	{ CCI_REG16(0x0400), 0x0002 },
	{ CCI_REG16(0x0404), 0x0040 },
	{ CCI_REG16(0x0114), 0x0330 },
	{ CCI_REG16(0x0136), 0x1800 },
	{ CCI_REG16(0x0300), 0x0005 },
	{ CCI_REG16(0x0302), 0x0001 },
	{ CCI_REG16(0x0304), 0x0006 },
	{ CCI_REG16(0x0306), 0x00af },
	{ CCI_REG16(0x030c), 0x0006 },
	{ CCI_REG16(0x030e), 0x00af },
	{ CCI_REG16(0x3008), 0x0000 },
	{ CCI_REG16(0x317a), 0x0100 },
};

static const struct s5k4h8_mode s5k4h8_supported_modes[] = {
	{
		.width = 3264,
		.height = 2448,
		.hts = 3744,
		.vts = 2498,
		.link_freq_idx = 0,
		.pixel_rate = 280000000ULL,
		.regs = s5k4h8_mode_3264x2448_30fps_regs,
		.num_regs = ARRAY_SIZE(s5k4h8_mode_3264x2448_30fps_regs),
	},
	{
		.width = 1920,
		.height = 1080,
		.hts = 3744,
		.vts = 1246,
		.link_freq_idx = 0,
		.pixel_rate = 280000000ULL,
		.regs = s5k4h8_mode_1920x1080_60fps_regs,
		.num_regs = ARRAY_SIZE(s5k4h8_mode_1920x1080_60fps_regs),
	},
	{
		.width = 816,
		.height = 612,
		.hts = 3744,
		.vts = 640,
		.link_freq_idx = 0,
		.pixel_rate = 280000000ULL,
		.regs = s5k4h8_mode_816x612_120fps_regs,
		.num_regs = ARRAY_SIZE(s5k4h8_mode_816x612_120fps_regs),
	},
};

static int s5k4h8_set_ctrl(struct v4l2_ctrl *ctrl)
{
	struct s5k4h8 *sensor = container_of(ctrl->handler, struct s5k4h8, ctrl_handler);
	const struct s5k4h8_mode *mode = sensor->mode;
	s64 exposure_max;
	int ret = 0;

	if (ctrl->id == V4L2_CID_VBLANK) {
		exposure_max = mode->height + ctrl->val - S5K4H8_EXPOSURE_MARGIN;
		__v4l2_ctrl_modify_range(sensor->exposure, S5K4H8_EXPOSURE_MIN,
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
		ret = cci_write(sensor->regmap, S5K4H8_REG_AGAIN, ctrl->val, NULL);
		break;
	case V4L2_CID_EXPOSURE:
		ret = cci_write(sensor->regmap, S5K4H8_REG_EXPOSURE, ctrl->val, NULL);
		break;
	case V4L2_CID_VBLANK:
		ret = cci_write(sensor->regmap, S5K4H8_REG_VTS, ctrl->val + mode->height, NULL);
		break;
	case V4L2_CID_TEST_PATTERN:
		ret = cci_write(sensor->regmap, S5K4H8_REG_TEST_PATTERN, ctrl->val, NULL);
		break;
	default:
		ret = -EINVAL;
		break;
	}

	pm_runtime_put_autosuspend(sensor->dev);
	return ret;
}

static const struct v4l2_ctrl_ops s5k4h8_ctrl_ops = {
	.s_ctrl = s5k4h8_set_ctrl,
};

static int s5k4h8_init_controls(struct s5k4h8 *sensor)
{
	struct v4l2_ctrl_handler *hdlr = &sensor->ctrl_handler;
	const struct s5k4h8_mode *mode = sensor->mode;
	struct v4l2_fwnode_device_properties props;
	s64 hblank, vblank, exp_max, exp_def;
	int ret;

	v4l2_ctrl_handler_init(hdlr, 10);

	sensor->link_freq = v4l2_ctrl_new_int_menu(hdlr, &s5k4h8_ctrl_ops,
						   V4L2_CID_LINK_FREQ,
						   ARRAY_SIZE(s5k4h8_link_freq_menu) - 1,
						   mode->link_freq_idx,
						   s5k4h8_link_freq_menu);
	if (sensor->link_freq)
		sensor->link_freq->flags |= V4L2_CTRL_FLAG_READ_ONLY;

	sensor->pixel_rate = v4l2_ctrl_new_std(hdlr, &s5k4h8_ctrl_ops,
					       V4L2_CID_PIXEL_RATE,
					       mode->pixel_rate, mode->pixel_rate,
					       1, mode->pixel_rate);
	if (sensor->pixel_rate)
		sensor->pixel_rate->flags |= V4L2_CTRL_FLAG_READ_ONLY;

	hblank = mode->hts - mode->width;
	sensor->hblank = v4l2_ctrl_new_std(hdlr, &s5k4h8_ctrl_ops, V4L2_CID_HBLANK,
					   hblank, hblank, 1, hblank);
	if (sensor->hblank)
		sensor->hblank->flags |= V4L2_CTRL_FLAG_READ_ONLY;

	vblank = mode->vts - mode->height;
	sensor->vblank = v4l2_ctrl_new_std(hdlr, &s5k4h8_ctrl_ops, V4L2_CID_VBLANK,
					   vblank, S5K4H8_VTS_MAX - mode->height, 1, vblank);

	v4l2_ctrl_new_std(hdlr, &s5k4h8_ctrl_ops, V4L2_CID_ANALOGUE_GAIN,
			  S5K4H8_AGAIN_MIN, S5K4H8_AGAIN_MAX, 1, S5K4H8_AGAIN_DEFAULT);

	exp_max = mode->vts - S5K4H8_EXPOSURE_MARGIN;
	exp_def = min_t(s64, exp_max, max_t(s64, 512, mode->vts / 2));
	sensor->exposure = v4l2_ctrl_new_std(hdlr, &s5k4h8_ctrl_ops, V4L2_CID_EXPOSURE,
					     S5K4H8_EXPOSURE_MIN, exp_max, 1, exp_def);

	v4l2_ctrl_new_std_menu_items(hdlr, &s5k4h8_ctrl_ops, V4L2_CID_TEST_PATTERN,
				     ARRAY_SIZE(s5k4h8_test_pattern_menu) - 1, 0, 0,
				     s5k4h8_test_pattern_menu);

	ret = v4l2_fwnode_device_parse(sensor->dev, &props);
	if (!ret)
		v4l2_ctrl_new_fwnode_properties(hdlr, &s5k4h8_ctrl_ops, &props);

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

static int s5k4h8_power_on(struct device *dev)
{
	struct v4l2_subdev *sd = dev_get_drvdata(dev);
	struct s5k4h8 *sensor = to_s5k4h8(sd);
	int ret;

	gpiod_set_value_cansleep(sensor->reset_gpio, 1);
	usleep_range(1000, 2000);

	ret = regulator_bulk_enable(S5K4H8_NUM_SUPPLIES, sensor->supplies);
	if (ret)
		return ret;
	usleep_range(2000, 3000);

	ret = clk_set_rate(sensor->mclk, S5K4H8_MCLK_FREQ_24MHZ);
	if (ret)
		goto disable_regulators;

	ret = clk_prepare_enable(sensor->mclk);
	if (ret)
		goto disable_regulators;

	usleep_range(1500, 2500);
	gpiod_set_value_cansleep(sensor->reset_gpio, 0);
	usleep_range(5000, 7000);
	return 0;

disable_regulators:
	gpiod_set_value_cansleep(sensor->reset_gpio, 1);
	regulator_bulk_disable(S5K4H8_NUM_SUPPLIES, sensor->supplies);
	return ret;
}

static int s5k4h8_power_off(struct device *dev)
{
	struct v4l2_subdev *sd = dev_get_drvdata(dev);
	struct s5k4h8 *sensor = to_s5k4h8(sd);

	gpiod_set_value_cansleep(sensor->reset_gpio, 1);
	clk_disable_unprepare(sensor->mclk);
	regulator_bulk_disable(S5K4H8_NUM_SUPPLIES, sensor->supplies);
	return 0;
}

static int s5k4h8_enable_streams(struct v4l2_subdev *sd,
				struct v4l2_subdev_state *state, u32 pad,
				u64 streams_mask)
{
	struct s5k4h8 *sensor = to_s5k4h8(sd);
	const struct s5k4h8_mode *mode = sensor->mode;
	int ret = 0;

	ret = pm_runtime_resume_and_get(sensor->dev);
	if (ret)
		return ret;

	cci_multi_reg_write(sensor->regmap, s5k4h8_init_seg0, ARRAY_SIZE(s5k4h8_init_seg0), &ret);
	cci_multi_reg_write(sensor->regmap, mode->regs, mode->num_regs, &ret);
	if (ret)
		goto err_put;

	/* Program VTS before ctrl_handler_setup so long EXPOSURE > default VTS isn't clamped */
	ret = cci_write(sensor->regmap, S5K4H8_REG_VTS,
			sensor->vblank->val + mode->height, NULL);
	if (ret)
		goto err_put;

	ret = __v4l2_ctrl_handler_setup(sensor->sd.ctrl_handler);
	if (ret)
		goto err_put;


	cci_write(sensor->regmap, CCI_REG16(0x0100), 0x0100, &ret);
	if (ret)
		goto err_put;

	return 0;

err_put:
	dev_err(sensor->dev, "failed to start streaming: %d\n", ret);
	pm_runtime_put_autosuspend(sensor->dev);
	return ret;
}

static int s5k4h8_disable_streams(struct v4l2_subdev *sd,
				 struct v4l2_subdev_state *state, u32 pad,
				 u64 streams_mask)
{
	struct s5k4h8 *sensor = to_s5k4h8(sd);
	int ret = 0;


	cci_write(sensor->regmap, CCI_REG16(0x0100), 0, &ret);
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

static void s5k4h8_fill_fmt(const struct s5k4h8_mode *mode,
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

static int s5k4h8_set_pad_format(struct v4l2_subdev *sd,
				const struct v4l2_subdev_client_info *ci,
				struct v4l2_subdev_state *state,
				struct v4l2_subdev_format *fmt)
{
	struct s5k4h8 *sensor = to_s5k4h8(sd);
	const struct s5k4h8_mode *mode;
	s64 hblank, vblank, exp_max, exp_def;

	if (fmt->which == V4L2_SUBDEV_FORMAT_ACTIVE &&
	    v4l2_subdev_is_streaming(sd))
		return -EBUSY;

	mode = v4l2_find_nearest_size(s5k4h8_supported_modes,
				      ARRAY_SIZE(s5k4h8_supported_modes),
				      width, height,
				      fmt->format.width, fmt->format.height);

	s5k4h8_fill_fmt(mode, &fmt->format);

	if (fmt->which == V4L2_SUBDEV_FORMAT_ACTIVE && sensor->mode != mode) {
		sensor->mode = mode;
		__v4l2_ctrl_s_ctrl(sensor->link_freq, mode->link_freq_idx);
		__v4l2_ctrl_modify_range(sensor->pixel_rate, mode->pixel_rate,
					 mode->pixel_rate, 1, mode->pixel_rate);
		hblank = mode->hts - mode->width;
		__v4l2_ctrl_modify_range(sensor->hblank, hblank, hblank, 1, hblank);
		vblank = mode->vts - mode->height;
		__v4l2_ctrl_modify_range(sensor->vblank, vblank,
					 S5K4H8_VTS_MAX - mode->height, 1, vblank);
		__v4l2_ctrl_s_ctrl(sensor->vblank, vblank);
		exp_max = mode->vts - S5K4H8_EXPOSURE_MARGIN;
		exp_def = min_t(s64, exp_max, max_t(s64, 512, mode->vts / 2));
		__v4l2_ctrl_modify_range(sensor->exposure, S5K4H8_EXPOSURE_MIN,
					 exp_max, 1, exp_def);
		__v4l2_ctrl_s_ctrl(sensor->exposure, exp_def);
	}

	*v4l2_subdev_state_get_format(state, 0) = fmt->format;
	return 0;
}

static int s5k4h8_enum_mbus_code(struct v4l2_subdev *sd,
				struct v4l2_subdev_state *state,
				struct v4l2_subdev_mbus_code_enum *code)
{
	if (code->index > 0)
		return -EINVAL;
	code->code = MEDIA_BUS_FMT_SGRBG10_1X10;
	return 0;
}

static int s5k4h8_enum_frame_size(struct v4l2_subdev *sd,
				 struct v4l2_subdev_state *state,
				 struct v4l2_subdev_frame_size_enum *fse)
{
	if (fse->index >= ARRAY_SIZE(s5k4h8_supported_modes))
		return -EINVAL;
	if (fse->code != MEDIA_BUS_FMT_SGRBG10_1X10)
		return -EINVAL;

	fse->min_width = s5k4h8_supported_modes[fse->index].width;
	fse->max_width = fse->min_width;
	fse->min_height = s5k4h8_supported_modes[fse->index].height;
	fse->max_height = fse->min_height;
	return 0;
}

static int s5k4h8_init_state(struct v4l2_subdev *sd,
			    struct v4l2_subdev_state *state)
{
	struct v4l2_subdev_format fmt = {
		.which = V4L2_SUBDEV_FORMAT_TRY,
		.pad = 0,
		.format = {
			.width = s5k4h8_supported_modes[0].width,
			.height = s5k4h8_supported_modes[0].height,
		},
	};

	return s5k4h8_set_pad_format(sd, NULL, state, &fmt);
}

static const struct v4l2_subdev_video_ops s5k4h8_video_ops = {
	.s_stream = v4l2_subdev_s_stream_helper,
};

static const struct v4l2_subdev_pad_ops s5k4h8_pad_ops = {
	.set_fmt = s5k4h8_set_pad_format,
	.get_fmt = v4l2_subdev_get_fmt,
	.enum_mbus_code = s5k4h8_enum_mbus_code,
	.enum_frame_size = s5k4h8_enum_frame_size,
	.enable_streams = s5k4h8_enable_streams,
	.disable_streams = s5k4h8_disable_streams,
};

static const struct v4l2_subdev_ops s5k4h8_subdev_ops = {
	.video = &s5k4h8_video_ops,
	.pad = &s5k4h8_pad_ops,
};

static const struct v4l2_subdev_internal_ops s5k4h8_internal_ops = {
	.init_state = s5k4h8_init_state,
};

static const struct media_entity_operations s5k4h8_entity_ops = {
	.link_validate = v4l2_subdev_link_validate,
};

static int s5k4h8_identify_sensor(struct s5k4h8 *sensor)
{
	u64 val = 0;
	int ret;

	ret = cci_read(sensor->regmap, S5K4H8_REG_CHIP_ID, &val, NULL);
	if (ret)
		return dev_err_probe(sensor->dev, ret, "failed to read chip ID\n");

	if (val != S5K4H8_CHIP_ID) {
		dev_err(sensor->dev, "chip ID mismatch: expected 0x%04x, got 0x%04llx\n",
			S5K4H8_CHIP_ID, val);
		return -ENODEV;
	}

	dev_info(sensor->dev, "detected S5K4H8 camera sensor (chip ID 0x%04llx)\n", val);
	return 0;
}

static int s5k4h8_probe(struct i2c_client *client)
{
	struct s5k4h8 *sensor;
	unsigned int i;
	int ret;

	sensor = devm_kzalloc(&client->dev, sizeof(*sensor), GFP_KERNEL);
	if (!sensor)
		return -ENOMEM;

	sensor->dev = &client->dev;
	v4l2_i2c_subdev_init(&sensor->sd, client, &s5k4h8_subdev_ops);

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

	for (i = 0; i < S5K4H8_NUM_SUPPLIES; i++)
		sensor->supplies[i].supply = s5k4h8_supply_names[i];

	ret = devm_regulator_bulk_get(sensor->dev, S5K4H8_NUM_SUPPLIES,
				      sensor->supplies);
	if (ret)
		return dev_err_probe(sensor->dev, ret, "failed to get regulators\n");



	ret = s5k4h8_power_on(sensor->dev);
	if (ret) {
		return ret;
	}

	ret = s5k4h8_identify_sensor(sensor);
	if (ret)
		goto err_power_off;

	sensor->mode = &s5k4h8_supported_modes[0];
	ret = s5k4h8_init_controls(sensor);
	if (ret)
		goto err_power_off;

	sensor->sd.state_lock = sensor->ctrl_handler.lock;
	sensor->sd.internal_ops = &s5k4h8_internal_ops;
	sensor->sd.flags |= V4L2_SUBDEV_FL_HAS_DEVNODE;
	sensor->sd.entity.ops = &s5k4h8_entity_ops;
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
	s5k4h8_power_off(sensor->dev);
	return ret;
}

static void s5k4h8_remove(struct i2c_client *client)
{
	struct v4l2_subdev *sd = i2c_get_clientdata(client);
	struct s5k4h8 *sensor = to_s5k4h8(sd);

	v4l2_async_unregister_subdev(sd);
	v4l2_subdev_cleanup(sd);
	media_entity_cleanup(&sd->entity);
	v4l2_ctrl_handler_free(sd->ctrl_handler);
	pm_runtime_disable(sensor->dev);
	if (!pm_runtime_status_suspended(sensor->dev)) {
		s5k4h8_power_off(sensor->dev);
		pm_runtime_set_suspended(sensor->dev);
	}
}

static const struct dev_pm_ops s5k4h8_pm_ops = {
	SET_RUNTIME_PM_OPS(s5k4h8_power_off, s5k4h8_power_on, NULL)
};

static const struct of_device_id s5k4h8_of_match[] = {
	{ .compatible = "samsung,s5k4h8" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, s5k4h8_of_match);

static struct i2c_driver s5k4h8_i2c_driver = {
	.driver = {
		.name = "s5k4h8",
		.pm = &s5k4h8_pm_ops,
		.of_match_table = s5k4h8_of_match,
	},
	.probe = s5k4h8_probe,
	.remove = s5k4h8_remove,
};

module_i2c_driver(s5k4h8_i2c_driver);

MODULE_DESCRIPTION("Samsung S5K4H8 8MP image sensor driver");
MODULE_LICENSE("GPL");
