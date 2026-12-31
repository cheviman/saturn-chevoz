/*
 * Name:         commands.c
 * Description:  The selector commands of spec/cdblock/buffer.md: 30-32, 40-48, 50-56 and 60 (#180). A setting or a
 *               search is carried out after its answer (cdfw_run_pending).
 * Version:      0.1.0
 * Created:      26-12-2026
 * Modified:     26-12-2026
 * Author:       Sebastian Toyos
 */
#include "cdfw.h"

static void answer4(uint16_t a, uint16_t b, uint16_t c, uint16_t d)
{
	uint16_t cr[4];
	cr[0] = a;
	cr[1] = b;
	cr[2] = c;
	cr[3] = d;
	cdfw_answer(cr);
}

/* CR1 of the answers that carry their own fields: the plain status code and a byte. */
static uint16_t head(uint8_t low)
{
	return (uint16_t)(cdfw.report.status << 8 | low);
}

/* The position and count of 52, 61-63, 65 and 66 (buffer.md, "The commands"): 1 when they hold. */
int cdfw_range(uint8_t part, uint16_t pos, uint16_t count, uint8_t *first, uint8_t *n)
{
	const uint16_t held = cdfw.count[part];
	if (!held)
		return 0;
	if (pos == 0xffff)
		pos = (uint16_t)(held - 1);
	if (pos >= held)
		return 0;
	if (count == 0xffff)
		count = (uint16_t)(held - pos);
	if (!count || count > held - pos)
		return 0;
	*first = (uint8_t)pos;
	*n = (uint8_t)count;
	return 1;
}

static void queue(const uint16_t cr[4])
{
	int i;
	if (cdfw.pending.command)
	{
		const uint8_t held = cdfw.pending.command;
		/* A 30 right behind a 44, 46 or 48 is taken and carried out after it (buffer.md, "The commands"). */
		if ((cr[0] >> 8) == 0x30 && (held == 0x44 || held == 0x46 || held == 0x48) && !cdfw.pending.connect)
		{
			cdfw.pending.connect = 1;
			cdfw.pending.connect_cr3 = cr[2];
			cdfw_answer_status(0);
			return;
		}
		cdfw_wait();
		return;
	}
	cdfw.pending.command = (uint8_t)(cr[0] >> 8);
	for (i = 0; i < 4; i++)
		cdfw.pending.cr[i] = cr[i];
	cdfw_answer_status(0);
}

static void calculate_size(uint8_t part, uint8_t first, uint8_t n)
{
	uint8_t slot = cdfw_slot_at(part, first);
	uint32_t words = 0;
	uint16_t offset;
	while (n--)
	{
		words += cdfw_get_span(cdfw_slot(slot), &offset);
		slot = cdfw.next[slot];
	}
	cdfw.actual_size = words;
	/* At get length 0 only, the computation takes the partition's reader. */
	if (cdfw.get_length == 0 && cdfw.xfer.part == part)
		cdfw_cut_get();
}

static void search(uint8_t part, uint16_t pos, uint32_t target)
{
	uint8_t slot;
	uint16_t at;
	uint16_t found = 0xffff;
	uint32_t best = 0;
	if (pos == 0xffff && cdfw.count[part])
		pos = (uint16_t)(cdfw.count[part] - 1);
	slot = cdfw.head[part];
	for (at = 0; slot != NONE; at++, slot = cdfw.next[slot])
	{
		uint32_t fad;
		if (at < pos)
			continue;
		fad = cdfw_header_fad(cdfw_slot(slot));
		if (fad == target)
		{
			found = at;
			best = fad;
			break;
		}
		if (fad < target && (found == 0xffff || fad > best))
		{
			found = at;
			best = fad;
		}
	}
	cdfw.search_part = part;
	cdfw.search_pos = found;
	cdfw.search_fad = best;
}

void cdfw_empty_partition(uint8_t part)
{
	uint8_t slot = cdfw.head[part];
	cdfw_unlink(part, 0, cdfw.count[part]);
	while (slot != NONE)
	{
		const uint8_t next = cdfw.next[slot];
		cdfw_free(slot);
		slot = next;
	}
}

static void reset_selector(uint8_t flags, uint8_t part)
{
	int i;
	if (!flags)
	{
		cdfw_empty_partition(part);
		return;
	}
	if (flags & 0x04)
		for (i = 0; i < PARTITIONS; i++)
			cdfw_empty_partition((uint8_t)i);
	if (flags & 0x08)
	{
		cdfw_cut_get();
		cdfw_cut_job();
	}
	for (i = 0; i < FILTERS; i++)
	{
		cdfw_filter *f = &cdfw.filter[i];
		if (flags & 0x10)
			cdfw_init_filter((uint8_t)i);
		if (flags & 0x20)
			f->false_out = NONE;
		if (flags & 0x40)
			f->true_out = (uint8_t)i;
		if (flags & 0x80)
			f->false_out = NONE;
	}
	if (flags & 0x20)
	{
		cdfw.drive_conn = NONE;
		/* The destination of a copy or move loses its input. */
		cdfw_cut_job();
	}
}

/* The setting or search taken by the last command, then ESEL. */
void cdfw_run_pending(void)
{
	const uint16_t *cr = cdfw.pending.cr;
	const uint8_t code = cdfw.pending.command;
	uint8_t n, first, count;
	if (!code)
		return;
	n = (uint8_t)(cr[2] >> 8);   /* the filter or the partition */
	switch (code)
	{
	case 0x30:
		if (n == NONE)
			cdfw.drive_conn = NONE;
		else
		{
			if (cdfw.job.kind && cdfw.job.filter == n)
				cdfw_cut_job();
			cdfw_disconnect_input(n);
			cdfw.drive_conn = n;
		}
		break;
	case 0x40:
		cdfw.filter[n].start = (uint32_t)(cr[0] & 0xff) << 16 | cr[1];
		cdfw.filter[n].count = (uint32_t)(cr[2] & 0xff) << 16 | cr[3];
		break;
	case 0x42:
		cdfw.filter[n].channel = (uint8_t)cr[0];
		cdfw.filter[n].submode_mask = (uint8_t)(cr[1] >> 8);
		cdfw.filter[n].coding_mask = (uint8_t)cr[1];
		cdfw.filter[n].file = (uint8_t)cr[2];
		cdfw.filter[n].submode = (uint8_t)(cr[3] >> 8);
		cdfw.filter[n].coding = (uint8_t)cr[3];
		break;
	case 0x44:
		if (cr[0] & 0x80)
			cdfw_init_filter(n);
		else
			cdfw.filter[n].mode = (uint8_t)cr[0];
		break;
	case 0x46:
		if (cr[0] & 0x01)
			cdfw.filter[n].true_out = (uint8_t)(cr[1] >> 8);
		if (cr[0] & 0x02)
		{
			const uint8_t to = (uint8_t)cr[1];
			if (to != NONE)
			{
				if (cdfw.job.kind && cdfw.job.filter == to)
					cdfw_cut_job();
				cdfw_disconnect_input(to);
			}
			cdfw.filter[n].false_out = to;
		}
		break;
	case 0x48:
		reset_selector((uint8_t)cr[0], n);
		break;
	case 0x52:
		/* The partition is read now, shortly after the answer. A range that no longer holds keeps the size. */
		if (cdfw_range(n, cr[1], cr[3], &first, &count))
			calculate_size(n, first, count);
		break;
	case 0x55:
		search(n, cr[1], (uint32_t)(cr[2] & 0xff) << 16 | cr[3]);
		break;
	}
	cdfw.pending.command = 0;
	if (cdfw.pending.connect)
	{
		/* Taken next, with an ESEL of its own. */
		cdfw.pending.connect = 0;
		cdfw.pending.command = 0x30;
		cdfw.pending.cr[2] = cdfw.pending.connect_cr3;
	}
	hal_hirq(HIRQ_ESEL);
}

void cdfw_selector_command(const uint16_t cr[4])
{
	const uint8_t code = (uint8_t)(cr[0] >> 8);
	const uint8_t n = (uint8_t)(cr[2] >> 8);
	const cdfw_filter *f;
	uint8_t first, count;

	switch (code)
	{
	case 0x30:
		if (n >= FILTERS && n != NONE)
			cdfw_reject();
		else
			queue(cr);
		return;
	case 0x31:
		answer4(head(0), 0, (uint16_t)(cdfw.drive_conn << 8), 0);
		return;
	case 0x32:
		answer4(head(0), 0, (uint16_t)(cdfw.last_dest << 8), 0);
		return;
	case 0x50:
		answer4(head(0), cdfw.free_count, PARTITIONS << 8, SECTORS);
		return;
	case 0x53:
		answer4(head((uint8_t)(cdfw.actual_size >> 16)), (uint16_t)cdfw.actual_size, 0, 0);
		return;
	case 0x56:
		answer4(head(0), cdfw.search_pos, (uint16_t)(cdfw.search_part << 8 | ((cdfw.search_fad >> 16) & 0xff)),
		        (uint16_t)cdfw.search_fad);
		return;
	case 0x60:
	{
		const uint8_t get = (uint8_t)cr[0], put = (uint8_t)(cr[1] >> 8);
		if ((get > 3 && get != 0xff) || (put > 3 && put != 0xff))
		{
			cdfw_reject();
			return;
		}
		if (get != 0xff)
			cdfw.get_length = get;
		if (put != 0xff)
			cdfw.put_length = put;
		hal_hirq(HIRQ_ESEL);   /* set before CMOK (buffer.md, 0x60) */
		cdfw_answer_status(0);
		return;
	}
	case 0x46:
		if (n >= FILTERS
		    || ((cr[0] & 0x01) && (cr[1] >> 8) >= PARTITIONS && (cr[1] >> 8) != NONE)
		    || ((cr[0] & 0x02) && (cr[1] & 0xff) >= FILTERS && (cr[1] & 0xff) != NONE))
			cdfw_reject();
		else
			queue(cr);
		return;
	case 0x48:
		if (!(cr[0] & 0xff) && n >= PARTITIONS)
			cdfw_reject();
		else
			queue(cr);
		return;
	}

	/* The rest name a filter or a partition in CR3. */
	if (n >= FILTERS)
	{
		cdfw_reject();
		return;
	}
	f = &cdfw.filter[n];
	switch (code)
	{
	case 0x40: case 0x42: case 0x44:
		queue(cr);
		break;
	case 0x41:
		answer4(head((uint8_t)(f->start >> 16)), (uint16_t)f->start, (uint16_t)(n << 8 | ((f->count >> 16) & 0xff)),
		        (uint16_t)f->count);
		break;
	case 0x43:
		answer4(head(f->channel), (uint16_t)(f->submode_mask << 8 | f->coding_mask), (uint16_t)(n << 8 | f->file),
		        (uint16_t)(f->submode << 8 | f->coding));
		break;
	case 0x45:
		answer4(head(f->mode), 0, (uint16_t)(n << 8), 0);
		break;
	case 0x47:
		answer4(head(0), (uint16_t)(f->true_out << 8 | f->false_out), (uint16_t)(n << 8), 0);
		break;
	case 0x51:
		answer4(head(0), 0, 0, cdfw.count[n]);
		break;
	case 0x52:
		if (!cdfw_range(n, cr[1], cr[3], &first, &count))
			cdfw_wait();
		else
			queue(cr);
		break;
	case 0x54:
		if (!cdfw_range(n, cr[1], 1, &first, &count))
			cdfw_wait();
		else
		{
			const uint8_t *s = cdfw_slot(cdfw_slot_at(n, first));
			const uint32_t fad = cdfw_header_fad(s);
			const int mode2 = s[15] == 2;
			answer4(head((uint8_t)(fad >> 16)), (uint16_t)fad,
			        mode2 ? (uint16_t)(s[16] << 8 | s[17]) : 0, mode2 ? (uint16_t)(s[18] << 8 | s[19]) : 0);
		}
		break;
	case 0x55:
		if (!cdfw_range(n, cr[1], 1, &first, &count))
			cdfw_wait();
		else
			queue(cr);
		break;
	default:
		cdfw_reject();
		break;
	}
}
