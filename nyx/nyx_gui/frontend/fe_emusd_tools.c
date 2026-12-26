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

#include "fe_emusd_tools.h"
#include "../storage/sfd.h"
#include <libs/fatfs/diskio.h>
#include <libs/fatfs/ff.h>
#include <storage/boot_storage.h>
#include <storage/file_based_storage.h>
#include <storage/mbr_gpt.h>

#define FILE_MAX_SECTORS (0xFE000000 / SD_BLOCKSIZE) // Same as for emuMMC.

void load_emusd_cfg(emusd_cfg_t *emu_info)
{
	memset(emu_info, 0, sizeof(emusd_cfg_t));

	// Parse emuSD configuration.
	LIST_INIT(ini_sections);
	if (ini_parse(&ini_sections, "emuSD/emusd.ini", false))
		return;

	LIST_FOREACH_ENTRY(ini_sec_t, ini_sec, &ini_sections, link)
	{
		if (!strcmp(ini_sec->name, "emusd"))
		{
			LIST_FOREACH_ENTRY(ini_kv_t, kv, &ini_sec->kvs, link)
			{
				if (!strcmp("enabled",     kv->key))
					emu_info->enabled = atoi(kv->val);
				else if (!strcmp("sector", kv->key))
					emu_info->sector = strtol(kv->val, NULL, 16);
				else if (!strcmp("path",   kv->key))
				{
					emu_info->path = (char *)malloc(strlen(kv->val) + 1);
					strcpy(emu_info->path, kv->val);
				}
			}

			break;
		}
	}

	ini_free(&ini_sections);
}

void save_emusd_cfg(u32 part_idx, u32 sector_start, const char *path, u8 drive)
{
	boot_storage_mount();
	f_mkdir("emuSD");

	FIL fp;
	if (f_open(&fp, "emuSD/emusd.ini", FA_WRITE | FA_CREATE_ALWAYS) != FR_OK)
		return;

	char lbuf[64];
	int enabled = drive == DRIVE_SD ? 1 : 4;
	if (!sector_start && !path)
		enabled = 0;

	s_printf(lbuf, "[emusd]\nenabled=%d\nsector=0x%x", enabled, sector_start);
	f_puts(lbuf, &fp);
	if (path)
	{
		f_puts("\npath=", &fp);
		f_puts(path, &fp);
	}
	f_puts("\n", &fp);

	f_close(&fp);
}

// The boot storage has a folder for each emuSD, with a file that tells its type.
static int _save_type(const char *path, const char *type, u32 sector)
{
	char type_path[128];
	FIL fp;

	f_mkdir("emuSD");
	f_mkdir(path);

	s_printf(type_path, "%s/%s", path, type);
	int res = f_open(&fp, type_path, FA_CREATE_ALWAYS | FA_WRITE);
	if (res)
		return res;

	if (sector)
		res = f_write(&fp, &sector, 4, NULL);
	f_close(&fp);

	return res;
}

static int _allocate_files(char *path, u32 num_sectors)
{
	const u32 dir_len = strlen(path);
	int res = 0;

	for (u32 idx = 0; num_sectors && !res; idx++)
	{
		const u64 size = (u64)MIN(num_sectors, FILE_MAX_SECTORS) * SD_BLOCKSIZE;
		FIL fp;

		s_printf(path + dir_len, "%02d", idx);
		res = f_open(&fp, path, FA_CREATE_ALWAYS | FA_WRITE);
		if (res)
			break;

		// Seeking stops early if the drive is full.
		res = f_lseek(&fp, size);
		if (!res && f_tell(&fp) != size)
			res = FR_DENIED;
		if (f_close(&fp) && !res)
			res = FR_DISK_ERR;

		num_sectors -= size / SD_BLOCKSIZE;
	}

	// Don't leave anything behind.
	for (u32 idx = 0; res && idx < 100; idx++)
	{
		s_printf(path + dir_len, "%02d", idx);
		if (f_unlink(path))
			break;
	}

	path[dir_len] = 0;

	return res;
}

int create_emusd_file(u32 num_sectors, u8 drive)
{
	const char *drive_path = drive == DRIVE_SD ? "sd:" : "emmc:";
	char path[64];
	char files_path[72];

	s_printf(path, "%semuSD", drive_path);
	f_mkdir(path);

	// Find an unused name.
	for (u32 i = 0; i < 100; i++)
	{
		s_printf(path, "%semuSD/%s%02d", drive_path, drive == DRIVE_SD ? "SD" : "EMMC", i);
		if (f_stat(path, NULL) == FR_NO_FILE)
			break;
	}

	f_mkdir(path);
	s_printf(files_path, "%s/SD", path);
	f_mkdir(files_path);
	strcat(files_path, "/");

	int res = _allocate_files(files_path, num_sectors);
	if (res)
		return res;

	file_storage_t *files = file_storage_init(files_path);
	if (!files)
		return FR_NO_FILE;

	// Like on a real SD card, there's a partition table.
	sfd_init_file_based(files);
	res = sfd_format("emusd", false, false);
	sfd_end();
	file_storage_end(files);

	// The config has no drive name.
	const char *cfg_path = path + strlen(drive_path);
	if (!res)
		res = _save_type(cfg_path, drive == DRIVE_SD ? "file_based" : "file_emmc_based", 0);
	if (!res)
		save_emusd_cfg(0, 0, cfg_path, drive);

	return res;
}

int format_emusd_raw(const emu_part_t *part, u8 drive)
{
	// It looks like a normal FAT partition of the drive, so exclude it from the search for the boot storage.
	sfd_init(emu_drive_storage(drive), part->start, part->size);
	int res = sfd_format(part->name, true, true);
	sfd_end();

	if (res)
		return res;

	// HOS sees a drive that starts here, so it needs its own partition table.
	mbr_t *mbr = zalloc(sizeof(mbr_t));
	u8 random_number[SE_RNG_BLOCK_SIZE];
	se_rng_pseudo(random_number, SE_RNG_BLOCK_SIZE);
	memcpy(&mbr->signature, random_number, 4);
	mbr->partitions[0].type      = 0x0C; // FAT32 LBA.
	mbr->partitions[0].start_sct = part->start - part->mbr_start;
	mbr->partitions[0].size_sct  = part->size;
	mbr->boot_signature          = 0xAA55;

	if (drive == DRIVE_SD)
		res = sdmmc_storage_write(&sd_storage, part->mbr_start, 1, mbr);
	else
		res = emmc_hw_part_write(EMMC_GPP, part->mbr_start, 1, mbr);
	free(mbr);

	return res ? FR_DISK_ERR : 0;
}

int create_emusd_raw(const emu_part_t *part, u8 drive)
{
	int res = format_emusd_raw(part, drive);
	if (res)
		return res;

	char path[64];
	s_printf(path, "emuSD/RAW_%s%d", drive == DRIVE_SD ? "SD" : "EMMC", part->idx);
	res = _save_type(path, drive == DRIVE_SD ? "raw_based" : "raw_emmc_based", part->mbr_start);
	if (!res)
		save_emusd_cfg(part->idx, part->mbr_start, path, drive);

	return res;
}
