// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2021, Casey Connolly
 * Copyright David Heidelberg.
 * Qualcomm SPMI haptics driver for the PMI8998 and PM660 PMICs.
 */

#include <dt-bindings/input/qcom,haptics.h>
#include <linux/bitfield.h>
#include <linux/bits.h>
#include <linux/cleanup.h>
#include <linux/errno.h>
#include <linux/input.h>
#include <linux/interrupt.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/ktime.h>
#include <linux/limits.h>
#include <linux/log2.h>
#include <linux/math.h>
#include <linux/minmax.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/pm.h>
#include <linux/property.h>
#include <linux/regmap.h>
#include <linux/types.h>
#include <linux/workqueue.h>

#define HAP_STATUS_1_REG		0x0a
#define  HAP_BUSY_BIT			BIT(1)
#define  SC_FLAG_BIT			BIT(3)
#define  HAP_AUTO_RES_ERROR_BIT		BIT(4)

/* Measured drive period from auto resonance detection (12-bit, LO + HI[7:4]) */
#define HAP_LRA_AUTO_RES_LO_REG		0x0b
#define  HAP_LRA_AUTO_RES_HI_MASK	GENMASK(7, 4)

#define HAP_EN_CTL_REG			0x46
#define  HAP_EN_BIT			BIT(7)

#define HAP_EN_CTL2_REG			0x48
#define  BRAKE_EN_BIT			BIT(0)

#define HAP_EN_CTL3_REG			0x4a
#define  HAP_HBRIDGE_EN_BIT		BIT(7)
#define  HAP_PWM_SIGNAL_EN_BIT		BIT(6)
#define  HAP_ILIM_EN_BIT		BIT(5)
#define  HAP_ILIM_CC_EN_BIT		BIT(4)
#define  HAP_AUTO_RES_RBIAS_EN_BIT	BIT(3)
#define  HAP_DAC_EN_BIT			BIT(2)
#define  HAP_PWM_CTL_EN_BIT		BIT(0)
#define  HAP_EN_CTL3_DEFAULT		(HAP_HBRIDGE_EN_BIT | \
					 HAP_PWM_SIGNAL_EN_BIT | \
					 HAP_ILIM_EN_BIT | \
					 HAP_ILIM_CC_EN_BIT | \
					 HAP_AUTO_RES_RBIAS_EN_BIT | \
					 HAP_DAC_EN_BIT | \
					 HAP_PWM_CTL_EN_BIT)

#define HAP_AUTO_RES_CTRL_REG		0x4b
#define  HAP_SEL_AUTO_RES_PERIOD_BIT	BIT(6)
#define  HAP_AUTO_RES_CNT_ERR_DELTA_MASK GENMASK(5, 4)
#define  HAP_AUTO_RES_CNT_ERR_DELTA_DEF	2
#define  HAP_AUTO_RES_ERR_RECOVERY_BIT	BIT(3)
#define  HAP_AUTO_RES_EN_DLY_MASK	GENMASK(2, 0)
#define  HAP_AUTO_RES_EN_DLY_DEF	4

#define HAP_CFG1_REG			0x4c
#define  HAP_ACT_TYPE_MASK		BIT(0)
#define  HAP_TYPE_LRA			0
#define  HAP_TYPE_ERM			1

#define HAP_CFG2_REG			0x4d
#define  HAP_LRA_RES_TYPE_MASK		BIT(0)
#define  HAP_WAVE_SINE			0
#define  HAP_WAVE_SQUARE		1

#define HAP_SEL_REG			0x4e
#define  HAP_WF_SOURCE_MASK		GENMASK(5, 4)
#define  HAP_PLAY_DIRECT		0

#define HAP_LRA_AUTO_RES_REG		0x4f
#define  LRA_AUTO_RES_MODE_MASK		GENMASK(6, 4)
#define  HAP_AUTO_RES_QWD		2
#define  HAP_AUTO_RES_ZXD_EOP		4
#define  LRA_HIGH_Z_MASK		GENMASK(3, 2)
#define  LRA_HIGH_Z_NONE		0
#define  LRA_HIGH_Z_OPT1		1
#define  LRA_HIGH_Z_OPT2		2
#define  LRA_HIGH_Z_OPT3		3
#define  LRA_RES_CAL_MASK		GENMASK(1, 0)
#define  HAP_RES_CAL_PERIOD_MIN		4
#define  HAP_RES_CAL_PERIOD_MAX		32
/* PM660 auto resonance configuration layout */
#define  PM660_AUTO_RES_MODE_MASK	BIT(7)
#define  PM660_AUTO_RES_ZXD		0
#define  PM660_AUTO_RES_QWD		1
#define  PM660_CAL_DURATION_MASK	GENMASK(6, 5)
#define  PM660_CAL_EOP_EN_BIT		BIT(3)
#define  PM660_LRA_RES_CAL_MASK		GENMASK(2, 0)
#define  PM660_RES_CAL_PERIOD_MAX	256

#define HAP_VMAX_CFG_REG		0x51
#define  HAP_VMAX_OVD_BIT		BIT(6)
#define  HAP_VMAX_MASK			GENMASK(5, 1)

#define HAP_ILIM_CFG_REG		0x52
#define  HAP_ILIM_SEL_MASK		BIT(0)
#define  HAP_ILIM_SEL_800_MA		1

#define HAP_SC_DEB_REG			0x53
#define  HAP_SC_DEB_MASK		GENMASK(2, 0)
/* Debounce of 0, 8, 16 or 32 cycles is encoded as 0 to 3 */
#define  HAP_SC_DEB_8_CYCLES		1

#define HAP_RATE_CFG1_REG		0x54
#define  HAP_RATE_CFG1_MASK		GENMASK(7, 0)
#define  HAP_RATE_CFG2_SHIFT		8

#define HAP_RATE_CFG2_REG		0x55
#define  HAP_RATE_CFG2_MASK		GENMASK(3, 0)

#define HAP_SC_CLR_REG			0x59
#define  SC_CLR_BIT			BIT(0)

#define HAP_ZX_CFG_REG			0x5a
#define  HAP_ZX_DET_DEB_MASK		GENMASK(2, 0)
#define  HAP_ZX_DET_DEB_80US		3

#define HAP_BRAKE_REG			0x5c
#define  HAP_BRAKE_PAT_LEN		4
#define  HAP_BRAKE_PAT_MASK		GENMASK(1, 0)

#define HAP_PLAY_REG			0x70
#define  HAP_PLAY_BIT			BIT(7)

#define HAP_SEC_ACCESS_REG		0xd0
#define  HAP_SEC_ACCESS_UNLOCK		0xa5

#define HAP_TEST2_REG			0xe3
#define  AUTO_RES_EN_BIT		BIT(7)

/*
 * Time needed for the actuator back-EMF to build up before enabling
 * LRA auto-resonance detection (both QWD and ZXD_EOP modes).
 */
#define HAPTICS_BACK_EMF_DELAY_MS	20
#define HAP_AUTO_RES_POLL_MS		20

#define HAP_BUSY_POLL_US		1000
#define HAP_BUSY_TIMEOUT_US		100000

#define HAP_RATE_VAR_PCT_DEFAULT	25

#define HAP_VMAX_MIN_MV			116
#define HAP_VMAX_MAX_MV			3596

#define HAP_PLAY_RATE_MAX_US		20475
#define HAP_PLAY_RATE_DEFAULT_US	5715
#define HAP_RATE_CFG_STEP_US		5

#define SC_MAX_COUNT			5
#define SC_COUNT_RST_DELAY_US		1000000

struct pmi8998_haptics;

struct pmi8998_haptics_data {
	u16 auto_res_en_reg;
	u16 res_cal_period_max;
	bool hw_auto_res;
	int (*init_chip)(struct pmi8998_haptics *haptics);
	int (*config_auto_res)(struct pmi8998_haptics *haptics);
};

struct pmi8998_haptics {
	struct device *dev;
	struct input_dev *input_dev;
	const struct pmi8998_haptics_data *data;
	struct regmap *regmap;
	struct work_struct work;
	struct delayed_work auto_res_work;
	u32 base;

	ktime_t last_sc_time;
	u8 sc_count;
	bool perm_disable;

	u16 magnitude;
	u32 vmax;
	u32 vmax_limit;
	u8 act_type;
	u32 play_rate_us;
	u8 auto_res_mode;
	u16 res_cal_period;
	u8 wave_shape;
	u8 lra_high_z;
	bool brake_en;
	u8 brake_pat[HAP_BRAKE_PAT_LEN];

	u16 rate_cfg;
	u16 rate_min_limit;
	u16 rate_max_limit;
	u8 rate_var_pct_min;
	u8 rate_var_pct_max;
	bool auto_res_enabled;
	unsigned long auto_res_ready;
	bool hw_enabled;

	/* Serialises hardware access across playback, auto-res, and fault IRQ */
	struct mutex play_lock;
};

static int pmi8998_haptics_write_test2(struct pmi8998_haptics *haptics,
				       u8 mask, u8 val)
{
	unsigned int reg_val, new_val;
	int err;

	err = regmap_read(haptics->regmap, haptics->base + HAP_TEST2_REG,
			  &reg_val);
	if (err)
		return err;

	new_val = (reg_val & ~mask) | (val & mask);
	if (new_val == reg_val)
		return 0;

	err = regmap_write(haptics->regmap, haptics->base + HAP_SEC_ACCESS_REG,
			   HAP_SEC_ACCESS_UNLOCK);
	if (err)
		return err;

	err = regmap_write(haptics->regmap, haptics->base + HAP_TEST2_REG,
			   new_val);
	if (err)
		return err;

	return 0;
}

static int pmi8998_haptics_wait_idle(struct pmi8998_haptics *haptics)
{
	unsigned int status;

	return regmap_read_poll_timeout(haptics->regmap,
					haptics->base + HAP_STATUS_1_REG,
					status, !(status & HAP_BUSY_BIT),
					HAP_BUSY_POLL_US, HAP_BUSY_TIMEOUT_US);
}

static int pmi8998_haptics_write_vmax(struct pmi8998_haptics *haptics,
				      u32 vmax_mv)
{
	u8 val;
	int err;

	vmax_mv = clamp_t(u32, vmax_mv, HAP_VMAX_MIN_MV, haptics->vmax_limit);
	dev_dbg(haptics->dev, "Setting vmax to %u mV\n", vmax_mv);

	val = FIELD_PREP(HAP_VMAX_MASK,
			 DIV_ROUND_CLOSEST(vmax_mv, HAP_VMAX_MIN_MV));
	err = regmap_update_bits(haptics->regmap,
				 haptics->base + HAP_VMAX_CFG_REG,
				 HAP_VMAX_MASK | HAP_VMAX_OVD_BIT, val);
	if (err)
		return err;

	haptics->vmax = vmax_mv;
	return 0;
}

static int pmi8998_haptics_write_play_rate(struct pmi8998_haptics *haptics,
					   u16 play_rate)
{
	u8 val[2] = {
		FIELD_PREP(HAP_RATE_CFG1_MASK, play_rate),
		FIELD_PREP(HAP_RATE_CFG2_MASK,
			   play_rate >> HAP_RATE_CFG2_SHIFT),
	};
	int err;

	dev_dbg(haptics->dev, "Setting play rate code to 0x%x\n", play_rate);

	err = regmap_bulk_write(haptics->regmap,
				haptics->base + HAP_RATE_CFG1_REG,
				val, sizeof(val));
	if (err)
		return err;

	haptics->rate_cfg = play_rate;
	return 0;
}

static int pmi8998_haptics_set_auto_res(struct pmi8998_haptics *haptics,
					bool enable)
{
	u8 val = enable ? AUTO_RES_EN_BIT : 0;
	int err;

	if (haptics->data->auto_res_en_reg == HAP_TEST2_REG)
		err = pmi8998_haptics_write_test2(haptics, AUTO_RES_EN_BIT,
						  val);
	else
		err = regmap_update_bits(haptics->regmap,
					 haptics->base +
					 haptics->data->auto_res_en_reg,
					 AUTO_RES_EN_BIT, val);
	if (err)
		return err;

	if (enable)
		haptics->auto_res_ready =
			jiffies + msecs_to_jiffies(HAP_AUTO_RES_POLL_MS);
	haptics->auto_res_enabled = enable;
	return 0;
}

static void pmi8998_haptics_disable_auto_res(struct pmi8998_haptics *haptics)
{
	u16 nominal_rate = haptics->play_rate_us / HAP_RATE_CFG_STEP_US;

	pmi8998_haptics_set_auto_res(haptics, false);

	if (haptics->rate_cfg != nominal_rate)
		pmi8998_haptics_write_play_rate(haptics, nominal_rate);
}

/*
 * Follow the resonance of the LRA while it is driven by reading back the
 * measured drive period. If the measurement fails or drifts outside the
 * accepted bounds, disable auto resonance and fall back to the nominal period.
 */
static void pmi8998_haptics_update_rate(struct pmi8998_haptics *haptics)
{
	unsigned int status;
	u8 buf[2];
	u16 rate;
	int err;

	if (!haptics->auto_res_enabled)
		return;

	err = regmap_bulk_read(haptics->regmap,
			       haptics->base + HAP_LRA_AUTO_RES_LO_REG,
			       buf, sizeof(buf));
	if (err) {
		dev_err(haptics->dev, "Failed to read auto-res period: %d\n",
			err);
		return;
	}

	rate = (FIELD_GET(HAP_LRA_AUTO_RES_HI_MASK, buf[1]) << 8) | buf[0];

	err = regmap_read(haptics->regmap, haptics->base + HAP_STATUS_1_REG,
			  &status);
	if (err) {
		dev_err(haptics->dev, "Failed to read status register: %d\n",
			err);
		return;
	}

	if (status & HAP_AUTO_RES_ERROR_BIT) {
		dev_dbg(haptics->dev, "Auto resonance error, disabling\n");
		pmi8998_haptics_disable_auto_res(haptics);
		return;
	}

	if (rate <= haptics->rate_min_limit ||
	    rate >= haptics->rate_max_limit) {
		dev_dbg(haptics->dev,
			"Measured drive period 0x%x out of range [0x%x, 0x%x], disabling auto resonance\n",
			rate, haptics->rate_min_limit, haptics->rate_max_limit);
		pmi8998_haptics_disable_auto_res(haptics);
		return;
	}

	if (rate == haptics->rate_cfg)
		return;

	dev_dbg(haptics->dev, "Updating drive period from 0x%x to 0x%x\n",
		haptics->rate_cfg, rate);

	err = pmi8998_haptics_write_play_rate(haptics, rate);
	if (err)
		dev_err(haptics->dev, "Failed to update drive period: %d\n",
			err);
}

static void pmi8998_haptics_auto_res_work(struct work_struct *work)
{
	struct pmi8998_haptics *haptics = container_of(to_delayed_work(work),
						       struct pmi8998_haptics,
						       auto_res_work);
	unsigned long delay = msecs_to_jiffies(HAP_AUTO_RES_POLL_MS);

	guard(mutex)(&haptics->play_lock);

	if (!haptics->hw_enabled || time_before(jiffies, haptics->auto_res_ready))
		return;

	if (!haptics->auto_res_enabled) {
		if (pmi8998_haptics_set_auto_res(haptics, true))
			return;
		if (haptics->data->hw_auto_res) {
			cancel_delayed_work(&haptics->auto_res_work);
			return;
		}
	} else {
		if (haptics->data->hw_auto_res)
			return;
		pmi8998_haptics_update_rate(haptics);
		if (!haptics->auto_res_enabled)
			return;
	}

	haptics->auto_res_ready = jiffies + delay;
	mod_delayed_work(system_percpu_wq, &haptics->auto_res_work, delay);
}

static int pmi8998_haptics_write_brake(struct pmi8998_haptics *haptics)
{
	u8 val = 0;
	int err;

	err = regmap_update_bits(haptics->regmap,
				 haptics->base + HAP_EN_CTL2_REG,
				 BRAKE_EN_BIT,
				 haptics->brake_en ? BRAKE_EN_BIT : 0);
	if (err)
		return err;

	if (!haptics->brake_en)
		return 0;

	for (int i = HAP_BRAKE_PAT_LEN - 1; i >= 0; i--)
		val |= FIELD_PREP(HAP_BRAKE_PAT_MASK, haptics->brake_pat[i]) <<
		       (i * 2);

	err = regmap_write(haptics->regmap, haptics->base + HAP_BRAKE_REG, val);
	if (err)
		return err;

	return 0;
}

static int pmi8998_haptics_config_auto_res(struct pmi8998_haptics *haptics)
{
	u8 mode, val, mask;

	mode = haptics->auto_res_mode == QCOM_LRA_AUTO_RES_MODE_QWD ?
	       HAP_AUTO_RES_QWD : HAP_AUTO_RES_ZXD_EOP;

	val = FIELD_PREP(LRA_RES_CAL_MASK,
			 ilog2(haptics->res_cal_period / HAP_RES_CAL_PERIOD_MIN)) |
	      FIELD_PREP(LRA_AUTO_RES_MODE_MASK, mode) |
	      FIELD_PREP(LRA_HIGH_Z_MASK, haptics->lra_high_z);

	mask = LRA_AUTO_RES_MODE_MASK | LRA_HIGH_Z_MASK | LRA_RES_CAL_MASK;

	return regmap_update_bits(haptics->regmap,
				  haptics->base + HAP_LRA_AUTO_RES_REG,
				  mask, val);
}

static int pm660_haptics_init_chip(struct pmi8998_haptics *haptics)
{
	int err;

	err = regmap_write(haptics->regmap, haptics->base + HAP_EN_CTL3_REG,
			   HAP_EN_CTL3_DEFAULT);
	if (err)
		return err;

	err = regmap_update_bits(haptics->regmap,
				 haptics->base + HAP_ZX_CFG_REG,
				 HAP_ZX_DET_DEB_MASK, HAP_ZX_DET_DEB_80US);
	if (err)
		return err;

	return 0;
}

static int pm660_haptics_config_auto_res(struct pmi8998_haptics *haptics)
{
	u8 val, mask;
	int err;

	if (haptics->auto_res_mode == QCOM_LRA_AUTO_RES_MODE_QWD) {
		val = FIELD_PREP(PM660_AUTO_RES_MODE_MASK, PM660_AUTO_RES_QWD) |
		      FIELD_PREP(PM660_CAL_DURATION_MASK, haptics->lra_high_z);
	} else {
		u8 cal_period = ilog2(haptics->res_cal_period /
				      HAP_RES_CAL_PERIOD_MIN) + 1;

		val = FIELD_PREP(PM660_AUTO_RES_MODE_MASK, PM660_AUTO_RES_ZXD) |
		      FIELD_PREP(PM660_CAL_DURATION_MASK, haptics->lra_high_z) |
		      PM660_CAL_EOP_EN_BIT |
		      FIELD_PREP(PM660_LRA_RES_CAL_MASK, cal_period);
	}

	mask = PM660_AUTO_RES_MODE_MASK | PM660_CAL_DURATION_MASK |
	       PM660_CAL_EOP_EN_BIT | PM660_LRA_RES_CAL_MASK;

	err = regmap_update_bits(haptics->regmap,
				 haptics->base + HAP_LRA_AUTO_RES_REG,
				 mask, val);
	if (err)
		return err;

	val = HAP_SEL_AUTO_RES_PERIOD_BIT |
	      FIELD_PREP(HAP_AUTO_RES_CNT_ERR_DELTA_MASK,
			 HAP_AUTO_RES_CNT_ERR_DELTA_DEF) |
	      HAP_AUTO_RES_ERR_RECOVERY_BIT |
	      FIELD_PREP(HAP_AUTO_RES_EN_DLY_MASK, HAP_AUTO_RES_EN_DLY_DEF);

	err = regmap_write(haptics->regmap,
			   haptics->base + HAP_AUTO_RES_CTRL_REG, val);
	if (err)
		return err;

	return 0;
}

static int pmi8998_haptics_init(struct pmi8998_haptics *haptics)
{
	u16 play_rate;
	int err;

	err = regmap_update_bits(haptics->regmap, haptics->base + HAP_CFG1_REG,
				 HAP_ACT_TYPE_MASK, haptics->act_type);
	if (err)
		return err;

	if (haptics->data->init_chip) {
		err = haptics->data->init_chip(haptics);
		if (err)
			return err;
	}

	if (haptics->act_type == HAP_TYPE_LRA) {
		err = haptics->data->config_auto_res(haptics);
		if (err)
			return err;
	} else {
		err = regmap_write(haptics->regmap,
				   haptics->base + HAP_LRA_AUTO_RES_REG, 0);
		if (err)
			return err;

		err = pmi8998_haptics_set_auto_res(haptics, false);
		if (err)
			return err;
	}

	err = regmap_update_bits(haptics->regmap, haptics->base + HAP_SEL_REG,
				 HAP_WF_SOURCE_MASK,
				 FIELD_PREP(HAP_WF_SOURCE_MASK,
					    HAP_PLAY_DIRECT));
	if (err)
		return err;

	err = pmi8998_haptics_write_vmax(haptics, haptics->vmax_limit);
	if (err)
		return err;

	err = regmap_update_bits(haptics->regmap,
				 haptics->base + HAP_ILIM_CFG_REG,
				 HAP_ILIM_SEL_MASK, HAP_ILIM_SEL_800_MA);
	if (err)
		return err;

	/*
	 * Debounce short-circuit detection for 8 cycles, the value the
	 * vendor driver uses on SDM845 boards. A longer debounce delays
	 * detection of a shorted actuator.
	 */
	err = regmap_update_bits(haptics->regmap,
				 haptics->base + HAP_SC_DEB_REG,
				 HAP_SC_DEB_MASK, HAP_SC_DEB_8_CYCLES);
	if (err)
		return err;

	if (haptics->act_type == HAP_TYPE_LRA) {
		err = regmap_update_bits(haptics->regmap,
					 haptics->base + HAP_CFG2_REG,
					 HAP_LRA_RES_TYPE_MASK,
					 haptics->wave_shape);
		if (err)
			return err;
	}

	play_rate = haptics->play_rate_us / HAP_RATE_CFG_STEP_US;
	err = pmi8998_haptics_write_play_rate(haptics, play_rate);
	if (err)
		return err;

	if (haptics->act_type == HAP_TYPE_LRA) {
		haptics->rate_min_limit =
			(play_rate * (100 - haptics->rate_var_pct_min)) / 100;
		haptics->rate_max_limit =
			(play_rate * (100 + haptics->rate_var_pct_max)) / 100;
	}

	err = pmi8998_haptics_write_brake(haptics);
	if (err)
		return err;

	return 0;
}

static int pmi8998_haptics_stop_locked(struct pmi8998_haptics *haptics)
{
	int error = 0;
	int err;

	lockdep_assert_held(&haptics->play_lock);

	cancel_delayed_work(&haptics->auto_res_work);

	if (!haptics->hw_enabled) {
		haptics->auto_res_enabled = false;
		return 0;
	}

	if (!haptics->data->hw_auto_res && haptics->auto_res_enabled &&
	    time_after_eq(jiffies, haptics->auto_res_ready))
		pmi8998_haptics_update_rate(haptics);

	err = regmap_write(haptics->regmap, haptics->base + HAP_PLAY_REG, 0);
	if (err) {
		dev_err(haptics->dev, "Failed to stop playback: %d\n", err);
		error = err;
	} else if (!haptics->perm_disable) {
		/*
		 * Wait for active braking and the current waveform cycle to
		 * finish before cutting power to the H-bridge.
		 */
		if (pmi8998_haptics_wait_idle(haptics))
			dev_dbg(haptics->dev,
				"Timed out waiting for haptics idle, forcing disable\n");
	}

	/*
	 * Disable the module even when stopping playback failed so the
	 * actuator is not left running.
	 */
	err = regmap_write(haptics->regmap, haptics->base + HAP_EN_CTL_REG, 0);
	if (err) {
		dev_err(haptics->dev, "Failed to disable module: %d\n", err);
		if (!error)
			error = err;
	} else {
		haptics->hw_enabled = false;
	}

	haptics->auto_res_enabled = false;

	return error;
}

static int pmi8998_haptics_start_locked(struct pmi8998_haptics *haptics,
					u32 vmax_mv)
{
	int err;

	lockdep_assert_held(&haptics->play_lock);

	cancel_delayed_work(&haptics->auto_res_work);

	err = pmi8998_haptics_write_vmax(haptics, vmax_mv);
	if (err) {
		dev_err(haptics->dev, "Failed to set vmax: %d\n", err);
		goto err_stop;
	}

	if (haptics->act_type == HAP_TYPE_LRA) {
		err = pmi8998_haptics_set_auto_res(haptics, false);
		if (err) {
			dev_err(haptics->dev, "Failed to disable auto_res: %d\n",
				err);
			goto err_stop;
		}
	}

	err = regmap_write(haptics->regmap, haptics->base + HAP_EN_CTL_REG,
			   HAP_EN_BIT);
	if (err) {
		dev_err(haptics->dev, "Failed to enable module: %d\n", err);
		goto err_stop;
	}
	haptics->hw_enabled = true;

	err = regmap_write(haptics->regmap, haptics->base + HAP_PLAY_REG,
			   HAP_PLAY_BIT);
	if (err) {
		dev_err(haptics->dev, "Failed to start playback: %d\n", err);
		goto err_stop;
	}

	if (haptics->act_type == HAP_TYPE_LRA) {
		unsigned long delay =
			msecs_to_jiffies(HAPTICS_BACK_EMF_DELAY_MS);

		/*
		 * Defer enabling auto resonance until the actuator has
		 * vibrated long enough for back-EMF to build up. Enabling
		 * it immediately can cause auto-resonance errors and stall
		 * HAP_BUSY on short or low-voltage pulses.
		 */
		haptics->auto_res_ready = jiffies + delay;
		mod_delayed_work(system_percpu_wq, &haptics->auto_res_work,
				 delay);
	}

	return 0;

err_stop:
	haptics->auto_res_enabled = false;
	pmi8998_haptics_stop_locked(haptics);
	return err;
}

/*
 * Raised by the short-circuit detector. Clear the fault flag so transient
 * shorts can recover, and permanently shut the module down if faults persist
 * within a one-second window.
 */
static irqreturn_t pmi8998_haptics_sc_irq_handler(int irq, void *data)
{
	struct pmi8998_haptics *haptics = data;
	unsigned int val;
	s64 sc_delta_time_us;
	ktime_t now;
	int err;

	guard(mutex)(&haptics->play_lock);

	if (haptics->perm_disable)
		return IRQ_HANDLED;

	err = regmap_read(haptics->regmap, haptics->base + HAP_STATUS_1_REG,
			  &val);
	if (err) {
		dev_err(haptics->dev, "Failed to read status register: %d\n",
			err);
		return IRQ_HANDLED;
	}

	if (!(val & SC_FLAG_BIT))
		return IRQ_HANDLED;

	now = ktime_get();
	sc_delta_time_us = ktime_us_delta(now, haptics->last_sc_time);
	haptics->last_sc_time = now;

	if (!haptics->sc_count || sc_delta_time_us > SC_COUNT_RST_DELAY_US)
		haptics->sc_count = 1;
	else
		haptics->sc_count++;

	err = regmap_write(haptics->regmap, haptics->base + HAP_SC_CLR_REG,
			   SC_CLR_BIT);
	if (err)
		dev_err(haptics->dev, "Failed to clear short-circuit flag: %d\n",
			err);

	if (haptics->sc_count >= SC_MAX_COUNT) {
		dev_crit(haptics->dev,
			 "Short circuit persists, disabling haptics\n");
		haptics->perm_disable = true;
		haptics->auto_res_enabled = false;
		haptics->hw_enabled = true;
		err = pmi8998_haptics_stop_locked(haptics);
		if (err)
			dev_err(haptics->dev, "Failed to disable haptics: %d\n",
				err);
	}

	return IRQ_HANDLED;
}

static void pmi8998_haptics_work(struct work_struct *work)
{
	struct pmi8998_haptics *haptics = container_of(work,
						       struct pmi8998_haptics,
						       work);
	u16 magnitude = READ_ONCE(haptics->magnitude);
	u32 vmax;
	int err;

	guard(mutex)(&haptics->play_lock);

	if (!magnitude) {
		pmi8998_haptics_stop_locked(haptics);
		return;
	}

	if (haptics->perm_disable)
		return;

	vmax = HAP_VMAX_MIN_MV +
	       mult_frac(haptics->vmax_limit - HAP_VMAX_MIN_MV,
			 magnitude, U16_MAX);

	if (haptics->hw_enabled) {
		if (vmax == haptics->vmax)
			return;

		err = pmi8998_haptics_write_vmax(haptics, vmax);
		if (err)
			dev_err(haptics->dev, "Failed to update vmax: %d\n",
				err);
		return;
	}

	pmi8998_haptics_start_locked(haptics, vmax);
}

static int pmi8998_haptics_play_effect(struct input_dev *dev, void *data,
				       struct ff_effect *effect)
{
	struct pmi8998_haptics *haptics = input_get_drvdata(dev);
	u16 magnitude;

	magnitude = max_t(u32, effect->u.rumble.strong_magnitude,
			  effect->u.rumble.weak_magnitude / 2);

	WRITE_ONCE(haptics->magnitude, magnitude);
	schedule_work(&haptics->work);

	return 0;
}

static void pmi8998_haptics_stop(struct pmi8998_haptics *haptics)
{
	cancel_work_sync(&haptics->work);
	cancel_delayed_work_sync(&haptics->auto_res_work);

	guard(mutex)(&haptics->play_lock);
	pmi8998_haptics_stop_locked(haptics);
}

static void pmi8998_haptics_close(struct input_dev *dev)
{
	struct pmi8998_haptics *haptics = input_get_drvdata(dev);

	pmi8998_haptics_stop(haptics);
}

static void pmi8998_haptics_teardown(void *data)
{
	struct pmi8998_haptics *haptics = data;

	pmi8998_haptics_stop(haptics);
}

static int pmi8998_haptics_read_play_rate(struct device *dev, const char *prop,
					  u32 *rate_us, bool required)
{
	int err;

	err = device_property_read_u32(dev, prop, rate_us);
	if (err) {
		if (!required && err == -EINVAL)
			return 0;
		return dev_err_probe(dev, err, "Failed to read %s\n", prop);
	}

	if (*rate_us < HAP_RATE_CFG_STEP_US ||
	    *rate_us > HAP_PLAY_RATE_MAX_US ||
	    *rate_us % HAP_RATE_CFG_STEP_US)
		return dev_err_probe(dev, -EINVAL, "%s out of range\n", prop);

	return 0;
}

static int pmi8998_haptics_read_var_pct(struct device *dev, const char *prop,
					u8 *var_pct)
{
	u32 val;
	int err;

	*var_pct = HAP_RATE_VAR_PCT_DEFAULT;

	err = device_property_read_u32(dev, prop, &val);
	if (err == -EINVAL)
		return 0;
	if (err)
		return dev_err_probe(dev, err, "Failed to read %s\n", prop);

	if (val == 0 || val >= 100)
		return dev_err_probe(dev, -EINVAL, "Invalid %s\n", prop);

	*var_pct = val;
	return 0;
}

static int pmi8998_haptics_parse_lra_dt(struct pmi8998_haptics *haptics)
{
	struct device *dev = haptics->dev;
	u32 auto_res_mode, cal_period, wave_shape, lra_high_z;
	int err;

	err = pmi8998_haptics_read_play_rate(dev, "qcom,lra-period-us",
					     &haptics->play_rate_us, true);
	if (err)
		return err;

	err = device_property_read_u32(dev, "qcom,lra-auto-res-mode",
				       &auto_res_mode);
	if (err)
		return dev_err_probe(dev, err,
				     "Failed to read qcom,lra-auto-res-mode\n");

	switch (auto_res_mode) {
	case QCOM_LRA_AUTO_RES_MODE_QWD:
	case QCOM_LRA_AUTO_RES_MODE_ZXD_EOP:
		haptics->auto_res_mode = auto_res_mode;
		break;
	default:
		return dev_err_probe(dev, -EINVAL,
				     "Invalid qcom,lra-auto-res-mode\n");
	}

	err = device_property_read_u32(dev, "qcom,lra-res-cal-period",
				       &cal_period);
	if (err)
		return dev_err_probe(dev, err,
				     "Failed to read qcom,lra-res-cal-period\n");

	if (cal_period < HAP_RES_CAL_PERIOD_MIN ||
	    cal_period > haptics->data->res_cal_period_max ||
	    !is_power_of_2(cal_period))
		return dev_err_probe(dev, -EINVAL,
				     "qcom,lra-res-cal-period out of range\n");

	haptics->res_cal_period = cal_period;

	err = device_property_read_u32(dev, "qcom,wave-shape", &wave_shape);
	if (err)
		return dev_err_probe(dev, err,
				     "Failed to read qcom,wave-shape\n");

	switch (wave_shape) {
	case QCOM_HAPTICS_WAVE_SHAPE_SINE:
		haptics->wave_shape = HAP_WAVE_SINE;
		break;
	case QCOM_HAPTICS_WAVE_SHAPE_SQUARE:
		haptics->wave_shape = HAP_WAVE_SQUARE;
		break;
	default:
		return dev_err_probe(dev, -EINVAL,
				     "Invalid qcom,wave-shape\n");
	}

	err = device_property_read_u32(dev, "qcom,lra-high-z", &lra_high_z);
	if (err)
		return dev_err_probe(dev, err,
				     "Failed to read qcom,lra-high-z\n");

	switch (lra_high_z) {
	case QCOM_HAPTICS_LRA_HIGH_Z_NONE:
		haptics->lra_high_z = LRA_HIGH_Z_NONE;
		break;
	case QCOM_HAPTICS_LRA_HIGH_Z_OPT1:
		haptics->lra_high_z = LRA_HIGH_Z_OPT1;
		break;
	case QCOM_HAPTICS_LRA_HIGH_Z_OPT2:
		haptics->lra_high_z = LRA_HIGH_Z_OPT2;
		break;
	case QCOM_HAPTICS_LRA_HIGH_Z_OPT3:
		haptics->lra_high_z = LRA_HIGH_Z_OPT3;
		break;
	default:
		return dev_err_probe(dev, -EINVAL,
				     "Invalid qcom,lra-high-z\n");
	}

	err = pmi8998_haptics_read_var_pct(dev,
					   "qcom,drive-period-min-variation-percent",
					   &haptics->rate_var_pct_min);
	if (err)
		return err;

	err = pmi8998_haptics_read_var_pct(dev,
					   "qcom,drive-period-max-variation-percent",
					   &haptics->rate_var_pct_max);
	if (err)
		return err;

	return 0;
}

static int pmi8998_haptics_parse_dt(struct pmi8998_haptics *haptics)
{
	struct device *dev = haptics->dev;
	u32 act_type = QCOM_HAPTICS_ACTUATOR_LRA;
	u32 brake_pat[HAP_BRAKE_PAT_LEN];
	u32 vmax_uv;
	int err;

	err = device_property_read_u32(dev, "reg", &haptics->base);
	if (err)
		return dev_err_probe(dev, err, "Failed to read reg\n");

	err = device_property_read_u32(dev, "qcom,actuator-type", &act_type);
	if (err && err != -EINVAL)
		return dev_err_probe(dev, err,
				     "Failed to read qcom,actuator-type\n");

	switch (act_type) {
	case QCOM_HAPTICS_ACTUATOR_LRA:
		haptics->act_type = HAP_TYPE_LRA;
		err = pmi8998_haptics_parse_lra_dt(haptics);
		if (err)
			return err;
		break;
	case QCOM_HAPTICS_ACTUATOR_ERM:
		haptics->act_type = HAP_TYPE_ERM;
		haptics->play_rate_us = HAP_PLAY_RATE_DEFAULT_US;
		err = pmi8998_haptics_read_play_rate(dev, "qcom,play-rate-us",
						     &haptics->play_rate_us,
						     false);
		if (err)
			return err;
		break;
	default:
		return dev_err_probe(dev, -EINVAL,
				     "Invalid qcom,actuator-type\n");
	}

	err = device_property_read_u32(dev, "qcom,vmax-microvolt", &vmax_uv);
	if (err)
		return dev_err_probe(dev, err,
				     "Failed to read qcom,vmax-microvolt\n");

	haptics->vmax_limit = vmax_uv / 1000;
	if (vmax_uv % (HAP_VMAX_MIN_MV * 1000) ||
	    haptics->vmax_limit < HAP_VMAX_MIN_MV ||
	    haptics->vmax_limit > HAP_VMAX_MAX_MV)
		return dev_err_probe(dev, -EINVAL,
				     "qcom,vmax-microvolt out of range\n");

	err = device_property_read_u32_array(dev, "qcom,brake-pattern",
					     brake_pat, HAP_BRAKE_PAT_LEN);
	if (!err) {
		for (int i = 0; i < HAP_BRAKE_PAT_LEN; i++) {
			if (brake_pat[i] > HAP_BRAKE_PAT_MASK)
				return dev_err_probe(dev, -EINVAL,
						     "Invalid qcom,brake-pattern\n");

			haptics->brake_pat[i] = brake_pat[i];
		}

		haptics->brake_en = true;
	} else if (err != -EINVAL) {
		return dev_err_probe(dev, err,
				     "Failed to read qcom,brake-pattern\n");
	}

	return 0;
}

static int pmi8998_haptics_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct pmi8998_haptics *haptics;
	struct input_dev *input_dev;
	int irq, err;

	haptics = devm_kzalloc_obj(dev, *haptics);
	if (!haptics)
		return -ENOMEM;

	haptics->dev = dev;
	haptics->data = device_get_match_data(dev);
	if (!haptics->data)
		return -EINVAL;

	haptics->regmap = dev_get_regmap(dev->parent, NULL);
	if (!haptics->regmap)
		return dev_err_probe(dev, -ENODEV,
				     "Failed to get parent regmap\n");

	err = pmi8998_haptics_parse_dt(haptics);
	if (err)
		return err;

	irq = platform_get_irq_byname(pdev, "short");
	if (irq < 0)
		return irq;

	err = devm_mutex_init(dev, &haptics->play_lock);
	if (err)
		return err;

	INIT_WORK(&haptics->work, pmi8998_haptics_work);
	INIT_DELAYED_WORK(&haptics->auto_res_work,
			  pmi8998_haptics_auto_res_work);
	/*
	 * input_close_device() skips ->close() when the input device is
	 * inhibited, even though evdev_cleanup() still flushes active FF
	 * effects and schedules haptics->work. Ensure works are cancelled
	 * after input unregistration and before play_lock/haptics are freed.
	 */
	err = devm_add_action_or_reset(dev, pmi8998_haptics_teardown, haptics);
	if (err)
		return err;
	platform_set_drvdata(pdev, haptics);

	err = pmi8998_haptics_init(haptics);
	if (err)
		return dev_err_probe(dev, err, "Failed to initialise haptics\n");

	err = devm_request_threaded_irq(dev, irq, NULL,
					pmi8998_haptics_sc_irq_handler,
					IRQF_ONESHOT, "haptics_sc_irq",
					haptics);
	if (err)
		return dev_err_probe(dev, err,
				     "Failed to request short-circuit IRQ\n");

	input_dev = devm_input_allocate_device(dev);
	if (!input_dev)
		return -ENOMEM;

	haptics->input_dev = input_dev;
	input_dev->name = "pmi8998_haptics";
	input_dev->id.bustype = BUS_HOST;
	input_dev->close = pmi8998_haptics_close;
	input_set_drvdata(input_dev, haptics);
	input_set_capability(input_dev, EV_FF, FF_RUMBLE);

	err = input_ff_create_memless(input_dev, NULL,
				      pmi8998_haptics_play_effect);
	if (err)
		return dev_err_probe(dev, err, "Failed to create FF device\n");

	err = input_register_device(input_dev);
	if (err)
		return dev_err_probe(dev, err,
				     "Failed to register input device\n");

	return 0;
}

static int pmi8998_haptics_suspend(struct device *dev)
{
	struct pmi8998_haptics *haptics = dev_get_drvdata(dev);
	int err;

	guard(mutex)(&haptics->input_dev->mutex);

	disable_work_sync(&haptics->work);
	disable_delayed_work_sync(&haptics->auto_res_work);

	scoped_guard(mutex, &haptics->play_lock)
		err = pmi8998_haptics_stop_locked(haptics);
	if (err)
		dev_err(dev, "Failed to stop haptics for suspend: %d\n", err);

	return 0;
}

static int pmi8998_haptics_resume(struct device *dev)
{
	struct pmi8998_haptics *haptics = dev_get_drvdata(dev);

	guard(mutex)(&haptics->input_dev->mutex);

	enable_delayed_work(&haptics->auto_res_work);
	enable_work(&haptics->work);

	return 0;
}

static DEFINE_SIMPLE_DEV_PM_OPS(pmi8998_haptics_pm_ops,
				pmi8998_haptics_suspend,
				pmi8998_haptics_resume);

static void pmi8998_haptics_shutdown(struct platform_device *pdev)
{
	struct pmi8998_haptics *haptics = platform_get_drvdata(pdev);

	/*
	 * Once started, the PMIC haptics peripheral drives the actuator
	 * autonomously; stop any active playback because remove() is not
	 * called on reboot, kexec, or power-off.
	 */
	guard(mutex)(&haptics->input_dev->mutex);

	disable_work_sync(&haptics->work);
	disable_delayed_work_sync(&haptics->auto_res_work);

	guard(mutex)(&haptics->play_lock);
	pmi8998_haptics_stop_locked(haptics);
}

static const struct pmi8998_haptics_data pmi8998_haptics_data = {
	.auto_res_en_reg = HAP_TEST2_REG,
	.res_cal_period_max = HAP_RES_CAL_PERIOD_MAX,
	.config_auto_res = pmi8998_haptics_config_auto_res,
};

static const struct pmi8998_haptics_data pm660_haptics_data = {
	.auto_res_en_reg = HAP_AUTO_RES_CTRL_REG,
	.res_cal_period_max = PM660_RES_CAL_PERIOD_MAX,
	.hw_auto_res = true,
	.init_chip = pm660_haptics_init_chip,
	.config_auto_res = pm660_haptics_config_auto_res,
};

static const struct of_device_id pmi8998_haptics_match_table[] = {
	{ .compatible = "qcom,pmi8998-haptics", .data = &pmi8998_haptics_data },
	{ .compatible = "qcom,pm660-haptics", .data = &pm660_haptics_data },
	{ }
};
MODULE_DEVICE_TABLE(of, pmi8998_haptics_match_table);

static struct platform_driver pmi8998_haptics_driver = {
	.probe = pmi8998_haptics_probe,
	.shutdown = pmi8998_haptics_shutdown,
	.driver = {
		.name = "qcom-pmi8998-haptics",
		.pm = pm_sleep_ptr(&pmi8998_haptics_pm_ops),
		.of_match_table = pmi8998_haptics_match_table,
	},
};
module_platform_driver(pmi8998_haptics_driver);

MODULE_DESCRIPTION("Qualcomm PMI8998 / PM660 haptics driver");
MODULE_LICENSE("GPL");
MODULE_AUTHOR("Casey Connolly <casey@connolly.tech>");
MODULE_AUTHOR("David Heidelberg <david@ixit.cz>");
