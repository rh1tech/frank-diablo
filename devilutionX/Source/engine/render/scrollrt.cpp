// Modified for frank-diablo (RP2350 port), 2026. Changes are marked "frank-diablo:".
/**
 * @file scrollrt.cpp
 *
 * Implementation of functionality for rendering the dungeons, monsters and calling other render routines.
 */
#include "engine/render/scrollrt.h"

#include <cstdint>
#ifdef FRANK_DIABLO
#include <bitset> // frank-diablo: DxMissileTiles
#endif

#include "DiabloUI/ui_flags.hpp"
#include "automap.h"
#include "controls/plrctrls.h"
#include "cursor.h"
#include "dead.h"
#include "doom.h"
#include "engine/backbuffer_state.hpp"
#include "engine/dx.h"
#include "engine/render/clx_render.hpp"
#include "engine/render/dun_render.hpp"
#include "engine/render/primitive_render.hpp"
#include "engine/render/text_render.hpp"
#include "engine/trn.hpp"
#include "error.h"
#include "gmenu.h"
#include "help.h"
#include "hwcursor.hpp"
#include "init.h"
#include "inv.h"
#include "lighting.h"
#include "minitext.h"
#include "missiles.h"
#include "nthread.h"
#include "options.h"
#include "panels/charpanel.hpp"
#include "plrmsg.h"
#include "qol/chatlog.h"
#include "qol/floatingnumbers.h"
#include "qol/itemlabels.h"
#include "qol/monhealthbar.h"
#include "qol/stash.h"
#include "qol/xpbar.h"
#include "stores.h"
#include "towners.h"
#include "utils/bitset2d.hpp"
#include "utils/display.h"
#include "utils/endian_read.hpp"
#include "utils/log.hpp"
#include "utils/str_cat.hpp"

#ifndef USE_SDL1
#include "controls/touch/renderers.h"
#endif

#ifdef _DEBUG
#include "debug.h"
#endif

#ifdef DUN_RENDER_STATS
#include "utils/format_int.hpp"
#endif

#ifdef FRANK_DIABLO
// frank-diablo: band drawing (src/port/plat_frank.c)
extern "C" int dx_band_rows(void);
extern "C" void dx_wait_beam_clear(int y, int h);
// the view drawn by both cores (src/port/plat_frank.c): the rows of core 1's
// strip (0: one core), and the hand-over
extern "C" int dx_render_split(void);
extern "C" void dx_core1_run(void (*fn)(void *), void *arg);
extern "C" void dx_core1_wait(void);
// the copy of the last frame to the screen must be over (src/port/plat_frank.c)
extern "C" void dx_frame_begin(void);
// the cursor laid over the scan-out (src/port/plat_frank.c)
extern "C" bool dx_cursor_overlay(void);
extern "C" bool dx_cursor_buffers(int w, int h, uint8_t **pixels, uint8_t **scratch, uint8_t **mask);
extern "C" void dx_cursor_show(const uint8_t *pixels, const uint8_t *mask, int x, int y, int w, int h);
// the next band for this core to draw (not taken yet, the scan outside it;
// waits if need be), -1 when none is left; the cores drawing the bands
extern "C" int dx_band_take(int n, const int *y, const int *h, volatile uint8_t *taken, int top, int first);
extern "C" int dx_band_cores(void);
extern "C" void dx_lock(void);
extern "C" void dx_unlock(void);
// the panel drawn while the scan stays out of it (src/port/plat_frank.c)
extern "C" void dx_panel_begin(int y, int h);
extern "C" void dx_panel_end(void);
extern "C" bool dx_panel_ready(int y, int h);
// heavy scenes: 0 full quality, 1-2 fewer missile sprites drawn (src/port/plat_frank.c)
extern "C" int dx_quality_level(void);
// "perf" phases (src/port/plat_frank.c)
extern "C" uint32_t dx_time_us(void);
extern "C" void dx_phase_add(int phase, uint32_t us);
#endif

namespace devilution {

#ifdef FRANK_DIABLO
extern Rectangle UIRectangle; // frank-diablo: utils/display.cpp (DxDrawBandOverlay)
extern bool DxTextCull;        // frank-diablo: engine/render/text_render.cpp
extern Rectangle MainPanel, LeftPanel, RightPanel; // frank-diablo: control.cpp (DxDrawBandOverlay)
extern int DxAutomapShiftY;                        // frank-diablo: automap.cpp
void DxEndItemLabels();                            // frank-diablo: qol/itemlabels.cpp
bool DxPlrMsgVisible();                            // frank-diablo: plrmsg.cpp
bool DxFloatingNumbersActive();                    // frank-diablo: qol/floatingnumbers.cpp
/* frank-diablo: the top of the band of the view being drawn into
 * (DxDrawBandOverlay), for what places itself from the screen's size
 * rather than from the moved rectangles; 0 otherwise */
int DxBandShiftY;
#endif

/**
 * Specifies the current light entry.
 */
int LightTableIndex;
#ifdef FRANK_DIABLO
// frank-diablo: the view is drawn by both cores at once (two strips): the
// state the drawing changes as it goes is one per core
int DxLightTableIndex1;
extern "C" int dx_core_num(void);
#define LightTableIndex (*(dx_core_num() == 0 ? &LightTableIndex : &DxLightTableIndex1))
#endif

#ifdef FRANK_DIABLO
/* frank-diablo: the view recorded once, drawn per band. The bands
 * (DrawGame) each used to walk the dungeon again for everything that can
 * reach them; now one walk records the drawing calls (a display list:
 * where, which tile or sprite, which light or colour table) and each band
 * replays the calls that touch its rows, clipped to them: the same pixels,
 * at about the cost of drawing the view once. */
// once a frame, not per pixel: from flash (SRAM is short)
#if defined(__arm__)
#define DX_FLASH_CODE __attribute__((section(".flashtext.scrollrt"), noinline))
#else
#define DX_FLASH_CODE
#endif

struct DxOp {
	int16_t x, y;   // in the view
	int16_t y0, y1; // the rows it can touch
	uint8_t kind, aux;
	uint8_t slot; // a tile's place in the tile cache this frame (DxTileCachePlan), 0xFF: none
	uint16_t block; // LevelCelBlock
	const uint8_t *tbl;
	alignas(4) unsigned char sprite[sizeof(ClxSprite)];
};
enum : uint8_t { DxOpTile, DxOpClx, DxOpClxTRN, DxOpBlended, DxOpBlendedTRN, DxOpOutline, DxOpBlackTile };
constexpr int DxMaxOps = 4096;
constexpr int DxMaxBands = 16;
DxOp DxOps[DxMaxOps];
uint16_t DxBandOps[DxMaxOps * 3];
int DxNumOps;
bool DxRecording, DxRecordOverflow;
int DxBandFirst[DxMaxBands + 1];

DxOp *DxNewOp(uint8_t kind, Point p, int top, int bottom)
{
	if (DxNumOps >= DxMaxOps) {
		DxRecordOverflow = true;
		return nullptr;
	}
	DxOp &op = DxOps[DxNumOps++];
	op.kind = kind;
	op.slot = 0xFF;
	op.x = static_cast<int16_t>(p.x);
	op.y = static_cast<int16_t>(p.y);
	op.y0 = static_cast<int16_t>(std::clamp(top, -32000, 32000));
	op.y1 = static_cast<int16_t>(std::clamp(bottom, -32000, 32000));
	return &op;
}

void DxRecordSprite(uint8_t kind, Point p, ClxSprite clx, const uint8_t *tbl, uint8_t aux)
{
	// drawn upwards from p (the bottom left), an outline one pixel around
	if (DxOp *op = DxNewOp(kind, p, p.y - clx.height() - 1, p.y + 1)) {
		op->tbl = tbl;
		op->aux = aux;
		std::memcpy(op->sprite, &clx, sizeof(ClxSprite));
	}
}

void DxRenderTile(const Surface &out, Point p, LevelCelBlock block, MaskType mask, const uint8_t *tbl)
{
	if (!DxRecording)
		return (RenderTile)(out, p, block, mask, tbl);
	if (DxOp *op = DxNewOp(DxOpTile, p, p.y - 32, p.y)) {
		std::memcpy(&op->block, &block, sizeof(op->block));
		op->aux = static_cast<uint8_t>(mask);
		op->tbl = tbl;
	}
}
void DxClxDraw(const Surface &out, Point p, ClxSprite clx)
{
	if (!DxRecording)
		return (ClxDraw)(out, p, clx);
	DxRecordSprite(DxOpClx, p, clx, nullptr, 0);
}
void DxClxDrawTRN(const Surface &out, Point p, ClxSprite clx, const uint8_t *trn)
{
	if (!DxRecording)
		return (ClxDrawTRN)(out, p, clx, trn);
	DxRecordSprite(DxOpClxTRN, p, clx, trn, 0);
}
void DxClxDrawBlended(const Surface &out, Point p, ClxSprite clx)
{
	if (!DxRecording)
		return (ClxDrawBlended)(out, p, clx);
	DxRecordSprite(DxOpBlended, p, clx, nullptr, 0);
}
void DxClxDrawBlendedTRN(const Surface &out, Point p, ClxSprite clx, const uint8_t *trn)
{
	if (!DxRecording)
		return (ClxDrawBlendedTRN)(out, p, clx, trn);
	DxRecordSprite(DxOpBlendedTRN, p, clx, trn, 0);
}
void DxClxDrawOutlineSkipColorZero(const Surface &out, uint8_t col, Point p, ClxSprite clx)
{
	if (!DxRecording)
		return (ClxDrawOutlineSkipColorZero)(out, col, p, clx);
	DxRecordSprite(DxOpOutline, p, clx, nullptr, col);
}
void DxBlackTile(const Surface &out, int sx, int sy)
{
	if (!DxRecording)
		return (world_draw_black_tile)(out, sx, sy);
	DxNewOp(DxOpBlackTile, { sx, sy }, sy - 32, sy);
}
#define RenderTile(...) DxRenderTile(__VA_ARGS__)
#define ClxDraw(...) DxClxDraw(__VA_ARGS__)
#define ClxDrawTRN(...) DxClxDrawTRN(__VA_ARGS__)
#define ClxDrawBlended(...) DxClxDrawBlended(__VA_ARGS__)
#define ClxDrawBlendedTRN(...) DxClxDrawBlendedTRN(__VA_ARGS__)
#define ClxDrawOutlineSkipColorZero(...) DxClxDrawOutlineSkipColorZero(__VA_ARGS__)
#define world_draw_black_tile(...) DxBlackTile(__VA_ARGS__)

/* the bands' lists of the recorded calls, in order (bands of rows
 * [y[i], y[i] + h[i]) of the view); false when there were too many */
extern uint32_t DxTileSeen[4096 / 32];
bool DxTileSource(const DxOp &op, const uint8_t *&src, uint32_t &size);

/* The tile cache: a frame's most used tiles (the same floor and wall tiles
 * come back four times a frame on average, each streamed again: 550 KB a
 * frame through the QSPI bus for 250 KB of distinct tiles) kept in SRAM for
 * the frame. Chosen once a frame from the recorded view (the most uses per
 * byte, used twice or more), each streamed into its place at its first use
 * as any tile is, and drawn from there at the others with no wait. */
#if defined(__arm__)
// the SRAM left between the .bss and the main stack (memmap_diablo.ld)
extern "C" uint32_t __dx_tcache_start[], __dx_tcache_end[];
#define DxTileCache __dx_tcache_start
#define DX_TILE_CACHE_WORDS static_cast<uint32_t>(__dx_tcache_end - __dx_tcache_start)
#else
#define DX_TILE_CACHE_WORDS (24576 / 4)
uint32_t DxTileCache[DX_TILE_CACHE_WORDS];
#endif
constexpr int DxMaxSlots = 96;
struct DxCacheSlot {
	uint16_t word;  // where in DxTileCache
	uint8_t offset; // the tile's first byte in its first word (its address & 3)
	uint8_t loaded;
};
#if defined(__arm__)
__attribute__((section(".dx_sram_bss")))
#endif
DxCacheSlot DxSlots[DxMaxSlots];
extern "C" {
uint32_t dx_stat_cache_hits, dx_stat_cache_saved, dx_stat_cache_tiles;
int dx_tile_cache = 1; // "tcache on|off" (src/port/plat_frank.c)
}

void DxTileCachePlan(int n, const int *y, const int *h)
{
	// (in SRAM: run from flash its code fetches competed with the tile stream)
	static uint16_t uses[4096];
	static uint16_t sizes[4096];
	static uint8_t slotOf[4096];
	static uint8_t offsets[4096];
	static uint16_t frames[4096];
	if (!dx_tile_cache)
		return;
	const int bottom = y[0] + h[0];
	const int band = h[0];
	const auto bandOf = [&](int row) {
		const int b = (bottom - 1 - row) / band;
		return b < 0 ? 0 : b >= n ? n - 1 : b;
	};
	int m = 0;
	for (int k = 0; k < DxNumOps; k++) {
		const DxOp &op = DxOps[k];
		if (op.kind != DxOpTile || op.y1 < 0 || op.y0 >= bottom)
			continue;
		const uint8_t *src;
		uint32_t size;
		if (!DxTileSource(op, src, size))
			continue;
		const uint16_t f = LevelCelBlock { op.block }.frame();
		if (f >= 4096)
			continue;
		if (uses[f] == 0) {
			frames[m++] = f;
			offsets[f] = static_cast<uint8_t>(reinterpret_cast<uintptr_t>(src) & 3);
			sizes[f] = static_cast<uint16_t>(size + offsets[f]);
		}
		uses[f] += static_cast<uint16_t>(bandOf(op.y0) - bandOf(op.y1) + 1);
	}
	// the most uses per byte first; once-used tiles gain nothing
	std::sort(frames, frames + m, [](uint16_t a, uint16_t b) { return uses[a] * sizes[b] > uses[b] * sizes[a]; });
	uint32_t words = 0;
	int slots = 0;
	for (int i = 0; i < m; i++) {
		const uint16_t f = frames[i];
		slotOf[f] = 0xFF;
		const uint32_t need = (sizes[f] + 3u) / 4u;
		if (uses[f] < 2 || slots >= DxMaxSlots || words + need > DX_TILE_CACHE_WORDS)
			continue;
		DxSlots[slots].word = static_cast<uint16_t>(words);
		DxSlots[slots].loaded = 0;
		slotOf[f] = static_cast<uint8_t>(slots++);
		words += need;
		dx_stat_cache_saved += static_cast<uint32_t>(uses[f] - 1) * sizes[f];
	}
	dx_stat_cache_tiles += static_cast<uint32_t>(slots);
	for (int k = 0; k < DxNumOps; k++) {
		DxOp &op = DxOps[k];
		if (op.kind != DxOpTile)
			continue;
		const uint16_t f = LevelCelBlock { op.block }.frame();
		if (f >= 4096 || uses[f] == 0)
			continue;
		op.slot = slotOf[f];
		if (op.slot != 0xFF)
			DxSlots[op.slot].offset = offsets[f];
	}
	for (int i = 0; i < m; i++)
		uses[frames[i]] = 0;
}

bool DxIndexBands(int n, const int *y, const int *h)
{
	std::memset(DxTileSeen, 0, sizeof(DxTileSeen)); // ("perf": the distinct tiles of a frame)
	if (DxRecordOverflow || n > DxMaxBands || n <= 0)
		return false;
	// the bands are laid out from the bottom (DrawGame), h[0] rows each but
	// the topmost: a row's band by division
	const int bottom = y[0] + h[0];
	const int band = h[0];
	const auto bandOf = [&](int row) {
		const int b = (bottom - 1 - row) / band;
		return b < 0 ? 0 : b >= n ? n - 1 : b;
	};
	int count[DxMaxBands] = {};
	for (int k = 0; k < DxNumOps; k++) {
		const DxOp &op = DxOps[k];
		if (op.y1 < 0 || op.y0 >= bottom)
			continue;
		for (int b = bandOf(op.y1); b <= bandOf(op.y0); b++)
			count[b]++;
	}
	DxTileCachePlan(n, y, h);
	int total = 0;
	for (int b = 0; b < n; b++) {
		DxBandFirst[b] = total;
		total += count[b];
	}
	DxBandFirst[n] = total;
	if (total > static_cast<int>(sizeof(DxBandOps) / sizeof(DxBandOps[0])))
		return false;
	int fill[DxMaxBands];
	for (int b = 0; b < n; b++)
		fill[b] = DxBandFirst[b];
	for (int k = 0; k < DxNumOps; k++) {
		const DxOp &op = DxOps[k];
		if (op.y1 < 0 || op.y0 >= bottom)
			continue;
		for (int b = bandOf(op.y1); b <= bandOf(op.y0); b++)
			DxBandOps[fill[b]++] = static_cast<uint16_t>(k);
	}
	(void)y;
	return true;
}

/* The tiles' data streamed ahead into SRAM by DMA (src/port/plat_frank.c),
 * two buffers: the next tile's while this one is drawn (core 0). */
extern "C" void dx_prefetch(void *dst, const void *src, uint32_t words);
extern "C" void dx_prefetch_wait(void);
extern "C" int dx_view_replay, dx_tile_prefetch, dx_band_interlace; // "replay", "prefetch", "interlace" (src/port/plat_frank.c)
extern "C" int dx_sprite_prefetch; // "sprefetch on|off" (src/port/plat_frank.c)
// 1600 bytes the biggest tile (32 x 32 and the runs' bytes); the sprites'
// frames (DxOpClx...) streamed too when they fit: most of a monster's,
// the hero's, the missiles'. In the XIP cache a sprite came in 8 bytes a
// miss, each a QSPI command; streamed, in one burst
#ifndef DX_PREFETCH_WORDS
#define DX_PREFETCH_WORDS 400
#endif
constexpr uint32_t DxTileBufWords = DX_PREFETCH_WORDS;
#if defined(__arm__)
__attribute__((section(".dx_sram_bss")))
#endif
uint32_t DxTileBuf[2][DxTileBufWords];

/* the data of tile op k; false when too big for a buffer */
bool DxTileSource(const DxOp &op, const uint8_t *&src, uint32_t &size)
{
	if (op.kind != DxOpTile) {
		// a sprite's frame, its header and pixels, when it is in flash or
		// PSRAM (the QSPI bus: in SRAM it needs no stream)
		const ClxSprite &clx = *reinterpret_cast<const ClxSprite *>(op.sprite);
		src = clx.dxData();
		size = static_cast<uint32_t>(clx.pixelData() - src) + clx.pixelDataSize();
		const uintptr_t a = reinterpret_cast<uintptr_t>(src);
		return a >= 0x10000000u && a < 0x12000000u && size + 3 <= DxTileBufWords * 4;
	}
	const auto *table = reinterpret_cast<const uint32_t *>(pDungeonCels.get());
	const uint16_t frame = LevelCelBlock { op.block }.frame();
	src = reinterpret_cast<const uint8_t *>(&pDungeonCels[SDL_SwapLE32(table[frame])]);
	size = SDL_SwapLE32(table[frame + 1]) - SDL_SwapLE32(table[frame]);
	return size + 3 <= DxTileBufWords * 4;
}

/* "perf": what the tile stream carried (per frame, summed by plat_frank.c) */
extern "C" {
uint32_t dx_stat_tile_ops, dx_stat_tile_bytes, dx_stat_tiles_distinct, dx_stat_sprite_ops;
}
uint32_t DxTileSeen[4096 / 32]; // the tile frames streamed this frame (frames under 4096)
uint32_t DxTileSeenFrame;

bool DxPendingToCache; // the stream in flight fills a tile cache slot (not buffer buf)

/* starts the copy of the next tile op at or after band index i, into
 * buffer buf (or its tile cache slot); its band index, or -1 */
int DxPrefetchFrom(int i, int end, int buf, int &offset)
{
	for (; i < end; i++) {
		const DxOp &op = DxOps[DxBandOps[i]];
		// the tiles, and the sprites drawn as they are (an outline is cached by
		// the sprite's address: not from a buffer)
		if (op.kind != DxOpTile && (!dx_sprite_prefetch || op.kind == DxOpOutline || op.kind == DxOpBlackTile))
			continue;
		if (op.kind == DxOpTile && op.slot != 0xFF && DxSlots[op.slot].loaded)
			continue; // in the tile cache: nothing to stream
		const uint8_t *src;
		uint32_t size;
		if (!DxTileSource(op, src, size))
			continue; // drawn in place
		const uintptr_t a = reinterpret_cast<uintptr_t>(src);
		offset = static_cast<int>(a & 3);
		if (op.kind == DxOpTile) {
			dx_stat_tile_ops++;
			dx_stat_tile_bytes += size;
			const uint16_t f = LevelCelBlock { op.block }.frame();
			if (f < 4096 && !(DxTileSeen[f / 32] & (1u << (f % 32)))) {
				DxTileSeen[f / 32] |= 1u << (f % 32);
				dx_stat_tiles_distinct++;
			}
		} else {
			dx_stat_sprite_ops++;
		}
		DxPendingToCache = op.kind == DxOpTile && op.slot != 0xFF;
		uint32_t *dst = DxPendingToCache ? &DxTileCache[DxSlots[op.slot].word] : DxTileBuf[buf];
		dx_prefetch(dst, reinterpret_cast<const void *>(a & ~uintptr_t { 3 }), (size + static_cast<uint32_t>(offset) + 3) / 4);
		return i;
	}
	return -1;
}

/* band b (rows [y, y + h) of view) drawn from the list */
void DxReplayBand(const Surface &view, int b, int y, int h)
{
	const Surface out = view.subregionY(y, h);
	const int end = DxBandFirst[b + 1];
	const bool prefetch = dx_core_num() == 0 && dx_tile_prefetch;
	int buf = 0, offset = 0;
	int pending = prefetch ? DxPrefetchFrom(DxBandFirst[b], end, buf, offset) : -1;
	for (int i = DxBandFirst[b]; i < end; i++) {
		const DxOp &op = DxOps[DxBandOps[i]];
		const Point p { op.x, op.y - y };
		const ClxSprite *clxp = reinterpret_cast<const ClxSprite *>(op.sprite);
		alignas(4) unsigned char streamed[sizeof(ClxSprite)];
		if (op.kind != DxOpTile && i == pending) {
			// the sprite's frame, streamed: drawn from the buffer
			dx_prefetch_wait();
			const uint8_t *frame = reinterpret_cast<const uint8_t *>(DxTileBuf[buf]) + offset;
			const ClxSprite copy { frame, static_cast<uint32_t>(clxp->pixelData() - clxp->dxData()) + clxp->pixelDataSize() };
			std::memcpy(streamed, &copy, sizeof(copy));
			clxp = reinterpret_cast<const ClxSprite *>(streamed);
			buf ^= 1;
			pending = DxPrefetchFrom(i + 1, end, buf, offset); // the next, meanwhile
		}
		const ClxSprite &clx = *clxp;
		switch (op.kind) {
		case DxOpTile: {
			LevelCelBlock block { 0 };
			std::memcpy(&block, &op.block, sizeof(op.block));
			if (op.slot != 0xFF && DxSlots[op.slot].loaded) {
				// in the tile cache: no stream, no wait
				DxTileData = reinterpret_cast<const uint8_t *>(&DxTileCache[DxSlots[op.slot].word]) + DxSlots[op.slot].offset;
				dx_stat_cache_hits++;
			} else if (i == pending) {
				dx_prefetch_wait();
				if (DxPendingToCache) {
					DxSlots[op.slot].loaded = 1;
					DxTileData = reinterpret_cast<const uint8_t *>(&DxTileCache[DxSlots[op.slot].word]) + offset;
				} else {
					DxTileData = reinterpret_cast<const uint8_t *>(DxTileBuf[buf]) + offset;
					buf ^= 1;
				}
				pending = DxPrefetchFrom(i + 1, end, buf, offset); // the next, meanwhile
			}
			(RenderTile)(out, p, block, static_cast<MaskType>(op.aux), op.tbl);
			DxTileData = nullptr;
			break;
		}
		case DxOpClx: (ClxDraw)(out, p, clx); break;
		case DxOpClxTRN: (ClxDrawTRN)(out, p, clx, op.tbl); break;
		case DxOpBlended: (ClxDrawBlended)(out, p, clx); break;
		case DxOpBlendedTRN: (ClxDrawBlendedTRN)(out, p, clx, op.tbl); break;
		case DxOpOutline: (ClxDrawOutlineSkipColorZero)(out, op.aux, p, clx); break;
		case DxOpBlackTile: (world_draw_black_tile)(out, p.x, p.y); break;
		}
	}
	if (pending >= 0)
		dx_prefetch_wait(); // nothing may still write the buffers
}
#endif

bool AutoMapShowItems;

// DevilutionX extension.
extern void DrawControllerModifierHints(const Surface &out);

bool frameflag;

namespace {

/**
 * @brief Hash algorithm for point
 */
struct PointHash {
	std::size_t operator()(Point const &s) const noexcept
	{
		return s.x ^ (s.y << 1);
	}
};

/**
 * @brief Contains all Missile at rendering position
 */
std::unordered_multimap<Point, Missile *, PointHash> MissilesAtRenderingTile;

/**
 * @brief Could the missile (at the next game tick) collide? This method is a simplified version of CheckMissileCol (for example without random).
 */
bool CouldMissileCollide(Point tile, bool checkPlayerAndMonster)
{
	if (!InDungeonBounds(tile))
		return true;
	if (checkPlayerAndMonster) {
		if (dMonster[tile.x][tile.y] > 0)
			return true;
		if (dPlayer[tile.x][tile.y] > 0)
			return true;
	}

	return IsMissileBlockedByTile(tile);
}

void UpdateMissilePositionForRendering(Missile &m, int progress)
{
	DisplacementOf<int64_t> velocity = m.position.velocity;
	velocity *= progress;
	velocity /= AnimationInfo::baseValueFraction;
	Displacement pixelsTravelled = (m.position.traveled + Displacement { static_cast<int>(velocity.deltaX), static_cast<int>(velocity.deltaY) }) >> 16;
	Displacement tileOffset = pixelsTravelled.screenToMissile();

	// calculcate the future missile position
	m.position.tileForRendering = m.position.start + tileOffset;
	m.position.offsetForRendering = pixelsTravelled + tileOffset.worldToScreen();
}

void UpdateMissileRendererData(Missile &m)
{
	m.position.tileForRendering = m.position.tile;
	m.position.offsetForRendering = m.position.offset;

	const MissileMovementDistribution missileMovement = GetMissileData(m._mitype).movementDistribution;
	// don't calculate missile position if they don't move
	if (missileMovement == MissileMovementDistribution::Disabled || m.position.velocity == Displacement {})
		return;

	int progress = ProgressToNextGameTick;
	UpdateMissilePositionForRendering(m, progress);

	// In some cases this calculcated position is invalid.
	// For example a missile shouldn't move inside a wall.
	// In this case the game logic don't advance the missile position and removes the missile or shows an explosion animation at the old position.
	// For the animation distribution logic this means we are not allowed to move to a tile where the missile could collide, cause this could be a invalid position.

	// If we are still at the current tile, this tile was already checked and is a valid tile
	if (m.position.tileForRendering == m.position.tile)
		return;

	// If no collision can happen at the new tile we can advance
	if (!CouldMissileCollide(m.position.tileForRendering, missileMovement == MissileMovementDistribution::Blockable))
		return;

	// The new tile could be invalid, so don't advance to it.
	// We search the last offset that is in the old (valid) tile.
	// Implementation note: If someone knows the correct math to calculate this without the loop, I would really appreciate it.
	while (m.position.tile != m.position.tileForRendering) {
		progress -= 1;

		if (progress <= 0) {
			m.position.tileForRendering = m.position.tile;
			m.position.offsetForRendering = m.position.offset;
			return;
		}

		UpdateMissilePositionForRendering(m, progress);
	}
}

#ifdef FRANK_DIABLO
// frank-diablo: the tiles that have missiles this frame: DrawMissile runs for
// every tile of every band, its hash lookup only where there are some
std::bitset<MAXDUNX * MAXDUNY> DxMissileTiles;
#endif

void UpdateMissilesRendererData()
{
	MissilesAtRenderingTile.clear();
#ifdef FRANK_DIABLO
	DxMissileTiles.reset();
#endif

	for (auto &m : Missiles) {
		UpdateMissileRendererData(m);
		MissilesAtRenderingTile.insert(std::make_pair(m.position.tileForRendering, &m));
#ifdef FRANK_DIABLO
		const Point t = m.position.tileForRendering;
		if (InDungeonBounds(t))
			DxMissileTiles.set(static_cast<size_t>(t.x) * MAXDUNY + static_cast<size_t>(t.y));
#endif
	}
}

/**
 * @brief Keeps track of which tiles have been rendered already.
 */
#ifdef FRANK_DIABLO
Bitset2d<MAXDUNX, MAXDUNY> DxRendered[2]; // frank-diablo: one per core
#define dRendered (DxRendered[dx_core_num()])
#else
Bitset2d<MAXDUNX, MAXDUNY> dRendered;
#endif

#ifdef FRANK_DIABLO
/* frank-diablo: the item labels found while drawing (by either core, each
 * item seen by every band it reaches), queued once each, for core 0 */
struct DxLabel {
	int id;
	Point position;
};
DxLabel DxLabels[64];
int DxNumLabels;

void DxQueueLabel(int id, Point position)
{
	if (!IsHighlightingLabelsEnabled())
		return;
	dx_lock();
	bool seen = false;
	for (int i = 0; i < DxNumLabels; i++)
		seen = seen || DxLabels[i].id == id;
	if (!seen && DxNumLabels < 64)
		DxLabels[DxNumLabels++] = { id, position };
	dx_unlock();
}

void DxFlushLabels()
{
	for (int i = 0; i < DxNumLabels; i++)
		AddItemToLabelQueue(DxLabels[i].id, DxLabels[i].position);
	DxNumLabels = 0;
}
#endif

int lastFpsUpdateInMs;

const char *const PlayerModeNames[] = {
	"standing",
	"walking (1)",
	"walking (2)",
	"walking (3)",
	"attacking (melee)",
	"attacking (ranged)",
	"blocking",
	"getting hit",
	"dying",
	"casting a spell",
	"changing levels",
	"quitting"
};

Rectangle PrevCursorRect;

void BlitCursor(uint8_t *dst, uint32_t dstPitch, uint8_t *src, uint32_t srcPitch, uint32_t srcWidth, uint32_t srcHeight)
{
	for (std::uint32_t i = 0; i < srcHeight; ++i, src += srcPitch, dst += dstPitch) {
		memcpy(dst, src, srcWidth);
	}
}

/**
 * @brief Remove the cursor from the buffer
 */
void UndrawCursor(const Surface &out)
{
	DrawnCursor &cursor = GetDrawnCursor();
	BlitCursor(&out[cursor.rect.position], out.pitch(), cursor.behindBuffer, cursor.rect.size.width, cursor.rect.size.width, cursor.rect.size.height);
	PrevCursorRect = cursor.rect;
}

bool ShouldShowCursor()
{
	if (ControlMode == ControlTypes::KeyboardAndMouse)
		return true;
	if (pcurs == CURSOR_TELEPORT)
		return true;
	if (invflag)
		return true;
	if (chrflag && MyPlayer->_pStatPts > 0)
		return true;

	return false;
}

/**
 * @brief Blit CL2 sprite, and apply lighting, to the given buffer at the given coordinates
 * @param out Output buffer
 * @param position Target buffer coordinate
 * @param clx CLX frame
 */
void ClxDrawLight(const Surface &out, Point position, ClxSprite clx, int lightTableIndex)
{
	if (lightTableIndex != 0) {
		ClxDrawTRN(out, position, clx, LightTables[lightTableIndex].data());
	} else {
		ClxDraw(out, position, clx);
	}
}

/**
 * @brief Blit CL2 sprite, and apply lighting and transparency blending, to the given buffer at the given coordinates
 * @param out Output buffer
 * @param position Target buffer coordinate
 * @param clx CLX frame
 */
void ClxDrawLightBlended(const Surface &out, Point position, ClxSprite clx, int lightTableIndex)
{
	if (lightTableIndex != 0) {
		ClxDrawBlendedTRN(out, position, clx, LightTables[lightTableIndex].data());
	} else {
		ClxDrawBlended(out, position, clx);
	}
}

#ifdef FRANK_DIABLO
/**
 * frank-diablo: when the game draws straight into the frame being scanned
 * out, a cursor drawn into it (and taken out again at the start of the next
 * frame) is missing from the picture most of the time: it flickers. It is
 * drawn into a buffer of its own instead, that the scan-out lays over the
 * picture (src/port/dx_video.c). Transparency: drawn twice, over 0 and over
 * 255; a pixel is the cursor's where either draw changed it.
 */
bool DxDrawOverlayCursor()
{
	if (!dx_cursor_overlay())
		return false;
	if (pcurs <= CURSOR_NONE || !ShouldShowCursor()) {
		dx_cursor_show(nullptr, nullptr, 0, 0, 0, 0);
		return true;
	}
	const Size cursSize = GetInvItemSize(pcurs);
	const int outlineWidth = !MyPlayer->HoldItem.isEmpty() ? 1 : 0;
	const Displacement offset = !MyPlayer->HoldItem.isEmpty() ? Displacement { cursSize / 2 } : Displacement { 0 };
	const Point cursPosition = MousePosition - offset;
	const int w = cursSize.width + 2 * outlineWidth;
	const int h = cursSize.height + 2 * outlineWidth;
	uint8_t *pixels;
	uint8_t *scratch;
	uint8_t *mask;
	if (w <= 0 || h <= 0 || !dx_cursor_buffers(w, h, &pixels, &scratch, &mask)) {
		dx_cursor_show(nullptr, nullptr, 0, 0, 0, 0);
		return true;
	}
	const Point at { outlineWidth, outlineWidth + cursSize.height - 1 };
	for (int pass = 0; pass < 2; ++pass) {
		uint8_t *buf = pass == 0 ? pixels : scratch;
		memset(buf, pass == 0 ? 0 : 255, static_cast<size_t>(w) * h);
		SDL_Surface *sdl = SDL_CreateRGBSurfaceFrom(buf, w, h, 8, w, 0, 0, 0, 0);
		if (sdl == nullptr)
			return false;
		DrawSoftwareCursor(Surface(sdl), at, pcurs);
		SDL_FreeSurface(sdl);
	}
	const int maskPitch = (w + 7) / 8;
	memset(mask, 0, static_cast<size_t>(maskPitch) * h);
	for (int y = 0; y < h; ++y) {
		for (int x = 0; x < w; ++x) {
			const size_t i = static_cast<size_t>(y) * w + x;
			if (pixels[i] != 0 || scratch[i] != 255) {
				mask[y * maskPitch + x / 8] |= static_cast<uint8_t>(1 << (x & 7));
				if (pixels[i] == 0)
					pixels[i] = scratch[i]; // drawn as 0 over 0: the 255 pass has it too
			}
		}
	}
	dx_cursor_show(pixels, mask, cursPosition.x - outlineWidth, cursPosition.y - outlineWidth, w, h);
	return true;
}
#endif

/**
 * @brief Save the content behind the cursor to a temporary buffer, then draw the cursor.
 */
#ifdef FRANK_DIABLO
DX_FLASH_CODE // frank-diablo: SRAM is short
#endif
void DrawCursor(const Surface &out)
{
	DrawnCursor &cursor = GetDrawnCursor();
#ifdef FRANK_DIABLO
	if (DxDrawOverlayCursor()) {
		cursor.rect.size = { 0, 0 }; // nothing to take out of the frame
		return;
	}
#endif
	if (IsHardwareCursor()) {
		SetHardwareCursorVisible(ShouldShowCursor());
		cursor.rect.size = { 0, 0 };
		return;
	}

	if (pcurs <= CURSOR_NONE || !ShouldShowCursor()) {
		cursor.rect.size = { 0, 0 };
		return;
	}

	Size cursSize = GetInvItemSize(pcurs);
	if (cursSize.width == 0 || cursSize.height == 0) {
		cursor.rect.size = { 0, 0 };
		return;
	}

	constexpr auto Clip = [](int &pos, int &length, int posEnd) {
		if (pos + length <= 0 || pos >= posEnd) {
			pos = 0;
			length = 0;
		} else if (pos < 0) {
			length += pos;
			pos = 0;
		} else if (pos + length > posEnd) {
			length = posEnd - pos;
		}
	};

	// Copy the buffer before the item cursor and its 1px outline are drawn to a temporary buffer.
	const int outlineWidth = !MyPlayer->HoldItem.isEmpty() ? 1 : 0;
	Displacement offset = !MyPlayer->HoldItem.isEmpty() ? Displacement { cursSize / 2 } : Displacement { 0 };
	Point cursPosition = MousePosition - offset;

	Rectangle &rect = cursor.rect;
	rect.position.x = cursPosition.x - outlineWidth;
	rect.size.width = cursSize.width + 2 * outlineWidth;
	Clip(rect.position.x, rect.size.width, out.w());

	rect.position.y = cursPosition.y - outlineWidth;
	rect.size.height = cursSize.height + 2 * outlineWidth;
	Clip(rect.position.y, rect.size.height, out.h());

	if (rect.size.width == 0 || rect.size.height == 0)
		return;

	BlitCursor(cursor.behindBuffer, rect.size.width, &out[rect.position], out.pitch(), rect.size.width, rect.size.height);
	DrawSoftwareCursor(out, cursPosition + Displacement { 0, cursSize.height - 1 }, pcurs);
}

/**
 * @brief Render a missile sprite
 * @param out Output buffer
 * @param missile Pointer to Missile struct
 * @param targetBufferPosition Output buffer coordinate
 * @param pre Is the sprite in the background
 */
#ifdef FRANK_DIABLO
/* frank-diablo: in heavy scenes (the frame time too long: dx_quality_level)
 * only one missile sprite of 2 (or 4) is drawn where many are on screen:
 * a chain lightning's segments, an inferno's flames. Which ones by the
 * missile's address: the same ones every frame (no blinking). */
int DxMissileThin;
extern "C" {
uint32_t DxSkipFrame = 1; // clx_render.cpp's walk cache: one frame's
}

bool DxMissileThinnedOut(const Missile &missile)
{
	if (DxMissileThin == 0 || Missiles.size() < 24)
		return false;
	const auto h = static_cast<unsigned>(reinterpret_cast<uintptr_t>(&missile) >> 4) * 2654435761u;
	return (h >> 28) % (DxMissileThin >= 2 ? 4u : 2u) != 0; // 1 in 2, 1 in 4
}
#endif

void DrawMissilePrivate(const Surface &out, const Missile &missile, Point targetBufferPosition, bool pre, int lightTableIndex)
{
	if (missile._miPreFlag != pre || !missile._miDrawFlag)
		return;
#ifdef FRANK_DIABLO
	if (DxMissileThinnedOut(missile))
		return;
#endif

	const Point missileRenderPosition { targetBufferPosition + missile.position.offsetForRendering - Displacement { missile._miAnimWidth2, 0 } };
	const ClxSprite sprite = (*missile._miAnimData)[missile._miAnimFrame - 1];
	if (missile._miUniqTrans != 0)
		ClxDrawTRN(out, missileRenderPosition, sprite, Monsters[missile._misource].uniqueMonsterTRN.get());
	else if (missile._miLightFlag)
		ClxDrawLight(out, missileRenderPosition, sprite, lightTableIndex);
	else
		ClxDraw(out, missileRenderPosition, sprite);
}

/**
 * @brief Render a missile sprites for a given tile
 * @param out Output buffer
 * @param tilePosition dPiece coordinates
 * @param targetBufferPosition Output buffer coordinates
 * @param pre Is the sprite in the background
 */
void DrawMissile(const Surface &out, Point tilePosition, Point targetBufferPosition, bool pre, int lightTableIndex)
{
#ifdef FRANK_DIABLO
	if (!InDungeonBounds(tilePosition) || !DxMissileTiles.test(static_cast<size_t>(tilePosition.x) * MAXDUNY + static_cast<size_t>(tilePosition.y)))
		return;
#endif
	const auto range = MissilesAtRenderingTile.equal_range(tilePosition);
	for (auto it = range.first; it != range.second; it++) {
		DrawMissilePrivate(out, *it->second, targetBufferPosition, pre, lightTableIndex);
	}
}

/**
 * @brief Render a monster sprite
 * @param out Output buffer
 * @param tilePosition dPiece coordinates
 * @param targetBufferPosition Output buffer coordinates
 * @param monster Monster reference
 */
void DrawMonster(const Surface &out, Point tilePosition, Point targetBufferPosition, const Monster &monster)
{
	if (!monster.animInfo.sprites) {
		Log("Draw Monster \"{}\": NULL Cel Buffer", monster.name());
		return;
	}

	const ClxSprite sprite = monster.animInfo.currentSprite();

	if (!IsTileLit(tilePosition)) {
		ClxDrawTRN(out, targetBufferPosition, sprite, GetInfravisionTRN());
		return;
	}
	uint8_t *trn = nullptr;
	if (monster.isUnique())
		trn = monster.uniqueMonsterTRN.get();
	if (monster.mode == MonsterMode::Petrified)
		trn = GetStoneTRN();
	if (MyPlayer->_pInfraFlag && LightTableIndex > 8)
		trn = GetInfravisionTRN();
	if (trn != nullptr)
		ClxDrawTRN(out, targetBufferPosition, sprite, trn);
#ifdef FRANK_DIABLO
	// frank-diablo: heaviest scenes (dx_quality_level 2): a monster in good
	// light is drawn unshaded, a plain copy instead of a lookup per pixel
	else if (DxMissileThin >= 2 && LightTableIndex <= 4)
		ClxDraw(out, targetBufferPosition, sprite);
#endif
	else
		ClxDrawLight(out, targetBufferPosition, sprite, LightTableIndex);
}

/**
 * @brief Helper for rendering a specific player icon (Mana Shield or Reflect)
 */
void DrawPlayerIconHelper(const Surface &out, MissileGraphicID missileGraphicId, Point position, bool lighting, bool infraVision)
{
	position.x -= GetMissileSpriteData(missileGraphicId).animWidth2;

	const ClxSprite sprite = (*GetMissileSpriteData(missileGraphicId).sprites).list()[0];

	if (!lighting) {
		ClxDraw(out, position, sprite);
		return;
	}

	if (infraVision) {
		ClxDrawTRN(out, position, sprite, GetInfravisionTRN());
		return;
	}

	ClxDrawLight(out, position, sprite, LightTableIndex);
}

/**
 * @brief Helper for rendering player icons (Mana Shield and Reflect)
 * @param out Output buffer
 * @param player Player reference
 * @param position Output buffer coordinates
 * @param infraVision Should infravision be applied
 */
void DrawPlayerIcons(const Surface &out, const Player &player, Point position, bool infraVision)
{
	if (player.pManaShield)
		DrawPlayerIconHelper(out, MissileGraphicID::ManaShield, position, &player != MyPlayer, infraVision);
	if (player.wReflections > 0)
		DrawPlayerIconHelper(out, MissileGraphicID::Reflect, position + Displacement { 0, 16 }, &player != MyPlayer, infraVision);
}

/**
 * @brief Render a player sprite
 * @param out Output buffer
 * @param player Player reference
 * @param tilePosition dPiece coordinates
 * @param targetBufferPosition Output buffer coordinates
 */
void DrawPlayer(const Surface &out, const Player &player, Point tilePosition, Point targetBufferPosition)
{
	if (!IsTileLit(tilePosition) && !MyPlayer->_pInfraFlag && !MyPlayer->isOnArenaLevel() && leveltype != DTYPE_TOWN) {
		return;
	}

	const ClxSprite sprite = player.previewCelSprite ? *player.previewCelSprite : player.AnimInfo.currentSprite();

	Point spriteBufferPosition = targetBufferPosition - Displacement { CalculateWidth2(sprite.width()), 0 };

	if (static_cast<size_t>(pcursplr) < Players.size() && &player == &Players[pcursplr])
		ClxDrawOutlineSkipColorZero(out, 165, spriteBufferPosition, sprite);

	if (&player == MyPlayer && IsNoneOf(leveltype, DTYPE_NEST, DTYPE_CRYPT)) {
		ClxDraw(out, spriteBufferPosition, sprite);
		DrawPlayerIcons(out, player, targetBufferPosition, false);
		return;
	}

	if (!IsTileLit(tilePosition) || ((MyPlayer->_pInfraFlag || MyPlayer->isOnArenaLevel()) && LightTableIndex > 8)) {
		ClxDrawTRN(out, spriteBufferPosition, sprite, GetInfravisionTRN());
		DrawPlayerIcons(out, player, targetBufferPosition, true);
		return;
	}

	int l = LightTableIndex;
	if (LightTableIndex < 5)
		LightTableIndex = 0;
	else
		LightTableIndex -= 5;

	ClxDrawLight(out, spriteBufferPosition, sprite, LightTableIndex);
	DrawPlayerIcons(out, player, targetBufferPosition, false);

	LightTableIndex = l;
}

/**
 * @brief Render a player sprite
 * @param out Output buffer
 * @param tilePosition dPiece coordinates
 * @param targetBufferPosition Output buffer coordinates
 */
void DrawDeadPlayer(const Surface &out, Point tilePosition, Point targetBufferPosition)
{
	dFlags[tilePosition.x][tilePosition.y] &= ~DungeonFlag::DeadPlayer;

	for (Player &player : Players) {
		if (player.plractive && player._pHitPoints == 0 && player.isOnActiveLevel() && player.position.tile == tilePosition) {
			dFlags[tilePosition.x][tilePosition.y] |= DungeonFlag::DeadPlayer;
			const Point playerRenderPosition { targetBufferPosition };
			DrawPlayer(out, player, tilePosition, playerRenderPosition);
		}
	}
}

/**
 * @brief Render an object sprite
 * @param out Output buffer
 * @param tilePosition dPiece coordinates
 * @param targetBufferPosition Output buffer coordinates
 * @param pre Is the sprite in the background
 */
void DrawObject(const Surface &out, Point tilePosition, Point targetBufferPosition, bool pre)
{
	if (LightTableIndex >= LightsMax) {
		return;
	}

	Object *object = FindObjectAtPosition(tilePosition);
	if (object == nullptr) {
		return;
	}

	const Object &objectToDraw = *object;
	if (objectToDraw._oPreFlag != pre) {
		return;
	}

	const ClxSprite sprite = (*objectToDraw._oAnimData)[objectToDraw._oAnimFrame - 1];

	Point screenPosition = targetBufferPosition - Displacement { CalculateWidth2(sprite.width()), 0 };
	if (objectToDraw.position != tilePosition) {
		// drawing a large or offset object, calculate the correct position for the center of the sprite
		Displacement worldOffset = objectToDraw.position - tilePosition;
		screenPosition -= worldOffset.worldToScreen();
	}

	if (&objectToDraw == ObjectUnderCursor) {
		ClxDrawOutlineSkipColorZero(out, 194, screenPosition, sprite);
	}
	if (objectToDraw.applyLighting) {
		ClxDrawLight(out, screenPosition, sprite, LightTableIndex);
	} else {
		ClxDraw(out, screenPosition, sprite);
	}
}

static void DrawDungeon(const Surface & /*out*/, Point /*tilePosition*/, Point /*targetBufferPosition*/);

/**
 * @brief Render a cell
 * @param out Target buffer
 * @param tilePosition dPiece coordinates
 * @param targetBufferPosition Target buffer coordinates
 */
void DrawCell(const Surface &out, Point tilePosition, Point targetBufferPosition)
{
	const uint16_t levelPieceId = dPiece[tilePosition.x][tilePosition.y];
	const MICROS *pMap = &DPieceMicros[levelPieceId];

	const uint8_t *tbl = LightTables[LightTableIndex].data();
#ifdef _DEBUG
	if (DebugPath && MyPlayer->IsPositionInPath(tilePosition))
		tbl = GetPauseTRN();
#endif

	bool transparency = TileHasAny(levelPieceId, TileProperties::Transparent) && TransList[dTransVal[tilePosition.x][tilePosition.y]];
#ifdef _DEBUG
	if ((SDL_GetModState() & KMOD_ALT) != 0)
		transparency = false;
#endif
	const bool foliage = !TileHasAny(levelPieceId, TileProperties::Solid);

	const auto getFirstTileMaskLeft = [=](TileType tile) -> MaskType {
		if (transparency) {
			switch (tile) {
			case TileType::LeftTrapezoid:
			case TileType::TransparentSquare:
				return TileHasAny(levelPieceId, TileProperties::TransparentLeft)
				    ? MaskType::Left
				    : MaskType::Solid;
			case TileType::LeftTriangle:
				return MaskType::Solid;
			default:
				return MaskType::Transparent;
			}
		}
		if (foliage)
			return MaskType::LeftFoliage;
		return MaskType::Solid;
	};

	const auto getFirstTileMaskRight = [=](TileType tile) -> MaskType {
		if (transparency) {
			switch (tile) {
			case TileType::RightTrapezoid:
			case TileType::TransparentSquare:
				return TileHasAny(levelPieceId, TileProperties::TransparentRight)
				    ? MaskType::Right
				    : MaskType::Solid;
			case TileType::RightTriangle:
				return MaskType::Solid;
			default:
				return MaskType::Transparent;
			}
		}
		if (foliage)
			return MaskType::RightFoliage;
		return MaskType::Solid;
	};

	// The first micro tile may be rendered with a foliage mask.
	// Only `TransparentSquare` tiles are rendered when `foliage` is true.
	{
		{
			const LevelCelBlock levelCelBlock { pMap->mt[0] };
			const TileType tileType = levelCelBlock.type();
			const MaskType maskType = getFirstTileMaskLeft(tileType);
			if (levelCelBlock.hasValue()) {
				if (maskType != MaskType::LeftFoliage || tileType == TileType::TransparentSquare) {
					RenderTile(out, targetBufferPosition,
					    levelCelBlock, maskType, tbl);
				}
			}
		}
		{
			const LevelCelBlock levelCelBlock { pMap->mt[1] };
			const TileType tileType = levelCelBlock.type();
			const MaskType maskType = getFirstTileMaskRight(tileType);
			if (levelCelBlock.hasValue()) {
				if (transparency || !foliage || levelCelBlock.type() == TileType::TransparentSquare) {
					if (maskType != MaskType::RightFoliage || tileType == TileType::TransparentSquare) {
						RenderTile(out, targetBufferPosition + Displacement { TILE_WIDTH / 2, 0 },
						    levelCelBlock, maskType, tbl);
					}
				}
			}
		}
		targetBufferPosition.y -= TILE_HEIGHT;
	}

	for (uint_fast8_t i = 2, n = MicroTileLen; i < n; i += 2) {
		{
			const LevelCelBlock levelCelBlock { pMap->mt[i] };
			if (levelCelBlock.hasValue()) {
				RenderTile(out, targetBufferPosition,
				    levelCelBlock,
				    transparency ? MaskType::Transparent : MaskType::Solid, tbl);
			}
		}
		{
			const LevelCelBlock levelCelBlock { pMap->mt[i + 1] };
			if (levelCelBlock.hasValue()) {
				RenderTile(out, targetBufferPosition + Displacement { TILE_WIDTH / 2, 0 },
				    levelCelBlock,
				    transparency ? MaskType::Transparent : MaskType::Solid, tbl);
			}
		}
		targetBufferPosition.y -= TILE_HEIGHT;
	}
}

/**
 * @brief Render a floor tile.
 * @param out Target buffer
 * @param tilePosition dPiece coordinates
 * @param targetBufferPosition Target buffer coordinate
 */
void DrawFloor(const Surface &out, Point tilePosition, Point targetBufferPosition)
{
	LightTableIndex = dLight[tilePosition.x][tilePosition.y];

	const uint8_t *tbl = LightTables[LightTableIndex].data();
#ifdef _DEBUG
	if (DebugPath && MyPlayer->IsPositionInPath(tilePosition))
		tbl = GetPauseTRN();
#endif

	const uint16_t levelPieceId = dPiece[tilePosition.x][tilePosition.y];
	{
		const LevelCelBlock levelCelBlock { DPieceMicros[levelPieceId].mt[0] };
		if (levelCelBlock.hasValue()) {
			RenderTile(out, targetBufferPosition,
			    levelCelBlock, MaskType::Solid, tbl);
		}
	}
	{
		const LevelCelBlock levelCelBlock { DPieceMicros[levelPieceId].mt[1] };
		if (levelCelBlock.hasValue()) {
			RenderTile(out, targetBufferPosition + Displacement { TILE_WIDTH / 2, 0 },
			    levelCelBlock, MaskType::Solid, tbl);
		}
	}
}

/**
 * @brief Draw item for a given tile
 * @param out Output buffer
 * @param tilePosition dPiece coordinates
 * @param targetBufferPosition Output buffer coordinates
 * @param pre Is the sprite in the background
 */
void DrawItem(const Surface &out, Point tilePosition, Point targetBufferPosition, bool pre)
{
	int8_t bItem = dItem[tilePosition.x][tilePosition.y];

	if (bItem <= 0)
		return;

	auto &item = Items[bItem - 1];
	if (item._iPostDraw == pre)
		return;

	const ClxSprite sprite = item.AnimInfo.currentSprite();
	int px = targetBufferPosition.x - CalculateWidth2(sprite.width());
	const Point position { px, targetBufferPosition.y };
	if (stextflag == TalkID::None && (bItem - 1 == pcursitem || AutoMapShowItems)) {
		ClxDrawOutlineSkipColorZero(out, GetOutlineColor(item, false), position, sprite);
	}
	ClxDrawLight(out, position, sprite, LightTableIndex);
	if (item.AnimInfo.isLastFrame() || item._iCurs == ICURS_MAGIC_ROCK)
#ifdef FRANK_DIABLO
		DxQueueLabel(bItem - 1, position); // frank-diablo: both cores, each item once
#else
		AddItemToLabelQueue(bItem - 1, position);
#endif
}

/**
 * @brief Check if and how a monster should be rendered
 * @param out Output buffer
 * @param tilePosition dPiece coordinates
 * @param targetBufferPosition Output buffer coordinates
 */
void DrawMonsterHelper(const Surface &out, Point tilePosition, Point targetBufferPosition)
{
	int mi = dMonster[tilePosition.x][tilePosition.y];
	bool isNegativeMonster = mi < 0;
	mi = abs(mi) - 1;

	if (leveltype == DTYPE_TOWN) {
		if (isNegativeMonster)
			return;
		auto &towner = Towners[mi];
		int px = targetBufferPosition.x - CalculateWidth2(towner._tAnimWidth);
		const Point position { px, targetBufferPosition.y };
		const ClxSprite sprite = towner.currentSprite();
		if (mi == pcursmonst) {
			ClxDrawOutlineSkipColorZero(out, 166, position, sprite);
		}
		ClxDraw(out, position, sprite);
		return;
	}

	if (!IsTileLit(tilePosition) && !MyPlayer->_pInfraFlag)
		return;

	if (static_cast<size_t>(mi) >= MaxMonsters) {
		Log("Draw Monster: tried to draw illegal monster {}", mi);
		return;
	}

	const auto &monster = Monsters[mi];
	if ((monster.flags & MFLAG_HIDDEN) != 0) {
		return;
	}

	const ClxSprite sprite = monster.animInfo.currentSprite();

	Displacement offset = {};
	if (monster.isWalking()) {
		bool isSideWalkingToLeft = monster.mode == MonsterMode::MoveSideways && monster.direction == Direction::West;
		if (isNegativeMonster && !isSideWalkingToLeft)
			return;
		if (!isNegativeMonster && isSideWalkingToLeft)
			return;
		offset = GetOffsetForWalking(monster.animInfo, monster.direction);
		if (isSideWalkingToLeft)
			offset -= Displacement { 64, 0 };
	} else if (isNegativeMonster) {
		return;
	}

	const Point monsterRenderPosition { targetBufferPosition + offset - Displacement { CalculateWidth2(sprite.width()), 0 } };
	if (mi == pcursmonst) {
		ClxDrawOutlineSkipColorZero(out, 233, monsterRenderPosition, sprite);
	}
	DrawMonster(out, tilePosition, monsterRenderPosition, monster);
}

/**
 * @brief Check if and how a player should be rendered
 * @param out Output buffer
 * @param player Player reference
 * @param tilePosition dPiece coordinates
 * @param targetBufferPosition Output buffer coordinates
 */
void DrawPlayerHelper(const Surface &out, const Player &player, Point tilePosition, Point targetBufferPosition)
{
	Displacement offset = {};
	if (player.isWalking()) {
		offset = GetOffsetForWalking(player.AnimInfo, player._pdir);
	}

	const Point playerRenderPosition { targetBufferPosition + offset };

	DrawPlayer(out, player, tilePosition, playerRenderPosition);
}

/**
 * @brief Render object sprites
 * @param out Target buffer
 * @param tilePosition dPiece coordinates
 * @param targetBufferPosition Target buffer coordinates
 */
void DrawDungeon(const Surface &out, Point tilePosition, Point targetBufferPosition)
{
	assert(InDungeonBounds(tilePosition));

	if (dRendered.test(tilePosition.x, tilePosition.y))
		return;
	dRendered.set(tilePosition.x, tilePosition.y);

	LightTableIndex = dLight[tilePosition.x][tilePosition.y];

	DrawCell(out, tilePosition, targetBufferPosition);

	int8_t bDead = dCorpse[tilePosition.x][tilePosition.y];
	int8_t bMap = dTransVal[tilePosition.x][tilePosition.y];

#ifdef _DEBUG
	if (DebugVision && IsTileLit(tilePosition)) {
		ClxDraw(out, targetBufferPosition, (*pSquareCel)[0]);
	}
#endif

	if (MissilePreFlag) {
		DrawMissile(out, tilePosition, targetBufferPosition, true, LightTableIndex);
	}

	if (LightTableIndex < LightsMax && bDead != 0) {
		Corpse &corpse = Corpses[(bDead & 0x1F) - 1];
		const Point position { targetBufferPosition.x - CalculateWidth2(corpse.width), targetBufferPosition.y };
		const ClxSprite sprite = corpse.spritesForDirection(static_cast<Direction>((bDead >> 5) & 7))[corpse.frame];
		if (corpse.translationPaletteIndex != 0) {
			const uint8_t *trn = Monsters[corpse.translationPaletteIndex - 1].uniqueMonsterTRN.get();
			ClxDrawTRN(out, position, sprite, trn);
		} else {
			ClxDrawLight(out, position, sprite, LightTableIndex);
		}
	}
	DrawObject(out, tilePosition, targetBufferPosition, true);
	DrawItem(out, tilePosition, targetBufferPosition, true);

	if (TileContainsDeadPlayer(tilePosition)) {
		DrawDeadPlayer(out, tilePosition, targetBufferPosition);
	}
	int8_t playerId = dPlayer[tilePosition.x][tilePosition.y];
	if (static_cast<size_t>(playerId - 1) < Players.size()) {
		DrawPlayerHelper(out, Players[playerId - 1], tilePosition, targetBufferPosition);
	}
	if (dMonster[tilePosition.x][tilePosition.y] != 0) {
		DrawMonsterHelper(out, tilePosition, targetBufferPosition);
	}
	DrawMissile(out, tilePosition, targetBufferPosition, false, LightTableIndex);
	DrawObject(out, tilePosition, targetBufferPosition, false);
	DrawItem(out, tilePosition, targetBufferPosition, false);

	if (leveltype != DTYPE_TOWN) {
		char bArch = dSpecial[tilePosition.x][tilePosition.y];
		if (bArch != 0) {
			bool transparency = TransList[bMap];
#ifdef _DEBUG
			// Turn transparency off here for debugging
			transparency = transparency && (SDL_GetModState() & KMOD_ALT) == 0;
#endif
			if (transparency) {
				ClxDrawLightBlended(out, targetBufferPosition, (*pSpecialCels)[bArch - 1], LightTableIndex);
			} else {
				ClxDrawLight(out, targetBufferPosition, (*pSpecialCels)[bArch - 1], LightTableIndex);
			}
		}
	} else {
		// Tree leaves should always cover player when entering or leaving the tile,
		// So delay the rendering until after the next row is being drawn.
		// This could probably have been better solved by sprites in screen space.
		if (tilePosition.x > 0 && tilePosition.y > 0 && targetBufferPosition.y > TILE_HEIGHT) {
			char bArch = dSpecial[tilePosition.x - 1][tilePosition.y - 1];
			if (bArch != 0) {
				ClxDraw(out, targetBufferPosition + Displacement { 0, -TILE_HEIGHT }, (*pSpecialCels)[bArch - 1]);
			}
		}
	}
}

/**
 * @brief Render a row of tiles
 * @param out Buffer to render to
 * @param tilePosition dPiece coordinates
 * @param targetBufferPosition Target buffer coordinates
 * @param rows Number of rows
 * @param columns Tile in a row
 */
void DrawFloor(const Surface &out, Point tilePosition, Point targetBufferPosition, int rows, int columns)
{
	for (int i = 0; i < rows; i++) {
		for (int j = 0; j < columns; j++) {
			if (InDungeonBounds(tilePosition)) {
				if (!TileHasAny(dPiece[tilePosition.x][tilePosition.y], TileProperties::Solid))
					DrawFloor(out, tilePosition, targetBufferPosition);
			} else {
				world_draw_black_tile(out, targetBufferPosition.x, targetBufferPosition.y);
			}
			tilePosition += Direction::East;
			targetBufferPosition.x += TILE_WIDTH;
		}
		// Return to start of row
		tilePosition += Displacement(Direction::West) * columns;
		targetBufferPosition.x -= columns * TILE_WIDTH;

		// Jump to next row
		targetBufferPosition.y += TILE_HEIGHT / 2;
		if ((i & 1) != 0) {
			tilePosition.x++;
			columns--;
			targetBufferPosition.x += TILE_WIDTH / 2;
		} else {
			tilePosition.y++;
			columns++;
			targetBufferPosition.x -= TILE_WIDTH / 2;
		}
	}
}

bool IsWall(Point position)
{
	return TileHasAny(dPiece[position.x][position.y], TileProperties::Solid) || dSpecial[position.x][position.y] != 0;
}

/**
 * @brief Render a row of tile
 * @param out Output buffer
 * @param tilePosition dPiece coordinates
 * @param targetBufferPosition Buffer coordinates
 * @param rows Number of rows
 * @param columns Tile in a row
 */
void DrawTileContent(const Surface &out, Point tilePosition, Point targetBufferPosition, int rows, int columns)
{
	// Keep evaluating until MicroTiles can't affect screen
	rows += MicroTileLen;
	dRendered.reset();

	for (int i = 0; i < rows; i++) {
		for (int j = 0; j < columns; j++) {
			if (InDungeonBounds(tilePosition)) {
#ifdef _DEBUG
				DebugCoordsMap[tilePosition.x + tilePosition.y * MAXDUNX] = targetBufferPosition;
#endif
				if (tilePosition.x + 1 < MAXDUNX && tilePosition.y - 1 >= 0 && targetBufferPosition.x + TILE_WIDTH <= gnScreenWidth) {
					// Render objects behind walls first to prevent sprites, that are moving
					// between tiles, from poking through the walls as they exceed the tile bounds.
					// A proper fix for this would probably be to layout the sceen and render by
					// sprite screen position rather than tile position.
					if (IsWall(tilePosition) && (IsWall(tilePosition + Displacement { 1, 0 }) || (tilePosition.x > 0 && IsWall(tilePosition + Displacement { -1, 0 })))) { // Part of a wall aligned on the x-axis
						if (IsTileNotSolid(tilePosition + Displacement { 1, -1 }) && IsTileNotSolid(tilePosition + Displacement { 0, -1 })) {                              // Has walkable area behind it
							DrawDungeon(out, tilePosition + Direction::East, { targetBufferPosition.x + TILE_WIDTH, targetBufferPosition.y });
						}
					}
				}
				DrawDungeon(out, tilePosition, targetBufferPosition);
			}
			tilePosition += Direction::East;
			targetBufferPosition.x += TILE_WIDTH;
		}
		// Return to start of row
		tilePosition += Displacement(Direction::West) * columns;
		targetBufferPosition.x -= columns * TILE_WIDTH;

		// Jump to next row
		targetBufferPosition.y += TILE_HEIGHT / 2;
		if ((i & 1) != 0) {
			tilePosition.x++;
			columns--;
			targetBufferPosition.x += TILE_WIDTH / 2;
		} else {
			tilePosition.y++;
			columns++;
			targetBufferPosition.x -= TILE_WIDTH / 2;
		}
	}
}

/**
 * @brief Scale up the top left part of the buffer 2x.
 */
void Zoom(const Surface &out)
{
	int viewportWidth = out.w();
	int viewportOffsetX = 0;
	if (CanPanelsCoverView()) {
		if (IsLeftPanelOpen()) {
			viewportWidth -= SidePanelSize.width;
			viewportOffsetX = SidePanelSize.width;
		} else if (IsRightPanelOpen()) {
			viewportWidth -= SidePanelSize.width;
		}
	}

	// We round to even for the source width and height.
	// If the width / height was odd, we copy just one extra pixel / row later on.
	const int srcWidth = (viewportWidth + 1) / 2;
	const int doubleableWidth = viewportWidth / 2;
	const int srcHeight = (out.h() + 1) / 2;
	const int doubleableHeight = out.h() / 2;

	uint8_t *src = out.at(srcWidth - 1, srcHeight - 1);
	uint8_t *dst = out.at(viewportOffsetX + viewportWidth - 1, out.h() - 1);
	const bool oddViewportWidth = (viewportWidth % 2) == 1;

	for (int hgt = 0; hgt < doubleableHeight; hgt++) {
		// Double the pixels in the line.
		for (int i = 0; i < doubleableWidth; i++) {
			*dst-- = *src;
			*dst-- = *src;
			--src;
		}

		// Copy a single extra pixel if the output width is odd.
		if (oddViewportWidth) {
			*dst-- = *src;
			--src;
		}

		// Skip the rest of the source line.
		src -= (out.pitch() - srcWidth);

		// Double the line.
		memcpy(dst - out.pitch() + 1, dst + 1, viewportWidth);

		// Skip the rest of the destination line.
		dst -= 2 * out.pitch() - viewportWidth;
	}
	if ((out.h() % 2) == 1) {
		memcpy(dst - out.pitch() + 1, dst + 1, viewportWidth);
	}
}

Displacement tileOffset;
Displacement tileShift;
int tileColums;
int tileRows;

void CalcFirstTilePosition(Point &position, Displacement &offset)
{
	// Adjust by player offset and tile grid alignment
	Player &myPlayer = *MyPlayer;
	offset = tileOffset;
	if (myPlayer.isWalking())
		offset += GetOffsetForWalking(myPlayer.AnimInfo, myPlayer._pdir, true);

	position += tileShift;

	// Skip rendering parts covered by the panels
	if (CanPanelsCoverView() && (IsLeftPanelOpen() || IsRightPanelOpen())) {
		int multiplier = (*sgOptions.Graphics.zoom) ? 1 : 2;
		position += Displacement(Direction::East) * multiplier;
		offset.deltaX += -TILE_WIDTH * multiplier / 2 / 2;

		if (IsLeftPanelOpen() && !*sgOptions.Graphics.zoom) {
			offset.deltaX += SidePanelSize.width;
			// SidePanelSize.width accounted for in Zoom()
		}
	}

	// Draw areas moving in and out of the screen
	if (myPlayer.isWalking()) {
		switch (myPlayer._pdir) {
		case Direction::North:
		case Direction::NorthEast:
			offset.deltaY -= TILE_HEIGHT;
			position += Direction::North;
			break;
		case Direction::SouthWest:
		case Direction::West:
			offset.deltaX -= TILE_WIDTH;
			position += Direction::West;
			break;
		case Direction::NorthWest:
			offset.deltaX -= TILE_WIDTH / 2;
			offset.deltaY -= TILE_HEIGHT / 2;
			position += Direction::NorthWest;
		default:
			break;
		}
	}
}

/**
 * @brief Configure render and process screen rows
 * @param fullOut Buffer to render to
 * @param position First tile of view in dPiece coordinate
 * @param offset Amount to offset the rendering in screen space
 */
#ifdef FRANK_DIABLO
/* frank-diablo: rows [y, y + h) of the view: its floor, then what stands on
 * it, only the tile rows that can reach it. Row i is anchored at y =
 * offset.y + i * TILE_HEIGHT / 2 and draws upwards: a floor up to
 * TILE_HEIGHT above it, walls and sprites up to a dungeon piece and more;
 * walking moves things by up to a tile. */
void DxDrawStrip(const Surface &out, Point position, Displacement offset, int rows, int columns, int y, int h)
{
	if (h <= 0)
		return;
	const Surface strip = out.subregionY(y, h);
	const int microLen = static_cast<int>(MicroTileLen);
	const int floorUp = TILE_HEIGHT, contentUp = microLen * (TILE_HEIGHT / 2) + 128, down = TILE_HEIGHT + 16;
	const int contentRows = rows + microLen;
	const auto drawRows = [&](bool floor, int up, int total) {
		// rows [first, last) can reach [y, y + h); first rounded down to
		// even, as rows step in pairs
		int first = (y - down - offset.deltaY) / (TILE_HEIGHT / 2);
		int last = (y + h + up - offset.deltaY) / (TILE_HEIGHT / 2) + 1;
		first = std::max(0, first) & ~1;
		last = std::min(last, total);
		if (first >= last)
			return;
		Point tile = position;
		Point target = Point {} + offset + Displacement { 0, -y };
		int cols = columns;
		for (int i = 0; i < first; i++) {
			target.y += TILE_HEIGHT / 2;
			if ((i & 1) != 0) {
				tile.x++;
				cols--;
				target.x += TILE_WIDTH / 2;
			} else {
				tile.y++;
				cols++;
				target.x -= TILE_WIDTH / 2;
			}
		}
		if (floor)
			DrawFloor(strip, tile, target, last - first, cols);
		else
			DrawTileContent(strip, tile, target, std::max(0, last - first - microLen), cols);
	};
	drawRows(true, floorUp, rows);
	drawRows(false, contentUp, contentRows);
}

void DxDrawViewBottom(const Surface &out);

/* frank-diablo: the bands of a frame, taken by both cores: core 1 never the
 * first (the bottom one: DxDrawViewBottom draws text, core 0's work) */
struct DxBandJob {
	const Surface *out;
	const Surface *fullOut;
	Point position;
	Displacement offset;
	int rows, columns, n;
	int y[16], h[16];
	volatile uint8_t taken[16];
	bool replay; // from the recorded calls (DxReplayBand), else walking the dungeon again
	bool overlay; // a dialog over the view: drawn with each band (DxDrawBandOverlay)
};

/* frank-diablo: what goes over the view (the automap, a store or a talk,
 * the inventory, the spell book, the character panel, the quest log, the
 * stash, a quest text, the spell list, the help, the game menu) is drawn
 * with each band, clipped to its rows, right after it: drawn after all the
 * bands, the scan would catch bands without it (flicker). It places itself
 * from the UI and panel rectangles (the automap from DxAutomapShiftY) and
 * looks at the mouse: all moved up by the band's top, it draws into the
 * band's own surface. */
bool DxOverlayInBands;
/* the item labels (laid out from the recorded view's items, before the
 * bands) are drawn with each band too */
bool DxLabelsInBands;

/* also the text and boxes on the view itself (the shrine and quest
 * messages, chat lines, the chat log, the unique item box, the gold
 * dialogs, the monster health bar, floating numbers): drawn after the
 * bands they flickered, small text a little, many lines a lot */
bool DxBandOverlayWanted()
{
	return AutomapActive || qtextflag || stextflag != TalkID::None || invflag || sbookflag || chrflag || QuestLogIsOpen
	    || IsStashOpen || spselflag || HelpFlag || gmenu_is_active()
	    || ChatLogFlag || ShowUniqueItemInfoBox || DropGoldFlag || IsWithdrawGoldOpen || IsDiabloMsgAvailable()
	    || DxPlrMsgVisible() || DxFloatingNumbersActive() || MyPlayerIsDead
	    || (*sgOptions.Gameplay.enemyHealthBar && leveltype != DTYPE_TOWN && pcursmonst != -1)
	    || (frameflag && gbActive);
}

void DrawFPSText(const Surface &out);

void DxDrawBandOverlay(const Surface &fullOut, Point position, Displacement offset, int y, int h)
{
	Rectangle *const moved[] = { &UIRectangle, &MainPanel, &LeftPanel, &RightPanel };
	for (Rectangle *r : moved)
		r->position.y -= y;
	MousePosition.y -= y;
	DxAutomapShiftY = y;
	DxBandShiftY = y;
	DxTextCull = true; // the text with no row in the band skipped
	const Surface band = fullOut.subregionY(y, h);
	// in DrawView's order
	if (AutomapActive)
		DrawAutomap(band);
	if (DxLabelsInBands)
		DrawItemNameLabels(band);
	DrawMonsterHealthBar(band);
	DrawFloatingNumbers(band, position, offset);
	if (stextflag != TalkID::None && !qtextflag)
		DrawSText(band);
	if (invflag)
		DrawInv(band);
	else if (sbookflag)
		DrawSpellBook(band);
	if (chrflag)
		DrawChr(band);
	else if (QuestLogIsOpen)
		DrawQuestLog(band);
	else if (IsStashOpen)
		DrawStash(band);
	if (ShowUniqueItemInfoBox)
		DrawUniqueInfo(band);
	if (qtextflag)
		DrawQText(band);
	if (spselflag)
		DrawSpellList(band);
	if (DropGoldFlag)
		DrawGoldSplit(band);
	DrawGoldWithdraw(band);
	if (HelpFlag)
		DrawHelp(band);
	if (ChatLogFlag)
		DrawChatLog(band);
	if (IsDiabloMsgAvailable())
		DrawDiabloMsg(band);
	if (MyPlayerIsDead)
		RedBack(band); // the dead hero's red view: drawn after the bands, it flickered
	DrawPlrMsg(band);
	DrawFPSText(band); // "Show FPS": drawn after the bands, the scan caught it half done
	gmenu_draw(band);
	DxTextCull = false;
	DxBandShiftY = 0;
	DxAutomapShiftY = 0;
	MousePosition.y += y;
	for (Rectangle *r : moved)
		r->position.y += y;
}

void DxRunBands(DxBandJob &job, int first)
{
	for (;;) {
		const int b = dx_band_take(job.n, job.y, job.h, job.taken, job.out->region.y, first);
		if (b < 0)
			break;
		if (job.replay)
			DxReplayBand(*job.out, b, job.y[b], job.h[b]);
		else
			DxDrawStrip(*job.out, job.position, job.offset, job.rows, job.columns, job.y[b], job.h[b]);
		if (job.overlay)
			DxDrawBandOverlay(*job.fullOut, job.position, job.offset, job.y[b], job.h[b]);
		if (b == 0)
			DxDrawViewBottom(*job.fullOut); // what the last band carries: before the scan gets there
	}
}

void DxRunBandsCore1(void *arg)
{
	DxRunBands(*static_cast<DxBandJob *>(arg), 1);
}

struct DxStripJob {
	const Surface *out;
	Point position;
	Displacement offset;
	int rows, columns, y, h;
};

void DxRunStripJob(void *arg)
{
	const auto &job = *static_cast<const DxStripJob *>(arg);
	DxDrawStrip(*job.out, job.position, job.offset, job.rows, job.columns, job.y, job.h);
}
#endif

#ifdef FRANK_DIABLO
/* frank-diablo: in band drawing, what sits on the view's last rows (the
 * flasks' tops, the durability and level up icons) is drawn with the last
 * band, and the panel's every-frame parts (the info box) while the scan is
 * out of the panel: drawn after the bands, the scan would see the band
 * without them (flicker) */
bool DxBandFrame;
bool DxViewBottomDrawn;

void DxDrawViewBottom(const Surface &out)
{
	if (!DxBandFrame || DxViewBottomDrawn)
		return;
	DxViewBottomDrawn = true;
	DrawDurIcon(out);
	DrawLevelUpIcon(out);
	control_update_life_mana();
	DrawLifeFlaskUpper(out);
	DrawManaFlaskUpper(out);
}
#endif

void DrawGame(const Surface &fullOut, Point position, Displacement offset)
{
	// Limit rendering to the view area
	const Surface &out = !*sgOptions.Graphics.zoom
	    ? fullOut.subregionY(0, gnViewportHeight)
	    : fullOut.subregionY(0, (gnViewportHeight + 1) / 2);

	int columns = tileColums;
	int rows = tileRows;

	// Skip rendering parts covered by the panels
	if (CanPanelsCoverView() && (IsLeftPanelOpen() || IsRightPanelOpen())) {
		columns -= (*sgOptions.Graphics.zoom) ? 2 : 4;
	}

	UpdateMissilesRendererData();

	// Draw areas moving in and out of the screen
	if (MyPlayer->isWalking()) {
		switch (MyPlayer->_pdir) {
		case Direction::NoDirection:
			break;
		case Direction::North:
		case Direction::South:
			rows += 2;
			break;
		case Direction::NorthEast:
			columns++;
			rows += 2;
			break;
		case Direction::East:
		case Direction::West:
			columns++;
			break;
		case Direction::SouthEast:
		case Direction::SouthWest:
		case Direction::NorthWest:
			columns++;
			rows++;
			break;
		}
	}

#ifdef DUN_RENDER_STATS
	DunRenderStats.clear();
#endif

#ifdef FRANK_DIABLO
	// frank-diablo: the board draws straight into the frame HDMI scans out.
	// Drawn in one go, the scan would catch the floor drawn and the sprites
	// not yet (flicker): the view is drawn in bands instead, each band's
	// floor and then its sprites, and never while the scan is inside it.
	if (!*sgOptions.Graphics.zoom && dx_render_split() > 0) {
		// both cores: core 1 the top strip, this core the rest
		const int split = std::min(dx_render_split(), out.h());
		DxStripJob job { &out, position, offset, rows, columns, 0, split };
		dx_core1_run(&DxRunStripJob, &job);
		DxDrawStrip(out, position, offset, rows, columns, split, out.h() - split);
		dx_core1_wait();
	} else if (!*sgOptions.Graphics.zoom && dx_band_rows() > 0) {
		const int band = dx_band_rows();
		// the bands are independent: each core draws first one the scan
		// is not in; laid out from the bottom: the bottom band holds a full
		// band's rows (DxDrawViewBottom's icons reach 62 rows up)
		DxBandJob job { &out, &fullOut, position, offset, rows, columns, 0, {}, {}, {}, false, false };
		for (int y1 = out.h(); y1 > 0 && job.n < 16; y1 -= band) {
			job.y[job.n] = std::max(0, y1 - band);
			job.h[job.n] = y1 - job.y[job.n];
			job.n++;
		}
		// the view walked once, its drawing recorded (DxOps), then replayed
		// band by band
		if (dx_view_replay) {
			DxNumOps = 0;
			DxRecordOverflow = false;
			DxRecording = true;
			DrawFloor(out, position, Point {} + offset, rows, columns);
			DrawTileContent(out, position, Point {} + offset, rows, columns);
			DxRecording = false;
			job.replay = DxIndexBands(job.n, job.y, job.h);
		}
		// the items' labels are known now (the recording walked them): laid
		// out before the bands, drawn with each
		DxLabelsInBands = job.replay && DxNumLabels > 0;
		if (DxLabelsInBands)
			DxFlushLabels();
		job.overlay = DxLabelsInBands || DxBandOverlayWanted();
		DxOverlayInBands = job.overlay;
		// frank-diablo: the heaviest frames (dx_quality_level 2) with the view
		// still: every other band is drawn, the others the next frame (each
		// band still drawn whole, behind the beam: no flicker; what moves
		// across a band's edge may lag there by a frame). The bottom band
		// (the flasks' tops) every frame.
		static Point dxLastPosition;
		static Displacement dxLastOffset;
		static int dxStillFrames, dxParity;
		const bool still = position == dxLastPosition && offset == dxLastOffset && !MyPlayer->isWalking();
		dxStillFrames = still ? dxStillFrames + 1 : 0;
		dxLastPosition = position;
		dxLastOffset = offset;
		if (job.replay && dx_band_interlace && dx_quality_level() >= 2 && dxStillFrames >= 2) {
			dxParity ^= 1;
			for (int b = 1; b < job.n; b++)
				if ((b & 1) != dxParity)
					job.taken[b] = 1; // not this frame
		}
		// a dialog's text is core 0's work (as DxDrawViewBottom's)
		const bool dual = dx_band_cores() > 1 && job.n > 2 && !job.overlay;
		if (dual)
			dx_core1_run(&DxRunBandsCore1, &job);
		DxRunBands(job, 0);
		if (dual)
			dx_core1_wait();
		if (DxLabelsInBands)
			DxEndItemLabels();
	} else {
		DrawFloor(out, position, Point {} + offset, rows, columns);
		DrawTileContent(out, position, Point {} + offset, rows, columns);
	}
	DxFlushLabels();
#else
	DrawFloor(out, position, Point {} + offset, rows, columns);
	DrawTileContent(out, position, Point {} + offset, rows, columns);
#endif

	if (*sgOptions.Graphics.zoom) {
		Zoom(fullOut.subregionY(0, gnViewportHeight));
	}

#ifdef DUN_RENDER_STATS
	std::vector<std::pair<DunRenderType, size_t>> sortedStats(DunRenderStats.begin(), DunRenderStats.end());
	std::sort(sortedStats.begin(), sortedStats.end(),
	    [](const std::pair<DunRenderType, size_t> &a, const std::pair<DunRenderType, size_t> &b) {
		    return a.first.maskType == b.first.maskType
		        ? static_cast<uint8_t>(a.first.tileType) < static_cast<uint8_t>(b.first.tileType)
		        : static_cast<uint8_t>(a.first.maskType) < static_cast<uint8_t>(b.first.maskType);
	    });
	Point pos { 100, 20 };
	for (size_t i = 0; i < sortedStats.size(); ++i) {
		const auto &stat = sortedStats[i];
		DrawString(out, StrCat(i, "."), Rectangle(pos, Size { 20, 16 }), { UiFlags::AlignRight });
		DrawString(out, MaskTypeToString(stat.first.maskType), { pos.x + 24, pos.y });
		DrawString(out, TileTypeToString(stat.first.tileType), { pos.x + 184, pos.y });
		DrawString(out, FormatInteger(stat.second), Rectangle({ pos.x + 354, pos.y }, Size(40, 16)), { UiFlags::AlignRight });
		pos.y += 16;
	}
#endif
}

/**
 * @brief Start rendering of screen, town variation
 * @param out Buffer to render to
 * @param startPosition Center of view in dPiece coordinates
 */
void DrawView(const Surface &out, Point startPosition)
{
#ifdef _DEBUG
	DebugCoordsMap.clear();
#endif
	Displacement offset = {};
	CalcFirstTilePosition(startPosition, offset);
	DrawGame(out, startPosition, offset);
#ifdef FRANK_DIABLO
	if (!DxOverlayInBands) // frank-diablo: drawn with each band (DxDrawBandOverlay)
#endif
	if (AutomapActive) {
		DrawAutomap(out.subregionY(0, gnViewportHeight));
	}
#ifdef _DEBUG
	bool debugGridTextNeeded = IsDebugGridTextNeeded();
	if (debugGridTextNeeded || DebugGrid) {
		// force redrawing or debug stuff stays on panel on 640x480 resolution
		RedrawEverything();
		char debugGridTextBuffer[10];
		bool megaTiles = IsDebugGridInMegatiles();

		for (auto m : DebugCoordsMap) {
			Point dunCoords = { m.first % MAXDUNX, m.first / MAXDUNX };
			if (megaTiles && (dunCoords.x % 2 == 1 || dunCoords.y % 2 == 1))
				continue;
			Point pixelCoords = m.second;
			if (megaTiles)
				pixelCoords += Displacement { 0, TILE_HEIGHT / 2 };
			if (*sgOptions.Graphics.zoom)
				pixelCoords *= 2;
			if (debugGridTextNeeded && GetDebugGridText(dunCoords, debugGridTextBuffer)) {
				Size tileSize = { TILE_WIDTH, TILE_HEIGHT };
				if (*sgOptions.Graphics.zoom)
					tileSize *= 2;
				DrawString(out, debugGridTextBuffer, { pixelCoords - Displacement { 0, tileSize.height }, tileSize }, { UiFlags::ColorRed | UiFlags::AlignCenter | UiFlags::VerticalCenter });
			}
			if (DebugGrid) {
				auto DrawDebugSquare = [&out](Point center, Displacement hor, Displacement ver, uint8_t col) {
					auto DrawLine = [&out](Point from, Point to, uint8_t col) {
						int dx = to.x - from.x;
						int dy = to.y - from.y;
						int steps = abs(dx) > abs(dy) ? abs(dx) : abs(dy);
						float ix = dx / (float)steps;
						float iy = dy / (float)steps;
						float sx = from.x;
						float sy = from.y;

						for (int i = 0; i <= steps; i++, sx += ix, sy += iy)
							out.SetPixel({ (int)sx, (int)sy }, col);
					};
					DrawLine(center - hor, center + ver, col);
					DrawLine(center + hor, center + ver, col);
					DrawLine(center - hor, center - ver, col);
					DrawLine(center + hor, center - ver, col);
				};

				Displacement hor = { TILE_WIDTH / 2, 0 };
				Displacement ver = { 0, TILE_HEIGHT / 2 };
				if (*sgOptions.Graphics.zoom) {
					hor *= 2;
					ver *= 2;
				}
				Point center = pixelCoords + hor - ver;

				if (megaTiles) {
					hor *= 2;
					ver *= 2;
				}

				uint8_t col = PAL16_BEIGE;

				DrawDebugSquare(center, hor, ver, col);
			}
		}
	}
#endif
#ifdef FRANK_DIABLO
	if (!DxLabelsInBands) // frank-diablo: drawn with each band (DxDrawBandOverlay)
#endif
	DrawItemNameLabels(out);
#ifdef FRANK_DIABLO
	if (!DxOverlayInBands) { // frank-diablo: drawn with each band (DxDrawBandOverlay)
#endif
	DrawMonsterHealthBar(out);
	DrawFloatingNumbers(out, startPosition, offset);
#ifdef FRANK_DIABLO
	}
#endif

#ifdef FRANK_DIABLO
	if (!DxOverlayInBands) // frank-diablo: drawn with each band (DxDrawBandOverlay)
#endif
	if (stextflag != TalkID::None && !qtextflag)
		DrawSText(out);
#ifdef FRANK_DIABLO
	if (DxOverlayInBands) {
		// frank-diablo: drawn with each band (DxDrawBandOverlay)
	} else
#endif
	if (invflag) {
		DrawInv(out);
	} else if (sbookflag) {
		DrawSpellBook(out);
	}

#ifdef FRANK_DIABLO
	if (!DxBandFrame) // frank-diablo: drawn with the last band (DxDrawViewBottom)
#endif
	DrawDurIcon(out);

#ifdef FRANK_DIABLO
	if (DxOverlayInBands) {
		// frank-diablo: drawn with each band (DxDrawBandOverlay)
	} else
#endif
	if (chrflag) {
		DrawChr(out);
	} else if (QuestLogIsOpen) {
		DrawQuestLog(out);
	} else if (IsStashOpen) {
		DrawStash(out);
	}
#ifdef FRANK_DIABLO
	if (!DxBandFrame) // frank-diablo: drawn with the last band (DxDrawViewBottom)
#endif
	DrawLevelUpIcon(out);
#ifdef FRANK_DIABLO
	if (!DxOverlayInBands) // frank-diablo: drawn with each band (DxDrawBandOverlay)
#endif
	if (ShowUniqueItemInfoBox) {
		DrawUniqueInfo(out);
	}
#ifdef FRANK_DIABLO
	if (!DxOverlayInBands) // frank-diablo: drawn with each band (DxDrawBandOverlay)
#endif
	if (qtextflag) {
		DrawQText(out);
	}
#ifdef FRANK_DIABLO
	if (!DxOverlayInBands) // frank-diablo: drawn with each band (DxDrawBandOverlay)
#endif
	if (spselflag) {
		DrawSpellList(out);
	}
#ifdef FRANK_DIABLO
	if (!DxOverlayInBands) { // frank-diablo: drawn with each band (DxDrawBandOverlay)
#endif
	if (DropGoldFlag) {
		DrawGoldSplit(out);
	}
	DrawGoldWithdraw(out);
#ifdef FRANK_DIABLO
	}
#endif
#ifdef FRANK_DIABLO
	if (!DxOverlayInBands) // frank-diablo: drawn with each band (DxDrawBandOverlay)
#endif
	if (HelpFlag) {
		DrawHelp(out);
	}
#ifdef FRANK_DIABLO
	if (!DxOverlayInBands) { // frank-diablo: drawn with each band (DxDrawBandOverlay)
#endif
	if (ChatLogFlag) {
		DrawChatLog(out);
	}
	if (IsDiabloMsgAvailable()) {
		DrawDiabloMsg(out);
	}
#ifdef FRANK_DIABLO
	}
#endif
#ifdef FRANK_DIABLO
	if (MyPlayerIsDead) {
		if (!DxOverlayInBands) // frank-diablo: drawn with each band (DxDrawBandOverlay)
			RedBack(out);
	} else if (PauseMode != 0) {
#else
	if (MyPlayerIsDead) {
		RedBack(out);
	} else if (PauseMode != 0) {
#endif
		gmenu_draw_pause(out);
	}

	DrawControllerModifierHints(out);
#ifdef FRANK_DIABLO
	if (!DxOverlayInBands) // frank-diablo: drawn with each band (DxDrawBandOverlay)
#endif
	DrawPlrMsg(out);
#ifdef FRANK_DIABLO
	if (!DxOverlayInBands) // frank-diablo: drawn with each band (DxDrawBandOverlay)
#endif
	gmenu_draw(out);
	doom_draw(out);
#ifdef FRANK_DIABLO
	// frank-diablo: in band drawing the info box goes with the panel
	// (DrawAndBlit), the flasks' tops with the last band (DxDrawViewBottom)
	if (DxBandFrame) {
		DxDrawViewBottom(out); // when the last band was not drawn (the automap, ...)
		return;
	}
#endif
	DrawInfoBox(out);
	control_update_life_mana(); // Update life/mana totals before rendering any portion of the flask.
	DrawLifeFlaskUpper(out);
	DrawManaFlaskUpper(out);
}

/**
 * @brief Display the current average FPS over 1 sec
 */
#ifdef FRANK_DIABLO
string_view DxFpsFormatted; // frank-diablo: DrawFPS's text, drawn with each band too
void DrawFPSText(const Surface &out)
{
	if (!frameflag || !gbActive)
		return;
	Point position { 8, 68 };
	position.y -= DxBandShiftY; // in a band of the view (DxDrawBandOverlay)
	DrawString(out, DxFpsFormatted, position, { UiFlags::ColorRed });
}
#endif

void DrawFPS(const Surface &out)
{
	static int framesSinceLastUpdate = 0;
#ifdef FRANK_DIABLO
	string_view &formatted = DxFpsFormatted;
#else
	static string_view formatted {};
#endif

	if (!frameflag || !gbActive) {
		return;
	}

	framesSinceLastUpdate++;
	uint32_t runtimeInMs = SDL_GetTicks();
	uint32_t msSinceLastUpdate = runtimeInMs - lastFpsUpdateInMs;
	if (msSinceLastUpdate >= 1000) {
		lastFpsUpdateInMs = runtimeInMs;
		constexpr int FpsPow10 = 10;
		const int fps = 1000 * FpsPow10 * framesSinceLastUpdate / msSinceLastUpdate;
		framesSinceLastUpdate = 0;

		static char buf[15] {};
		const char *end = fps >= 100 * FpsPow10
		    ? BufCopy(buf, fps / FpsPow10, " FPS")
		    : BufCopy(buf, fps / FpsPow10, ".", fps % FpsPow10, " FPS");
		formatted = { buf, static_cast<string_view::size_type>(end - buf) };
	};
#ifdef FRANK_DIABLO
	if (DxOverlayInBands) // frank-diablo: drawn with each band (DxDrawBandOverlay)
		return;
#endif
	DrawString(out, formatted, Point { 8, 68 }, { UiFlags::ColorRed });
}

/**
 * @brief Update part of the screen from the back buffer
 * @param x Back buffer coordinate
 * @param y Back buffer coordinate
 * @param w Back buffer coordinate
 * @param h Back buffer coordinate
 */
void DoBlitScreen(int x, int y, int w, int h)
{
#ifdef DEBUG_DO_BLIT_SCREEN
	const Surface &out = GlobalBackBuffer();
	const uint8_t debugColor = PAL8_RED;
	DrawHorizontalLine(out, Point(x, y), w, debugColor);
	DrawHorizontalLine(out, Point(x, y + h - 1), w, debugColor);
	DrawVerticalLine(out, Point(x, y), h, debugColor);
	DrawVerticalLine(out, Point(x + w - 1, y), h, debugColor);
#endif
	SDL_Rect srcRect = MakeSdlRect(x, y, w, h);
	SDL_Rect dstRect = MakeSdlRect(x, y, w, h);
	BltFast(&srcRect, &dstRect);
}

/**
 * @brief Check render pipeline and update individual screen parts
 * @param out Output surface.
 * @param dwHgt Section of screen to update from top to bottom
 * @param drawDesc Render info box
 * @param drawHp Render health bar
 * @param drawMana Render mana bar
 * @param drawSbar Render belt
 * @param drawBtn Render panel buttons
 */
void DrawMain(const Surface &out, int dwHgt, bool drawDesc, bool drawHp, bool drawMana, bool drawSbar, bool drawBtn)
{
	if (!gbActive || RenderDirectlyToOutputSurface) {
		return;
	}

	assert(dwHgt >= 0 && dwHgt <= gnScreenHeight);

	if (dwHgt > 0) {
		DoBlitScreen(0, 0, gnScreenWidth, dwHgt);
	}
	if (dwHgt < gnScreenHeight) {
		const Point mainPanelPosition = GetMainPanel().position;
		if (drawSbar) {
			DoBlitScreen(mainPanelPosition.x + 204, mainPanelPosition.y + 5, 232, 28);
		}
		if (drawDesc) {
			if (talkflag) {
				// When chat input is displayed, the belt is hidden and the chat moves up.
				DoBlitScreen(mainPanelPosition.x + 171, mainPanelPosition.y + 6, 298, 116);
			} else {
				DoBlitScreen(mainPanelPosition.x + InfoBoxTopLeft.deltaX, mainPanelPosition.y + InfoBoxTopLeft.deltaY,
				    InfoBoxSize.width, InfoBoxSize.height);
			}
		}
		if (drawMana) {
			DoBlitScreen(mainPanelPosition.x + 460, mainPanelPosition.y, 88, 72);
			DoBlitScreen(mainPanelPosition.x + 564, mainPanelPosition.y + 64, 56, 56);
		}
		if (drawHp) {
			DoBlitScreen(mainPanelPosition.x + 96, mainPanelPosition.y, 88, 72);
		}
		if (drawBtn) {
			DoBlitScreen(mainPanelPosition.x + 8, mainPanelPosition.y + 7, 74, 114);
			DoBlitScreen(mainPanelPosition.x + 559, mainPanelPosition.y + 7, 74, 48);
			if (gbIsMultiplayer) {
				DoBlitScreen(mainPanelPosition.x + 86, mainPanelPosition.y + 91, 34, 32);
				DoBlitScreen(mainPanelPosition.x + 526, mainPanelPosition.y + 91, 34, 32);
			}
		}
		if (PrevCursorRect.size.width != 0 && PrevCursorRect.size.height != 0) {
			DoBlitScreen(PrevCursorRect.position.x, PrevCursorRect.position.y, PrevCursorRect.size.width, PrevCursorRect.size.height);
		}
		Rectangle &cursorRect = GetDrawnCursor().rect;
		if (cursorRect.size.width != 0 && cursorRect.size.height != 0) {
			DoBlitScreen(cursorRect.position.x, cursorRect.position.y, cursorRect.size.width, cursorRect.size.height);
		}
	}
}

} // namespace

Displacement GetOffsetForWalking(const AnimationInfo &animationInfo, const Direction dir, bool cameraMode /*= false*/)
{
	// clang-format off
	//                                           South,        SouthWest,    West,         NorthWest,    North,        NorthEast,     East,         SouthEast,
	constexpr Displacement StartOffset[8]    = { {   0, -32 }, {  32, -16 }, {  64,   0 }, {   0,   0 }, {   0,   0 }, {  0,    0 },  { -64,   0 }, { -32, -16 } };
	constexpr Displacement MovingOffset[8]   = { {   0,  32 }, { -32,  16 }, { -64,   0 }, { -32, -16 }, {   0, -32 }, {  32, -16 },  {  64,   0 }, {  32,  16 } };
	// clang-format on

	uint8_t animationProgress = animationInfo.getAnimationProgress();
	Displacement offset = MovingOffset[static_cast<size_t>(dir)];
	offset *= animationProgress;
	offset /= AnimationInfo::baseValueFraction;

	if (cameraMode) {
		offset = -offset;
	} else {
		offset += StartOffset[static_cast<size_t>(dir)];
	}

	return offset;
}

void ClearCursor() // CODE_FIX: this was supposed to be in cursor.cpp
{
	PrevCursorRect = {};
}

void ShiftGrid(int *x, int *y, int horizontal, int vertical)
{
	*x += vertical + horizontal;
	*y += vertical - horizontal;
}

int RowsCoveredByPanel()
{
	auto &mainPanelSize = GetMainPanel().size;
	if (GetScreenWidth() <= mainPanelSize.width) {
		return 0;
	}

	int rows = mainPanelSize.height / TILE_HEIGHT;
	if (*sgOptions.Graphics.zoom) {
		rows /= 2;
	}

	return rows;
}

void CalcTileOffset(int *offsetX, int *offsetY)
{
	uint16_t screenWidth = GetScreenWidth();
	uint16_t viewportHeight = GetViewportHeight();

	int x;
	int y;

	if (!*sgOptions.Graphics.zoom) {
		x = screenWidth % TILE_WIDTH;
		y = viewportHeight % TILE_HEIGHT;
	} else {
		x = (screenWidth / 2) % TILE_WIDTH;
		y = (viewportHeight / 2) % TILE_HEIGHT;
	}

	if (x != 0)
		x = (TILE_WIDTH - x) / 2;
	if (y != 0)
		y = (TILE_HEIGHT - y) / 2;

	*offsetX = x;
	*offsetY = y;
}

void TilesInView(int *rcolumns, int *rrows)
{
	uint16_t screenWidth = GetScreenWidth();
	uint16_t viewportHeight = GetViewportHeight();

	int columns = screenWidth / TILE_WIDTH;
	if ((screenWidth % TILE_WIDTH) != 0) {
		columns++;
	}
	int rows = viewportHeight / TILE_HEIGHT;
	if ((viewportHeight % TILE_HEIGHT) != 0) {
		rows++;
	}

	if (*sgOptions.Graphics.zoom) {
		// Half the number of tiles, rounded up
		if ((columns & 1) != 0) {
			columns++;
		}
		columns /= 2;
		if ((rows & 1) != 0) {
			rows++;
		}
		rows /= 2;
	}

	*rcolumns = columns;
	*rrows = rows;
}

#ifdef FRANK_DIABLO
DX_FLASH_CODE // frank-diablo: SRAM is short
#endif
void CalcViewportGeometry()
{
	const int zoomFactor = *sgOptions.Graphics.zoom ? 2 : 1;
	const int screenWidth = GetScreenWidth() / zoomFactor;
	const int screenHeight = GetScreenHeight() / zoomFactor;
	const int panelHeight = GetMainPanel().size.height / zoomFactor;
	const int pixelsToPanel = screenHeight - panelHeight;
	Point playerPosition { screenWidth / 2, pixelsToPanel / 2 };

	if (*sgOptions.Graphics.zoom)
		playerPosition.y += TILE_HEIGHT / 4;

	const int tilesToTop = (playerPosition.y + TILE_HEIGHT - 1) / TILE_HEIGHT;
	const int tilesToLeft = (playerPosition.x + TILE_WIDTH - 1) / TILE_WIDTH;

	// Location of the center of the tile from which to start rendering, relative to the viewport origin
	Point startPosition = playerPosition - Displacement { tilesToLeft * TILE_WIDTH, tilesToTop * TILE_HEIGHT };

	// Position of the tile from which to start rendering in tile space,
	// relative to the tile the player character occupies
	tileShift = { 0, 0 };
	tileShift += Displacement(Direction::North) * tilesToTop;
	tileShift += Displacement(Direction::West) * tilesToLeft;

	// The rendering loop expects to start on a row with fewer columns
	if (tilesToLeft * TILE_WIDTH >= playerPosition.x) {
		startPosition += Displacement { TILE_WIDTH / 2, -TILE_HEIGHT / 2 };
		tileShift += Displacement(Direction::NorthEast);
	} else if (tilesToTop * TILE_HEIGHT < playerPosition.y) {
		// There is one row above the current row that needs to be rendered,
		// but we skip to the row above it because it has too many columns
		startPosition += Displacement { 0, -TILE_HEIGHT };
		tileShift += Displacement(Direction::North);
	}

	// Location of the bottom-left corner of the bounding box around the
	// tile from which to start rendering, relative to the viewport origin
	tileOffset = { startPosition.x - TILE_WIDTH / 2, startPosition.y + TILE_HEIGHT / 2 - 1 };

	// Compute the number of rows to be rendered as well as
	// the number of columns to be rendered in the first row
	const int viewportHeight = GetViewportHeight() / zoomFactor;
	const Point renderStart = startPosition - Displacement { TILE_WIDTH / 2, TILE_HEIGHT / 2 };
	tileRows = (viewportHeight - renderStart.y + TILE_HEIGHT / 2 - 1) / (TILE_HEIGHT / 2);
	tileColums = (screenWidth - renderStart.x + TILE_WIDTH - 1) / TILE_WIDTH;
}

extern SDL_Surface *PalSurface;

void ClearScreenBuffer()
{
	if (HeadlessMode)
		return;

	assert(PalSurface != nullptr);
	SDL_FillRect(PalSurface, nullptr, 0);
}

#ifdef _DEBUG
void ScrollView()
{
	if (!MyPlayer->HoldItem.isEmpty())
		return;

	if (MousePosition.x < 20) {
		if (dmaxPosition.y - 1 <= ViewPosition.y || dminPosition.x >= ViewPosition.x) {
			if (dmaxPosition.y - 1 > ViewPosition.y) {
				ViewPosition.y++;
			}
			if (dminPosition.x < ViewPosition.x) {
				ViewPosition.x--;
			}
		} else {
			ViewPosition.y++;
			ViewPosition.x--;
		}
	}
	if (MousePosition.x > gnScreenWidth - 20) {
		if (dmaxPosition.x - 1 <= ViewPosition.x || dminPosition.y >= ViewPosition.y) {
			if (dmaxPosition.x - 1 > ViewPosition.x) {
				ViewPosition.x++;
			}
			if (dminPosition.y < ViewPosition.y) {
				ViewPosition.y--;
			}
		} else {
			ViewPosition.y--;
			ViewPosition.x++;
		}
	}
	if (MousePosition.y < 20) {
		if (dminPosition.y >= ViewPosition.y || dminPosition.x >= ViewPosition.x) {
			if (dminPosition.y < ViewPosition.y) {
				ViewPosition.y--;
			}
			if (dminPosition.x < ViewPosition.x) {
				ViewPosition.x--;
			}
		} else {
			ViewPosition.x--;
			ViewPosition.y--;
		}
	}
	if (MousePosition.y > gnScreenHeight - 20) {
		if (dmaxPosition.y - 1 <= ViewPosition.y || dmaxPosition.x - 1 <= ViewPosition.x) {
			if (dmaxPosition.y - 1 > ViewPosition.y) {
				ViewPosition.y++;
			}
			if (dmaxPosition.x - 1 > ViewPosition.x) {
				ViewPosition.x++;
			}
		} else {
			ViewPosition.x++;
			ViewPosition.y++;
		}
	}
}
#endif

void EnableFrameCount()
{
	frameflag = true;
	lastFpsUpdateInMs = SDL_GetTicks();
}

#ifdef FRANK_DIABLO
DX_FLASH_CODE // frank-diablo: SRAM is short
#endif
void scrollrt_draw_game_screen()
{
	if (HeadlessMode)
		return;

	int hgt = 0;

	if (IsRedrawEverything()) {
		RedrawComplete();
		hgt = gnScreenHeight;
	}

	const Surface &out = GlobalBackBuffer();
	UndrawCursor(out);
	DrawMain(out, hgt, false, false, false, false, false);
	DrawCursor(out);

	RenderPresent();
}

#ifdef FRANK_DIABLO
DX_FLASH_CODE // frank-diablo: SRAM is short
#endif
void DrawAndBlit()
{
	if (!gbRunGame || HeadlessMode) {
		return;
	}

	int hgt = 0;
	bool drawHealth = IsRedrawComponent(PanelDrawComponent::Health);
	bool drawMana = IsRedrawComponent(PanelDrawComponent::Mana);
	bool drawControlButtons = IsRedrawComponent(PanelDrawComponent::ControlButtons);
	bool drawBelt = IsRedrawComponent(PanelDrawComponent::Belt);
	bool drawChatInput = talkflag;
	bool drawInfoBox = false;
	bool drawCtrlPan = false;

	const Rectangle &mainPanel = GetMainPanel();

	if (gnScreenWidth > mainPanel.size.width || IsRedrawEverything()) {
		drawHealth = true;
		drawMana = true;
		drawControlButtons = true;
		drawBelt = true;
		drawInfoBox = false;
		drawCtrlPan = true;
		hgt = gnScreenHeight;
	} else if (IsRedrawViewport()) {
		drawInfoBox = true;
		drawCtrlPan = false;
		hgt = gnViewportHeight;
	}

#ifdef FRANK_DIABLO
	dx_frame_begin(); // frank-diablo: the last frame's copy to the screen is over
	const uint32_t dxT0 = dx_time_us();
#endif
	const Surface &out = GlobalBackBuffer();
	UndrawCursor(out);

	nthread_UpdateProgressToNextGameTick();

	const auto drawPanel = [&]() {
#ifdef FRANK_DIABLO
		// frank-diablo: the panel, while the scan is out of it
		dx_panel_begin(mainPanel.position.y, mainPanel.size.height);
		// the panel may go before the view (dxPanelFirst), whose
		// DxDrawViewBottom updates the life and mana: a flask drawn from
		// the last frame's values, then not drawn again until the next
		// change, stayed wrong (a full life flask with a gap)
		control_update_life_mana();
		// and drawn again whenever the fill changed: the life or mana can
		// change without a redraw asked for (the dome above the panel, drawn
		// every frame, showed the new value, the part in the panel the old)
		static int dxLifePer = -1, dxManaPer = -1;
		if (MyPlayer->_pHPPer != dxLifePer)
			drawHealth = true;
		if (MyPlayer->_pManaPer != dxManaPer)
			drawMana = true;
		dxLifePer = MyPlayer->_pHPPer;
		dxManaPer = MyPlayer->_pManaPer;
		if (DxBandFrame)
			DrawInfoBox(out);
#endif
		if (drawCtrlPan) {
			DrawCtrlPan(out);
		}
		if (drawHealth) {
			DrawLifeFlaskLower(out);
		}
		if (drawMana) {
			DrawManaFlaskLower(out);

			DrawSpell(out);
		}
		if (drawControlButtons) {
			DrawCtrlBtns(out);
		}
		if (drawBelt) {
			DrawInvBelt(out);
		}
		if (drawChatInput) {
			DrawTalkPan(out);
		}
		DrawXPBar(out);
		if (*sgOptions.Gameplay.showHealthValues)
			DrawFlaskValues(out, { mainPanel.position.x + 134, mainPanel.position.y + 28 }, MyPlayer->_pHitPoints >> 6, MyPlayer->_pMaxHP >> 6);
		if (*sgOptions.Gameplay.showManaValues)
			DrawFlaskValues(out, { mainPanel.position.x + mainPanel.size.width - 138, mainPanel.position.y + 28 }, MyPlayer->_pMana >> 6, MyPlayer->_pMaxMana >> 6);
#ifdef FRANK_DIABLO
		dx_panel_end();
#endif
	};

#ifdef FRANK_DIABLO
	DxBandFrame = !*sgOptions.Graphics.zoom && dx_band_rows() > 0 && gnScreenWidth == mainPanel.size.width;
	DxViewBottomDrawn = false;
	DxOverlayInBands = false;
	DxLabelsInBands = false;
	DxMissileThin = dx_quality_level();
	DxSkipFrame++; // clx_render.cpp: the clipping walks cached for this frame
	// frank-diablo: the panel is apart from the view: drawn first when the
	// scan is out of its way now, else after the view (no waiting)
	const bool dxPanelFirst = DxBandFrame && dx_panel_ready(mainPanel.position.y, mainPanel.size.height);
	if (dxPanelFirst)
		drawPanel();
	// frank-diablo: a paused view does not change: drawn once (its red
	// tint and text go over the whole view after the bands: drawn again
	// and again, the scan would catch it half done)
	static bool dxPausedDrawn;
	const bool dxPaused = DxBandFrame && PauseMode == 2 && !gmenu_is_active() && hgt != gnScreenHeight;
	if (!dxPaused || !dxPausedDrawn)
		DrawView(out, ViewPosition);
	dxPausedDrawn = dxPaused;
	if (!dxPanelFirst)
		drawPanel();
#else
	DrawView(out, ViewPosition);
	drawPanel();
#endif

	DrawCursor(out);

	DrawFPS(out);

	DrawMain(out, hgt, drawInfoBox, drawHealth, drawMana, drawBelt, drawControlButtons);

	RedrawComplete();
	for (PanelDrawComponent component : enum_values<PanelDrawComponent>()) {
		if (IsRedrawComponent(component)) {
			RedrawComponentComplete(component);
		}
	}

#ifdef FRANK_DIABLO
	dx_phase_add(0, dx_time_us() - dxT0);
#endif
	RenderPresent();
}

} // namespace devilution
