/*
 * frank-diablo — Diablo (devilutionX) for RP2350
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The SDL_audiolib API subset (include/aulib.h): streams of decoded audio
 * (PCM WAV here), resampled linearly to the output rate, mixed in 32-bit
 * integers with volume and stereo position, clipped to S16 stereo. Everything runs
 * on the game thread: the platform calls dx_aulib_mix() to fill its output
 * ring ahead of the playback position (src/port/dx_audio.c).
 */

#include <aulib.h>

#include <Aulib/Decoder.h>
#include <Aulib/Resampler.h>
#include <Aulib/DecoderDrwav.h>
#include <Aulib/Stream.h>

#include <algorithm>
#include <new>
#include <cstring>
#include <vector>

namespace Aulib {

namespace {

int rate = 22050, channels = 2, frames = 512;
unsigned plays, playFails, playsDropped, maxActive; /* for "audio" */
bool inited;
std::vector<Stream *> active;
std::vector<Stream *> fileStreams; // with a prefetch ring
/* played to the end by the mixer, for the game thread (dx_aulib_service) */
constexpr size_t MaxFinished = 64;
Stream *finishedQueue[MaxFinished];
size_t numFinished;

void remove_active(Stream *s)
{
	active.erase(std::remove(active.begin(), active.end(), s), active.end());
}

void remove_finished(Stream *s)
{
	size_t j = 0;
	for (size_t i = 0; i < numFinished; i++)
		if (finishedQueue[i] != s)
			finishedQueue[j++] = finishedQueue[i];
	numFinished = j;
}

/* the mix may run on core 1 (src/port/dx_audio.c): the lists, and the
 * streams' state the mixer reads, change under this lock */
extern "C" void dx_audio_lock(void);
extern "C" void dx_audio_unlock(void);
struct MixLock {
	MixLock() { dx_audio_lock(); }
	~MixLock() { dx_audio_unlock(); }
	MixLock(const MixLock &) = delete;
	MixLock &operator=(const MixLock &) = delete;
};

constexpr uint32_t PrefetchFrames = 4096; // 186 ms, power of 2
extern "C" int FSDL_RWIsMem(SDL_RWops *rw);

uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | static_cast<uint32_t>(p[3]) << 24; }
uint16_t le16(const uint8_t *p) { return static_cast<uint16_t>(p[0] | p[1] << 8); }

} // namespace

bool init(int freq, AudioFormat format, int chans, int frameSize, const std::string &device)
{
	(void)format;
	(void)device;
	rate = freq;
	channels = 2;
	(void)chans;
	frames = frameSize;
	inited = true;
	return true;
}

bool initWithoutOutput(int freq, int chans) { return init(freq, AUDIO_S16, chans, 512); }
void quit()
{
	active.clear();
	inited = false;
}
int sampleRate() { return rate; }
int channelCount() { return channels; }
int frameSize() { return frames; }
AudioFormat sampleFormat() { return AUDIO_S16; }

/* ---- PCM WAV ---- */

bool DecoderDrwav::open(SDL_RWops *rwops)
{
	if (isOpen())
		return true;
	rw_ = rwops;
	uint8_t h[12];
	if (rwops == nullptr || SDL_RWread(rwops, h, 1, 12) != 12 || memcmp(h, "RIFF", 4) != 0 || memcmp(h + 8, "WAVE", 4) != 0)
		return false;
	bool fmt = false;
	for (;;) {
		uint8_t c[8];
		if (SDL_RWread(rwops, c, 1, 8) != 8)
			return false;
		const uint32_t size = le32(c + 4);
		if (memcmp(c, "fmt ", 4) == 0) {
			uint8_t f[16];
			if (size < 16 || SDL_RWread(rwops, f, 1, 16) != 16)
				return false;
			if (le16(f) != 1) // PCM only
				return false;
			channels_ = le16(f + 2);
			rate_ = static_cast<int>(le32(f + 4));
			bits_ = le16(f + 14);
			if ((channels_ != 1 && channels_ != 2) || (bits_ != 8 && bits_ != 16) || rate_ <= 0)
				return false;
			if (size > 16)
				SDL_RWseek(rwops, static_cast<int>(size - 16 + (size & 1)), RW_SEEK_CUR);
			fmt = true;
		} else if (memcmp(c, "data", 4) == 0) {
			if (!fmt)
				return false;
			dataStart_ = static_cast<uint32_t>(SDL_RWtell(rwops));
			dataSize_ = size;
			pos_ = 0;
			break;
		} else {
			SDL_RWseek(rwops, static_cast<int>(size + (size & 1)), RW_SEEK_CUR);
		}
	}
	setIsOpen(true);
	return true;
}

bool DecoderDrwav::rewind()
{
	pos_ = 0;
	return SDL_RWseek(rw_, static_cast<int>(dataStart_), RW_SEEK_SET) >= 0;
}

std::chrono::microseconds DecoderDrwav::duration() const
{
	if (!rate_ || !channels_ || !bits_)
		return {};
	const uint64_t framesTotal = dataSize_ / static_cast<uint32_t>(channels_ * bits_ / 8);
	return std::chrono::microseconds { static_cast<int64_t>(framesTotal * 1000000 / static_cast<uint64_t>(rate_)) };
}

bool DecoderDrwav::seekToTime(std::chrono::microseconds t)
{
	const uint32_t bpf = static_cast<uint32_t>(channels_ * bits_ / 8);
	uint64_t frame = static_cast<uint64_t>(t.count()) * static_cast<uint64_t>(rate_) / 1000000;
	pos_ = std::min<uint32_t>(static_cast<uint32_t>(frame * bpf), dataSize_);
	return SDL_RWseek(rw_, static_cast<int>(dataStart_ + pos_), RW_SEEK_SET) >= 0;
}

int DecoderDrwav::doDecoding(float buf[], int len, bool &callAgain)
{
	callAgain = false;
	const int bps = bits_ / 8;
	uint8_t raw[1024];
	int done = 0;
	while (done < len) {
		uint32_t want = static_cast<uint32_t>(len - done) * static_cast<uint32_t>(bps);
		want = std::min<uint32_t>(want, sizeof(raw));
		want = std::min<uint32_t>(want, dataSize_ - pos_);
		want -= want % static_cast<uint32_t>(bps * channels_);
		if (want == 0)
			break;
		const int got = SDL_RWread(rw_, raw, 1, static_cast<int>(want));
		if (got <= 0)
			break;
		pos_ += static_cast<uint32_t>(got);
		const int n = got / bps;
		if (bps == 1) {
			for (int i = 0; i < n; i++)
				buf[done + i] = (static_cast<int>(raw[i]) - 128) * (1.0f / 128.0f);
		} else {
			for (int i = 0; i < n; i++)
				buf[done + i] = static_cast<int16_t>(le16(raw + 2 * i)) * (1.0f / 32768.0f);
		}
		done += n;
	}
	return done;
}

int Decoder::decodeS16(int16_t *out, int frames)
{
	const int ch = getChannels();
	float tmp[2 * 128];
	int done = 0;
	while (done < frames) {
		bool again = false;
		const int want = std::min(frames - done, 128);
		const int n = decode(tmp, want * ch, again) / ch;
		if (n <= 0)
			break;
		for (int i = 0; i < n; i++) {
			out[2 * (done + i)] = static_cast<int16_t>(tmp[i * ch] * 32767.0f);
			out[2 * (done + i) + 1] = static_cast<int16_t>(tmp[i * ch + ch - 1] * 32767.0f);
		}
		done += n;
	}
	return done;
}

int DecoderDrwav::decodeS16(int16_t *out, int frames)
{
	const int bps = bits_ / 8;
	const int bpf = bps * channels_;
	uint8_t raw[1024];
	int done = 0;
	while (done < frames) {
		uint32_t want = std::min<uint32_t>(static_cast<uint32_t>(frames - done) * static_cast<uint32_t>(bpf), sizeof(raw));
		want = std::min<uint32_t>(want, dataSize_ - pos_);
		want -= want % static_cast<uint32_t>(bpf);
		if (want == 0)
			break;
		const int got = SDL_RWread(rw_, raw, 1, static_cast<int>(want));
		if (got <= 0)
			break;
		pos_ += static_cast<uint32_t>(got);
		const int n = got / bpf;
		int16_t *o = out + 2 * done;
		if (bps == 2 && channels_ == 2) {
			std::memcpy(o, raw, static_cast<size_t>(n) * 4); // little endian
		} else if (bps == 2) {
			for (int i = 0; i < n; i++)
				o[2 * i] = o[2 * i + 1] = static_cast<int16_t>(le16(raw + 2 * i));
		} else if (channels_ == 2) {
			for (int i = 0; i < 2 * n; i++)
				o[i] = static_cast<int16_t>((raw[i] - 128) << 8);
		} else {
			for (int i = 0; i < n; i++)
				o[2 * i] = o[2 * i + 1] = static_cast<int16_t>((raw[i] - 128) << 8);
		}
		done += n;
	}
	return done;
}

/* ---- Stream ---- */

Stream::Stream(SDL_RWops *rwops, std::unique_ptr<Decoder> decoder, std::unique_ptr<Resampler> resampler, bool closeRw)
    : rw_(rwops)
    , decoder_(std::move(decoder))
    , closeRw_(closeRw)
{
	(void)resampler; // resampled linearly here
}

Stream::Stream(SDL_RWops *rwops, std::unique_ptr<Decoder> decoder, bool closeRw)
    : Stream(rwops, std::move(decoder), nullptr, closeRw)
{
}

Stream::~Stream()
{
	{
		MixLock lock;
		remove_active(this);
		remove_finished(this);
		fileStreams.erase(std::remove(fileStreams.begin(), fileStreams.end(), this), fileStreams.end());
	}
	decoder_ = nullptr;
	if (closeRw_ && rw_ != nullptr)
		SDL_RWclose(rw_);
}

bool Stream::open()
{
	if (open_)
		return true;
	if (!decoder_ || !decoder_->open(rw_))
		return false;
	const int srcRate = decoder_->getRate();
	step_ = static_cast<uint32_t>((static_cast<uint64_t>(srcRate) << 16) / static_cast<uint64_t>(rate));
	step_ = std::min<uint32_t>(step_, 4u << 16); // the mixer's buffer (MaxStep)
	if (!FSDL_RWIsMem(rw_)) {
		pf_.reset(new (std::nothrow) int16_t[2 * PrefetchFrames]);
		if (pf_ == nullptr)
			return false;
		fileBacked_ = true;
		MixLock lock;
		fileStreams.push_back(this);
	}
	open_ = true;
	return true;
}

/* heavy scenes (src/port/plat_frank.c): no more than this many sound
 * effects at once, a new one is not started (the music always is) */
extern "C" int dx_quality_level(void);
constexpr size_t MaxEffectsHeavy = 12;

bool Stream::play(int iterations, std::chrono::microseconds)
{
	if (!open_ && !open()) {
		playFails++;
		return false;
	}
	if (!playing_ && iterations != 0 && active.size() >= MaxEffectsHeavy && dx_quality_level() > 0) {
		playsDropped++;
		return false;
	}
	plays++;
	{
		MixLock lock;
		remove_active(this); // not mixed while it starts again
		remove_finished(this);
	}
	if (playing_ || primed_)
		rewind();
	iterations_ = iterations;
	played_ = 0;
	paused_ = false;
	playing_ = true;
	if (fileBacked_)
		prefetch(); // the first frames
	MixLock lock;
	active.push_back(this);
	if (active.size() > maxActive)
		maxActive = static_cast<unsigned>(active.size());
	return true;
}

void Stream::stop(std::chrono::microseconds)
{
	{
		MixLock lock;
		playing_ = false;
		paused_ = false;
		remove_active(this);
		remove_finished(this);
	}
	rewind();
}

void Stream::pause(std::chrono::microseconds) { paused_ = playing_; }
void Stream::resume(std::chrono::microseconds) { paused_ = false; }

void Stream::resetPosition()
{
	frac_ = 0;
	prev_[0] = prev_[1] = cur_[0] = cur_[1] = 0;
	primed_ = false;
	pfHead_ = pfTail_ = 0;
	pfEof_ = false;
}

bool Stream::rewind()
{
	if (fileBacked_) {
		// the decoder is the game thread's; the mixer only sees the ring
		{
			MixLock lock;
			resetPosition();
		}
		return decoder_ && decoder_->rewind();
	}
	MixLock lock;
	resetPosition();
	return decoder_ && decoder_->rewind();
}

std::chrono::microseconds Stream::duration() const { return decoder_ ? decoder_->duration() : std::chrono::microseconds {}; }

bool Stream::seekToTime(std::chrono::microseconds pos)
{
	MixLock lock;
	resetPosition();
	return decoder_ && decoder_->seekToTime(pos);
}

/* the next source frames, over the ends of the passes (loops); fewer at
 * the very end */
/* the next source frames for the mixer: from the prefetch ring for a file
 * (silence while it runs short: the game thread was busy), else decoded
 * here */
int Stream::read(int16_t *out, int frames)
{
	if (!fileBacked_)
		return readSource(out, frames);
	const uint32_t tail = pfTail_;
	const uint32_t avail = pfHead_ - tail;
	const int n = static_cast<int>(std::min<uint32_t>(avail, static_cast<uint32_t>(frames)));
	for (int i = 0; i < n; i++) {
		const uint32_t k = (tail + static_cast<uint32_t>(i)) & (PrefetchFrames - 1);
		out[2 * i] = pf_[2 * k];
		out[2 * i + 1] = pf_[2 * k + 1];
	}
	pfTail_ = tail + static_cast<uint32_t>(n);
	if (n < frames && !pfEof_) {
		std::fill(out + 2 * n, out + 2 * frames, static_cast<int16_t>(0));
		return frames;
	}
	return n;
}

/* the game thread: the ring of a stream read from a file topped up */
void Stream::prefetch()
{
	if (!fileBacked_ || !playing_ || pfEof_)
		return;
	int16_t tmp[2 * 512];
	for (;;) {
		const uint32_t space = PrefetchFrames - (pfHead_ - pfTail_);
		if (space < 256)
			return;
		const int want = static_cast<int>(std::min<uint32_t>(space, 512));
		const int got = readSource(tmp, want);
		const uint32_t head = pfHead_;
		for (int i = 0; i < got; i++) {
			const uint32_t k = (head + static_cast<uint32_t>(i)) & (PrefetchFrames - 1);
			pf_[2 * k] = tmp[2 * i];
			pf_[2 * k + 1] = tmp[2 * i + 1];
		}
		__sync_synchronize();
		pfHead_ = head + static_cast<uint32_t>(got);
		if (got < want) {
			pfEof_ = true;
			return;
		}
	}
}

int Stream::readSource(int16_t *out, int frames)
{
	int done = 0;
	bool fresh = false; // a pass just started: nothing in it ends the stream
	while (done < frames) {
		const int n = decoder_->decodeS16(out + 2 * done, frames - done);
		if (n > 0) {
			done += n;
			fresh = false;
			continue;
		}
		if (fresh)
			break;
		// the end of one pass: loop (0: forever) or finish
		played_++;
		if (iterations_ != 0 && played_ >= iterations_)
			break;
		if (loop_)
			loop_(*this);
		decoder_->rewind();
		fresh = true;
	}
	return done;
}

constexpr int MaxStep = 4;

} // namespace Aulib
// magic, count, step, frac, n, need, the stream, its size, its first words; not zeroed at boot
extern "C" { volatile uint32_t dx_mix_bad[32] __attribute__((section(".uninitialized_data"))); }
namespace Aulib {

bool Stream::mixInto(int32_t *acc, int n)
{
	if (paused_)
		return true;
	float gl = volume_, gr = volume_;
	if (pan_ > 0)
		gl *= 1.0f - pan_;
	else if (pan_ < 0)
		gr *= 1.0f + pan_;
	if (muted_)
		gl = gr = 0;
	const int32_t il = static_cast<int32_t>(gl * 4096.0f), ir = static_cast<int32_t>(gr * 4096.0f);
	if (!primed_) {
		primed_ = true;
		if (read(cur_, 1) < 1)
			return false;
	}
	// v: [prev, cur, the frames this chunk moves over], stereo, on the stack
	// (SRAM: the stream itself is in PSRAM)
	int16_t v[2 * (MaxMixFrames * MaxStep + 3)];
	const uint32_t step = step_, frac0 = frac_;
	const int need = static_cast<int>((frac0 + static_cast<uint32_t>(n) * step) >> 16);
	// v holds MaxMixFrames * MaxStep frames past its first two. More than
	// that asked for (seen on Z0: Stream::read wrote 8 KB over core 1's stack
	// and the data above it, twice a HardFault) is a stream whose state is
	// not its own: it ends here, what it held kept for the bench (SWD)
	if (need > MaxMixFrames * MaxStep || need < 0 || n > MaxMixFrames || n < 0) {
		if (dx_mix_bad[0] != 0xBAD50000u || dx_mix_bad[1] < 1000)
			dx_mix_bad[1] = dx_mix_bad[0] == 0xBAD50000u ? dx_mix_bad[1] + 1 : 1;
		dx_mix_bad[0] = 0xBAD50000u;
		dx_mix_bad[2] = step;
		dx_mix_bad[3] = frac0;
		dx_mix_bad[4] = static_cast<uint32_t>(n);
		dx_mix_bad[5] = static_cast<uint32_t>(need);
		dx_mix_bad[6] = reinterpret_cast<uintptr_t>(this);
		dx_mix_bad[7] = sizeof(*this);
		const uint32_t *w = reinterpret_cast<const uint32_t *>(this);
		for (unsigned q = 0; q < 24 && q < sizeof(*this) / 4; q++)
			dx_mix_bad[8 + q] = w[q];
		return false;
	}
	v[0] = prev_[0];
	v[1] = prev_[1];
	v[2] = cur_[0];
	v[3] = cur_[1];
	const int got = read(v + 4, need);
	const int valid = got + 2; // frames in v
	int outFrames = n;
	if (got < need) {
		// the end: the outputs that still have both their frames
		outFrames = 0;
		while (outFrames < n && static_cast<int>((frac0 + static_cast<uint32_t>(outFrames) * step) >> 16) + 1 < valid)
			outFrames++;
	}
	if (step == 0x10000 && frac0 == 0) {
		for (int i = 0; i < outFrames; i++) {
			acc[2 * i] += (v[2 * i] * il) >> 12;
			acc[2 * i + 1] += (v[2 * i + 1] * ir) >> 12;
		}
	} else {
		uint32_t frac = frac0;
		for (int i = 0; i < outFrames; i++, frac += step) {
			const int k = static_cast<int>(frac >> 16);
			const int32_t f = static_cast<int32_t>(frac & 0xFFFF) >> 1; // Q15
			const int16_t *a = &v[2 * k];
			const int32_t l = a[0] + (((a[2] - a[0]) * f) >> 15);
			const int32_t r = a[1] + (((a[3] - a[1]) * f) >> 15);
			acc[2 * i] += (l * il) >> 12;
			acc[2 * i + 1] += (r * ir) >> 12;
		}
	}
	if (got < need)
		return false;
	frac_ = (frac0 + static_cast<uint32_t>(n) * step) & 0xFFFF;
	prev_[0] = v[2 * need];
	prev_[1] = v[2 * need + 1];
	cur_[0] = v[2 * need + 2];
	cur_[1] = v[2 * need + 3];
	return true;
}

} // namespace Aulib

extern "C" int dx_aulib_active(void) { return static_cast<int>(Aulib::active.size()); }
extern "C" void dx_aulib_stats(unsigned *plays, unsigned *fails, unsigned *maxActive)
{
	*plays = Aulib::plays;
	*fails = Aulib::playFails + Aulib::playsDropped; // not started: errors, and effects over the heavy scenes' limit
	*maxActive = Aulib::maxActive;
	Aulib::maxActive = static_cast<unsigned>(Aulib::active.size());
}

extern "C" int dx_audio_mix_gain(void);
extern "C" int dx_audio_mix_soft(void);

namespace {
// A soft clip: as it is up to 3/4 of full scale, then bent smoothly toward
// it (slope 1 at the knee, never past 32767): the peaks of many sounds at
// once rounded off, not cut flat (the I2S DAC, its headphones)
inline int32_t softClip(int32_t v)
{
	constexpr int32_t Knee = 24576, Room = 32767 - Knee;
	const int32_t a = v < 0 ? -v : v;
	if (a <= Knee)
		return v;
	const int32_t over = a - Knee;
	const int32_t c = Knee + static_cast<int32_t>(static_cast<int64_t>(over) * Room / (over + Room));
	return v < 0 ? -c : c;
}
} // namespace

extern "C" void dx_aulib_mix(int16_t *out, int n)
{
	// the I2S DAC's volume (0..16) on the sum, before the clip: the mix keeps
	// its headroom there (HDMI's volume is applied as the frames go out)
	const int32_t gain = dx_audio_mix_gain();
	const bool soft = dx_audio_mix_soft() != 0;
	constexpr int Chunk = Aulib::Stream::MaxMixFrames;
	int32_t acc[2 * Chunk];
	while (n > 0) {
		const int chunk = n < Chunk ? n : Chunk;
		std::fill(acc, acc + 2 * chunk, 0);
		{
			Aulib::MixLock lock;
			for (size_t k = 0; k < Aulib::active.size();) {
				Aulib::Stream *s = Aulib::active[k];
				if (s->mixInto(acc, chunk)) {
					k++;
					continue;
				}
				// played to the end: the game thread calls its callback
				Aulib::active.erase(Aulib::active.begin() + static_cast<std::ptrdiff_t>(k));
				if (Aulib::numFinished < Aulib::MaxFinished)
					Aulib::finishedQueue[Aulib::numFinished++] = s;
			}
		}
		for (int i = 0; i < 2 * chunk; i++) {
			const int32_t v = gain >= 16 ? acc[i] : acc[i] * gain / 16;
			out[i] = static_cast<int16_t>(soft ? softClip(v) : v > 32767 ? 32767 : v < -32768 ? -32768 : v);
		}
		out += 2 * chunk;
		n -= chunk;
	}
}

/* the game thread, every frame: the file streams' rings topped up, and the
 * callbacks of the streams that ended (which may delete them) */
extern "C" void dx_aulib_service(void)
{
	for (size_t i = 0; i < Aulib::fileStreams.size(); i++)
		Aulib::fileStreams[i]->prefetch();
	for (;;) {
		Aulib::Stream *s;
		{
			Aulib::MixLock lock;
			if (Aulib::numFinished == 0)
				break;
			s = Aulib::finishedQueue[0];
			std::copy(Aulib::finishedQueue + 1, Aulib::finishedQueue + Aulib::numFinished, Aulib::finishedQueue);
			Aulib::numFinished--;
		}
		s->finished();
	}
}
