/*
 * Name:         files.c
 * Description:  The file system, commands 70 to 75 (spec/cdblock/files.md) (#180): the volume descriptor and the
 *               directories read through filter f into partition f, the table of 256 records, its window, and Read
 *               File. Not here: the descriptor of a disc of several sessions (frame 166 is read).
 * Version:      0.1.0
 * Created:      26-12-2026
 * Modified:     26-12-2026
 * Author:       Sebastian Toyos
 */
#include "cdfw.h"

#define DESCRIPTOR_FAD 166
#define RECORDS 256
#define RECORD 12
#define SECTOR_DATA 2048
#define FIRST_FILE 2
#define ROOT_ID 0xffffffu

#define FS (&cdfw.fs)

static uint8_t *record(uint32_t i)
{
	return hal_dram() + DRAM_FILES + i * RECORD;
}

static uint32_t be32(const uint8_t *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static void put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

/* No table and no root: a disc went, or a reset of the CD block. */
void cdfw_fs_forget(void)
{
	FS->posted = 0;
	FS->request = FS_NONE;
	FS->table = 0;
	FS->root_known = 0;
	FS->count = 0;
	FS->first = 0;
}

/* A request over: the drive paused, then EFLS. */
static void end_request(void)
{
	FS->request = FS_NONE;
	cdfw_play_end_internal();
	/* //? The console's EFLS may come with the drive's pause, not before it: waiting for the pause's report lost it. */
	hal_hirq(HIRQ_EFLS);
}

/* A request dropped by another drive request or by an error of the read: EFLS, and no table after a directory read.
 * //? The specification does not say what a host's play or seek does to a file request under way. */
void cdfw_fs_abort(void)
{
	FS->posted = 0;
	if (FS->request == FS_NONE)
		return;
	if (FS->request != FS_FILE)
		FS->table = 0;
	FS->request = FS_NONE;
	hal_hirq(HIRQ_EFLS);
}

/* A request replaced by another: no EFLS for the old one. */
void cdfw_fs_drop(void)
{
	FS->request = FS_NONE;
}

/* Filter f fed by the drive, into an empty partition f (files.md, "The reads and the filter"). */
static void route_to(uint8_t f)
{
	cdfw_disconnect_input(f);
	cdfw.drive_conn = f;
	cdfw.filter[f].true_out = f;
	cdfw.filter[f].false_out = NONE;
	cdfw_empty_partition(f);
	FS->filter = f;
}

static void set_range(uint32_t start, uint32_t count)
{
	cdfw.filter[FS->filter].start = start;
	cdfw.filter[FS->filter].count = count;
}

static void read_descriptor(void)
{
	FS->request = FS_DESCRIPTOR;
	cdfw.filter[FS->filter].mode = 0;
	set_range(0, 0);
	cdfw_play_read(DESCRIPTOR_FAD);
}

/* The parse of a directory from sector `fad` at `offset`, the record there being file `id`; the records from
 * `want` on fill the table. */
static void read_directory(uint32_t fad, uint16_t offset, uint32_t id, uint32_t want)
{
	FS->request = FS_DIRECTORY;
	FS->sector = fad;
	FS->offset = offset;
	FS->id = id;
	FS->want = want;
	FS->stored = 0;
	set_range(fad, FS->dir_fad + FS->dir_sectors - fad);
	cdfw_play_read(fad);
}

/* A whole directory read from its start: the table anew from record 0, the window at `want`. */
static void read_all(uint32_t fad, uint32_t sectors, uint32_t want, int fresh)
{
	FS->dir_fad = fad;
	FS->dir_sectors = sectors;
	FS->fresh = (uint8_t)fresh;
	cdfw.filter[FS->filter].mode = 0x40;
	if (fresh)
	{
		FS->table = 0;
		FS->count = 0;
		FS->first = 0;
		FS->last = 1;
	}
	if (!sectors)
	{
		FS->table = 1;
		hal_hirq(HIRQ_EFLS);
		return;
	}
	read_directory(fad, 0, 0, want);
}

/* One directory record into the table's format (files.md, "The file table and the window"). */
static void take_record(const uint8_t *d, uint32_t o, uint8_t *to)
{
	const uint8_t *r = d + o;
	const uint32_t length = r[0], name = r[32];
	const uint32_t area = 33 + name + !(name & 1);
	uint8_t attributes = r[25] & 0x02, number = 0;

	if (length > area)
	{
		/* The XA area: its attribute byte and file number, read where they would be even past a short area. */
		if (o + area + 4 < SECTOR_DATA)
			attributes |= r[area + 4] & 0xf8;
		if (o + area + 8 < SECTOR_DATA)
			number = r[area + 8];
	}
	put32(to, be32(r + 6) + 150);
	put32(to + 4, be32(r + 14));
	to[8] = r[26];
	to[9] = r[27];
	to[10] = number;
	to[11] = attributes;
}

/* The records of one sector from FS->offset. Returns 1 when the request is over. */
static int parse(const uint8_t *d)
{
	uint32_t o = FS->offset;
	while (o + 34 <= SECTOR_DATA && d[o])
	{
		const uint32_t length = d[o], id = FS->id;
		if (length < 34 || o + length > SECTOR_DATA)
			break;
		if (id < FIRST_FILE)
		{
			/* "." and ".." stay as they are on a read-on or a read again. */
			if (FS->fresh)
				take_record(d, o, record(id));
		}
		else if (id >= FS->want)
		{
			if (!FS->stored)
			{
				if (!FS->append)
				{
					FS->first = FS->want;
					FS->count = 0;
				}
				FS->stored = 1;
			}
			if (FS->count >= RECORDS - FIRST_FILE)
			{
				/* Full: the next record's place, for a read-on. */
				FS->next_sector = FS->sector;
				FS->next_offset = (uint16_t)o;
				FS->next_id = id;
				FS->last = 0;
				return 1;
			}
			take_record(d, o, record(FIRST_FILE + FS->count));
			FS->count++;
		}
		FS->id++;
		o += length;
	}
	return 0;
}

/* The directory read is over, at its end or with the table full. */
static void directory_done(int at_end)
{
	if (at_end && (FS->stored || FS->fresh))
		FS->last = 1;
	if (FS->fresh && !FS->count)
		FS->first = 0;
	FS->table = 1;
	end_request();
}

/* A sector of the request's read reached partition f. */
void cdfw_fs_delivered(uint8_t part)
{
	const uint8_t *s, *d;
	uint32_t fad;

	if (FS->request == FS_NONE || part != FS->filter)
		return;
	if (FS->request == FS_FILE)
	{
		if (!--FS->left)
			end_request();
		return;
	}
	s = cdfw_slot(cdfw_slot_at(part, 0));
	d = s + (s[15] == 2 ? 24 : 16);
	fad = cdfw_header_fad(s);
	if (FS->request == FS_DESCRIPTOR)
	{
		static const char mark[] = "\001CD001";
		int i, good = fad == DESCRIPTOR_FAD;
		for (i = 0; i < 6; i++)
			good &= d[i] == (uint8_t)mark[i];
		if (good)
		{
			FS->root_fad = be32(d + 156 + 6) + 150;
			FS->root_sectors = be32(d + 156 + 14) / SECTOR_DATA;
			FS->root_known = 1;
		}
		cdfw_empty_partition(part);
		if (!good)
			end_request();
		else
		{
			FS->append = 0;
			read_all(FS->root_fad, FS->root_sectors, FIRST_FILE, 1);
		}
		return;
	}
	if (fad == FS->sector)
	{
		const int over = parse(d);
		cdfw_empty_partition(part);
		if (over)
			directory_done(0);
		else if (FS->sector + 1 >= FS->dir_fad + FS->dir_sectors)
			directory_done(1);
		else
		{
			FS->sector++;
			FS->offset = 0;
		}
		return;
	}
	cdfw_empty_partition(part);
}

/* An ID of the table: 0, 1 or in the window. -1 for any other. */
static int slot_of(uint32_t id)
{
	if (id < FIRST_FILE)
		return (int)id;
	if (id >= FS->first && id - FS->first < FS->count)
		return (int)(FIRST_FILE + id - FS->first);
	return -1;
}

/* A directory by the XA attribute when the record has XA bits, else by the ISO flag (files.md). */
static int is_directory(const uint8_t *r)
{
	return (r[11] & 0xf8) ? (r[11] & 0x80) != 0 : (r[11] & 0x02) != 0;
}

/* A command is seen by the state once it is taken up, a few hundred cycles after its answer: one sent in that gap
 * is checked against the old state, and replaces this one if it posts work of its own (files.md, measured with 0x70).
 * //? The gap's length: under 1,000 cycles on the bench; ours is 500 of the block's 20 MHz, 63 counts. */
#define TAKE_UP_COUNTS 63
enum { POSTED_NONE, POSTED_ROOT, POSTED_DIRECTORY };

static void post(uint8_t what, uint8_t f, uint32_t fad, uint32_t sectors)
{
	FS->posted = what;
	FS->posted_filter = f;
	FS->posted_fad = fad;
	FS->posted_sectors = sectors;
	FS->posted_at = hal_now();
}

void cdfw_fs_step(void)
{
	const uint8_t what = FS->posted;
	if (what == POSTED_NONE || (hal_now() + HAL_COUNTS - FS->posted_at) % HAL_COUNTS < TAKE_UP_COUNTS)
		return;
	FS->posted = POSTED_NONE;
	cdfw_fs_drop();
	route_to(FS->posted_filter);
	FS->append = 0;
	if (what == POSTED_DIRECTORY)
		read_all(FS->posted_fad, FS->posted_sectors, FIRST_FILE, 1);
	else
	{
		FS->table = 0;
		if (FS->root_known)
			read_all(FS->root_fad, FS->root_sectors, FIRST_FILE, 1);
		else
			read_descriptor();
	}
}

static void change_directory(uint8_t f, uint32_t id)
{
	const uint8_t *r;
	int slot;

	if (id == ROOT_ID)
	{
		cdfw_answer_status(0);
		post(POSTED_ROOT, f, 0, 0);
		return;
	}
	if (FS->request == FS_DIRECTORY)
	{
		cdfw_wait();
		return;
	}
	slot = FS->table ? slot_of(id) : -1;
	if (slot < 0 || (id && !is_directory(record((uint32_t)slot))))
	{
		cdfw_reject();
		return;
	}
	cdfw_answer_status(0);
	if (!id)
	{
		hal_hirq(HIRQ_EFLS);
		return;
	}
	r = record((uint32_t)slot);
	post(POSTED_DIRECTORY, f, be32(r), be32(r + 4) / SECTOR_DATA);
}

static void read_window(uint8_t f, uint32_t id)
{
	const uint32_t dir_fad = be32(record(0)), sectors = be32(record(0) + 4) / SECTOR_DATA;
	uint32_t i, shift;

	FS->posted = POSTED_NONE;
	cdfw_answer_status(0);
	if (id < FIRST_FILE || id == FS->first)
	{
		hal_hirq(HIRQ_EFLS);
		return;
	}
	if (id > FS->first && id - FS->first < FS->count)
	{
		shift = id - FS->first;
		for (i = 0; i < (FS->count - shift) * RECORD; i++)
			record(FIRST_FILE)[i] = record(FIRST_FILE + shift)[i];
		FS->first = id;
		FS->count = (uint16_t)(FS->count - shift);
		if (FS->last)
		{
			hal_hirq(HIRQ_EFLS);
			return;
		}
		FS->append = 1;
	}
	else if (id < FS->first)
	{
		cdfw_fs_drop();
		route_to(f);
		FS->append = 0;
		read_all(dir_fad, sectors, id, 0);
		return;
	}
	else if (FS->last)
	{
		hal_hirq(HIRQ_EFLS);
		return;
	}
	else
		FS->append = 0;
	/* On from the kept record; the filter's mode and file number stay as they are. */
	cdfw_fs_drop();
	route_to(f);
	FS->dir_fad = dir_fad;
	FS->dir_sectors = sectors;
	FS->fresh = 0;
	read_directory(FS->next_sector, FS->next_offset, FS->next_id, FS->append ? FS->next_id : id);
}

static void read_file(uint8_t f, uint32_t offset, uint32_t id)
{
	const int slot = FS->table ? slot_of(id) : -1;
	const uint8_t *r;
	uint32_t sectors, start, unit;
	cdfw_filter *filter;

	if (slot < 0)
	{
		cdfw_reject();
		return;
	}
	r = record((uint32_t)slot);
	sectors = (be32(r + 4) + SECTOR_DATA - 1) / SECTOR_DATA;
	if (offset >= sectors)
	{
		cdfw_reject();
		return;
	}
	FS->posted = POSTED_NONE;
	cdfw_answer_status(0);
	unit = r[8];
	start = be32(r);
	start += unit ? offset / unit * (unit + r[9]) + offset % unit : offset;
	cdfw_fs_drop();
	route_to(f);
	filter = &cdfw.filter[f];
	cdfw_init_filter(f);
	filter->mode = 0x41;
	filter->file = r[10];
	FS->request = FS_FILE;
	FS->left = sectors - offset;
	set_range(start, FS->left);
	cdfw_play_read(start);
}

static void get_info(uint32_t id)
{
	uint32_t words;
	int slot = 0;

	if (id == ROOT_ID)
		words = FS->count * (RECORD / 2);
	else
	{
		slot = slot_of(id);
		words = slot < 0 ? 0 : RECORD / 2;
	}
	if (!words)
		cdfw_reject();
	else
	{
		FS->posted = POSTED_NONE;
		cdfw_get_block(DRAM_FILES + (id == ROOT_ID ? FIRST_FILE : (uint32_t)slot) * RECORD, (uint16_t)words,
		               (uint16_t)words);
	}
}

void cdfw_fs_command(const uint16_t cr[4])
{
	const uint8_t code = (uint8_t)(cr[0] >> 8), f = (uint8_t)(cr[2] >> 8);
	const uint32_t id = (uint32_t)(cr[2] & 0xff) << 16 | cr[3];
	uint16_t out[4];

	if (code == 0x75)
	{
		FS->posted = POSTED_NONE;
		cdfw_answer_status(0);
		if (FS->request == FS_NONE)
			hal_hirq(HIRQ_EFLS);
		else
		{
			if (FS->request != FS_FILE)
				FS->table = 0;
			end_request();
		}
		return;
	}
	if ((code == 0x70 || code == 0x71 || code == 0x74) && f >= FILTERS)
	{
		cdfw_reject();
		return;
	}
	if (code == 0x70)
	{
		change_directory(f, id);
		return;
	}
	if (FS->request == FS_DIRECTORY || (code == 0x73 && cdfw.xfer.kind))
	{
		cdfw_wait();
		return;
	}
	if (!FS->table)
	{
		cdfw_reject();
		return;
	}
	switch (code)
	{
	case 0x71:
		read_window(f, id);
		break;
	case 0x72:
		out[0] = (uint16_t)(cdfw.report.status << 8);
		out[1] = FS->count;
		out[2] = (uint16_t)((uint32_t)FS->last << 8 | ((FS->first >> 16) & 0xff));
		out[3] = (uint16_t)FS->first;
		cdfw_answer(out);
		break;
	case 0x73:
		get_info(id);
		break;
	case 0x74:
		read_file(f, (uint32_t)(cr[0] & 0xff) << 16 | cr[1], id);
		break;
	}
}
