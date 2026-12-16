// Modified for frank-diablo (RP2350 port), 2026. Changes are marked "frank-diablo:".
#include "utils/cl2_to_clx.hpp"

#include <cstdint>
#include <cstring>

#include <functional>
#include <vector>

#include "utils/clx_decode.hpp"
#include "utils/clx_encode.hpp"
#include "utils/endian_read.hpp"
#include "utils/endian_write.hpp"

namespace devilution {

namespace {

// One frame's CLX (its header and its runs) appended to clxData
void ConvertFrame(const uint8_t *frameBegin, const uint8_t *frameEnd, uint16_t frameWidth,
    std::vector<uint8_t> &clxData, std::vector<uint8_t> &pixels)
{
	const size_t frameHeaderPos = clxData.size();
	clxData.resize(clxData.size() + ClxFrameHeaderSize);
	WriteLE16(&clxData[frameHeaderPos], ClxFrameHeaderSize);
	WriteLE16(&clxData[frameHeaderPos + 2], frameWidth);

	unsigned transparentRunWidth = 0;
	int_fast16_t xOffset = 0;
	size_t frameHeight = 0;
	const uint8_t *src = frameBegin + LoadLE16(frameBegin);
	while (src != frameEnd) {
		auto remainingWidth = static_cast<int_fast16_t>(frameWidth) - xOffset;
		while (remainingWidth > 0) {
			const uint8_t control = *src++;
			if (!IsClxOpaque(control)) {
				if (!pixels.empty()) {
					AppendClxPixelsOrFillRun(pixels.data(), pixels.size(), clxData);
					pixels.clear();
				}
				transparentRunWidth += control;
				remainingWidth -= control;
			} else if (IsClxOpaqueFill(control)) {
				AppendClxTransparentRun(transparentRunWidth, clxData);
				transparentRunWidth = 0;
				const uint8_t width = GetClxOpaqueFillWidth(control);
				const uint8_t color = *src++;
				pixels.insert(pixels.end(), width, color);
				remainingWidth -= width;
			} else {
				AppendClxTransparentRun(transparentRunWidth, clxData);
				transparentRunWidth = 0;
				const uint8_t width = GetClxOpaquePixelsWidth(control);
				pixels.insert(pixels.end(), src, src + width);
				src += width;
				remainingWidth -= width;
			}
		}

		const auto skipSize = GetSkipSize(remainingWidth, static_cast<int_fast16_t>(frameWidth));
		xOffset = skipSize.xOffset;
		frameHeight += skipSize.wholeLines;
	}
	if (!pixels.empty()) {
		AppendClxPixelsOrFillRun(pixels.data(), pixels.size(), clxData);
		pixels.clear();
	}
	AppendClxTransparentRun(transparentRunWidth, clxData);

	WriteLE16(&clxData[frameHeaderPos + 4], static_cast<uint16_t>(frameHeight));
}

// One group's (or a single list's) CLX appended to clxData: its offsets are
// from the group's own start
void ConvertGroup(const uint8_t *groupBegin, uint32_t numFrames, PointerOrValue<uint16_t> widthOrWidths,
    std::vector<uint8_t> &clxData, std::vector<uint8_t> &pixels)
{
	// CLX header: frame count, frame offset for each frame, file size
	const size_t clxDataOffset = clxData.size();
	clxData.resize(clxData.size() + 4 * (2 + static_cast<size_t>(numFrames)));
	WriteLE32(&clxData[clxDataOffset], numFrames);

	const uint8_t *frameEnd = &groupBegin[LoadLE32(&groupBegin[4])];
	for (size_t frame = 1; frame <= numFrames; ++frame) {
		WriteLE32(&clxData[clxDataOffset + 4 * frame],
		    static_cast<uint32_t>(clxData.size() - clxDataOffset));

		const uint8_t *frameBegin = frameEnd;
		frameEnd = &groupBegin[LoadLE32(&groupBegin[4 * (frame + 1)])];

		const uint16_t frameWidth = widthOrWidths.HoldsPointer() ? widthOrWidths.AsPointer()[frame - 1] : widthOrWidths.AsValue();
		ConvertFrame(frameBegin, frameEnd, frameWidth, clxData, pixels);
	}

	WriteLE32(&clxData[clxDataOffset + 4 * (1 + static_cast<size_t>(numFrames))], static_cast<uint32_t>(clxData.size() - clxDataOffset));
}

// the groups of a CL2: 1 (a list) or more (a sheet: the first word is the
// offset of the first group, right after the group offsets)
uint32_t Cl2NumGroups(const uint8_t *data, size_t size)
{
	const uint32_t maybeNumFrames = LoadLE32(data);
	// If it is a number of frames, then the last frame offset will be equal to the size of the file.
	return LoadLE32(&data[maybeNumFrames * 4 + 4]) != size ? maybeNumFrames / 4 : 1;
}

} // namespace

uint16_t Cl2ToClx(const uint8_t *data, size_t size,
    PointerOrValue<uint16_t> widthOrWidths, std::vector<uint8_t> &clxData)
{
	const uint32_t numGroups = Cl2NumGroups(data, size);
	if (numGroups != 1)
		clxData.resize(4 * numGroups);

#ifdef FRANK_DIABLO
	// frank-diablo: room for the whole result at once: growing by doubling
	// needed up to three times the size, and the board has 8 MB. CLX is
	// mostly no larger than CL2, but not always (a 257 KB set grew past
	// size + 64 and doubled to 514 KB, out of memory): an eighth more
	clxData.reserve(clxData.size() + size + size / 8 + 4096);
#endif
	// Transient buffer for a contiguous run of non-transparent pixels.
	std::vector<uint8_t> pixels;
	pixels.reserve(4096);

	for (size_t group = 0; group < numGroups; ++group) {
		if (numGroups == 1) {
			ConvertGroup(data, LoadLE32(data), widthOrWidths, clxData, pixels);
		} else {
			const uint8_t *groupBegin = &data[LoadLE32(&data[group * 4])];
			WriteLE32(&clxData[4 * group], static_cast<uint32_t>(clxData.size()));
			ConvertGroup(groupBegin, LoadLE32(groupBegin), widthOrWidths, clxData, pixels);
		}
	}
	return numGroups == 1 ? 0 : static_cast<uint16_t>(numGroups);
}

#ifdef FRANK_DIABLO
// frank-diablo: one frame (see the header)
void Cl2FrameToClx(const uint8_t *frameBegin, const uint8_t *frameEnd, uint16_t frameWidth, std::vector<uint8_t> &clxData,
    std::vector<uint8_t> &pixels)
{
	ConvertFrame(frameBegin, frameEnd, frameWidth, clxData, pixels);
}

// frank-diablo: the CLX a group at a time (see the header)
uint16_t Cl2ToClxGroups(const uint8_t *data, size_t size, PointerOrValue<uint16_t> widthOrWidths,
    const std::function<bool(const uint8_t *clx, size_t n, size_t group)> &onGroup)
{
	const uint32_t numGroups = Cl2NumGroups(data, size);
	std::vector<uint8_t> pixels;
	pixels.reserve(4096);
	std::vector<uint8_t> clx;
	for (size_t group = 0; group < numGroups; ++group) {
		const uint8_t *groupBegin = numGroups == 1 ? data : &data[LoadLE32(&data[group * 4])];
		const size_t groupSize = numGroups == 1 ? size
		    : (group + 1 < numGroups ? LoadLE32(&data[(group + 1) * 4]) : size) - LoadLE32(&data[group * 4]);
		clx.clear();
		clx.reserve(groupSize + groupSize / 8 + 1024);
		ConvertGroup(groupBegin, LoadLE32(groupBegin), widthOrWidths, clx, pixels);
		if (!onGroup(clx.data(), clx.size(), group))
			return 0;
	}
	return numGroups == 1 ? 0 : static_cast<uint16_t>(numGroups);
}
#endif

} // namespace devilution
