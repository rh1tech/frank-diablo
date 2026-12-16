// Modified for frank-diablo (RP2350 port), 2026. Changes are marked "frank-diablo:".
#include "engine/surface.hpp"

#include <cstdint>
#include <cstring>
#ifdef FRANK_DIABLO
#include <cstdio> // frank-diablo: the blit check's report
#endif

namespace devilution {

namespace {

template <bool SkipColorIndexZero>
#ifdef FRANK_DIABLO
void SurfaceBlit(const Surface &src, SDL_Rect srcRect, const Surface &dst, Point dstPosition, const void *caller)
#else
void SurfaceBlit(const Surface &src, SDL_Rect srcRect, const Surface &dst, Point dstPosition)
#endif
{
	// We do not use `SDL_BlitSurface` here because the palettes may be different objects
	// and SDL would attempt to map them.

	dst.Clip(&srcRect, &dstPosition);
	if (srcRect.w <= 0 || srcRect.h <= 0)
		return;
#ifdef FRANK_DIABLO
	// frank-diablo: a destination whose region runs past its SDL surface
	// (a subregion taken past the end): the copy would write past the
	// frame, over the main stack and SCRATCH_X (the HSTX IRQ's code). Not
	// drawn, reported once with the caller
	{
		const SDL_Rect &r = dst.region;
		if (r.y + dstPosition.y + srcRect.h > dst.surface->h || r.x + dstPosition.x + srcRect.w > dst.surface->w
		    || r.y + dstPosition.y < 0 || r.x + dstPosition.x < 0) {
			static bool told;
			if (!told) {
				told = true;
				std::printf("BLIT past the surface (%dx%d): region %d,%d %dx%d, at %d,%d, %dx%d, from %p\n",
				    dst.surface->w, dst.surface->h, r.x, r.y, r.w, r.h, dstPosition.x, dstPosition.y, srcRect.w, srcRect.h,
				    caller);
			}
			return;
		}
	}
#endif

	const std::uint8_t *srcBuf = src.at(srcRect.x, srcRect.y);
	const auto srcPitch = src.pitch();
	std::uint8_t *dstBuf = &dst[dstPosition];
	const auto dstPitch = dst.pitch();

	for (unsigned h = srcRect.h; h != 0; --h) {
		if (SkipColorIndexZero) {
			for (unsigned w = srcRect.w; w != 0; --w) {
				if (*srcBuf != 0)
					*dstBuf = *srcBuf;
				++srcBuf, ++dstBuf;
			}
			srcBuf += srcPitch - srcRect.w;
			dstBuf += dstPitch - srcRect.w;
		} else {
			std::memcpy(dstBuf, srcBuf, srcRect.w);
			srcBuf += srcPitch;
			dstBuf += dstPitch;
		}
	}
}

} // namespace

void Surface::BlitFrom(const Surface &src, SDL_Rect srcRect, Point targetPosition) const
{
#ifdef FRANK_DIABLO
	SurfaceBlit</*SkipColorIndexZero=*/false>(src, srcRect, *this, targetPosition, __builtin_return_address(0)); // frank-diablo: the caller, for the check
#else
	SurfaceBlit</*SkipColorIndexZero=*/false>(src, srcRect, *this, targetPosition);
#endif
}

void Surface::BlitFromSkipColorIndexZero(const Surface &src, SDL_Rect srcRect, Point targetPosition) const
{
#ifdef FRANK_DIABLO
	SurfaceBlit</*SkipColorIndexZero=*/true>(src, srcRect, *this, targetPosition, __builtin_return_address(0)); // frank-diablo: the caller, for the check
#else
	SurfaceBlit</*SkipColorIndexZero=*/true>(src, srcRect, *this, targetPosition);
#endif
}

} // namespace devilution
