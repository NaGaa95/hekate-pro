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

#ifndef _FILE_BASED_STORAGE_H
#define _FILE_BASED_STORAGE_H

#include <libs/fatfs/ff.h>
#include <utils/types.h>

// A storage that's split into the files 00, 01, etc. An emuMMC also has BOOT0 and BOOT1.
typedef struct _file_storage_t
{
	FIL  fp;
	bool is_open;
	char open_name[8];
	u32  part_sectors; // Size of 00. All but the last one have the same size.
	u32  dir_len;
	char path[0x100];
} file_storage_t;

// The path has to end with a slash. Returns NULL on failure.
file_storage_t *file_storage_init(const char *dir_path);
void file_storage_end(file_storage_t *storage);

// Use NULL as name to access the split files. Returns 0 on success.
int  file_storage_read(file_storage_t *storage, const char *name, u32 sector, u32 num_sectors, void *buf);
int  file_storage_write(file_storage_t *storage, const char *name, u32 sector, u32 num_sectors, void *buf);

u32  file_storage_get_size(file_storage_t *storage);

#endif
