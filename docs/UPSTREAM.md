# Upstream code

## devilutionX/

Not in this repository: `tools/engine.py apply` (the build runs it) downloads
the release below to `third_party/`, checks its sum and makes `devilutionX/`
from it and `patches/devilutionX.patch`. After editing `devilutionX/`:
`tools/engine.py save`.

DevilutionX **1.5.5** (tag `1.5.5`, commit 7223eeac9), from the release asset
`devilutionx-src-fully-vendored.tar.xz`:

- URL: https://github.com/diasurgical/devilutionX/releases/download/1.5.5/devilutionx-src-fully-vendored.tar.xz
- sha256: `f42379cdf098a351a2020d9e6de1840c76e09113c792f73c6df34dec26818b04`
- License: Sustainable Use License 1.0 (`devilutionX/LICENSE.md`); the bundled
  assets carry their own licenses (`devilutionX/Packaging/resources/LICENSE.*`).

Removed from the tree because the port does not use them (they are only
missing, nothing in them was changed): `dist/libzt-src`, `dist/sdl_image-src`,
`dist/asio-src`, `dist/libsodium-src`, `dist/libpng-src`,
`dist/googletest-src`, `dist/sdl2-src`, `android-project`, `uwp-project`.

Every changed file is listed in `MODIFICATIONS.md`: each one
starts with a "Modified for frank-diablo" banner and each change is marked
`frank-diablo:`, inside `#ifdef FRANK_DIABLO` so the upstream code stays as it
was when the macro is off.

## third_party/zlib

zlib 1.3.1 (https://github.com/madler/zlib/releases/download/v1.3.1/zlib-1.3.1.tar.gz,
sha256 `9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23`),
zlib license, unchanged. devilutionX's source tarball expects a system zlib.

## drivers/

From the other FRANK ports (frank-quake2, frank-castle, frank-fodder), each
file with its origin header; `drivers/hdmi/LICENSE.pico_hdmi` and
`drivers/sdcard/LICENSE` cover the pico_hdmi and SD card code.
