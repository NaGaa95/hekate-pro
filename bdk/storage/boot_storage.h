/*
 * Copyright (c) 2023-2026 lulle2007200
 * Copyright (c) 2026 naga
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms and conditions of the GNU General Public License,
 * version 2, as published by the Free Software Foundation.
 *
 * This program is distributed in the hope it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#ifndef _BOOT_STORAGE_H
#define _BOOT_STORAGE_H

#include <libs/fatfs/ff.h>
#include <utils/types.h>

// The boot storage has hekate's own files, emummc.ini and emusd.ini.
// It's the first usable one of: eMMC BOOT1 (at an offset of 1MB, or its start), a FAT partition of the eMMC, the SD card.
// A file named .no_boot_storage excludes one.

// Mounts it and makes it the current drive. Returns 0 on success.
int    boot_storage_mount();
void   boot_storage_unmount();
void   boot_storage_end();
bool   boot_storage_get_mounted();

u8     boot_storage_get_drive();
FATFS *boot_storage_get_fs();

void  *boot_storage_file_read(const char *path, u32 *fsize);
int    boot_storage_save_to_file(const void *buf, u32 size, const char *filename);

#endif
