#pragma once

#include <AudioSink.h>
#include <atomic>
#include <vector>

#include "driver/i2s_std.h"

// Stereo 16-bit PCM from cspot to the I2S DAC (ESP-IDF 5 driver), with software gain.
// The bus runs like ESPuino's ESP32-audioI2S: Philips format, 32-bit slots, stereo.
// Based on audio-mini-esp32 by pjwasowicz (GPL-3.0).
class SpotifyAudioSink : public AudioSink {
public:
	SpotifyAudioSink(int bclk, int lrclk, int dout);
	~SpotifyAudioSink() override;

	void feedPCMFrames(const uint8_t *buffer, size_t bytes) override;
	// Spotify's own volume is not applied here: ESPuino owns the volume (see Spotify_ApplyVolume)
	void volumeChanged(uint16_t volume) override { }
	bool setParams(uint32_t sampleRate, uint8_t channelCount, uint8_t bitDepth) override;

	// linear gain 0..1 (already shaped by ESPuino's volume curve)
	void setGain(float gain);

private:
	i2s_chan_handle_t tx_ = nullptr;
	uint32_t sampleRate_ = 0;
	std::atomic<int32_t> gainQ15_ {0};
	std::vector<int32_t> buf_;
};

