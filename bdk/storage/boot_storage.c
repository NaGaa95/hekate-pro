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

#include "boot_storage.h"

#include <gfx_utils.h>
#include <libs/fatfs/diskio.h>
#include <mem/heap.h>
#include <storage/emmc.h>
#include <storage/sd.h>

#define DRIVE_NONE 0xFF

static FATFS *boot1_fs      = NULL;
static bool   boot1_mounted = false;
static u8     boot_drive    = DRIVE_NONE; // Kept when unmounted, there's no need to search again.

static const char *_get_drive_name(u8 drive)
{
	switch (drive)
	{
	case DRIVE_BOOT1_1MB:
		return "boot1_1mb:";
	case DRIVE_BOOT1:
		return "boot1:";
	case DRIVE_EMMC:
		return "emmc:";
	default:
		return "sd:";
	}
}

static bool _is_mounted(u8 drive)
{
	switch (drive)
	{
	case DRIVE_BOOT1_1MB:
	case DRIVE_BOOT1:
		return boot1_mounted && emmc_get_initialized();
	case DRIVE_EMMC:
		return emmc_get_mounted();
	case DRIVE_SD:
		return sd_get_card_mounted();
	default:
		return false;
	}
}

static void _unmount(u8 drive)
{
	switch (drive)
	{
	case DRIVE_BOOT1_1MB:
	case DRIVE_BOOT1:
		if (boot1_mounted)
			f_unmount(_get_drive_name(drive));
		boot1_mounted = false;
		break;
	case DRIVE_EMMC:
		emmc_unmount();
		break;
	case DRIVE_SD:
		sd_unmount();
		break;
	}
}

static int _mount(u8 drive)
{
	int res = 1;

	switch (drive)
	{
	case DRIVE_BOOT1_1MB:
	case DRIVE_BOOT1:
		if (emmc_initialize(false))
			break;

		if (!boot1_fs)
			boot1_fs = zalloc(sizeof(FATFS));

		res = f_mount(boot1_fs, _get_drive_name(drive), 1);
		boot1_mounted = true; // Registered in any case.
		if (res)
			_unmount(drive);
		break;
	case DRIVE_EMMC:
		res = emmc_mount();
		break;
	case DRIVE_SD:
		res = sd_mount();
		break;
	}

	if (!res)
		res = f_chdrive(_get_drive_name(drive));

	return res;
}

static bool _try_drive(u8 drive)
{
	const bool was_mounted = _is_mounted(drive);

	if (!was_mounted ? _mount(drive) : f_chdrive(_get_drive_name(drive)))
		return false;

	if (f_stat(".no_boot_storage", NULL) != FR_OK)
	{
		boot_drive = drive;

		return true;
	}

	if (!was_mounted)
		_unmount(drive);

	return false;
}

static int _find_boot_storage()
{
	static const u8 emmc_drives[] = { DRIVE_BOOT1_1MB, DRIVE_BOOT1, DRIVE_EMMC };

	const bool emmc_was_initialized = emmc_get_initialized();
	const bool con_was_muted        = gfx_con.mute;

	boot_drive = DRIVE_NONE;

	// It's normal to have none of these, so don't print errors.
	gfx_con.mute = true;
	if (!emmc_initialize(false))
	{
		for (u32 i = 0; i < ARRAY_SIZE(emmc_drives) && boot_drive == DRIVE_NONE; i++)
			_try_drive(emmc_drives[i]);

		if (boot_drive == DRIVE_NONE && !emmc_was_initialized)
			emmc_end();
	}
	gfx_con.mute = con_was_muted;

	if (boot_drive == DRIVE_NONE)
		_try_drive(DRIVE_SD);

	return boot_drive == DRIVE_NONE;
}

int boot_storage_mount()
{
	int res = 0;

	if (_is_mounted(boot_drive))
		res = f_chdrive(_get_drive_name(boot_drive));
	else if (boot_drive == DRIVE_NONE || _mount(boot_drive))
		res = _find_boot_storage();

	// Others must not turn off the eMMC while it's in use.
	emmc_set_keep_on(!res && boot_drive != DRIVE_SD);

	return res;
}

void boot_storage_unmount()
{
	emmc_set_keep_on(false);
	_unmount(boot_drive);
}

void boot_storage_end()
{
	boot_storage_unmount();

	switch (boot_drive)
	{
	case DRIVE_BOOT1_1MB:
	case DRIVE_BOOT1:
	case DRIVE_EMMC:
		emmc_end();
		break;
	case DRIVE_SD:
		sd_end();
		break;
	}
}

bool boot_storage_get_mounted()
{
	return _is_mounted(boot_drive);
}

u8 boot_storage_get_drive()
{
	return boot_drive;
}

FATFS *boot_storage_get_fs()
{
	switch (boot_drive)
	{
	case DRIVE_BOOT1_1MB:
	case DRIVE_BOOT1:
		return boot1_fs;
	case DRIVE_EMMC:
		return emmc_get_fs();
	default:
		return &sd_fs;
	}
}

void *boot_storage_file_read(const char *path, u32 *fsize)
{
	FIL fp;
	if (f_open(&fp, path, FA_READ) != FR_OK)
		return NULL;

	u32 size = f_size(&fp);
	if (fsize)
		*fsize = size;

	void *buf = malloc(size);

	if (f_read(&fp, buf, size, NULL) != FR_OK)
	{
		free(buf);
		f_close(&fp);

		return NULL;
	}

	f_close(&fp);

	return buf;
}

int boot_storage_save_to_file(const void *buf, u32 size, const char *filename)
{
	FIL fp;
	int res = f_open(&fp, filename, FA_CREATE_ALWAYS | FA_WRITE);
	if (res)
	{
		EPRINTFARGS("Error (%d) creating file\n%s.\n", res, filename);
		return res;
	}

	f_write(&fp, buf, size, NULL);
	f_close(&fp);

	return 0;
}
