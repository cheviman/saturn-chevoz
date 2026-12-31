/*
 * Name:         hal_sh1.c
 * Description:  The hardware layer on the SH-1 (#180): the interface chip (spec/cdblock/board.md section 4), DMA
 *               channel 1, and the drive link on SCI0, ITU3's capture of COMREQ and PB2 (drive.md section 1), with
 *               channel 1's end, the strobe and the received byte as interrupts.
 *               Every page below is the SH7032/SH7034 Hardware Manual's (REJ09B0272-0700, Rev. 7.00), as printed. The
 *               interrupt vectors are third_party/cdblock's (its Table 5.3).
 *               The bus state controller and the pin function controller are set up here for spec/cdblock/board.md's
 *               map and pins; what it doesn't say is marked //?. None of it has run on a console.
 * Version:      0.2.0
 * Created:      26-12-2026
 * Modified:     31-12-2026 (0.1.1: #380, the timer, serial and interrupt values named; 0.2.0: the bus state and pin function controllers, DREQ0 by its edge, the reserved bits of TIOR and TIER written 1)
 * Author:       Sebastian Toyos
 */
#include "../cdfw.h"

#define REG8(a) (*(volatile uint8_t *)(a))
#define REG16(a) (*(volatile uint16_t *)(a))
#define REG32(a) (*(volatile uint32_t *)(a))

/* The interface chip (board.md 4.1). */
#define CHIP 0x0a000000u
#define CHIP_DATA REG16(CHIP + 0x00)
#define CHIP_TRANSFER REG16(CHIP + 0x02)
#define CHIP_FLAGS REG16(CHIP + 0x04)
#define CHIP_DECODER_FLAGS REG16(CHIP + 0x06)
#define CHIP_ENABLE REG16(CHIP + 0x08)
#define CHIP_DECODER_ENABLE REG16(CHIP + 0x0a)
#define CHIP_0C REG16(CHIP + 0x0c)
#define CHIP_CR(n) REG16(CHIP + 0x10 + 2 * (n))
#define CHIP_DECODER_CONTROL REG16(CHIP + 0x1a)
#define CHIP_DECODER_STATUS REG16(CHIP + 0x1c)
#define CHIP_HIRQ REG16(CHIP + 0x1e)
#define FLAG_COMMAND 0x0001
#define FLAG_RESPONSE_READ 0x0002
#define TRANSFER_EMPTY 0x0004   /* reads 1 when the FIFO is empty (board.md 4.4) //? one console read agrees */

#define FLAG_HEADER 0x0010
#define DECODER_SET_UP 0x0040   /* set by the drive's setup and kept (board.md 4.5) */

/* DMAC channel 0: single address from the chip to memory, DREQ0 falling edge, cycle steal, words (board.md 4.5 and
 * tests/cdblock/host_board.s). */
#define DMAC_DAR0 REG32(0x05ffff44u)
#define DMAC_TCR0 REG16(0x05ffff4au)
#define DMAC_CHCR0 REG16(0x05ffff4eu)
/* DM 01, RS 0011, DS 1 (DREQ0 by its falling edge), TS 1, IE 1, DE 1 (CHCR, pp. 186-190). */
#define CHCR_SECTOR 0x432d
#define SECTOR_WORDS 1170

/* DMAC channel 1. */
#define DMAC_SAR1 REG32(0x05ffff50u)
#define DMAC_DAR1 REG32(0x05ffff54u)
#define DMAC_OR REG16(0x05ffff48u)
#define DMAC_TCR1 REG16(0x05ffff5au)
#define DMAC_CHCR1 REG16(0x05ffff5eu)
#define CHCR_TE 0x0002
/* Single address mode, DREQ1 low level, burst, words (board.md 4.4): RS 0010 memory to device with SM 01, RS 0011
 * device to memory with DM 01; TM (bit 4), TS (bit 3), DE (bit 0) (SH7034 manual, CHCR). */
#define CHCR_TO_HOST 0x121d
#define CHCR_FROM_HOST 0x431d

/* SCI0, ITU3 and port B. */
#define SCI_SMR REG8(0x05fffec0u)
#define SCI_BRR REG8(0x05fffec1u)
#define SCI_SCR REG8(0x05fffec2u)
#define SCI_TDR REG8(0x05fffec3u)
#define SCI_SSR REG8(0x05fffec4u)
#define SCI_RDR REG8(0x05fffec5u)
#define ITU3_TIOR REG8(0x05ffff23u)
#define ITU3_TSR REG8(0x05ffff25u)
#define PBDR_LOW REG8(0x05ffffc3u)
#define SSR_TDRE 0x80
#define SSR_RDRF 0x40
#define SSR_ORER 0x20
#define TSR_IMFB 0x02
#define PB_COMSYNC 0x04
#define ITU3_TIER REG8(0x05ffff24u)
#define TIER_IMIEB 0x7a        /* IMIEB; bits 6-3 are reserved and written 1 (p. 251) */
#define INTC_IPRC REG16(0x05ffff88u)   /* DMAC0 and DMAC1 in bits 15-12 */
#define INTC_IPRD REG16(0x05ffff8au)   /* ITU3 in bits 11-8, SCI0 in bits 3-0 */
#define SCR_RIE 0x40
/* The levels, four bits a source: DMAC0/1 in IPRC's bits 15-12, ITU3 in IPRD's 11-8 and SCI0 in its 3-0 (Table 5.4,
 * p. 74). */
#define IPRC_DMAC_LEVEL_8 0x8000
#define IPRD_ITU3_AND_SCI0_LEVEL_6 0x0606
/* SMR's C/A, clocked synchronous (p. 358); BRR 99 is 50,000 bit/s at 20 MHz (Table 13.4); SCR's TE and RE. */
#define SMR_CLOCKED_SYNCHRONOUS 0x80
#define BRR_50000_BIT_S 99
#define SCR_TE_RE 0x30
/* TIOR's IOB 101 in bits 6-4: GRB captures falling edges; bit 3 is reserved and written 1 (p. 248). */
#define TIOR_CAPTURE_B_FALLING 0x58
/* DMAOR's DME, the DMAC's master enable, with PR 00, the fixed priority (p. 190). */
#define DMAOR_DME 0x0001
/* ITU channel 0, the 10 ms of hal_tick: phi/8 is 2.5 MHz, so GRA at 24999 clears the counter every 25000 counts.
 * TCR: CCLR 01 clears on GRA, TPSC 011 is phi/8 (pp. 245-247); STR0 starts it (p. 234). A TSR flag clears by a 0
 * written after it read 1 (p. 249). */
#define ITU_TSTR REG8(0x05ffff00u)
#define ITU0_TCR REG8(0x05ffff04u)
#define ITU0_TSR REG8(0x05ffff07u)
#define ITU0_TCNT REG16(0x05ffff08u)
#define ITU0_GRA REG16(0x05ffff0au)
#define TCR_CLEAR_ON_GRA_PHI_8 0x23
#define TSTR_STR0 0x01
#define TSR_IMFA 0x01

/* The bus state controller (pp. 109-126), for board.md section 2's map. */
#define BSC_BCR REG16(0x05ffffa0u)
#define BSC_WCR1 REG16(0x05ffffa2u)
#define BSC_WCR2 REG16(0x05ffffa4u)
#define BSC_WCR3 REG16(0x05ffffa6u)
#define BSC_DCR REG16(0x05ffffa8u)
#define BSC_RCR REG16(0x05ffffacu)
#define BSC_RTCSR REG16(0x05ffffaeu)
#define BSC_RTCNT REG16(0x05ffffb0u)
#define BSC_RTCOR REG16(0x05ffffb2u)
/* DRAME: area 1 is DRAM. Multiplexed I/O, warp mode, RD's short duty and the byte strobes stay off (pp. 109-110). */
#define BCR_DRAM 0x8000
/* DCR (pp. 117-119): dual CAS (CW2 0), RAS down, a 2-state precharge, burst, CAS duty 50%, rows and columns
 * multiplexed, 9 column bits (MXC 01). A row hit is then 2 states and a miss 5 (board.md section 2).
 * //? board.md doesn't name the CAS method: CASCR's reset gives the CS1 and CS3 pins to CASH and CASL, dual CAS. */
#define DCR_DRAM 0x7500
/* WCR1 (pp. 111-112): RW1 and WW1, the DRAM's long pitch (2 states a column); the WAIT pin sampled nowhere else
 * (board.md: it is not used); the reserved bits 1. */
#define WCR1_WAITS 0x02ff
/* WCR2 (pp. 113-115): DRW1 and DWW1, the same for a single address DMA cycle, the only area the DMAC's DACK reaches. */
#define WCR2_WAITS 0x0202
/* WCR3 (pp. 115-116): no pull-up on WAIT, areas 0 and 2 one long wait (2 states), area 6 four (5 states). */
#define WCR3_WAITS 0x1800
/* The refresh (pp. 119-123, 158-159): each of its registers takes a word with its password (p. 126). CAS before RAS
 * with one wait (RLW 00); phi/2 and RTCOR 127, a refresh every 256 cycles.
 * //? p. 159 has RTCNT cleared with the match, not whether RTCOR's own count lasts a tick: third_party/cdblock takes
 * RTCOR + 1 counts, as here. */
#define RCR_CAS_BEFORE_RAS 0x5a80
#define RTCOR_256_CYCLES 0x967f
#define RTCNT_CLEARED 0x6900
#define RTCSR_PHI_2 0xa508

/* The pin function controller (Table 15.2, p. 431) and port A's data (p. 448). */
#define PADR REG16(0x05ffffc0u)
#define PAIOR REG16(0x05ffffc4u)
#define PBIOR REG16(0x05ffffc6u)
#define PACR1 REG16(0x05ffffc8u)
#define PACR2 REG16(0x05ffffcau)
#define PBCR1 REG16(0x05ffffccu)
#define PBCR2 REG16(0x05ffffceu)
#define CASCR REG16(0x05ffffeeu)
#define PA7_CHIP_RELEASED 0x0080   /* the interface chip's reset, low holds it (board.md section 1) */
/* PA7 and PA9 outputs (board.md section 7). */
#define PAIOR_OUTPUTS 0x0280
/* DREQ1, DACK1, DREQ0 and DACK0 (PA15-PA12, pp. 432-433), PA11-PA8 ports, the reserved bit 1. */
#define PACR1_PINS 0xff02
/* PA7 and PA3 ports (PA3 is WAIT's pin, tied high), RD, WRH and WRL, CS6 (the card's ROM), RAS, and TIOCA0 where
 * the card's request comes in; the reserved bits 1 (pp. 435-437). */
#define PACR2_PINS 0xbf1a
/* SCK0 (PB12), TxD0 (PB9) and RxD0 (PB8) (pp. 438-441). IRQ6 and IRQ7 are not taken: this firmware polls both. */
#define PBCR1_PINS 0x020a
/* TIOCB3 (PB3), the drive's COMREQ; PB2 (COMSYNC) a port (pp. 441-443). */
#define PBCR2_PINS 0x0080
/* SCK0 is an output (p. 437). //? PB6, the de-emphasis output, is left an input: this firmware doesn't drive it. */
#define PBIOR_OUTPUTS 0x1000
#define CASCR_CASH_CASL 0x5fff   /* its reset value (pp. 444-445) */

/* The buses and the pins, the interface chip still held in reset, and the DRAM's refresh last (board.md section 2).
 * //? MPEG's pins (DPH and DPL, TIOCA1, IRQs) stay as reset leaves them: this firmware has no card. */
static void board_setup(void)
{
	BSC_BCR = BCR_DRAM;
	BSC_DCR = DCR_DRAM;
	BSC_WCR1 = WCR1_WAITS;
	BSC_WCR2 = WCR2_WAITS;
	BSC_WCR3 = WCR3_WAITS;

	PADR = 0;
	PAIOR = PAIOR_OUTPUTS;
	PACR1 = PACR1_PINS;
	PACR2 = PACR2_PINS;
	PBCR1 = PBCR1_PINS;
	PBCR2 = PBCR2_PINS;
	PBIOR = PBIOR_OUTPUTS;
	CASCR = CASCR_CASH_CASL;

	BSC_RCR = RCR_CAS_BEFORE_RAS;
	BSC_RTCOR = RTCOR_256_CYCLES;
	BSC_RTCNT = RTCNT_CLEARED;
	BSC_RTCSR = RTCSR_PHI_2;

	/* //? How long PA7 must stay low is not known. */
	PADR = PA7_CHIP_RELEASED;
}

/* The levels of spec/cdblock/board.md section 5: the DMA channels at 8, so that a host reading is not held behind the
 * link's, which are at 6, both, as they share the frame's state. */
__attribute__((interrupt_handler)) void cdfw_vector_dma0(void)
{
	cdfw_isr_sector();
}

__attribute__((interrupt_handler)) void cdfw_vector_dma1(void)
{
	cdfw_isr_xfer();
}

__attribute__((interrupt_handler)) void cdfw_vector_strobe(void)
{
	cdfw_isr_strobe();
}

__attribute__((interrupt_handler)) void cdfw_vector_serial(void)
{
	cdfw_isr_byte();
}

void hal_irq_start(void)
{
	const uint32_t open = 0;
	INTC_IPRC = IPRC_DMAC_LEVEL_8;
	INTC_IPRD = IPRD_ITU3_AND_SCI0_LEVEL_6;
	SCI_SCR = (uint8_t)(SCI_SCR | SCR_RIE);
	ITU3_TIER = TIER_IMIEB;
	__asm__ volatile("ldc %0, sr" : : "r"(open) : "memory");
}

uint32_t hal_irq_off(void)
{
	uint32_t was;
	const uint32_t masked = 0xf0;
	__asm__ volatile("stc sr, %0" : "=r"(was) : : "memory");
	__asm__ volatile("ldc %0, sr" : : "r"(masked) : "memory");
	return was;
}

void hal_irq_restore(uint32_t was)
{
	__asm__ volatile("ldc %0, sr" : : "r"(was) : "memory");
}

void hal_events(void)
{
}

void hal_init(void)
{
	board_setup();

	/* board.md section 8: the chip's registers reset. */
	CHIP_TRANSFER = 2;
	CHIP_TRANSFER = 8;
	CHIP_ENABLE = 0;
	CHIP_DECODER_ENABLE = 0;
	CHIP_FLAGS = 0;
	CHIP_DECODER_FLAGS = 0;
	CHIP_DECODER_CONTROL = 0;
	CHIP_0C = 3;
	CHIP_ENABLE = FLAG_COMMAND;   /* IRQ6's priority stays 0: the command flag is polled */

	DMAC_CHCR0 = 0;
	DMAC_CHCR1 = 0;
	DMAC_OR = DMAOR_DME;
	CHIP_DECODER_CONTROL = DECODER_SET_UP;

	/* 50,000 bit/s, clocked synchronous on the internal clock: a byte takes 32 * (BRR + 1) cycles = 3,200
	 * (drive.md section 1). ITU3 sets IMFB at COMREQ's falling edge. */
	SCI_SCR = 0;
	SCI_SMR = SMR_CLOCKED_SYNCHRONOUS;
	SCI_BRR = BRR_50000_BIT_S;
	SCI_SCR = SCR_TE_RE;
	ITU3_TIOR = TIOR_CAPTURE_B_FALLING;
	ITU0_TCR = TCR_CLEAR_ON_GRA_PHI_8;
	ITU0_GRA = HAL_COUNTS - 1;
	ITU_TSTR = (uint8_t)(ITU_TSTR | TSTR_STR0);
}

uint16_t hal_now(void)
{
	return ITU0_TCNT;
}

int hal_tick(void)
{
	const uint8_t tsr = ITU0_TSR;
	if (!(tsr & TSR_IMFA))
		return 0;
	ITU0_TSR = (uint8_t)(tsr & ~TSR_IMFA);
	return 1;
}

uint8_t *hal_dram(void)
{
	return (uint8_t *)0x09000000u;
}

int hal_command_pending(void)
{
	return CHIP_FLAGS & FLAG_COMMAND;
}

void hal_command_take(uint16_t cr[4])
{
	CHIP_FLAGS = 0;
	cr[3] = CHIP_CR(3);
	cr[2] = CHIP_CR(2);
	cr[1] = CHIP_CR(1);
	cr[0] = CHIP_CR(0);
}

int hal_response_read(void)
{
	return CHIP_FLAGS & FLAG_RESPONSE_READ;
}

void hal_respond(const uint16_t cr[4])
{
	CHIP_CR(0) = cr[0];
	CHIP_CR(1) = cr[1];
	CHIP_CR(2) = cr[2];
	CHIP_CR(3) = cr[3];
}

void hal_hirq(uint16_t bits)
{
	CHIP_HIRQ = bits;
}

/* TE read as 1 clears with the write of 0. */
static void channel(int from_host, uint8_t *p, uint16_t words)
{
	(void)DMAC_CHCR1;
	DMAC_CHCR1 = 0;
	if (from_host)
		DMAC_DAR1 = (uint32_t)p;
	else
		DMAC_SAR1 = (uint32_t)p;
	DMAC_TCR1 = words;
	DMAC_CHCR1 = from_host ? CHCR_FROM_HOST : CHCR_TO_HOST;
}

void hal_xfer_begin(int from_host, uint8_t *p, uint16_t words)
{
	CHIP_TRANSFER = from_host ? 3 : 2;
	CHIP_TRANSFER = from_host ? 1 : 0;
	channel(from_host, p, words);
	CHIP_TRANSFER = from_host ? 5 : 4;
}

void hal_xfer_next(int from_host, uint8_t *p, uint16_t words)
{
	channel(from_host, p, words);
}

int hal_xfer_block_done(void)
{
	return DMAC_CHCR1 & CHCR_TE;
}

void hal_xfer_drain(int from_host)
{
	/* The end's interrupt stands while TE does: TE read, then the channel off. */
	(void)DMAC_CHCR1;
	DMAC_CHCR1 = 0;
	CHIP_TRANSFER = from_host ? 9 : 8;
}

uint16_t hal_xfer_end(int from_host)
{
	uint16_t left;
	DMAC_CHCR1 = 0;
	left = DMAC_TCR1;
	if (from_host)
	{
		uint16_t *to = (uint16_t *)DMAC_DAR1;
		while (left && !(CHIP_TRANSFER & TRANSFER_EMPTY))
		{
			*to++ = CHIP_DATA;
			left--;
		}
	}
	CHIP_TRANSFER = 8;
	return left;
}

/* Writing the register without bit 7 closes DREQ0 until the next header (board.md 4.5). */
void hal_decoder_mode(int mode)
{
	CHIP_DECODER_CONTROL = (uint16_t)(DECODER_SET_UP | mode);
}

int hal_header_seen(void)
{
	if (!(CHIP_DECODER_FLAGS & FLAG_HEADER))
		return 0;
	CHIP_DECODER_FLAGS = (uint16_t)~FLAG_HEADER;
	return 1;
}

void hal_sector_arm(uint8_t *p)
{
	(void)DMAC_CHCR0;
	DMAC_CHCR0 = 0;
	DMAC_DAR0 = (uint32_t)p;
	DMAC_TCR0 = SECTOR_WORDS;
	hal_decoder_mode(7);
	DMAC_CHCR0 = CHCR_SECTOR;
}

uint8_t hal_read_slot(const uint8_t *p)
{
	return *(const volatile uint8_t *)p;
}

int hal_sector_done(void)
{
	return DMAC_CHCR0 & CHCR_TE;
}

uint8_t hal_sector_status(void)
{
	return (uint8_t)CHIP_DECODER_STATUS;
}

void hal_sector_stop(void)
{
	(void)DMAC_CHCR0;
	DMAC_CHCR0 = 0;
}

int hal_link_strobe(void)
{
	const uint8_t tsr = ITU3_TSR;
	if (!(tsr & TSR_IMFB))
		return 0;
	ITU3_TSR = (uint8_t)(tsr & ~TSR_IMFB);
	return 1;
}

int hal_link_first(void)
{
	return !(PBDR_LOW & PB_COMSYNC);
}

int hal_link_received(uint8_t *byte)
{
	const uint8_t ssr = SCI_SSR;
	if (ssr & SSR_ORER)
		SCI_SSR = (uint8_t)(ssr & ~SSR_ORER);
	if (!(ssr & SSR_RDRF))
		return 0;
	*byte = SCI_RDR;
	SCI_SSR = (uint8_t)(SCI_SSR & ~SSR_RDRF);
	return 1;
}

void hal_link_send(uint8_t byte)
{
	SCI_TDR = byte;
	SCI_SSR = (uint8_t)(SCI_SSR & ~SSR_TDRE);
}
