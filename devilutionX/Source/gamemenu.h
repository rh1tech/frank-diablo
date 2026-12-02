/* Modified for frank-diablo (RP2350 port), 2026. Changes are marked "frank-diablo:". */
/**
 * @file gamemenu.h
 *
 * Interface of the in-game menu functions.
 */
#pragma once

namespace devilution {

void gamemenu_on();
void gamemenu_off();
void gamemenu_handle_previous();
#ifdef FRANK_DIABLO
void gamemenu_frank_options(); // frank-diablo: F12
#endif
void gamemenu_quit_game(bool bActivate);
void gamemenu_load_game(bool bActivate);
void gamemenu_save_game(bool bActivate);

} // namespace devilution
