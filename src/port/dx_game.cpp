/*
 * frank-diablo — Diablo (devilutionX) for RP2350
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Game commands for the harness (dx_harness.c), to reach a place and hold
 * it for a benchmark:
 *   where          the level, the player's tile, HP, the run state
 *   level N        go to dungeon level N (0: town), at its entrance
 *   god [on|off]   the player's life refilled every frame
 *   heal           life and mana to the maximum once
 *   pos X Y        put the player on tile X, Y (standing)
 *   gold N         set the gold carried
 *   walkto X Y     walk to tile X, Y
 *   roam on|off [R]   keep walking to random tiles within R (default 10)
 *   fight on|off [R]  attack the nearest monster within R (default 12);
 *                  roam (if on) when none is near
 *   monsters       monsters alive within 8 tiles and in all, kills so far
 *   maxchar        level 50, strength/magic/dexterity/vitality 250, every
 *                  spell learned at level 15 (with god: endless mana)
 *   cast NAME      cast a spell at the nearest monster once
 *   autocast NAME|off  fight with that spell instead of the sword
 *   crowd          put the player next to the densest group of monsters
 *   spawn N        monsters (the level's kinds) added around the player up to
 *                  N within 8 tiles: a heavy scene that is the same every time
 * Spell names: firebolt, fireball, lightning, chain, flash, nova, inferno,
 * firewall, flamewave, guardian, golem, apocalypse, elemental, bloodstar,
 * bonespirit, stonecurse.
 * The commands run on the game thread between frames (the console is read
 * from SDL_PollEvent).
 */

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "dx_fcache.h"
#include "dx_harness.h"

#include <SDL.h>

#include "diablo.h"
#include "error.h"
#include "gamemenu.h"
#include "interfac.h"
#include "plrmsg.h"
#include "engine/path.h"
#include "engine/random.hpp"
#include "levels/gendung.h"
#include "levels/trigs.h"
#include "monster.h"
#include "items.h"
#include "cursor.h"
#include "msg.h"
#include "options.h"
#include "player.h"
#include "spelldat.h"
#include "towners.h"

namespace devilution {

namespace {

bool god;
bool roam, fight;

int roamRadius = 10, fightRadius = 12;
uint32_t rng = 12345;
int kills, lastAlive = -1;

int Distance(Point a, Point b) { return std::max(std::abs(a.x - b.x), std::abs(a.y - b.y)); }

uint32_t NextRandom()
{
	rng = rng * 1103515245u + 12345u;
	return rng >> 8;
}

bool Hostile(const Monster &m)
{
	return !m.isInvalid && m.hitPoints >> 6 > 0 && m.mode != MonsterMode::Death && !m.isPlayerMinion()
	    && m.talkMsg == TEXT_NONE;
}

/* the index of the nearest hostile monster within r tiles, or -1 */
int NearestMonster(Point from, int r, int *countNear)
{
	int best = -1, bestDist = r + 1, near = 0;
	for (size_t i = 0; i < ActiveMonsterCount; i++) {
		const int id = ActiveMonsters[i];
		const Monster &m = Monsters[id];
		if (!Hostile(m))
			continue;
		const int d = Distance(from, m.position.tile);
		if (d <= 8)
			near++;
		if (d < bestDist) {
			bestDist = d;
			best = id;
		}
	}
	if (countNear != nullptr)
		*countNear = near;
	return best;
}

int AliveMonsters()
{
	int n = 0;
	for (size_t i = 0; i < ActiveMonsterCount; i++)
		if (Hostile(Monsters[ActiveMonsters[i]]))
			n++;
	return n;
}

void RoamStep(Player &p)
{
	for (int attempt = 0; attempt < 16; attempt++) {
		const int dx = static_cast<int>(NextRandom() % (2 * roamRadius + 1)) - roamRadius;
		const int dy = static_cast<int>(NextRandom() % (2 * roamRadius + 1)) - roamRadius;
		const Point t { p.position.tile.x + dx, p.position.tile.y + dy };
		if (Distance(t, p.position.tile) < roamRadius / 2 || !InDungeonBounds(t) || !IsTileWalkable(t))
			continue;
		// never stopping on (or by) the stairs: standing there changes the level
		bool nearTrigger = false;
		for (int k = 0; k < numtrigs; k++)
			nearTrigger = nearTrigger || Distance(t, trigs[k].position) <= 2;
		if (nearTrigger)
			continue;
		NetSendCmdLoc(MyPlayerId, true, CMD_WALKXY, t);
		return;
	}
}

bool in_game() { return gbRunGame && MyPlayer != nullptr; }

void refill(Player &p) {
	p._pHitPoints = p._pMaxHP;
	p._pHPBase = p._pMaxHPBase;
	p._pMana = p._pMaxMana;
	p._pManaBase = p._pMaxManaBase;
}

SpellID autocast = SpellID::Invalid;

const struct {
	const char *name;
	SpellID id;
} SpellNames[] = {
	{ "firebolt", SpellID::Firebolt }, { "fireball", SpellID::Fireball }, { "lightning", SpellID::Lightning },
	{ "chain", SpellID::ChainLightning }, { "flash", SpellID::Flash }, { "nova", SpellID::Nova },
	{ "inferno", SpellID::Inferno }, { "firewall", SpellID::FireWall }, { "flamewave", SpellID::FlameWave },
	{ "guardian", SpellID::Guardian }, { "golem", SpellID::Golem }, { "apocalypse", SpellID::Apocalypse },
	{ "elemental", SpellID::Elemental }, { "bloodstar", SpellID::BloodStar }, { "bonespirit", SpellID::BoneSpirit },
	{ "stonecurse", SpellID::StoneCurse },
};

SpellID SpellByName(const char *name)
{
	for (const auto &s : SpellNames)
		if (!strcmp(name, s.name))
			return s.id;
	return SpellID::Invalid;
}

void CastAt(SpellID spell, Point target)
{
	NetSendCmdLocParam3(true, CMD_SPELLXY, target, static_cast<uint16_t>(spell), static_cast<uint16_t>(SpellType::Spell), 0);
}

void MaxChar(Player &p)
{
	p._pLevel = 50;
	p._pBaseStr = p._pBaseMag = p._pBaseDex = p._pBaseVit = 250;
	p._pMaxHPBase = p._pHPBase = 2000 << 6;
	p._pMaxManaBase = p._pManaBase = 2000 << 6;
	for (int8_t i = 1; i <= static_cast<int8_t>(SpellID::LastDiablo); i++) {
		p._pMemSpells |= uint64_t { 1 } << (i - 1);
		p._pSplLvl[i] = 15;
	}
	CalcPlrInv(p, true);
	refill(p);
}

/* the free floor tile next to the densest group of hostile monsters */
bool CrowdTile(Point &out)
{
	int best = -1;
	Point bestAt;
	for (size_t i = 0; i < ActiveMonsterCount; i++) {
		const Monster &m = Monsters[ActiveMonsters[i]];
		if (!Hostile(m))
			continue;
		int n = 0;
		for (size_t k = 0; k < ActiveMonsterCount; k++)
			if (Hostile(Monsters[ActiveMonsters[k]]) && Distance(m.position.tile, Monsters[ActiveMonsters[k]].position.tile) <= 5)
				n++;
		if (n > best) {
			best = n;
			bestAt = m.position.tile;
		}
	}
	if (best < 0)
		return false;
	for (int r = 2; r < 8; r++)
		for (int dy = -r; dy <= r; dy++)
			for (int dx = -r; dx <= r; dx++) {
				const Point t { bestAt.x + dx, bestAt.y + dy };
				if (InDungeonBounds(t) && IsTileWalkable(t) && dMonster[t.x][t.y] == 0 && dPlayer[t.x][t.y] == 0
				    && dObject[t.x][t.y] == 0) {
					out = t;
					return true;
				}
			}
	return false;
}

} // namespace

/* the dungeon or the town is on screen (not a menu, not a load screen) */
extern "C" int dx_game_in_play(void) { return in_game() ? 1 : 0; }

/* every frame (plat_video_flip) */
extern "C" void dx_game_frame(void) {
	if (!in_game())
		return;
	Player &p = *MyPlayer;
	if (god)
		refill(p);
	static int aliveLevel = -1;
	const int alive = AliveMonsters();
	if (aliveLevel == currlevel && lastAlive >= 0 && alive < lastAlive && currlevel != 0)
		kills += lastAlive - alive;
	lastAlive = alive;
	aliveLevel = currlevel;
	if ((!roam && !fight) || p._pmode != PM_STAND || p.destAction != ACTION_NONE)
		return;
	// a command at most every 400 ms: each one runs the path finder, and one
	// a frame for a monster out of reach was most of the frame time
	static uint32_t nextCommand;
	static int lastTarget = -1, sameTargetTries;
	const uint32_t now = SDL_GetTicks();
	if (static_cast<int32_t>(now - nextCommand) < 0)
		return;
	nextCommand = now + 400;
	if (fight) {
		const int target = NearestMonster(p.position.tile, fightRadius, nullptr);
		// standing again with the same target: not reached; after a few
		// tries roam instead for a while
		sameTargetTries = target == lastTarget ? sameTargetTries + 1 : 0;
		lastTarget = target;
		if (target >= 0 && sameTargetTries < 4) {
			if (autocast != SpellID::Invalid) {
				CastAt(autocast, Monsters[target].position.tile);
				sameTargetTries = 0; // a spell does not need to reach it
			} else {
				NetSendCmdParam1(true, CMD_ATTACKID, static_cast<uint16_t>(target));
			}
			return;
		}
		if (sameTargetTries >= 12)
			sameTargetTries = 0;
		RoamStep(p);
		return;
	}
	if (roam)
		RoamStep(p);
}

/* "hbar pin": the cursor's monster held on the nearest one, as a hand on
 * the mouse would (diablo.cpp, after CheckCursMove) */
bool DxHbarPin;
void DxBenchCursMove()
{
	if (DxHbarPin && in_game())
		pcursmonst = NearestMonster(MyPlayer->position.tile, 12, nullptr);
}

extern "C" unsigned dx_ev_pushed_user, dx_ev_dropped, dx_ev_taken_user; // src/sdl/fsdl.c

extern "C" int dx_game_command(const char *line) {
	int a, b;
	if (!strcmp(line, "where")) {
		if (!in_game()) {
			printf("WHERE menu\n");
			return 1;
		}
		if (IsProgress) { // a level loading: the hero may stand already, the load is not over
			printf("WHERE loading\n");
			return 1;
		}
		const Player &p = *MyPlayer;
		printf("WHERE level %d%s type %d tile %d %d hp %d/%d mode %d god %d\n", currlevel, setlevel ? " (set)" : "",
		    static_cast<int>(leveltype), p.position.tile.x, p.position.tile.y, p._pHitPoints >> 6,
		    p._pMaxHP >> 6, static_cast<int>(p._pmode), god);
		return 1;
	}
	if (sscanf(line, "lostlevel %d", &a) == 1 || !strcmp(line, "freeze")) {
		/* the bench: a level change whose event is lost (taken off the queue
		 * as a load's handler would drop it), or a hero in PM_NEWLVL with no
		 * change at all: diablo.cpp's watch must bring the hero back */
		if (!in_game()) {
			printf("ERR %s: not in a game\n", line);
			return 1;
		}
		Player &p = *MyPlayer;
		if (line[0] == 'l') {
			StartNewLvl(p, a == 0 ? interface_mode::WM_DIABTOWNWARP : interface_mode::WM_DIABNEXTLVL, a);
			SDL_Event e;
			const int n = SDL_PeepEvents(&e, 1, SDL_GETEVENT, SDL_ALLEVENTS);
			printf("OK %s (the change's event taken off the queue: %d, type %d)\n", line, n, n > 0 ? e.type : -1);
		} else {
			p._pmode = PM_NEWLVL;
			p._pInvincible = true;
			printf("OK freeze\n");
		}
		return 1;
	}
	if (sscanf(line, "level %d", &a) == 1) {
		if (!in_game() || a < 0 || a > 16) {
			printf("ERR level %d\n", a);
			return 1;
		}
		Player &p = *MyPlayer;
		if (p._pmode == PM_NEWLVL || IsProgress) {
			/* a level change is on (its own, or the game's): another would be
			 * lost in it (the loads drop the events that come meanwhile) */
			printf("ERR level %d: a level change is on\n", a);
			return 1;
		}
		if (!setlevel && p.isOnLevel(a)) {
			printf("OK already on %d\n", a);
			return 1;
		}
		const unsigned taken = dx_ev_taken_user;
		StartNewLvl(p, a == 0 ? interface_mode::WM_DIABTOWNWARP : interface_mode::WM_DIABNEXTLVL, a);
		printf("OK level %d (events: user pushed %u, taken %u before, dropped %u; mode %d)\n", a, dx_ev_pushed_user, taken,
		    dx_ev_dropped, static_cast<int>(p._pmode));
		return 1;
	}
	if (!strcmp(line, "savegame") || !strcmp(line, "loadgame")) {
		/* the game menu's Save Game / Load Game, without the menu; the
		 * console is polled during a load too: one at a time */
		static bool busy;
		if (!in_game() || busy) {
			printf("ERR %s: %s\n", line, busy ? "busy" : "not in a game");
			return 1;
		}
		busy = true;
		if (line[0] == 's')
			gamemenu_save_game(false);
		else
			gamemenu_load_game(false);
		busy = false;
		printf("OK %s\n", line);
		return 1;
	}
	if (!strncmp(line, "god", 3)) {
		god = strstr(line, "off") == nullptr;
		printf("OK god %d\n", god);
		return 1;
	}
	if (!strcmp(line, "heal")) {
		if (in_game()) refill(*MyPlayer);
		printf("OK\n");
		return 1;
	}
	if (sscanf(line, "pos %d %d", &a, &b) == 2) {
		if (!in_game() || a < 0 || b < 0 || a >= MAXDUNX || b >= MAXDUNY) {
			printf("ERR pos\n");
			return 1;
		}
		Player &p = *MyPlayer;
		FixPlayerLocation(p, p._pdir);
		dPlayer[p.position.tile.x][p.position.tile.y] = 0;
		p.position.tile = { static_cast<WorldTileCoord>(a), static_cast<WorldTileCoord>(b) };
		p.position.future = p.position.tile;
		p.position.old = p.position.tile;
		dPlayer[a][b] = static_cast<int8_t>(MyPlayerId + 1);
		ClrPlrPath(p);
		StartStand(p, p._pdir);
		ViewPosition = p.position.tile;
		printf("OK pos %d %d\n", a, b);
		return 1;
	}
	/* "talk N": next to towner N (in town), talking: the store and talk
	 * menus for the flicker checks */
	if (sscanf(line, "talk %d", &a) == 1) {
		if (!in_game() || currlevel != 0 || a < 0 || a >= NUM_TOWNERS) {
			printf("ERR talk\n");
			return 1;
		}
		const Point t = Towners[a].position;
		for (const Displacement d : { Displacement { 1, 0 }, Displacement { 0, 1 }, Displacement { -1, 0 }, Displacement { 0, -1 }, Displacement { 1, 1 } }) {
			const Point q = t + d;
			if (!IsTileWalkable(q) || dMonster[q.x][q.y] != 0 || dPlayer[q.x][q.y] != 0)
				continue;
			char cmd[32];
			std::snprintf(cmd, sizeof(cmd), "pos %d %d", q.x, q.y);
			dx_game_command(cmd);
			TalkToTowner(*MyPlayer, a);
			printf("OK talk %d (%.*s)\n", a, static_cast<int>(Towners[a].name.size()), Towners[a].name.data());
			return 1;
		}
		printf("ERR talk: no free tile\n");
		return 1;
	}
	if (!strncmp(line, "fcache", 6)) {
		extern bool dx_fcache_verbose;
		if (strstr(line, "verbose")) dx_fcache_verbose = !dx_fcache_verbose;
		if (strstr(line, "verify")) {
			extern int dx_fcache_verify(void);
			dx_fcache_verify();
		}
		if (strstr(line, "list")) {
			extern void dx_fcache_list(void);
			dx_fcache_list();
		}
		dx_fcache_report();
		return 1;
	}
	if (!strcmp(line, "maxchar")) {
		if (in_game()) MaxChar(*MyPlayer);
		printf("OK\n");
		return 1;
	}
	{
		char name[32];
		if (sscanf(line, "cast %31s", name) == 1) {
			const SpellID spell = SpellByName(name);
			const int target = in_game() ? NearestMonster(MyPlayer->position.tile, 20, nullptr) : -1;
			if (spell == SpellID::Invalid || !in_game()) {
				printf("ERR cast %s\n", name);
				return 1;
			}
			CastAt(spell, target >= 0 ? Monsters[target].position.tile : MyPlayer->position.tile + Displacement { 2, 2 });
			printf("OK\n");
			return 1;
		}
		if (sscanf(line, "autocast %31s", name) == 1) {
			autocast = SpellByName(name);
			printf("OK autocast %s\n", autocast == SpellID::Invalid ? "off" : name);
			return 1;
		}
	}
	/* "hbar on|off|pin|type": the enemy health bar option, the cursor held
	 * on the nearest monster, the monster type's border */
	if (!strncmp(line, "hbar", 4)) {
		if (strstr(line, "on") || strstr(line, "pin")) {
			sgOptions.Gameplay.enemyHealthBar.SetValue(true);
			DxHbarPin = strstr(line, "pin") != nullptr;
		}
		if (strstr(line, "off")) {
			DxHbarPin = false;
			sgOptions.Gameplay.enemyHealthBar.SetValue(false);
		}
		if (strstr(line, "type"))
			sgOptions.Gameplay.showMonsterType.SetValue(!*sgOptions.Gameplay.showMonsterType);
		printf("OK hbar %d pin %d type %d cursmonst %d\n", *sgOptions.Gameplay.enemyHealthBar ? 1 : 0, DxHbarPin ? 1 : 0,
		    *sgOptions.Gameplay.showMonsterType ? 1 : 0, pcursmonst);
		return 1;
	}
	/* "opt NAME N": a game option by its menu name ('_' for a space): a
	 * yes/no one 0 or 1, a list one its entry's index */
	{
		char name[48];
		if (sscanf(line, "opt %47s %d", name, &a) == 2) {
			for (char *c = name; *c; c++)
				if (*c == '_') *c = ' ';
			for (OptionCategoryBase *cat : sgOptions.GetCategories()) {
				for (OptionEntryBase *e : cat->GetEntries()) {
					if (e->GetName() != name)
						continue;
					if (e->GetType() == OptionEntryType::Boolean)
						static_cast<OptionEntryBoolean *>(e)->SetValue(a != 0);
					else if (e->GetType() == OptionEntryType::List)
						static_cast<OptionEntryListBase *>(e)->SetActiveListIndex(static_cast<size_t>(a));
					printf("OK opt %s = %s\n", name, std::string(e->GetValueDescription()).c_str());
					return 1;
				}
			}
			printf("ERR no option %s\n", name);
			return 1;
		}
	}
	if (!strcmp(line, "crowd")) {
		Point t;
		if (!in_game() || !CrowdTile(t)) {
			printf("ERR no monsters\n");
			return 1;
		}
		char cmd[32];
		std::snprintf(cmd, sizeof(cmd), "pos %d %d", t.x, t.y);
		return dx_game_command(cmd);
	}
	if (sscanf(line, "spawn %d", &a) == 1) {
		int added = 0, near = 0, tries = 0;
		if (in_game())
			NearestMonster(MyPlayer->position.tile, 8, &near);
		a -= near;
		if (in_game() && LevelMonsterTypeCount > 0 && a > 0) {
			const Point c = MyPlayer->position.tile;
			for (int r = 2; r <= 7 && added < a; r++) {
				for (int dy = -r; dy <= r && added < a; dy++) {
					for (int dx = -r; dx <= r && added < a; dx++) {
						if (std::max(std::abs(dx), std::abs(dy)) != r || ActiveMonsterCount >= MaxMonsters)
							continue;
						const Point t = c + Displacement { dx, dy };
						if (!InDungeonBounds(t) || IsTileOccupied(t))
							continue;
						// the level's scattered kinds only: not Diablo, not the golem
						// (special: drawing a copy spawned as an ordinary monster crashed)
						size_t type = static_cast<size_t>(added + tries++) % LevelMonsterTypeCount;
						for (size_t k = 0; k < LevelMonsterTypeCount && (LevelMonsterTypes[type].placeFlags & PLACE_SCATTER) == 0; k++)
							type = (type + 1) % LevelMonsterTypeCount;
						if ((LevelMonsterTypes[type].placeFlags & PLACE_SCATTER) == 0)
							continue;
						if (AddMonster(t, Direction::South, type, true) != nullptr)
							added++;
					}
				}
			}
		}
		printf("OK spawn %d\n", added);
		return 1;
	}
	if (sscanf(line, "walkto %d %d", &a, &b) == 2) {
		if (in_game()) NetSendCmdLoc(MyPlayerId, true, CMD_WALKXY, Point { a, b });
		printf("OK\n");
		return 1;
	}
	if (!strncmp(line, "roam", 4)) {
		roam = strstr(line, "off") == nullptr;
		if (sscanf(line, "roam %*s %d", &a) == 1 && a > 1) roamRadius = a;
		printf("OK roam %d radius %d\n", roam, roamRadius);
		return 1;
	}
	if (!strncmp(line, "fight", 5)) {
		fight = strstr(line, "off") == nullptr;
		if (sscanf(line, "fight %*s %d", &a) == 1 && a > 1) fightRadius = a;
		printf("OK fight %d radius %d\n", fight, fightRadius);
		return 1;
	}
	if (!strcmp(line, "monsters")) {
		int near = 0;
		if (in_game()) NearestMonster(MyPlayer->position.tile, 1000, &near);
		printf("MONSTERS near %d alive %d kills %d\n", near, in_game() ? AliveMonsters() : 0, kills);
		return 1;
	}
	/* "hp N": the life set to N (the flask checks) */
	if (sscanf(line, "hp %d", &a) == 1) {
		if (in_game()) SetPlayerHitPoints(*MyPlayer, std::max(1, a) << 6);
		printf("OK hp %d\n", a);
		return 1;
	}
	/* "dmsg TEXT": a shrine-style message box over the view; "say TEXT":
	 * a chat line (the text flicker checks) */
	if (!strncmp(line, "dmsg ", 5)) {
		if (in_game()) InitDiabloMsg(string_view(line + 5));
		printf("OK\n");
		return 1;
	}
	if (!strncmp(line, "say ", 4)) {
		if (in_game()) EventPlrMsg(string_view(line + 4));
		printf("OK\n");
		return 1;
	}
	/* "items N": N random items dropped around the player (the labels) */
	if (sscanf(line, "items %d", &a) == 1) {
		int added = 0;
		if (in_game()) {
			const Point c = MyPlayer->position.tile;
			for (int r = 1; r <= 4 && added < a; r++)
				for (int dy = -r; dy <= r && added < a; dy++)
					for (int dx = -r; dx <= r && added < a; dx++) {
						const Point t = c + Displacement { dx, dy };
						if (std::max(std::abs(dx), std::abs(dy)) != r || !InDungeonBounds(t) || !IsTileWalkable(t) || dItem[t.x][t.y] != 0)
							continue;
						CreateRndItem(t, false, false, false);
						added++;
					}
		}
		printf("OK items %d\n", added);
		return 1;
	}
	/* "unique N": unique item N (items.h _unique_items: 0 the Butcher's
	 * Cleaver) dropped next to the player, as a monster's death drops it */
	if (sscanf(line, "unique %d", &a) == 1) {
		int rows = 0; // the table ends with a UITYPE_INVALID row (itemdat.cpp)
		while (UniqueItems[rows].UIItemId != UITYPE_INVALID)
			rows++;
		if (in_game() && a >= 0 && a < rows) {
			const Item *it = SpawnUnique(static_cast<_unique_items>(a), MyPlayer->position.tile + Direction::South, std::nullopt, false);
			if (it != nullptr)
				printf("OK unique %d at %d %d\n", a, it->position.x, it->position.y);
			else
				printf("unique %d: none\n", a);
		} else {
			printf("unique: not in the game, or no such item\n");
		}
		return 1;
	}
	/* "give N": base item N (itemdat.h _item_indexes; "give identify": the
	 * scroll of identify) into the belt, or the inventory */
	if (!strcmp(line, "give identify") || sscanf(line, "give %d", &a) == 1) {
		if (!strcmp(line, "give identify"))
			a = IDI_IDENTIFY;
		bool placed = false;
		if (in_game() && a >= 0 && a < IDI_LAST) {
			Item item;
			InitializeItem(item, static_cast<_item_indexes>(a));
			GenerateNewSeed(item);
			item.updateRequiredStatsCacheForPlayer(*MyPlayer);
			placed = AutoPlaceItemInBelt(*MyPlayer, item, true) || AutoPlaceItemInInventory(*MyPlayer, item, true);
			CalcPlrInv(*MyPlayer, true);
		}
		printf(placed ? "OK give %d\n" : "give %d: not placed\n", a);
		return 1;
	}
	/* "identify": every item in the inventory identified, as a scroll does
	 * (CheckIdentify), with no cursor on it */
	if (!strcmp(line, "identify")) {
		int n = 0;
		if (in_game())
			for (int i = 0; i < MyPlayer->_pNumInv; i++)
				if (!MyPlayer->InvList[i]._iIdentified) {
					CheckIdentify(*MyPlayer, NUM_INVLOC + i);
					n++;
				}
		printf("OK identify %d\n", n);
		return 1;
	}
	if (sscanf(line, "gold %d", &a) == 1) {
		if (in_game()) MyPlayer->_pGold = a;
		printf("OK\n");
		return 1;
	}
	return 0;
}

} // namespace devilution
