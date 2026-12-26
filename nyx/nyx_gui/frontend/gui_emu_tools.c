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
#include "gui_emu_tools.h"
#include "gui_emummc_tools.h"
#include "gui_emusd_tools.h"
#include <libs/fatfs/diskio.h>
#include <libs/fatfs/ff.h>
#include <storage/boot_storage.h>

const char *emu_drive_name(u8 drive)
{
	return drive == DRIVE_SD ? "SD" : "eMMC";
}

sdmmc_storage_t *emu_drive_storage(u8 drive)
{
	return drive == DRIVE_SD ? &sd_storage : &emmc_storage;
}

static gpt_t *_read_gpt(u8 drive)
{
	mbr_t *mbr = zalloc(sizeof(mbr_t));
	gpt_t *gpt = zalloc(sizeof(gpt_t));

	bool found = !sdmmc_storage_read(emu_drive_storage(drive), 0, 1, mbr) && mbr_has_gpt(mbr);
	found = found && !sdmmc_storage_read(emu_drive_storage(drive), 1, sizeof(gpt_t) / SD_BLOCKSIZE, gpt);
	found = found && !memcmp(&gpt->header.signature, "EFI PART", 8);

	free(mbr);

	if (!found)
	{
		free(gpt);
		return NULL;
	}

	return gpt;
}

int emu_drive_mount(u8 drive)
{
	if (drive == DRIVE_SD ? sd_mount() : emmc_mount())
		return 1;

	// If there's no other FAT partition, this can be the one of an emuSD. Never use it, HOS needs it for itself.
	bool is_emusd = false;
	gpt_t *gpt = _read_gpt(drive);
	for (s32 i = -1; gpt && (i = gpt_find_part(gpt, "emusd", i)) != -1;)
		is_emusd |= gpt->entries[i].lba_start == emu_drive_get_fs(drive)->volbase;
	free(gpt);

	if (!is_emusd)
		return 0;

	if (drive == DRIVE_SD)
		sd_unmount();
	else
		emmc_unmount();

	return 1;
}

void emu_drive_unmount(u8 drive)
{
	if (drive == DRIVE_SD)
		sd_unmount();
	else
		emmc_end();
}

FATFS *emu_drive_get_fs(u8 drive)
{
	return drive == DRIVE_SD ? &sd_fs : emmc_get_fs();
}

gpt_t *emu_read_gpt(u8 drive)
{
	// The SD card doesn't need to have a FAT partition.
	if (drive == DRIVE_SD ? (sd_mount() && !sd_get_card_initialized()) : emmc_initialize(false))
		return NULL;

	gpt_t *gpt = _read_gpt(drive);
	emu_drive_unmount(drive);

	return gpt;
}

/*
 * Main window.
 */

static lv_obj_t *emu_tabs[2]; // emuMMC, emuSD.

static lv_obj_t **_get_tab(const emu_type_t *type)
{
	return &emu_tabs[type == &emusd_type];
}

void emu_reload_tab(const emu_type_t *type)
{
	lv_obj_t *tab = *_get_tab(type);

	lv_obj_clean(tab);
	type->create_tab(tab);
}

lv_res_t emu_reload_mbox_action(const emu_type_t *type, lv_obj_t *btns, const char *txt)
{
	nyx_mbox_action(btns, txt);
	emu_reload_tab(type);

	return LV_RES_INV;
}

static void _create_tab(const emu_type_t *type, lv_obj_t *tabview, const char *title)
{
	static lv_style_t cont_style;
	lv_style_copy(&cont_style, &lv_style_transp);
	cont_style.body.padding.inner = 0;
	cont_style.body.padding.hor = 0;
	cont_style.body.padding.ver = 0;

	lv_obj_t *cont = lv_cont_create(lv_tabview_add_tab(tabview, title), NULL);
	lv_cont_set_style(cont, &cont_style);
	lv_cont_set_fit(cont, false, true);
	lv_obj_set_width(cont, LV_HOR_RES - 62);
	lv_obj_set_click(cont, false);
	lv_cont_set_layout(cont, LV_LAYOUT_OFF);

	*_get_tab(type) = cont;
	type->create_tab(cont);
}

lv_res_t create_win_emu_tools(lv_obj_t *btn)
{
	lv_obj_t *win = nyx_create_standard_window(SYMBOL_EDIT"  emuMMC & emuSD Manage", NULL);

	static lv_style_t win_style;
	lv_style_copy(&win_style, lv_win_get_style(win, LV_WIN_STYLE_CONTENT_BG));
	win_style.body.padding.hor = 0;
	win_style.body.padding.inner = 0;
	lv_win_set_style(win, LV_WIN_STYLE_CONTENT_BG, &win_style);

	lv_obj_t *tv = lv_tabview_create(win, NULL);
	lv_obj_set_size(tv, LV_HOR_RES - 62, 572);

	static lv_style_t tv_style;
	lv_style_copy(&tv_style, lv_theme_get_current()->tabview.btn.rel);
	tv_style.body.padding.ver = LV_DPI / 8;
	tv_style.body.padding.hor = 0;
	lv_tabview_set_style(tv, LV_TABVIEW_STYLE_BTN_REL, &tv_style);

	if (hekate_bg)
	{
		lv_tabview_set_style(tv, LV_TABVIEW_STYLE_BTN_PR, &tabview_btn_pr);
		lv_tabview_set_style(tv, LV_TABVIEW_STYLE_BTN_TGL_PR, &tabview_btn_tgl_pr);
	}

	lv_tabview_set_sliding(tv, false);
	lv_tabview_set_btns_pos(tv, LV_TABVIEW_BTNS_POS_BOTTOM);

	_create_tab(&emummc_type, tv, SYMBOL_CHIP"  emuMMC");
	_create_tab(&emusd_type,  tv, SYMBOL_SD"  emuSD");

	lv_obj_t *line_sep = lv_line_create(tv, NULL);
	static const lv_point_t line_pp[] = { {0, 0}, {0, LV_DPI / 4} };
	lv_line_set_points(line_sep, line_pp, 2);
	lv_line_set_style(line_sep, lv_theme_get_current()->line.decor);
	lv_obj_align(line_sep, tv, LV_ALIGN_IN_BOTTOM_MID, -1, -LV_DPI * 2 / 12);

	lv_tabview_set_tab_act(tv, 0, false);

	return LV_RES_OK;
}

/*
 * Message boxes.
 */

lv_obj_t *emu_create_mbox(const char *text, u32 width, const char **btn_map, lv_btnm_action_t action)
{
	lv_obj_t *dark_bg = lv_obj_create(lv_scr_act(), NULL);
	lv_obj_set_style(dark_bg, &mbox_darken);
	lv_obj_set_size(dark_bg, LV_HOR_RES, LV_VER_RES);

	lv_obj_t *mbox = lv_mbox_create(dark_bg, NULL);
	lv_mbox_set_recolor_text(mbox, true);
	lv_obj_set_width(mbox, width);
	lv_mbox_set_text(mbox, text);
	if (btn_map)
		lv_mbox_add_btns(mbox, btn_map, action);

	lv_obj_align(mbox, NULL, LV_ALIGN_CENTER, 0, 0);
	lv_obj_set_top(mbox, true);

	return mbox;
}

void emu_create_mbox_parts(const emu_type_t *type, u8 drive, const emu_part_t *parts, lv_btnm_action_t action, lv_btnm_action_t action_no_parts)
{
	static const char *btn_map_none[] = { "\222Continue", "\222Cancel", "" };
	static char btn_names[EMU_PARTS_MAX][16];
	static const char *btn_map[EMU_PARTS_MAX + 2];

	char *txt_buf = (char *)malloc(SZ_4K);
	u32 count = 0;

	s_printf(txt_buf, "#C7EA46 Found applicable partition(s)!#\n#FF8000 Choose a partition to continue:#\n\n");

	for (; count < EMU_PARTS_MAX && parts[count].size; count++)
	{
		s_printf(txt_buf + strlen(txt_buf), "Part %d (%s): Start: %08x, Size: %08x\n",
			parts[count].idx, parts[count].name, parts[count].start, parts[count].size);
		s_printf(btn_names[count], "\222Part %d", parts[count].idx);
		btn_map[count] = btn_names[count];
	}

	if (count)
	{
		btn_map[count]     = "\222Cancel";
		btn_map[count + 1] = "";
		emu_create_mbox(txt_buf, LV_HOR_RES / 9 * 6, btn_map, action);
	}
	else
	{
		s_printf(txt_buf,
			"#FFDD00 Failed to find an applicable partition for %s!#\n\n"
			"#FF8000 Do you want to partition the %s?#\n"
			"#FF8000 (You will be asked on how to proceed)#",
			type->name, drive == DRIVE_SD ? "SD card" : "eMMC");
		emu_create_mbox(txt_buf, LV_HOR_RES / 9 * 6, btn_map_none, action_no_parts);
	}

	free(txt_buf);
}

static struct
{
	lv_obj_t *label;
	u32 size;
	u32 full_size;
	void (*action)(u32 size);
} emu_slider;

static void _slider_update_label()
{
	char txt_buf[32];
	s_printf(txt_buf, "#FF3C28 %d %s#", emu_slider.size >> 10, emu_slider.size == emu_slider.full_size ? "FULL" : "GiB");
	lv_label_set_text(emu_slider.label, txt_buf);
}

static lv_res_t _slider_action(lv_obj_t *slider)
{
	static const u32 SNAP_SIZE = 3 * 1024;

	emu_slider.size = lv_slider_get_value(slider) << 10;

	// Snap to the full size.
	if (emu_slider.full_size && emu_slider.size + SNAP_SIZE >= emu_slider.full_size && emu_slider.size <= emu_slider.full_size + SNAP_SIZE)
	{
		emu_slider.size = emu_slider.full_size;
		lv_slider_set_value(slider, emu_slider.size >> 10);
	}

	_slider_update_label();

	return LV_RES_OK;
}

static lv_res_t _file_size_mbox_action(lv_obj_t *btns, const char *txt)
{
	int btn_idx = lv_btnm_get_pressed(btns);

	nyx_mbox_action(btns, txt);

	if (!btn_idx)
		emu_slider.action(emu_slider.size);

	return LV_RES_INV;
}

void emu_create_mbox_file_size(const emu_type_t *type, u8 drive, u32 min_size, u32 max_size, u32 full_size, void (*action)(u32 size))
{
	static const char *btn_map[]    = { "\222Continue", "\222Cancel", "" };
	static const char *btn_map_ok[] = { "\251", "\222OK", "\251", "" };

	// Get the free space, but leave 1GB of it.
	u32 available = 0;
	if (!emu_drive_mount(drive))
	{
		FATFS *fs = emu_drive_get_fs(drive);
		f_getfree(drive == DRIVE_SD ? "sd:" : "emmc:", &fs->free_clst, NULL);
		available = (u64)fs->free_clst * fs->csize >> 11;
		available = available > 1024 ? available - 1024 : 0;
	}
	emu_drive_unmount(drive);

	if (max_size)
		available = MIN(available, max_size);

	char *txt_buf = (char *)malloc(SZ_4K);

	if (available < min_size)
	{
		s_printf(txt_buf, "#C7EA46 Select %s size!#\n\n#FFDD00 There is no FAT partition with enough free space on %s!#", type->name, emu_drive_name(drive));
		emu_create_mbox(txt_buf, LV_HOR_RES / 9 * 6, btn_map_ok, nyx_mbox_action);
		free(txt_buf);

		return;
	}

	s_printf(txt_buf, "#C7EA46 Select %s size!#", type->name);
	if (full_size > available)
		strcat(txt_buf, "\n\n#FFDD00 Note:# Not enough free space for the full eMMC.\nUSER will be resized and formatted.");
	else if (full_size)
		strcat(txt_buf, "\n\n#FFDD00 Note:# Any value other than \"FULL\" will format USER.");

	emu_slider.full_size = full_size <= available ? full_size : 0;
	emu_slider.size      = full_size ? MIN(full_size, available) : min_size;
	emu_slider.action    = action;

	lv_obj_t *mbox = emu_create_mbox(txt_buf, LV_HOR_RES / 9 * 6, NULL, NULL);
	free(txt_buf);

	static lv_style_t bar_bg, bar_ind, bar_btn;
	lv_style_copy(&bar_bg, lv_theme_get_current()->bar.bg);
	bar_bg.body.main_color = LV_COLOR_HEX(0x940F00);
	bar_bg.body.grad_color = bar_bg.body.main_color;
	lv_style_copy(&bar_ind, lv_theme_get_current()->bar.indic);
	bar_ind.body.main_color = LV_COLOR_HEX(0xFF3C28);
	bar_ind.body.grad_color = bar_ind.body.main_color;
	lv_style_copy(&bar_btn, lv_theme_get_current()->slider.knob);
	bar_btn.body.main_color = LV_COLOR_HEX(0xB31200);
	bar_btn.body.grad_color = bar_btn.body.main_color;

	lv_obj_t *slider_cont = lv_cont_create(mbox, NULL);
	lv_cont_set_fit(slider_cont, false, true);
	lv_cont_set_style(slider_cont, &lv_style_transp);
	lv_obj_set_width(slider_cont, lv_obj_get_width(mbox));

	lv_obj_t *slider = lv_slider_create(slider_cont, NULL);
	lv_obj_set_size(slider, lv_obj_get_width(mbox) - 2 * lv_mbox_get_style(mbox, LV_MBOX_STYLE_BG)->body.padding.hor - 2 * LV_DPI, LV_DPI / 3);
	lv_slider_set_range(slider, min_size >> 10, available >> 10);
	lv_slider_set_value(slider, emu_slider.size >> 10);
	lv_slider_set_style(slider, LV_SLIDER_STYLE_BG, &bar_bg);
	lv_slider_set_style(slider, LV_SLIDER_STYLE_INDIC, &bar_ind);
	lv_slider_set_style(slider, LV_SLIDER_STYLE_KNOB, &bar_btn);
	lv_slider_set_action(slider, _slider_action);
	lv_obj_align(slider, slider_cont, LV_ALIGN_CENTER, -(LV_DPI / 2), 0);

	emu_slider.label = lv_label_create(slider_cont, NULL);
	lv_label_set_recolor(emu_slider.label, true);
	_slider_update_label();
	lv_obj_align(emu_slider.label, slider, LV_ALIGN_OUT_RIGHT_MID, LV_DPI * 2 / 5, 0);

	lv_mbox_add_btns(mbox, btn_map, _file_size_mbox_action);
	lv_obj_align(mbox, NULL, LV_ALIGN_CENTER, 0, 0);
}

/*
 * Window to choose an existing image.
 */

typedef struct _emu_images_t
{
	const emu_type_t *type;
	lv_obj_t  *win;
	emu_part_t sd_parts[EMU_PARTS_MAX];
	emu_part_t emmc_parts[EMU_PARTS_MAX];
} emu_images_t;

static emu_images_t *emu_images;

static lv_res_t _saved_mbox_action(lv_obj_t *btns, const char *txt)
{
	const emu_type_t *type = emu_images->type;

	lv_obj_del(emu_images->win);
	close_btn = NULL;
	free(emu_images);

	return emu_reload_mbox_action(type, btns, txt);
}

static lv_res_t _save_image(u32 part_idx, u32 sector, const char *path, u8 drive)
{
	static const char *btn_map[] = { "\251", "OK", "\251", "" };

	emu_images->type->save_cfg(part_idx, sector, path, drive);
	boot_storage_unmount();

	char txt_buf[128];
	s_printf(txt_buf, "#FF8000 %s Configuration#\n\n#96FF00 The %s configuration#\n#96FF00 was saved!#", emu_images->type->name, emu_images->type->name);
	emu_create_mbox(txt_buf, LV_HOR_RES / 9 * 4, btn_map, _saved_mbox_action);

	return LV_RES_INV;
}

static lv_res_t _save_disabled_action(lv_obj_t *btn)
{
	return _save_image(0, 0, NULL, DRIVE_SD);
}

static lv_res_t _save_sd_part_action(lv_obj_t *btn)
{
	const lv_btn_ext_t *ext = lv_obj_get_ext_attr(btn);
	const emu_part_t *part = &emu_images->sd_parts[ext->idx];

	return _save_image(part->idx, part->img_sector, part->img_path, DRIVE_SD);
}

static lv_res_t _save_emmc_part_action(lv_obj_t *btn)
{
	const lv_btn_ext_t *ext = lv_obj_get_ext_attr(btn);
	const emu_part_t *part = &emu_images->emmc_parts[ext->idx];

	return _save_image(part->idx, part->img_sector, part->img_path, DRIVE_EMMC);
}

static lv_res_t _save_sd_file_action(lv_obj_t *btn)
{
	return _save_image(0, 0, lv_list_get_btn_text(btn), DRIVE_SD);
}

static lv_res_t _save_emmc_file_action(lv_obj_t *btn)
{
	return _save_image(0, 0, lv_list_get_btn_text(btn), DRIVE_EMMC);
}

static lv_res_t _change_window_close_action(lv_obj_t *btn)
{
	free(emu_images);

	return nyx_win_close_action(btn);
}

static void _find_raw_image(emu_part_t *parts, const char *dir_path, const char *marker)
{
	char path[128];
	u32  sector = 0;
	FIL  fp;

	s_printf(path, "%s/%s", dir_path, marker);
	if (f_open(&fp, path, FA_READ))
		return;
	if (f_read(&fp, &sector, 4, NULL))
		sector = 0;
	f_close(&fp);

	// The emuNAND of SX OS is in front of all partitions.
	const bool is_sxos = sector == 2 && parts == emu_images->sd_parts;

	for (u32 i = 0; i < EMU_PARTS_MAX && sector; i++)
	{
		const u32 start = parts[i].mbr_start ? parts[i].mbr_start : parts[i].start;
		if (parts[i].img_sector || (!is_sxos && (sector < start || sector >= parts[i].start + parts[i].size)))
			continue;

		parts[i].img_sector = sector;
		strcpy(parts[i].img_path, dir_path);
		break;
	}
}

static lv_obj_t *_create_change_container(lv_obj_t *win, const char *title, u32 width)
{
	static lv_style_t h_style;
	lv_style_copy(&h_style, &lv_style_transp);
	h_style.body.padding.inner = 0;
	h_style.body.padding.hor = LV_DPI - (LV_DPI / 4);
	h_style.body.padding.ver = LV_DPI / 6;

	lv_obj_t *cont = lv_cont_create(win, NULL);
	lv_cont_set_style(cont, &h_style);
	lv_cont_set_fit(cont, false, true);
	lv_obj_set_width(cont, width);
	lv_obj_set_click(cont, false);
	lv_cont_set_layout(cont, LV_LAYOUT_OFF);

	lv_obj_t *label_sep = lv_label_create(cont, NULL);
	lv_label_set_static_text(label_sep, "");

	lv_obj_t *label_txt = lv_label_create(cont, NULL);
	lv_label_set_static_text(label_txt, title);
	lv_obj_set_style(label_txt, lv_theme_get_current()->label.prim);
	lv_obj_align(label_txt, label_sep, LV_ALIGN_OUT_BOTTOM_LEFT, LV_DPI / 4, -(LV_DPI / 2));

	lv_obj_t *line_sep = lv_line_create(cont, NULL);
	static const lv_point_t line_pp[] = { {0, 0}, { LV_HOR_RES - LV_DPI, 0} };
	lv_line_set_points(line_sep, line_pp, 2);
	lv_line_set_style(line_sep, lv_theme_get_current()->line.decor);
	lv_obj_align(line_sep, label_txt, LV_ALIGN_OUT_BOTTOM_LEFT, -(LV_DPI / 4), LV_DPI / 8);

	return line_sep;
}

static lv_obj_t *_create_parts_container(lv_obj_t *win, const char *title, const emu_part_t *parts, const char *drive_name, lv_action_t action)
{
	lv_obj_t *line_sep = _create_change_container(win, title, LV_HOR_RES / 4);
	lv_obj_t *cont     = lv_obj_get_parent(line_sep);
	lv_obj_t *lv_desc  = NULL;

	for (u32 i = 0; i < EMU_PARTS_MAX; i++)
	{
		char txt_buf[128];

		lv_obj_t *btn = lv_btn_create(cont, NULL);
		lv_obj_t *btn_label = lv_label_create(btn, NULL);
		s_printf(txt_buf, "%s RAW %d", drive_name, i + 1);
		lv_label_set_text(btn_label, txt_buf);

		lv_btn_set_fit(btn, false, true);
		lv_obj_set_width(btn, LV_DPI * 5 / 2);
		lv_btn_ext_t *ext = lv_obj_get_ext_attr(btn);
		ext->idx = i;
		lv_btn_set_action(btn, LV_BTN_ACTION_CLICK, action);
		if (!i)
			lv_obj_align(btn, line_sep, LV_ALIGN_OUT_BOTTOM_LEFT, LV_DPI / 3, LV_DPI / 5);
		else
			lv_obj_align(btn, lv_desc, LV_ALIGN_OUT_BOTTOM_LEFT, 0, LV_DPI / 3);

		if (!parts[i].img_sector)
		{
			lv_btn_set_state(btn, LV_BTN_STATE_INA);
			lv_obj_set_click(btn, false);
		}

		lv_desc = lv_label_create(cont, NULL);
		lv_label_set_recolor(lv_desc, true);
		lv_obj_set_style(lv_desc, &hint_small_style);
		s_printf(txt_buf, "Sector start: 0x%08X\nFolder: %s", parts[i].img_sector ? parts[i].img_sector : parts[i].start, parts[i].img_path);
		lv_label_set_text(lv_desc, txt_buf);
		lv_obj_align(lv_desc, btn, LV_ALIGN_OUT_BOTTOM_LEFT, 0, LV_DPI / 5);
	}

	return cont;
}

void emu_create_window_change(const emu_type_t *type)
{
	char txt_buf[128];

	emu_images = zalloc(sizeof(emu_images_t));
	emu_images->type = type;

	s_printf(txt_buf, SYMBOL_SETTINGS"  Change %s", type->name);
	lv_obj_t *win = nyx_create_standard_window(txt_buf, _change_window_close_action);
	lv_win_add_btn(win, NULL, SYMBOL_POWER"  Disable", _save_disabled_action);
	emu_images->win = win;

	type->find_parts(emu_images->sd_parts,   DRIVE_SD);
	type->find_parts(emu_images->emmc_parts, DRIVE_EMMC);

	// Every image has a folder on the boot storage, with a file that tells its type.
	boot_storage_mount();
	dirlist_t *dirs = dirlist(type->name, NULL, DIR_SHOW_DIRS);
	for (u32 i = 0; dirs && dirs->name[i]; i++)
	{
		if (strlen(dirs->name[i]) + strlen(type->name) + 2 > sizeof(emu_images->sd_parts[0].img_path))
			continue;

		s_printf(txt_buf, "%s/%s", type->name, dirs->name[i]);
		_find_raw_image(emu_images->sd_parts,   txt_buf, "raw_based");
		_find_raw_image(emu_images->emmc_parts, txt_buf, "raw_emmc_based");
	}

	lv_obj_t *h1 = _create_parts_container(win, "SD Raw Partitions",   emu_images->sd_parts,   "SD",   _save_sd_part_action);
	lv_obj_t *h2 = _create_parts_container(win, "eMMC Raw Partitions", emu_images->emmc_parts, "eMMC", _save_emmc_part_action);
	lv_obj_align(h2, h1, LV_ALIGN_OUT_RIGHT_TOP, LV_DPI * 3 / 10, 0);

	lv_obj_t *line_sep = _create_change_container(win, "SD/eMMC File Based", LV_HOR_RES * 2 / 5);
	lv_obj_t *h3 = lv_obj_get_parent(line_sep);
	lv_obj_align(h3, h2, LV_ALIGN_OUT_RIGHT_TOP, LV_DPI * 3 / 10, 0);

	lv_obj_t *list = lv_list_create(h3, NULL);
	lv_obj_align(list, line_sep, LV_ALIGN_OUT_BOTTOM_LEFT, LV_DPI / 2, LV_DPI / 4);
	lv_obj_set_size(list, LV_HOR_RES * 4 / 10 - (LV_DPI / 2), LV_VER_RES * 6 / 10);
	lv_list_set_single_mode(list, true);

	for (u32 i = 0; dirs && dirs->name[i]; i++)
	{
		char path[320];
		s_printf(path, "%s/%s/file_based", type->name, dirs->name[i]);
		bool sd_based = !f_stat(path, NULL);
		s_printf(path, "%s/%s/file_emmc_based", type->name, dirs->name[i]);
		bool emmc_based = !f_stat(path, NULL);

		s_printf(path, "%s/%s", type->name, dirs->name[i]);
		if (sd_based || emmc_based)
			lv_list_add(list, NULL, path, sd_based ? _save_sd_file_action : _save_emmc_file_action);
	}

	free(dirs);
	boot_storage_unmount();
}
