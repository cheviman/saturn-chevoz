/*
 * Name:         buffer.c
 * Description:  The 200-sector buffer, the 24 partitions and the 24 filters (spec/cdblock/buffer.md, "The model")
 *               (#180).
 * Version:      0.1.0
 * Created:      26-12-2026
 * Modified:     26-12-2026
 * Author:       Sebastian Toyos
 */
#include "cdfw.h"

uint8_t *cdfw_slot(uint8_t slot)
{
	return hal_dram() + DRAM_SLOTS + (uint32_t)slot * SECTOR_BYTES;
}

void cdfw_init_filter(uint8_t n)
{
	cdfw_filter *f = &cdfw.filter[n];
	f->start = f->count = 0;
	f->mode = f->channel = f->file = 0;
	f->submode_mask = f->submode = f->coding_mask = f->coding = 0;
}

/* The startup state (buffer.md, "Filters and partitions"), with the values 53 and 56 read. */
void cdfw_buffer_reset(void)
{
	int i;
	/* Every slot but the two the read holds. The sector's interrupt swaps them: read with it in between, both reads
	 * give one slot and the other goes to the free list, to be filled while a partition holds it. A swap after the
	 * two reads leaves the same two. */
	const uint32_t was = hal_irq_off();
	const uint8_t intake = hal_read_slot(&cdfw.intake);
	const uint8_t spare = hal_read_slot(&cdfw.spare);
	hal_irq_restore(was);
	cdfw.free_head = NONE;
	for (i = SLOTS - 1; i >= 0; i--)
		if (i != intake && i != spare)
		{
			cdfw.next[i] = cdfw.free_head;
			cdfw.free_head = (uint8_t)i;
		}
	cdfw.free_count = SECTORS;
	cdfw.filed = 0;
	for (i = 0; i < PARTITIONS; i++)
	{
		cdfw.head[i] = cdfw.tail[i] = NONE;
		cdfw.count[i] = 0;
	}
	for (i = 0; i < FILTERS; i++)
	{
		cdfw_init_filter((uint8_t)i);
		cdfw.filter[i].true_out = (uint8_t)i;
		cdfw.filter[i].false_out = NONE;
	}
	cdfw.drive_conn = NONE;
	cdfw.last_dest = NONE;
	cdfw.get_length = cdfw.put_length = 0;
	cdfw.actual_size = 0;
	cdfw.search_pos = 0;
	cdfw.search_part = 0;
	cdfw.search_fad = 0;
}

uint8_t cdfw_alloc(void)
{
	const uint8_t slot = cdfw.free_head;
	if (slot != NONE)
	{
		cdfw.free_head = cdfw.next[slot];
		cdfw.next[slot] = NONE;
		cdfw.free_count--;
	}
	return slot;
}

void cdfw_free(uint8_t slot)
{
	cdfw.next[slot] = cdfw.free_head;
	cdfw.free_head = slot;
	cdfw.free_count++;
}

/* At the end of the partition. The sector that makes the count 200 sets BFUL (buffer.md, "The buffer"). */
void cdfw_append(uint8_t part, uint8_t slot)
{
	cdfw.next[slot] = NONE;
	if (cdfw.head[part] == NONE)
		cdfw.head[part] = slot;
	else
		cdfw.next[cdfw.tail[part]] = slot;
	cdfw.tail[part] = slot;
	cdfw.count[part]++;
	if (++cdfw.filed == SECTORS)
		hal_hirq(HIRQ_BFUL);
}

uint8_t cdfw_slot_at(uint8_t part, uint8_t pos)
{
	uint8_t slot = cdfw.head[part];
	while (pos--)
		slot = cdfw.next[slot];
	return slot;
}

void cdfw_unlink(uint8_t part, uint8_t pos, uint8_t n)
{
	const uint8_t before = pos ? cdfw_slot_at(part, (uint8_t)(pos - 1)) : NONE;
	uint8_t slot = pos ? cdfw.next[before] : cdfw.head[part];
	uint8_t i;
	for (i = 0; i < n; i++)
		slot = cdfw.next[slot];
	if (before == NONE)
		cdfw.head[part] = slot;
	else
		cdfw.next[before] = slot;
	if (slot == NONE)
		cdfw.tail[part] = before;
	cdfw.count[part] = (uint8_t)(cdfw.count[part] - n);
	cdfw.filed = (uint8_t)(cdfw.filed - n);
}

static uint32_t bcd(uint8_t b)
{
	return (uint32_t)(b >> 4) * 10 + (b & 0x0f);
}

/* The frame address the header says (bytes 12-14, BCD MSF); a header left as zeros is frame 0. */
uint32_t cdfw_header_fad(const uint8_t *s)
{
	return bcd(s[12]) * 4500 + bcd(s[13]) * 75 + bcd(s[14]);
}

/* What a filter tests (buffer.md). The subheader counts only in mode 2. */
static int passes(const cdfw_filter *f, const uint8_t *s)
{
	const int mode2 = s[15] == 2;
	const uint8_t file = mode2 ? s[16] : 0, channel = mode2 ? s[17] : 0;
	const uint8_t submode = mode2 ? s[18] : 0, coding = mode2 ? s[19] : 0;
	int all = 1;
	if (f->mode & 0x40)
	{
		const uint32_t fad = cdfw_header_fad(s);
		if (fad < f->start || fad - f->start >= f->count)
			return 0;
	}
	if (!(f->mode & 0x0f))
		return 1;
	if ((f->mode & 0x01) && file != f->file)
		all = 0;
	if ((f->mode & 0x02) && channel != f->channel)
		all = 0;
	if ((f->mode & 0x04) && (submode & f->submode_mask) != f->submode)
		all = 0;
	if ((f->mode & 0x08) && (coding & f->coding_mask) != f->coding)
		all = 0;
	return (f->mode & 0x10) ? !all : all;
}

/* The chain from a filter (buffer.md, "How a sector travels"). Each filter has one source, so no chain loops back;
 * the bound holds it all the same. */
int cdfw_route(uint8_t filter, const uint8_t *sector)
{
	int steps;
	for (steps = 0; steps < FILTERS && filter != NONE; steps++)
	{
		const cdfw_filter *f = &cdfw.filter[filter];
		if (passes(f, sector))
			return f->true_out == NONE ? -1 : f->true_out;
		filter = f->false_out;
	}
	return -1;
}

void cdfw_file(uint8_t filter, uint8_t slot)
{
	const int part = cdfw_route(filter, cdfw_slot(slot));
	if (part < 0)
		cdfw_free(slot);
	else
		cdfw_append((uint8_t)part, slot);
}

/* A filter's input has one source: the drive or a false output (buffer.md). */
void cdfw_disconnect_input(uint8_t filter)
{
	int i;
	if (cdfw.drive_conn == filter)
		cdfw.drive_conn = NONE;
	for (i = 0; i < FILTERS; i++)
		if (cdfw.filter[i].false_out == filter)
			cdfw.filter[i].false_out = NONE;
}

/* What a get sends of a sector at the get length (buffer.md, "Sector layout"). */
uint16_t cdfw_get_span(const uint8_t *s, uint16_t *offset)
{
	switch (cdfw.get_length)
	{
	case 1:
		*offset = 16;
		return 2336 / 2;
	case 2:
		*offset = 12;
		return 2340 / 2;
	case 3:
		*offset = 0;
		return 2352 / 2;
	default:
		if (s[15] == 1)
		{
			*offset = 16;
			return 2048 / 2;
		}
		*offset = 24;
		return (s[15] == 2 && (s[18] & 0x20)) ? 2324 / 2 : 2048 / 2;
	}
}
