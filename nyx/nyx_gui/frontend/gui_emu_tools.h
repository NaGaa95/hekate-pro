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

#ifndef _GUI_EMU_TOOLS_H_
#define _GUI_EMU_TOOLS_H_

#include <libs/lvgl/lvgl.h>
#include <storage/mbr_gpt.h>
#include <utils/types.h>

#define EMU_PARTS_MAX 3

// A partition for a raw image.
typedef struct _emu_part_t
{
	u32  idx;        // Number of the MBR partition, or index of the GPT entry.
	u32  start;
	u32  size;       // If it's 0, there's no such partition.
	u32  mbr_start;  // emuSD only. It has its own MBR in front of it.
	char name[37];
	u32  img_sector; // Where the image starts, if there's one.
	char img_path[64];
} emu_part_t;

typedef struct _emu_type_t
{
	const char *name; // Also the folder on the boot storage.
	void (*find_parts)(emu_part_t *parts, u8 drive);
	void (*save_cfg)(u32 part_idx, u32 sector_start, const char *path, u8 drive);
	void (*create_tab)(lv_obj_t *parent);
} emu_type_t;

const char *emu_drive_name(u8 drive);
sdmmc_storage_t *emu_drive_storage(u8 drive);

// Mounts the FAT partition of a drive. Returns 0 on success.
int    emu_drive_mount(u8 drive);
void   emu_drive_unmount(u8 drive);
FATFS *emu_drive_get_fs(u8 drive);

// Returns NULL if there is none. Must be freed.
gpt_t *emu_read_gpt(u8 drive);

// Closes everything that belongs to a type and creates its tab again.
void     emu_reload_tab(const emu_type_t *type);
lv_res_t emu_reload_mbox_action(const emu_type_t *type, lv_obj_t *btns, const char *txt);

lv_obj_t *emu_create_mbox(const char *text, u32 width, const char **btn_map, lv_btnm_action_t action);
void      emu_create_mbox_parts(const emu_type_t *type, u8 drive, const emu_part_t *parts, lv_btnm_action_t action, lv_btnm_action_t action_no_parts);

// The action gets the size in MB. If it's full_size, there's no difference to the original.
void emu_create_mbox_file_size(const emu_type_t *type, u8 drive, u32 min_size, u32 max_size, u32 full_size, void (*action)(u32 size));

void emu_create_window_change(const emu_type_t *type);

lv_res_t create_win_emu_tools(lv_obj_t *btn);

#endif
