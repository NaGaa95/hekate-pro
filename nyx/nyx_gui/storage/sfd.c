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

#include "sfd.h"
#include <libs/fatfs/ff.h>

static sdmmc_storage_t *sfd_storage = NULL;
static file_storage_t  *sfd_files   = NULL;
static u32 sfd_offset = 0;
static u32 sfd_size   = 0;

void sfd_init(sdmmc_storage_t *storage, u32 offset, u32 num_sectors)
{
	sfd_storage = storage;
	sfd_files   = NULL;
	sfd_offset  = offset;
	sfd_size    = num_sectors;
}

void sfd_init_file_based(file_storage_t *files)
{
	sfd_storage = NULL;
	sfd_files   = files;
	sfd_offset  = 0;
	sfd_size    = file_storage_get_size(files);
}

void sfd_end()
{
	sfd_init(NULL, 0, 0);
}

int sfd_format(const char *label, bool is_partition, bool no_boot_storage)
{
	u8 *buf = malloc(SZ_4M);
	int res = FR_MKFS_ABORTED;

	for (u32 cluster_size = SZ_64K; res && cluster_size >= SZ_4K; cluster_size /= 2)
		res = f_mkfs("sfd:", is_partition ? FM_FAT32 | FM_SFD : FM_FAT32, cluster_size, buf, SZ_4M);
	free(buf);

	if (res)
		return res;

	FATFS *fs = zalloc(sizeof(FATFS));
	res = f_mount(fs, "sfd:", 1);

	if (!res)
	{
		// It's fine if the label is not valid.
		char drive_label[48];
		strcpy(drive_label, "sfd:");
		strcat(drive_label, label);
		f_setlabel(drive_label);
	}

	if (!res && no_boot_storage)
	{
		FIL fp;
		res = f_open(&fp, "sfd:.no_boot_storage", FA_CREATE_ALWAYS | FA_WRITE);
		if (!res)
			res = f_close(&fp);
	}

	f_unmount("sfd:");
	free(fs);

	return res;
}

u32 sfd_get_size()
{
	return sfd_size;
}

int sfd_read(u32 sector, u32 num_sectors, void *buf)
{
	if ((u64)sector + num_sectors > sfd_size)
		return 1;

	sector += sfd_offset;

	if (sfd_files)
		return file_storage_read(sfd_files, NULL, sector, num_sectors, buf);
	else if (sfd_storage == &emmc_storage)
		return emmc_hw_part_read(EMMC_GPP, sector, num_sectors, buf);
	else
		return sdmmc_storage_read(sfd_storage, sector, num_sectors, buf);
}

int sfd_write(u32 sector, u32 num_sectors, void *buf)
{
	if ((u64)sector + num_sectors > sfd_size)
		return 1;

	sector += sfd_offset;

	if (sfd_files)
		return file_storage_write(sfd_files, NULL, sector, num_sectors, buf);
	else if (sfd_storage == &emmc_storage)
		return emmc_hw_part_write(EMMC_GPP, sector, num_sectors, buf);
	else
		return sdmmc_storage_write(sfd_storage, sector, num_sectors, buf);
}
