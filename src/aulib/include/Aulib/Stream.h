/* frank-diablo — SDL_audiolib API subset (see aulib.h). SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <SDL.h>
#include <aulib.h>
#include <chrono>
#include <functional>
#include <memory>

#include "Aulib/Decoder.h"
#include "Aulib/Resampler.h"

namespace Aulib {

class Decoder;
class Resampler;

class Stream {
public:
	using Callback = std::function<void(Stream &)>;

	Stream(SDL_RWops *rwops, std::unique_ptr<Decoder> decoder, std::unique_ptr<Resampler> resampler, bool closeRw);
	Stream(SDL_RWops *rwops, std::unique_ptr<Decoder> decoder, bool closeRw);
	virtual ~Stream();
	Stream(const Stream &) = delete;
	Stream &operator=(const Stream &) = delete;

	virtual bool open();
	virtual bool play(int iterations = 1, std::chrono::microseconds fadeTime = {});
	virtual void stop(std::chrono::microseconds fadeTime = {});
	virtual void pause(std::chrono::microseconds fadeTime = {});
	virtual void resume(std::chrono::microseconds fadeTime = {});
	virtual bool rewind();
	virtual void setVolume(float volume) { volume_ = volume; }
	virtual float volume() const { return volume_; }
	virtual void setStereoPosition(float position) { pan_ = position; }
	virtual float getStereoPosition() const { return pan_; }
	virtual void mute() { muted_ = true; }
	virtual void unmute() { muted_ = false; }
	virtual bool isMuted() const { return muted_; }
	virtual bool isPlaying() const { return playing_; }
	virtual bool isPaused() const { return paused_; }
	virtual std::chrono::microseconds duration() const;
	virtual bool seekToTime(std::chrono::microseconds pos);
	void setFinishCallback(Callback func) { finish_ = std::move(func); }
	void unsetFinishCallback() { finish_ = nullptr; }
	void setLoopCallback(Callback func) { loop_ = std::move(func); }
	void unsetLoopCallback() { loop_ = nullptr; }

	/* mixer (aulib.cpp): adds frames (at most MaxMixFrames) of stereo
	 * output, scaled to S16; false when done. May run on the other core
	 * (under the mix lock): reads only memory, a stream read from a file
	 * through its prefetch ring, filled by prefetch() on the game thread */
	static constexpr int MaxMixFrames = 128;
	bool mixInto(int32_t *acc, int frames);
	void prefetch();
	/* played to the end: stops, then the finish callback (which may delete this) */
	void finished()
	{
		stop();
		if (finish_) {
			Callback cb = finish_;
			cb(*this);
		}
	}

private:
	SDL_RWops *rw_;
	std::unique_ptr<Decoder> decoder_;
	bool closeRw_;
	bool open_ = false, playing_ = false, paused_ = false, muted_ = false;
	int iterations_ = 1, played_ = 0;
	float volume_ = 1.0f, pan_ = 0.0f;
	Callback finish_, loop_;
	/* the resampling position: between source frames prev_ and cur_ */
	uint32_t frac_ = 0, step_ = 0x10000; /* 16.16 source frames per output frame */
	int16_t prev_[2] = { 0, 0 }, cur_[2] = { 0, 0 };
	bool primed_ = false; /* cur_ holds the first frame */
	/* read from a file (the SD card: the game thread only): decoded ahead
	 * into a ring of stereo frames */
	bool fileBacked_ = false;
	std::unique_ptr<int16_t[]> pf_;
	volatile uint32_t pfHead_ = 0, pfTail_ = 0;
	volatile bool pfEof_ = false;
	int read(int16_t *out, int frames);
	int readSource(int16_t *out, int frames);
	void resetPosition();
};

} // namespace Aulib
