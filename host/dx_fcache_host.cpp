/*
 * frank-diablo — host test build: the flash asset cache (dx_fcache.h) in
 * a RAM arena, so the engine's cache paths run on the host too. The arena
 * is "flash": delete/free of a pointer in it only releases the entry.
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>
#include <vector>

#include "dx_fcache.h"

namespace {

constexpr size_t ArenaSize = 9980u << 10; // as the board: 0xFBF000 - 0x600000
uint8_t *arena;
size_t used;
struct Entry {
	std::string key;
	size_t off, size;
	int live;
};
std::vector<Entry> entries;

} // namespace

extern "C" void dx_fcache_init(uint32_t) { arena = static_cast<uint8_t *>(std::malloc(ArenaSize)); }

extern "C" bool dx_fcache_owns(const void *p)
{
	return arena != nullptr && p >= arena && p < arena + ArenaSize;
}

extern "C" const void *dx_fcache_get(const char *key, uint32_t *size)
{
	for (Entry &e : entries)
		if (e.key == key) {
			e.live++;
			if (size != nullptr) *size = static_cast<uint32_t>(e.size);
			return arena + e.off;
		}
	return nullptr;
}

extern "C" const void *dx_fcache_put(const char *key, const void *data, uint32_t size)
{
	if (arena == nullptr || used + size + 64 > ArenaSize)
		return nullptr;
	const size_t off = (used + 63) & ~size_t { 63 };
	std::memcpy(arena + off, data, size);
	used = off + size;
	entries.push_back({ key, off, size, 1 });
	return arena + off;
}

extern "C" void dx_fcache_release(const void *p)
{
	for (Entry &e : entries)
		if (p >= arena + e.off && p < arena + e.off + e.size && e.live > 0) {
			e.live--;
			return;
		}
}

extern "C" void dx_fcache_report(void)
{
	int live = 0;
	size_t liveBytes = 0;
	for (const Entry &e : entries)
		if (e.live > 0) {
			live++;
			liveBytes += e.size;
		}
	std::printf("fcache: %zu entries (%d in use, %zu KB), %zu KB of %zu KB\n", entries.size(), live, liveBytes / 1024, used / 1024, ArenaSize / 1024);
	if (std::getenv("DX_FCLIST") != nullptr)
		for (const Entry &e : entries)
			if (e.live > 0) std::printf("  live %6zu KB %s\n", e.size / 1024, e.key.c_str());
}

extern "C" void dx_fcache_wipe(void) {}

namespace {
std::string wkey;
std::vector<uint8_t> wbuf;
uint32_t wmax;
bool wopen;
} // namespace

extern "C" bool dx_fcache_begin(const char *key, uint32_t max_size)
{
	if (wopen || arena == nullptr || used + max_size + 64 > ArenaSize)
		return false;
	if (getenv("DX_NO_STREAM") != nullptr)
		return false; // (the monster sets' fallback: separate buffers, monster.cpp)
	wopen = true;
	wkey = key;
	wbuf.clear();
	wmax = max_size;
	return true;
}

extern "C" bool dx_fcache_write(const void *data, uint32_t size)
{
	if (!wopen || wbuf.size() + size > wmax) {
		wopen = false;
		return false;
	}
	wbuf.insert(wbuf.end(), static_cast<const uint8_t *>(data), static_cast<const uint8_t *>(data) + size);
	return true;
}

extern "C" void dx_fcache_patch(uint32_t offset, const void *data, uint32_t size)
{
	if (wopen && offset + size <= wbuf.size())
		std::memcpy(wbuf.data() + offset, data, size);
}

extern "C" void dx_fcache_abort(void) { wopen = false; }

extern "C" const void *dx_fcache_finish(uint32_t *size)
{
	if (!wopen)
		return nullptr;
	wopen = false;
	if (size != nullptr) *size = static_cast<uint32_t>(wbuf.size());
	return dx_fcache_put(wkey.c_str(), wbuf.data(), static_cast<uint32_t>(wbuf.size()));
}

// delete of a cached pointer: released, not freed
void operator delete(void *p) noexcept
{
	if (dx_fcache_owns(p)) {
		dx_fcache_release(p);
		return;
	}
	std::free(p);
}
void operator delete[](void *p) noexcept { operator delete(p); }
void operator delete(void *p, size_t) noexcept { operator delete(p); }
void operator delete[](void *p, size_t) noexcept { operator delete(p); }
extern "C" { bool dx_fcache_verbose; }
extern "C" void dx_fcache_list(void) {}

extern "C" void dx_fcache_level_start(void) {}
extern "C" void dx_clean_copy(const void *, size_t) {}
