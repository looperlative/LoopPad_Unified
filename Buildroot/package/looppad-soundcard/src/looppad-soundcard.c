// SPDX-License-Identifier: GPL-2.0
/*
 * ASoC machine driver for the LoopPad_Jack platform.
 *
 * Binds the Cirrus Logic CS4270 codec (I2C 0x48) to the Raspberry Pi
 * bcm2835-i2s CPU DAI. On this hardware the CS4270 is the I2S clock master,
 * driving BCLK and LRCLK from its own 12.288 MHz crystal (256 x 48 kHz); the
 * Pi I2S block runs as the clock consumer (slave).
 *
 * The board topology (i2s controller phandle, cs4270 codec phandle, codec
 * reset GPIO) comes from a device-tree overlay (looppad-cs4270) whose "sound"
 * node has compatible = "looperlative,looppad-card".
 */

#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <sound/core.h>
#include <sound/pcm.h>
#include <sound/soc.h>

/* CS4270 MCLK: fixed 12.288 MHz crystal = 256 * 48000 */
#define LOOPPAD_MCLK_HZ		12288000

static int looppad_init(struct snd_soc_pcm_runtime *rtd)
{
	struct snd_soc_dai *codec_dai = snd_soc_rtd_to_codec(rtd, 0);
	int ret;

	/*
	 * Tell the CS4270 its MCLK frequency so cs4270_hw_params() can resolve
	 * the MCLK/LRCK ratio (256 for 48 kHz). The codec generates BCLK/LRCLK
	 * from this crystal, so the clock direction here is IN (into the codec).
	 */
	ret = snd_soc_dai_set_sysclk(codec_dai, 0, LOOPPAD_MCLK_HZ,
				     SND_SOC_CLOCK_IN);
	if (ret && ret != -ENOTSUPP) {
		dev_err(rtd->card->dev, "failed to set codec sysclk: %d\n", ret);
		return ret;
	}

	/*
	 * Pin the I2S frame to 64 BCLK (two 32-bit slots).
	 *
	 * The CS4270 is the clock master here and always emits 64 BCLK per
	 * LRCLK frame, whatever the sample width. bcm2835-i2s, as the clock
	 * consumer, would otherwise derive the frame length from the sample
	 * width -- snd_soc_params_to_frame_size() gives 2 * 24 = 48 BCLK for
	 * S24_LE -- and then latch the wire at the wrong bit offsets. The
	 * stream runs cleanly with no xruns and the codec is correctly
	 * unmuted, but every sample is misaligned, which comes out of the
	 * DACs as noise rather than the intended signal.
	 *
	 * Setting the ratio makes bcm2835-i2s use tdm_slots=2,
	 * slot_width=32, frame_length=64, i.e. 24 valid bits inside 32-bit
	 * slots, which is what the codec actually clocks out. Same fix as
	 * audioinjector-isolated-soundcard.c and audioinjector-octo.
	 */
	ret = snd_soc_dai_set_bclk_ratio(snd_soc_rtd_to_cpu(rtd, 0), 64);
	if (ret) {
		dev_err(rtd->card->dev, "failed to set bclk ratio: %d\n", ret);
		return ret;
	}

	return 0;
}

SND_SOC_DAILINK_DEFS(looppad,
	DAILINK_COMP_ARRAY(COMP_EMPTY()),			/* cpu */
	DAILINK_COMP_ARRAY(COMP_CODEC(NULL, "cs4270-hifi")),	/* codec */
	DAILINK_COMP_ARRAY(COMP_EMPTY()));			/* platform */

static struct snd_soc_dai_link looppad_dai[] = {
	{
		.name		= "LooperlativeLP1",
		.stream_name	= "LooperlativeLP1 HiFi",
		/* I2S, normal bit/frame clock, codec is bit-clock + frame provider (master) */
		.dai_fmt	= SND_SOC_DAIFMT_I2S |
				  SND_SOC_DAIFMT_NB_NF |
				  SND_SOC_DAIFMT_CBP_CFP,
		.init		= looppad_init,
		SND_SOC_DAILINK_REG(looppad),
	},
};

static struct snd_soc_card looppad_card = {
	.name		= "LooperlativeLP1",
	.owner		= THIS_MODULE,
	.dai_link	= looppad_dai,
	.num_links	= ARRAY_SIZE(looppad_dai),
};

static int looppad_probe(struct platform_device *pdev)
{
	struct snd_soc_card *card = &looppad_card;
	struct snd_soc_dai_link *dai = &looppad_dai[0];
	struct device_node *np = pdev->dev.of_node;
	struct device_node *i2s_node, *codec_node;
	int ret;

	card->dev = &pdev->dev;

	if (!np) {
		dev_err(&pdev->dev, "no device tree node\n");
		return -ENODEV;
	}

	/* CPU DAI + PCM platform = the bcm2835-i2s controller */
	i2s_node = of_parse_phandle(np, "i2s-controller", 0);
	if (!i2s_node) {
		dev_err(&pdev->dev, "missing 'i2s-controller' phandle\n");
		return -EINVAL;
	}
	dai->cpus->of_node = i2s_node;
	dai->cpus->dai_name = NULL;
	dai->platforms->of_node = i2s_node;
	dai->platforms->name = NULL;

	/* Codec = CS4270 node from the overlay */
	codec_node = of_parse_phandle(np, "audio-codec", 0);
	if (!codec_node) {
		dev_err(&pdev->dev, "missing 'audio-codec' phandle\n");
		of_node_put(i2s_node);
		return -EINVAL;
	}
	dai->codecs->of_node = codec_node;

	ret = devm_snd_soc_register_card(&pdev->dev, card);
	if (ret && ret != -EPROBE_DEFER)
		dev_err(&pdev->dev, "snd_soc_register_card failed: %d\n", ret);

	of_node_put(i2s_node);
	of_node_put(codec_node);
	return ret;
}

static const struct of_device_id looppad_of_match[] = {
	{ .compatible = "looperlative,looppad-card", },
	{ }
};
MODULE_DEVICE_TABLE(of, looppad_of_match);

static struct platform_driver looppad_driver = {
	.driver = {
		.name		= "snd-soc-looppad",
		.of_match_table	= looppad_of_match,
	},
	.probe = looppad_probe,
};
module_platform_driver(looppad_driver);

MODULE_AUTHOR("Robert Amstadt");
MODULE_DESCRIPTION("ASoC machine driver for LoopPad_Jack (CS4270 + bcm2835-i2s)");
MODULE_LICENSE("GPL");
MODULE_ALIAS("platform:snd-soc-looppad");
