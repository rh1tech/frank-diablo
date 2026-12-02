/*
 * frank-diablo — Diablo (devilutionX) for RP2350
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Starts the engine (devilution::DiabloMain) with the port's paths:
 * the game folder (MPQs, diablo.ini, saves) and the folder of
 * devilutionX's own assets (devilutionX/Packaging/resources/assets).
 */

#include <string>
#include <vector>

#include "dx_main.h"

namespace devilution {
int DiabloMain(int argc, char **argv);
namespace paths {
void SetAssetsPath(const std::string &path);
}
} // namespace devilution

extern "C" const char *dx_base_path;

extern "C" int dx_game_main(const char *base, const char *assets, int argc, char **argv) {
    dx_base_path = base;
    devilution::paths::SetAssetsPath(assets);
    static std::vector<char *> args;
    args.clear();
    args.push_back(const_cast<char *>("devilutionx"));
    args.push_back(const_cast<char *>("--data-dir"));
    args.push_back(const_cast<char *>(base));
    args.push_back(const_cast<char *>("--save-dir"));
    args.push_back(const_cast<char *>(base));
    args.push_back(const_cast<char *>("--config-dir"));
    args.push_back(const_cast<char *>(base));
    for (int i = 0; i < argc; i++) args.push_back(argv[i]);
    args.push_back(nullptr);
    return devilution::DiabloMain((int)args.size() - 1, args.data());
}
