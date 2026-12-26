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

#ifndef _EMUSD_H
#define _EMUSD_H

#include <bdk.h>

typedef struct _emusd_cfg_t
{
	int   enabled; // 0: Off, 1/2/3: SD card, 4: eMMC.
	u32   sector;
	char *path;
} emusd_cfg_t;

extern emusd_cfg_t emu_sd_cfg;

void emusd_load_cfg();
bool emusd_set_path(char *path);
bool emusd_is_enabled();

// What HOS sees as SD card. That's the SD card itself, if there's no emuSD. The functions return 0 on success.
int    emusd_mount();
void   emusd_unmount();
FATFS *emusd_get_fs();

void  emusd_get_path(char *out, const char *path);
void *emusd_file_read(const char *path, u32 *fsize);

int  emusd_storage_read(u32 sector, u32 num_sectors, void *buf);
int  emusd_storage_write(u32 sector, u32 num_sectors, void *buf);

#endif
