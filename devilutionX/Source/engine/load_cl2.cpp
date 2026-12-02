// Modified for frank-diablo (RP2350 port), 2026. Changes are marked "frank-diablo:".
#include "engine/load_cl2.hpp"

#include <cstdint>
#include <memory>
#include <utility>

#include "mpq/mpq_common.hpp"
#include "utils/str_cat.hpp"

#ifdef UNPACKED_MPQS
#include "engine/load_clx.hpp"
#else
#include "engine/load_file.hpp"
#include "utils/cl2_to_clx.hpp"
#endif

#ifdef FRANK_DIABLO
#include "dx_fcache_dvl.hpp"
#endif

namespace devilution {

OwnedClxSpriteListOrSheet LoadCl2ListOrSheet(const char *pszName, PointerOrValue<uint16_t> widthOrWidths)
{
	char path[MaxMpqPathSize];
	*BufCopy(path, pszName, DEVILUTIONX_CL2_EXT) = '\0';
#ifdef UNPACKED_MPQS
	return LoadClxListOrSheet(path);
#else
#ifdef FRANK_DIABLO
	// frank-diablo: converted sprites go to the flash cache and are used
	// from there (src/port/dx_fcache_dvl.hpp)
	char key[64];
	const bool cacheable = DxFcacheKey(key, sizeof(key), "cl2", path, widthOrWidths);
	if (cacheable) {
		if (std::optional<OwnedClxSpriteListOrSheet> cached = DxFcacheLookup(key))
			return std::move(*cached);
	}
#endif
	size_t size;
	std::unique_ptr<uint8_t[]> data = LoadFileInMem<uint8_t>(path, &size);
#ifdef FRANK_DIABLO
	if (cacheable)
		return DxFcacheStore(key, Cl2ToClx(std::move(data), size, widthOrWidths));
#endif
	return Cl2ToClx(std::move(data), size, widthOrWidths);
#endif
}

} // namespace devilution
