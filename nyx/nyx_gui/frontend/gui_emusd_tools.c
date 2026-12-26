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

#include <stdlib.h>
#include <string.h>

#include <bdk.h>

#include "gui.h"
#include "gui_emusd_tools.h"
#include "fe_emusd_tools.h"
#include "gui_tools_partition_manager.h"
#include <libs/fatfs/diskio.h>
#include <libs/fatfs/ff.h>
#include <storage/boot_storage.h>

#define EMUSD_FILES_MAX_SIZE (16 * 4064) // In MB. The driver in HOS supports 16 files.

static u8 emusd_drive;
static emu_part_t emusd_parts[EMU_PARTS_MAX];

static void _find_emusd_parts(emu_part_t *parts, u8 drive)
{
	// Each has two partitions. The first one is for its own partition table.
	gpt_t *gpt = emu_read_gpt(drive);
	u32 count = 0;

	for (s32 i = -1; gpt && count < EMU_PARTS_MAX && (i = gpt_find_part(gpt, "emusd_mbr", i)) != -1;)
	{
		const s32 part_idx = gpt_find_part(gpt, "emusd", i);
		if (part_idx != i + 1)
			continue;

		parts[count].idx       = part_idx;
		parts[count].mbr_start = gpt->entries[i].lba_start;
		parts[count].start     = gpt->entries[part_idx].lba_start;
		parts[count].size      = gpt->entries[part_idx].lba_end - gpt->entries[part_idx].lba_start + 1;
		gpt_get_name(parts[count].name, &gpt->entries[part_idx]);
		count++;
	}
	free(gpt);
}

static lv_res_t _emusd_done_action(lv_obj_t *btns, const char *txt)
{
	return emu_reload_mbox_action(&emusd_type, btns, txt);
}

static void _create_emusd(const emu_part_t *part, u32 num_sectors)
{
	static const char *mbox_btn_map[] = { "\251", "\222OK", "\251", "" };

	lv_obj_t *mbox = emu_create_mbox("#FF8000 emuSD creation tool#\n\n#00DDFF Status:# Creating emuSD...", LV_HOR_RES / 9 * 6, NULL, NULL);
	manual_system_maintenance(true);

	// Partition based doesn't need an existing FAT partition.
	int res;
	if (!part)
		res = emu_drive_mount(emusd_drive);
	else if (emusd_drive == DRIVE_SD)
		res = sd_mount() && !sd_get_card_initialized();
	else
		res = emmc_initialize(false);

	res = res || boot_storage_mount();
	if (!res)
		res = part ? create_emusd_raw(part, emusd_drive) : create_emusd_file(num_sectors, emusd_drive);

	boot_storage_unmount();
	emu_drive_unmount(emusd_drive);

	char txt_buf[128];
	if (!res)
		s_printf(txt_buf, "#FF8000 emuSD creation tool#\n\n#00DDFF Status:# #96FF00 Done!#");
	else
		s_printf(txt_buf, "#FF8000 emuSD creation tool#\n\n#00DDFF Status:# #FFDD00 Failed to create emuSD (%d)!#", res);

	lv_mbox_set_text(mbox, txt_buf);
	lv_mbox_add_btns(mbox, mbox_btn_map, _emusd_done_action);
	lv_obj_align(mbox, NULL, LV_ALIGN_CENTER, 0, 0);
}

static void _create_emusd_file(u32 size)
{
	_create_emusd(NULL, size << 11);
}

static lv_res_t _create_emusd_raw_action(lv_obj_t *btns, const char *txt)
{
	u32 btn_idx = lv_btnm_get_pressed(btns);

	nyx_mbox_action(btns, txt);

	if (btn_idx < EMU_PARTS_MAX && emusd_parts[btn_idx].size)
		_create_emusd(&emusd_parts[btn_idx], 0);

	return LV_RES_INV;
}

static lv_res_t _create_emusd_raw_format(lv_obj_t *btns, const char *txt)
{
	int btn_idx = lv_btnm_get_pressed(btns);

	nyx_mbox_action(btns, txt);

	// Create partition window.
	if (!btn_idx && emusd_drive == DRIVE_SD)
		create_window_sd_partition_manager(btns);
	else if (!btn_idx)
		create_window_emmc_partition_manager(btns);

	return LV_RES_INV;
}

static lv_res_t _create_emusd_action(lv_obj_t *btns, const char *txt)
{
	int btn_idx = lv_btnm_get_pressed(btns);

	nyx_mbox_action(btns, txt);

	emusd_drive = btn_idx < 2 ? DRIVE_SD : DRIVE_EMMC;

	switch (btn_idx)
	{
	case 0:
	case 2:
		emu_create_mbox_file_size(&emusd_type, emusd_drive, 1024, EMUSD_FILES_MAX_SIZE, 0, _create_emusd_file);
		break;
	case 1:
	case 3:
		memset(emusd_parts, 0, sizeof(emusd_parts));
		_find_emusd_parts(emusd_parts, emusd_drive);
		emu_create_mbox_parts(&emusd_type, emusd_drive, emusd_parts, _create_emusd_raw_action, _create_emusd_raw_format);
		break;
	}

	return LV_RES_INV;
}

static lv_res_t _create_mbox_emusd_create(lv_obj_t *btn)
{
	if (!nyx_emmc_check_battery_enough())
		return LV_RES_OK;

	static const char *mbox_btn_map[] = { "\222SD File", "\222SD Partition", "\222eMMC File", "\222eMMC Partition", "\222Cancel", "" };

	emu_create_mbox(
		"Welcome to #C7EA46 emuSD# creation tool!\n\n"
		"Please choose what type of emuSD you want to create.\n"
		"#FF8000 File# is saved as files in the FAT partition.\n"
		"#FF8000 Partition# is saved as raw image in an available partition.",
		LV_HOR_RES / 9 * 8, mbox_btn_map, _create_emusd_action);

	return LV_RES_OK;
}

static lv_res_t _create_change_emusd_window(lv_obj_t *btn)
{
	emu_create_window_change(&emusd_type);

	return LV_RES_OK;
}

static void _create_tab_emusd_tools(lv_obj_t *parent)
{
	boot_storage_mount();

	emusd_cfg_t emu_info;
	load_emusd_cfg(&emu_info);

	boot_storage_unmount();

	static lv_style_t h_style;
	lv_style_copy(&h_style, &lv_style_transp);
	h_style.body.padding.inner = 0;
	h_style.body.padding.hor = LV_DPI - (LV_DPI / 4);
	h_style.body.padding.ver = LV_DPI / 9;

	// Create emuSD Info & Selection container.
	lv_obj_t *h1 = lv_cont_create(parent, NULL);
	lv_cont_set_style(h1, &h_style);
	lv_cont_set_fit(h1, false, true);
	lv_obj_set_width(h1, (LV_HOR_RES / 9) * 4);
	lv_obj_set_click(h1, false);
	lv_cont_set_layout(h1, LV_LAYOUT_OFF);

	lv_obj_t *label_sep = lv_label_create(h1, NULL);
	lv_label_set_static_text(label_sep, "");

	lv_obj_t *label_txt = lv_label_create(h1, NULL);
	lv_label_set_static_text(label_txt, "emuSD Info & Selection");
	lv_obj_set_style(label_txt, lv_theme_get_current()->label.prim);
	lv_obj_align(label_txt, label_sep, LV_ALIGN_OUT_BOTTOM_LEFT, LV_DPI / 4, LV_DPI / 11);

	lv_obj_t *line_sep = lv_line_create(h1, NULL);
	static const lv_point_t line_pp[] = { {0, 0}, { LV_HOR_RES - (LV_DPI - (LV_DPI / 4)) * 2, 0} };
	lv_line_set_points(line_sep, line_pp, 2);
	lv_line_set_style(line_sep, lv_theme_get_current()->line.decor);
	lv_obj_align(line_sep, label_txt, LV_ALIGN_OUT_BOTTOM_LEFT, -(LV_DPI / 4), LV_DPI / 8);

	// Create emuSD info labels.
	lv_obj_t *label_btn = lv_label_create(h1, NULL);
	lv_label_set_recolor(label_btn, true);
	lv_label_set_static_text(label_btn, emu_info.enabled ? "#96FF00 "SYMBOL_OK"  Enabled!#" : "#FF8000 "SYMBOL_CLOSE"  Disabled!#");
	lv_obj_align(label_btn, line_sep, LV_ALIGN_OUT_BOTTOM_LEFT, LV_DPI / 4, LV_DPI / 4);

	lv_obj_t *label_txt2 = lv_label_create(h1, NULL);
	lv_label_set_recolor(label_txt2, true);

	if (emu_info.enabled)
	{
		const u8 drive = emu_info.enabled == 4 ? DRIVE_EMMC : DRIVE_SD;
		char *txt_buf = (char *)malloc(SZ_4K);

		if (emu_info.sector)
			s_printf(txt_buf, "#00DDFF Type:# %s Raw Partition\n#00DDFF Sector:# 0x%08X\n\n", emu_drive_name(drive), emu_info.sector);
		else
			s_printf(txt_buf, "#00DDFF Type:# %s File\n#00DDFF Base folder:# %s\n\n", emu_drive_name(drive), emu_info.path ? emu_info.path : "");

		lv_label_set_text(label_txt2, txt_buf);
		free(txt_buf);
	}
	else
		lv_label_set_static_text(label_txt2, "emuSD is disabled and the SD card will be used.\n\n\n");

	if (emu_info.path)
		free(emu_info.path);

	lv_obj_set_style(label_txt2, &hint_small_style);
	lv_obj_align(label_txt2, label_btn, LV_ALIGN_OUT_BOTTOM_LEFT, 0, LV_DPI / 3);

	// Create Change emuSD button.
	lv_obj_t *btn2 = lv_btn_create(h1, NULL);
	lv_btn_set_fit(btn2, true, true);
	label_btn = lv_label_create(btn2, NULL);
	lv_label_set_static_text(label_btn, SYMBOL_SETTINGS"  Change emuSD");
	lv_obj_align(btn2, label_txt2, LV_ALIGN_OUT_BOTTOM_LEFT, 0, LV_DPI * 6 / 10);
	lv_btn_set_action(btn2, LV_BTN_ACTION_CLICK, _create_change_emusd_window);

	label_txt2 = lv_label_create(h1, NULL);
	lv_label_set_recolor(label_txt2, true);
	lv_label_set_static_text(label_txt2,
		"Choose between images created in the emuSD folder\n"
		"or in SD card and eMMC partitions. You can have at most 3\n"
		"partition based on each and countless file based.");
	lv_obj_set_style(label_txt2, &hint_small_style);
	lv_obj_align(label_txt2, btn2, LV_ALIGN_OUT_BOTTOM_LEFT, 0, LV_DPI / 3);

	// Create emuSD Tools container.
	lv_obj_t *h2 = lv_cont_create(parent, NULL);
	lv_cont_set_style(h2, &h_style);
	lv_cont_set_fit(h2, false, true);
	lv_obj_set_width(h2, (LV_HOR_RES / 9) * 4);
	lv_obj_set_click(h2, false);
	lv_cont_set_layout(h2, LV_LAYOUT_OFF);

	label_sep = lv_label_create(h2, NULL);
	lv_label_set_static_text(label_sep, "");

	lv_obj_t *label_txt3 = lv_label_create(h2, NULL);
	lv_label_set_static_text(label_txt3, "emuSD Tools");
	lv_obj_set_style(label_txt3, lv_theme_get_current()->label.prim);
	lv_obj_align(label_txt3, label_sep, LV_ALIGN_OUT_BOTTOM_LEFT, LV_DPI / 4, LV_DPI / 5);

	line_sep = lv_line_create(h2, line_sep);
	lv_obj_align(line_sep, label_txt3, LV_ALIGN_OUT_BOTTOM_LEFT, -(LV_DPI / 4), LV_DPI / 8);

	// Create Create emuSD button.
	lv_obj_t *btn3 = lv_btn_create(h2, btn2);
	label_btn = lv_label_create(btn3, NULL);
	lv_btn_set_fit(btn3, true, true);
	lv_label_set_static_text(label_btn, SYMBOL_DRIVE"  Create emuSD");
	lv_obj_align(btn3, line_sep, LV_ALIGN_OUT_BOTTOM_LEFT, LV_DPI / 4, LV_DPI / 4);
	lv_btn_set_action(btn3, LV_BTN_ACTION_CLICK, _create_mbox_emusd_create);

	lv_obj_t *label_txt4 = lv_label_create(h2, NULL);
	lv_label_set_recolor(label_txt4, true);
	lv_label_set_static_text(label_txt4,
		"Allows you to create a new #C7EA46 File# or #C7EA46 Raw Partition# emuSD on\n"
		"SD card or eMMC. HOS uses it instead of the SD card.\n");
	lv_obj_set_style(label_txt4, &hint_small_style);
	lv_obj_align(label_txt4, btn3, LV_ALIGN_OUT_BOTTOM_LEFT, 0, LV_DPI / 3);

	// Everything has its size now.
	lv_obj_align(h1, parent, LV_ALIGN_IN_TOP_LEFT, 0, 0);
	lv_obj_align(h2, h1, LV_ALIGN_OUT_RIGHT_TOP, LV_DPI * 17 / 29, 0);
}

const emu_type_t emusd_type = { "emuSD", _find_emusd_parts, save_emusd_cfg, _create_tab_emusd_tools };
