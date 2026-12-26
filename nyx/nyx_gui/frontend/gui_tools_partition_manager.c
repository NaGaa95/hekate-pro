/*
 * Copyright (c) 2019-2026 CTCaer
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
#include "gui_tools.h"
#include "gui_emusd_tools.h"
#include "fe_emummc_tools.h"
#include "fe_emusd_tools.h"
#include "gui_tools_partition_manager.h"
#include "../hos/hos.h"
#include "../storage/sfd.h"
#include <libs/fatfs/diskio.h>
#include <libs/lvgl/lvgl.h>
#include <storage/boot_storage.h>
#include <storage/mbr_gpt.h>

#define AU_ALIGN_SECTORS 0x8000 // 16MB.
#define AU_ALIGN_BYTES   (AU_ALIGN_SECTORS * SD_BLOCKSIZE)
#define AU_ALIGN_MB      16

#define HOS_PARTS_NUM    11   // From PRODINFO to USER.
#define EMU_RSVD_MB      (4 + 4 + 16 + 8) // BOOT0 + BOOT1 + 16MB offset + 8MB alignment.
#define EMU_SD_MBR_MB    1    // Partition table of an emuSD. HOS panics if it's smaller.
#define AND_SYS_SIZE_MB  6144 // 6 GB. Fits both Legacy (4912MB) and Dynamic (6144MB) partition schemes.
#define AND_LEGACY_MB    4912
#define SNAP_SIZE_MB     3072 // Snap to a full size, if the slider is that close.

extern volatile boot_cfg_t *b_cfg;
extern volatile nyx_storage_t *nyx_str;

enum
{
	PART_HOS,     // HOS on eMMC. Only USER can be resized.
	PART_FAT,     // Gets all the space that is left.
	PART_EMUMMC,
	PART_EMUSD,
	PART_L4T,
	PART_ANDROID,
	PART_FREE,    // Not a partition.

	PART_TYPES,
	PART_SLIDERS = PART_FREE
};

typedef struct _part_type_t
{
	const char *label;
	u32  color;
	u32  color_bg;
	u32  color_knob;
	u32  min_mb;     // The slider turns it off below the half of it. FAT and emuSD use the minimum FAT size.
	u32  rsvd_mb;    // Needed in addition to the size that the user chooses.
	bool can_double; // The second half of the slider creates two.
} part_type_t;

static const part_type_t part_types[PART_TYPES] = {
	[PART_HOS]     = { "HOS (USER)",     0xFFD300, 0xB89900, 0xE6BF00, 4096, 0,               false },
	[PART_FAT]     = { "HOS (FAT32)",    0x96FF00, 0x4A8000, 0x77CC00, 0,    0,               false },
	[PART_EMUMMC]  = { "emuMMC (RAW)",   0xFF3C28, 0x940F00, 0xB31200, 4096, EMU_RSVD_MB,     true  },
	[PART_EMUSD]   = { "emuSD (FAT32)",  0xFF00D6, 0x96007E, 0xC700A7, 0,    0,               true  },
	[PART_L4T]     = { "Linux (EXT4)",   0x00DDFF, 0x006E80, 0x00B1CC, 8192, 0,               false },
	[PART_ANDROID] = { "Android (USER)", 0xFF8000, 0x804000, 0xCC6600, 4096, AND_SYS_SIZE_MB, true  },
	[PART_FREE]    = { "",               0xC9C9C9, 0xC9C9C9, 0xC9C9C9, 0,    0,               false }
};

typedef struct _partition_ctxt_t
{
	u8 drive;
	sdmmc_storage_t *storage;

	// Sizes are in MB and include both, if there are two. For HOS it's the one of USER.
	u32  size[PART_TYPES];
	bool is_double[PART_TYPES];

	u32 end_mb;        // Partitions can't go over this.
	u32 fat_min_mb;
	u32 emummc_full_mb;

	u32 user_start;    // In sectors. 0 if there's no HOS.
	u32 user_sectors;
	u32 user_mb;

	u32 fat_start;     // In sectors.

	bool backup_possible;
	bool skip_backup;  // There are no files.
	bool and_dynamic;

	mbr_t mbr_old;

	lv_obj_t *bar[PART_TYPES];
	lv_obj_t *sep[PART_TYPES];
	lv_obj_t *slider[PART_SLIDERS];
	lv_obj_t *lbl[PART_SLIDERS];

	lv_obj_t *partition_button;
} partition_ctxt_t;

typedef struct _l4t_flasher_ctxt_t
{
	u32 offset_sct;
	u32 image_size_sct;
} l4t_flasher_ctxt_t;

partition_ctxt_t part_info;
l4t_flasher_ctxt_t l4t_flash_ctxt;
static u32 android_slot = 1;

lv_obj_t *btn_flash_l4t;
lv_obj_t *btn_flash_android;

static const char *_get_drive_path()
{
	return part_info.drive == DRIVE_SD ? "sd:" : "emmc:";
}

static void _action_ums()
{
	ums_mbox = NULL;

	if (part_info.drive == DRIVE_SD)
		action_ums_sd(NULL);
	else
		action_ums_emmc_gpp(NULL);

	// It doesn't start if the battery is too low.
	if (ums_mbox)
		lv_obj_del(ums_mbox);
}

static lv_res_t create_window_partition_manager(u8 drive);

static FRESULT _copy_file(const char *src, const char *dst, const char *path)
{
	FIL fp_src;
	FIL fp_dst;
	FRESULT res;

	// Open file for reading.
	f_chdrive(src);
	res = f_open(&fp_src, path, FA_READ);
	if (res != FR_OK)
		return res;

	u32 file_bytes_left = f_size(&fp_src);

	// Open file for writing.
	f_chdrive(dst);
	res = f_open(&fp_dst, path, FA_CREATE_ALWAYS | FA_WRITE);
	f_lseek(&fp_dst, f_size(&fp_src));
	f_lseek(&fp_dst, 0);

	while (file_bytes_left && !res)
	{
		u32 chunk_size = MIN(file_bytes_left, SZ_4M); // 4MB chunks.
		file_bytes_left -= chunk_size;

		// Copy file to buffer.
		res = f_read(&fp_src, (void *)SDXC_BUF_ALIGNED, chunk_size, NULL);

		// Write file to disk.
		if (!res)
			res = f_write(&fp_dst, (void *)SDXC_BUF_ALIGNED, chunk_size, NULL);
	}

	// Writing stops early without an error, if the drive is full.
	if (!res && f_tell(&fp_dst) != f_size(&fp_src))
		res = FR_DENIED;

	if (f_close(&fp_dst) && !res)
		res = FR_DISK_ERR;
	f_chdrive(src);
	f_close(&fp_src);

	return res;
}

static int _stat_and_copy_files(const char *src, const char *dst, char *path, u32 *total_files, u32 *total_size, lv_obj_t **labels)
{
	FRESULT res;
	DIR dir;
	u32 dirLength = 0;
	static FILINFO fno;

	f_chdrive(src);

	// Open directory.
	res = f_opendir(&dir, path);
	if (res != FR_OK)
		return res;

	if (labels)
		lv_label_set_text(labels[0], path);

	dirLength = strlen(path);

	// Hard limit path to 1024 characters. Do not result to error.
	if (dirLength > 1024)
		goto out;

	for (;;)
	{
		// Clear file path.
		path[dirLength] = 0;

		// Read a directory item.
		res = f_readdir(&dir, &fno);

		// Break on error or end of dir.
		if (res != FR_OK || fno.fname[0] == 0)
			break;

		// Set new directory or file.
		memcpy(&path[dirLength], "/", 1);
		strcpy(&path[dirLength + 1], fno.fname);

		if (labels)
		{
			lv_label_set_text(labels[1], fno.fname);
			manual_system_maintenance(true);
		}

		// Copy file to destination disk.
		if (!(fno.fattrib & AM_DIR))
		{
			u64 file_size = fno.fsize > RAMDISK_CLUSTER_SZ ? fno.fsize : RAMDISK_CLUSTER_SZ;

			// Check for FAT32 or total overflow.
			if ((file_size + *total_size) > 0xFFFFFFFFu)
			{
				// Set size to > 1GB, skip next folders and return.
				*total_size = SZ_2G;
				res = -1;
				break;
			}

			*total_size  += file_size;
			*total_files += 1;

			// Create a copy to destination.
			if (dst)
			{
				FIL fp_src = { 0 };
				FIL fp_dst;
				u32 file_bytes_left = fno.fsize;

				// Open file for writing.
				f_chdrive(dst);
				res = f_open(&fp_dst, path, FA_CREATE_ALWAYS | FA_WRITE);
				f_lseek(&fp_dst, fno.fsize);
				f_lseek(&fp_dst, 0);

				// Open file for reading.
				f_chdrive(src);
				if (!res)
					res = f_open(&fp_src, path, FA_READ);

				while (file_bytes_left && !res)
				{
					u32 chunk_size = MIN(file_bytes_left, SZ_4M); // 4MB chunks.
					file_bytes_left -= chunk_size;

					// Copy file to buffer.
					res = f_read(&fp_src, (void *)SDXC_BUF_ALIGNED, chunk_size, NULL);
					manual_system_maintenance(true);

					// Write file to disk.
					if (!res)
						res = f_write(&fp_dst, (void *)SDXC_BUF_ALIGNED, chunk_size, NULL);
				}

				// Writing stops early without an error, if the drive is full.
				if (!res && f_tell(&fp_dst) != fno.fsize)
					res = FR_DENIED;

				// Finalize copied file.
				if (f_close(&fp_dst) && !res)
					res = FR_DISK_ERR;
				f_chdrive(dst);
				f_chmod(path, fno.fattrib, 0xFF);

				f_chdrive(src);
				f_close(&fp_src);

				// Everything gets wiped after a backup, so all files are needed.
				if (res != FR_OK)
					break;
			}

			// If total is > 1.2GB exit.
			if (*total_size > (RAM_DISK_SZ - SZ_16M)) // Account for alignment.
			{
				// Skip next folders and return.
				res = -1;
				break;
			}
		}
		else // It's a directory.
		{
			if (!memcmp("System Volume Information", fno.fname, 25))
				continue;

			// Create folder to destination.
			if (dst)
			{
				f_chdrive(dst);
				f_mkdir(path);
				f_chmod(path, fno.fattrib, 0xFF);
			}

			// Enter the directory.
			res = _stat_and_copy_files(src, dst, path, total_files, total_size, labels);
			if (res != FR_OK)
				break;

			if (labels)
			{
				// Clear folder path.
				path[dirLength] = 0;
				lv_label_set_text(labels[0], path);
			}
		}
	}

out:
	f_closedir(&dir);

	return res;
}

/*
 * Partition sizes. Everything is a multiple of 16MB, except for HOS.
 */

static u32 _get_hos_end_mb()
{
	const u32 user_size = part_info.size[PART_HOS];

	if (!user_size)
		return AU_ALIGN_MB;

	const u32 user_end = part_info.user_start + (user_size == part_info.user_mb ? part_info.user_sectors : user_size << 11);

	return ALIGN(user_end, AU_ALIGN_SECTORS) >> 11;
}

// Space that isn't used by anything but the FAT partition.
static s32 _get_free_mb()
{
	s32 free_mb = part_info.end_mb - _get_hos_end_mb();

	for (u32 i = PART_EMUMMC; i <= PART_ANDROID; i++)
		free_mb -= part_info.size[i];

	return free_mb;
}

static bool _set_size(u32 type, u32 size)
{
	const u32 old_size = part_info.size[type];
	part_info.size[type] = size;

	const s32 free_mb = _get_free_mb();
	bool fits = free_mb >= (part_info.size[PART_FAT] ? (s32)part_info.fat_min_mb : 0);

	// HOS can already go up to the end of eMMC. That's fine as long as it's the only one.
	if (!fits && part_info.size[PART_HOS] == part_info.user_mb && !part_info.size[PART_FAT])
		fits = free_mb == (s32)(part_info.end_mb - _get_hos_end_mb());

	if (!fits)
	{
		part_info.size[type] = old_size;
		return false;
	}

	if (part_info.size[PART_FAT])
		part_info.size[PART_FAT] = free_mb;
	part_info.size[PART_FREE] = part_info.size[PART_FAT] ? 0 : MAX(free_mb, 0);

	return true;
}

static u32 _get_min_mb(u32 type)
{
	return part_types[type].min_mb ? part_types[type].min_mb : part_info.fat_min_mb;
}

static u32 _get_full_mb(u32 type)
{
	switch (type)
	{
	case PART_HOS:
		return part_info.user_mb;
	case PART_EMUMMC:
		return part_info.emummc_full_mb;
	default:
		return 0;
	}
}

// Changes a partition to the size that was chosen by the user, or to the closest one that is possible.
static void _change_size(u32 type, u32 size, bool is_double)
{
	const u32 min_mb  = _get_min_mb(type);
	const u32 full_mb = _get_full_mb(type);

	if (size < min_mb / 2)
	{
		part_info.is_double[type] = false;
		_set_size(type, 0);

		return;
	}

	size = MAX(size, min_mb);
	if (full_mb && size + SNAP_SIZE_MB >= full_mb && size <= full_mb + SNAP_SIZE_MB)
		size = full_mb;

	// The FAT partition always gets the maximum.
	if (type == PART_FAT)
	{
		_set_size(type, size);

		return;
	}

	while (size >= min_mb)
	{
		if (_set_size(type, (size + part_types[type].rsvd_mb) * (is_double ? 2 : 1)))
		{
			part_info.is_double[type] = is_double;

			return;
		}

		// Try the next smaller one.
		size = ALIGN_DOWN(size - 1, 1024);
	}
}

// The size that the user sees.
static u32 _get_user_size(u32 type)
{
	const u32 size = part_info.size[type] / (part_info.is_double[type] ? 2 : 1);

	return size ? size - part_types[type].rsvd_mb : 0;
}

/*
 * Layout bar.
 */

static void _update_layout_bar(const u32 *sizes, lv_obj_t **bars, lv_obj_t **seps, u32 height)
{
	const u32 width = lv_obj_get_width(lv_obj_get_parent(bars[0]));
	u32 bar_width[PART_TYPES];
	u32 total = 0;

	for (u32 i = 0; i < PART_TYPES; i++)
		total += sizes[i];

	for (u32 i = 0; i < PART_TYPES; i++)
	{
		bar_width[i] = total ? (u64)width * sizes[i] / total : 0;
		lv_obj_set_size(bars[i], bar_width[i], height);
		if (i)
			lv_obj_align(bars[i], bars[i - 1], LV_ALIGN_OUT_RIGHT_MID, 0, 0);
	}

	// The separators blend into the next bar.
	bool has_next = false;
	for (u32 i = PART_TYPES; i--;)
	{
		lv_obj_set_size(seps[i], bar_width[i] && has_next ? 8 : 0, height);
		lv_obj_align(seps[i], bars[i], LV_ALIGN_OUT_RIGHT_MID, -4, 0);
		has_next |= bar_width[i] > 7;
	}
}

static void _create_layout_bar(lv_obj_t *parent, lv_obj_t *label, const u32 *sizes, lv_obj_t **bars, lv_obj_t **seps, u32 height)
{
	static lv_style_t bar_ind[PART_TYPES], sep_bg[PART_TYPES];

	for (u32 i = 0; i < PART_TYPES; i++)
	{
		lv_style_copy(&bar_ind[i], lv_theme_get_current()->bar.indic);
		bar_ind[i].body.main_color = LV_COLOR_HEX(part_types[i].color);
		bar_ind[i].body.grad_color = bar_ind[i].body.main_color;

		bars[i] = lv_bar_create(parent, NULL);
		lv_bar_set_range(bars[i], 0, 1);
		lv_bar_set_value(bars[i], 1);
		lv_bar_set_style(bars[i], LV_BAR_STYLE_INDIC, &bar_ind[i]);
		lv_obj_set_size(bars[i], 0, height);
	}
	lv_obj_align(bars[0], label, LV_ALIGN_OUT_BOTTOM_LEFT, 0, LV_DPI / 6);

	// Must be created after all bars, to be in front of them.
	for (u32 i = 0; i < PART_TYPES; i++)
	{
		lv_style_copy(&sep_bg[i], lv_theme_get_current()->cont);
		sep_bg[i].body.main_color = LV_COLOR_HEX(part_types[i].color);
		sep_bg[i].body.grad_color = sep_bg[i].body.main_color;
		sep_bg[i].body.radius = 0;

		seps[i] = lv_cont_create(parent, NULL);
		lv_cont_set_fit(seps[i], false, false);
		lv_obj_set_style(seps[i], &sep_bg[i]);
	}

	_update_layout_bar(sizes, bars, seps, height);
}

static void _update_layout()
{
	for (u32 i = 0; i < PART_SLIDERS; i++)
	{
		const u32  size      = _get_user_size(i);
		const bool is_double = part_info.is_double[i];
		char txt_buf[64];

		s_printf(txt_buf, "%s#%06X %d %s#", is_double ? "#FFDD00 2x#" : "", part_types[i].color, size >> 10,
			size && size == _get_full_mb(i) ? "FULL" : "GiB");
		lv_label_set_text(part_info.lbl[i], txt_buf);

		// The SD card always has a FAT partition, so that one is only a bar.
		const u32 value = (size >> 10) + (is_double ? lv_slider_get_max_value(part_info.slider[i]) / 2 : 0);
		if (i == PART_FAT && part_info.drive == DRIVE_SD)
			lv_bar_set_value(part_info.slider[i], value);
		else
			lv_slider_set_value(part_info.slider[i], value);
	}

	u32 sizes[PART_TYPES];
	memcpy(sizes, part_info.size, sizeof(sizes));
	sizes[PART_HOS] = sizes[PART_HOS] ? _get_hos_end_mb() : 0;
	_update_layout_bar(sizes, part_info.bar, part_info.sep, LV_DPI / 2);
}

static lv_res_t _action_slider(lv_obj_t *slider)
{
	u32 type = 0;
	while (part_info.slider[type] != slider)
		type++;

	const int half = lv_slider_get_max_value(slider) / 2;
	int value = lv_slider_get_value(slider);

	const bool is_double = part_types[type].can_double && value > half;
	if (is_double)
		value -= half;

	_change_size(type, value << 10, is_double);
	_update_layout();

	return LV_RES_OK;
}

/*
 * Partition table.
 */

static const u8 basic_part_guid[]     = { 0xA2, 0xA0, 0xD0, 0xEB,  0xE5, 0xB9,  0x33, 0x44,  0x87, 0xC0,  0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7 };
static const u8 linux_part_guid[]     = { 0xAF, 0x3D, 0xC6, 0x0F,  0x83, 0x84,  0x72, 0x47,  0x8E, 0x79,  0x3D, 0x69, 0xD8, 0x47, 0x7D, 0xE4 };
static const u8 emummc_part_guid[]    = { 0x00, 0x7E, 0xCA, 0x11,  0x00, 0x00,  0x00, 0x00,  0x00, 0x00,  'e', 'm', 'u', 'M', 'M', 'C' };
static const u8 emusd_mbr_part_guid[] = { 0x00, 0x7E, 0xCA, 0x11,  0x00, 0x00,  0x00, 0x00,  'e', 'm', 'u', 'S', 'D', 'M', 'B', 'R' };

typedef struct _gpt_builder_t
{
	gpt_t *gpt;
	u32 idx;
	u32 next_lba;
	int res;
} gpt_builder_t;

static bool _has_hos(const gpt_t *gpt)
{
	return gpt->header.num_part_ents >= HOS_PARTS_NUM && gpt_find_part(gpt, "PRODINFO", -1) == 0 && gpt_find_part(gpt, "USER", -1) == HOS_PARTS_NUM - 1;
}

static gpt_entry_t *_create_gpt_partition(gpt_builder_t *builder, const char *name, u32 copy_num, const u8 *type_guid, u32 size_lba)
{
	gpt_entry_t *entry = &builder->gpt->entries[builder->idx++];

	// The names of the 2nd set of partitions end with 2.
	char part_name[37];
	s_printf(part_name, copy_num ? "%s2" : "%s", name);
	gpt_set_name(entry, part_name);

	// Set type and randomly created GUID.
	u8 random_number[SE_RNG_BLOCK_SIZE];
	se_rng_pseudo(random_number, SE_RNG_BLOCK_SIZE);
	memcpy(entry->type_guid, type_guid, 16);
	memcpy(entry->part_guid, random_number, 16);

	// Clear non-standard Windows MBR attributes. bit4: Read only, bit5: Shadow copy, bit6: Hidden, bit7: No drive letter.
	if (type_guid == basic_part_guid)
		entry->part_guid[7] = 0;

	entry->lba_start = builder->next_lba;
	entry->lba_end   = builder->next_lba + size_lba - 1;
	builder->next_lba += size_lba;

	return entry;
}

static void _create_android_partitions(gpt_builder_t *builder, u32 copy_num, u32 size_lba)
{
	static const struct
	{
		const char *name;
		u32 size;
	} parts_dynamic[] = {
		{ "boot",      0x20000 }, // Android Linux Kernel partition. 64MB.
		{ "recovery",  0x20000 }, // Android Recovery partition. 64MB.
		{ "dtb",         0x800 }, // Android Device Tree Reference partition. 1MB.
		{ "misc",       0x1800 }, // Android Misc partition. 3MB.
		{ "cache",     0x1E000 }, // Android Cache partition. 60MB.
		{ "super",    0xBA0000 }  // Android Super dynamic partition. 5952MB.
	}, parts_legacy[] = {
		{ "vendor",   0x200000 }, // Android Vendor partition. 1GB
		{ "APP",      0x600000 }, // Android System partition. 3GB.
		{ "LNX",       0x10000 }, // Android Linux Kernel partition. 32MB.
		{ "SOS",       0x20000 }, // Android Recovery partition. 64MB.
		{ "DTB",         0x800 }, // Android Device Tree Reference partition. 1MB.
		// Note: 16MB size is for aligning UDA. If any other tiny partition must be added, it should split the MDA one.
		{ "MDA",        0x8000 }, // Android Encryption partition. 16MB.
		{ "CAC",      0x15E000 }, // Android Cache partition. 700MB.
		{ "MSC",        0x1800 }  // Android Misc partition. 3MB.
	};

	if (part_info.and_dynamic)
	{
		for (u32 i = 0; i < ARRAY_SIZE(parts_dynamic); i++)
			_create_gpt_partition(builder, parts_dynamic[i].name, copy_num, linux_part_guid, parts_dynamic[i].size);
		_create_gpt_partition(builder, "userdata", copy_num, linux_part_guid, size_lba - (AND_SYS_SIZE_MB << 11));
	}
	else
	{
		for (u32 i = 0; i < ARRAY_SIZE(parts_legacy); i++)
			_create_gpt_partition(builder, parts_legacy[i].name, copy_num, linux_part_guid, parts_legacy[i].size);
		_create_gpt_partition(builder, "UDA", copy_num, linux_part_guid, size_lba - (AND_LEGACY_MB << 11));
	}
}

static void _create_fat_partition(gpt_builder_t *builder)
{
	if (!part_info.size[PART_FAT])
		return;

	gpt_entry_t *entry = _create_gpt_partition(builder, "hos_data", 0, basic_part_guid, part_info.size[PART_FAT] << 11);
	part_info.fat_start = entry->lba_start;

	// U-Boot needs the legacy bootable attribute.
	if (part_info.size[PART_L4T] || part_info.size[PART_ANDROID])
		entry->attrs = BIT(2);
}

static u32 _get_count(u32 type)
{
	return !part_info.size[type] ? 0 : part_info.is_double[type] ? 2 : 1;
}

static u32 _get_sectors(u32 type)
{
	return (part_info.size[type] << 11) / _get_count(type);
}

static void _create_partitions(gpt_builder_t *builder)
{
	const bool has_linux = part_info.size[PART_L4T] || part_info.size[PART_ANDROID];

	// On SD, FAT is the first one.
	if (part_info.drive == DRIVE_SD)
		_create_fat_partition(builder);

	if (part_info.size[PART_L4T])
		_create_gpt_partition(builder, "l4t", 0, linux_part_guid, part_info.size[PART_L4T] << 11);

	for (u32 i = 0; i < _get_count(PART_ANDROID); i++)
		_create_android_partitions(builder, i, _get_sectors(PART_ANDROID));

	for (u32 i = 0; i < _get_count(PART_EMUMMC); i++)
		_create_gpt_partition(builder, "emummc", i, emummc_part_guid, _get_sectors(PART_EMUMMC));

	if (part_info.drive == DRIVE_EMMC)
		_create_fat_partition(builder);

	// An emuSD has its own partition table, that's in front of the FAT partition.
	for (u32 i = 0; i < _get_count(PART_EMUSD); i++)
	{
		_create_gpt_partition(builder, "emusd_mbr", i, emusd_mbr_part_guid, EMU_SD_MBR_MB << 11);
		gpt_entry_t *entry = _create_gpt_partition(builder, "emusd", i, basic_part_guid, _get_sectors(PART_EMUSD) - (EMU_SD_MBR_MB << 11));

		// U-Boot can use it if there's no other FAT partition.
		if (has_linux && !part_info.size[PART_FAT] && !i)
			entry->attrs = BIT(2);
	}
}

static void _add_mbr_partition(mbr_t *mbr, u32 *mbr_idx, u8 type, const gpt_entry_t *entry)
{
	mbr->partitions[*mbr_idx].type      = type;
	mbr->partitions[*mbr_idx].start_sct = entry->lba_start;
	mbr->partitions[*mbr_idx].size_sct  = entry->lba_end - entry->lba_start + 1;
	(*mbr_idx)++;
}

static void _create_mbr(mbr_t *mbr, const gpt_t *gpt, bool has_gpt)
{
	const s32 fat_idx = gpt_find_part(gpt, "hos_data", -1);
	const s32 l4t_idx = gpt_find_part(gpt, "l4t", -1);
	u32 mbr_idx = 0;

	// Set disk signature.
	u8 random_number[SE_RNG_BLOCK_SIZE];
	se_rng_pseudo(random_number, SE_RNG_BLOCK_SIZE);
	memcpy(&mbr->signature, random_number, sizeof(u32));
	mbr->boot_signature = 0xAA55;

	// FAT partition is always first.
	if (fat_idx != -1)
		_add_mbr_partition(mbr, &mbr_idx, 0x0C, &gpt->entries[fat_idx]);

	if (part_info.drive == DRIVE_SD)
	{
		// Copy over metadata if they exist.
		if (*(u32 *)&part_info.mbr_old.bootstrap[0x80])
			memcpy(&mbr->bootstrap[0x80], &part_info.mbr_old.bootstrap[0x80], 64);
		if (*(u32 *)&part_info.mbr_old.bootstrap[0xE0])
			memcpy(&mbr->bootstrap[0xE0], &part_info.mbr_old.bootstrap[0xE0], 208);

		// Linux only fits if there's no GPT.
		if (l4t_idx != -1 && !has_gpt)
			_add_mbr_partition(mbr, &mbr_idx, 0x83, &gpt->entries[l4t_idx]);

		for (s32 i = -1; (i = gpt_find_part(gpt, "emummc", i)) != -1;)
			_add_mbr_partition(mbr, &mbr_idx, 0xE0, &gpt->entries[i]);
	}
	else
	{
		// The FAT partition of an emuSD comes after the one for its partition table.
		for (s32 i = -1; (i = gpt_find_part(gpt, "emusd_mbr", i)) != -1;)
			_add_mbr_partition(mbr, &mbr_idx, 0x0C, &gpt->entries[i + 1]);
	}

	if (has_gpt)
	{
		// Set GPT protective partition.
		mbr_part_t *part = &mbr->partitions[mbr_idx];
		part->type                 = 0xEE;
		part->start_sct            = 1;
		part->size_sct             = 0xFFFFFFFF;
		part->start_sct_chs.sector = 2;
		memset(&part->end_sct_chs, 0xFF, sizeof(mbr_chs_t));
	}
}

static int _prepare_and_flash_mbr_gpt()
{
	const bool keep_hos = part_info.size[PART_HOS] != 0;
	const u32  sec_cnt  = part_info.storage->sec_cnt;
	int res = 1;

	mbr_t *mbr = zalloc(sizeof(mbr_t));
	gpt_t *gpt = zalloc(sizeof(gpt_t));
	gpt_header_t *gpt_hdr_backup = zalloc(sizeof(gpt_header_t));
	gpt_builder_t builder = { gpt, 0, _get_hos_end_mb() << 11 };

	if (part_info.drive == DRIVE_EMMC && emmc_set_partition(EMMC_GPP))
		goto out;

	if (keep_hos)
	{
		// Keep header and HOS partitions. The rest gets created again.
		if (sdmmc_storage_read(part_info.storage, 1, sizeof(gpt_t) >> 9, gpt) || !_has_hos(gpt))
			goto out;

		builder.idx = HOS_PARTS_NUM;
		memset(&gpt->entries[HOS_PARTS_NUM], 0, sizeof(gpt_entry_t) * (128 - HOS_PARTS_NUM));

		// Don't touch USER if the size doesn't change.
		gpt_entry_t *user = &gpt->entries[HOS_PARTS_NUM - 1];
		if (part_info.size[PART_HOS] != part_info.user_mb)
			user->lba_end = user->lba_start + (part_info.size[PART_HOS] << 11) - 1;
	}
	else
	{
		// Set GPT header.
		u8 random_number[SE_RNG_BLOCK_SIZE];
		se_rng_pseudo(random_number, SE_RNG_BLOCK_SIZE);
		memcpy(&gpt->header.signature, "EFI PART", 8);
		gpt->header.revision      = 0x10000;
		gpt->header.size          = 92;
		gpt->header.my_lba        = 1;
		gpt->header.first_use_lba = (sizeof(mbr_t) + sizeof(gpt_t)) >> 9;
		gpt->header.part_ent_lba  = 2;
		gpt->header.part_ent_size = sizeof(gpt_entry_t);
		memcpy(gpt->header.disk_guid, random_number, 10);
		memcpy(gpt->header.disk_guid + 10, "NYXGPT", 6);
	}

	_create_partitions(&builder);

	// The last partition must end before the backup GPT.
	const u32 parts_end = builder.idx ? gpt->entries[builder.idx - 1].lba_end + 1 : 0;
	if (parts_end > sec_cnt - 33 || (builder.idx > (keep_hos ? HOS_PARTS_NUM : 0) && parts_end > part_info.end_mb << 11))
		goto out;

	// Set final GPT header parameters.
	gpt->header.alt_lba         = sec_cnt - 1;
	gpt->header.last_use_lba    = MAX(sec_cnt - 0x800, parts_end) - 1; // sec_cnt - 33 is start of backup gpt partition entries.
	gpt->header.num_part_ents   = MAX(builder.idx, 1);
	gpt->header.part_ents_crc32 = crc32_calc(0, (const u8 *)gpt->entries, sizeof(gpt_entry_t) * gpt->header.num_part_ents);
	gpt->header.crc32 = 0; // Set to 0 for calculation.
	gpt->header.crc32 = crc32_calc(0, (const u8 *)&gpt->header, gpt->header.size);

	// Set final backup GPT header parameters.
	memcpy(gpt_hdr_backup, &gpt->header, sizeof(gpt_header_t));
	gpt_hdr_backup->my_lba       = sec_cnt - 1;
	gpt_hdr_backup->alt_lba      = 1;
	gpt_hdr_backup->part_ent_lba = sec_cnt - 33;
	gpt_hdr_backup->crc32 = 0; // Set to 0 for calculation.
	gpt_hdr_backup->crc32 = crc32_calc(0, (const u8 *)gpt_hdr_backup, gpt_hdr_backup->size);

	// Everything fits into the MBR of an SD card, unless there's Android or an emuSD.
	const bool has_gpt = part_info.drive == DRIVE_EMMC || part_info.size[PART_ANDROID] || part_info.size[PART_EMUSD];
	_create_mbr(mbr, gpt, has_gpt);

	// Clear the first 16MB, if there's no HOS.
	memset((void *)SDMMC_ALT_DMA_BUFFER, 0, AU_ALIGN_BYTES);
	res = keep_hos ? 0 : sdmmc_storage_write(part_info.storage, 0, AU_ALIGN_SECTORS, (void *)SDMMC_ALT_DMA_BUFFER);

	// Wipe the first 1MB of all new partitions to sanitize them as raw-empty. The encryption one of Android gets wiped completely.
	for (u32 i = keep_hos ? HOS_PARTS_NUM : 0; i < builder.idx; i++)
	{
		const u32 size = gpt->entries[i].lba_end - gpt->entries[i].lba_start + 1;
		res |= sdmmc_storage_write(part_info.storage, gpt->entries[i].lba_start, size == AU_ALIGN_SECTORS ? size : 0x800, (void *)SDMMC_ALT_DMA_BUFFER);
	}

	if (has_gpt)
	{
		// Write main GPT.
		res |= sdmmc_storage_write(part_info.storage, gpt->header.my_lba, sizeof(gpt_t) >> 9, gpt);

		// Write backup GPT partition table.
		res |= sdmmc_storage_write(part_info.storage, gpt_hdr_backup->part_ent_lba, (sizeof(gpt_entry_t) * 128) >> 9, gpt->entries);

		// Write backup GPT header.
		res |= sdmmc_storage_write(part_info.storage, gpt_hdr_backup->my_lba, 1, gpt_hdr_backup);
	}

	// Write MBR.
	res |= sdmmc_storage_write(part_info.storage, 0, 1, mbr);

	// Clear nand patrol, if the size of HOS changed.
	if (keep_hos && part_info.size[PART_HOS] != part_info.user_mb)
	{
		memset(mbr, 0, EMMC_BLOCKSIZE);
		res |= emmc_hw_part_write(EMMC_BOOT0, NAND_PATROL_SECTOR, 1, mbr);
	}

out:
	free(mbr);
	free(gpt);
	free(gpt_hdr_backup);

	return res;
}

/*
 * Linux and Android flashers. Installation files can be on the SD card or on the boot storage.
 */

static void _mount_install_drives()
{
	boot_storage_mount();
	sd_mount();
	if (part_info.drive == DRIVE_EMMC)
		emmc_initialize(false);
}

static void _unmount_install_drives()
{
	boot_storage_unmount();
	sd_unmount();
	emmc_end();
}

static bool _find_install_file(char *path, const char *name)
{
	s_printf(path, "sd:switchroot/install/%s", name);
	if (!f_stat(path, NULL))
		return true;

	s_printf(path, "switchroot/install/%s", name);

	return !f_stat(path, NULL);
}

static lv_res_t _action_part_manager_ums(lv_obj_t *btn)
{
	const u8 drive = part_info.drive;

	_action_ums();

	// Close and reopen partition manager.
	lv_action_t close_btn_action = lv_btn_get_action(close_btn, LV_BTN_ACTION_CLICK);
	close_btn_action(close_btn);
	create_window_partition_manager(drive);

	return LV_RES_INV;
}

static lv_res_t _action_delete_linux_installer_files(lv_obj_t * btns, const char * txt)
{

	int btn_idx = lv_btnm_get_pressed(btns);

	// Delete parent mbox.
	nyx_mbox_action(btns, txt);

	// Flash Linux.
	if (!btn_idx)
	{
		char path[128];

		_mount_install_drives();

		// Delete all l4t.xx files.
		if (_find_install_file(path, "l4t.00"))
		{
			const u32 path_len = strlen(path) - 2;
			for (u32 idx = 0; !f_unlink(path); s_printf(path + path_len, "%02d", idx))
				idx++;
		}

		_unmount_install_drives();
	}

	return LV_RES_INV;
}

static lv_res_t _action_flash_linux_data(lv_obj_t * btns, const char * txt)
{
	int btn_idx = lv_btnm_get_pressed(btns);

	// Delete parent mbox.
	nyx_mbox_action(btns, txt);

	bool succeeded = false;

	if (btn_idx)
		return LV_RES_INV;

	// Flash Linux.
	lv_obj_t *dark_bg = lv_obj_create(lv_scr_act(), NULL);
	lv_obj_set_style(dark_bg, &mbox_darken);
	lv_obj_set_size(dark_bg, LV_HOR_RES, LV_VER_RES);

	static const char *mbox_btn_map[] = { "\251", "\222OK", "\251", "" };
	static const char *mbox_btn_map2[] = { "\223Delete Installation Files", "\221OK", "" };
	lv_obj_t *mbox = lv_mbox_create(dark_bg, NULL);
	lv_mbox_set_recolor_text(mbox, true);
	lv_obj_set_width(mbox, LV_HOR_RES / 10 * 5);

	lv_mbox_set_text(mbox, "#FF8000 Linux Flasher#");

	lv_obj_t *lbl_status = lv_label_create(mbox, NULL);
	lv_label_set_recolor(lbl_status, true);
	lv_label_set_text(lbl_status, "#C7EA46 Status:# Flashing Linux...");

	// Create container to keep content inside.
	lv_obj_t *h1 = lv_cont_create(mbox, NULL);
	lv_cont_set_fit(h1, true, true);
	lv_cont_set_style(h1, &lv_style_transp_tight);

	lv_obj_t *bar = lv_bar_create(h1, NULL);
	lv_obj_set_size(bar, LV_DPI * 30 / 10, LV_DPI / 5);
	lv_bar_set_range(bar, 0, 100);
	lv_bar_set_value(bar, 0);

	lv_obj_t *label_pct = lv_label_create(h1, NULL);
	lv_label_set_recolor(label_pct, true);
	lv_label_set_text(label_pct, " "SYMBOL_DOT" 0%");
	lv_label_set_style(label_pct, lv_theme_get_current()->label.prim);
	lv_obj_align(label_pct, bar, LV_ALIGN_OUT_RIGHT_MID, LV_DPI / 20, 0);

	lv_obj_align(mbox, NULL, LV_ALIGN_CENTER, 0, 0);
	lv_obj_set_top(mbox, true);

	_mount_install_drives();

	int res = 0;
	char *path = malloc(1024);
	char *txt_buf = malloc(SZ_4K);
	_find_install_file(path, "l4t.00");
	u32 path_len = strlen(path) - 2;

	FIL fp;

	res = f_open(&fp, path, FA_READ);
	if (res)
	{
		lv_label_set_text(lbl_status, "#FFDD00 Error:# Failed to open 1st part!");

		goto exit;
	}

	u64 fileSize = (u64)f_size(&fp);

	u32 num = 0;
	u32 pct = 0;
	u32 lba_curr = 0;
	u32 bytesWritten = 0;
	u32 currPartIdx = 0;
	u32 prevPct = 200;
	int retryCount = 0;
	u32 total_size_sct = l4t_flash_ctxt.image_size_sct;

	u8 *buf = (u8 *)MIXD_BUF_ALIGNED;
	DWORD *clmt = f_expand_cltbl(&fp, SZ_4M, 0);

	// Start flashing L4T.
	while (total_size_sct > 0)
	{
		// If we have more than one part, check the size for the split parts and make sure that the bytes written is not more than that.
		if (bytesWritten >= fileSize)
		{
			// If we have more bytes written then close the file pointer and increase the part index we are using
			f_close(&fp);
			free(clmt);
			memset(&fp, 0, sizeof(fp));
			currPartIdx++;

			s_printf(path + path_len, "%02d", currPartIdx);

			// Try to open the next file part
			res = f_open(&fp, path, FA_READ);
			if (res)
			{
				s_printf(txt_buf, "#FFDD00 Error:# Failed to open part %d#", currPartIdx);
				lv_label_set_text(lbl_status, txt_buf);
				manual_system_maintenance(true);

				goto exit;
			}
			fileSize = (u64)f_size(&fp);
			bytesWritten = 0;
			clmt = f_expand_cltbl(&fp, SZ_4M, 0);
		}

		retryCount = 0;
		num = MIN(total_size_sct, 8192);

		// Read next data block.
		res = f_read_fast(&fp, buf, num << 9);
		manual_system_maintenance(false);

		if (res)
		{
			lv_label_set_text(lbl_status, "#FFDD00 Error:# Reading the image!");
			manual_system_maintenance(true);

			f_close(&fp);
			free(clmt);
			goto exit;
		}

		// Write data block to L4T partition.
		res = sdmmc_storage_write(part_info.storage, lba_curr + l4t_flash_ctxt.offset_sct, num, buf);

		manual_system_maintenance(false);

		// If failed, retry 3 more times.
		while (res)
		{
			msleep(150);
			manual_system_maintenance(true);

			if (retryCount++ >= 3)
			{
				lv_label_set_text(lbl_status, "#FFDD00 Error:# Writing the image!");
				manual_system_maintenance(true);

				f_close(&fp);
				free(clmt);
				goto exit;
			}

			res = sdmmc_storage_write(part_info.storage, lba_curr + l4t_flash_ctxt.offset_sct, num, buf);
			manual_system_maintenance(false);
		}

		// Update completion percentage.
		pct = (u64)((u64)lba_curr * 100u) / (u64)l4t_flash_ctxt.image_size_sct;
		if (pct != prevPct)
		{
			lv_bar_set_value(bar, pct);
			s_printf(txt_buf, " #DDDDDD "SYMBOL_DOT"# %d%%", pct);
			lv_label_set_text(label_pct, txt_buf);
			manual_system_maintenance(true);
			prevPct = pct;
		}

		lba_curr += num;
		total_size_sct -= num;
		bytesWritten += num * EMMC_BLOCKSIZE;
	}
	lv_bar_set_value(bar, 100);
	lv_label_set_text(label_pct, " "SYMBOL_DOT" 100%");
	manual_system_maintenance(true);

	// Restore operation ended successfully.
	f_close(&fp);
	free(clmt);

	succeeded = true;

exit:
	free(path);
	free(txt_buf);

	if (!succeeded)
		lv_mbox_add_btns(mbox, mbox_btn_map, nyx_mbox_action);
	else
		lv_mbox_add_btns(mbox, mbox_btn_map2, _action_delete_linux_installer_files);
	lv_obj_align(mbox, NULL, LV_ALIGN_CENTER, 0, 0);

	_unmount_install_drives();

	return LV_RES_INV;
}

static u32 _get_available_l4t_partition()
{
	mbr_t mbr = { 0 };
	gpt_t *gpt = zalloc(sizeof(gpt_t));

	memset(&l4t_flash_ctxt, 0, sizeof(l4t_flasher_ctxt_t));

	// Read MBR.
	sdmmc_storage_read(part_info.storage, 0, 1, &mbr);

	// Read main GPT.
	sdmmc_storage_read(part_info.storage, 1, sizeof(gpt_t) >> 9, gpt);

	// Search for a suitable partition.
	u32 size_sct = 0;
	if (!memcmp(&gpt->header.signature, "EFI PART", 8) && gpt->header.num_part_ents <= 128)
	{
		for (u32 i = 0; i < gpt->header.num_part_ents; i++)
		{
			if (!memcmp(gpt->entries[i].name, (u16[]) { 'l', '4', 't' }, 6))
			{
				l4t_flash_ctxt.offset_sct = gpt->entries[i].lba_start;
				size_sct = (gpt->entries[i].lba_end + 1) - gpt->entries[i].lba_start;
				break;
			}
		}
	}
	else
	{
		for (u32 i = 1; i < 4; i++)
		{
			if (mbr.partitions[i].type == 0x83)
			{
				l4t_flash_ctxt.offset_sct = mbr.partitions[i].start_sct;
				size_sct = mbr.partitions[i].size_sct;
				break;
			}
		}
	}

	free(gpt);

	return size_sct;
}

static int _get_available_android_partition()
{
	gpt_t *gpt = zalloc(sizeof(gpt_t));

	// Read main GPT.
	sdmmc_storage_read(part_info.storage, 1, sizeof(gpt_t) >> 9, gpt);

	// Check if GPT.
	if (memcmp(&gpt->header.signature, "EFI PART", 8) || gpt->header.num_part_ents > 128)
		goto out;

	// Find kernel partition.
	for (u32 i = 0; i < gpt->header.num_part_ents; i++)
	{
		if (gpt->entries[i].lba_start)
		{
			int found  = !memcmp(gpt->entries[i].name, (u16[]) { 'b', 'o', 'o', 't' }, 8) ? 2 : 0;
				found |= !memcmp(gpt->entries[i].name, (u16[]) { 'L', 'N', 'X' },      6) ? 1 : 0;

			if (found)
			{
				free(gpt);

				return found;
			}
		}
	}

out:
	free(gpt);

	return false;
}

static lv_res_t _action_check_flash_linux(lv_obj_t *btn)
{
	FILINFO fno;
	char path[128];

	lv_obj_t *dark_bg = lv_obj_create(lv_scr_act(), NULL);
	lv_obj_set_style(dark_bg, &mbox_darken);
	lv_obj_set_size(dark_bg, LV_HOR_RES, LV_VER_RES);

	static const char *mbox_btn_map[] = { "\251", "\222OK", "\251", "" };
	static const char *mbox_btn_map2[] = { "\222Continue", "\222Cancel", "" };
	lv_obj_t *mbox = lv_mbox_create(dark_bg, NULL);
	lv_mbox_set_recolor_text(mbox, true);
	lv_obj_set_width(mbox, LV_HOR_RES / 9 * 6);

	lv_mbox_set_text(mbox, "#FF8000 Linux Flasher#");

	lv_obj_t *lbl_status = lv_label_create(mbox, NULL);
	lv_label_set_recolor(lbl_status, true);
	lv_label_set_text(lbl_status, "#C7EA46 Status:# Searching for files and partitions...");

	lv_obj_align(mbox, NULL, LV_ALIGN_CENTER, 0, 0);
	lv_obj_set_top(mbox, true);

	manual_system_maintenance(true);

	_mount_install_drives();

	// Check if L4T image exists.
	if (!_find_install_file(path, "l4t.00"))
	{
		lv_label_set_text(lbl_status, "#FFDD00 Error:# Installation files not found!");
		goto error;
	}

	// Find an applicable partition for L4T.
	u32 size_sct = _get_available_l4t_partition();
	if (!l4t_flash_ctxt.offset_sct || size_sct < 0x800000)
	{
		lv_label_set_text(lbl_status, "#FFDD00 Error:# No partition found!");
		goto error;
	}

	u32 idx = 0;
	const u32 path_len = strlen(path) - 2;

	// Validate L4T images and consolidate their info.
	while (true)
	{
		s_printf(path + path_len, "%02d", idx);

		// Check for alignment.
		if (f_stat(path, &fno))
			break;

		// Check if current part is unaligned.
		if ((u64)fno.fsize % SZ_4M)
		{
			// Get next part filename.
			idx++;
			s_printf(path + path_len, "%02d", idx);

			// If it exists, unaligned size for current part is not permitted.
			if (!f_stat(path, NULL)) // NULL: Don't override current part fs info.
			{
				lv_label_set_text(lbl_status, "#FFDD00 Error:# The image is not aligned to 4 MiB!");
				goto error;
			}

			// Last part. Align size to LBA (SD_BLOCKSIZE).
			fno.fsize = ALIGN((u64)fno.fsize, SD_BLOCKSIZE);
			idx--;
		}
		l4t_flash_ctxt.image_size_sct += (u64)fno.fsize >> 9;

		idx++;
	}

	// Check if image size is bigger than the partition available.
	if (l4t_flash_ctxt.image_size_sct > size_sct)
	{
		lv_label_set_text(lbl_status, "#FFDD00 Error:# The image is bigger than the partition!");
		goto error;
	}

	char *txt_buf = malloc(SZ_4K);
	s_printf(txt_buf,
		"#C7EA46 Status:# Found installation files and partition.\n"
		"#00DDFF Offset:# %08x, #00DDFF Size:# %X, #00DDFF Image size:# %d MiB\n"
		"\nDo you want to continue?", l4t_flash_ctxt.offset_sct, size_sct, l4t_flash_ctxt.image_size_sct >> 11);
	lv_label_set_text(lbl_status, txt_buf);
	free(txt_buf);
	lv_mbox_add_btns(mbox, mbox_btn_map2, _action_flash_linux_data);
	goto exit;

error:
	lv_mbox_add_btns(mbox, mbox_btn_map, nyx_mbox_action);

exit:
	lv_obj_align(mbox, NULL, LV_ALIGN_CENTER, 0, 0);

	_unmount_install_drives();

	return LV_RES_OK;
}

static lv_res_t _action_reboot_recovery(lv_obj_t * btns, const char * txt)
{
	int btn_idx = lv_btnm_get_pressed(btns);

	// Delete parent mbox.
	nyx_mbox_action(btns, txt);

	if (!btn_idx)
	{
		// Set custom reboot type to Android Recovery.
		PMC(APBDEV_PMC_SCRATCH0) |= PMC_SCRATCH0_MODE_RECOVERY;

		// Enable hekate boot configuration.
		b_cfg->boot_cfg = BOOT_CFG_FROM_ID | BOOT_CFG_AUTOBOOT_EN;

		// Set id to Android.
		strcpy((char *)b_cfg->id, android_slot == 2 ? "SWANDR2" : "SWANDR");

		void (*main_ptr)() = (void *)nyx_str->hekate;

		// Deinit hardware.
		boot_storage_end();
		sd_end();
		emmc_end();
		hw_deinit(false);

		// Chainload to hekate main.
		(*main_ptr)();
	}

	return LV_RES_INV;
}

// The partitions of a 2nd Android have the same names with a 2 at the end.
static const gpt_entry_t *_find_android_part(const gpt_t *gpt, const char *name, const char *name_legacy, u32 slot)
{
	char part_names[2][16];
	s_printf(part_names[0], slot == 2 ? "%s2" : "%s", name);
	s_printf(part_names[1], slot == 2 ? "%s2" : "%s", name_legacy);

	for (u32 i = 0; i < MIN(gpt->header.num_part_ents, 128); i++)
	{
		char entry_name[37];
		gpt_get_name(entry_name, &gpt->entries[i]);
		if (!strcmp(entry_name, part_names[0]) || !strcmp(entry_name, part_names[1]))
			return &gpt->entries[i];
	}

	return NULL;
}

static void _flash_android_image(const gpt_t *gpt, char *txt_buf, const char *desc, const char *name, const char *name_legacy, const char *file, const char *file_alt)
{
	char path[128];
	txt_buf += strlen(txt_buf);

	if (!_find_install_file(path, file) && !_find_install_file(path, file_alt))
	{
		s_printf(txt_buf, "#FF8000 Warning:# %s image not found!\n", desc);
		return;
	}

	const gpt_entry_t *part = _find_android_part(gpt, name, name_legacy, android_slot);
	if (!part)
	{
		s_printf(txt_buf, "#FF8000 Warning:# %s partition not found!\n", desc);
		return;
	}

	u32 file_size = 0;
	u8 *file_buf = boot_storage_file_read(path, &file_size);

	// Align it to the block size.
	const u32 num_sectors = ALIGN(file_size, SD_BLOCKSIZE) / SD_BLOCKSIZE;
	u8 *buf = zalloc(num_sectors * SD_BLOCKSIZE);
	if (file_buf)
		memcpy(buf, file_buf, file_size);

	if (num_sectors > part->lba_end - part->lba_start + 1)
		s_printf(txt_buf, "#FF8000 Warning:# %s image too big!\n", desc);
	else if (!file_buf || sdmmc_storage_write(part_info.storage, part->lba_start, num_sectors, buf))
		s_printf(txt_buf, "#FF8000 Warning:# %s image failed to flash!\n", desc);
	else
	{
		s_printf(txt_buf, "#C7EA46 Success:# %s image flashed!\n", desc);
		f_unlink(path);
	}

	free(file_buf);
	free(buf);
}

static lv_res_t _action_flash_android_data(lv_obj_t * btns, const char * txt)
{
	int btn_idx = lv_btnm_get_pressed(btns);
	bool boot_recovery = false;

	// Delete parent mbox.
	nyx_mbox_action(btns, txt);

	if (btn_idx)
		return LV_RES_INV;

	// Flash Android components.
	gpt_t *gpt = zalloc(sizeof(gpt_t));
	char *txt_buf = malloc(SZ_4K);

	lv_obj_t *dark_bg = lv_obj_create(lv_scr_act(), NULL);
	lv_obj_set_style(dark_bg, &mbox_darken);
	lv_obj_set_size(dark_bg, LV_HOR_RES, LV_VER_RES);

	static const char *mbox_btn_map[] = { "\251", "\222OK", "\251", "" };
	static const char *mbox_btn_map2[] = { "\222Continue", "\222No", "" };
	lv_obj_t *mbox = lv_mbox_create(dark_bg, NULL);
	lv_mbox_set_recolor_text(mbox, true);
	lv_obj_set_width(mbox, LV_HOR_RES / 9 * 6);

	lv_mbox_set_text(mbox, "#FF8000 Android Flasher#");

	lv_obj_t *lbl_status = lv_label_create(mbox, NULL);
	lv_label_set_recolor(lbl_status, true);
	lv_label_set_text(lbl_status, "#C7EA46 Status:# Searching for files and partitions...");

	lv_obj_align(mbox, NULL, LV_ALIGN_CENTER, 0, 0);
	lv_obj_set_top(mbox, true);

	manual_system_maintenance(true);

	_mount_install_drives();

	// Read main GPT.
	sdmmc_storage_read(part_info.storage, 1, sizeof(gpt_t) >> 9, gpt);

	// Validate GPT header.
	if (memcmp(&gpt->header.signature, "EFI PART", 8) || gpt->header.num_part_ents > 128)
	{
		lv_label_set_text(lbl_status, "#FFDD00 Error:# No Android GPT was found!");
		goto error;
	}

	// Flash everything that's found.
	txt_buf[0] = 0;
	_flash_android_image(gpt, txt_buf, "Kernel",   "boot",     "LNX", "boot.img",       "boot.img");
	_flash_android_image(gpt, txt_buf, "Recovery", "recovery", "SOS", "recovery.img",   "twrp.img");
	_flash_android_image(gpt, txt_buf, "DTB",      "dtb",      "DTB", "nx-plat.dtimg",  "tegra210-icosa.dtb");
	lv_label_set_text(lbl_status, txt_buf);

	// Check if Recovery is flashed unconditionally.
	const gpt_entry_t *rec_part = _find_android_part(gpt, "recovery", "SOS", android_slot);
	if (rec_part)
	{
		u8 *rec = zalloc(SD_BLOCKSIZE);
		sdmmc_storage_read(part_info.storage, rec_part->lba_start, 1, rec);
		boot_recovery = !memcmp(rec, "ANDROID", 7);
		free(rec);
	}

error:
	if (boot_recovery)
	{
		// If a Recovery partition was found, ask user if rebooting into it is wanted.
		strcat(txt_buf,"\nDo you want to reboot into Recovery\nto finish Android installation?");
		lv_label_set_text(lbl_status, txt_buf);
		lv_mbox_add_btns(mbox, mbox_btn_map2, _action_reboot_recovery);
	}
	else
		lv_mbox_add_btns(mbox, mbox_btn_map, nyx_mbox_action);

	lv_obj_align(mbox, NULL, LV_ALIGN_CENTER, 0, 0);

	free(txt_buf);
	free(gpt);

	_unmount_install_drives();

	return LV_RES_INV;
}

static void _create_mbox_flash_android()
{
	lv_obj_t *dark_bg = lv_obj_create(lv_scr_act(), NULL);
	lv_obj_set_style(dark_bg, &mbox_darken);
	lv_obj_set_size(dark_bg, LV_HOR_RES, LV_VER_RES);

	static const char *mbox_btn_map[] = { "\222Continue", "\222Cancel", "" };
	lv_obj_t *mbox = lv_mbox_create(dark_bg, NULL);
	lv_mbox_set_recolor_text(mbox, true);
	lv_obj_set_width(mbox, LV_HOR_RES / 9 * 6);

	lv_mbox_set_text(mbox, "#FF8000 Android Flasher#");

	lv_obj_t *lbl_status = lv_label_create(mbox, NULL);
	lv_label_set_recolor(lbl_status, true);
	lv_label_set_text(lbl_status,
		"This will flash #C7EA46 Kernel#, #C7EA46 DTB# and #C7EA46 Recovery# if found.\n"
		"These will be deleted after a successful flash.\n"
		"Do you want to continue?");

	lv_mbox_add_btns(mbox, mbox_btn_map, _action_flash_android_data);
	lv_obj_align(mbox, NULL, LV_ALIGN_CENTER, 0, 0);
	lv_obj_set_top(mbox, true);
}

static lv_res_t _action_flash_android_slot(lv_obj_t *btns, const char *txt)
{
	int btn_idx = lv_btnm_get_pressed(btns);

	nyx_mbox_action(btns, txt);

	if (btn_idx < 2)
	{
		android_slot = btn_idx + 1;
		_create_mbox_flash_android();
	}

	return LV_RES_INV;
}

static lv_res_t _action_flash_android(lv_obj_t *btn)
{
	static const char *mbox_btn_map[] = { "\222First", "\222Second", "\222Cancel", "" };

	// Check if Android is installed twice.
	gpt_t *gpt = emu_read_gpt(part_info.drive);
	const bool is_double = gpt && _find_android_part(gpt, "boot", "LNX", 1) && _find_android_part(gpt, "boot", "LNX", 2);
	free(gpt);

	android_slot = 1;
	if (is_double)
		emu_create_mbox("#FF8000 Android Flasher#\n\nFound two sets of Android partitions.\nPlease select the one to use.", LV_HOR_RES / 9 * 6, mbox_btn_map, _action_flash_android_slot);
	else
		_create_mbox_flash_android();

	return LV_RES_OK;
}

static lv_res_t _action_part_manager_flash_options0(lv_obj_t *btns, const char *txt)
{
	switch (lv_btnm_get_pressed(btns))
	{
	case 0:
		_action_ums();
		break;
	case 1:
		_action_check_flash_linux(NULL);
		break;
	case 2:
		_action_flash_android(NULL);
		break;
	case 3:
		nyx_mbox_action(btns, txt);
		return LV_RES_INV;
	}

	return LV_RES_OK;
}

static lv_res_t _action_part_manager_flash_options1(lv_obj_t *btns, const char *txt)
{
	switch (lv_btnm_get_pressed(btns))
	{
	case 0:
		_action_ums();
		break;
	case 1:
		nyx_mbox_action(btns, txt);
		_action_check_flash_linux(NULL);
		return LV_RES_INV;
	case 2:
		nyx_mbox_action(btns, txt);
		return LV_RES_INV;
	}

	return LV_RES_OK;
}

static lv_res_t _action_part_manager_flash_options2(lv_obj_t *btns, const char *txt)
{
	switch (lv_btnm_get_pressed(btns))
	{
	case 0:
		_action_ums();
		break;
	case 1:
		nyx_mbox_action(btns, txt);
		_action_flash_android(NULL);
		return LV_RES_INV;
	case 2:
		nyx_mbox_action(btns, txt);
		return LV_RES_INV;
	}

	return LV_RES_OK;
}

static int _backup_and_restore_files(bool backup, lv_obj_t **labels)
{
	const char *src_drv = backup ? _get_drive_path() : "ram:";
	const char *dst_drv = backup ? "ram:" : _get_drive_path();

	int res = 0;
	u32 total_size = 0;
	u32 total_files = 0;
	char *path = malloc(0x1000);
	path[0] = 0; // Set default as root folder.

	// These don't have to be there, if hekate was started from another drive.
	f_chdrive(src_drv);
	const bool backup_pld = !part_info.backup_possible && f_stat("payload.bin", NULL) != FR_NO_FILE;
	const bool copy_files = part_info.backup_possible || f_stat("bootloader", NULL) != FR_NO_FILE;

	if (!part_info.backup_possible && copy_files)
	{
		// Change path to hekate/Nyx.
		strcpy(path, "bootloader");

		// Create hekate/Nyx/MWS folders in destination drive.
		f_chdrive(dst_drv);
		f_mkdir("bootloader");
	}

	// Copy all or hekate/Nyx files.
	if (copy_files)
		res = _stat_and_copy_files(src_drv, dst_drv, path, &total_files, &total_size, labels);

	// If incomplete backup mode, copy payload.bin also.
	if (!res && backup_pld)
	{
		strcpy(path, "payload.bin");
		res = _copy_file(src_drv, dst_drv, path);
	}

	free(path);

	return res;
}

static void _set_flash_button(lv_obj_t *btn, bool enable)
{
	lv_obj_set_click(btn, enable);
	lv_btn_set_state(btn, enable ? LV_BTN_STATE_REL : LV_BTN_STATE_INA);
}

static int _create_fat(bool restore, lv_obj_t *lbl_status, lv_obj_t **lbl_paths)
{
	const bool emmc = part_info.drive == DRIVE_EMMC;

	lv_label_set_text(lbl_status, "#00DDFF Status:# Formatting FAT32 partition...");
	manual_system_maintenance(true);

	// If hekate was started from another drive, don't let this one become the boot storage. eMMC is searched before SD.
	const bool no_boot_storage = emmc && boot_storage_get_drive() != DRIVE_EMMC;

	sfd_init(part_info.storage, part_info.fat_start, part_info.size[PART_FAT] << 11);
	int mkfs_error = sfd_format(emmc ? "SWITCH EMMC" : "SWITCH SD", true, no_boot_storage);
	sfd_end();

	if (mkfs_error)
	{
		char *txt_buf = malloc(SZ_4K);
		s_printf(txt_buf, "#FFDD00 Error:# Failed to format disk (%d)!", mkfs_error);
		if (!emmc && restore)
			strcat(txt_buf, "\n\nRemove the SD card and check that is OK.\nIf not, format it, reinsert it and\npress #FF8000 POWER#!");
		lv_label_set_text(lbl_status, txt_buf);
		lv_label_set_text(lbl_paths[0], " ");
		manual_system_maintenance(true);
		free(txt_buf);

		if (emmc || !restore)
			return 1;

		sd_end();

		while (!(btn_wait() & BTN_POWER))
			;
	}

	if (emu_drive_mount(part_info.drive))
	{
		lv_label_set_text(lbl_status, "#FFDD00 Error:# Failed to mount FAT32 partition!");
		return 1;
	}

	if (restore)
	{
		lv_label_set_text(lbl_status, "#00DDFF Status:# Restoring files...");
		manual_system_maintenance(true);

		// Restore backed up files. If it fails, try again once more.
		if (_backup_and_restore_files(false, lbl_paths) && _backup_and_restore_files(false, lbl_paths))
		{
			lv_label_set_text(lbl_status, "#FFDD00 Error:# Failed to restore files!");
			return 1;
		}
	}

	if (mkfs_error)
		lv_label_set_text(lbl_status, "#00DDFF Status:# Restored files but the operation failed!");

	return mkfs_error;
}

static int _format_hos_user()
{
	// Set size for FatFS. Align down to cluster size.
	u32 user_sectors = ALIGN_DOWN(part_info.size[PART_HOS] << 11, 0x20);
	disk_set_info(DRIVE_EMU, SET_SECTOR_COUNT, &user_sectors);

	// BIS keys are already in place.
	emmc_part_t user_part = { 0 };
	user_part.lba_start = part_info.user_start;
	user_part.lba_end   = part_info.user_start + (part_info.size[PART_HOS] << 11) - 1;
	strcpy(user_part.name, "USER");
	nx_emmc_bis_init(&user_part, true, &emmc_storage, 0);

	// Format USER partition as FAT32 with 16KB cluster and PRF2SAFE.
	u8 *buf = malloc(SZ_4M);
	int res = f_mkfs("emu:", FM_FAT32 | FM_SFD | FM_PRF2, 16384, buf, SZ_4M);
	free(buf);

	nx_emmc_bis_end();

	return res;
}

static lv_res_t _create_mbox_start_partitioning()
{
	lv_obj_t *dark_bg = lv_obj_create(lv_scr_act(), NULL);
	lv_obj_set_style(dark_bg, &mbox_darken);
	lv_obj_set_size(dark_bg, LV_HOR_RES, LV_VER_RES);

	static const char *mbox_btn_map[] =  { "\251", "\222OK", "\251", "" };
	static const char *mbox_btn_map1[] = { "\222UMS", "\222Flash Linux", "\222Flash Android", "\221OK", "" };
	static const char *mbox_btn_map2[] = { "\222UMS", "\222Flash Linux", "\221OK", "" };
	static const char *mbox_btn_map3[] = { "\222UMS", "\222Flash Android", "\221OK", "" };
	lv_obj_t *mbox = lv_mbox_create(dark_bg, NULL);
	lv_mbox_set_recolor_text(mbox, true);
	lv_obj_set_width(mbox, LV_HOR_RES / 9 * 6);

	bool buttons_set = false;

	char *txt_buf = malloc(SZ_4K);
	s_printf(txt_buf, "#FF8000 %s Partition Manager#", emu_drive_name(part_info.drive));
	const u32 title_len = strlen(txt_buf);
	lv_mbox_set_text(mbox, txt_buf);
	lv_obj_align(mbox, NULL, LV_ALIGN_CENTER, 0, 0);
	lv_obj_set_top(mbox, true);

	for (u32 seconds = 5; seconds; seconds--)
	{
		s_printf(txt_buf + title_len, "\n\nSafety wait ends in %d seconds...", seconds);
		lv_mbox_set_text(mbox, txt_buf);
		manual_system_maintenance(true);
		msleep(1000);
	}

	strcpy(txt_buf + title_len,
		"\n\n#FFDD00 Warning: Do you really want to continue?!#\n\n"
		"Press #FF8000 POWER# to Continue.\nPress #FF8000 VOL# to abort.");
	lv_mbox_set_text(mbox, txt_buf);
	lv_obj_align(mbox, NULL, LV_ALIGN_CENTER, 0, 0);
	manual_system_maintenance(true);

	const bool confirmed = btn_wait() & BTN_POWER;

	// Start partitioning.
	txt_buf[title_len] = 0;
	lv_mbox_set_text(mbox, txt_buf);
	lv_obj_align(mbox, NULL, LV_ALIGN_CENTER, 0, 0);
	manual_system_maintenance(true);
	free(txt_buf);

	if (!confirmed)
		goto exit;

	lv_obj_t *lbl_status = lv_label_create(mbox, NULL);
	lv_label_set_recolor(lbl_status, true);

	lv_obj_t *lbl_paths[2];

	// Create backup/restore paths labels.
	for (u32 i = 0; i < 2; i++)
	{
		lbl_paths[i] = lv_label_create(mbox, NULL);
		lv_label_set_text(lbl_paths[i], i ? " " : "Please wait...");
		lv_label_set_long_mode(lbl_paths[i], LV_LABEL_LONG_DOT);
		lv_cont_set_fit(lbl_paths[i], false, true);
		lv_obj_set_width(lbl_paths[i], (LV_HOR_RES / 9 * 6) - LV_DPI / 2);
		lv_label_set_align(lbl_paths[i], LV_LABEL_ALIGN_CENTER);
	}

	const bool restore     = part_info.size[PART_FAT] && !part_info.skip_backup;
	const bool resize_user = part_info.size[PART_HOS] && part_info.size[PART_HOS] != part_info.user_mb;
	FATFS *ram_fs = zalloc(sizeof(FATFS));

	// BIS keys are needed for formatting USER. Get them first, so nothing was changed yet if that fails.
	if (resize_user)
	{
		lv_label_set_text(lbl_status, "#00DDFF Status:# Generating BIS keys...");
		lv_obj_align(mbox, NULL, LV_ALIGN_CENTER, 0, 0);
		manual_system_maintenance(true);

		// The boot storage has the needed TSEC firmware.
		if (boot_storage_mount() || emmc_initialize(false) || !emummc_raw_derive_bis_keys())
		{
			lv_label_set_text(lbl_status, "#FFDD00 Error:# BIS keys are needed for formatting HOS USER!\nNothing was changed.");
			goto error;
		}
	}

	// It can be on the drive that gets partitioned.
	boot_storage_unmount();

	if (part_info.drive == DRIVE_SD ? (sd_mount() && !sd_get_card_initialized()) : emmc_initialize(false))
	{
		lv_label_set_text(lbl_status, "#FFDD00 Error:# Failed to init the drive!");
		goto error;
	}

	// Read current MBR.
	sdmmc_storage_read(part_info.storage, 0, 1, &part_info.mbr_old);

	if (restore)
	{
		lv_label_set_text(lbl_status, "#00DDFF Status:# Initializing Ramdisk...");
		lv_obj_align(mbox, NULL, LV_ALIGN_CENTER, 0, 0);
		manual_system_maintenance(true);

		// Initialize RAM disk.
		if (ram_disk_init(ram_fs, RAM_DISK_SZ))
		{
			lv_label_set_text(lbl_status, "#FFDD00 Error:# Failed to initialize Ramdisk!");
			goto error;
		}

		lv_label_set_text(lbl_status, "#00DDFF Status:# Backing up files...");
		manual_system_maintenance(true);

		// Do full or hekate/Nyx backup.
		if (emu_drive_mount(part_info.drive) || _backup_and_restore_files(true, lbl_paths))
		{
			if (part_info.backup_possible)
				lv_label_set_text(lbl_status, "#FFDD00 Error:# Failed to back up files!");
			else
				lv_label_set_text(lbl_status, "#FFDD00 Error:# Failed to back up files!\nBootloader folder exceeds 1.2GB or corrupt!");

			goto error;
		}
	}

	// Unmount it, but keep it running.
	sd_unmount();
	emmc_unmount();

	lv_label_set_text(lbl_status, "#00DDFF Status:# Flashing partition table...");
	lv_label_set_text(lbl_paths[0], "Please wait...");
	lv_label_set_text(lbl_paths[1], " ");
	manual_system_maintenance(true);

	// Prepare MBR and GPT header and partition entries and flash them.
	if (_prepare_and_flash_mbr_gpt())
	{
		lv_label_set_text(lbl_status, "#FFDD00 Error:# Failed to write the partition table!");
		goto error;
	}

	if (part_info.size[PART_FAT] && _create_fat(restore, lbl_status, lbl_paths))
		goto error;

	lv_label_set_text(lbl_paths[0], "Please wait...");
	lv_label_set_text(lbl_paths[1], " ");

	if (part_info.size[PART_EMUSD])
	{
		lv_label_set_text(lbl_status, "#00DDFF Status:# Formatting emuSD partition...");
		manual_system_maintenance(true);

		emu_part_t emusd_parts[EMU_PARTS_MAX] = { 0 };
		emusd_type.find_parts(emusd_parts, part_info.drive);

		int res = !emusd_parts[0].size;
		if (part_info.drive == DRIVE_EMMC)
			res = res || emmc_initialize(false);
		for (u32 i = 0; i < EMU_PARTS_MAX && emusd_parts[i].size && !res; i++)
			res = format_emusd_raw(&emusd_parts[i], part_info.drive);

		if (res)
		{
			lv_label_set_text(lbl_status, "#FFDD00 Error:# Failed to format emuSD partition!");
			goto error;
		}
	}

	if (resize_user)
	{
		lv_label_set_text(lbl_status, "#00DDFF Status:# Formatting HOS USER partition...");
		manual_system_maintenance(true);

		if (emmc_initialize(false) || _format_hos_user())
		{
			lv_label_set_text(lbl_status, "#FFDD00 Error:# Failed to format HOS USER partition!");
			goto error;
		}
	}

	// Enable/Disable buttons depending on partition layout.
	const bool has_l4t     = part_info.size[PART_L4T] != 0;
	const bool has_android = part_info.size[PART_ANDROID] != 0;
	_set_flash_button(btn_flash_l4t,     has_l4t);
	_set_flash_button(btn_flash_android, has_android);

	lv_label_set_text(lbl_status, "#00DDFF Status:# Done!");
	manual_system_maintenance(true);

	// Set buttons depending on what user chose to create.
	if (has_l4t && has_android)
		lv_mbox_add_btns(mbox, mbox_btn_map1, _action_part_manager_flash_options0);
	else if (has_l4t)
		lv_mbox_add_btns(mbox, mbox_btn_map2, _action_part_manager_flash_options1);
	else if (has_android)
		lv_mbox_add_btns(mbox, mbox_btn_map3, _action_part_manager_flash_options2);

	buttons_set = has_l4t || has_android;

error:
	if (resize_user)
		hos_bis_keys_clear();

	f_unmount("ram:");
	free(ram_fs);

	boot_storage_unmount();
	sd_unmount();
	emmc_end();

	lv_obj_del(lbl_paths[0]);
	lv_obj_del(lbl_paths[1]);

	// Disable partitioning button.
	if (part_info.partition_button)
		lv_btn_set_state(part_info.partition_button, LV_BTN_STATE_INA);

exit:
	if (!buttons_set)
		lv_mbox_add_btns(mbox, mbox_btn_map, nyx_mbox_action);
	lv_obj_align(mbox, NULL, LV_ALIGN_CENTER, 0, 0);
	lv_obj_set_top(mbox, true);

	return LV_RES_OK;
}

static lv_res_t _create_mbox_partitioning_option0(lv_obj_t *btns, const char *txt)
{
	int btn_idx = lv_btnm_get_pressed(btns);

	if (!btn_idx)
	{
		_action_ums();
		return LV_RES_OK;
	}

	nyx_mbox_action(btns, txt);

	if (btn_idx == 1)
		_create_mbox_start_partitioning();

	return LV_RES_INV;
}

static lv_res_t _create_mbox_partitioning_option1(lv_obj_t *btns, const char *txt)
{
	int btn_idx = lv_btnm_get_pressed(btns);

	nyx_mbox_action(btns, txt);

	if (!btn_idx)
		_create_mbox_start_partitioning();

	return LV_RES_INV;
}

static lv_res_t _create_mbox_partitioning_warn()
{
	static const char *mbox_btn_map[] = { "\222UMS", "\222Start", "\222Cancel", "" };
	static const char *mbox_btn_map2[] = { "\222Start", "\222Cancel", "" };

	const bool emmc = part_info.drive == DRIVE_EMMC;
	const bool keep_files = part_info.size[PART_FAT] && part_info.backup_possible;
	const u8   boot_drive = boot_storage_get_drive();

	char *txt_buf = malloc(SZ_4K);
	s_printf(txt_buf, "#FF8000 Partition Manager#\n\n#FFDD00 Warning: This will partition the %s!#\n\n", emmc ? "eMMC" : "SD Card");

	if (keep_files)
		strcat(txt_buf, "#C7EA46 Your files will be backed up and restored!#\n");
	else if (!part_info.skip_backup)
		strcat(txt_buf, "#FFDD00 Your files will be wiped!#\n#FFDD00 Use USB UMS to copy them over!#\n");

	strcat(txt_buf, part_info.size[PART_HOS] ? "#FFDD00 Any other partition will be wiped, except for HOS!#" : "#FFDD00 Any other partition will be wiped!#");

	if (part_info.user_mb && !part_info.size[PART_HOS])
		strcat(txt_buf,
			"\n\n#FF3C28 HOS will be removed from eMMC! That includes PRODINFO,#\n"
			"#FF3C28 which only exists for this console!#\n"
			"#FF3C28 Never do that without a full backup of eMMC!#");
	else if (part_info.size[PART_HOS] != part_info.user_mb)
		strcat(txt_buf, "\n\n#FF8000 HOS USER will be formatted! Games and saves will be lost!#");

	if (emmc && boot_drive == DRIVE_EMMC && !part_info.size[PART_FAT])
		strcat(txt_buf, "\n\n#FF8000 This also removes the boot drive of hekate!#");

	if (keep_files || part_info.skip_backup)
		emu_create_mbox(txt_buf, LV_HOR_RES / 9 * 6, mbox_btn_map2, _create_mbox_partitioning_option1);
	else
		emu_create_mbox(txt_buf, LV_HOR_RES / 9 * 6, mbox_btn_map, _create_mbox_partitioning_option0);

	free(txt_buf);

	return LV_RES_OK;
}

static lv_res_t _create_mbox_partitioning_android(lv_obj_t *btns, const char *txt)
{
	part_info.and_dynamic = lv_btnm_get_pressed(btns);

	nyx_mbox_action(btns, txt);

	_create_mbox_partitioning_warn();

	return LV_RES_INV;
}

static lv_res_t _create_mbox_partitioning_andr_part()
{
	lv_obj_t *dark_bg = lv_obj_create(lv_scr_act(), NULL);
	lv_obj_set_style(dark_bg, &mbox_darken);
	lv_obj_set_size(dark_bg, LV_HOR_RES, LV_VER_RES);

	static const char *mbox_btn_map[] = { "\222Legacy", "\222Dynamic", "" };
	lv_obj_t * mbox = lv_mbox_create(dark_bg, NULL);
	lv_mbox_set_recolor_text(mbox, true);

	lv_obj_set_width(mbox, LV_HOR_RES / 10 * 5);
	lv_mbox_set_text(mbox, "#FF8000 Android Partitioning#");

	lv_obj_t *lbl_status = lv_label_create(mbox, NULL);
	lv_label_set_recolor(lbl_status, true);

	lv_label_set_text(lbl_status,
		"Please select a partition scheme:\n\n"
		"#C7EA46 Dynamic:# Android 13+ (Preferred)\n"
		"#C7EA46 Legacy:# Android 11\n");

	lv_mbox_add_btns(mbox, mbox_btn_map, _create_mbox_partitioning_android);
	lv_obj_align(mbox, NULL, LV_ALIGN_CENTER, 0, 0);
	lv_obj_set_top(mbox, true);

	return LV_RES_OK;
}

static lv_res_t _create_mbox_partitioning_next(lv_obj_t *btn) {
	if (part_info.size[PART_ANDROID])
		return _create_mbox_partitioning_andr_part();
	else
		return _create_mbox_partitioning_warn();
}

static lv_res_t _mbox_check_files_total_size_option(lv_obj_t *btns, const char *txt)
{
	// If "don't backup" button was pressed, disable backup/restore of files.
	if (!lv_btnm_get_pressed(btns))
		part_info.backup_possible = false;

	nyx_mbox_action(btns, txt);

	return LV_RES_INV;
}

// Gets the sizes in MB of the current partitions and a list of them.
static bool _get_current_layout(u32 *sizes, char *txt_buf)
{
	mbr_t *mbr = zalloc(sizeof(mbr_t));
	gpt_t *gpt = zalloc(sizeof(gpt_t));

	memset(sizes, 0, sizeof(u32) * PART_TYPES);
	txt_buf[0] = 0;

	sdmmc_storage_read(part_info.storage, 0, 1, mbr);
	sdmmc_storage_read(part_info.storage, 1, sizeof(gpt_t) >> 9, gpt);

	const bool has_gpt = mbr_has_gpt(mbr) && !memcmp(&gpt->header.signature, "EFI PART", 8);

	if (has_gpt)
	{
		const s32 last_hos_part = _has_hos(gpt) ? HOS_PARTS_NUM - 1 : -1;

		for (u32 i = 0; i < MIN(gpt->header.num_part_ents, 128); i++)
		{
			const gpt_entry_t *entry = &gpt->entries[i];
			const u32 size = entry->lba_end - entry->lba_start + 1;
			char name[37];
			gpt_get_name(name, entry);

			u32 type = PART_ANDROID;
			if ((s32)i <= last_hos_part)
				type = PART_HOS;
			else if (!memcmp(name, "emummc", 6))
				type = PART_EMUMMC;
			else if (!memcmp(name, "emusd", 5))
				type = PART_EMUSD;
			else if (!strcmp(name, "l4t"))
				type = PART_L4T;
			else if (!memcmp(entry->type_guid, basic_part_guid, 16))
				type = PART_FAT;

			sizes[type] += size >> 11;
			s_printf(txt_buf + strlen(txt_buf), "Part. %02d - Name: %s\n           Start: %08x, Size: %08x\n", i, name, (u32)entry->lba_start, size);
		}
	}
	else
	{
		for (u32 i = 0; i < 4; i++)
		{
			const mbr_part_t *part = &mbr->partitions[i];

			sizes[part->type == 0xE0 ? PART_EMUMMC : part->type == 0x83 ? PART_L4T : !i ? PART_FAT : PART_FREE] += part->size_sct >> 11;
			s_printf(txt_buf + strlen(txt_buf), "Part. %d - Type: %02x, Start: %08x, Size: %08x\n", i, part->type, part->start_sct, part->size_sct);
		}
	}

	// The rest is not used.
	const u32 total = part_info.storage->sec_cnt >> 11;
	sizes[PART_FREE] = 0;
	u32 used = 0;
	for (u32 i = 0; i < PART_FREE; i++)
		used += sizes[i];
	sizes[PART_FREE] = used < total ? total - used : 0;

	free(mbr);
	free(gpt);

	return has_gpt;
}

static void _create_mbox_check_files_total_size()
{
	const bool emmc = part_info.drive == DRIVE_EMMC;
	const char *drive_name = emmc ? "eMMC" : "SD card";

	char *txt_buf = malloc(SZ_16K);
	char *parts_list = malloc(SZ_16K);
	u32 sizes[PART_TYPES];

	static const char *mbox_btn_map[] = { "\251", "\222OK", "\251", "" };
	static const char *mbox_btn_map2[] = { "\222Don't Backup", "\222OK", "" };

	s_printf(txt_buf, "Analyzing %s usage. This might take a while...", drive_name);
	lv_obj_t *mbox = emu_create_mbox(txt_buf, LV_HOR_RES / 9 * 6, NULL, NULL);
	manual_system_maintenance(true);

	const bool has_gpt = _get_current_layout(sizes, parts_list);

	// Check total size of files.
	u32 total_files = 0;
	u32 total_size = 0;
	char *path = malloc(0x1000);
	path[0] = 0;
	int res = _stat_and_copy_files(_get_drive_path(), NULL, path, &total_files, &total_size, NULL);
	free(path);

	// There's nothing to back up without a FAT partition.
	part_info.skip_backup = res == FR_NO_FILESYSTEM || res == FR_NOT_ENABLED;

	// Not more than 1.2GB.
	part_info.backup_possible = !res && !(total_size > (RAM_DISK_SZ - SZ_16M)); // Account for alignment.

	// They must also fit into the new partition.
	if (!part_info.skip_backup && total_size > SZ_512M)
		part_info.fat_min_mb = 2048;

	const char *other_parts = emmc ? "#FFDD00 Any other partition will be wiped, except for HOS!#" : "#FFDD00 Any other partitions will be wiped!#";
	if (part_info.backup_possible)
		s_printf(txt_buf,
			"#96FF00 The %s files will be backed up automatically!#\n%s\n"
			"#00DDFF Total files:# %d, #00DDFF Total size:# %d MiB",
			drive_name, other_parts, total_files, total_size >> 20);
	else if (part_info.skip_backup)
		s_printf(txt_buf, "#96FF00 There are no %s files to back up!#\n%s", drive_name, other_parts);
	else
		s_printf(txt_buf,
			"#FFDD00 The %s files cannot be backed up automatically!#\n%s\n\n"
			"You will be asked to back up your files later via UMS.",
			drive_name, other_parts);
	lv_mbox_set_text(mbox, txt_buf);

	// Create container to keep content inside.
	lv_obj_t *h1 = lv_cont_create(mbox, NULL);
	lv_cont_set_fit(h1, false, true);
	lv_cont_set_style(h1, &lv_style_transp_tight);
	lv_obj_set_width(h1, lv_obj_get_width(mbox) - LV_DPI * 3);

	lv_obj_t *lbl_part = lv_label_create(h1, NULL);
	lv_label_set_recolor(lbl_part, true);
	s_printf(txt_buf, "#00DDFF Current %s partition layout:#", has_gpt ? "GPT" : "MBR");
	lv_label_set_text(lbl_part, txt_buf);

	lv_obj_t *bars[PART_TYPES], *seps[PART_TYPES];
	_create_layout_bar(h1, lbl_part, sizes, bars, seps, LV_DPI / 3);

	// Print partition table info.
	lv_obj_t *ta_table = lv_ta_create(h1, NULL);
	lv_ta_set_cursor_type(ta_table, LV_CURSOR_NONE);
	lv_ta_set_text_align(ta_table, LV_LABEL_ALIGN_LEFT);
	lv_ta_set_sb_mode(ta_table, LV_SB_MODE_AUTO);
	lv_ta_set_style(ta_table, LV_TA_STYLE_BG, &monospace_text);
	lv_obj_set_size(ta_table, lv_obj_get_width(h1), lv_obj_get_width(h1) * 2 / 7);
	lv_ta_set_text(ta_table, parts_list);
	lv_obj_align(ta_table, h1, LV_ALIGN_IN_TOP_MID, 0, LV_DPI);

	if (!part_info.backup_possible)
		lv_mbox_add_btns(mbox, mbox_btn_map, nyx_mbox_action);
	else
		lv_mbox_add_btns(mbox, mbox_btn_map2, _mbox_check_files_total_size_option);

	lv_obj_align(mbox, NULL, LV_ALIGN_CENTER, 0, 0);

	free(parts_list);
	free(txt_buf);
}

static lv_res_t _action_fix_mbr_gpt(lv_obj_t *btn)
{
	lv_obj_t *dark_bg = lv_obj_create(lv_scr_act(), NULL);
	lv_obj_set_style(dark_bg, &mbox_darken);
	lv_obj_set_size(dark_bg, LV_HOR_RES, LV_VER_RES);

	static const char *mbox_btn_map[] = { "\251", "\222OK", "\251", "" };
	lv_obj_t * mbox = lv_mbox_create(dark_bg, NULL);
	lv_mbox_set_recolor_text(mbox, true);

	lv_obj_set_width(mbox, LV_HOR_RES / 9 * 6);
	lv_mbox_set_text(mbox, "#FF8000 Fix Hybrid MBR#");

	lv_obj_t *lbl_status = lv_label_create(mbox, NULL);
	lv_label_set_recolor(lbl_status, true);

	mbr_t mbr[2] = { 0 };
	gpt_t *gpt = zalloc(sizeof(gpt_t));
	gpt_header_t gpt_hdr_backup = { 0 };

	bool has_mbr_attributes   = false;
	bool hybrid_mbr_changed   = false;
	bool gpt_partition_exists = false;
	int  gpt_oob_empty_part_no = 0;
	int  gpt_emummc_migrate_no = 0;

	// Try to init sd card. No need for valid MBR.
	if (sd_mount() && !sd_get_card_initialized())
	{
		lv_label_set_text(lbl_status, "#FFDD00 Failed to init SD!#");
		goto out;
	}

	sdmmc_storage_read(&sd_storage, 0, 1, &mbr[0]);
	sdmmc_storage_read(&sd_storage, 1, sizeof(gpt_t) >> 9, gpt);

	memcpy(&mbr[1], &mbr[0], sizeof(mbr_t));

	sd_unmount();

	// Check for secret MBR attributes.
	if (gpt->entries[0].part_guid[7])
		has_mbr_attributes = true;

	// Check if there's a GPT Protective partition.
	for (u32 i = 0; i < 4; i++)
	{
		if (mbr[0].partitions[i].type == 0xEE)
			gpt_partition_exists = true;
	}

	// Check if GPT is valid.
	if (!gpt_partition_exists || memcmp(&gpt->header.signature, "EFI PART", 8) || gpt->header.num_part_ents > 128)
	{
		lv_label_set_text(lbl_status, "#FFDD00 Warning:# No valid GPT was found!");

		gpt_partition_exists = false;

		if (has_mbr_attributes)
			goto check_changes;
		else
			goto out;
	}

	sdmmc_storage_read(&sd_storage, gpt->header.alt_lba, 1, &gpt_hdr_backup);

	// Parse GPT.
	LIST_INIT(gpt_parsed);
	for (u32 i = 0; i < gpt->header.num_part_ents; i++)
	{
		// Check if partition is out of bounds or empty.
		if ( gpt->entries[i].lba_start <   gpt->header.first_use_lba ||
			 gpt->entries[i].lba_start >=  gpt->entries[i].lba_end   ||
			!gpt->entries[i].lba_end)
		{
			gpt_oob_empty_part_no++;
			continue;
		}

		emmc_part_t *part = (emmc_part_t *)zalloc(sizeof(emmc_part_t));

		part->index = i;
		part->lba_start = gpt->entries[i].lba_start;
		part->lba_end = gpt->entries[i].lba_end;

		// ASCII conversion. Copy only the LSByte of the UTF-16LE name.
		for (u32 j = 0; j < 36; j++)
			part->name[j] = gpt->entries[i].name[j];
		part->name[35] = 0;

		list_append(&gpt_parsed, &part->link);
	}

	// Set FAT and emuMMC partitions.
	u32 mbr_idx = 1;
	bool found_hos_data = false;
	u32 emummc_mbr_part_idx[2] = {0};
	LIST_FOREACH_ENTRY(emmc_part_t, part, &gpt_parsed, link)
	{
		// FatFS simple GPT found a fat partition, set it.
		if (sd_fs.part_type && part->lba_start == sd_fs.volbase)
		{
			mbr[1].partitions[0].type = sd_fs.fs_type == FS_EXFAT ? 0x7 : 0xC;
			mbr[1].partitions[0].start_sct = part->lba_start;
			mbr[1].partitions[0].size_sct  = part->lba_end - part->lba_start + 1;
		}

		// FatFS simple GPT didn't find a fat partition.
		if (!sd_fs.part_type && !found_hos_data && !strcmp(part->name, "hos_data"))
		{
			mbr[1].partitions[0].type = 0xC;
			mbr[1].partitions[0].start_sct = part->lba_start;
			mbr[1].partitions[0].size_sct  = part->lba_end - part->lba_start + 1;
			found_hos_data = true;
		}

		// Set up to max 2 emuMMC partitions.
		if (!strcmp(part->name, "emummc") || !strcmp(part->name, "emummc2"))
		{
			mbr[1].partitions[mbr_idx].type = 0xE0;
			mbr[1].partitions[mbr_idx].start_sct = part->lba_start;
			mbr[1].partitions[mbr_idx].size_sct  = part->lba_end - part->lba_start + 1;
			if (!strcmp(part->name, "emummc"))
				emummc_mbr_part_idx[0] = mbr_idx;
			else
				emummc_mbr_part_idx[1] = mbr_idx;
			mbr_idx++;
		}

		// Total reached last slot.
		if (mbr_idx >= 3)
			break;
	}

	emmc_gpt_free(&gpt_parsed);

	// Set GPT protective partition.
	mbr[1].partitions[mbr_idx].type = 0xEE;
	mbr[1].partitions[mbr_idx].start_sct = 1;
	mbr[1].partitions[mbr_idx].size_sct = sd_storage.sec_cnt - 1;

	// Check for differences.
	for (u32 i = 1; i < 4; i++)
	{
		if ((mbr[0].partitions[i].type      != mbr[1].partitions[i].type)      ||
			(mbr[0].partitions[i].start_sct != mbr[1].partitions[i].start_sct) ||
			(mbr[0].partitions[i].size_sct  != mbr[1].partitions[i].size_sct))
		{
			// Check if original MBR already has an emuMMC and use it as source of truth.
			if (mbr[0].partitions[i].type == 0xE0)
			{
				memcpy(&mbr[1].partitions[i], &mbr[0].partitions[i], sizeof(mbr_part_t));
				gpt_emummc_migrate_no++;
				continue;
			}
			else
				hybrid_mbr_changed = true;
			break;
		}
	}

check_changes:
	if (!hybrid_mbr_changed && !has_mbr_attributes && !gpt_emummc_migrate_no)
	{
		lv_label_set_text(lbl_status, "#96FF00 Warning:# The Hybrid MBR needs no change!#");
		goto out;
	}

	char *txt_buf = malloc(SZ_16K);

	if (hybrid_mbr_changed)
	{
		// Current MBR info.
		s_printf(txt_buf, "#00DDFF Current MBR Layout:#\n");
		s_printf(txt_buf + strlen(txt_buf),
			"Partition 0 - Type: %02x, Start: %08x, Size: %08x\n"
			"Partition 1 - Type: %02x, Start: %08x, Size: %08x\n"
			"Partition 2 - Type: %02x, Start: %08x, Size: %08x\n"
			"Partition 3 - Type: %02x, Start: %08x, Size: %08x\n\n",
			mbr[0].partitions[0].type, mbr[0].partitions[0].start_sct, mbr[0].partitions[0].size_sct,
			mbr[0].partitions[1].type, mbr[0].partitions[1].start_sct, mbr[0].partitions[1].size_sct,
			mbr[0].partitions[2].type, mbr[0].partitions[2].start_sct, mbr[0].partitions[2].size_sct,
			mbr[0].partitions[3].type, mbr[0].partitions[3].start_sct, mbr[0].partitions[3].size_sct);

		// New MBR info.
		s_printf(txt_buf + strlen(txt_buf), "#00DDFF New MBR Layout:#\n");
		s_printf(txt_buf + strlen(txt_buf),
			"Partition 0 - Type: %02x, Start: %08x, Size: %08x\n"
			"Partition 1 - Type: %02x, Start: %08x, Size: %08x\n"
			"Partition 2 - Type: %02x, Start: %08x, Size: %08x\n"
			"Partition 3 - Type: %02x, Start: %08x, Size: %08x",
			mbr[1].partitions[0].type, mbr[1].partitions[0].start_sct, mbr[1].partitions[0].size_sct,
			mbr[1].partitions[1].type, mbr[1].partitions[1].start_sct, mbr[1].partitions[1].size_sct,
			mbr[1].partitions[2].type, mbr[1].partitions[2].start_sct, mbr[1].partitions[2].size_sct,
			mbr[1].partitions[3].type, mbr[1].partitions[3].start_sct, mbr[1].partitions[3].size_sct);
	}
	else if (has_mbr_attributes || gpt_emummc_migrate_no || gpt_oob_empty_part_no)
	{
		s_printf(txt_buf, "#00DDFF The following need to be corrected:#\n");
		if (has_mbr_attributes)
			s_printf(txt_buf + strlen(txt_buf), "- MBR attributes\n");
		if (gpt_emummc_migrate_no)
			s_printf(txt_buf + strlen(txt_buf), "- emuMMC GPT Partition address and size\n");
		if (gpt_oob_empty_part_no)
			s_printf(txt_buf + strlen(txt_buf), "- GPT OOB/Empty Partitions (removal)\n");
	}

	lv_label_set_text(lbl_status, txt_buf);
	lv_label_set_style(lbl_status, &monospace_text);

	free(txt_buf);

	lbl_status = lv_label_create(mbox, NULL);
	lv_label_set_recolor(lbl_status, true);
	lv_label_set_align(lbl_status, LV_LABEL_ALIGN_CENTER);

	lv_label_set_text(lbl_status,
		"#FF8000 Warning: Do you really want to continue?!#\n\n"
		"Press #FF8000 POWER# to Continue.\nPress #FF8000 VOL# to abort.");

	lv_obj_align(mbox, NULL, LV_ALIGN_CENTER, 0, 0);
	lv_obj_set_top(mbox, true);

	manual_system_maintenance(true);

	if (btn_wait() & BTN_POWER)
	{
		bool has_gpt_changes = false;

		sd_mount();

		// Write MBR.
		if (hybrid_mbr_changed)
			sdmmc_storage_write(&sd_storage, 0, 1, &mbr[1]);

		// Fix MBR secret attributes.
		if (has_mbr_attributes)
		{
			// Clear secret attributes.
			gpt->entries[0].part_guid[7] = 0;
			has_gpt_changes = gpt_partition_exists;

			if (!has_gpt_changes)
			{
				// Only write the relevant sector if the only change is MBR attributes.
				sdmmc_storage_write(&sd_storage, 2, 1, &gpt->entries[0]);
			}
		}

		if (gpt_emummc_migrate_no)
		{
			u32 emu_idx = 0;
			for (u32 i = 0; i < gpt->header.num_part_ents; i++)
			{
				if (!memcmp(gpt->entries[i].name, (u16[]) { 'e', 'm', 'u', 'm', 'm', 'c' }, 12))
				{
					u32 idx = emummc_mbr_part_idx[emu_idx];
					gpt->entries[i].lba_start = mbr[0].partitions[idx].start_sct;
					gpt->entries[i].lba_end   = mbr[0].partitions[idx].start_sct + mbr[0].partitions[idx].size_sct - 1;
					gpt_emummc_migrate_no--;
					emu_idx++;

					has_gpt_changes = true;
				}

				if (i > 126 || !gpt_emummc_migrate_no)
					break;
			}
		}

		if (gpt_oob_empty_part_no)
		{
			u32 part_idx = 0;
			for (u32 i = 0; i < gpt->header.num_part_ents; i++)
			{
				if ( gpt->entries[i].lba_start <   gpt->header.first_use_lba ||
					 gpt->entries[i].lba_start >=  gpt->entries[i].lba_end   ||
					!gpt->entries[i].lba_end)
				{
					continue;
				}

				if (part_idx != i)
					memcpy(&gpt->entries[part_idx], &gpt->entries[i], sizeof(gpt_entry_t));
				part_idx++;
			}
			gpt->header.num_part_ents -= gpt_oob_empty_part_no;
			has_gpt_changes = true;
		}

		if (has_gpt_changes)
		{
			// Fix GPT CRC32s.
			u32 entries_size = sizeof(gpt_entry_t) * gpt->header.num_part_ents;
			gpt->header.part_ents_crc32 = crc32_calc(0, (const u8 *)gpt->entries, entries_size);
			gpt->header.crc32 = 0; // Set to 0 for calculation.
			gpt->header.crc32 = crc32_calc(0, (const u8 *)&gpt->header, gpt->header.size);

			gpt_hdr_backup.part_ents_crc32 = gpt->header.part_ents_crc32;
			gpt_hdr_backup.crc32 = 0; // Set to 0 for calculation.
			gpt_hdr_backup.crc32 = crc32_calc(0, (const u8 *)&gpt_hdr_backup, gpt_hdr_backup.size);

			// Write main GPT.
			u32 aligned_entries_size = ALIGN(entries_size, SD_BLOCKSIZE);
			sdmmc_storage_write(&sd_storage, gpt->header.my_lba, (sizeof(gpt_header_t) + aligned_entries_size) >> 9, gpt);

			// Write backup GPT partition table.
			sdmmc_storage_write(&sd_storage, gpt_hdr_backup.part_ent_lba, aligned_entries_size >> 9, gpt->entries);

			// Write backup GPT header.
			sdmmc_storage_write(&sd_storage, gpt_hdr_backup.my_lba, 1, &gpt_hdr_backup);
		}

		sd_unmount();

		lv_label_set_text(lbl_status, "#96FF00 The new Hybrid MBR was written successfully!#");
	}
	else
		lv_label_set_text(lbl_status, "#FFDD00 Warning: The Hybrid MBR Fix was canceled!#");

out:
	free(gpt);

	lv_mbox_add_btns(mbox, mbox_btn_map, nyx_mbox_action);

	lv_obj_align(mbox, NULL, LV_ALIGN_CENTER, 0, 0);
	lv_obj_set_top(mbox, true);

	return LV_RES_OK;
}

static void _create_slider(lv_obj_t *parent, u32 type, lv_obj_t *lbl_type, u32 max_gb)
{
	static lv_style_t style_bg[PART_SLIDERS], style_ind[PART_SLIDERS], style_knob[PART_SLIDERS];

	lv_style_copy(&style_bg[type], lv_theme_get_current()->bar.bg);
	style_bg[type].body.main_color = LV_COLOR_HEX(part_types[type].color_bg);
	style_bg[type].body.grad_color = style_bg[type].body.main_color;
	lv_style_copy(&style_ind[type], lv_theme_get_current()->bar.indic);
	style_ind[type].body.main_color = LV_COLOR_HEX(part_types[type].color);
	style_ind[type].body.grad_color = style_ind[type].body.main_color;
	lv_style_copy(&style_knob[type], lv_theme_get_current()->slider.knob);
	style_knob[type].body.main_color = LV_COLOR_HEX(part_types[type].color_knob);
	style_knob[type].body.grad_color = style_knob[type].body.main_color;

	// On SD, the FAT partition can't be changed.
	lv_obj_t *slider;
	if (type == PART_FAT && part_info.drive == DRIVE_SD)
	{
		slider = lv_bar_create(parent, NULL);
		lv_obj_set_size(slider, LV_DPI * 7, LV_DPI * 3 / 17);
		lv_bar_set_range(slider, 0, max_gb);
		lv_bar_set_style(slider, LV_BAR_STYLE_BG, &style_bg[type]);
		lv_bar_set_style(slider, LV_BAR_STYLE_INDIC, &style_ind[type]);
	}
	else
	{
		slider = lv_slider_create(parent, NULL);
		lv_obj_set_size(slider, LV_DPI * 7, LV_DPI / 3);
		lv_slider_set_range(slider, 0, part_types[type].can_double ? max_gb * 2 : max_gb);
		lv_slider_set_style(slider, LV_SLIDER_STYLE_BG, &style_bg[type]);
		lv_slider_set_style(slider, LV_SLIDER_STYLE_INDIC, &style_ind[type]);
		lv_slider_set_style(slider, LV_SLIDER_STYLE_KNOB, &style_knob[type]);
		lv_slider_set_action(slider, _action_slider);
	}
	lv_obj_align(slider, lbl_type, LV_ALIGN_IN_LEFT_MID, LV_DPI * 3, 0);
	part_info.slider[type] = slider;

	lv_obj_t *lbl_size = lv_label_create(parent, NULL);
	lv_label_set_recolor(lbl_size, true);
	lv_label_set_text(lbl_size, "0 GiB");
	lv_obj_align(lbl_size, slider, LV_ALIGN_OUT_RIGHT_MID, LV_DPI * 4 / 7, 0);
	part_info.lbl[type] = lbl_size;
}

static void _init_partition_info(u8 drive, u32 emmc_size_mb)
{
	memset(&part_info, 0, sizeof(partition_ctxt_t));

	part_info.drive      = drive;
	part_info.storage    = emu_drive_storage(drive);
	part_info.fat_min_mb = drive == DRIVE_SD ? 2048 : 1024;

	// Reserve 1MB for the backup GPT.
	part_info.end_mb = ALIGN_DOWN(part_info.storage->sec_cnt - 0x800, AU_ALIGN_SECTORS) >> 11;

	// For a full emuMMC. That's 29856MB for 32GB (29820MB) and 59680MB for 64GB (59640MB).
	part_info.emummc_full_mb = emmc_size_mb ? ALIGN(emmc_size_mb, AU_ALIGN_MB) + 32 : 0;

	// The initial layout is only FAT on SD and only HOS on eMMC.
	if (drive == DRIVE_SD)
		part_info.size[PART_FAT] = part_info.fat_min_mb;
	else
	{
		gpt_t *gpt = zalloc(sizeof(gpt_t));
		sdmmc_storage_read(part_info.storage, 1, sizeof(gpt_t) >> 9, gpt);
		if (!memcmp(&gpt->header.signature, "EFI PART", 8) && _has_hos(gpt))
		{
			const gpt_entry_t *user = &gpt->entries[HOS_PARTS_NUM - 1];

			part_info.user_start   = user->lba_start;
			part_info.user_sectors = user->lba_end - user->lba_start + 1;
			part_info.user_mb      = part_info.user_sectors >> 11;
		}
		free(gpt);
	}

	_set_size(PART_HOS, part_info.user_mb);
}

static lv_res_t create_window_partition_manager(u8 drive)
{
	const bool emmc = drive == DRIVE_EMMC;

	lv_obj_t *win = nyx_create_standard_window(emmc ? SYMBOL_CHIP"  eMMC Partition Manager" : SYMBOL_SD"  SD Partition Manager", NULL);

	if (!emmc)
		lv_win_add_btn(win, NULL, SYMBOL_MODULES_ALT" Fix Hybrid MBR/GPT", _action_fix_mbr_gpt);

	lv_obj_t *sep = lv_label_create(win, NULL);
	lv_label_set_static_text(sep, "");
	lv_obj_align(sep, NULL, LV_ALIGN_IN_TOP_MID, 0, 0);

	// Create container to keep content inside.
	lv_obj_t *h1 = lv_cont_create(win, NULL);
	lv_obj_set_size(h1, LV_HOR_RES - (LV_DPI * 8 / 10), LV_VER_RES - LV_DPI);

	// eMMC size is also needed for the size of a full emuMMC. The drive doesn't need to have a FAT partition.
	const bool emmc_failed = emmc_initialize(false);
	const u32  emmc_size   = emmc_failed ? 0 : emmc_storage.sec_cnt >> 11;
	emu_drive_mount(drive);

	if (emmc ? emmc_failed : !sd_get_card_initialized())
	{
		lv_obj_t *lbl = lv_label_create(h1, NULL);
		lv_label_set_recolor(lbl, true);
		lv_label_set_text(lbl, emmc ? "#FFDD00 Failed to init eMMC!#" : "#FFDD00 Failed to init SD!#");
		emmc_end();

		return LV_RES_OK;
	}

	_init_partition_info(drive, emmc_size);

	// Check files and show the current layout.
	_create_mbox_check_files_total_size();

	lv_obj_t *lbl = lv_label_create(h1, NULL);
	lv_label_set_recolor(lbl, true);
	lv_label_set_text(lbl, "Choose #FFDD00 new# partition layout:");

	// Create disk layout blocks.
	_create_layout_bar(h1, lbl, part_info.size, part_info.bar, part_info.sep, LV_DPI / 2);

	// Create sliders. On SD, 2GB are reserved for the FAT partition.
	const u32 max_gb = (part_info.end_mb - AU_ALIGN_MB - (emmc ? 0 : part_info.fat_min_mb)) >> 10;
	lv_obj_t *lbl_prev = NULL;
	for (u32 i = 0; i < PART_SLIDERS; i++)
	{
		char txt_buf[64];
		lv_obj_t *lbl_type = lv_label_create(h1, NULL);
		lv_label_set_recolor(lbl_type, true);
		s_printf(txt_buf, "#%06X "SYMBOL_DOT" %s:#", part_types[i].color, part_types[i].label);
		lv_label_set_text(lbl_type, txt_buf);

		// The first one can be hidden, so there's more space without it.
		const lv_coord_t gap = (lv_obj_get_height(lbl_type) + LV_DPI / 3) / (part_info.user_mb ? 3 : 4);
		if (!lbl_prev)
			lv_obj_align(lbl_type, part_info.bar[0], LV_ALIGN_OUT_BOTTOM_LEFT, 0, LV_DPI / 2);
		else
			lv_obj_align(lbl_type, lbl_prev, LV_ALIGN_OUT_BOTTOM_LEFT, 0, LV_DPI / 3 - gap);

		u32 slider_max = max_gb;
		if (i == PART_ANDROID)
			slider_max -= MIN(slider_max, AND_SYS_SIZE_MB >> 10);
		else if (i == PART_HOS && part_info.user_mb)
			slider_max = MAX(part_info.end_mb - (part_info.user_start >> 11), part_info.user_mb) >> 10;
		_create_slider(h1, i, lbl_type, slider_max);

		if (i == PART_HOS && !part_info.user_mb)
		{
			lv_obj_set_hidden(lbl_type, true);
			lv_obj_set_hidden(part_info.slider[i], true);
			lv_obj_set_hidden(part_info.lbl[i], true);
		}
		else
			lbl_prev = lbl_type;
	}
	_update_layout();

	// Set partition manager notes.
	lv_obj_t *lbl_notes = lv_label_create(h1, NULL);
	lv_label_set_recolor(lbl_notes, true);
	if (!emmc)
	{
		lv_label_set_static_text(lbl_notes,
			"Note 1: Only up to #C7EA46 1.2GB# can be backed up. If more, you will be asked to back them manually at the next step.\n"
			"Note 2: Resized emuMMC formats the USER partition. A save data manager can be used to move them over.\n"
			"Note 3: The #C7EA46 Flash Linux# and #C7EA46 Flash Android# will flash files if suitable partitions and installer files are found.\n");
	}
	else
	{
		lv_label_set_static_text(lbl_notes,
			"Note 1: Resizing #C7EA46 HOS (USER)# will format it. Setting it to 0 will #C7EA46 remove# HOS from eMMC.\n"
			"Note 2: Resized emuMMC formats the USER partition. A save data manager can be used to move them over.\n"
			"Note 3: The #C7EA46 Flash Linux# and #C7EA46 Flash Android# will flash files if suitable partitions and installer files are found.\n"
			"Note 4: A #C7EA46 HOS (FAT32)# partition gets all the space that is left.\n");
	}
	lv_label_set_style(lbl_notes, &hint_small_style);
	lv_obj_align(lbl_notes, lbl_prev, LV_ALIGN_OUT_BOTTOM_LEFT, 0, LV_DPI / 5);

	// Create UMS button.
	lv_obj_t *btn1 = lv_btn_create(h1, NULL);
	lv_obj_t *label_btn = lv_label_create(btn1, NULL);
	lv_btn_set_fit(btn1, true, true);
	lv_label_set_static_text(label_btn, emmc ? SYMBOL_USB"  eMMC UMS" : SYMBOL_USB"  SD UMS");
	lv_obj_align(btn1, h1, LV_ALIGN_IN_TOP_LEFT, 0, LV_DPI * 5);
	lv_btn_set_action(btn1, LV_BTN_ACTION_CLICK, _action_part_manager_ums);

	// Create Flash Linux button.
	btn_flash_l4t = lv_btn_create(h1, NULL);
	label_btn = lv_label_create(btn_flash_l4t, NULL);
	lv_btn_set_fit(btn_flash_l4t, true, true);
	lv_label_set_static_text(label_btn, SYMBOL_DOWNLOAD"  Flash Linux");
	lv_obj_align(btn_flash_l4t, btn1, LV_ALIGN_OUT_RIGHT_MID, LV_DPI / 3, 0);
	lv_btn_set_action(btn_flash_l4t, LV_BTN_ACTION_CLICK, _action_check_flash_linux);

	// Disable Flash Linux button if partition not found.
	u32 size_sct = _get_available_l4t_partition();
	_set_flash_button(btn_flash_l4t, l4t_flash_ctxt.offset_sct && size_sct >= 0x800000);

	int part_type_and = _get_available_android_partition();

	// Create Flash Android button.
	btn_flash_android = lv_btn_create(h1, NULL);
	label_btn = lv_label_create(btn_flash_android, NULL);
	lv_btn_set_fit(btn_flash_android, true, true);
	switch (part_type_and)
	{
	case 0: // Disable Flash Android button if partition not found.
		lv_label_set_static_text(label_btn, SYMBOL_DOWNLOAD"  Flash Android");
		_set_flash_button(btn_flash_android, false);
		break;
	case 1: // Android 10/11.
		lv_label_set_static_text(label_btn, SYMBOL_DOWNLOAD"  Flash Android 11");
		break;
	case 2: // Android 13+
		lv_label_set_static_text(label_btn, SYMBOL_DOWNLOAD"  Flash Android 13+");
		break;
	}
	lv_obj_align(btn_flash_android, btn_flash_l4t, LV_ALIGN_OUT_RIGHT_MID, LV_DPI / 3, 0);
	lv_btn_set_action(btn_flash_android, LV_BTN_ACTION_CLICK, _action_flash_android);

	// Create next step button.
	btn1 = lv_btn_create(h1, NULL);
	label_btn = lv_label_create(btn1, NULL);
	lv_btn_set_fit(btn1, true, true);
	lv_label_set_static_text(label_btn, emmc ? SYMBOL_CHIP"  Next Step" : SYMBOL_SD"  Next Step");
	lv_obj_align(btn1, h1, LV_ALIGN_IN_TOP_RIGHT, 0, LV_DPI * 5);
	lv_btn_set_action(btn1, LV_BTN_ACTION_CLICK, _create_mbox_partitioning_next);

	part_info.partition_button = btn1;

	sd_unmount();
	emmc_end();

	return LV_RES_OK;
}

lv_res_t create_window_sd_partition_manager(lv_obj_t *btn)   { return create_window_partition_manager(DRIVE_SD);   }
lv_res_t create_window_emmc_partition_manager(lv_obj_t *btn) { return create_window_partition_manager(DRIVE_EMMC); }
