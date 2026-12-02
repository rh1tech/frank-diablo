/*
 * frank-diablo — the asset image (tools/mkromfs.py), in flash.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
    .section .flashdata.romfs, "a"
    .balign 16
    .global dx_romfs_image
dx_romfs_image:
    .incbin DX_ROMFS_BIN
    .balign 4
