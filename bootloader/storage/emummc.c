/*
 * Copyright (c) 2019-2022 CTCaer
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

#include <string.h>
#include <stdlib.h>

#include <bdk.h>

#include "emummc.h"
#include "../config.h"
#include <libs/fatfs/ff.h>
#include <storage/file_based_storage.h>

emummc_cfg_t emu_cfg = { 0 };

static file_storage_t *emummc_files = NULL;

void emummc_load_cfg()
{
	emu_cfg.enabled = 0;
	emu_cfg.path = NULL;
	emu_cfg.sector = 0;
	emu_cfg.id = 0;
	emu_cfg.active_part = 0;
	emu_cfg.fs_ver = 0;
	if (!emu_cfg.nintendo_path)
		emu_cfg.nintendo_path = (char *)malloc(0x200);
	if (!emu_cfg.emummc_file_based_path)
		emu_cfg.emummc_file_based_path = (char *)malloc(0x200);

	emu_cfg.nintendo_path[0] = 0;
	emu_cfg.emummc_file_based_path[0] = 0;

	LIST_INIT(ini_sections);
	if (!ini_parse(&ini_sections, "emuMMC/emummc.ini", false))
	{
		LIST_FOREACH_ENTRY(ini_sec_t, ini_sec, &ini_sections, link)
		{
			if (ini_sec->type == INI_CHOICE)
			{
				if (strcmp(ini_sec->name, "emummc"))
					continue;

				LIST_FOREACH_ENTRY(ini_kv_t, kv, &ini_sec->kvs, link)
				{
					if (!strcmp("enabled",            kv->key))
						emu_cfg.enabled = atoi(kv->val);
					else if (!strcmp("sector",        kv->key))
						emu_cfg.sector  = (u32)strtol(kv->val, NULL, 16);
					else if (!strcmp("id",            kv->key))
						emu_cfg.id      = strtol(kv->val, NULL, 16);
					else if (!strcmp("path",          kv->key))
						emu_cfg.path   = kv->val;
					else if (!strcmp("nintendo_path", kv->key))
						strcpy(emu_cfg.nintendo_path, kv->val);
				}
				break;
			}
		}
	}
}

static bool _emummc_find_raw(const char *path, const char *name)
{
	FIL fp;

	strcpy(emu_cfg.emummc_file_based_path, path);
	strcat(emu_cfg.emummc_file_based_path, name);

	if (f_open(&fp, emu_cfg.emummc_file_based_path, FA_READ))
		return false;

	int res = f_read(&fp, &emu_cfg.sector, 4, NULL);
	f_close(&fp);

	return !res && emu_cfg.sector;
}

static bool _emummc_find_files(char *path, const char *name)
{
	strcpy(emu_cfg.emummc_file_based_path, path);
	strcat(emu_cfg.emummc_file_based_path, name);

	if (f_stat(emu_cfg.emummc_file_based_path, NULL))
		return false;

	emu_cfg.sector = 0;
	emu_cfg.path = path;

	return true;
}

bool emummc_set_path(char *path)
{
	bool found = true;

	if (_emummc_find_raw(path, "/raw_based") || _emummc_find_files(path, "/file_based"))
		emu_cfg.enabled = 1;
	else if (_emummc_find_raw(path, "/raw_emmc_based") || _emummc_find_files(path, "/file_emmc_based"))
		emu_cfg.enabled = 4;
	else
		found = false;

	if (found)
	{
		// Get ID from path.
		u32 id_from_path = 0;
		u32 path_size = strlen(path);
		if (path_size >= 4)
			memcpy(&id_from_path, path + path_size - 4, 4);
		emu_cfg.id = id_from_path;

		strcpy(emu_cfg.nintendo_path, path);
		strcat(emu_cfg.nintendo_path, "/Nintendo");
	}

	return found;
}

static int emummc_raw_get_part_off(int part_idx)
{
	switch (part_idx)
	{
	case 0:
		return 2;
	case 1:
		return 0;
	case 2:
		return 1;
	}
	return 2;
}

int emummc_storage_init_mmc()
{
	emu_cfg.active_part = 0;

	// Always init eMMC even when in emuMMC. eMMC is needed from the emuMMC driver anyway.
	if (emmc_initialize(false))
		return 2;

	if (!emu_cfg.enabled || h_cfg.emummc_force_disable)
		return 0;

	const bool is_emmc = emu_cfg.enabled == 4;

	if (emu_cfg.sector)
		return is_emmc ? 0 : sd_mount();

	if (!emu_cfg.path || (is_emmc ? emmc_mount() : sd_mount()))
		return 1;

	strcpy(emu_cfg.emummc_file_based_path, is_emmc ? "emmc:" : "sd:");
	strcat(emu_cfg.emummc_file_based_path, emu_cfg.path);
	strcat(emu_cfg.emummc_file_based_path, "/eMMC");
	f_chmod(emu_cfg.emummc_file_based_path, AM_ARC, AM_ARC);
	strcat(emu_cfg.emummc_file_based_path, "/");

	emummc_storage_close_files();
	emummc_files = file_storage_init(emu_cfg.emummc_file_based_path);
	if (!emummc_files)
	{
		EPRINTF("Failed to open emuMMC rawnand.");
		return 1;
	}

	return 0;
}

void emummc_storage_close_files()
{
	file_storage_end(emummc_files);
	emummc_files = NULL;
}

int emummc_storage_end()
{
	emummc_storage_close_files();

	if (!emu_cfg.enabled || h_cfg.emummc_force_disable || emu_cfg.enabled == 4)
		emmc_end();
	else
		sd_end();

	return 0;
}

static int _emummc_storage_rw(u32 sector, u32 num_sectors, void *buf, bool is_write)
{
	static const char *const file_names[] = { NULL, "BOOT0", "BOOT1" };

	if (!emu_cfg.enabled || h_cfg.emummc_force_disable)
	{
		// The boot storage can be on another partition.
		return is_write ? emmc_hw_part_write(emu_cfg.active_part, sector, num_sectors, buf) :
						  emmc_hw_part_read(emu_cfg.active_part, sector, num_sectors, buf);
	}

	if (!emu_cfg.sector)
	{
		const char *name = file_names[emu_cfg.active_part];
		int res = is_write ? file_storage_write(emummc_files, name, sector, num_sectors, buf) :
							 file_storage_read(emummc_files, name, sector, num_sectors, buf);
		if (res)
			EPRINTFARGS("Failed to %s emuMMC image.", is_write ? "write" : "read");

		return res;
	}

	sector += emu_cfg.sector;
	sector += emummc_raw_get_part_off(emu_cfg.active_part) * 0x2000;

	if (emu_cfg.enabled == 4)
		return is_write ? emmc_hw_part_write(EMMC_GPP, sector, num_sectors, buf) :
						  emmc_hw_part_read(EMMC_GPP, sector, num_sectors, buf);

	return is_write ? sdmmc_storage_write(&sd_storage, sector, num_sectors, buf) :
					  sdmmc_storage_read(&sd_storage, sector, num_sectors, buf);
}

int emummc_storage_read(u32 sector, u32 num_sectors, void *buf)
{
	return _emummc_storage_rw(sector, num_sectors, buf, false);
}

int emummc_storage_write(u32 sector, u32 num_sectors, void *buf)
{
	return _emummc_storage_rw(sector, num_sectors, buf, true);
}

int emummc_storage_set_mmc_partition(u32 partition)
{
	emu_cfg.active_part = partition;

	return 0;
}
