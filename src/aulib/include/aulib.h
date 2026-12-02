/*
 * frank-diablo — Diablo (devilutionX) for RP2350
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The part of the SDL_audiolib API devilutionX uses, written for this port
 * (src/aulib/aulib.cpp): streams decoded, resampled and mixed on the game
 * thread into the platform's output ring (dx_aulib_mix).
 */
#pragma once

#include <SDL.h>
#include <string>

namespace Aulib {

using AudioFormat = Uint16;

bool init(int freq, AudioFormat format, int channels, int frameSize, const std::string &device = {});
bool initWithoutOutput(int freq, int channels);
void quit();
int sampleRate();
int channelCount();
int frameSize();
AudioFormat sampleFormat();

} // namespace Aulib

/* the platform pulls the mix: interleaved stereo S16, at sampleRate() */
extern "C" void dx_aulib_mix(int16_t *out, int frames);
