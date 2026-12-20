
#include "SpotifyAudioSink.h"

#include "esp_log.h"

static const char *TAG = "spotify_sink";

SpotifyAudioSink::SpotifyAudioSink(int bclk, int lrclk, int dout) {
	// I2S_NUM_AUTO: ESP32-audioI2S keeps its own (idle) channel, so take whichever port is free.
	// Configuring the pins afterwards routes them to this channel (same as the Bluetooth sink mode).
	i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_AUTO, I2S_ROLE_MASTER);
	chan_cfg.dma_desc_num = 8;
	chan_cfg.dma_frame_num = 256;
	chan_cfg.auto_clear = true; // silence on underrun
	ESP_ERROR_CHECK(i2s_new_channel(&chan_cfg, &tx_, nullptr));

	i2s_std_config_t std_cfg = {
		.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(44100),
		.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO),
		.gpio_cfg = {
			.mclk = I2S_GPIO_UNUSED,
			.bclk = static_cast<gpio_num_t>(bclk),
			.ws = static_cast<gpio_num_t>(lrclk),
			.dout = static_cast<gpio_num_t>(dout),
			.din = I2S_GPIO_UNUSED,
			.invert_flags = {},
		},
	};
	ESP_ERROR_CHECK(i2s_channel_init_std_mode(tx_, &std_cfg));
	ESP_ERROR_CHECK(i2s_channel_enable(tx_));
	sampleRate_ = 44100;
	i2s_chan_info_t info;
	i2s_channel_get_info(tx_, &info);
	ESP_LOGI(TAG, "I2S sink on port %d (BCLK %d, LRC %d, DOUT %d)", (int) info.id, bclk, lrclk, dout);
}

SpotifyAudioSink::~SpotifyAudioSink() {
	i2s_channel_disable(tx_);
	i2s_del_channel(tx_);
}

void SpotifyAudioSink::setGain(float gain) {
	if (gain < 0.0f) {
		gain = 0.0f;
	} else if (gain > 1.0f) {
		gain = 1.0f;
	}
	gainQ15_ = static_cast<int32_t>(gain * 32767.0f);
}

void SpotifyAudioSink::feedPCMFrames(const uint8_t *pcm, size_t bytes) {
	const int16_t *in = reinterpret_cast<const int16_t *>(pcm);
	const size_t n = bytes / 2;
	if (buf_.size() < n) {
		buf_.resize(n);
	}
	const int32_t g = gainQ15_;
	for (size_t i = 0; i < n; i++) {
		// 16-bit sample x Q15 gain, shifted MSB-aligned into the 32-bit slot
		buf_[i] = (in[i] * g) << 1;
	}
	const uint8_t *out = reinterpret_cast<const uint8_t *>(buf_.data());
	const size_t outBytes = n * sizeof(int32_t);
	size_t written = 0;
	while (written < outBytes) {
		size_t chunk = 0;
		if (i2s_channel_write(tx_, out + written, outBytes - written, &chunk, 1000) != ESP_OK) {
			break;
		}
		written += chunk;
	}
}

bool SpotifyAudioSink::setParams(uint32_t sampleRate, uint8_t channelCount, uint8_t bitDepth) {
	if (bitDepth != 16 || channelCount != 2) {
		return false;
	}
	if (sampleRate == sampleRate_) {
		return true;
	}
	i2s_channel_disable(tx_);
	i2s_std_clk_config_t clk = I2S_STD_CLK_DEFAULT_CONFIG(sampleRate);
	esp_err_t err = i2s_channel_reconfig_std_clock(tx_, &clk);
	i2s_channel_enable(tx_);
	if (err != ESP_OK) {
		return false;
	}
	sampleRate_ = sampleRate;
	return true;
}

