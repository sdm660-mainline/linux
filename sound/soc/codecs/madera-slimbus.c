// SPDX-License-Identifier: GPL-2.0-only
/*
 * Cirrus Logic Madera class codecs SLIMbus audio stream support
 *
 * Manages SLIMbus stream allocation, preparation, activation, and teardown
 * for Madera codecs whose audio interface sits on a separate SLIMbus device
 * from the SPI/I2C control bus (e.g. CS47L35).
 */

#include <linux/device.h>
#include <linux/module.h>
#include <linux/mfd/madera/core.h>
#include <linux/mutex.h>
#include <linux/slimbus.h>
#include <sound/pcm.h>
#include <sound/pcm_params.h>
#include <sound/soc.h>

#include "madera.h"

#define MADERA_SLIM_DAI_SLIM1	4
#define MADERA_SLIM_DAI_SLIM2	5
#define MADERA_SLIM_NUM_DAIS	2
#define MADERA_SLIM_MAX_CH	4

struct madera_slim_stream_map {
	unsigned int rx_port_base;
	unsigned int rx_max_ch;
	unsigned int rx_chs[MADERA_SLIM_MAX_CH];
	unsigned int tx_port_base;
	unsigned int tx_max_ch;
	unsigned int tx_chs[MADERA_SLIM_MAX_CH];
};

static const struct madera_slim_stream_map madera_slim_maps[MADERA_SLIM_NUM_DAIS] = {
	[0] = { /* slim1 (DAI id 4) */
		.rx_port_base = 0,
		.rx_max_ch = 2,
		.rx_chs = { 144, 145 },
		.tx_port_base = 8,
		.tx_max_ch = 4,
		.tx_chs = { 128, 129, 130, 131 },
	},
	[1] = { /* slim2 (DAI id 5) */
		.rx_port_base = 4,
		.rx_max_ch = 2,
		.rx_chs = { 146, 147 },
		.tx_port_base = 12,
		.tx_max_ch = 2,
		.tx_chs = { 132, 133 },
	},
};

struct madera_slim_stream {
	struct slim_stream_runtime *rt;
	struct slim_stream_config cfg;
	unsigned int chs[MADERA_SLIM_MAX_CH];
	bool configured;
	bool prepared;
	bool enabled;
};

static DEFINE_MUTEX(madera_slim_lock);
static struct slim_device *madera_slim_dev;
static struct madera_slim_stream madera_slim_streams[MADERA_SLIM_NUM_DAIS][2];

static int madera_slim_dai_index(const struct snd_soc_dai *dai)
{
	switch (dai->id) {
	case MADERA_SLIM_DAI_SLIM1:
		return 0;
	case MADERA_SLIM_DAI_SLIM2:
		return 1;
	default:
		return -EINVAL;
	}
}

static void madera_slim_teardown_locked(struct madera_slim_stream *st)
{
	if (st->rt) {
		if (st->enabled) {
			slim_stream_disable(st->rt);
			st->enabled = false;
		}
		if (st->prepared) {
			slim_stream_unprepare(st->rt);
			st->prepared = false;
		}
		slim_stream_free(st->rt);
		st->rt = NULL;
	}
	st->configured = false;
}

static int madera_slim_startup(struct snd_pcm_substream *substream,
			       struct snd_soc_dai *dai)
{
	if (madera_simple_dai_ops.startup)
		return madera_simple_dai_ops.startup(substream, dai);

	return 0;
}

static int madera_slim_set_sysclk(struct snd_soc_dai *dai, int clk_id,
				  unsigned int freq, int dir)
{
	if (madera_simple_dai_ops.set_sysclk)
		return madera_simple_dai_ops.set_sysclk(dai, clk_id, freq, dir);

	return 0;
}

static int madera_slim_hw_params(struct snd_pcm_substream *substream,
				 struct snd_pcm_hw_params *params,
				 struct snd_soc_dai *dai)
{
	const struct madera_slim_stream_map *map;
	struct madera_slim_stream *st;
	unsigned int ch_count, port_base, i;
	const unsigned int *chs;
	int idx, dir, ret;

	idx = madera_slim_dai_index(dai);
	if (idx < 0)
		return idx;

	if (madera_simple_dai_ops.hw_params) {
		ret = madera_simple_dai_ops.hw_params(substream, params, dai);
		if (ret)
			return ret;
	}

	dir = substream->stream;
	map = &madera_slim_maps[idx];

	if (dir == SNDRV_PCM_STREAM_PLAYBACK) {
		ch_count = min_t(unsigned int, params_channels(params),
				 map->rx_max_ch);
		port_base = map->rx_port_base;
		chs = map->rx_chs;
	} else {
		ch_count = min_t(unsigned int, params_channels(params),
				 map->tx_max_ch);
		port_base = map->tx_port_base;
		chs = map->tx_chs;
	}

	if (!ch_count)
		return -EINVAL;

	guard(mutex)(&madera_slim_lock);
	st = &madera_slim_streams[idx][dir];

	/* Tear down any previous stream configuration before updating */
	madera_slim_teardown_locked(st);

	for (i = 0; i < ch_count; i++)
		st->chs[i] = chs[i];

	st->cfg.rate = params_rate(params);
	st->cfg.bps = params_width(params);
	st->cfg.ch_count = ch_count;
	st->cfg.chs = st->chs;
	st->cfg.port_mask = GENMASK(port_base + ch_count - 1, port_base);
	st->cfg.direction = dir;
	st->configured = true;

	dev_dbg(dai->dev, "slim%d %s hw_params: rate=%u bps=%u ch=%u mask=0x%lx\n",
		idx + 1, dir == SNDRV_PCM_STREAM_PLAYBACK ? "rx" : "tx",
		st->cfg.rate, st->cfg.bps, st->cfg.ch_count, st->cfg.port_mask);

	return 0;
}

static int madera_slim_prepare(struct snd_pcm_substream *substream,
			       struct snd_soc_dai *dai)
{
	struct madera_slim_stream *st;
	int idx, dir, ret;

	idx = madera_slim_dai_index(dai);
	if (idx < 0)
		return idx;

	dir = substream->stream;

	guard(mutex)(&madera_slim_lock);
	st = &madera_slim_streams[idx][dir];

	if (!st->configured)
		return -EINVAL;

	if (st->enabled)
		return 0;

	if (!madera_slim_dev) {
		dev_err(dai->dev, "SLIMbus audio device not probed\n");
		return -EPROBE_DEFER;
	}

	ret = slim_get_logical_addr(madera_slim_dev);
	if (ret) {
		dev_err(&madera_slim_dev->dev,
			"Failed to get SLIMbus logical addr: %d\n", ret);
		return ret;
	}

	if (!st->rt) {
		st->rt = slim_stream_allocate(madera_slim_dev, dai->name);
		if (IS_ERR(st->rt)) {
			ret = PTR_ERR(st->rt);
			st->rt = NULL;
			dev_err(dai->dev,
				"Failed to allocate SLIMbus stream: %d\n", ret);
			return ret;
		}
	}

	if (!st->prepared) {
		ret = slim_stream_prepare(st->rt, &st->cfg);
		if (ret) {
			dev_err(dai->dev,
				"Failed to prepare SLIMbus stream: %d\n", ret);
			slim_stream_free(st->rt);
			st->rt = NULL;
			return ret;
		}
		st->prepared = true;
	}

	ret = slim_stream_enable(st->rt);
	if (ret) {
		dev_err(dai->dev,
			"Failed to enable SLIMbus stream: %d\n", ret);
		slim_stream_unprepare(st->rt);
		st->prepared = false;
		slim_stream_free(st->rt);
		st->rt = NULL;
		return ret;
	}

	st->enabled = true;
	return 0;
}

static int madera_slim_hw_free(struct snd_pcm_substream *substream,
			       struct snd_soc_dai *dai)
{
	int idx = madera_slim_dai_index(dai);

	if (idx < 0)
		return idx;

	guard(mutex)(&madera_slim_lock);
	madera_slim_teardown_locked(&madera_slim_streams[idx][substream->stream]);
	return 0;
}

static void madera_slim_shutdown(struct snd_pcm_substream *substream,
				 struct snd_soc_dai *dai)
{
	int idx = madera_slim_dai_index(dai);

	if (idx < 0)
		return;

	guard(mutex)(&madera_slim_lock);
	madera_slim_teardown_locked(&madera_slim_streams[idx][substream->stream]);
}

static int madera_slim_get_channel_map(const struct snd_soc_dai *dai,
				       unsigned int *tx_num,
				       unsigned int *tx_slot,
				       unsigned int *rx_num,
				       unsigned int *rx_slot)
{
	const struct madera_slim_stream_map *map;
	unsigned int i;
	int idx;

	idx = madera_slim_dai_index(dai);
	if (idx < 0)
		return idx;

	map = &madera_slim_maps[idx];

	if (tx_num)
		*tx_num = map->tx_max_ch;
	if (tx_slot) {
		for (i = 0; i < map->tx_max_ch; i++)
			tx_slot[i] = map->tx_chs[i];
	}

	if (rx_num)
		*rx_num = map->rx_max_ch;
	if (rx_slot) {
		for (i = 0; i < map->rx_max_ch; i++)
			rx_slot[i] = map->rx_chs[i];
	}

	return 0;
}

const struct snd_soc_dai_ops madera_slim_dai_ops = {
	.startup = madera_slim_startup,
	.set_sysclk = madera_slim_set_sysclk,
	.hw_params = madera_slim_hw_params,
	.prepare = madera_slim_prepare,
	.hw_free = madera_slim_hw_free,
	.shutdown = madera_slim_shutdown,
	.get_channel_map = madera_slim_get_channel_map,
};
EXPORT_SYMBOL_GPL(madera_slim_dai_ops);

static int madera_slim_probe(struct slim_device *sdev)
{
	guard(mutex)(&madera_slim_lock);
	madera_slim_dev = sdev;
	dev_info(&sdev->dev,
		 "Madera SLIMbus audio device ready (laddr=0x%02x)\n",
		 sdev->laddr);
	return 0;
}

static void madera_slim_remove(struct slim_device *sdev)
{
	int i, j;

	guard(mutex)(&madera_slim_lock);
	for (i = 0; i < MADERA_SLIM_NUM_DAIS; i++) {
		for (j = 0; j < 2; j++)
			madera_slim_teardown_locked(&madera_slim_streams[i][j]);
	}
	if (madera_slim_dev == sdev)
		madera_slim_dev = NULL;
}

static const struct slim_device_id madera_slim_id[] = {
	{ .manf_id = 0x01fa, .prod_code = 0x6360 }, /* CS47L35 */
	{ }
};
MODULE_DEVICE_TABLE(slim, madera_slim_id);

static struct slim_driver madera_slim_driver = {
	.driver = {
		.name = "madera-slimbus",
	},
	.probe = madera_slim_probe,
	.remove = madera_slim_remove,
	.id_table = madera_slim_id,
};
module_slim_driver(madera_slim_driver);

MODULE_DESCRIPTION("ASoC Cirrus Logic Madera SLIMbus stream driver");
MODULE_LICENSE("GPL");
