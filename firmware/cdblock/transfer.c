/*
 * Name:         transfer.c
 * Description:  The data commands of spec/cdblock (interface.md section 7 and 06; buffer.md 61-67): the transfers
 *               on DMA channel 1, delete, copy and move (#180).
 * Version:      0.1.0
 * Created:      26-12-2026
 * Modified:     26-12-2026
 * Author:       Sebastian Toyos
 */
#include "cdfw.h"

/* A put clears bytes 0-23 of each sector, then takes its words at the put length (buffer.md, "Sector layout"). */
static uint16_t put_span(uint16_t *offset)
{
	switch (cdfw.put_length)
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
		*offset = 24;
		return 2048 / 2;
	}
}

static uint8_t *block_of(int at, uint16_t *words)
{
	cdfw_xfer *x = &cdfw.xfer;
	uint8_t *s;
	uint16_t offset;
	if (x->kind == XFER_BLOCK)
	{
		*words = x->block_words;
		return hal_dram() + x->block_at;
	}
	s = cdfw_slot(x->list[at]);
	*words = x->kind == XFER_PUT ? put_span(&offset) : cdfw_get_span(s, &offset);
	return s + offset;
}

/* The sector after the one the channel is on, worked out ahead: the end's handler has only to write it. */
static void look_ahead(void)
{
	cdfw_xfer *x = &cdfw.xfer;
	if (x->at + 1 < x->limit)
	{
		uint16_t words;
		x->next = block_of(x->at + 1, &words);
		x->next_words = words;
	}
}

/* The answer is out: the channel is armed on the first sector, then DRDY (interface.md, 7.1). */
static void start(void)
{
	cdfw_xfer *x = &cdfw.xfer;
	uint16_t words;
	uint8_t *p = block_of(x->at, &words);
	uint32_t was;
	x->block = words;
	look_ahead();
	was = hal_irq_off();
	x->running = 1;
	hal_xfer_begin(x->kind == XFER_PUT, p, words);
	hal_irq_restore(was);
	hal_hirq(HIRQ_DRDY);
}

/* DMA channel 1's end: the next sector at once, as the host goes on reading what the FIFO holds, or the transfer's
 * end. The data commands stay refused until 06. */
void cdfw_isr_xfer(void)
{
	cdfw_xfer *x = &cdfw.xfer;
	const int from_host = x->kind == XFER_PUT;
	if (!x->running || !hal_xfer_block_done())
		return;
	if (x->at + 1 >= x->limit)
	{
		x->moved += x->block;
		x->block = 0;
		x->at++;
		x->running = 0;
		hal_xfer_drain(from_host);
		return;
	}
	hal_xfer_next(from_host, x->next, x->next_words);
	x->moved += x->block;
	x->block = x->next_words;
	x->at++;
	look_ahead();
}

/* The get sends the sector it is on and the one after, then nothing, and 06 answers ffffff (buffer.md, 0x61). */
void cdfw_cut_get(void)
{
	cdfw_xfer *x = &cdfw.xfer;
	if (x->kind != XFER_GET && x->kind != XFER_GET_DELETE)
		return;
	{
		const uint32_t was = hal_irq_off();
		if (x->limit > x->at + 2)
			x->limit = (uint8_t)(x->at + 2);
		x->error = 1;
		hal_irq_restore(was);
	}
}

/* A move cut short frees what it had not filed (buffer.md, 0x66). */
void cdfw_cut_job(void)
{
	cdfw_job *j = &cdfw.job;
	if (j->kind == JOB_NONE)
		return;
	if (j->kind == JOB_MOVE)
		while (j->at < j->n)
			cdfw_free(j->list[j->at++]);
	j->kind = JOB_NONE;
	j->result = 1;
	hal_hirq(HIRQ_ECPY);
}

/* A get or a delete becomes its partition's reader: the reader of another loses (buffer.md, 0x61 and 0x62). */
void cdfw_reader_taken(uint8_t part)
{
	if (cdfw.xfer.part != part)
		cdfw_cut_get();
	if (cdfw.job.kind && cdfw.job.part == part)
		cdfw_cut_job();
}

/* One sector a turn, so that 67 sees the copy or move running. */
void cdfw_job_step(void)
{
	cdfw_job *j = &cdfw.job;
	if (j->kind == JOB_NONE)
		return;
	if (j->at < j->n)
	{
		const uint8_t from = j->list[j->at++];
		if (j->kind == JOB_MOVE)
			cdfw_file(j->filter, from);
		else
		{
			const int part = cdfw_route(j->filter, cdfw_slot(from));
			if (part >= 0)
			{
				const uint8_t to = cdfw_alloc();
				const uint8_t *src = cdfw_slot(from);
				uint8_t *dst;
				int i;
				if (to == NONE)
				{
					cdfw_cut_job();
					return;
				}
				dst = cdfw_slot(to);
				for (i = 0; i < SECTOR_BYTES; i++)
				{
					dst[i] = src[i];
				}
				cdfw_append((uint8_t)part, to);
			}
		}
		return;
	}
	j->kind = JOB_NONE;
	hal_hirq(HIRQ_ECPY);
}

/* 04's reset closes an open transfer and drops a copy or move; the buffer is emptied after it. */
void cdfw_xfer_close(void)
{
	cdfw_xfer *x = &cdfw.xfer;
	{
		const uint32_t was = hal_irq_off();
		if (x->kind != XFER_NONE)
			hal_xfer_end(x->kind == XFER_PUT);
		x->kind = XFER_NONE;
		x->running = 0;
		hal_irq_restore(was);
	}
	cdfw.job.kind = JOB_NONE;
	cdfw.job.result = 0;
}

/* 06: the words the channel moved (those in the FIFO ahead of the host included), then the transfer's effect and
 * EHST for a sector transfer (interface.md, 0x06). */
static void end_transfer(void)
{
	cdfw_xfer *x = &cdfw.xfer;
	const uint8_t kind = x->kind;
	uint32_t words = 0xffffff;
	uint16_t cr[4];
	int i;

	if (kind != XFER_NONE)
	{
		const uint32_t was = hal_irq_off();
		const uint16_t left = hal_xfer_end(kind == XFER_PUT);
		words = x->moved;
		if (x->running)
			words += (uint32_t)(x->block - left);
		if (x->error)
			words = 0xffffff;
		x->running = 0;
		x->kind = XFER_NONE;
		hal_irq_restore(was);
	}
	cr[0] = (uint16_t)(cdfw.report.status << 8 | ((words >> 16) & 0xff));
	cr[1] = (uint16_t)words;
	cr[2] = cr[3] = 0;
	cdfw_answer(cr);
	switch (kind)
	{
	case XFER_GET_DELETE:
		for (i = 0; i < x->n; i++)
			cdfw_free(x->list[i]);
		hal_hirq(HIRQ_EHST);
		break;
	case XFER_PUT:
		for (i = 0; i < x->n; i++)
			cdfw_file(x->filter, x->list[i]);
		hal_hirq(HIRQ_EHST);
		break;
	case XFER_GET:
		hal_hirq(HIRQ_EHST);
		break;
	}
}

static void get(uint8_t part, uint8_t first, uint8_t n, int delete_after)
{
	cdfw_xfer *x = &cdfw.xfer;
	uint8_t slot = cdfw_slot_at(part, first);
	int i;
	cdfw_reader_taken(part);
	x->kind = (uint8_t)(delete_after ? XFER_GET_DELETE : XFER_GET);
	x->part = part;
	x->error = 0;
	x->moved = 0;
	x->at = 0;
	x->n = x->limit = n;
	for (i = 0; i < n; i++)
	{
		x->list[i] = slot;
		slot = cdfw.next[slot];
	}
	if (delete_after)
		cdfw_unlink(part, first, n);
	cdfw_answer_status(ST_DTREQ);
	start();
}

/* A transfer of words in the DRAM to the host: the TOC, file records, the Q. The answer's CR2 is `said`. */
void cdfw_get_block(uint32_t at, uint16_t words, uint16_t said)
{
	cdfw_xfer *x = &cdfw.xfer;
	uint16_t cr[4] = { 0, 0, 0, 0 };
	x->kind = XFER_BLOCK;
	x->part = NONE;
	x->error = 0;
	x->moved = 0;
	x->at = 0;
	x->n = x->limit = 1;
	x->block_at = at;
	x->block_words = words;
	cr[0] = (uint16_t)((ST_DTREQ | cdfw.report.status) << 8);
	cr[1] = said;
	cdfw_answer(cr);
	start();
}

/* 02 (play.md): the TOC's 102 longs. Accepted with the tray open or no disc, when they are all ones. */
static void get_toc(void)
{
	const uint8_t status = cdfw.report.status;
	if (cdfw.xfer.kind || ((!cdfw.drive.disc_known || cdfw.play.startup) && status != ST_OPEN && status != ST_NODISC))
		cdfw_wait();
	else
	{
		cdfw_play_lose();
		cdfw_get_block(DRAM_TOC, TOC_WORDS, TOC_WORDS);
	}
}

/* 20 (play.md): the Q as five words. R-W packs are not collected (//? the decoder's subcode interrupt is not set up),
 * so there is never one to give. */
static void get_subcode(uint8_t type)
{
	uint8_t *q = hal_dram() + DRAM_SUBCODE;
	const uint8_t status = cdfw.report.status;

	if (!type)
		cdfw_play_lose();
	int i;

	if (type > 1)
		cdfw_reject();
	else if (cdfw.xfer.kind)
		cdfw_wait();
	else if (type == 1)
	{
		const uint16_t none[4] = { (uint16_t)((ST_WAIT | status) << 8), 0, 0, 0 };
		cdfw_answer(none);
	}
	else
	{
		if (!cdfw.report.valid)
			for (i = 0; i < 10; i++)
				q[i] = 0xff;
		else
		{
			const uint32_t rel = cdfw.play.rel, fad = cdfw.report.fad;
			q[0] = cdfw.report.ctrl_adr;
			q[1] = cdfw.report.track;
			q[2] = cdfw.report.index;
			q[3] = (uint8_t)(rel >> 16);
			q[4] = (uint8_t)(rel >> 8);
			q[5] = (uint8_t)rel;
			q[6] = 0;
			q[7] = (uint8_t)(fad >> 16);
			q[8] = (uint8_t)(fad >> 8);
			q[9] = (uint8_t)fad;
		}
		cdfw_get_block(DRAM_SUBCODE, 5, 5);
	}
}

static void put(uint8_t filter, uint8_t n)
{
	cdfw_xfer *x = &cdfw.xfer;
	int i, k;
	if (cdfw.job.kind && cdfw.job.filter == filter)
		cdfw_cut_job();
	cdfw_disconnect_input(filter);
	x->kind = XFER_PUT;
	x->filter = filter;
	x->part = NONE;
	x->error = 0;
	x->moved = 0;
	x->at = 0;
	x->n = x->limit = n;
	for (i = 0; i < n; i++)
	{
		uint8_t *s;
		x->list[i] = cdfw_alloc();
		s = cdfw_slot(x->list[i]);
		for (k = 0; k < 24; k++)
			s[k] = 0;
	}
	cdfw_answer_status(ST_DTREQ);
	start();
}

/* 62: out of the partition and free. A get of this partition goes on with what it was to send when the deleted
 * sectors start at or before the next one, and ends after the next one when they start past it (buffer.md). */
static void delete_sectors(uint8_t part, uint8_t first, uint8_t n)
{
	cdfw_xfer *x = &cdfw.xfer;
	uint8_t slot = cdfw_slot_at(part, first);
	int i;
	cdfw_reader_taken(part);
	if (x->kind == XFER_GET && x->part == part && x->at + 1 < x->limit)
	{
		const uint8_t next = x->list[x->at + 1];
		uint8_t s = cdfw.head[part];
		int at;
		for (at = 0; s != NONE && s != next; at++)
			s = cdfw.next[s];
		if (s == next && first > at)
		{
			x->limit = (uint8_t)(x->at + 2);
			x->error = 1;
		}
	}
	cdfw_unlink(part, first, n);
	for (i = 0; i < n; i++)
	{
		const uint8_t next = cdfw.next[slot];
		cdfw_free(slot);
		slot = next;
	}
}

static void copy_or_move(const uint16_t cr[4], int move)
{
	cdfw_job *j = &cdfw.job;
	const uint8_t filter = (uint8_t)cr[0], part = (uint8_t)(cr[2] >> 8);
	uint8_t first, n, slot;
	int i;
	if (filter >= FILTERS || part >= PARTITIONS)
	{
		cdfw_reject();
		return;
	}
	if (j->kind || !cdfw_range(part, cr[1], cr[3], &first, &n) || (!move && n > cdfw.free_count))
	{
		cdfw_wait();
		return;
	}
	cdfw_disconnect_input(filter);
	/* A copy or move of another partition takes a get's reader. */
	if (cdfw.xfer.part != part)
		cdfw_cut_get();
	j->kind = (uint8_t)(move ? JOB_MOVE : JOB_COPY);
	j->filter = filter;
	j->part = part;
	j->result = 0;
	j->n = n;
	j->at = 0;
	slot = cdfw_slot_at(part, first);
	for (i = 0; i < n; i++)
	{
		j->list[i] = slot;
		slot = cdfw.next[slot];
	}
	if (move)
		cdfw_unlink(part, first, n);
	cdfw_answer_status(0);
}

void cdfw_data_command(const uint16_t cr[4])
{
	const uint8_t code = (uint8_t)(cr[0] >> 8);
	const uint8_t n = (uint8_t)(cr[2] >> 8);
	uint8_t first, count;

	switch (code)
	{
	case 0x02:
		get_toc();
		break;
	case 0x06:
		end_transfer();
		break;
	case 0x20:
		get_subcode((uint8_t)cr[0]);
		break;
	case 0x61:
	case 0x63:
		if (n >= PARTITIONS)
			cdfw_reject();
		else if (cdfw.xfer.kind || !cdfw_range(n, cr[1], cr[3], &first, &count))
			cdfw_wait();
		else
			get(n, first, count, code == 0x63);
		break;
	case 0x62:
		if (n >= PARTITIONS)
			cdfw_reject();
		else if (!cdfw_range(n, cr[1], cr[3], &first, &count))
			cdfw_wait();
		else
		{
			cdfw_answer_status(0);
			delete_sectors(n, first, count);
			hal_hirq(HIRQ_EHST);
		}
		break;
	case 0x64:
		if (n >= FILTERS)
			cdfw_reject();
		else if (cdfw.xfer.kind || !cr[3] || cr[3] > cdfw.free_count)
			cdfw_wait();
		else
			put(n, (uint8_t)cr[3]);
		break;
	case 0x65:
		copy_or_move(cr, 0);
		break;
	case 0x66:
		copy_or_move(cr, 1);
		break;
	case 0x67:
	{
		uint16_t out[4] = { 0, 0, 0, 0 };
		out[0] = (uint16_t)(cdfw.report.status << 8 | (cdfw.job.kind ? 0xff : cdfw.job.result));
		cdfw_answer(out);
		break;
	}
	}
}
