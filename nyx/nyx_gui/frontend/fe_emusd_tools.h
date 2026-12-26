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

#ifndef _FE_EMUSD_TOOLS_H_
#define _FE_EMUSD_TOOLS_H_

#include "gui_emu_tools.h"

typedef struct _emusd_cfg_t
{
	int  enabled; // 0: Off, 1: SD card, 4: eMMC.
	u32  sector;
	char *path;
} emusd_cfg_t;

void load_emusd_cfg(emusd_cfg_t *emu_info);
void save_emusd_cfg(u32 part_idx, u32 sector_start, const char *path, u8 drive);

// These return 0 on success.
int  create_emusd_file(u32 num_sectors, u8 drive);
int  format_emusd_raw(const emu_part_t *part, u8 drive);
int  create_emusd_raw(const emu_part_t *part, u8 drive);

#endif
