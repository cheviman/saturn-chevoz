/*
 * Name:        bootrom_program.c
 * Description: The program of bootrom.py's disc (#335): what it finds when chevoz's boot ROM starts it, and the
 *              services libjanus calls and the SCU's interrupts through its dispatcher, each said on the SCI.
 *              bootrom.py compiles it and links it at 06004000H.
 * Version:     0.1.0
 * Created:     26-12-2026
 * Modified:    26-12-2026
 * Author:      Sebastian Toyos
 */

#include <stdint.h>

#include "bootrom.h"

#define REG8(a)		(*(volatile uint8_t *)(a))
#define REG32(a)	(*(volatile uint32_t *)(a))
#define SERVICE(a)	REG32(a)

#define SCR		REG8(0xFFFFFE02)
#define TDR		REG8(0xFFFFFE03)
#define SSR		REG8(0xFFFFFE04)
#define BRR		REG8(0xFFFFFE01)
#define CCR		REG8(0xFFFFFE92)
#define SMPC_COMREG	REG8(0x2010001F)
#define SMPC_SF		REG8(0x20100063)
#define SMPC_SSHON	0x02

/* The words bootrom.py puts after the program, up to the file's end: more than the CD block's 200 sectors. */
#define PATTERN_AT	0x06010000
#define PATTERN_WORDS	(450 * 1024 / 4)
#define PATTERN_STEP	0x9E3779B1u

/* The slave's word, past the cache. */
#define SLAVE_SAYS	REG32(0x26080000)

typedef void (*set_t)(uint32_t, uint32_t);
typedef uint32_t (*get_t)(uint32_t);

volatile uint32_t vblanks;		/* not static: scratch_handler names it */

/* What long_handler, the V-blank-out's, saw. */
static volatile uint32_t turns_long, came_in, handler_level, mask_itself;

static void say(const char *s)
{
	for(; *s; s++)
	{
		while(!(SSR & 0x80)) { }
		TDR = (uint8_t)*s;
		SSR &= (uint8_t)~0x80;
	}
}

static void check(int ok, const char *what)
{
	say(ok ? "ok " : "FAIL ");
	say(what);
	say("\n");
}

static uint32_t sr_get(void)
{
	uint32_t sr;
	__asm__ volatile ("stc sr, %0" : "=r" (sr));
	return sr;
}

static void vblank_handler(void)
{
	vblanks++;
}

static void __attribute__((noreturn)) slave_main(void)
{
	SLAVE_SAYS = 0x51A7E000 | (sr_get() >> 4 & 15);
	for(;;) { }
}

static void __attribute__((interrupt_handler)) nothing(void)
{
}

static int wait_vblanks(uint32_t n)
{
	const uint32_t until = vblanks + n;

	for(uint32_t turns = 0; turns < 20000000; turns++)
		if(vblanks >= until) return 1;
	return 0;
}

/* It stays in for up to `turns_long` turns, or until a V-blank-in's handler runs inside it. Asked to, it then masks
 * itself. */
static void long_handler(void)
{
	const uint32_t before = vblanks;

	handler_level = sr_get() >> 4 & 15;
	for(uint32_t turns = 0; turns < turns_long && vblanks == before; turns++) { }
	came_in = vblanks != before;
	if(mask_itself) ((set_t)SERVICE(SVC_SCU_MASK_CHANGE))(~0u, 2);
	turns_long = 0;
}

/* long_handler's next run, waited for. */
static int run_long(uint32_t turns)
{
	turns_long = turns;
	for(uint32_t i = 0; i < 20000000; i++)
		if(!turns_long) return 1;
	return 0;
}

/* A V-blank-in handler that counts and leaves in every register the SH C ABI lets a function change, and in GBR,
 * something else. */
void scratch_handler(void);
__asm__(
	"	.text\n"
	"	.align 2\n"
	"_scratch_handler:\n"
	"	mov	#-1, r0\n"
	"	mov	r0, r1\n	mov	r0, r2\n	mov	r0, r3\n"
	"	mov	r0, r4\n	mov	r0, r5\n	mov	r0, r6\n	mov	r0, r7\n"
	"	lds	r0, mach\n	lds	r0, macl\n	ldc	r0, gbr\n"
	"	mov.l	1f, r1\n"
	"	mov.l	@r1, r2\n"
	"	add	#1, r2\n"
	"	rts\n"
	"	mov.l	r2, @r1\n"
	"	.align 2\n"
	"1:	.long	_vblanks\n");

/* R0-R7, MACH, MACL, PR and GBR set to their own values, held until a V-blank-in has been through, and read back. */
static int registers_kept(void)
{
	uint32_t seen[12];
	register uint32_t *out __asm__("r8") = seen;

	__asm__ volatile (
		"stc gbr, r13\n\t"
		"mov #108, r0\n\t" "lds r0, mach\n\t"
		"mov #109, r0\n\t" "lds r0, macl\n\t"
		"mov #110, r0\n\t" "lds r0, pr\n\t"
		"mov #111, r0\n\t" "ldc r0, gbr\n\t"
		"mov #100, r0\n\t" "mov #101, r1\n\t" "mov #102, r2\n\t" "mov #103, r3\n\t"
		"mov #104, r4\n\t" "mov #105, r5\n\t" "mov #106, r6\n\t" "mov #107, r7\n\t"
		"mov.l 3f, r9\n\t"
		"mov.l @r9, r10\n\t"
		"mov.l 4f, r12\n"
		"1:\n\t"
		"mov.l @r9, r11\n\t"
		"cmp/eq r10, r11\n\t"
		"bf 2f\n\t"
		"dt r12\n\t"
		"bf 1b\n"
		"2:\n\t"
		"mov.l r0, @(0,r8)\n\t" "mov.l r1, @(4,r8)\n\t" "mov.l r2, @(8,r8)\n\t" "mov.l r3, @(12,r8)\n\t"
		"mov.l r4, @(16,r8)\n\t" "mov.l r5, @(20,r8)\n\t" "mov.l r6, @(24,r8)\n\t" "mov.l r7, @(28,r8)\n\t"
		"sts mach, r0\n\t" "mov.l r0, @(32,r8)\n\t"
		"sts macl, r0\n\t" "mov.l r0, @(36,r8)\n\t"
		"sts pr, r0\n\t" "mov.l r0, @(40,r8)\n\t"
		"stc gbr, r0\n\t" "mov.l r0, @(44,r8)\n\t"
		"ldc r13, gbr\n\t"
		"bra 5f\n\t"
		"nop\n\t"
		".align 2\n"
		"3:\t.long _vblanks\n"
		"4:\t.long 20000000\n"
		"5:"
		:
		: "r" (out)
		: "r0", "r1", "r2", "r3", "r4", "r5", "r6", "r7", "r9", "r10", "r11", "r12", "r13", "mach", "macl",
		  "pr", "t", "memory");

	int kept = 1;
	for(uint32_t i = 0; i < 12; i++)
		if(seen[i] != 100 + i) kept = 0;
	return kept;
}

/* The SCU's handlers: every register kept, and who comes in over whom. */
static void interrupt_checks(void)
{
	/* SCU User's Manual, table 2.1: V-blank-in level F, V-blank-out E, external 0 level 7, external 15 level 1,
	 * and what a handler of each holds back in IMS (bit 15 is every external source). */
	const volatile uint32_t *priorities = (const volatile uint32_t *)SCU_PRIORITIES;
	check(priorities[0] == 0x00F0BFFF && priorities[1] == 0x00E0BFFE && priorities[16] == 0x0070BE00 &&
		priorities[31] == 0x00100000, "priorities of table 2.1");

	((set_t)SERVICE(SVC_SCU_SET))(0x40, (uint32_t)scratch_handler);
	const uint32_t before = vblanks;
	check(registers_kept() && vblanks != before, "registers kept over a handler");
	((set_t)SERVICE(SVC_SCU_SET))(0x40, (uint32_t)vblank_handler);

	((set_t)SERVICE(SVC_SCU_SET))(0x41, (uint32_t)long_handler);
	((set_t)SERVICE(SVC_SCU_MASK_CHANGE))(~3u, 0);
	check(run_long(1000000) && came_in && handler_level == 14 && SERVICE(SVC_SCU_MASK) == 0xFFFFFFFC,
		"a higher level comes in over a long handler");

	/* The control: the same handler with V-blank-in's bit in its entry of a table of the program's. */
	uint32_t table[32];
	for(uint32_t i = 0; i < 32; i++) table[i] = priorities[i];
	table[1] |= 1;
	((void (*)(const uint32_t *))SERVICE(SVC_SCU_PRIORITY_SET))(table);
	check(run_long(200000) && !came_in && handler_level == 14, "a replaced table holds it back");
	check(wait_vblanks(2), "and lets it in again after");

	mask_itself = 1;
	const int ran = run_long(1);
	turns_long = 1;		/* stays 1 if the handler runs no more */
	check(ran && wait_vblanks(3) && turns_long == 1 && SERVICE(SVC_SCU_MASK) == 0xFFFFFFFE,
		"a handler's own mask change stays");
}

int main(void)
{
	uint32_t vbr, sp;

	__asm__ volatile ("stc vbr, %0" : "=r" (vbr));
	__asm__ volatile ("mov r15, %0" : "=r" (sp));
	SCR = 0;
	BRR = 1;
	SCR = 0x20;

	check(vbr == MASTER_VECTORS && sp <= MASTER_STACK && sp > MASTER_STACK - 256 && (CCR & 1), "start");
	int whole = 1;
	for(uint32_t i = 0; i < PATTERN_WORDS; i++)
		if(((const uint32_t *)PATTERN_AT)[i] != i * PATTERN_STEP) whole = 0;
	check(whole, "file");
	check(*(const uint32_t *)0x06002000 == 0x53454741, "IP.BIN at 06002000");

	check(SERVICE(SVC_CLOCK_MODE) == 0 && SERVICE(SVC_SCU_MASK) == 0xFFFFFFFF, "clock mode and mask at start");
	((set_t)SERVICE(SVC_SCU_SET))(0x40, (uint32_t)vblank_handler);
	((set_t)SERVICE(SVC_SCU_MASK_CHANGE))(~1u, 0);
	check(SERVICE(SVC_SCU_MASK) == 0xFFFFFFFE && wait_vblanks(3), "V-blank-in handler");
	check(((get_t)SERVICE(SVC_SCU_GET))(0x40) == (uint32_t)vblank_handler &&
		((get_t)SERVICE(SVC_SCU_GET))(0x41) == DEFAULT_HANDLER, "scu get");
	((set_t)SERVICE(SVC_CPU_SET))(0x164, (uint32_t)nothing);
	check(((get_t)SERVICE(SVC_CPU_GET))(0x164) == (uint32_t)nothing &&
		REG32(SLAVE_VECTORS + 0x64 * 4) == (uint32_t)nothing, "cpu set on the slave's table");

	SLAVE_SAYS = 0;
	((set_t)SERVICE(SVC_CPU_SET))(0x94, (uint32_t)slave_main);
	while(SMPC_SF & 1) { }
	SMPC_SF = 1;
	SMPC_COMREG = SMPC_SSHON;
	for(uint32_t turns = 0; turns < 20000000 && !SLAVE_SAYS; turns++) { }
	check(SLAVE_SAYS == 0x51A7E00F, "slave at its entry, interrupts masked");

	((void (*)(uint32_t))SERVICE(SVC_CLOCK_CHANGE))(1);
	check(SERVICE(SVC_CLOCK_MODE) == 1 && SERVICE(SVC_SCU_MASK) == 0xFFFFFFFE, "clock change");
	check(wait_vblanks(3), "V-blank-in after the clock change");
	interrupt_checks();

	say("DONE\n");
	for(;;) { }
}
