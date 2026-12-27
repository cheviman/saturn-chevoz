/*
 *    Name:         program.c
 *    Description:  The program of chevoz's SCI tests (#348), a boot ROM run by both SH-2s, each on its own SCI at 9600
 *                  bit/s. Built plain it echoes what comes, polling; with -DRXI, from its receive interrupts. A
 *                  receive error is answered "!O", "!F" or "!P" and cleared (SH7604 hardware manual, figure 13.7).
 *                  ENQ is answered ACK, for a PC program to know the receiver is on; '#' is echoed and then nothing is
 *                  read for a while, with the interrupts masked, so the bytes behind it overrun. -DPARITY: even parity.
 *                  -DBLOCK=<side> (0 or 1), for two emulators joined: each CPU sends a block of its own while it takes
 *                  the other's, then sends what it took. -DDMA (#352): after '>' (answered '+') the DMAC takes a block of
 *                  DMA_BYTES on RXI and sends it back on TXI; then "r<n>t<n>", the RXI and TXI the CPU took, 0 and 1.
 *                  -DNO_REQUEST with it: DRCR left at DREQ, which nobody asserts, so no block comes back.
 *    Version:      0.1.1
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */
#include <stdint.h>

// The SCI (SH7604 hardware manual, table 13.2, p. 335) and the interrupt controller's IPRB (5.3.2) and VCRA (5.3.4).
#define SMR (*(volatile uint8_t*)0xFFFFFE00u)
#define BRR (*(volatile uint8_t*)0xFFFFFE01u)
#define SCR (*(volatile uint8_t*)0xFFFFFE02u)
#define TDR (*(volatile uint8_t*)0xFFFFFE03u)
#define SSR (*(volatile uint8_t*)0xFFFFFE04u)
#define RDR (*(volatile uint8_t*)0xFFFFFE05u)
#define IPRB (*(volatile uint16_t*)0xFFFFFE60u)
#define VCRA (*(volatile uint16_t*)0xFFFFFE62u)
#define SCR_TIE 0x80
#define SCR_RIE 0x40
#define SCR_TE 0x20
#define SCR_RE 0x10
#define SSR_TDRE 0x80
#define SSR_RDRF 0x40
#define SSR_ORER 0x20
#define SSR_FER 0x10
#define SSR_PER 0x08
#define SMR_PE 0x20
// 9600 bit/s at 28.7 MHz (table 13.3, p. 348).
#define BRR_9600 22
#define SCI_LEVEL 12
#define ERI_VECTOR 0x40
#define RXI_VECTOR 0x41
#define TXI_VECTOR 0x42
// VCRB (5.3.5) and the DMAC (SH7604 hardware manual, table 9.2): channel 0 sends, channel 1 receives.
#define VCRB (*(volatile uint16_t*)0xFFFFFE64u)
#define DRCR0 (*(volatile uint8_t*)0xFFFFFE71u)
#define DRCR1 (*(volatile uint8_t*)0xFFFFFE72u)
#define SAR0 (*(volatile uint32_t*)0xFFFFFF80u)
#define DAR0 (*(volatile uint32_t*)0xFFFFFF84u)
#define TCR0 (*(volatile uint32_t*)0xFFFFFF88u)
#define CHCR0 (*(volatile uint32_t*)0xFFFFFF8Cu)
#define SAR1 (*(volatile uint32_t*)0xFFFFFF90u)
#define DAR1 (*(volatile uint32_t*)0xFFFFFF94u)
#define TCR1 (*(volatile uint32_t*)0xFFFFFF98u)
#define CHCR1 (*(volatile uint32_t*)0xFFFFFF9Cu)
#define DMAOR (*(volatile uint32_t*)0xFFFFFFB0u)
#define CHCR_TE 0x2u
// Byte, the memory side up, the other fixed, AR = 0, DS = 1 (the note in 9.2.6), DE = 1.
#define CHCR_SEND 0x1041u
#define CHCR_RECEIVE 0x4041u
#define DMA_BYTES 200
// SSHON (ST-169-R1, table 2.3, p. 12) by the SMPC's COMREG, cache-through.
#define SMPC_COMREG (*(volatile uint8_t*)0x2010001Fu)
#define SMPC_SF (*(volatile uint8_t*)0x20100063u)
#define SMPC_SSHON 0x02u
#define ENQ 0x05
#define ACK 0x06
#define STALL 40000u
#define BLOCK_BYTES 64

extern uint32_t bss_start[], bss_end[];
void start(void);
void eri(void) __attribute__((interrupt_handler));
void rxi(void) __attribute__((interrupt_handler));
void txi(void) __attribute__((interrupt_handler));

// Both SH-2s take the same reset vector (SH7604 hardware manual, table 4.4). ERI's and RXI's vectors are the ones
// VCRA gives; VBR is 0 from the reset.
__attribute__((section(".vectors"), used)) const uintptr_t vectors[TXI_VECTOR + 1] = {
	(uintptr_t)start, 0x06100000u, (uintptr_t)start, 0x06100000u,
	[ERI_VECTOR] = (uintptr_t)eri, [RXI_VECTOR] = (uintptr_t)rxi, [TXI_VECTOR] = (uintptr_t)txi,
};

// The slave takes its own stack: BCR1's MASTER bit, 15 of the word at H'FFFFFFE2, is 1 on it (7.2.1).
__asm__(
	"	.section .text.start, \"ax\"\n"
	"	.global _start\n"
	"_start:\n"
	"	mov.l	1f, r0\n"
	"	mov.w	@r0, r0\n"
	"	cmp/pz	r0\n"
	"	bt	0f\n"
	"	mov.l	2f, r15\n"
	"0:	mov.l	3f, r0\n"
	"	jmp	@r0\n"
	"	nop\n"
	"	.align 2\n"
	"1:	.long 0xFFFFFFE2\n"
	"2:	.long 0x060F0000\n"
	"3:	.long _run\n");

// What RXI and ERI took, for the main loop to send: one ring a CPU.
struct Ring { volatile uint8_t bytes[256]; volatile unsigned in, out; };
static struct Ring rings[2];

static int self(void) { return *(volatile int16_t*)0xFFFFFFE2u < 0; }

static void push(struct Ring* r, uint8_t byte) { r->bytes[r->in++ & 255] = byte; }

static void send(uint8_t byte)
{
	while(!(SSR & SSR_TDRE)) {}
	TDR = byte;
	SSR = (uint8_t)~SSR_TDRE;
}

// The error flags read as 1 and written 0 (13.2.7), and what they say.
static void take_errors(uint8_t ssr, struct Ring* r)
{
	SSR = (uint8_t)~(SSR_ORER | SSR_FER | SSR_PER);
	push(r, '!');
	push(r, ssr & SSR_ORER ? 'O' : ssr & SSR_FER ? 'F' : 'P');
}

static uint8_t take_byte(void)
{
	const uint8_t byte = RDR;
	SSR = (uint8_t)~SSR_RDRF;
	return byte;
}

// The interrupts the CPU takes in the DMAC's test (#352).
static volatile unsigned taken_rxi[2], taken_txi[2];

void txi(void) { SCR = SCR_TE | SCR_RE; taken_txi[self()]++; }
void eri(void) { take_errors(SSR, &rings[self()]); }
void rxi(void)
{
	(void)SSR;
	taken_rxi[self()]++;
	push(&rings[self()], take_byte());
}

static void set_mask(unsigned level)
{
	unsigned sr;
	__asm__ volatile("stc sr, %0" : "=r"(sr));
	sr = (sr & ~0xF0u) | level << 4;
	__asm__ volatile("ldc %0, sr" : : "r"(sr));
}

static void open_sci(uint8_t scr)
{
	SCR = 0;
#ifdef PARITY
	SMR = SMR_PE;
#else
	SMR = 0;
#endif
	BRR = BRR_9600;
	(void)SSR;
	SCR = scr;
}

#ifdef DMA
static uint8_t poll_byte(void)
{
	while(!(SSR & SSR_RDRF)) {}
	return take_byte();
}

static void serve(int cpu)
{
	// Uncached: the DMAC writes it behind the cache's back.
	const uintptr_t buffer = 0x26080000u + (uintptr_t)cpu * 0x1000u;
	IPRB = SCI_LEVEL << 12;
	VCRA = ERI_VECTOR << 8 | RXI_VECTOR;
	VCRB = TXI_VECTOR << 8;
	open_sci(SCR_TE | SCR_RE);
	for(uint8_t byte = poll_byte(); byte != '>'; byte = poll_byte())
		if(byte == ENQ) send(ACK);
	set_mask(0);
	DMAOR = 1;
#ifndef NO_REQUEST
	DRCR1 = 1;   // RXI
	DRCR0 = 2;   // TXI
#endif
	SAR1 = 0xFFFFFE05u;
	DAR1 = buffer;
	TCR1 = DMA_BYTES;
	CHCR1 = CHCR_RECEIVE;
	SCR = SCR_TE | SCR_RE | SCR_RIE;
	send('+');
	while(!(CHCR1 & CHCR_TE)) {}
	while(!(SSR & SSR_TDRE)) {}
	SAR0 = buffer;
	DAR0 = 0xFFFFFE03u;
	TCR0 = DMA_BYTES;
	CHCR0 = CHCR_SEND;
	SCR = SCR_TE | SCR_RE | SCR_TIE;   // TDRE stands: the request is up
	while(!(CHCR0 & CHCR_TE) || !taken_txi[cpu]) {}
	send('r');
	send((uint8_t)('0' + taken_rxi[cpu]));
	send('t');
	send((uint8_t)('0' + taken_txi[cpu]));
	for(;;) {}
}
#elif defined(BLOCK)
// The block CPU `cpu` of side `side` sends: four different texts.
static uint8_t block_byte(int side, int cpu, int i) { return (uint8_t)(i * 7 + side * 64 + cpu * 128 + 1); }

static void serve(int cpu)
{
	static uint8_t taken[2][BLOCK_BYTES];
	open_sci(SCR_TE | SCR_RE);
	for(volatile unsigned wait = 0; wait < 1000u; wait++) {}
	for(int sent = 0, got = 0; sent < BLOCK_BYTES || got < BLOCK_BYTES;)
	{
		const uint8_t ssr = SSR;
		if(ssr & (SSR_ORER | SSR_FER | SSR_PER)) { send('!'); for(;;) {} }
		if((ssr & SSR_RDRF) && got < BLOCK_BYTES) taken[cpu][got++] = take_byte();
		if((ssr & SSR_TDRE) && sent < BLOCK_BYTES) { TDR = block_byte(BLOCK, cpu, sent++); SSR = (uint8_t)~SSR_TDRE; }
	}
	// Nothing more is taken: the other's second block is its own affair.
	SCR = SCR_TE;
	for(int i = 0; i < BLOCK_BYTES; i++) send(taken[cpu][i]);
	for(;;) {}
}
#else
static void serve(int cpu)
{
	struct Ring* r = &rings[cpu];
#ifdef RXI
	IPRB = SCI_LEVEL << 12;
	VCRA = ERI_VECTOR << 8 | RXI_VECTOR;
	open_sci(SCR_TE | SCR_RE | SCR_RIE);
	set_mask(0);
#else
	open_sci(SCR_TE | SCR_RE);
#endif
	for(;;)
	{
#ifndef RXI
		const uint8_t ssr = SSR;
		if(ssr & (SSR_ORER | SSR_FER | SSR_PER)) take_errors(ssr, r);
		else if(ssr & SSR_RDRF) push(r, take_byte());
#endif
		if(r->out != r->in)
		{
			const uint8_t byte = r->bytes[r->out++ & 255];
			send(byte == ENQ ? ACK : byte);
			if(byte == '#')
			{
				set_mask(15);
				for(volatile unsigned wait = 0; wait < STALL; wait++) {}
#ifdef RXI
				set_mask(0);
#endif
			}
		}
	}
}
#endif

void run(void)
{
	const int cpu = self();
	if(!cpu)
	{
		for(uint32_t* p = bss_start; p < bss_end; p++) *p = 0;
		SMPC_SF = 1;
		SMPC_COMREG = SMPC_SSHON;
	}
	serve(cpu);
}
