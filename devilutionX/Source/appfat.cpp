// Modified for frank-diablo (RP2350 port), 2026. Changes are marked "frank-diablo:".
/**
 * @file appfat.cpp
 *
 * Implementation of error dialogs.
 */

#include <config.h>

#include <fmt/format.h>

#include "diablo.h"
#include "multi.h"
#include "storm/storm_net.hpp"
#include "utils/language.h"
#include "utils/sdl_thread.h"
#include "utils/str_cat.hpp"
#include "utils/ui_fwd.h"

namespace devilution {

namespace {

/** Set to true when a fatal error is encountered and the application should shut down. */
bool Terminating = false;
/** Thread id of the last callee to FreeDlg(). */
SDL_threadID CleanupThreadId;

/**
 * @brief Cleans up after a fatal application error.
 */
void FreeDlg()
{
	if (Terminating && CleanupThreadId != this_sdl_thread::get_id())
		SDL_Delay(20000);

	Terminating = true;
	CleanupThreadId = this_sdl_thread::get_id();

	if (gbIsMultiplayer) {
		if (SNetLeaveGame(3))
			SDL_Delay(2000);
	}

	SNetDestroy();
}

} // namespace

#ifdef FRANK_DIABLO
// frank-diablo: the error on the console too, given time to get out before
// the board restarts (diablo_quit)
extern "C" void plat_delay_ms(unsigned ms);
void DxFatalLog(string_view title, string_view str)
{
	std::printf("FATAL %.*s: %.*s\n", static_cast<int>(title.size()), title.data(), static_cast<int>(str.size()), str.data());
	std::fflush(stdout);
	plat_delay_ms(300);
}
#endif

void app_fatal(string_view str)
{
#ifdef FRANK_DIABLO
	DxFatalLog("Error", str);
#endif
	FreeDlg();
	UiErrorOkDialog(_("Error"), str);
	diablo_quit(1);
}

#ifdef _DEBUG
void assert_fail(int nLineNo, const char *pszFile, const char *pszFail)
{
	app_fatal(StrCat("assertion failed (", pszFile, ":", nLineNo, ")\n", pszFail));
}
#endif

void ErrDlg(const char *title, string_view error, string_view logFilePath, int logLineNr)
{
	FreeDlg();

	std::string text = fmt::format(fmt::runtime(_(/* TRANSLATORS: Error message that displays relevant information for bug report */ "{:s}\n\nThe error occurred at: {:s} line {:d}")), error, logFilePath, logLineNr);
#ifdef FRANK_DIABLO
	DxFatalLog(title, text);
#endif

	UiErrorOkDialog(title, text);
	diablo_quit(1);
}

void InsertCDDlg(string_view archiveName)
{
	std::string text = fmt::format(
	    fmt::runtime(_("Unable to open main data archive ({:s}).\n"
	                   "\n"
	                   "Make sure that it is in the game folder.")),
	    archiveName);

	UiErrorOkDialog(_("Data File Error"), text);
	diablo_quit(1);
}

void DirErrorDlg(string_view error)
{
	std::string text = fmt::format(fmt::runtime(_(/* TRANSLATORS: Error when Program is not allowed to write data */ "Unable to write to location:\n{:s}")), error);

	UiErrorOkDialog(_("Read-Only Directory Error"), text);
	diablo_quit(1);
}

} // namespace devilution
