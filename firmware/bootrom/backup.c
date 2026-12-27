/*
 * Name:        backup.c
 * Description: The backup (save) library of chevoz's own boot ROM (#361): what a program finds after calling the init
 *              at 06000358H, over the console's own backup memory and a backup cartridge. It is NOT the console's
 *              library: its code is this ROM's, and only its answers and the memory's layout are the console's.
 * Version:     0.1.0
 * Created:     27-12-2026
 * Modified:    27-12-2026
 * Author:      Sebastian Toyos
 *
 * Sources: libjanus's bup.h for the functions, their arguments and their statuses; saturn-fullset's
 * docs/decisions.md, "The BIOS's backup library" (#35), for the init's table and the sizes; and black-box
 * measurement on the US BIOS 1.01a in chevoz (#361): a disc of our own (tests/machine/bup_program.c) made the calls
 * and only its answers and the images --backup and --cart-backup wrote were read. No BIOS image was read,
 * disassembled or traced. Each rule below that says "measured" is one of those runs; the console itself hasn't run
 * them.
 *
 * The layout. The memory is a byte at every odd address, in blocks: 512 of 64 bytes in the console's, and in a
 * cartridge as cart_of() says. Block 0 holds "BackUpRam Format", block 1 nothing. Every block from 2 begins with a
 * long: bit 31 set on the first block of a save, 0 on the others and on a deleted save's first. After those longs, a
 * save's blocks in the order of its list make one stream: name (11 bytes), language (1), comment (10), date (4),
 * bytes (4), the numbers of its other blocks (16 bits each) and a 0, the data, and zeros to the end of the block.
 *
 * The program gives the init 16 KB for the library and 8 KB of work area. The console's library copies itself
 * there; this one runs from the ROM, leaves the first unused and keeps in the second its table of functions and two
 * maps of blocks, so that the functions need little of the caller's stack.
 */

#include <stdint.h>

#include "bootrom.h"

#define REG8(a)		(*(volatile uint8_t *)(a))
#define REG32(a)	(*(volatile uint32_t *)(a))

/* The two memories, past the cache (SCU User's Manual, figure 1.3), and a cartridge's ID at the top of CS1. */
#define INTERNAL_MEMORY	0x20180000
#define CART_MEMORY	0x24000000
#define CART_ID		REG8(0x24FFFFFF)

/* bup.h's statuses and devices. */
#define OK		0
#define NOT_CONNECTED	1
#define UNFORMATTED	2
#define NO_SPACE	4
#define NOT_FOUND	5
#define FOUND		6
#define NO_MATCH	7
#define BROKEN		8
#define DEVICE_INTERNAL	0
#define DEVICE_CART	1

#define NAME_BYTES	11
#define COMMENT_BYTES	10
/* The stream's fields before the block list. */
#define AT_LANGUAGE	11
#define AT_COMMENT	12
#define AT_DATE		22
#define AT_SIZE		26
#define AT_LIST		30
/* bup_directory_t: name and 0, comment and 0, language, date, size, blocks. 36 bytes, the last 2 left alone. */
#define ENTRY_BYTES	36
/* Blocks 0 and 1 hold no save. */
#define FIRST_BLOCK	2
#define MOST_BLOCKS	4096

struct memory
{
	volatile uint8_t *bus;		/* the byte of the bus before the first: byte i is at bus[2 * i + 1] */
	uint32_t blocks, block;		/* how many, and the bytes of each */
};

/* What the init leaves at the start of the program's work area. */
struct work
{
	uint32_t table[11];		/* bup_stub_t: an unused long and the ten functions */
	uint8_t used[MOST_BLOCKS / 8];	/* the blocks some save holds */
	uint8_t taken[MOST_BLOCKS / 8];	/* the blocks a write is going to use */
};
_Static_assert(sizeof(struct work) <= 8192, "the work area is 8 KB");

static const char signature[16] = "BackUpRam Format";

static struct work *work_area(void)
{
	return (struct work *)REG32(SVC_BACKUP_TABLE);
}

static uint32_t get(const struct memory *m, uint32_t at)
{
	return m->bus[2 * at + 1];
}

static uint32_t get32(const struct memory *m, uint32_t at)
{
	return get(m, at) << 24 | get(m, at + 1) << 16 | get(m, at + 2) << 8 | get(m, at + 3);
}

static void put(const struct memory *m, uint32_t at, uint32_t value)
{
	m->bus[2 * at + 1] = (uint8_t)value;
}

static void put_header(const struct memory *m, uint32_t block, uint32_t value)
{
	for(uint32_t i = 0; i < 4; i++) put(m, block * m->block + i, value >> (24 - 8 * i));
}

/* The device's memory; 0 when nothing is there. The IDs and sizes are those of the backup cartridges chevoz has
 * (src/cart/cart.cpp); the blocks are what the console's status call gives for each (#35, measured). The serial
 * device the library names is never there. */
static int memory_of(uint32_t device, struct memory *m)
{
	if(device == DEVICE_INTERNAL)
	{
		m->bus = (volatile uint8_t *)INTERNAL_MEMORY;
		m->blocks = 512;
		m->block = 64;
		return 1;
	}
	if(device != DEVICE_CART) return 0;
	const uint32_t id = CART_ID;
	if(id < 0x21 || id > 0x24) return 0;
	m->bus = (volatile uint8_t *)CART_MEMORY;
	m->blocks = id == 0x21 ? 1024 : id == 0x22 ? 2048 : 4096;
	m->block = id == 0x24 ? 1024 : 512;
	return 1;
}

/* Formatted: the signature is somewhere in block 0 (measured: one copy at any offset is enough, four with a byte
 * wrong are not). */
static int formatted(const struct memory *m)
{
	for(uint32_t at = 0; at + sizeof signature <= m->block; at++)
	{
		uint32_t i = 0;

		while(i < sizeof signature && get(m, at + i) == (uint8_t)signature[i]) i++;
		if(i == sizeof signature) return 1;
	}
	return 0;
}

static int open(uint32_t device, struct memory *m)
{
	if(!memory_of(device, m)) return NOT_CONNECTED;
	return formatted(m) ? OK : UNFORMATTED;
}

/* ---- a save's stream -------------------------------------------------------------------------------------------- */

static int block_of(const struct memory *m, uint32_t first, uint32_t index, uint32_t *block);

/* The stream's byte `at`, or -1 past the blocks the save lists. */
static int stream_byte(const struct memory *m, uint32_t first, uint32_t at)
{
	const uint32_t per = m->block - 4;
	uint32_t block;

	if(!block_of(m, first, at / per, &block)) return -1;
	return (int)get(m, block * m->block + 4 + at % per);
}

/* The list's entry `i`; -1 past the blocks. */
static int list_entry(const struct memory *m, uint32_t first, uint32_t i)
{
	const int high = stream_byte(m, first, AT_LIST + 2 * i);
	const int low = stream_byte(m, first, AT_LIST + 2 * i + 1);

	return high < 0 || low < 0 ? -1 : high << 8 | low;
}

/* The stream's block `index`: the first, then the list's. The entry that names a block is itself in an earlier one,
 * so this ends. 0 when the list doesn't reach it or names a block the memory doesn't have. */
static int block_of(const struct memory *m, uint32_t first, uint32_t index, uint32_t *block)
{
	if(!index)
	{
		*block = first;
		return 1;
	}
	const int entry = list_entry(m, first, index - 1);
	if(entry <= 0 || (uint32_t)entry >= m->blocks) return 0;
	*block = (uint32_t)entry;
	return 1;
}

static uint32_t stream_long(const struct memory *m, uint32_t first, uint32_t at)
{
	uint32_t value = 0;

	for(uint32_t i = 0; i < 4; i++) value = value << 8 | (stream_byte(m, first, at + i) & 0xFF);
	return value;
}

/* How many entries the list has before its 0, or -1 when its 0 is past the blocks it reaches or it never ends. What
 * each entry names is looked at only when its block is wanted (measured: with the second of three naming a block out
 * of the memory, a read copies the two blocks before it and answers BKUP_BROKEN). */
static int list_length(const struct memory *m, uint32_t first)
{
	for(uint32_t i = 0; i < m->blocks; i++)
	{
		const int entry = list_entry(m, first, i);

		if(!entry) return (int)i;
		if(entry < 0) break;
	}
	return -1;
}

/* A save begins at every block whose long has bit 31 set (measured: 80000001H, 81000000H and FFFFFFFFH are saves,
 * 40000000H and 00000001H are not). The next one from `from`, or 0. */
static uint32_t save_next(const struct memory *m, uint32_t from)
{
	for(uint32_t b = from; b < m->blocks; b++)
		if(get(m, b * m->block) & 0x80) return b;
	return 0;
}

/* The name against a save's: 11 bytes, or to the query's 0; `prefix` stops there without asking the save's. Measured:
 * "Q" finds a save whose 11 bytes are "Q", 0, "XYZ", and a directory of "AA" gives AAA and AAB. */
static int name_is(const struct memory *m, uint32_t first, const char *name, int prefix)
{
	for(uint32_t i = 0; i < NAME_BYTES; i++)
	{
		if(!name[i]) return prefix || !stream_byte(m, first, i);
		if(stream_byte(m, first, i) != (uint8_t)name[i]) return 0;
	}
	return 1;
}

static uint32_t find(const struct memory *m, const char *name)
{
	for(uint32_t b = save_next(m, FIRST_BLOCK); b; b = save_next(m, b + 1))
		if(name_is(m, b, name, 0)) return b;
	return 0;
}

/* ---- space ------------------------------------------------------------------------------------------------------ */

/* The blocks a save of `bytes` takes: in n of them fit n * (block - 6) - 30 bytes, as each has its long and its 2
 * bytes of list (or the list's 0). Measured at every limit; the sum wraps in 32 bits as the console's does (status
 * with FFFFFFFFH bytes answers as for one block). */
static uint32_t blocks_for(const struct memory *m, uint32_t bytes)
{
	const uint32_t per = m->block - 6;
	const uint32_t n = (bytes + AT_LIST + per - 1) / per;

	return n ? n : 1;
}

static int marked(const uint8_t *map, uint32_t b)
{
	return map[b >> 3] & 1 << (b & 7);
}

static void mark(uint8_t *map, uint32_t b)
{
	map[b >> 3] |= (uint8_t)(1 << (b & 7));
}

static void clear(uint8_t *map)
{
	for(uint32_t i = 0; i < MOST_BLOCKS / 8; i++) map[i] = 0;
}

/* The blocks the saves hold, into `used`; returns the free ones. The console's count isn't of different blocks: it
 * takes each save's first and each entry of its list up to the 0 or one out of the memory, so a block named twice
 * counts twice (measured on images made wrong on purpose). The map also takes the entries past a wrong one.
 * //? Junk in block 1 makes the console's library see no save at all and 37 blocks taken: not understood, not done. */
static uint32_t map_used(const struct memory *m, uint8_t *used)
{
	uint32_t held = 0;

	clear(used);
	for(uint32_t b = save_next(m, FIRST_BLOCK); b; b = save_next(m, b + 1))
	{
		int entry = (int)b, counting = 1;

		for(uint32_t i = 0; entry > 0 && i <= m->blocks; i++)
		{
			if((uint32_t)entry < m->blocks)
			{
				if(entry >= FIRST_BLOCK) mark(used, (uint32_t)entry);
				if(counting) held++;
			}
			else counting = 0;
			entry = list_entry(m, b, i);
		}
	}
	const uint32_t all = m->blocks - FIRST_BLOCK;
	return held < all ? all - held : 0;
}

/* A save is deleted by its first long's bit 31 alone: the rest of the long and of the save stays where it was
 * (measured, with 80000001H and FFFFFFFFH as the long). */
static void forget(const struct memory *m, uint32_t first)
{
	put(m, first * m->block, get(m, first * m->block) & 0x7F);
}

/* ---- the functions ---------------------------------------------------------------------------------------------- */

/* One partition; its number isn't looked at, and an empty cartridge slot answers OK as a cartridge does: only the
 * serial device is refused (measured).
 * //? The console's also answers OK for a device number past bup.h's three (7 was run): here it is refused. */
static int32_t partition_select(uint32_t device, uint32_t partition)
{
	(void)partition;
	return device == DEVICE_INTERNAL || device == DEVICE_CART ? OK : NOT_CONNECTED;
}

/* The whole memory to 0 and block 0 full of the signature, as the images of the console's format show; the even
 * addresses are not written. */
static int32_t format(uint32_t device)
{
	struct memory m;

	if(!memory_of(device, &m)) return NOT_CONNECTED;
	for(uint32_t at = 0; at < m.blocks * m.block; at++)
		put(&m, at, at < m.block ? (uint8_t)signature[at % sizeof signature] : 0);
	return OK;
}

/* bup_stat_t: total bytes, total blocks, block bytes, free bytes, free blocks, how many saves of `bytes` fit. An
 * unformatted memory gets the first three alone, a device that isn't there none (measured). */
static int32_t status(uint32_t device, uint32_t bytes, uint32_t *stat)
{
	struct memory m;
	const int state = open(device, &m);

	if(state == NOT_CONNECTED) return state;
	stat[0] = m.blocks * m.block;
	stat[1] = m.blocks;
	stat[2] = m.block;
	if(state != OK) return state;
	const uint32_t free = map_used(&m, work_area()->used);
	stat[3] = free ? free * (m.block - 6) - AT_LIST : 0;
	stat[4] = free;
	stat[5] = free / blocks_for(&m, bytes);
	return OK;
}

/* A directory entry as the program gives it: the name's and the comment's bytes are taken as they are, past a 0 too,
 * and nothing in it is written back (measured). Mode 0 writes over a save of the same name, any other keeps it.
 * //? Modes past bup.h's 0 and 1 were not run.
 * The save written over is deleted before the space is looked at, so a write that does not fit loses it (measured).
 * The blocks taken are the lowest free ones (measured). */
static int32_t write(uint32_t device, const uint8_t *entry, const uint8_t *data, uint32_t mode)
{
	struct memory m;
	const int state = open(device, &m);

	if(state != OK) return state;
	const uint32_t old = find(&m, (const char *)entry);
	if(old)
	{
		if(mode & 0xFF) return FOUND;
		forget(&m, old);
	}
	uint32_t date = 0, size = 0;
	for(uint32_t i = 0; i < 4; i++)
	{
		date = date << 8 | entry[24 + i];
		size = size << 8 | entry[28 + i];
	}
	if(size >= m.blocks * m.block) return NO_SPACE;

	struct work * const w = work_area();
	const uint32_t need = blocks_for(&m, size);
	const uint32_t per = m.block - 4;

	if(need > map_used(&m, w->used)) return NO_SPACE;
	/* A block whose long isn't 0 is left alone even when no save lists it (measured). */
	clear(w->taken);
	uint32_t first = 0, have = 0;
	for(uint32_t b = FIRST_BLOCK; b < m.blocks && have < need; b++)
	{
		if(marked(w->used, b) || get32(&m, b * m.block)) continue;
		mark(w->taken, b);
		if(!have++) first = b;
	}
	if(have < need) return NO_SPACE;

	uint8_t fields[AT_LIST];
	for(uint32_t i = 0; i < NAME_BYTES; i++) fields[i] = entry[i];
	fields[AT_LANGUAGE] = entry[23];
	for(uint32_t i = 0; i < COMMENT_BYTES; i++) fields[AT_COMMENT + i] = entry[12 + i];
	for(uint32_t i = 0; i < 4; i++)
	{
		fields[AT_DATE + i] = (uint8_t)(date >> (24 - 8 * i));
		fields[AT_SIZE + i] = (uint8_t)(size >> (24 - 8 * i));
	}

	/* `listed` walks the taken blocks for the list, `b` for the bytes; the first block's long is written last. */
	const uint32_t data_at = AT_LIST + 2 * need;
	uint32_t at = 0, listed = first, number = 0;
	for(uint32_t b = first, done = 0; done < need; b++)
	{
		if(!marked(w->taken, b)) continue;
		if(done) put_header(&m, b, 0);
		for(uint32_t i = 0; i < per; i++, at++)
		{
			uint32_t value = 0;

			if(at < AT_LIST) value = fields[at];
			else if(at < data_at)
			{
				if(!((at - AT_LIST) & 1))
				{
					number = 0;
					if((at - AT_LIST) / 2 + 1 < need)
					{
						do listed++; while(!marked(w->taken, listed));
						number = listed;
					}
				}
				value = (at - AT_LIST) & 1 ? number : number >> 8;
			}
			else if(at - data_at < size) value = data[at - data_at];
			put(&m, b * m.block + 4 + i, value);
		}
		done++;
	}
	put_header(&m, first, 0x80000000u);
	return OK;
}

/* A read and a verify copy or compare the entry's bytes, or what the listed blocks hold when that is less, and answer
 * OK either way (measured). */
static int32_t transfer(uint32_t device, const char *name, uint8_t *to, const uint8_t *with)
{
	struct memory m;
	const int state = open(device, &m);

	if(state != OK) return state;
	const uint32_t first = find(&m, name);
	if(!first) return NOT_FOUND;
	const int listed = list_length(&m, first);
	if(listed < 0) return BROKEN;

	const uint32_t per = m.block - 4;
	const uint32_t data_at = AT_LIST + 2 * ((uint32_t)listed + 1);
	const uint32_t holds = ((uint32_t)listed + 1) * per - data_at;
	uint32_t size = stream_long(&m, first, AT_SIZE);
	if(size > holds) size = holds;
	for(uint32_t done = 0; done < size; )
	{
		const uint32_t at = data_at + done;
		uint32_t block;

		if(!block_of(&m, first, at / per, &block)) return BROKEN;
		for(uint32_t i = at % per; i < per && done < size; i++, done++)
		{
			const uint32_t value = get(&m, block * m.block + 4 + i);

			if(to) to[done] = (uint8_t)value;
			else if(with[done] != value) return NO_MATCH;
		}
	}
	return OK;
}

static int32_t read(uint32_t device, const char *name, uint8_t *data)
{
	return transfer(device, name, data, 0);
}

static int32_t verify(uint32_t device, const char *name, const uint8_t *data)
{
	return transfer(device, name, 0, data);
}

static int32_t delete(uint32_t device, const char *name)
{
	struct memory m;
	const int state = open(device, &m);

	if(state != OK) return state;
	const uint32_t first = find(&m, name);
	if(!first) return NOT_FOUND;
	forget(&m, first);
	return OK;
}

/* The saves whose name begins with `name`, in the order of their first blocks: up to `room` of them into `table`,
 * and their number, negated when they don't all fit. 0 too for a memory that isn't there or isn't formatted
 * (measured). */
static int32_t dir(uint32_t device, const char *name, uint32_t room, uint8_t *table)
{
	struct memory m;
	int32_t count = 0;

	if(open(device, &m) != OK) return 0;
	room &= 0xFFFF;		/* a uint16_t of the caller's */
	for(uint32_t b = save_next(&m, FIRST_BLOCK); b; b = save_next(&m, b + 1))
	{
		if(!name_is(&m, b, name, 1)) continue;
		if((uint32_t)count < room)
		{
			uint8_t * const e = table + (uint32_t)count * ENTRY_BYTES;
			const uint32_t size = stream_long(&m, b, AT_SIZE);
			const uint32_t blocks = blocks_for(&m, size);

			for(uint32_t i = 0; i < NAME_BYTES; i++) e[i] = (uint8_t)stream_byte(&m, b, i);
			e[NAME_BYTES] = 0;
			for(uint32_t i = 0; i < COMMENT_BYTES; i++)
				e[12 + i] = (uint8_t)stream_byte(&m, b, AT_COMMENT + i);
			e[22] = 0;
			e[23] = (uint8_t)stream_byte(&m, b, AT_LANGUAGE);
			for(uint32_t i = 0; i < 4; i++)
			{
				e[24 + i] = (uint8_t)stream_byte(&m, b, AT_DATE + i);
				e[28 + i] = (uint8_t)(size >> (24 - 8 * i));
			}
			e[32] = (uint8_t)(blocks >> 8);
			e[33] = (uint8_t)blocks;
		}
		count++;
	}
	return (uint32_t)count > room ? -count : count;
}

/* ---- dates ------------------------------------------------------------------------------------------------------ */

/* A date is the minutes since 1980-01-01 00:00 (a Tuesday), with every fourth year a leap year, 2100 too
 * (measured). Two things of the console's are kept: the 367th day of a four years' run comes out as December 32 of
 * its first year, not January 1 of the second; and the day of the week does not count 2100's February 29. */
#define FEBRUARY_29_2100	43889u
static const uint16_t before_month[12] = { 0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334 };

/* bup_date_t: year from 1980, month, day, hour, minute, day of the week from Sunday's 0. */
static void date_get(uint32_t date, uint8_t *out)
{
	const uint32_t days = date / 1440, minutes = date % 1440;
	uint32_t rest = days % 1461, year = days / 1461 * 4, month = 11;

	uint32_t leap = 1;
	if(rest > 366)
	{
		year += (rest - 1) / 365;
		rest -= (rest - 1) / 365 * 365 + 1;
		leap = 0;
	}
	while(rest < before_month[month] + (month >= 2 ? leap : 0)) month--;
	out[0] = (uint8_t)year;
	out[1] = (uint8_t)(month + 1);
	out[2] = (uint8_t)(rest - before_month[month] - (month >= 2 ? leap : 0) + 1);
	out[3] = (uint8_t)(minutes / 60);
	out[4] = (uint8_t)(minutes % 60);
	out[5] = (uint8_t)((days + (days > FEBRUARY_29_2100 ? 1 : 2)) % 7);
}

/* The fields are added as they are, out of their ranges too (day 0, day 32, hour 24 and minute 60 measured). A month
 * past 12 adds no days (13 measured).
 * //? Month 0 gives the console 5,930 days that no rule explains: here it adds none, as month 13. */
static uint32_t date_set(const uint8_t *date)
{
	const uint32_t year = date[0], month = date[1] - 1u;
	uint32_t days = year * 365 + (year + 3) / 4 + date[2] - 1;

	if(month < 12) days += before_month[month] + (month >= 2 && !(year & 3));
	return days * 1440 + date[3] * 60u + date[4];
}

/* ---- the init --------------------------------------------------------------------------------------------------- */

/* The init, as bup.c calls it: the library's 16 KB, the work area, and the devices' table, three of {the device's
 * number plus 1, or 0 when it isn't there; its partitions}, 12 bytes. The console's gives an empty cartridge slot 1
 * partition and the serial device 0 (#35, measured). Its address for the functions' table goes to 06000354H. */
void backup_init(void *library, void *work, uint8_t *devices)
{
	static void (* const functions[10])(void) =
	{
		(void (*)(void))partition_select, (void (*)(void))format, (void (*)(void))status,
		(void (*)(void))write, (void (*)(void))read, (void (*)(void))delete, (void (*)(void))dir,
		(void (*)(void))verify, (void (*)(void))date_get, (void (*)(void))date_set,
	};
	struct work * const w = work;
	struct memory m;

	(void)library;
	w->table[0] = 0;
	for(uint32_t i = 0; i < 10; i++) w->table[1 + i] = (uint32_t)functions[i];
	for(uint32_t i = 0; i < 12; i++) devices[i] = 0;
	devices[1] = DEVICE_INTERNAL + 1;
	devices[3] = 1;
	if(memory_of(DEVICE_CART, &m)) devices[5] = DEVICE_CART + 1;
	devices[7] = 1;
	REG32(SVC_BACKUP_TABLE) = (uint32_t)w;
}
