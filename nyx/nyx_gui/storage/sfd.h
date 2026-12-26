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

#ifndef _SFD_H
#define _SFD_H

#include <bdk.h>
#include <storage/file_based_storage.h>

// FatFs drive "sfd:". It's used to format any part of a storage, or files. For eMMC it's always a part of GPP.
void sfd_init(sdmmc_storage_t *storage, u32 offset, u32 num_sectors);
void sfd_init_file_based(file_storage_t *files);
void sfd_end();

// Formats it as FAT32 with the biggest possible cluster size. Returns a FatFs error.
int  sfd_format(const char *label, bool is_partition, bool no_boot_storage);

u32  sfd_get_size();
int  sfd_read(u32 sector, u32 num_sectors, void *buf);
int  sfd_write(u32 sector, u32 num_sectors, void *buf);

#endif
