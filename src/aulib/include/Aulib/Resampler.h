/* frank-diablo — SDL_audiolib API subset: the Stream resamples itself
 * (linearly); these only tell it to. SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

namespace Aulib {

class Resampler {
public:
	virtual ~Resampler() = default;
};

} // namespace Aulib
