// SPDX-License-Identifier: GPL-2.0
/*
 * Samsung S5K3P8SP 16MP image sensor driver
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

#define S5K3P8SP_MCLK_FREQ_24MHZ		(24 * HZ_PER_MHZ)
#define S5K3P8SP_DATA_LANES			4
#define S5K3P8SP_REG_CHIP_ID			CCI_REG16(0x0000)
#define S5K3P8SP_CHIP_ID			0x3108
#define S5K3P8SP_REG_EXPOSURE		CCI_REG16(0x0202)
#define S5K3P8SP_REG_AGAIN			CCI_REG16(0x0204)
#define S5K3P8SP_REG_VTS			CCI_REG16(0x0340)
#define S5K3P8SP_REG_TEST_PATTERN		CCI_REG16(0x0600)
#define S5K3P8SP_VTS_MAX			0xffff
#define S5K3P8SP_EXPOSURE_MIN		4
#define S5K3P8SP_EXPOSURE_MARGIN		8
#define S5K3P8SP_AGAIN_MIN			0x0020
#define S5K3P8SP_AGAIN_MAX			0x0200
#define S5K3P8SP_AGAIN_DEFAULT		0x0080

#define to_s5k3p8sp(_sd)			container_of(_sd, struct s5k3p8sp, sd)

static const s64 s5k3p8sp_link_freq_menu[] = {
	672000000ULL,
	684000000ULL,
	360000000ULL,
};

static const char * const s5k3p8sp_supply_names[] = {
	"vdda",
	"vddd",
	"vddio",
};
#define S5K3P8SP_NUM_SUPPLIES	ARRAY_SIZE(s5k3p8sp_supply_names)

static const char * const s5k3p8sp_test_pattern_menu[] = {
	"Disabled",
	"Solid Color",
	"Color Bars",
	"Fade to Grey Color Bars",
	"PN9",
};

struct s5k3p8sp_mode {
	u32 width;
	u32 height;
	u32 hts;
	u32 vts;
	u32 link_freq_idx;
	u64 pixel_rate;
	const struct cci_reg_sequence *regs;
	unsigned int num_regs;
};

struct s5k3p8sp {
	struct device *dev;
	struct regmap *regmap;
	struct clk *mclk;
	struct gpio_desc *reset_gpio;
	struct regulator_bulk_data supplies[S5K3P8SP_NUM_SUPPLIES];
	struct v4l2_subdev sd;
	struct media_pad pad;
	struct v4l2_ctrl_handler ctrl_handler;
	struct v4l2_ctrl *link_freq;
	struct v4l2_ctrl *pixel_rate;
	struct v4l2_ctrl *hblank;
	struct v4l2_ctrl *vblank;
	struct v4l2_ctrl *exposure;
	const struct s5k3p8sp_mode *mode;
};

static const struct cci_reg_sequence s5k3p8sp_init_seg0[] = {
	{ CCI_REG16(0x6028), 0x4000 },
	{ CCI_REG16(0x6010), 0x0001 },
};

static const struct cci_reg_sequence s5k3p8sp_init_seg1[] = {
	{ CCI_REG16(0x6214), 0x7971 },
	{ CCI_REG16(0x6218), 0x7150 },
	{ CCI_REG16(0x6028), 0x2000 },
	{ CCI_REG16(0x602a), 0x2f38 },
	{ CCI_REG16(0x6f12), 0x0088 },
	{ CCI_REG16(0x6f12), 0x0d70 },
	{ CCI_REG16(0x0202), 0x0200 },
	{ CCI_REG16(0x0200), 0x0618 },
	{ CCI_REG16(0x3604), 0x0002 },
	{ CCI_REG16(0x3606), 0x0103 },
	{ CCI_REG16(0xf496), 0x0048 },
	{ CCI_REG16(0xf470), 0x0020 },
	{ CCI_REG16(0xf43a), 0x0015 },
	{ CCI_REG16(0xf484), 0x0006 },
	{ CCI_REG16(0xf440), 0x00af },
	{ CCI_REG16(0xf442), 0x44c6 },
	{ CCI_REG16(0xf408), 0xfff7 },
	{ CCI_REG16(0x3664), 0x0019 },
	{ CCI_REG16(0xf494), 0x1010 },
	{ CCI_REG16(0x367a), 0x0100 },
	{ CCI_REG16(0x362a), 0x0104 },
	{ CCI_REG16(0x362e), 0x0404 },
	{ CCI_REG16(0x32b2), 0x0008 },
	{ CCI_REG16(0x3286), 0x0003 },
	{ CCI_REG16(0x328a), 0x0005 },
	{ CCI_REG16(0xf47c), 0x001f },
	{ CCI_REG16(0xf62e), 0x00c5 },
	{ CCI_REG16(0xf630), 0x00cd },
	{ CCI_REG16(0xf632), 0x00dd },
	{ CCI_REG16(0xf634), 0x00e5 },
	{ CCI_REG16(0xf636), 0x00f5 },
	{ CCI_REG16(0xf638), 0x00fd },
	{ CCI_REG16(0xf63a), 0x010d },
	{ CCI_REG16(0xf63c), 0x0115 },
	{ CCI_REG16(0xf63e), 0x0125 },
	{ CCI_REG16(0xf640), 0x012d },
	{ CCI_REG16(0x3070), 0x0000 },
	{ CCI_REG16(0x0b0e), 0x0000 },
	{ CCI_REG16(0x31c0), 0x00c8 },
	{ CCI_REG16(0x1006), 0x0004 },
};

static const struct cci_reg_sequence s5k3p8sp_mode_4608x3456_30fps_regs[] = {
	{ CCI_REG16(0x6028), 0x2000 },
	{ CCI_REG16(0x0136), 0x1800 },
	{ CCI_REG16(0x0304), 0x0006 },
	{ CCI_REG16(0x0306), 0x0069 },
	{ CCI_REG16(0x0302), 0x0001 },
	{ CCI_REG16(0x0300), 0x0003 },
	{ CCI_REG16(0x030c), 0x0004 },
	{ CCI_REG16(0x030e), 0x0070 },
	{ CCI_REG16(0x030a), 0x0001 },
	{ CCI_REG16(0x0308), 0x0008 },
	{ CCI_REG16(0x3008), 0x0000 },
	{ CCI_REG16(0x301c), 0x4396 },
	{ CCI_REG16(0x301e), 0x0000 },
	{ CCI_REG16(0x0344), 0x0018 },
	{ CCI_REG16(0x0346), 0x0018 },
	{ CCI_REG16(0x0348), 0x1217 },
	{ CCI_REG16(0x034a), 0x0d97 },
	{ CCI_REG16(0x034c), 0x1200 },
	{ CCI_REG16(0x034e), 0x0d80 },
	{ CCI_REG16(0x0408), 0x0000 },
	{ CCI_REG16(0x0900), 0x0011 },
	{ CCI_REG16(0x0380), 0x0001 },
	{ CCI_REG16(0x0382), 0x0001 },
	{ CCI_REG16(0x0384), 0x0001 },
	{ CCI_REG16(0x0386), 0x0001 },
	{ CCI_REG16(0x0400), 0x0000 },
	{ CCI_REG16(0x0404), 0x0010 },
	{ CCI_REG16(0x0342), 0x1400 },
	{ CCI_REG16(0x0340), 0x0e3b },
	{ CCI_REG16(0x602a), 0x1704 },
	{ CCI_REG16(0x6f12), 0x8010 },
	{ CCI_REG16(0x317a), 0x0130 },
	{ CCI_REG16(0x31a4), 0x0102 },
	{ CCI_REG16(0x36c4), 0x0000 },
	{ CCI_REG16(0x36c6), 0x0000 },
	{ CCI_REG16(0x36c8), 0x0000 },
	{ CCI_REG16(0x36ca), 0x0000 },
	{ CCI_REG16(0x36cc), 0x0000 },
	{ CCI_REG16(0x36ce), 0x0000 },
	{ CCI_REG16(0x36d0), 0x0000 },
	{ CCI_REG16(0x36d2), 0x0000 },
	{ CCI_REG16(0x36d4), 0x0000 },
	{ CCI_REG16(0x36d6), 0x0000 },
	{ CCI_REG16(0x36d8), 0x0000 },
	{ CCI_REG16(0x36da), 0x0000 },
	{ CCI_REG16(0x36dc), 0x0000 },
	{ CCI_REG16(0x36de), 0x0000 },
	{ CCI_REG16(0x36e0), 0x0000 },
	{ CCI_REG16(0x36e2), 0x0000 },
};

static const struct cci_reg_sequence s5k3p8sp_mode_2304x1728_30fps_regs[] = {
	{ CCI_REG16(0x6028), 0x2000 },
	{ CCI_REG16(0x0136), 0x1800 },
	{ CCI_REG16(0x0304), 0x0006 },
	{ CCI_REG16(0x0306), 0x0069 },
	{ CCI_REG16(0x0302), 0x0001 },
	{ CCI_REG16(0x0300), 0x0003 },
	{ CCI_REG16(0x030c), 0x0004 },
	{ CCI_REG16(0x030e), 0x0072 },
	{ CCI_REG16(0x030a), 0x0001 },
	{ CCI_REG16(0x0308), 0x0008 },
	{ CCI_REG16(0x3008), 0x0000 },
	{ CCI_REG16(0x301c), 0x4396 },
	{ CCI_REG16(0x301e), 0x0000 },
	{ CCI_REG16(0x0344), 0x0018 },
	{ CCI_REG16(0x0346), 0x0018 },
	{ CCI_REG16(0x0348), 0x1217 },
	{ CCI_REG16(0x034a), 0x0d97 },
	{ CCI_REG16(0x034c), 0x0900 },
	{ CCI_REG16(0x034e), 0x06c0 },
	{ CCI_REG16(0x0408), 0x0000 },
	{ CCI_REG16(0x0900), 0x0112 },
	{ CCI_REG16(0x0380), 0x0001 },
	{ CCI_REG16(0x0382), 0x0001 },
	{ CCI_REG16(0x0384), 0x0003 },
	{ CCI_REG16(0x0386), 0x0001 },
	{ CCI_REG16(0x0400), 0x0001 },
	{ CCI_REG16(0x0404), 0x0020 },
	{ CCI_REG16(0x0342), 0x1400 },
	{ CCI_REG16(0x0340), 0x0e3b },
	{ CCI_REG16(0x602a), 0x1704 },
	{ CCI_REG16(0x6f12), 0x8011 },
	{ CCI_REG16(0x317a), 0x0007 },
	{ CCI_REG16(0x31a4), 0x0102 },
	{ CCI_REG16(0x36c4), 0xffcd },
	{ CCI_REG16(0x36c6), 0xffcd },
	{ CCI_REG16(0x36c8), 0xffcd },
	{ CCI_REG16(0x36ca), 0xffcd },
	{ CCI_REG16(0x36cc), 0xffcd },
	{ CCI_REG16(0x36ce), 0xffcd },
	{ CCI_REG16(0x36d0), 0xffcd },
	{ CCI_REG16(0x36d2), 0xffcd },
	{ CCI_REG16(0x36d4), 0xffcd },
	{ CCI_REG16(0x36d6), 0xffcd },
	{ CCI_REG16(0x36d8), 0xffcd },
	{ CCI_REG16(0x36da), 0xffcd },
	{ CCI_REG16(0x36dc), 0xffcd },
	{ CCI_REG16(0x36de), 0xffcd },
	{ CCI_REG16(0x36e0), 0xffcd },
	{ CCI_REG16(0x36e2), 0xffcd },
};

static const struct cci_reg_sequence s5k3p8sp_mode_1280x720_120fps_regs[] = {
	{ CCI_REG16(0x6028), 0x2000 },
	{ CCI_REG16(0x0136), 0x1800 },
	{ CCI_REG16(0x0304), 0x0006 },
	{ CCI_REG16(0x0306), 0x0069 },
	{ CCI_REG16(0x0302), 0x0001 },
	{ CCI_REG16(0x0300), 0x0003 },
	{ CCI_REG16(0x030c), 0x0004 },
	{ CCI_REG16(0x030e), 0x003c },
	{ CCI_REG16(0x030a), 0x0001 },
	{ CCI_REG16(0x0308), 0x0008 },
	{ CCI_REG16(0x3008), 0x0000 },
	{ CCI_REG16(0x301c), 0x4396 },
	{ CCI_REG16(0x301e), 0x0000 },
	{ CCI_REG16(0x0344), 0x0418 },
	{ CCI_REG16(0x0346), 0x0408 },
	{ CCI_REG16(0x0348), 0x0e17 },
	{ CCI_REG16(0x034a), 0x09a7 },
	{ CCI_REG16(0x034c), 0x0500 },
	{ CCI_REG16(0x034e), 0x02d0 },
	{ CCI_REG16(0x0408), 0x0000 },
	{ CCI_REG16(0x0900), 0x0112 },
	{ CCI_REG16(0x0380), 0x0001 },
	{ CCI_REG16(0x0382), 0x0001 },
	{ CCI_REG16(0x0384), 0x0003 },
	{ CCI_REG16(0x0386), 0x0001 },
	{ CCI_REG16(0x0400), 0x0001 },
	{ CCI_REG16(0x0404), 0x0020 },
	{ CCI_REG16(0x0342), 0x1400 },
	{ CCI_REG16(0x0340), 0x038f },
	{ CCI_REG16(0x602a), 0x1704 },
	{ CCI_REG16(0x6f12), 0x8011 },
	{ CCI_REG16(0x317a), 0x0045 },
	{ CCI_REG16(0x31a4), 0x0102 },
	{ CCI_REG16(0x36c4), 0xffcd },
	{ CCI_REG16(0x36c6), 0xffcd },
	{ CCI_REG16(0x36c8), 0xffcd },
	{ CCI_REG16(0x36ca), 0xffcd },
	{ CCI_REG16(0x36cc), 0xffcd },
	{ CCI_REG16(0x36ce), 0xffcd },
	{ CCI_REG16(0x36d0), 0xffcd },
	{ CCI_REG16(0x36d2), 0xffcd },
	{ CCI_REG16(0x36d4), 0xffcd },
	{ CCI_REG16(0x36d6), 0xffcd },
	{ CCI_REG16(0x36d8), 0xffcd },
	{ CCI_REG16(0x36da), 0xffcd },
	{ CCI_REG16(0x36dc), 0xffcd },
	{ CCI_REG16(0x36de), 0xffcd },
	{ CCI_REG16(0x36e0), 0xffcd },
	{ CCI_REG16(0x36e2), 0xffcd },
	{ CCI_REG16(0x0202), 0x0386 },
};

static const struct s5k3p8sp_mode s5k3p8sp_supported_modes[] = {
	{
		.width = 4608,
		.height = 3456,
		.hts = 5120,
		.vts = 3643,
		.link_freq_idx = 0,
		.pixel_rate = 560000000ULL,
		.regs = s5k3p8sp_mode_4608x3456_30fps_regs,
		.num_regs = ARRAY_SIZE(s5k3p8sp_mode_4608x3456_30fps_regs),
	},
	{
		.width = 2304,
		.height = 1728,
		.hts = 5120,
		.vts = 3643,
		.link_freq_idx = 1,
		.pixel_rate = 560000000ULL,
		.regs = s5k3p8sp_mode_2304x1728_30fps_regs,
		.num_regs = ARRAY_SIZE(s5k3p8sp_mode_2304x1728_30fps_regs),
	},
	{
		.width = 1280,
		.height = 720,
		.hts = 5120,
		.vts = 911,
		.link_freq_idx = 2,
		.pixel_rate = 560000000ULL,
		.regs = s5k3p8sp_mode_1280x720_120fps_regs,
		.num_regs = ARRAY_SIZE(s5k3p8sp_mode_1280x720_120fps_regs),
	},
};

static int s5k3p8sp_set_ctrl(struct v4l2_ctrl *ctrl)
{
	struct s5k3p8sp *sensor = container_of(ctrl->handler, struct s5k3p8sp, ctrl_handler);
	const struct s5k3p8sp_mode *mode = sensor->mode;
	s64 exposure_max;
	int ret = 0;

	if (ctrl->id == V4L2_CID_VBLANK) {
		exposure_max = mode->height + ctrl->val - S5K3P8SP_EXPOSURE_MARGIN;
		__v4l2_ctrl_modify_range(sensor->exposure, S5K3P8SP_EXPOSURE_MIN,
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
		ret = cci_write(sensor->regmap, S5K3P8SP_REG_AGAIN, ctrl->val, NULL);
		break;
	case V4L2_CID_EXPOSURE:
		ret = cci_write(sensor->regmap, S5K3P8SP_REG_EXPOSURE, ctrl->val, NULL);
		break;
	case V4L2_CID_VBLANK:
		ret = cci_write(sensor->regmap, S5K3P8SP_REG_VTS, ctrl->val + mode->height, NULL);
		break;
	case V4L2_CID_TEST_PATTERN:
		ret = cci_write(sensor->regmap, S5K3P8SP_REG_TEST_PATTERN, ctrl->val, NULL);
		break;
	default:
		ret = -EINVAL;
		break;
	}

	pm_runtime_put_autosuspend(sensor->dev);
	return ret;
}

static const struct v4l2_ctrl_ops s5k3p8sp_ctrl_ops = {
	.s_ctrl = s5k3p8sp_set_ctrl,
};

static int s5k3p8sp_init_controls(struct s5k3p8sp *sensor)
{
	struct v4l2_ctrl_handler *hdlr = &sensor->ctrl_handler;
	const struct s5k3p8sp_mode *mode = sensor->mode;
	struct v4l2_fwnode_device_properties props;
	s64 hblank, vblank, exp_max, exp_def;
	int ret;

	v4l2_ctrl_handler_init(hdlr, 10);

	sensor->link_freq = v4l2_ctrl_new_int_menu(hdlr, &s5k3p8sp_ctrl_ops,
						   V4L2_CID_LINK_FREQ,
						   ARRAY_SIZE(s5k3p8sp_link_freq_menu) - 1,
						   mode->link_freq_idx,
						   s5k3p8sp_link_freq_menu);
	if (sensor->link_freq)
		sensor->link_freq->flags |= V4L2_CTRL_FLAG_READ_ONLY;

	sensor->pixel_rate = v4l2_ctrl_new_std(hdlr, &s5k3p8sp_ctrl_ops,
					       V4L2_CID_PIXEL_RATE,
					       mode->pixel_rate, mode->pixel_rate,
					       1, mode->pixel_rate);
	if (sensor->pixel_rate)
		sensor->pixel_rate->flags |= V4L2_CTRL_FLAG_READ_ONLY;

	hblank = mode->hts - mode->width;
	sensor->hblank = v4l2_ctrl_new_std(hdlr, &s5k3p8sp_ctrl_ops, V4L2_CID_HBLANK,
					   hblank, hblank, 1, hblank);
	if (sensor->hblank)
		sensor->hblank->flags |= V4L2_CTRL_FLAG_READ_ONLY;

	vblank = mode->vts - mode->height;
	sensor->vblank = v4l2_ctrl_new_std(hdlr, &s5k3p8sp_ctrl_ops, V4L2_CID_VBLANK,
					   vblank, S5K3P8SP_VTS_MAX - mode->height, 1, vblank);

	v4l2_ctrl_new_std(hdlr, &s5k3p8sp_ctrl_ops, V4L2_CID_ANALOGUE_GAIN,
			  S5K3P8SP_AGAIN_MIN, S5K3P8SP_AGAIN_MAX, 1, S5K3P8SP_AGAIN_DEFAULT);

	exp_max = mode->vts - S5K3P8SP_EXPOSURE_MARGIN;
	exp_def = min_t(s64, exp_max, max_t(s64, 512, mode->vts / 2));
	sensor->exposure = v4l2_ctrl_new_std(hdlr, &s5k3p8sp_ctrl_ops, V4L2_CID_EXPOSURE,
					     S5K3P8SP_EXPOSURE_MIN, exp_max, 1, exp_def);

	v4l2_ctrl_new_std_menu_items(hdlr, &s5k3p8sp_ctrl_ops, V4L2_CID_TEST_PATTERN,
				     ARRAY_SIZE(s5k3p8sp_test_pattern_menu) - 1, 0, 0,
				     s5k3p8sp_test_pattern_menu);

	ret = v4l2_fwnode_device_parse(sensor->dev, &props);
	if (!ret)
		v4l2_ctrl_new_fwnode_properties(hdlr, &s5k3p8sp_ctrl_ops, &props);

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

static int s5k3p8sp_power_on(struct device *dev)
{
	struct v4l2_subdev *sd = dev_get_drvdata(dev);
	struct s5k3p8sp *sensor = to_s5k3p8sp(sd);
	int ret;

	gpiod_set_value_cansleep(sensor->reset_gpio, 1);
	usleep_range(1000, 2000);

	ret = regulator_bulk_enable(S5K3P8SP_NUM_SUPPLIES, sensor->supplies);
	if (ret)
		return ret;
	usleep_range(2000, 3000);

	ret = clk_set_rate(sensor->mclk, S5K3P8SP_MCLK_FREQ_24MHZ);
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
	regulator_bulk_disable(S5K3P8SP_NUM_SUPPLIES, sensor->supplies);
	return ret;
}

static int s5k3p8sp_power_off(struct device *dev)
{
	struct v4l2_subdev *sd = dev_get_drvdata(dev);
	struct s5k3p8sp *sensor = to_s5k3p8sp(sd);

	gpiod_set_value_cansleep(sensor->reset_gpio, 1);
	clk_disable_unprepare(sensor->mclk);
	regulator_bulk_disable(S5K3P8SP_NUM_SUPPLIES, sensor->supplies);
	return 0;
}

static int s5k3p8sp_enable_streams(struct v4l2_subdev *sd,
				struct v4l2_subdev_state *state, u32 pad,
				u64 streams_mask)
{
	struct s5k3p8sp *sensor = to_s5k3p8sp(sd);
	const struct s5k3p8sp_mode *mode = sensor->mode;
	int ret = 0;

	ret = pm_runtime_resume_and_get(sensor->dev);
	if (ret)
		return ret;

	cci_multi_reg_write(sensor->regmap, s5k3p8sp_init_seg0, ARRAY_SIZE(s5k3p8sp_init_seg0), &ret);
	if (ret)
		goto err_put;
	usleep_range(5000, 7000);
	cci_multi_reg_write(sensor->regmap, s5k3p8sp_init_seg1, ARRAY_SIZE(s5k3p8sp_init_seg1), &ret);
	cci_multi_reg_write(sensor->regmap, mode->regs, mode->num_regs, &ret);
	if (ret)
		goto err_put;

	/* Program VTS before ctrl_handler_setup so long EXPOSURE > default VTS isn't clamped */
	ret = cci_write(sensor->regmap, S5K3P8SP_REG_VTS,
			sensor->vblank->val + mode->height, NULL);
	if (ret)
		goto err_put;

	ret = __v4l2_ctrl_handler_setup(sensor->sd.ctrl_handler);
	if (ret)
		goto err_put;

	cci_write(sensor->regmap, CCI_REG16(0x31a4), 0x0102, &ret);
	cci_write(sensor->regmap, CCI_REG16(0x0100), 0x0100, &ret);
	if (ret)
		goto err_put;

	return 0;

err_put:
	dev_err(sensor->dev, "failed to start streaming: %d\n", ret);
	pm_runtime_put_autosuspend(sensor->dev);
	return ret;
}

static int s5k3p8sp_disable_streams(struct v4l2_subdev *sd,
				 struct v4l2_subdev_state *state, u32 pad,
				 u64 streams_mask)
{
	struct s5k3p8sp *sensor = to_s5k3p8sp(sd);
	int ret = 0;

	cci_write(sensor->regmap, CCI_REG16(0x31a4), 0x0102, &ret);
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

static void s5k3p8sp_fill_fmt(const struct s5k3p8sp_mode *mode,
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

static int s5k3p8sp_set_pad_format(struct v4l2_subdev *sd,
				const struct v4l2_subdev_client_info *ci,
				struct v4l2_subdev_state *state,
				struct v4l2_subdev_format *fmt)
{
	struct s5k3p8sp *sensor = to_s5k3p8sp(sd);
	const struct s5k3p8sp_mode *mode;
	s64 hblank, vblank, exp_max, exp_def;

	if (fmt->which == V4L2_SUBDEV_FORMAT_ACTIVE &&
	    v4l2_subdev_is_streaming(sd))
		return -EBUSY;

	mode = v4l2_find_nearest_size(s5k3p8sp_supported_modes,
				      ARRAY_SIZE(s5k3p8sp_supported_modes),
				      width, height,
				      fmt->format.width, fmt->format.height);

	s5k3p8sp_fill_fmt(mode, &fmt->format);

	if (fmt->which == V4L2_SUBDEV_FORMAT_ACTIVE && sensor->mode != mode) {
		sensor->mode = mode;
		__v4l2_ctrl_s_ctrl(sensor->link_freq, mode->link_freq_idx);
		__v4l2_ctrl_modify_range(sensor->pixel_rate, mode->pixel_rate,
					 mode->pixel_rate, 1, mode->pixel_rate);
		hblank = mode->hts - mode->width;
		__v4l2_ctrl_modify_range(sensor->hblank, hblank, hblank, 1, hblank);
		vblank = mode->vts - mode->height;
		__v4l2_ctrl_modify_range(sensor->vblank, vblank,
					 S5K3P8SP_VTS_MAX - mode->height, 1, vblank);
		__v4l2_ctrl_s_ctrl(sensor->vblank, vblank);
		exp_max = mode->vts - S5K3P8SP_EXPOSURE_MARGIN;
		exp_def = min_t(s64, exp_max, max_t(s64, 512, mode->vts / 2));
		__v4l2_ctrl_modify_range(sensor->exposure, S5K3P8SP_EXPOSURE_MIN,
					 exp_max, 1, exp_def);
		__v4l2_ctrl_s_ctrl(sensor->exposure, exp_def);
	}

	*v4l2_subdev_state_get_format(state, 0) = fmt->format;
	return 0;
}

static int s5k3p8sp_enum_mbus_code(struct v4l2_subdev *sd,
				struct v4l2_subdev_state *state,
				struct v4l2_subdev_mbus_code_enum *code)
{
	if (code->index > 0)
		return -EINVAL;
	code->code = MEDIA_BUS_FMT_SGRBG10_1X10;
	return 0;
}

static int s5k3p8sp_enum_frame_size(struct v4l2_subdev *sd,
				 struct v4l2_subdev_state *state,
				 struct v4l2_subdev_frame_size_enum *fse)
{
	if (fse->index >= ARRAY_SIZE(s5k3p8sp_supported_modes))
		return -EINVAL;
	if (fse->code != MEDIA_BUS_FMT_SGRBG10_1X10)
		return -EINVAL;

	fse->min_width = s5k3p8sp_supported_modes[fse->index].width;
	fse->max_width = fse->min_width;
	fse->min_height = s5k3p8sp_supported_modes[fse->index].height;
	fse->max_height = fse->min_height;
	return 0;
}

static int s5k3p8sp_init_state(struct v4l2_subdev *sd,
			    struct v4l2_subdev_state *state)
{
	struct v4l2_subdev_format fmt = {
		.which = V4L2_SUBDEV_FORMAT_TRY,
		.pad = 0,
		.format = {
			.width = s5k3p8sp_supported_modes[0].width,
			.height = s5k3p8sp_supported_modes[0].height,
		},
	};

	return s5k3p8sp_set_pad_format(sd, NULL, state, &fmt);
}

static const struct v4l2_subdev_video_ops s5k3p8sp_video_ops = {
	.s_stream = v4l2_subdev_s_stream_helper,
};

static const struct v4l2_subdev_pad_ops s5k3p8sp_pad_ops = {
	.set_fmt = s5k3p8sp_set_pad_format,
	.get_fmt = v4l2_subdev_get_fmt,
	.enum_mbus_code = s5k3p8sp_enum_mbus_code,
	.enum_frame_size = s5k3p8sp_enum_frame_size,
	.enable_streams = s5k3p8sp_enable_streams,
	.disable_streams = s5k3p8sp_disable_streams,
};

static const struct v4l2_subdev_ops s5k3p8sp_subdev_ops = {
	.video = &s5k3p8sp_video_ops,
	.pad = &s5k3p8sp_pad_ops,
};

static const struct v4l2_subdev_internal_ops s5k3p8sp_internal_ops = {
	.init_state = s5k3p8sp_init_state,
};

static const struct media_entity_operations s5k3p8sp_entity_ops = {
	.link_validate = v4l2_subdev_link_validate,
};

static int s5k3p8sp_identify_sensor(struct s5k3p8sp *sensor)
{
	u64 val = 0;
	int ret;

	ret = cci_read(sensor->regmap, S5K3P8SP_REG_CHIP_ID, &val, NULL);
	if (ret)
		return dev_err_probe(sensor->dev, ret, "failed to read chip ID\n");

	if (val != S5K3P8SP_CHIP_ID) {
		dev_err(sensor->dev, "chip ID mismatch: expected 0x%04x, got 0x%04llx\n",
			S5K3P8SP_CHIP_ID, val);
		return -ENODEV;
	}

	dev_info(sensor->dev, "detected S5K3P8SP camera sensor (chip ID 0x%04llx)\n", val);
	return 0;
}

static int s5k3p8sp_probe(struct i2c_client *client)
{
	struct s5k3p8sp *sensor;
	unsigned int i;
	int ret;

	sensor = devm_kzalloc(&client->dev, sizeof(*sensor), GFP_KERNEL);
	if (!sensor)
		return -ENOMEM;

	sensor->dev = &client->dev;
	v4l2_i2c_subdev_init(&sensor->sd, client, &s5k3p8sp_subdev_ops);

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

	for (i = 0; i < S5K3P8SP_NUM_SUPPLIES; i++)
		sensor->supplies[i].supply = s5k3p8sp_supply_names[i];

	ret = devm_regulator_bulk_get(sensor->dev, S5K3P8SP_NUM_SUPPLIES,
				      sensor->supplies);
	if (ret)
		return dev_err_probe(sensor->dev, ret, "failed to get regulators\n");



	ret = s5k3p8sp_power_on(sensor->dev);
	if (ret) {
		return ret;
	}

	ret = s5k3p8sp_identify_sensor(sensor);
	if (ret)
		goto err_power_off;

	sensor->mode = &s5k3p8sp_supported_modes[0];
	ret = s5k3p8sp_init_controls(sensor);
	if (ret)
		goto err_power_off;

	sensor->sd.state_lock = sensor->ctrl_handler.lock;
	sensor->sd.internal_ops = &s5k3p8sp_internal_ops;
	sensor->sd.flags |= V4L2_SUBDEV_FL_HAS_DEVNODE;
	sensor->sd.entity.ops = &s5k3p8sp_entity_ops;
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
	s5k3p8sp_power_off(sensor->dev);
	return ret;
}

static void s5k3p8sp_remove(struct i2c_client *client)
{
	struct v4l2_subdev *sd = i2c_get_clientdata(client);
	struct s5k3p8sp *sensor = to_s5k3p8sp(sd);

	v4l2_async_unregister_subdev(sd);
	v4l2_subdev_cleanup(sd);
	media_entity_cleanup(&sd->entity);
	v4l2_ctrl_handler_free(sd->ctrl_handler);
	pm_runtime_disable(sensor->dev);
	if (!pm_runtime_status_suspended(sensor->dev)) {
		s5k3p8sp_power_off(sensor->dev);
		pm_runtime_set_suspended(sensor->dev);
	}
}

static const struct dev_pm_ops s5k3p8sp_pm_ops = {
	SET_RUNTIME_PM_OPS(s5k3p8sp_power_off, s5k3p8sp_power_on, NULL)
};

static const struct of_device_id s5k3p8sp_of_match[] = {
	{ .compatible = "samsung,s5k3p8sp" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, s5k3p8sp_of_match);

static struct i2c_driver s5k3p8sp_i2c_driver = {
	.driver = {
		.name = "s5k3p8sp",
		.pm = &s5k3p8sp_pm_ops,
		.of_match_table = s5k3p8sp_of_match,
	},
	.probe = s5k3p8sp_probe,
	.remove = s5k3p8sp_remove,
};

module_i2c_driver(s5k3p8sp_i2c_driver);

MODULE_DESCRIPTION("Samsung S5K3P8SP 16MP image sensor driver");
MODULE_LICENSE("GPL");
