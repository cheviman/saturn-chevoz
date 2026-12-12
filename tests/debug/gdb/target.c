/**
 *    Name:         target.c
 *    Description:  The program tests/debug/gdb.py debugs through chevoz_headless --gdb (#688): a boot ROM built from C
 *                  with -g, so gdb has lines, a local and globals. The master starts the slave, whose job is a
 *                  function with a breakpoint of its own, then makes one write to `watched` that a watchpoint must see;
 *                  built with -DCONTROL it writes `unwatched` instead, at the same place, and the watchpoint must not
 *                  fire. The lines tests/debug/gdb.py stops at carry a LINE_ marker it looks for.
 *    Version:      0.1.0
 *    Created:      12-12-2026
 *    Modified:     12-12-2026
 *    Author:       Sebastian Toyos
 */
#include <stdint.h>

// The SMPC's command register and its status flag, cache-through (ST-169-R1, Table 2.1), and SSHON, which resets the
// slave SH-2 and lets it run from the reset vector (ST-169-R1, Table 2.3, p. 12).
#define SMPC_COMREG (*(volatile uint8_t*)0x2010001Fu)
#define SMPC_SF (*(volatile uint8_t*)0x20100063u)
#define SMPC_SSHON 0x02u
// Both SH-2s take the same reset vector (SH7604 hardware manual, table 4.4): the slave tells itself apart by this
// value, which the master puts in `slave_flag` before SSHON. A value, not "non-zero", because work RAM's contents at
// power-on are not something a program may count on.
#define SLAVE_MAGIC 0x534C5645
// The stacks: the top of work RAM high for the master, 64 KB under it for the slave.
#define MASTER_SP 0x06100000u
#define SLAVE_SP 0x060F0000
// The loop before the write: long enough that the slave is running when the write is made.
#define LOOPS 1000u
#define WRITTEN 0x00C0FFEEu
// The values above as the assembly below reads them (they carry no suffix for that).
#define STR(x) #x
#define XSTR(x) STR(x)

// From target.ld: the initialised data's place in RAM and its image in ROM, and the zeroed data.
extern uint32_t data_start[], data_end[], data_load[], bss_start[], bss_end[];

volatile uint32_t slave_flag;
volatile uint32_t magic_global = 0x5A7E2026u;   // initialised: in ROM, copied to RAM by master_start
volatile uint32_t counter;
volatile uint32_t watched;
volatile uint32_t unwatched;
volatile uint32_t slave_jobs;

void start(void);
int main(void);
void master_start(void);
void slave_main(void);

// Vectors 0-3: the power-on and the manual reset's PC and SP (SH7604 hardware manual, table 4.4). The slave's SP is
// set by start, as both read the same vector.
__attribute__((section(".vectors"), used)) const uintptr_t vectors[4] = {
	(uintptr_t)start, MASTER_SP, (uintptr_t)start, MASTER_SP
};

// sh-elf's C names carry a leading underscore in assembly.
__asm__(
	"	.section .text.start, \"ax\"\n"
	"	.global _start\n"
	"_start:\n"
	"	mov.l	1f, r0\n"
	"	mov.l	@r0, r0\n"
	"	mov.l	2f, r1\n"
	"	cmp/eq	r0, r1\n"
	"	bf	0f\n"
	"	mov.l	3f, r15\n"
	"	mov.l	4f, r0\n"
	"	jmp	@r0\n"
	"	nop\n"
	"0:	mov.l	5f, r0\n"
	"	jmp	@r0\n"
	"	nop\n"
	"	.align 2\n"
	"1:	.long _slave_flag\n"
	"2:	.long " XSTR(SLAVE_MAGIC) "\n"
	"3:	.long " XSTR(SLAVE_SP) "\n"
	"4:	.long _slave_main\n"
	"5:	.long _master_start\n"
	"	.text\n");

void master_start(void)
{
	for(uint32_t* d = data_start, *s = data_load; d < data_end; d++, s++) *d = *s;
	for(uint32_t* d = bss_start; d < bss_end; d++) *d = 0;
	main();
	for(;;) {}
}

static __attribute__((noinline)) void start_slave(void)
{
	slave_flag = (uint32_t)SLAVE_MAGIC;
	while(SMPC_SF & 1u) {}
	SMPC_SF = 1u;
	SMPC_COMREG = SMPC_SSHON;
	while(SMPC_SF & 1u) {}
}

static __attribute__((noinline)) void slave_job(uint32_t n)
{
	slave_jobs = n;     /* LINE_SLAVE_JOB */
}

void slave_main(void)
{
	uint32_t n = 0;
	for(;;) slave_job(++n);
}

// Where the control stops: past the write's place, so a watchpoint that didn't fire is seen not to.
static __attribute__((noinline)) void reached(void)
{
	counter = counter + 1u;
}

int main(void)
{
	uint32_t local = 0x1234u;       /* LINE_LOCAL_SET */
	local = local + 1u;             /* LINE_LOCAL_ADD */
	start_slave();                  /* LINE_START_SLAVE */
	for(uint32_t i = 0; i < LOOPS; i++) counter = i + local;
#ifdef CONTROL
	unwatched = WRITTEN;
#else
	watched = WRITTEN;
#endif
	reached();
	for(;;) counter = counter + 1u;
}
