<a href="https://frank2350.com/"><img src="https://raw.githubusercontent.com/rh1tech/frank/master/.github/frank-banner.svg" alt="FRANK: small boards that run old computers and consoles. frank2350.com, rh1.tech, by Mikhail Matveev" width="100%"></a>

<p align="center"><a href="https://frank2350.com/"><b>frank2350.com</b></a> · <a href="https://frank2350.com/firmware">All firmware</a> · <a href="https://rh1.tech/">rh1.tech</a></p>

# frank-diablo

Diablo for the RP2350: DevilutionX 1.5.5 running at 640×480 on HDMI (HSTX, or
PIO on the boards whose HDMI pins HSTX cannot reach),
with sound over HDMI or the board's I2S DAC, a USB keyboard and mouse, and the
game data on an SD card (over SPI: on the FRANK Next, on its SDIO pins). The
boards (frank-sdk board files, 504 MHz):

| Board | Image | Sound | USB keyboard/mouse | Tested |
|---|---|---|---|---|
| FRANK M2 (Murmulator 2.0) | `m2_frank-diablo_A_BB.uf2` | HDMI, TDA1387 I2S DAC | native port | yes |
| FRANK Next rev A (the master) | `na_frank-diablo_A_BB.uf2` | HDMI, TLV320 codec | native port (its hub) | built, not run |
| FRANK Next rev B (the master) | `nb_frank-diablo_A_BB.uf2` | HDMI, TLV320 codec | native port (its hub) | built, not run |
| Olimex RP2350pc | `ol_frank-diablo_A_BB.uf2` | HDMI, ES8311 codec | native port (its hub) | built, not run |
| FRANK Nano | `fn_frank-diablo_A_BB.uf2` | HDMI | PIO-USB | yes |
| FRANK Z0 | `fz_frank-diablo_A_BB.uf2` | HDMI, TLV320 codec, or a PCM5122 HAT | PIO-USB | built, not run |
| Waveshare RP2350-PiZero | `z0_frank-diablo_A_BB.uf2` | HDMI (PIO), a PCM5102A I2S module, or a PCM5122 HAT | both ports (native and PIO-USB) | yes |
| Pimoroni Pico DV Demo Base, Pico Plus 2 | `dv_frank-diablo_A_BB.uf2` | HDMI (PIO), PCM5100A I2S DAC | native port | built, not run |

A PCM5122 DAC HAT, when one answers on its I2C, is the I2S output instead of
the board's own DAC (Z0, FZ); those two boards have no PS/2 keyboard. PIO HDMI
(Z0, DV, or any HSTX board built with `HDMI=pio`) was run on the M2's HDMI
pins: the picture and the sound over HDMI as on HSTX, each colour at the
nearest DC-balanced TMDS level (close, not exact). The UKTailwind Pico
Computer 3 is no longer built: frank-sdk marks it unstable (378 MHz at most).

On the PiZero both USB sockets are hosts; the SRAM that takes is found by
running the sprite renderer from flash and an 8 KB tile cache there (16 KB on
the other PIO HDMI builds). A USB host build polls USB for 3 s before the game
starts: a Logitech receiver on a hub drops off the bus once after power-on and
was otherwise never enumerated again (a dead keyboard, the mouse working).

![Welcome screen](screenshots/welcome.png)
![Main menu](screenshots/menu.png)
![Tristram](screenshots/town.png)
![FRANK Options](screenshots/settings.png)
![The caves](screenshots/caves.png)
![Hell](screenshots/hell.png)

The exact frames from the board (the M2), taken over its console (`shot`).

| | |
|---|---|
| CPU | RP2350B at 504 MHz (1.65 V; the UKTailwind 378 MHz), both cores |
| Memory | 520 KB SRAM, 8 MB PSRAM, 16 MB flash; PSRAM and flash at 126 MHz by default (`psram_mhz` / `flash_mhz` in `/diablo/frank.cfg`, up to the board file's tuned speed: the M2's PSRAM 168) |
| Video | 640×480@60 HDMI, 8-bit paletted, drawn in SRAM |
| Sound | 22050 Hz stereo, over HDMI (44.1 kHz data islands) or the I2S DAC (88.2 kHz through a 4x low-pass FIR; the codecs 2x: the Next's 44.1 kHz, the OL's 43.75) |
| Input | USB keyboard and mouse (USB_HID builds) |
| Data | `DIABDAT.MPQ` (or `spawn.mpq`) in `/diablo/` on a FAT32/exFAT SD card |

Measured on the M2 at the defaults (504 / 126 / 126 MHz), full 640×480 (no
zoom), a level 50 Warrior with god mode, 10 s windows
(`tools/scripts/board_perfbench.txt`, `tools/bench_table.py`; standing = at
the level entrance, roaming = walking to random tiles nearby, the view
scrolling, fighting = attacking the nearest monster):

| fps | cathedral 1 | catacombs 5 | caves 9 | hell 13 | level 16 |
|---|---|---|---|---|---|
| standing | 44 | 50 | 46 | 44 | 43 |
| roaming | 48 | 43 | 42 | 42 | 29 |
| fighting | 47 | 42 | 40 | 41 | 39 |

The heaviest scene (25 monsters kept around the hero, chain lightning cast
nonstop, full quality): 16 fps in caves 11, 18 in hell 15, 19 on level 16.

Levels are random: the same level differs by ±5 fps from game to game.
A sound played for the first time loads from the SD card: a 0.3 s hitch.

## Installing

1. Copy `DIABDAT.MPQ` from your Diablo CD/GOG copy (or the shareware
   `spawn.mpq`) to `/diablo/` on the SD card.
2. Flash your board's `<board>_frank-diablo_A_BB.uf2`: hold BOOTSEL, plug
   in, copy the UF2 to the drive.
3. The first visit of each area converts its sprites and tiles and stores
   them in flash (the **asset cache**): the town and every new level load
   slowly the first time (up to a minute for the deepest levels), then fast.

`diablo.ini` and the saves are written to `/diablo/` too. An optional
`/diablo/args.txt` holds extra engine options on one line.

**FRANK Options** (Esc, or F12 in the game): the sound output (the I2S DAC by
default, HDMI only on FN; the picture is plain DVI, which every monitor shows,
until the sound goes to HDMI), its volume, the mouse speed and whether it is
inverted (on by default). They are kept in `/diablo/frank.cfg`, with the PSRAM
and flash clocks (504 / 126 / 126 MHz by default: the image starts at a safe
66 MHz and takes them once the settings are read; a start that hangs with them,
or whose PSRAM fails a test, comes back at 66 / 66), and the core voltage
(1.65 V, 1.70 V on Z0; **Voltage** picks 1.60, 1.65, 1.70 or 1.80 V from the
next start: a board that restarts now and then wants more; a start below the
default that hangs comes back at it). **Del held at power-on**
brings plain DVI back and every setting to its default (sound on the DAC,
volumes, mouse, 504 / 126 / 126, the default voltage), saved.

**Saves** are read back after every write and kept twice (`single_N.sv` and
its last good copy, `single_N.sv.bak`): a save damaged on the card (a crash or
a power cut while it was written) is restored from the copy when it is loaded,
and a damaged save with no good copy is refused instead of crashing the game. On the I2S DAC the volume is applied to
the mix before its limiter: the default (4 of 16) leaves the loud scenes 12 dB
of headroom.

## Building

Needs the Pico SDK 2.2.0 (`~/pico/pico-sdk` or `PICO_SDK_PATH`), the Arm GNU
toolchain 14, CMake, Ninja and Python 3.

```
./build.sh            # dev build (M2): USB CDC console on the native USB
./build.sh hid        # USB is the keyboard/mouse host (no console)
BOARD=OL ./build.sh hid   # another board: M2, NA, NB, OL, FN, FZ, Z0, DV
HDMI=pio BOARD=M2 ./build.sh   # PIO HDMI on an HSTX board (build/m2-pio)
./release.sh [A.BB]   # the release UF2s of every board in release/
```

The board code is [frank-sdk](https://github.com/rh1tech/frank-sdk) (the
`frank-sdk` submodule; `FRANK_SDK=<dir>` builds against another checkout).
Build directories are `build/<board>[-hid]`. Options: `CPU=` (MHz), `CLEAN=1`.

## How it works

- **The engine** is devilutionX 1.5.5 (`devilutionX/`), built with its SDL 1.2
  code path (`USE_SDL1`) against a small SDL 1.2 written for this port
  (`src/sdl/`), and without network, ZeroTier or translations. Changes to the
  engine are few and marked (see *Licenses*).
- **Memory.** The engine's globals and heap live in PSRAM (`memmap_diablo.ld`,
  `src/platform/dx_malloc.c`); the renderers and the 640×480 frame live in
  SRAM. Converted sprites, monster sets and dungeon tiles are written to
  flash once and drawn from there (`src/port/dx_fcache.c`: 9.75 MB from
  0x600000 to 0xFBF000, below frank-kickstart's flash; one ring for what a
  level needs and one for what stays, entries in use are kept); what does
  not fit stays in PSRAM, a monster set one animation at a time.
  devilutionX's own assets (fonts, UI art) are built into the firmware
  (`tools/mkromfs.py`, read in place as `/rom/assets/`).
- **Video.** The game draws into a 640×480 8-bit frame in SRAM; the flip
  copies the finished frame by DMA to a front buffer in PSRAM (overlapping
  the game's logic), which core 1 scans out (HSTX, palette lookup per line).
  Nothing is ever seen half drawn: cursor, panels, text and sprites cannot
  flicker. While the flash is written (the asset cache) the scan-out reads
  the SRAM frame instead, PSRAM being unreachable then. `vmode bands` and
  `vmode direct` scan out the SRAM frame while the game draws into it
  (faster, but things drawn in steps flicker; the bands only fix the view).
- **Sound.** A small SDL_audiolib replacement (`src/aulib/`) decodes and mixes
  the streams on the game thread into a ring; HDMI or I2S plays it
  (`src/port/dx_audio.c`). Music streams from the MPQ; sound effects load
  when first played and are kept in the flash cache.

## Development and testing

The dev build has a console on the native USB (CDC). `tools/console.py`
talks to it; the board reboots into BOOTSEL on `~BOOT~`, so `./flash.sh`
reflashes it with nobody at the board. A firmware that hangs or crashes three
boots in a row goes to BOOTSEL by itself; `tools/swd_bootsel.sh` gets there
over SWD as a last resort.

```
tools/dev.sh 20 frank-diablo           # build, flash, capture the boot log
tools/console.py cmd "where"           # any harness command, below
tools/console.py shot out.png          # the exact 8-bit frame, as PNG
tools/console.py get /diablo/x local   # files from / to the SD card
tools/console.py put local /diablo/x
tools/grab.sh out.png                  # one frame from the HDMI capture card
tools/cap_audio.sh out.wav 5           # the HDMI sound, with its level
tools/play.py tools/scripts/board_bench.txt log   # a scripted run
tools/prof.py log build/m2/m2_frank-diablo.elf    # after "prof 5"
```

Harness commands (`src/port/dx_harness.c`, `src/port/dx_game.cpp`), the same
on the board and in the host build:

| | |
|---|---|
| `key NAME [down\|up\|tap]`, `type TEXT` | keys (SDL 1.2 names) |
| `mouse X Y`, `click X Y [l\|r]`, `hold X Y l MS` | the mouse |
| `where` | level, player tile, HP, state |
| `level N` | go to dungeon level N (0: town) |
| `god [on\|off]`, `heal`, `gold N`, `pos X Y` | for benchmark runs |
| `walkto X Y`, `roam on\|off [R]`, `fight on\|off [R]`, `monsters` | movement and combat scenarios |
| `maxchar`, `crowd`, `cast NAME`, `autocast NAME\|off` | a level 50 hero with every spell, put by the densest group of monsters, fighting with spells (chain, inferno, nova, fireball, ...) |
| `cores 1\|2` | the view drawn by one core or both (default 2) |
| `fps`, `perf`, `prof SECONDS` | frame rate, frame time breakdown, PC profile |
| `vmode psram\|bands\|direct`, `bands N` | video path (see *How it works*); band height |
| `fcache`, `audio` | asset cache and sound output state |
| `shot -`, `get`, `put`, `ls`, `mkdir` | screen and files over the console |

Scripts (`tools/scripts/*.txt`) are lines of `MS COMMAND` (`+MS`: after the
previous step; `waitfor SECONDS REGEX` polls `where`; `local CMD` runs CMD
here). `board_bench.txt` measures the town and cathedral 1,
`board_scenarios.txt` standing / roaming / fighting per area,
`board_stress.txt` the heavy scenes (crowds of monsters, screens full of
spells, levels 6 to 16) with a flicker check in each, `board_video.txt` the
video modes.

**Recording.** Script steps `record NAME SECONDS` (HDMI video with sound,
`tools/rec.sh`, in the background) and `snap NAME` (HDMI screenshot and the
exact frame) put a run's media in `build/board/media/<script>-<time>/`;
`tools/report.py LOG MEDIA_DIR` makes an HTML page of the run (FPS,
video and screenshots per scene, the flicker checks).

**Flicker check.** `tools/flicker.py SECONDS` captures the HDMI output while
the game is paused (the scene still, the board still drawing every frame)
and reports every frame that differs from the still picture.

**Host build.** `host/build.sh` builds the same engine, SDL subset, harness
and asset cache (emulated) for macOS, headless: `host/run.sh SCRIPT` plays a
script, `shot` writes PPMs, `DX_WAV=file` records the sound. It reads the
game data from `host/data/` (not in the repository).

## Credits

Diablo
- **[Blizzard North](https://www.blizzard.com)**: Diablo (1996)

The game code
- **[Diasurgical](https://github.com/diasurgical)** and the DevilutionX
  contributors: [DevilutionX](https://github.com/diasurgical/devilutionX)
  1.5.5, on the reverse-engineered
  [Devilution](https://github.com/diasurgical/devilution) (GalaXyHaXz and
  the Devilution team)

Libraries and drivers
- **libmpq** (Maik Broemme and contributors): the MPQ reader
- **PKWare Data Compression Library**: the implode/explode code, in
  DevilutionX's 3rdParty
- **Julian Seward**: [bzip2](https://sourceware.org/bzip2/); **Jean-loup
  Gailly and Mark Adler**: [zlib](https://zlib.net)
- **Sy Brand**: [tl::expected](https://github.com/TartanLlama/expected);
  **Bjoern Hoehrmann**: the UTF-8 decoder
- **Nikos Chantziaras**: [SDL_audiolib](https://github.com/realnc/SDL_audiolib),
  whose API the board's sound mixer (`src/aulib`) implements
- **Raspberry Pi Ltd**: the [Pico SDK](https://github.com/raspberrypi/pico-sdk)
- [frank-sdk](https://github.com/rh1tech/frank-sdk): the board code (clocks,
  PSRAM, the console, recovery, HDMI and HDMI's sound, I2S and the codecs,
  the microSD, USB and PIO-USB input); its own credits are in its README
  and `docs/provenance.md`

RP2350 port
- **Mikhail Matveev** ([rh1.tech](https://rh1.tech), xtreme@rh1.tech): the
  port to RP2350, the welcome screen, the FRANK Options menu, the flash asset
  cache and the board code (from
  [frank-quake2](https://github.com/rh1tech/frank-quake2)). Sister ports:
  [frank-duke3d](https://github.com/rh1tech/frank-duke3d),
  [frank-blood](https://github.com/rh1tech/frank-blood),
  [frank-shadowwarrior](https://github.com/rh1tech/frank-shadowwarrior).

## Licenses

- Our code (everything outside `devilutionX/`, `patches/`, `third_party/` and the
  drivers' own notices) is **GPL-3.0-or-later** (`LICENSE`).
- DevilutionX's source is not in this repository: the build downloads its
  1.5.5 release once and makes `devilutionX/` from it and our
  `patches/devilutionX.patch` (`tools/engine.py`).
- `devilutionX/`, and so our patch to it, is DevilutionX 1.5.5 under the **Sustainable Use License
  1.0** (`devilutionX/LICENSE.md`): non-commercial use, free distribution
  only. Its bundled assets keep their licenses
  (`devilutionX/Packaging/resources/LICENSE.*`). Every changed file starts
  with a "Modified for frank-diablo" banner and every change is marked
  `frank-diablo:` inside `#ifdef FRANK_DIABLO`; `MODIFICATIONS.md` lists them.
  `docs/UPSTREAM.md` records the exact upstream sources.
- The firmware combines both and is distributed free of charge, for
  non-commercial use, as the Sustainable Use License requires.
- As an exception to the GPL, section 7: our code may be combined with
  DevilutionX and the result may be distributed, each part under its own
  licence.
- `third_party/zlib`: zlib license. `frank-sdk` (the submodule) is MIT; its
  third-party code keeps its own licences, listed in its LICENSE.
- Diablo's game data is Blizzard's and is not included.
