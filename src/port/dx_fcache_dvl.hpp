/*
 * frank-diablo — Diablo (devilutionX) for RP2350
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The flash asset cache (dx_fcache.h) for the engine's sprite loaders
 * (included by the engine under FRANK_DIABLO). Sprites in the cache are
 * owned through the usual unique_ptr<uint8_t[]>: delete[] of a pointer in
 * the cache only releases it (dx_malloc.c / the host's operator delete).
 */

#pragma once

#include <cstdio>
#include <cstring>
#include <new>
#include <memory>
#include <optional>

#include "dx_fcache.h"
#include "engine/clx_sprite.hpp"
#include "utils/pointer_value_union.hpp"

namespace devilution {

/* Assets drawn from PSRAM rather than flash, while the heap has room
 * ("ramcopy on|off"): the PSRAM's clock is the higher of the two on the
 * shared QSPI bus (the dungeon tiles: 37 -> 47 fps in cathedral 1). A copy
 * of the cached data, or NULL (no room: used in place in flash). */
extern "C" int dx_assets_in_ram;
extern "C" size_t dx_heap_psram_free(void);
// 2.5 MB: what the rest of a level's load may still need once its tiles are
// copied (the monster sets converted in PSRAM when the flash cache has no
// room: raw, CLX and the copy). 1.5 MB, measured before the sprite arena
// took 1 MB of the heap, left 0.3 MB at a load's peak: a game loaded again
// and again ran out of memory (a HardFault in Cl2ToClx)
constexpr size_t DxRamReserve = 5u << 19;

/* a copy into the PSRAM written back from the XIP cache at once: the view's
 * tiles and sprites are streamed in past the cache (scrollrt.cpp's
 * prefetch), which would read the PSRAM's stale bytes under lines still
 * dirty in the cache */
extern "C" void dx_clean_copy(const void *p, size_t size); // dx_fcache.c
inline void DxCleanCopy(const void *p, size_t size) { dx_clean_copy(p, size); }

/* the long-lived sprites drawn every frame: the missiles (loaded once, at
 * the start of a game: low in the heap, they stay) and the hero's
 * animations (loaded during play: their own arena, dx_persist_malloc) */
extern "C" void *dx_persist_malloc(size_t n);

inline uint8_t *DxPersistCopy(const char *key, const void *cached, size_t size)
{
	if (!dx_assets_in_ram)
		return nullptr;
	uint8_t *copy = nullptr;
	if (std::strstr(key, "plrgfx\\") != nullptr)
		copy = static_cast<uint8_t *>(dx_persist_malloc(size));
	else if (std::strstr(key, "missiles\\") != nullptr && size + DxRamReserve <= dx_heap_psram_free())
		copy = new (std::nothrow) uint8_t[size];
	if (copy != nullptr) {
		std::memcpy(copy, cached, size);
		DxCleanCopy(copy, size);
	}
	return copy;
}

/* only what a level owns (its tiles, monsters, objects: freed together at
 * the next level change); sprites loaded during play and kept (the hero's
 * animations) would split the heap */
inline bool DxLevelAsset(const char *key)
{
	return std::strstr(key, "levels\\") != nullptr || std::strstr(key, "objects\\") != nullptr || std::strstr(key, "monsters\\") != nullptr;
}

inline uint8_t *DxRamCopy(const void *cached, size_t size)
{
	if (!dx_assets_in_ram)
		return nullptr;
	if (size + DxRamReserve > dx_heap_psram_free()) {
		std::printf("ramcopy: no room for %u KB (%u KB free)\n", static_cast<unsigned>(size / 1024), static_cast<unsigned>(dx_heap_psram_free() / 1024));
		return nullptr;
	}
	auto *copy = new (std::nothrow) uint8_t[size];
	if (copy != nullptr) {
		std::memcpy(copy, cached, size);
		DxCleanCopy(copy, size);
	}
	return copy;
}

/* "cl2:monsters\\x.cl2:96"; empty when the widths vary per frame (not cached) */
inline bool DxFcacheKey(char *out, size_t n, const char *kind, const char *path, PointerOrValue<uint16_t> widths)
{
	if (widths.HoldsPointer())
		return false;
	std::snprintf(out, n, "%s:%s:%u", kind, path, static_cast<unsigned>(widths.AsValue()));
	return true;
}

inline std::optional<OwnedClxSpriteListOrSheet> DxFcacheLookup(const char *key)
{
	uint32_t size;
	const void *p = dx_fcache_get(key, &size);
	if (p == nullptr)
		return std::nullopt;
	if (uint8_t *copy = DxLevelAsset(key) ? DxRamCopy(p, size) : DxPersistCopy(key, p, size)) {
		dx_fcache_release(p);
		return OwnedClxSpriteListOrSheet::FromBuffer(std::unique_ptr<uint8_t[]>(copy), size);
	}
	return OwnedClxSpriteListOrSheet::FromBuffer(
	    std::unique_ptr<uint8_t[]>(static_cast<uint8_t *>(const_cast<void *>(p))), size);
}

/* the sprites, moved to the cache when they fit there */
inline OwnedClxSpriteListOrSheet DxFcacheStore(const char *key, OwnedClxSpriteListOrSheet &&sprites)
{
	const ClxSpriteListOrSheet view { sprites };
	const uint8_t *data = view.isSheet() ? view.sheet().data() : view.list().data();
	const size_t size = view.dataSize();
	const uint16_t numLists = sprites.numLists();
	const void *p = dx_fcache_put(key, data, static_cast<uint32_t>(size));
	if (p == nullptr)
		return std::move(sprites);
	if (dx_assets_in_ram && DxLevelAsset(key) && DxRamReserve <= dx_heap_psram_free()) {
		dx_fcache_release(p); // stored for the next time; this time the RAM copy
		return std::move(sprites);
	}
	return OwnedClxSpriteListOrSheet { std::unique_ptr<uint8_t[]>(static_cast<uint8_t *>(const_cast<void *>(p))), numLists };
}

/* a plain file (dungeon tiles): the cached copy, or the file loaded and
 * stored */
template <typename T>
std::unique_ptr<T[]> DxFcacheFile(const char *path, size_t *outSize, std::unique_ptr<T[]> (*load)(const char *, size_t *))
{
	char key[64];
	std::snprintf(key, sizeof(key), "file:%s", path);
	uint32_t size;
	if (const void *p = dx_fcache_get(key, &size)) {
		if (outSize != nullptr)
			*outSize = size / sizeof(T);
		return std::unique_ptr<T[]>(static_cast<T *>(const_cast<void *>(p)));
	}
	size_t n = 0;
	std::unique_ptr<T[]> data = load(path, &n);
	if (outSize != nullptr)
		*outSize = n;
	if (data == nullptr)
		return data;
	if (const void *p = dx_fcache_put(key, data.get(), static_cast<uint32_t>(n * sizeof(T))))
		return std::unique_ptr<T[]>(static_cast<T *>(const_cast<void *>(p)));
	return data;
}

/* The dungeon tiles: the cached copy, or the file loaded and stored. Moved
 * to PSRAM at the end of the level's load (DxPromoteDungeonCels), when there
 * is still room: copied first, they took the PSRAM level 16's monster sets
 * then needed (and the save of its state on leaving it ran out of memory) */
inline size_t DxDungeonCelsBytes;
template <typename T>
std::unique_ptr<T[]> DxDungeonCels(const char *path, std::unique_ptr<T[]> (*load)(const char *, size_t *))
{
	size_t n = 0;
	std::unique_ptr<T[]> data = DxFcacheFile<T>(path, &n, load);
	DxDungeonCelsBytes = n * sizeof(T);
	return data;
}

/* the level loaded: its tiles into PSRAM when the rest left room for them */
template <typename T>
void DxPromoteDungeonCels(std::unique_ptr<T[]> &cels)
{
	if (cels == nullptr || !dx_fcache_owns(cels.get()))
		return;
	if (uint8_t *copy = DxRamCopy(cels.get(), DxDungeonCelsBytes))
		cels.reset(reinterpret_cast<T *>(copy)); // the cached one's release lets the entry go
}

} // namespace devilution
