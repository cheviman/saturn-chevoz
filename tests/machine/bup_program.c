/*
 * Name:        bup_program.c
 * Description: The program of bup.py's disc: it starts the boot ROM's backup library as a program does (the init at
 *              06000358H, the functions' table at 06000354H) and makes the calls of the script bup.py puts at
 *              06010000H, one line of answers on the SCI for each. It uses nothing but those two addresses, so the
 *              same disc runs on any boot ROM that has the library.
 * Version:     0.1.0
 * Created:     27-12-2026
 * Modified:    27-12-2026
 * Author:      Sebastian Toyos
 */

#include <stdint.h>

#define REG8(a)		(*(volatile uint8_t *)(a))
#define REG32(a)	(*(volatile uint32_t *)(a))

#define SCR		REG8(0xFFFFFE02)
#define SMR		REG8(0xFFFFFE00)
#define BRR		REG8(0xFFFFFE01)
#define TDR		REG8(0xFFFFFE03)
#define SSR		REG8(0xFFFFFE04)

#define SCRIPT_AT	0x06010000
/* The program's memory for the library (sizes as the SDK's bup_t: 16 KB of library, 8 KB of work area). */
#define LIBRARY		((uint32_t *)0x06080000)
#define WORK		((uint32_t *)0x06084000)
/* Data read and written, in low work RAM. */
#define DATA		((uint8_t *)0x00200000)

enum { OP_END, OP_INIT, OP_SELECT, OP_FORMAT, OP_STATUS, OP_WRITE, OP_READ, OP_DELETE, OP_DIR, OP_VERIFY,
	OP_DATE_GET, OP_DATE_SET };

/* 48 bytes, as bup.py packs them. */
struct call
{
	uint32_t op, device, a, b, c, date;
	char name[12];
	char comment[11];
	uint8_t language;
};

/* The library's directory entry (libjanus's bup_directory_t): 36 bytes. */
struct entry
{
	char name[12];
	char comment[11];
	uint8_t language;
	uint32_t date, size;
	uint16_t blocks, spare;
};

typedef void (*init_t)(void *, void *, void *);
typedef int32_t (*f0_t)(void);
typedef int32_t (*f1_t)(uint32_t);
typedef int32_t (*f2_t)(uint32_t, uint32_t);
typedef int32_t (*f3_t)(uint32_t, const void *, void *);
typedef int32_t (*f4_t)(uint32_t, const void *, uint32_t, void *);
typedef int32_t (*write_t)(uint32_t, void *, const void *, uint32_t);
typedef void (*date_get_t)(uint32_t, void *);
typedef uint32_t (*date_set_t)(const void *);

/* The script, the entries and the buffers are too big for the stack the functions also run on. */
static struct entry table[20];

static void say_start(void)
{
	SCR = 0;
	SMR = 0;
	BRR = 1;
	SCR = 0x20;
}

static void put(char c)
{
	while(!(SSR & 0x80)) { }
	TDR = (uint8_t)c;
	SSR &= (uint8_t)~0x80;
}

static void say(const char *s)
{
	while(*s) put(*s++);
}

static void hex(uint32_t v, int digits)
{
	while(digits) put("0123456789ABCDEF"[v >> 4 * --digits & 15]);
}

static void word(uint32_t v)
{
	put(' ');
	hex(v, 8);
}

static void bytes(const void *at, uint32_t n)
{
	const uint8_t *p = at;

	put(' ');
	for(uint32_t i = 0; i < n; i++) hex(p[i], 2);
}

static void fill(void *at, uint8_t value, uint32_t n)
{
	uint8_t *p = at;

	while(n--) *p++ = value;
}

/* The data of a file from its seed: every 64-byte and 64 KB piece differs from the next. */
static uint8_t data_byte(uint32_t i, uint32_t seed)
{
	return (uint8_t)(i * 7 + (i >> 8) * 13 + (i >> 16) * 29 + seed);
}

static void data_make(uint32_t n, uint32_t seed)
{
	for(uint32_t i = 0; i < n; i++) DATA[i] = data_byte(i, seed);
}

int main(void) __attribute__((section(".text.startup")));

int main(void)
{
	const struct call *s = (const struct call *)SCRIPT_AT;
	const uint8_t *stub = 0;

	say_start();
#define FN(type, at)	(*(const type *)(stub + (at)))
	for(uint32_t line = 0; s->op != OP_END; s++, line++)
	{
		const uint32_t d = s->device;

		hex(line, 3);
		put(' ');
		switch(s->op)
		{
		case OP_INIT:
		{
			uint8_t config[24];

			fill(config, 0xA5, sizeof config);
			while(!(SSR & 0x04)) { }	/* TEND: the line's start is out before the SCI is set anew */
			(*(const init_t *)0x06000358)(LIBRARY, WORK, config);
			say_start();	/* the console's init uses the SCI to look for its serial device */
			stub = (const uint8_t *)REG32(0x06000354);
			say("init");
			bytes(config, sizeof config);
			break;
		}
		case OP_SELECT:
			say("select");
			word((uint32_t)FN(f2_t, 4)(d, s->a));
			break;
		case OP_FORMAT:
			say("format");
			word((uint32_t)FN(f1_t, 8)(d));
			break;
		case OP_STATUS:
		{
			uint32_t stat[6];

			fill(stat, 0xA5, sizeof stat);
			say("status");
			word((uint32_t)FN(f3_t, 12)(d, (const void *)s->a, stat));
			for(int i = 0; i < 6; i++) word(stat[i]);
			break;
		}
		case OP_WRITE:
		{
			static struct entry tb;
			const uint8_t *from = (const uint8_t *)s->name;
			uint8_t *to = (uint8_t *)&tb;

			fill(&tb, 0, sizeof tb);
			for(int i = 0; i < 24; i++) to[i] = from[i];
			tb.date = s->date;
			tb.size = s->a;
			data_make(s->a, s->b);
			say("write");
			word((uint32_t)FN(write_t, 16)(d, &tb, DATA, s->c));
			bytes(&tb, sizeof tb);
			break;
		}
		case OP_READ:
		{
			uint32_t wrong = 0, past = 0;

			fill(DATA, 0xEE, s->a + 64);
			say("read");
			word((uint32_t)FN(f3_t, 20)(d, s->name, DATA));
			for(uint32_t i = 0; i < s->a; i++) wrong += DATA[i] != data_byte(i, s->b);
			for(uint32_t i = s->a; i < s->a + 64; i++) past += DATA[i] != 0xEE;
			word(wrong);
			word(past);
			break;
		}
		case OP_DELETE:
			say("delete");
			word((uint32_t)FN(f2_t, 24)(d, (uint32_t)s->name));
			break;
		case OP_DIR:
		{
			fill(table, 0xA5, sizeof table);
			say("dir");
			const int32_t n = FN(f4_t, 28)(d, s->name, s->a, table);
			word((uint32_t)n);
			uint32_t shown = n < 0 ? (uint32_t)-n : (uint32_t)n;
			if(shown > s->a) shown = s->a;
			/* One past the last: what the call leaves alone. */
			for(uint32_t i = 0; i <= shown && i < 20; i++) bytes(&table[i], sizeof table[i]);
			break;
		}
		case OP_VERIFY:
			data_make(s->a, s->b);
			if(s->c) DATA[s->c - 1] ^= 1;
			say("verify");
			word((uint32_t)FN(f3_t, 32)(d, s->name, DATA));
			break;
		case OP_DATE_GET:
		{
			uint8_t date[8];

			fill(date, 0xA5, sizeof date);
			FN(date_get_t, 36)(s->a, date);
			say("dateget");
			word(s->a);
			bytes(date, sizeof date);
			break;
		}
		case OP_DATE_SET:
			say("dateset");
			word(s->a);
			word(s->b);
			word(FN(date_set_t, 40)(&s->a));
			break;
		default:
			say("?");
		}
		put('\n');
	}
	say("DONE\n");
	for(;;) { }
}
