// Modified for frank-diablo (RP2350 port), 2026. Changes are marked "frank-diablo:".
#include "engine/load_cel.hpp"

#include <cstddef>
#include <cstdint>

#ifdef DEBUG_CEL_TO_CL2_SIZE
#include <iostream>
#endif

#include "mpq/mpq_common.hpp"
#include "utils/str_cat.hpp"

#ifdef UNPACKED_MPQS
#include "engine/load_clx.hpp"
#else
#include "engine/load_file.hpp"
#include "utils/cel_to_clx.hpp"
#endif

#ifdef FRANK_DIABLO
#include "dx_fcache_dvl.hpp"
#endif

namespace devilution {

OwnedClxSpriteListOrSheet LoadCelListOrSheet(const char *pszName, PointerOrValue<uint16_t> widthOrWidths)
{
	char path[MaxMpqPathSize];
	*BufCopy(path, pszName, DEVILUTIONX_CEL_EXT) = '\0';
#ifdef UNPACKED_MPQS
	return LoadClxListOrSheet(path);
#else
#ifdef FRANK_DIABLO
	// frank-diablo: converted sprites go to the flash cache and are used
	// from there (src/port/dx_fcache_dvl.hpp)
	char key[64];
	const bool cacheable = DxFcacheKey(key, sizeof(key), "cel", path, widthOrWidths);
	if (cacheable) {
		if (std::optional<OwnedClxSpriteListOrSheet> cached = DxFcacheLookup(key))
			return std::move(*cached);
	}
#endif
	size_t size;
	std::unique_ptr<uint8_t[]> data = LoadFileInMem<uint8_t>(path, &size);
#ifdef FRANK_DIABLO
	if (cacheable) {
		OwnedClxSpriteListOrSheet sprites = CelToClx(data.get(), size, widthOrWidths);
		data = nullptr;
		return DxFcacheStore(key, std::move(sprites));
	}
#endif
#ifdef DEBUG_CEL_TO_CL2_SIZE
	std::cout << path;
#endif
	return CelToClx(data.get(), size, widthOrWidths);
#endif
}

} // namespace devilution
