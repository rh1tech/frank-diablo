// Modified for frank-diablo (RP2350 port), 2026. Changes are marked "frank-diablo:".
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include <functional>
#include <memory>
#include <vector>

#include "engine/clx_sprite.hpp"
#include "utils/pointer_value_union.hpp"

namespace devilution {

/**
 * @brief Converts CL2 to CLX in-place.
 *
 * @return uint16_t The number of lists in a sheet if it is a sheet, 0 otherwise.
 */
uint16_t Cl2ToClx(const uint8_t *data, size_t size,
    PointerOrValue<uint16_t> widthOrWidths, std::vector<uint8_t> &clxData);

#ifdef FRANK_DIABLO
/**
 * frank-diablo: the CLX a group (a direction) at a time, each handed to
 * onGroup (its offsets from its own start; false stops). A sheet's group
 * table (4 bytes a group, each group's offset from the sheet's start) is the
 * caller's. In pieces of a group (Diablo's sets: up to 100 KB) instead of one
 * vector of the whole (720 KB and its doubling): a fragmented PSRAM has
 * those, and not always the whole.
 *
 * @return uint16_t The number of lists in a sheet if it is a sheet, 0 otherwise.
 */
uint16_t Cl2ToClxGroups(const uint8_t *data, size_t size, PointerOrValue<uint16_t> widthOrWidths,
    const std::function<bool(const uint8_t *clx, size_t n, size_t group)> &onGroup);

/* frank-diablo: one CL2 frame [frameBegin, frameEnd) as CLX (its header and
 * runs) appended to clxData; pixels is scratch, kept between calls */
void Cl2FrameToClx(const uint8_t *frameBegin, const uint8_t *frameEnd, uint16_t frameWidth, std::vector<uint8_t> &clxData,
    std::vector<uint8_t> &pixels);

/* the whole CLX in one exact buffer, the CL2 freed before it is taken */
inline OwnedClxSpriteListOrSheet Cl2ToClx(std::unique_ptr<uint8_t[]> &&data, size_t size, PointerOrValue<uint16_t> widthOrWidths)
{
#ifndef __arm__
	std::vector<uint8_t> whole; // the host: the one-piece conversion, to compare
	Cl2ToClx(data.get(), size, widthOrWidths, whole);
#endif
	std::vector<std::unique_ptr<uint8_t[]>> groups;
	std::vector<size_t> sizes;
	size_t total = 0;
	const uint16_t numLists = Cl2ToClxGroups(data.get(), size, widthOrWidths, [&](const uint8_t *clx, size_t n, size_t) {
		groups.emplace_back(new uint8_t[n]);
		memcpy(groups.back().get(), clx, n);
		sizes.push_back(n);
		total += n;
		return true;
	});
	data = nullptr;
	const size_t table = numLists == 0 ? 0 : 4 * static_cast<size_t>(numLists);
	data = std::unique_ptr<uint8_t[]>(new uint8_t[table + total]);
	size_t pos = table;
	for (size_t g = 0; g < groups.size(); g++) {
		if (table != 0) {
			const uint32_t off = static_cast<uint32_t>(pos);
			memcpy(&data[4 * g], &off, 4); // little-endian, as WriteLE32
		}
		memcpy(&data[pos], groups[g].get(), sizes[g]);
		pos += sizes[g];
		groups[g] = nullptr;
	}
#ifndef __arm__
	std::printf("CL2CHECK %s (%u bytes)\n", whole.size() == table + total && memcmp(whole.data(), data.get(), whole.size()) == 0 ? "same" : "DIFFERENT",
	    static_cast<unsigned>(table + total));
#endif
	return OwnedClxSpriteListOrSheet { std::move(data), numLists };
}
#else
inline OwnedClxSpriteListOrSheet Cl2ToClx(std::unique_ptr<uint8_t[]> &&data, size_t size, PointerOrValue<uint16_t> widthOrWidths)
{
	std::vector<uint8_t> clxData;
	const uint16_t numLists = Cl2ToClx(data.get(), size, widthOrWidths, clxData);
	data = nullptr;
	data = std::unique_ptr<uint8_t[]>(new uint8_t[clxData.size()]);
	memcpy(&data[0], clxData.data(), clxData.size());
	return OwnedClxSpriteListOrSheet { std::move(data), numLists };
}
#endif

} // namespace devilution
