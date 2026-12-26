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

#include "file_based_storage.h"
#include <mem/heap.h>
#include <utils/util.h>

static void _part_name(char *name, u32 part_idx)
{
	name[0] = '0' + part_idx / 10;
	name[1] = '0' + part_idx % 10;
	name[2] = 0;
}

static int _file_storage_open(file_storage_t *storage, const char *name)
{
	if (storage->is_open)
	{
		if (!strcmp(storage->open_name, name))
			return 0;

		f_close(&storage->fp);
		storage->is_open = false;
	}

	strcpy(storage->path + storage->dir_len, name);
	if (f_open(&storage->fp, storage->path, FA_READ | FA_WRITE))
		return 1;

	strcpy(storage->open_name, name);
	storage->is_open = true;

	return 0;
}

static int _file_storage_rw_file(file_storage_t *storage, const char *name, u32 sector, u32 num_sectors, void *buf, bool is_write)
{
	if (_file_storage_open(storage, name))
		return 1;

	// Seeking outside of the file would enlarge it.
	if ((u64)sector + num_sectors > f_size(&storage->fp) >> 9)
		return 1;

	if (f_lseek(&storage->fp, (u64)sector << 9))
		return 1;

	if (!is_write)
		return f_read(&storage->fp, buf, (u64)num_sectors << 9, NULL) ? 1 : 0;

	// The size doesn't change, so there's nothing to sync until it's closed.
	return f_write(&storage->fp, buf, (u64)num_sectors << 9, NULL) ? 1 : 0;
}

static int _file_storage_rw(file_storage_t *storage, const char *name, u32 sector, u32 num_sectors, void *buf, bool is_write)
{
	if (!storage)
		return 1;

	if (name)
		return _file_storage_rw_file(storage, name, sector, num_sectors, buf, is_write);

	// An access can cross files.
	while (num_sectors)
	{
		const u32 part_idx = sector / storage->part_sectors;
		const u32 offset   = sector % storage->part_sectors;
		const u32 count    = MIN(num_sectors, storage->part_sectors - offset);

		if (part_idx > 99)
			return 1;

		char part_name[3];
		_part_name(part_name, part_idx);
		if (_file_storage_rw_file(storage, part_name, offset, count, buf, is_write))
			return 1;

		sector      += count;
		num_sectors -= count;
		buf         += (u64)count << 9;
	}

	return 0;
}

file_storage_t *file_storage_init(const char *dir_path)
{
	file_storage_t *storage = zalloc(sizeof(file_storage_t));

	storage->dir_len = strlen(dir_path);
	if (storage->dir_len + sizeof(storage->open_name) <= sizeof(storage->path))
	{
		strcpy(storage->path, dir_path);

		if (!_file_storage_open(storage, "00"))
			storage->part_sectors = f_size(&storage->fp) >> 9;

		if (storage->part_sectors)
			return storage;
	}

	file_storage_end(storage);

	return NULL;
}

void file_storage_end(file_storage_t *storage)
{
	if (!storage)
		return;

	if (storage->is_open)
		f_close(&storage->fp);

	free(storage);
}

int file_storage_read(file_storage_t *storage, const char *name, u32 sector, u32 num_sectors, void *buf)
{
	return _file_storage_rw(storage, name, sector, num_sectors, buf, false);
}

int file_storage_write(file_storage_t *storage, const char *name, u32 sector, u32 num_sectors, void *buf)
{
	return _file_storage_rw(storage, name, sector, num_sectors, buf, true);
}

u32 file_storage_get_size(file_storage_t *storage)
{
	u32 total_sectors = 0;

	for (u32 i = 0; storage && i < 100; i++)
	{
		char part_name[3];
		_part_name(part_name, i);
		if (_file_storage_open(storage, part_name))
			break;

		total_sectors += f_size(&storage->fp) >> 9;
	}

	return total_sectors;
}
