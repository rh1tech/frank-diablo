/* frank-diablo — SDL_audiolib API subset. SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include "Aulib/Resampler.h"

namespace Aulib {

class ResamplerSpeex : public Resampler {
public:
	explicit ResamplerSpeex(int quality = 5) { (void)quality; }
};

} // namespace Aulib
