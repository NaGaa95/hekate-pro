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

#include <string.h>
#include <stdlib.h>

#include <bdk.h>

#include "emusd.h"
#include "../config.h"
#include <libs/fatfs/ff.h>
#include <storage/boot_storage.h>
#include <storage/file_based_storage.h>

emusd_cfg_t emu_sd_cfg = { 0 };

static FATFS *emusd_fs = NULL;
static bool   emusd_mounted = false;
static file_storage_t *emusd_files = NULL;

void emusd_load_cfg()
{
	emu_sd_cfg.enabled = 0;
	emu_sd_cfg.sector  = 0;
	emu_sd_cfg.path    = NULL;

	LIST_INIT(ini_sections);
	if (ini_parse(&ini_sections, "emuSD/emusd.ini", false))
		return;

	LIST_FOREACH_ENTRY(ini_sec_t, ini_sec, &ini_sections, link)
	{
		if (ini_sec->type != INI_CHOICE || strcmp(ini_sec->name, "emusd"))
			continue;

		LIST_FOREACH_ENTRY(ini_kv_t, kv, &ini_sec->kvs, link)
		{
			if (!strcmp("enabled",     kv->key))
				emu_sd_cfg.enabled = atoi(kv->val);
			else if (!strcmp("sector", kv->key))
				emu_sd_cfg.sector  = strtol(kv->val, NULL, 16);
			else if (!strcmp("path",   kv->key))
				emu_sd_cfg.path    = kv->val;
		}
		break;
	}
}

bool emusd_set_path(char *path)
{
	static const struct
	{
		const char *name;
		bool is_raw;
		int  enabled;
	} types[] = {
		{ "/raw_based",       true,  1 },
		{ "/raw_emmc_based",  true,  4 },
		{ "/file_based",      false, 1 },
		{ "/file_emmc_based", false, 4 }
	};

	char file_path[0x100];
	for (u32 i = 0; i < ARRAY_SIZE(types); i++)
	{
		strcpy(file_path, path);
		strcat(file_path, types[i].name);

		u32 sector = 0;
		if (types[i].is_raw)
		{
			FIL fp;
			if (f_open(&fp, file_path, FA_READ))
				continue;
			int res = f_read(&fp, &sector, 4, NULL);
			f_close(&fp);
			if (res || !sector)
				continue;
		}
		else if (f_stat(file_path, NULL))
			continue;

		emu_sd_cfg.enabled = types[i].enabled;
		emu_sd_cfg.sector  = sector;
		emu_sd_cfg.path    = path;

		return true;
	}

	return false;
}

bool emusd_is_enabled()
{
	return emu_sd_cfg.enabled && !h_cfg.emummc_force_disable;
}

int emusd_mount()
{
	if (!emusd_is_enabled())
		return sd_mount();

	if (emusd_mounted)
		return 0;

	const bool is_emmc = emu_sd_cfg.enabled == 4;

	if (emu_sd_cfg.sector)
	{
		if (is_emmc)
		{
			if (emmc_initialize(false))
				return 1;
		}
		else if (!sd_get_card_initialized() && sd_initialize(false))
			return 1;
	}
	else
	{
		if (!emu_sd_cfg.path || (is_emmc ? emmc_mount() : sd_mount()))
			return 1;

		char dir_path[0x100];
		strcpy(dir_path, is_emmc ? "emmc:" : "sd:");
		strcat(dir_path, emu_sd_cfg.path);
		strcat(dir_path, "/SD/");
		emusd_files = file_storage_init(dir_path);
		if (!emusd_files)
			return 1;
	}

	if (!emusd_fs)
		emusd_fs = zalloc(sizeof(FATFS));

	emusd_mounted = true;
	if (f_mount(emusd_fs, "emusd:", 1))
	{
		emusd_unmount();

		return 1;
	}

	return 0;
}

void emusd_unmount()
{
	if (!emusd_mounted)
		return;

	f_unmount("emusd:");
	file_storage_end(emusd_files);
	emusd_files   = NULL;
	emusd_mounted = false;
}

FATFS *emusd_get_fs()
{
	return emusd_mounted ? emusd_fs : &sd_fs;
}

void emusd_get_path(char *out, const char *path)
{
	out[0] = 0;
	if (!strchr(path, ':'))
		strcpy(out, emusd_mounted ? "emusd:" : "sd:");
	strcat(out, path);
}

void *emusd_file_read(const char *path, u32 *fsize)
{
	char *emusd_path = malloc(strlen(path) + 8);
	emusd_get_path(emusd_path, path);
	void *buf = boot_storage_file_read(emusd_path, fsize);
	free(emusd_path);

	return buf;
}

int emusd_storage_read(u32 sector, u32 num_sectors, void *buf)
{
	if (!emu_sd_cfg.sector)
		return file_storage_read(emusd_files, NULL, sector, num_sectors, buf);

	sector += emu_sd_cfg.sector;
	if (emu_sd_cfg.enabled == 4)
		return emmc_hw_part_read(EMMC_GPP, sector, num_sectors, buf);

	return sdmmc_storage_read(&sd_storage, sector, num_sectors, buf);
}

int emusd_storage_write(u32 sector, u32 num_sectors, void *buf)
{
	if (!emu_sd_cfg.sector)
		return file_storage_write(emusd_files, NULL, sector, num_sectors, buf);

	sector += emu_sd_cfg.sector;
	if (emu_sd_cfg.enabled == 4)
		return emmc_hw_part_write(EMMC_GPP, sector, num_sectors, buf);

	return sdmmc_storage_write(&sd_storage, sector, num_sectors, buf);
}
