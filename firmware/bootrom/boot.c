/*
 * Name:        boot.c
 * Description: chevoz's own boot ROM, for the checks alone (#335): it sets the SH-2's on-chip registers, puts up
 *              the services libjanus calls, reads IP.BIN and the root's first file off the disc through the CD
 *              block and starts that program. It is NOT the console's BIOS, which stays the judge of the start: no
 *              logo, no security code (the IP.BIN's is not run), no region check, no CD player. Its backup library is its
 *              own (backup.c).
 * Version:     0.2.0
 * Created:     26-12-2026
 * Modified:    27-12-2026
 * Author:      Sebastian Toyos
 *
 * Sources: the SH7604 hardware manual and the SH C ABI; the SCU, SMPC (ST-169-R1) and VDP2 (ST-058-R2) manuals; spec/cdblock for the
 * CD block's commands; saturn-fullset's docs/decisions.md for the state the console's BIOS leaves (measured by a
 * program that reads it) and libjanus's headers for its services. No BIOS image was read.
 * The SCU interrupts' dispatcher (below, and in start.S) is written from the SCU and SH7604 manuals and the SH C ABI
 * alone.
 *
 * A failure is shown, never silent (bootrom.h's FAIL_*): the back screen's colour, a line on the SCI (--sci-out)
 * and BOOTROM_FAILED | number at 06000B00H.
 */

#include <stdint.h>

#include "bootrom.h"

#define REG8(a)		(*(volatile uint8_t *)(a))
#define REG16(a)	(*(volatile uint16_t *)(a))
#define REG32(a)	(*(volatile uint32_t *)(a))

/* The SH7604's on-chip registers (hardware manual, appendix A). */
#define SMR		REG8(0xFFFFFE00)
#define BRR		REG8(0xFFFFFE01)
#define SCR		REG8(0xFFFFFE02)
#define TDR		REG8(0xFFFFFE03)
#define SSR		REG8(0xFFFFFE04)
#define FTCSR		REG8(0xFFFFFE11)
#define FRC_H		REG8(0xFFFFFE12)
#define FRC_L		REG8(0xFFFFFE13)
#define TCR		REG8(0xFFFFFE16)
#define IPRB		REG16(0xFFFFFE60)
#define VCRA		REG16(0xFFFFFE62)
#define VCRB		REG16(0xFFFFFE64)
#define VCRC		REG16(0xFFFFFE66)
#define VCRD		REG16(0xFFFFFE68)
#define CCR		REG8(0xFFFFFE92)
#define IPRA		REG16(0xFFFFFEE2)
#define VCRWDT		REG16(0xFFFFFEE4)
#define VCRDIV		REG32(0xFFFFFF0C)
#define VCRDMA0		REG32(0xFFFFFFA0)
#define VCRDMA1		REG32(0xFFFFFFA8)
#define BCR1		REG32(0xFFFFFFE0)
#define BCR2		REG32(0xFFFFFFE4)
#define WCR		REG32(0xFFFFFFE8)
#define MCR		REG32(0xFFFFFFEC)
#define RTCSR		REG32(0xFFFFFFF0)
#define RTCOR		REG32(0xFFFFFFF8)
/* A BSC write carries A55AH above the value (7.2); BCR1's bit 15 reads 1 on the slave (7.2.1). */
#define BSC_KEY		0xA55A0000u
#define BCR1_SLAVE	0x8000u

#define SMPC_COMREG	REG8(0x2010001F)
#define SMPC_SF		REG8(0x20100063)
#define SMPC_CKCHG352	0x0E
#define SMPC_CKCHG320	0x0F

#define SCU_IST		REG32(0x25FE00A4)
#define SCU_IMS_REG	REG32(SCU_IMS)
/* Every source masked, and what a program reads in the mask's copy at its start on the console's BIOS. */
#define SCU_IMS_ALL	0xFFFFFFFFu

#define VDP2_VRAM	0x25E00000
#define TVMD		REG16(0x25F80000)
#define BKTAU		REG16(0x25F800AC)
#define BKTAL		REG16(0x25F800AE)

/* The CD block (spec/cdblock/interface.md). */
#define CD_DATA		REG32(0x25818000)
#define CD_HIRQ		REG16(0x25890008)
#define CD_CR1		REG16(0x25890018)
#define CD_CR2		REG16(0x2589001C)
#define CD_CR3		REG16(0x25890020)
#define CD_CR4		REG16(0x25890024)
#define HIRQ_CMOK	0x0001
#define HIRQ_DRDY	0x0002
#define HIRQ_ESEL	0x0040
#define HIRQ_EHST	0x0080
#define HIRQ_EFLS	0x0200
#define CD_REJECT	0xFF
#define CD_WAIT		0x80
#define CD_STATUS	0x0F
#define CD_PAUSE	1
#define CD_STANDBY	2
#define CD_PLAY		3

#define SECTOR_BYTES	2048
#define IP_SECTORS	16
#define IP_ADDRESS	0x06002000	/* where the console loads IP.BIN (saturn-fullset's ip.x) */
#define IP_FIRST_READ	0xF0		/* the header's 1st read address (ip.sx) */
#define LWRAM		0x00200000
#define HWRAM		0x06000000
#define RAM_BYTES	0x00100000
/* The lowest address the program may take in high work RAM: below are the tables, the stacks and IP.BIN. */
#define PROGRAM_LOWEST	0x06004000

extern void rte_entry(void);
extern void exception_entry(void);
extern const char scu_stubs[];
extern void backup_init(void *library, void *work, uint8_t *devices);
void scu_dispatch(uint32_t source) __attribute__((used));
extern void __attribute__((noreturn)) enter(uint32_t pc, uint32_t stack, uint32_t sr, uint32_t vbr);
void fail(uint32_t why) __attribute__((noreturn, used));

static inline uint32_t sr_get(void)
{
	uint32_t sr;
	__asm__ volatile ("stc sr, %0" : "=r" (sr));
	return sr;
}

static inline void sr_set(uint32_t sr)
{
	__asm__ volatile ("ldc %0, sr" :: "r" (sr) : "memory", "t");
}

/* ---- the failure screen ---------------------------------------------------------------------------------------- */

static void sci_puts(const char *s)
{
	for(; *s; s++)
	{
		while(!(SSR & 0x80)) { }	/* TDRE */
		TDR = (uint8_t)*s;
		SSR &= (uint8_t)~0x80;
	}
}

void fail(uint32_t why)
{
	static const uint16_t colours[] = { 0, 0x801F, 0xFC1F, 0x83FF, 0xFFE0, 0xFFFF, 0xFC00, 0x83E0 };
	static const char * const lines[] =
	{
		"",
		"no disc, or the CD block does not answer",
		"the CD block rejected a command",
		"the disc has no IP.BIN header",
		"no first file in the disc's root directory",
		"the IP.BIN's 1st read address can't take the first file",
		"a CPU exception with no handler",
		"a BIOS service this boot ROM does not have",
	};

	sr_set(SR_MASKED);
	REG32(FAIL_WORD) = BOOTROM_FAILED | why;
	/* The back screen alone, its colour in VRAM's first word (ST-058-R2, TVMD and BKTA). */
	REG16(VDP2_VRAM) = colours[why];
	BKTAU = 0;
	BKTAL = 0;
	TVMD = 0x8000;
	/* The SCI as a sender: asynchronous, 8N1, P-phi/4 (SH7604 hardware manual, section 13). */
	SCR = 0;
	SMR = 0;
	BRR = 1;
	SCR = 0x20;
	sci_puts("chevoz bootrom: ");
	sci_puts(lines[why]);
	sci_puts("\n");
	for(;;) { }
}

static void no_service(void)
{
	fail(FAIL_SERVICE);
}

/* ---- the services ---------------------------------------------------------------------------------------------- */

static void default_handler_set(uint32_t at)
{
	REG16(at) = 0x000B;		/* rts */
	REG16(at + 2) = 0x0009;		/* nop */
}

static uint32_t vector_default(uint32_t vector)
{
	const uint32_t v = vector & 0xFF;

	/* The CPU's exceptions that don't return: illegal instructions and address errors (table 4.3). */
	if(v == 4 || v == 6 || v == 9 || v == 10) return (uint32_t)exception_entry;
	if(vector < 0x100 && v >= 0x40 && v < 0x60) return (uint32_t)scu_stubs + (v - SCU_FIRST_VECTOR) * 6;
	return (uint32_t)rte_entry;
}

/* cpu_intc_ihr_set and _get: a vector's place in the work RAM's table, the slave's 100H above (cpu/intc.h). */
static void cpu_set(uint32_t vector, uint32_t handler)
{
	REG32(MASTER_VECTORS + vector * 4) = handler ? handler : vector_default(vector);
}

static uint32_t cpu_get(uint32_t vector)
{
	return REG32(MASTER_VECTORS + vector * 4);
}

/* ---- the SCU's interrupts -------------------------------------------------------------------------------------- */

/* Written from the SCU User's Manual (ST-097, table 2.1 for the vectors 40H-5FH and their levels, and the IMS
 * register), the SH7604 hardware manual's exception handling and the SH C ABI. A program knows only the services'
 * addresses (bootrom.h); how they work here is this ROM's own design.
 *
 * The priority table has a long for each vector from 40H: the SR its handler runs with (I3-I0) in the upper half,
 * the IMS bits set while it runs in the lower one.
 * //? That layout is the one public descriptions of the console's service give; it was not read on the console.
 *
 * IMS can't be read back. SVC_SCU_MASK is the program's copy of what it wants masked, and SCU_BLOCKED holds what the
 * handlers running now add to it: the register is always the OR of the two, so a handler's own mask changes stay
 * after it returns. */
static void ims_write(void)
{
	SCU_IMS_REG = REG32(SVC_SCU_MASK) | REG32(SCU_BLOCKED);
}

/* Called by start.S's scu_interrupt with every register the handler may change already on the stack. */
void scu_dispatch(uint32_t source)
{
	sr_set(SR_MASKED);
	const uint32_t entry = REG32(SCU_PRIORITIES + source * 4);
	void (* const handler)(void) = (void (*)(void))REG32(SCU_HANDLERS + source * 4);
	const uint32_t outer = REG32(SCU_BLOCKED);

	REG32(SCU_BLOCKED) = outer | (entry & 0xFFFF);
	ims_write();
	sr_set(entry >> 16 & SR_MASKED);
	handler();
	sr_set(SR_MASKED);		/* nothing comes in between this and the RTE, which puts SR back */
	REG32(SCU_BLOCKED) = outer;
	ims_write();
}

static void scu_set(uint32_t vector, uint32_t handler)
{
	if(vector - SCU_FIRST_VECTOR < SCU_VECTORS)
		REG32(SCU_HANDLERS + (vector - SCU_FIRST_VECTOR) * 4) = handler ? handler : DEFAULT_HANDLER;
}

static uint32_t scu_get(uint32_t vector)
{
	return vector - SCU_FIRST_VECTOR < SCU_VECTORS ? REG32(SCU_HANDLERS + (vector - SCU_FIRST_VECTOR) * 4)
		: DEFAULT_HANDLER;
}

static void scu_priority_set(const uint32_t *table)
{
	const uint32_t sr = sr_get();

	sr_set(SR_MASKED);
	for(uint32_t i = 0; i < SCU_VECTORS; i++) REG32(SCU_PRIORITIES + i * 4) = table[i];
	sr_set(sr);
}

/* The table at the start: a handler is interrupted only by a higher level of table 2.1. SR does that in the SH-2,
 * and IMS holds back the sources of its level and below. */
static void scu_priorities_default(void)
{
	/* Table 2.1: the internal sources in IMS's bit order (vectors 40H-4DH), then 4EH and 4FH, which it does not use
	 * (they get the top level), then the external ones (50H-5FH: four of level 7, four of 4, eight of 1). */
	static const uint8_t level[SCU_VECTORS] =
	{
		15, 14, 13, 12, 11, 10, 9, 8, 8, 6, 6, 5, 3, 2, 15, 15,
		7, 7, 7, 7, 4, 4, 4, 4, 1, 1, 1, 1, 1, 1, 1, 1,
	};

	for(uint32_t i = 0; i < SCU_VECTORS; i++)
	{
		uint32_t blocked = 0;

		for(uint32_t other = 0; other < 14; other++)
			if(level[other] <= level[i]) blocked |= 1u << other;
		/* One bit, 15, masks every external source: only for a level that none of them is above. */
		if(level[i] >= 7) blocked |= SCU_IMS_EXTERNAL;
		REG32(SCU_PRIORITIES + i * 4) = (uint32_t)level[i] << 20 | blocked;
	}
}

static void scu_mask_change(uint32_t and_mask, uint32_t or_mask)
{
	const uint32_t sr = sr_get();

	sr_set(SR_MASKED);
	const uint32_t mask = (REG32(SVC_SCU_MASK) & and_mask) | or_mask;
	REG32(SVC_SCU_MASK) = mask;
	ims_write();
	sr_set(sr);
}

static void scu_mask_set(uint32_t mask)
{
	scu_mask_change(0, mask);
}

/* The clock change (bios.h): CKCHG, then asleep until the NMI the SMPC gives when it is done (ST-169-R1 p.13, p.30
 * and p.31), which stops the slave and leaves VDP1, VDP2, SCU and SCSP at their power-on values. The console's
 * BIOS comes back with the SCU's mask as its copy has it (libjanus sets it no more, and a program's V-blank-in goes
 * on) and TVMD's HRESO on the new clock's width, the display off: both read by a program of ours on it. */
static void clock_change(uint32_t mode)
{
	const uint32_t sr = sr_get();

	sr_set(SR_MASKED);
	while(SMPC_SF & 1) { }
	SMPC_SF = 1;
	SMPC_COMREG = mode ? SMPC_CKCHG352 : SMPC_CKCHG320;
	__asm__ volatile ("sleep" ::: "memory");
	REG32(SVC_CLOCK_MODE) = mode ? 1 : 0;
	ims_write();
	TVMD = mode ? 1 : 0;
	sr_set(sr);
}

/* ---- the start of both SH-2s ----------------------------------------------------------------------------------- */

/* The bus and the on-chip registers as the console's BIOS leaves them (saturn-fullset docs/decisions.md, "The BSC
 * the BIOS leaves" and "What the BIOS leaves"). The slave's vector numbers and priorities are taken as the
 * master's. //? They were read on the master. */
static void cpu_state(int slave)
{
	if(!slave)
	{
		BCR1 = BSC_KEY | 0x03F1;
		BCR2 = BSC_KEY | 0x00FC;
		WCR = BSC_KEY | 0x5555;
		MCR = BSC_KEY | 0x0078;
		RTCOR = BSC_KEY | 0x0036;
		RTCSR = BSC_KEY | 0x0008;	/* phi/4; CMF sets as it runs */
	}
	else
	{
		BCR1 = BSC_KEY | 0x03F1;
		BCR2 = BSC_KEY | 0x00FC;
		WCR = BSC_KEY | 0x5555;
		MCR = BSC_KEY | 0x0070;
	}
	VCRA = 0x6061;
	VCRB = 0x6263;
	VCRC = 0x6465;
	VCRD = 0x6600;
	VCRWDT = 0x6869;
	VCRDIV = 0x6E;
	VCRDMA0 = 0x6D;
	VCRDMA1 = 0x6C;
	IPRA = 0x0000;
	IPRB = 0x0F00;
	CCR = 0x10;		/* purge */
	CCR = 0x01;		/* the cache on */
}

/* ---- the CD block ---------------------------------------------------------------------------------------------- */

/* A limit for the waits, on the FRT at phi/128: 1 overflow is about 0.3 s. */
static void clock_start(void)
{
	TCR = 2;
	FRC_H = 0;
	FRC_L = 0;
	(void)FTCSR;
	FTCSR = 0;
}

static void clock_tick(uint32_t *overflows)
{
	if(FTCSR & 0x02)
	{
		FTCSR = 0;
		if(++*overflows > 200) fail(FAIL_DRIVE);	/* a minute */
	}
}

static void hirq_wait(uint32_t flag)
{
	uint32_t overflows = 0;

	clock_start();
	while(!(CD_HIRQ & flag)) clock_tick(&overflows);
}

/* A command and its answer (interface.md 2): sent again while the block says WAIT. `flags` are the HIRQ bits the
 * caller will wait for, cleared with CMOK. Returns 0 for a REJECT. */
static int cd_try(uint16_t answer[4], uint16_t c1, uint16_t c2, uint16_t c3, uint16_t c4, uint16_t flags)
{
	uint32_t overflows = 0;

	for(;;)
	{
		CD_HIRQ = (uint16_t)~(HIRQ_CMOK | flags);
		CD_CR1 = c1;
		CD_CR2 = c2;
		CD_CR3 = c3;
		CD_CR4 = c4;
		hirq_wait(HIRQ_CMOK);
		answer[0] = CD_CR1;
		answer[1] = CD_CR2;
		answer[2] = CD_CR3;
		answer[3] = CD_CR4;
		if((answer[0] >> 8) == CD_REJECT) return 0;
		if(!(answer[0] >> 8 & CD_WAIT)) return 1;
		clock_tick(&overflows);
	}
}

static void cd(uint16_t answer[4], uint16_t c1, uint16_t c2, uint16_t c3, uint16_t c4, uint16_t flags)
{
	if(!cd_try(answer, c1, c2, c3, c4, flags)) fail(FAIL_CD_COMMAND);
}

/* The next `sectors` sectors that reach partition 0, copied to `to` as they come, so a file longer than the
 * buffer's 200 sectors goes through it (buffer.md). */
static void cd_sectors(uint32_t *to, uint32_t sectors)
{
	uint16_t r[4];
	uint32_t overflows = 0;

	while(sectors)
	{
		cd(r, 0x5100, 0, 0, 0, 0);
		uint32_t n = r[3];
		if(!n)
		{
			clock_tick(&overflows);
			continue;
		}
		if(n > sectors) n = sectors;
		cd(r, 0x6300, 0, 0, (uint16_t)n, HIRQ_DRDY | HIRQ_EHST);
		hirq_wait(HIRQ_DRDY);
		for(uint32_t i = 0; i < n * (SECTOR_BYTES / 4); i++) *to++ = CD_DATA;
		cd(r, 0x0600, 0, 0, 0, 0);
		hirq_wait(HIRQ_EHST);
		sectors -= n;
		overflows = 0;
		clock_start();
	}
}

/* The drive with its disc found, the disc check run so that sectors are delivered (auth.md), 2048 bytes a sector
 * and the filters as at startup. */
static void cd_start(void)
{
	uint16_t r[4];
	uint32_t overflows = 0;

	clock_start();
	for(;;)
	{
		cd(r, 0x0000, 0, 0, 0, 0);
		const uint32_t status = r[0] >> 8 & CD_STATUS;
		if(status == CD_PAUSE || status == CD_STANDBY || status == CD_PLAY) break;
		clock_tick(&overflows);
	}
	cd(r, 0xE000, 0, 0, 0, HIRQ_EFLS);
	hirq_wait(HIRQ_EFLS);
	cd(r, 0x6000, 0, 0, 0, HIRQ_ESEL);
	cd(r, 0x48FC, 0, 0, 0, HIRQ_ESEL);
	hirq_wait(HIRQ_ESEL);
	cd(r, 0x3000, 0, 0x0000, 0, HIRQ_ESEL);
	hirq_wait(HIRQ_ESEL);
}

static void ip_load(void)
{
	uint16_t r[4];

	/* 10, CD Play: FAD 150, 16 frames (play.md). */
	cd(r, 0x1080, 150, 0x0080, IP_SECTORS, 0);
	cd_sectors((uint32_t *)IP_ADDRESS, IP_SECTORS);
}

/* The root directory's first record that is a file: its ID and its bytes (files.md: 70, 73, and what counts as a
 * directory). */
static uint32_t first_file(uint32_t *bytes)
{
	uint16_t r[4];

	cd(r, 0x7000, 0, 0x00FF, 0xFFFF, HIRQ_EFLS);
	hirq_wait(HIRQ_EFLS);
	for(uint32_t id = 2; id < 256; id++)
	{
		uint16_t record[6];

		if(!cd_try(r, 0x7300, 0, (uint16_t)(id >> 16), (uint16_t)id, HIRQ_DRDY)) break;
		hirq_wait(HIRQ_DRDY);
		for(uint32_t i = 0; i < 3; i++)
		{
			const uint32_t two = CD_DATA;
			record[2 * i] = (uint16_t)(two >> 16);
			record[2 * i + 1] = (uint16_t)two;
		}
		cd(r, 0x0600, 0, 0, 0, 0);
		const uint32_t attributes = record[5] & 0xFF;
		const uint32_t directory = (attributes & 0xF8) ? (attributes & 0x80) : (attributes & 0x02);
		if(directory) continue;
		*bytes = (uint32_t)record[2] << 16 | record[3];
		return id;
	}
	fail(FAIL_NO_FILE);
}

static uint32_t program_load(void)
{
	static const char id[16] = "SEGA SEGASATURN ";
	const uint8_t *ip = (const uint8_t *)IP_ADDRESS;
	uint16_t r[4];
	uint32_t bytes;

	cd_start();
	ip_load();
	for(uint32_t i = 0; i < sizeof id; i++)
		if(ip[i] != (uint8_t)id[i]) fail(FAIL_NO_IP);
	const uint32_t to = *(const uint32_t *)(IP_ADDRESS + IP_FIRST_READ);
	const uint32_t file = first_file(&bytes);
	const uint32_t sectors = (bytes + SECTOR_BYTES - 1) / SECTOR_BYTES;
	if(!bytes) fail(FAIL_NO_FILE);
	//? The header's 1st read size (F4H) is not looked at: the whole file is loaded.
	const int high = to >= PROGRAM_LOWEST && to < HWRAM + RAM_BYTES && sectors * SECTOR_BYTES <= HWRAM + RAM_BYTES - to;
	const int low = to >= LWRAM && to < LWRAM + RAM_BYTES && sectors * SECTOR_BYTES <= LWRAM + RAM_BYTES - to;
	if((to & 3) || !(high || low)) fail(FAIL_ADDRESS);
	cd(r, 0x7400, 0, (uint16_t)(file >> 16), (uint16_t)file, HIRQ_EFLS);
	cd_sectors((uint32_t *)to, sectors);
	hirq_wait(HIRQ_EFLS);
	cd(r, 0x48FC, 0, 0, 0, HIRQ_ESEL);
	hirq_wait(HIRQ_ESEL);
	return to;
}

/* The work RAM a program finds: both vector tables, the services' pointers and words (bootrom.h) and the SCU's
 * handlers, priorities and mask with nothing registered and every source masked. */
static void work_ram_services(void)
{
	/* 80H vectors a table: past the master's are the services (06000200H on). The slave's table answers to the
	 * numbers from 100H (cpu_set). */
	for(uint32_t i = 0; i < 0x80; i++)
	{
		REG32(MASTER_VECTORS + i * 4) = vector_default(i);
		REG32(SLAVE_VECTORS + i * 4) = vector_default(0x100 + i);
	}

	default_handler_set(DEFAULT_HANDLER);
	for(uint32_t i = 0; i < SCU_VECTORS; i++) REG32(SCU_HANDLERS + i * 4) = DEFAULT_HANDLER;
	scu_priorities_default();
	REG32(SCU_BLOCKED) = 0;
	REG32(SVC_SCU_MASK) = SCU_IMS_ALL;
	ims_write();
	SCU_IST = 0;		/* nothing left pending from the start */
	REG32(SVC_CLOCK_MODE) = 0;

	REG32(SVC_SCU_PRIORITY_SET) = (uint32_t)scu_priority_set;
	REG32(SVC_SCU_SET) = (uint32_t)scu_set;
	REG32(SVC_SCU_GET) = (uint32_t)scu_get;
	REG32(SVC_CPU_SET) = (uint32_t)cpu_set;
	REG32(SVC_CPU_GET) = (uint32_t)cpu_get;
	REG32(SVC_CLOCK_CHANGE) = (uint32_t)clock_change;
	REG32(SVC_SCU_MASK_SET) = (uint32_t)scu_mask_set;
	REG32(SVC_SCU_MASK_CHANGE) = (uint32_t)scu_mask_change;
	REG32(SVC_CD_PLAYER) = (uint32_t)no_service;
	REG32(SVC_BACKUP_INIT) = (uint32_t)backup_init;
}

void __attribute__((noreturn)) reset_c(void)
{
	const int slave = (BCR1 & BCR1_SLAVE) != 0;

	cpu_state(slave);
	if(slave)
	{
		/* cpu_intc_ihr_set(CPU_INTC_INTERRUPT_SLAVE_ENTRY, ...) says where the slave starts (cpu_dual.c). */
		const uint32_t entry = REG32(MASTER_VECTORS + 0x94 * 4);
		while(!entry) __asm__ volatile ("sleep");
		enter(entry, SLAVE_STACK, SR_MASKED, SLAVE_VECTORS);
	}
	SCU_IMS_REG = SCU_IMS_ALL;
	SCU_IST = 0;
	work_ram_services();
	const uint32_t program = program_load();
	TCR = 0;
	FRC_H = 0;
	FRC_L = 0;
	(void)FTCSR;
	FTCSR = 0;
	CCR = 0x11;	/* purge, on: the program was written as data */
	//? The SR a program is entered with: 0, every interrupt open, with the SCU's sources all masked.
	enter(program, MASTER_STACK, 0, MASTER_VECTORS);
}
