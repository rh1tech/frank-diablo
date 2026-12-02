/* frank-diablo — SDL_audiolib API subset (see aulib.h). SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <SDL.h>
#include <chrono>
#include <memory>

namespace Aulib {

class Decoder {
public:
	Decoder() = default;
	virtual ~Decoder() = default;
	Decoder(const Decoder &) = delete;
	Decoder &operator=(const Decoder &) = delete;

	bool isOpen() const { return open_; }
	/* len floats (interleaved, getChannels() per frame); returns floats written */
	int decode(float buf[], int len, bool &callAgain) { return doDecoding(buf, len, callAgain); }
	/* up to frames stereo S16 frames (the mixer's format); returns frames
	 * written, 0 at the end */
	virtual int decodeS16(int16_t *out, int frames);

	virtual bool open(SDL_RWops *rwops) = 0;
	virtual int getChannels() const = 0;
	virtual int getRate() const = 0;
	virtual bool rewind() = 0;
	virtual std::chrono::microseconds duration() const = 0;
	virtual bool seekToTime(std::chrono::microseconds pos) = 0;

protected:
	void setIsOpen(bool f) { open_ = f; }
	virtual int doDecoding(float buf[], int len, bool &callAgain) = 0;

private:
	bool open_ = false;
};

} // namespace Aulib
