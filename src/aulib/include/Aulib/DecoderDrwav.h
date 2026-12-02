/* frank-diablo — SDL_audiolib API subset: PCM WAV (8/16-bit, mono/stereo). SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include "Aulib/Decoder.h"

namespace Aulib {

class DecoderDrwav : public Decoder {
public:
	bool open(SDL_RWops *rwops) override;
	int getChannels() const override { return channels_; }
	int getRate() const override { return rate_; }
	bool rewind() override;
	std::chrono::microseconds duration() const override;
	bool seekToTime(std::chrono::microseconds pos) override;
	int decodeS16(int16_t *out, int frames) override;

protected:
	int doDecoding(float buf[], int len, bool &callAgain) override;

private:
	SDL_RWops *rw_ = nullptr;
	int channels_ = 0, rate_ = 0, bits_ = 0;
	uint32_t dataStart_ = 0, dataSize_ = 0, pos_ = 0; /* bytes */
};

} // namespace Aulib
