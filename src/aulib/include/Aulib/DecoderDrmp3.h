/* frank-diablo — SDL_audiolib API subset: MP3 (spawn.mpq's music) is not
 * decoded on the board; open() fails and the music stays silent.
 * SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include "Aulib/Decoder.h"

namespace Aulib {

class DecoderDrmp3 : public Decoder {
public:
	bool open(SDL_RWops *) override { return false; }
	int getChannels() const override { return 2; }
	int getRate() const override { return 22050; }
	bool rewind() override { return false; }
	std::chrono::microseconds duration() const override { return {}; }
	bool seekToTime(std::chrono::microseconds) override { return false; }

protected:
	int doDecoding(float[], int, bool &callAgain) override
	{
		callAgain = false;
		return 0;
	}
};

} // namespace Aulib
