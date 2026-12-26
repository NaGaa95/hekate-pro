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

#include <storage/mbr_gpt.h>
#include <utils/util.h>

#define GPT_NAME_LEN ARRAY_SIZE(((gpt_entry_t *)0)->name)

bool mbr_has_gpt(const mbr_t *mbr)
{
	for (u32 i = 0; i < 4; i++)
		if (mbr->partitions[i].type == 0xEE)
			return true;

	return false;
}

void gpt_get_name(char *name, const gpt_entry_t *entry)
{
	for (u32 i = 0; i < GPT_NAME_LEN; i++)
		name[i] = entry->name[i];
	name[GPT_NAME_LEN] = 0;
}

void gpt_set_name(gpt_entry_t *entry, const char *name)
{
	memset(entry->name, 0, sizeof(entry->name));
	for (u32 i = 0; i < GPT_NAME_LEN && name[i]; i++)
		entry->name[i] = name[i];
}

s32 gpt_find_part(const gpt_t *gpt, const char *name, s32 prev)
{
	const u32 num_entries = MIN(gpt->header.num_part_ents, ARRAY_SIZE(gpt->entries));

	for (u32 i = prev + 1; i < num_entries; i++)
	{
		char entry_name[GPT_NAME_LEN + 1];
		gpt_get_name(entry_name, &gpt->entries[i]);
		if (!strncmp(entry_name, name, strlen(name)))
			return i;
	}

	return -1;
}
