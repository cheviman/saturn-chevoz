/**
 *    Name:         sh2.cpp
 *    Description:  The SH-2, ported line for line from htmlsaturn's sh2.js (comments kept). Its instructions'
 *                  code is in sh2-ops.h, one handler each, which execute() dispatches to (cheviman/saturn-recomp#4).
 *    Version:      0.2.31
 *    Created:      16-11-2026
 *    Modified:     28-12-2026 (0.2.31: #372, the wait that counts its looks and the break channels' addresses compared first; 0.2.30: #378, the bus record by turns), 27-12-2026 (0.2.29: #143, the timers' count inline on every instruction; 0.2.28: #352, the DMAC started by the SCI's RXI and TXI), 26-12-2026 (0.2.27: #348, the SCI's receiver; 0.2.26: #347, each CCR write that waits lands; 0.2.25: #307, the slave takes the bus from the master's recorded cycles; 0.2.24: #313, the SCU's DMA and the DMAC at the CD block board), 22-12-2026 (0.2.23: #189, the comment on what a fetch and a line fill are charged);
 *                  21-12-2026 (0.2.22: #323, a module write's late error; 0.2.21: #229 and #292, counters); 16-12-2026
 *                  (0.2.19: #164, accessHook; 0.2.20: #280, interruptWaiting)
 *    Author:       Sebastian Toyos
 */
#include "sh2/sh2-ops.h"

#include <cstddef>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <algorithm>

namespace saturn
{

// ---- from fix_a.cpp.txt ----
static const std::array<uint8_t, 65536> SH2_CYCLES = []()
{
	auto t = std::array<uint8_t, 65536>{};
	t.fill(1);
	// Expands a 16-bit pattern (fixed 0/1, n/m/i/d wildcards) into all of its opcodes.
	auto put = [&](const char* pattern, uint8_t cycles)
	{
		uint32_t mask = 0, val = 0;
		int freeBits[16];
		int freeCount = 0;
		for(int b = 0; b < 16; b++)
		{
			char c = pattern[b];
			int bit = 15 - b;
			if(c == '0') mask |= (1u << bit);
			else if(c == '1'){ mask |= (1u << bit); val |= (1u << bit); }
			else freeBits[freeCount++] = bit;
		}
		for(int k = 0; k < (1 << freeCount); k++)
		{
			uint32_t op = val;
			for(int j = 0; j < freeCount; j++) if(k & (1 << j)) op |= (1u << freeBits[j]);
			t[op] = cycles;
		}
	};
	// Every instruction's states, table 2.17's when it doesn't branch (sh2-ops.def, the SH7604 manual's tables
	// 2.12-2.17, pp. 35-41); undefined code keeps the 1 of the fill.
#define SH2_OP(handler, code, states, mnemonic) put(code, states);
#include "sh2/sh2-ops.def"
#undef SH2_OP
	// BT/BF and BT/S BF/S cost 1 when they do NOT branch (what the table leaves) and more when they do:
	// that extra is added by group8() at the moment the branch is taken, because it depends on the
	// T flag and cannot be known at decode time.
	return t;
}();

// ---------- Exceptions of a program's error (#16) ----------
// SH7604 hardware manual, section 4. Vector numbers: table 4.3 (p. 67).
#define VEC_GENERAL_ILLEGAL	4	// undefined code outside a delay slot (4.5.4, p. 75)
#define VEC_SLOT_ILLEGAL	6	// undefined code, or an instruction that rewrites the PC, in a delay slot (4.5.3, p. 74)
#define VEC_CPU_ADDRESS_ERROR	9	// table 4.6 (p. 71), the CPU as bus master
#define VEC_DMA_ADDRESS_ERROR	10	// table 4.6, the DMAC as bus master
// What the slave's bus request adds to each of its reads, in hundredths of a cycle (#23): 11.51 less the master's
// 8.30 for a read of high work RAM, on the console (sdk/tests/bus_timing, docs/decisions.md).
#define SH2_SLAVE_BUS_REQUEST	321
// And to each of its instruction fetches that reach the bus (#124): the slave's NOPs from the cache-through partition
// cost 11.05 cycles a NOP on the console against the master's 6.38 (sdk/tests/bus_timing 0.2.0, S_NOPS_CT and
// NOPS_CT): (11.05 - 6.38) * 8 cycles over the 11 fetches of the kernel's iteration, 3.40 a fetch.
#define SH2_SLAVE_FETCH_REQUEST	340
// From the end of a slave's access to the start of the master's, when the master waits for the bus (#307): the slave
// negates BREQ half a cycle after the clock rise that ends its access, the master samples it at a clock fall and its
// cycle starts from the next rise at the earliest (SH7604 manual 7.10.1 and 7.10.2, pp. 203-206, figure 7.48).
//? The least the protocol gives, not measured alone. The master's hand-over to a waiting slave is taken to be inside
//? the slave's measured request (SH2_SLAVE_BUS_REQUEST), which overlaps the master's cycle.
#define SH2_BUS_HAND_BACK	100
// A longword write to the associative purge partition costs 1.50 a write on the console from the cache and 6.89 from
// the cache-through partition against its NOPs' 6.38 (#124, bus_timing's PURGE_WL and PURGE_WL_CT): the half cycle is
// #75's, the fetch three instructions after meeting the purge in the cache, which readInstr charges a fetch from the
// bus too. No charge of the purge's own (#124's SH2_PURGE_WRITE joined #75's rule in the merge of 30-11-2026).

// ---------- User break controller (#67) ----------
// SH7604 hardware manual, section 6 (pp. 107-127). It is not in htmlsaturn's sh2.js: every line is the manual's.
#define VEC_USER_BREAK		12	// table 5.4 (p. 87)
#define UBC_LEVEL		15	// UBC's level 15 (5.2.2, p. 82): fixed (table 4.8, p. 73)
// The registers' offsets from H'FFFFFE00 (table 6.1, p. 109). Each is 16 bits; a pair is also read and
// written as one longword.
#define UBC_BARAH		0x140
#define UBC_BARAL		0x142
#define UBC_BAMRAH		0x144
#define UBC_BAMRAL		0x146
#define UBC_BBRA		0x148
#define UBC_BARBH		0x160
#define UBC_BARBL		0x162
#define UBC_BAMRBH		0x164
#define UBC_BAMRBL		0x166
#define UBC_BBRB		0x168
#define UBC_BDRBH		0x170
#define UBC_BDRBL		0x172
#define UBC_BDMRBH		0x174
#define UBC_BDMRBL		0x176
#define UBC_BRCR		0x178
#define UBC_FIRST		UBC_BARAH		// the first byte of the first register
#define UBC_END			(UBC_BRCR + 2)	// one past the last byte of the last
// BBRA and BBRB (6.2.3, pp. 112-113): four groups of two bits. A 00 in any group prevents the user break
// interrupt from firing, regardless of operand size (6.3.1 item 1, p. 120).
#define BBR_CP_PERIPHERAL	0x80	// CPA1: the on-chip DMAC's cycles (and an external bus master's, with EBBE)
#define BBR_CP_CPU		0x40	// CPA0: the CPU's cycles
#define BBR_ID_DATA		0x20	// IDA1: data access cycles
#define BBR_ID_FETCH		0x10	// IDA0: instruction fetch cycles
#define BBR_RW_WRITE		0x08	// RWA1: write cycles
#define BBR_RW_READ		0x04	// RWA0: read cycles
#define BBR_SZ			0x03	// SZA1-SZA0: 00 not a condition, 01 byte, 10 word, 11 longword
#define BBR_SZ_BYTE		0x01
#define BBR_SZ_WORD		0x02
#define BBR_SZ_LONG		0x03
#define BBR_WRITABLE		0x00FF	// bits 15-8 "always read 0"
// BRCR (6.2.9, pp. 116-119).
#define BRCR_CMFCA		0x8000	// channel A matched a CPU cycle
#define BRCR_CMFPA		0x4000	// channel A matched a peripheral cycle
#define BRCR_EBBE		0x2000	// an external bus master's cycles are compared too
#define BRCR_UMD		0x1000	// 1: SH7604 mode; 0: the mode compatible with the SH7000 series' UBC
#define BRCR_PCBA		0x0400	// channel A's instruction fetch break comes after the instruction, not before
#define BRCR_CMFCB		0x0080	// channel B matched a CPU cycle
#define BRCR_CMFPB		0x0040	// channel B matched a peripheral cycle
#define BRCR_SEQ		0x0010	// channel A, then channel B, instead of each on its own
#define BRCR_DBEB		0x0008	// channel B compares the data bus too
#define BRCR_PCBB		0x0004	// channel B's instruction fetch break comes after the instruction
#define BRCR_WRITABLE		0xF4DC	// bits 11, 9, 8, 5, 1 and 0 "always read 0"
// When a CPU address error is taken (#44): 4.3.2 (p. 72) says after the bus cycle and "completion of the
// executing instruction", and table 4.11 (p. 76) stacks "the instruction after executed instruction". The
// console completes more instructions after the faulting one than the native did (#43's disc 0.2.0, US Model
// 2 MK-80000A, SAROO 0.9; three ADD #1,R6 follow each trigger and R6 counts the ones that ran; docs/decisions.md):
#define AE_LATE_ACCESS		1	// rows 08-14 and 16: a MOV whose read or write errs, R6 = 1
// A write whose size the on-chip modules don't take there (a byte from H'FFFFFF00, a longword below it): two late with
// its PC's A1 set, three with A1 clear, in a slot or not (#323; #43's disc 0.6.3 on a US Model 2 with SAROO, folder
// "K-161 sh2step63 db0e579", 21-12-2026):
//   A1 set:    rows 15 (MOV.B to H'FFFFFFF0, at H'06004392), 46 (MOV.B to SAR0, at H'06004762) and 50 (MOV.B at
//              H'060047EE, then a BRA whose slot's ADD ran): two
//   A1 clear:  rows 47 (MOV.L to H'FFFFFE00, at H'06004798) and 51 (MOV.B in BRA's slot at H'06004810): three
// A word at an odd address of the modules errs as one in RAM: row 45 (SAR0 + 1, at H'0600474A, A1 set) is one late, as
// row 09.
//? Why, not known. Not measured: a byte at A1 clear outside a slot, a longword at A1 set, a word or longword off its
//? boundary in the modules at A1 clear (taken as in RAM).
#define AE_LATE_ONCHIP_WRITE	2
#define AE_LATE_ONCHIP_WRITE_FIRST	3	// the same, the write the first half of its fetch longword
// One more completes when the faulting instruction's PC has A1 clear (the first half of its fetch longword) and
// either it is a delay slot or the instruction after it makes a data access of its own, a write that errs or not; the
// two don't add up (cheviman/saturn-fullset#364: sdk/tests/sh2_write_error 0.1.0 and 0.2.0 on a US console with SAROO,
// folders "C-364 wrerr 904837a" and "C-364 wrerr2 a1d13a7", 08-12-2026; the ADDs after each case count in R6):
//   A1 clear, the next a write:      rows 09-10 (MOV.L at H'06004278, MOV.L at +5 next, which errs), 21 (H'060042F8,
//                                    an aligned MOV.L next, which doesn't): R6 = 1, the write and one ADD ran
//   A1 clear in a slot:              #44's row 17 (MOV.W read in BRA's slot, the first half, an ADD at the target),
//                                    R6 = 2; row 19 (BRA at H'060042C2, MOV.L in its slot at H'060042C4, a MOV.L
//                                    at the target H'060042C6), R6 = 1: both, one more, not two
//   A1 clear, the next an ADD:       rows 02-06 (H'0600424C), #81's rows 53-82 but the word writes: R6 = 1
//   A1 set:                          rows 07-08 (slot at H'06004262, ADD at the target), 11-13 (slot at H'0600428E,
//                                    MOV.L at the target), 18 (H'060042AA, MOV.L next that errs), 20 (MOV.L read in a
//                                    slot at H'060042DA), #44's rows 08-14 and 16: one, whatever comes next
// So neither the slot nor a second error is what adds (0.1.0's rows fitted both; 0.2.0's rows 18-21 tell them apart:
// 18 R6 0 and 19 1 where a slot rule gave 1 and 0, 20 1 where it gave 2, 21 1 with no second error at all). A second
// error while one waits changes nothing: the next instruction's access adds its one whether it errs or not.
//? Why, not known. What the rows share: F came first in its fetch, so the instruction after the next is fetched
//? on its own, and a bus cycle comes right after F's access (the next one's data access, or the branch target's
//? fetch after a slot: #44's row 17's is in another longword; row 19's is in F's own, but its MOV.L writes), where
//? the fetch and the memory access contend (figure 5.7, p. 100). Not measured: a read as the next instruction's
//? access (taken as any access), a PC-relative one, the next a branch whose slot accesses, a word write or a module
//? write followed by an access, a slot at A1 clear whose target is in its own longword and makes no access (#223).
#define AE_LATE_NEXT_ON_BUS	1
#define AE_LATE_TAS		0	// rows 39, 41, 42 and 44: TAS.B is on time, R6 = 0
#define AE_LATE_NOW		0	// exception handling's own accesses and the fetch: taken at once (4.8.3, p. 77)
// A word write at an odd address lets two instructions complete where the other MOVs let one: #81's rows 56, 57,
// 66, 67, 76 and 77 of disc 0.4.2 (MOV.W R2,@R1 at +5 and +7 of a line; high work RAM cache-through and cached, low
// work RAM; 30-11-2026), R6 = 2, where row 09 (MOV.W R0,@R1 at an odd address) had R6 = 1, and the longword writes
// beside them (rows 53-55, 63-65, 73-75) 1.
//? The rule between row 09 and these is chosen, not measured. What differs: row 09's MOV.W is the second half of its
//? fetch longword (H'060042D2) and the rows' the first (H'06004840), with the ADD after it fetched with it; and the
//? rows load R2 and R1 from memory with the two MOVs before, row 09 R1 PC-relative. Taken: a word write's error is
//? seen one cycle after a longword's, and that cycle lets the next instruction complete when it came with the
//? write's fetch and not when its own fetch waited on the write's bus cycle (the fetch and the access contend,
//? figure 5.7, p. 100); so a word write whose PC has A1 clear is two late, one with A1 set. A disc with MOV.W at
//? both halves and the same loads before it would settle it.
#define AE_LATE_WORD_WRITE	2
//? The rule behind one and two is not measured. One fits the pipeline (F D E M, figure 5.7, p. 100): the error
//? is seen at the faulting instruction's memory access, when the next instruction is already executing, and
//? that is the "executing instruction" 4.3.2 lets complete. Why a write to the modules adds one more and why
//? TAS.B adds none is not known. Taken as measured until the console says more: a PC-relative read as the MOV it is.
// The cost of taking one of these exceptions.
//? The manual gives the time of only one exception, TRAPA's 8 states (table 2.17, p. 41), which does the
//? same work (stacks SR and PC, reads the vector, jumps without a delay slot): it is taken for the others.
//? Not measured.
#define SH2_EXCEPTION_CYCLES	8
// What accepting an interrupt or the NMI costs (#310): the SH7604 hardware manual's table 5.8 (section 5.5, p. 100),
// the interrupt response's total with its m1-m3 (the SR's save, the PC's, the vector's read) at a state each: the NMI
// and an on-chip module 7 + 3, the IRL pins 10 + 3. What the bus holds those accesses for past their state is charged
// apart, as any access's; m4, the handler's first fetch, is that instruction's.
//? All of it is charged at the acceptance. In the manual's figure 5.7 the priority's compare (2 states of the total,
//? 5 of the IRL's) goes by while the interrupted program still runs, so a running CPU loses that much less on the
//? console. Not modelled, and none of it measured on the console yet.
#define SH2_NMI_MODULE_CYCLES	10
#define SH2_IRL_CYCLES		13
// DMAOR bit 2, AE: an address error stopped the DMAC (section 9.2.7, p. 243).
#define DMAOR_AE		0x4
// DMAOR's flags, AE and NMIF (bit 1): bits 1 and 2 of the DMAOR can only receive a 0 after a read that returned 1,
// which clears them (table 9.2, p. 235, note 2; #140). CHCR's TE (bit 1): clearing TE means reading a 1 and then
// writing 0 (9.2.4, p. 240); note 1 of the same table says the same of bit 1 of CHCR0 and CHCR1.
//? NMIF is set "when an NMI interrupt is input" (9.2.7): the native's NMI (requestNmi) doesn't set it, so only the
//? clear rule is modelled here.
#define DMAOR_FLAGS		0x6
#define CHCR_TE			0x2
// The byte of each CHCR and of DMAOR that holds those flags: the registers are longwords, big-endian.
#define DMAC_CHCR0_LOW		0x18F
#define DMAC_CHCR1_LOW		0x19F
#define DMAC_DMAOR_LOW		0x1B3
// The WDT's flags (#140): WTCSR's OVF, cleared by a read of it then a 0 written (12.2.2, p. 322), and RSTCSR's
// WOVF, cleared the same way (12.2.3, p. 324), at their read addresses.
#define WDT_WTCSR		0x80
#define WDT_RSTCSR		0x83
#define WTCSR_OVF		0x80
#define RSTCSR_WOVF		0x80

// The bus state controller (#77), SH7604 hardware manual section 7. Its registers are 16 bits, at these
// offsets of the on-chip area for a longword access (table 7.2, p. 134; a word access adds 2). BCR1 (0x1E0)
// is apart, in bcr1, for its MASTER bit.
#define BSC_BCR2		0x1E4
#define BSC_MCR			0x1EC	// the memory control register (table 7.2, p. 134)
#define BSC_RTCSR		0x1F0
#define BSC_RTCNT		0x1F4
#define BSC_RTCOR		0x1F8
#define BSC_END			0x1FC	// one past RTCOR, the last of the seven
// A 32-bit store is carried out only when the upper 16 bits of its data are H'A55A; any other store is
// skipped. 16-bit access serves reads alone (7.1.4, p. 133; table 7.2 note 2, p. 134).
#define BSC_WRITE_KEY		0xA55A
// RTCSR, RTCNT and RTCOR keep their value in bits 7-0, "bits 15 to 8 always read 0" (7.2.5-7.2.7,
// pp. 146-148): the byte of internalRegs that holds each one.
#define RTCSR_BYTE		(BSC_RTCSR + 3)
#define RTCNT_BYTE		(BSC_RTCNT + 3)
#define RTCOR_BYTE		(BSC_RTCOR + 3)
// FTCSR, the FRT's status flags (11.2.5, pp. 300-301), in internalRegs: ICF, OCFA, OCFB and OVF, and CCLRA.
#define FTCSR_OFF		0x11
#define FTCSR_FLAGS		0x8E
#define FTCSR_CCLRA		0x01
// The FRT's 16-bit registers, each an upper and a lower byte (table 11.2, p. 297). The FRT reaches the CPU on a
// data bus only 8 bits wide, so they go through the 8-bit TEMP (11.3, p. 304; #120).
#define FRT_FRCH		0x12
#define FRT_FRCL		0x13
#define FRT_OCRH		0x14	// OCRA's or OCRB's, by TOCR's OCRS
#define FRT_OCRL		0x15
#define FRT_FICRH		0x18	// ICR, the input capture register: read only
#define FRT_FICRL		0x19
// The two 8-bit modules at the start of the on-chip area: the SCI (H'FFFFFE00-05, table 13.2, p. 335) and the FRT
// (H'FFFFFE10-19). One past the FRT's last register.
#define ONCHIP_8BIT_END		0x1A
// RTCSR (7.2.5, pp. 146-147).
#define RTCSR_CMF		0x80	// compare match flag: RTCNT = RTCOR
#define RTCSR_CMIE		0x40	// the compare match interrupt (CMI) is requested while CMF is 1
#define RTCSR_CKS		0x38	// CKS2-CKS0, the clock RTCNT counts
#define RTCSR_CKS_SHIFT		3
#define RTCSR_RW		(RTCSR_CMIE | RTCSR_CKS)	// bits 2-0 "always read 0"; CMF is only cleared
// MCR's refresh bits (7.2.4, pp. 141-144).
#define MCR_TRP			0x8000	// RAS precharge: 2 cycles with it set, 1 without
#define MCR_TRAS_SHIFT		11	// TRAS1-TRAS0: 2, 3 or 4 cycles (11 is reserved)
#define MCR_TRAS_MASK		3
#define MCR_TRAS_CYCLES_FIRST	2	// TRAS 00's cycles
#define MCR_RFSH		0x0008	// refresh on
#define MCR_RMODE		0x0004	// self-refresh in place of auto-refresh
// The auto-refresh's bus cycles (7.5.7 and figure 7.25, p. 174): PALL in Tp, a NOP after it with TRP set, REF in Trr,
// and no command for TRAS + 2 cycles more. The BIOS's MCR (H'0078) gives the figure's six.
#define REFRESH_PRECHARGE_ALL_CYCLES	1
#define REFRESH_TRP_NOP_CYCLES		1
#define REFRESH_COMMAND_CYCLES		1
#define REFRESH_PAST_TRAS_CYCLES	2
// The counter is 8 bits: it wraps to 0 after 255 (7.2.6, p. 147).
#define RTC_TURN		0x100
// The interrupt controller's registers the CMI uses: its level is IPRA bits 7-4, which set the priority
// level of the watchdog timer (WDT) interrupt and of the bus state controller (BSC) interrupt (5.3.1, pp. 88-89;
// table 5.4, p. 88), the high nibble of the byte at 0xFEE3; its vector is VCRWDT bits 6-0, BCMV6-BCMV0
// (5.3.3, pp. 90-91), the byte at 0xFEE5. WITV, the WDT's vector, is the byte at 0xFEE4.
#define INTC_IPRA_LOW		0xE3
#define INTC_VCRWDT_WITV	0xE4
#define INTC_VCRWDT_BCMV	0xE5
// The rest of the interrupt controller's registers the on-chip lines take their level and vector from (#94), each
// the offset of the byte that holds it: IPRA's bits 15-12 (DIVU) and 11-8 (DMAC) are the byte at 0xFEE2 (5.3.1,
// p. 89); IPRB's bits 15-12 (SCI) and 11-8 (FRT) the byte at 0xFE60 (5.3.2, p. 90); VCRA's SERV (ERI) and SRXV (RXI)
// (5.3.4, p. 91), VCRB's STXV and STEV (5.3.5, p. 92), VCRC's FICV and FOCV (5.3.6, p. 93), VCRD's FOVV (5.3.7,
// p. 94): bits 14-8 the upper byte, bits 6-0 the lower.
#define INTC_IPRA_HIGH		0xE2
#define INTC_IPRB		0x60
#define INTC_VCRA_SERV		0x62
#define INTC_VCRA_SRXV		0x63
#define INTC_VCRB_TXI		0x64
#define INTC_VCRB_TEI		0x65
#define INTC_VCRC_FICV		0x66
#define INTC_VCRC_FOCV		0x67
#define INTC_VCRD_FOVV		0x68
#define INTC_VCRD_END		0x6A	// one past VCRD
#define INTC_IPRA_END		0xE6	// one past VCRWDT, after IPRA
#define VECTOR_MASK		0x7F	// a vector number register's seven bits
#define LEVEL_MASK		0xF
// The flags and enable bits of each line. TIER's enable bits are FTCSR's flags' own bits (11.2.4, 11.2.5): ICIE and
// ICF bit 7, OCIAE and OCFA bit 3, OCIBE and OCFB bit 2, OVIE and OVF bit 1.
#define FRT_TIER		0x10
#define FRT_ICF			0x80
/// FTCSR's address (table 11.2, SH7604 hardware manual 11.1.4).
#define FTCSR_ADDRESS		0xFFFFFE11u
#define FRT_OCF			0x0C	// OCFA and OCFB: one OCI line (table 5.4)
#define FRT_OVF			0x02
#define CHCR_IE			0x4	// CHCR bit 2: the transfer end interrupt (9.2.4, p. 240)
// The SCI's requests to the DMAC (#352): CHCR's AR (bit 9), TS (bits 11-10, 0 a byte) and DE (bit 0) (9.2.4,
// pp. 237-241), DRCR's RS1-RS0 (9.2.6, p. 242), and RDR's and TDR's addresses (table 13.2, p. 335).
#define CHCR_AR			0x200
#define CHCR_TS			0xC00
#define CHCR_DE			0x1
#define DRCR_RXI		1
#define DRCR_TXI		2
#define SCI_RDR_ADDRESS		0xFFFFFE05u
#define SCI_TDR_ADDRESS		0xFFFFFE03u
#define DVCR_OVF		0x1	// DVCR bit 0 (10.2.3, p. 290)
#define DVCR_OVFIE		0x2	// DVCR bit 1
// With OVFIE at 0 an overflow leaves DVDNTL the maximum value to the plus side, the minimum to the minus side (10.3.3,
// p. 293; table 10.2, p. 294). The side is the dividend's sign against the divisor's: the console's run of #205
// (sh2_divu, 08-12-2026, folder `B-519 divu 904837a`) gave 80000000 for 2^31 / -1 and 7FFFFFFF for -2^63 / -1.
#define DIVU_DVDNTL_PLUS	0x7FFFFFFFu
#define DIVU_DVDNTL_MINUS	0x80000000u
// An overflow ends after 6 cycles: the manual splits them into three cycles the divider spends raising flags and
// three more for the division itself (10.3.3, p. 293): three division steps, their result in DVDNTH, and in DVDNTL
// too with OVFIE at 1 (table 10.2). Console run #205 gave, on all nine overflowed rows, the value the three steps leave.
#define DIVU_OVERFLOW_STEPS	3
// The overflow test is on the dividend's magnitude in ones' complement, ~dividend for a negative one, against 2^31
// times the divisor's: see _divide.
#define DIVU_QUOTIENT_BITS	31
// RTCSR's CKS2-CKS0 (7.2.5, p. 147): 000 count-up disabled, then CLK/4, /16, /64, /256, /1024, /2048 and
// /4096, as the shift of the CPU clock (the SH7604's CLK is the clock the CPU's cycles count).
static const uint32_t RTC_SHIFT[8] = { 0, 2, 4, 6, 8, 10, 11, 12 };

// Table 4.6 for an access of `size` bytes (1, 2 or 4) by the CPU or the DMAC: a word at an odd address, a
// longword off a 4-byte boundary, a byte in H'FFFFFF00-H'FFFFFFFF, a longword in H'FFFFFE00-H'FFFFFEFF.
static inline bool accessErrs(uint32_t addr, uint32_t size)
{
	if(size == 1) return addr >= ONCHIP_BYTE_ERROR_BASE;
	if(size == 2) return (addr & 1) != 0;
	return (addr & 3) != 0 || (addr >> 8) == ONCHIP_LONG_ERROR_PAGE;
}
static inline bool isSdramMode(uint32_t addr) { return addr >= SDRAM_MODE_BASE && addr <= SDRAM_MODE_END; }
static bool rewritesPc(uint16_t op);
static inline bool tasErrs(uint32_t addr) { return pcRelativeErrs(addr) || (addr >> 29) == PART_DATA_ARRAY; }
// TAS.B to the I/O partition outside the on-chip modules (H'E0000000-H'FFFFFDFF): the console hangs (#46).
static inline bool tasHangs(uint32_t addr) { return (addr >> 29) == PART_IO && addr < ONCHIP_PERIPHERAL_BASE; }

Sh2::Sh2(Bus& bus, const char* name)
	: bus(bus)
{
	this->name = name ? name : "SH2";       // "master" or "slave"
	this->slave = (name && strcmp(name, "slave") == 0);
	// The slave asks the master for the bus on each access (BCR1's MASTER bit, 7.2.1): on the console its read of
	// high work RAM costs 11.51 cycles alone, the master's 8.30 (sdk/tests/bus_timing, #23).
	//? Measured on reads only: its writes and fetches are charged as the master's.
	this->busArbitration = this->slave ? SH2_SLAVE_BUS_REQUEST : 0;
	this->busFetchArbitration = this->slave ? SH2_SLAVE_FETCH_REQUEST : 0;

	// BCR1 (0xFFFFFFE0): bit 15 = MASTER, the bit that tells the TWO SH-2s apart. On the
	// real chip it is set by a pin, so it is READ-ONLY: it survives reset and
	// writes. Both CPUs start at the SAME reset vector and it is the
	// BIOS itself that checks this bit to know which one it is running on
	// (disassembly of BIOS 1.01a at 0x20000204):
	//     MOV.L @(0xd0,PC),R1   ; R1 = 0xFFFFFFE0 (BCR1)
	//     MOV.L @R1,R0          ; R0 = BCR1
	//     SHLL16 R0 / SHLL R0   ; bit 15 ends up in the T flag
	//     BT 0x2000022a         ; T=1 -> I am the SLAVE
	// Without this bit the slave would take the MASTER's path and boot the whole
	// console again on top of the master. Ported from Yabause (sh2core.c: SH2Init
	// "SSH2->onchip.BCR1 = 0x8000" and OnchipReset "preserve MASTER bit").
	this->bcr1 = this->slave ? 0x8000 : 0x0000;

	this->r.fill(0);                       // R0-R15 (R15 = stack pointer)

	this->pc = 0;                         // Program Counter
	// Idle-loop skip: when the CPU spins in a spin loop waiting for something external (the
	// other CPU, a DMA, an interrupt) to change an address, running the loop millions
	// of times is pure waste. We detect the loop by comparing the COMPLETE ARCHITECTURAL
	// STATE between two passes through the same target: if it is identical and no memory was
	// written, spinning again is a provable no-op and we skip it (see step()).
	this->idle = false;                   // in a confirmed idle loop (do not execute until the next event)
	this->idleBackPC = -1;                // target of the last short backward branch
	this->writeOnWrap = false;      // there was a memory write since the last back-branch
	this->readInternalReg = false;         // the loop read an internal register (FRT/WDT/DIVU): it advances on its own, it is not idle
	this->idleSnap.fill(0);               // snapshot: R0-15 + SR, GBR, VBR, PR, MACH, MACL
	this->pr = 0;                         // Procedure Register (return)
	this->gbr = 0;                        // Global Base Register
	this->vbr = 0;                        // Vector Base Register
	this->sr = 0;                         // Status Register (T/S/Q/M + IMASK)
	this->mach = 0;                       // Multiply-ACcumulate High
	this->macl = 0;                       // Multiply-ACcumulate Low

	this->cycles = 0;
	this->halted = false;               // true if it hit an illegal opcode
	this->sleeping = false;              // true after SLEEP (waits for an interrupt)
	this->nmiPending = false;                // NMI pending (IMASK does NOT filter it)
	this->aeCpu = false; this->aeLate = 0; this->aePc = 0; this->aeNext = false; this->aeDma = false; this->aeMuted = false;   // address errors (#16)
	this->executing = false;                // step() sets it around execute(): its accesses' errors come late (#44)
	this->inSlot = false; this->slotIllegal = false;

	// PC history for the illegal() post-mortem. The dump only shows WHERE
	// the core died (empty memory); this says WHERE IT CAME FROM -the jump that sent it
	// there-, which is the question the dump does not answer. Ring buffer of 16: the
	// slave does not have the external history the master builds in index.html/stepsBlock.
	// OFF by default: recording on every step() is a hot path and perf is already
	// tight. It is turned on from the console (cpuSlave.tracing = true) before
	// reproducing the hang.
	this->tracing = false;
	this->histPc.fill(0);
	this->histIdx = 0;

	// Pending interrupts: a list of {level, vector}. The one with the highest
	// level above IMASK is served; the rest keep waiting (they are NOT lost).
	this->irqPending.clear();
	this->irqLevelMax = -1;         // highest level in irqPending, cached for runDry

	// ---------- The cache: instructions and data (#22) ----------
	// 4 KB: 4 ways x 64 entries x 16-byte lines of mixed instructions and data (SH7604 hardware manual 8.1,
	// p. 213). BOUNDED BY CONSTRUCTION (fixed-size arrays): it cannot grow or leak memory. Each SH-2 has its own,
	// and neither sees the other's writes nor the DMA's (no snoop, 8.5.2, p. 227): the slave that polls the
	// master's mailboxes through the cache area reads its own stale copy until it purges the line, as the BIOS's
	// loop does before each poll (see isPurge) and as Janus's dual-CPU code does.
	//? The arrays' contents at power-on are not known: they start empty (no valid line, LRU 0). A reset leaves them
	//? as they are (8.5.1, p. 226), and programs purge before turning the cache on (8.4.6, p. 224).
	this->cacheData.fill(0);
	this->cacheTags.fill(0);
	this->cacheLru.fill(0);
	// WHY THE INSTRUCTIONS' SIDE WAS NEEDED FIRST (measured, diag/sfa-slave-death.mjs): the SF Alpha ERASES the
	// slave's code (0x0600ff12) while the slave is executing it, without turning it off
	// first through SSHOFF -> the slave executes zeros and dies, in a loop, and the game never
	// gets to the fight. On the real hardware the slave survives because it spins from ITS cache, which
	// is NOT coherent with what the master or the DMA write (each CPU
	// has its own cache and they do not snoop each other). The SFA turns on the slave's cache (CCR=0x01,
	// measured in diag/ccr-usage.mjs), so this is the missing piece.
	this->cacheOn = false;                       // CCR bit 0 (CE), cached: not reread on every instruction
	this->cacheCcr = 0;
	this->icLastLine = -1;                       // shortcut: last line served (addr >>> 4)
	this->icLastOff = 0; this->icLastEntry = 0; this->icLastWay = 0;

	// Fetch PAGE shortcut (see readInstr / _fetchSlow). It keeps the buffer of the
	// 64 KB page where the PC is: the common case -staying in the same one- is resolved
	// with one comparison and two reads, without the three calls of the normal path.
	this->_fetchPage  = -1;
	this->_fetchBuf  = nullptr;
	this->_fetchMask = 0;

	// --- SH7604 on-chip peripherals (0xFFFFFE00-0xFFFFFFFF) ---
	// The SH-2 has its peripherals mapped at the top of the address space.
	// They do NOT go out to the bus: the CPU itself handles them. The BIOS does ALL its divisions
	// with the DIVU (hardware divider), so it is mandatory for it to boot.
	this->divu.dvsr = 0;        // DVSR   (0xFFFFFF00) divisor
	this->divu.dvdnth = 0;      // DVDNTH (0xFFFFFF10) dividend high / remainder when done
	this->divu.dvdntl = 0;      // DVDNTL (0xFFFFFF14) dividend low / quotient when done
	this->divu.dvdntuh = 0;     // DVDNTUH(0xFFFFFF18) copy of the remainder
	this->divu.dvdntul = 0;     // DVDNTUL(0xFFFFFF1C) copy of the quotient
	this->divu.dvcr = 0;        // DVCR   (0xFFFFFF08) control: bit0=OVF, bit1=OVFIE
	this->divu.vcrdiv = 0;      // VCRDIV (0xFFFFFF0C) vector of the overflow interrupt
	// On-chip DMAC (2 channels). Games use it to move data (from the CD, from
	// WRAM to the VDP...) and then POLL the TE bit of CHCR waiting for the end. Without
	// the DMAC, CHCR returned the last value written (DE=1, TE=0) and the game spun
	// forever: it starts, shows the license screen, and never draws.
	this->dmac.sar[0] = 0; this->dmac.sar[1] = 0;
	this->dmac.dar[0] = 0; this->dmac.dar[1] = 0;
	this->dmac.tcr[0] = 0; this->dmac.tcr[1] = 0;
	this->dmac.chcr[0] = 0; this->dmac.chcr[1] = 0;
	this->dmac.vcrdma[0] = 0; this->dmac.vcrdma[1] = 0;
	// DRCR0/DRCR1 (0xFFFFFE71 / 0xFFFFFE72): which source the request comes from when the
	// channel is NOT in auto-request. Bits 1-0 = RS1/RS0. Initial H'00.
	this->dmac.drcr[0] = 0; this->dmac.drcr[1] = 0;
	this->dmac.dmaor = 0;      // DMAOR       (0xFFFFFFB0) bit0=DME bit1=NMIF bit2=AE bit3=PR
	this->dmac.teRead[0] = false; this->dmac.teRead[1] = false; this->dmac.dmaorRead = 0;   // nothing read yet (#140)

	// On-chip FRT (Free-Running Timer). The FRC (0xFFFFFE12/13) lives in the raw array
	// internalRegs, which already handles the byte access the hardware requires. OCRA and
	// OCRB, on the other hand, CANNOT live there: they SHARE the address 0xFFFFFE14/15 and the
	// OCRS bit of TOCR picks which one is visible,
	// so they need state of their own.
	this->frt.ocra = 0xFFFF;   // OCRA (0xFFFFFE14/15 with OCRS=0). Reset H'FFFF
	this->frt.ocrb = 0xFFFF;   // OCRB (0xFFFFFE14/15 with OCRS=1). Reset H'FFFF
	this->frt.remainder = 0;   // CPU cycles that have not yet completed a prescaler tick
	this->frt.flagsRead = 0;   // no FTCSR flag read yet (cheviman/saturn-fullset#327)
	this->frt.temp = 0;        // TEMP (#120): see _resetInternalReg
	// CACHED prescaler: it is recalculated only when the game writes TCR (via
	// _frtRecalc), not on every instruction. Before, _frtRun read TCR and recalculated
	// the shift 642k times per frame (4.4 ms/frame measured) — it was the SH-2's bottleneck.
	this->frt.shift = 3;       // TCR reset = CKS 0 -> f/8 -> shift 3
	this->frt.period = 8;      // 1 << shift
	this->frt.active = true;   // CKS != 3 (with the internal clock; CKS=3 would be external FTCI, not wired)

	// On-chip WDT (Watchdog Timer). WTCSR/WTCNT/RSTCSR live in the raw array
	// internalRegs (0x80/0x81/0x83, which are their READ addresses); here only goes
	// the prescaler remainder, same as in the FRT.
	this->wdt.remainder = 0;   // CPU cycles that have not yet completed a WTCNT tick
	// CACHED prescaler, same as the FRT: it is recalculated only when WTCSR is written
	// (via _wdtRecalc). Before, _wdtRun read WTCSR and recalculated the shift on every
	// instruction (4.0 ms/frame measured).
	this->wdt.shift = 1;       // WTCSR reset -> CKS 0 -> /2 -> shift 1
	this->wdt.period = 2;      // 1 << shift
	this->wdt.active = false;  // TME off at reset
	this->wdt.ovfRead = false; this->wdt.wovfRead = false;   // no flag read yet (#140)

	// SCI (serial port). Its registers live in internalRegs (0x00-0x05); here goes the
	// state of the TRANSMITTER, which is what the raw bank cannot represent.
	//? A stock Saturn has nothing on RxD: the receiver runs only with something connected (sciIn, #348).
	this->sci.rxStart = 0;
	this->sci.rxDue = 0;
	this->sciDue = INT64_MAX;
	this->sci.tsrUntil = 0;    // CPU cycle at which TSR finishes shifting out the character (0 = free)
	this->sci.cyclesChar = 0;  // character length in cycles (see _sciRecalc)
	this->sci.tsr = 0;         // the character in TSR (#31): only read once a load has set it
	this->sci.flagsRead = 0;   // no SSR flag read yet (#140)

	// Remaining on-chip registers (cache, BSC, INTC): stored raw
	// (reading returns what was written). Enough for the BIOS to move forward.
	this->internalRegs.fill(0);
	this->_resetInternalReg();
}
// ---- from fix_b.cpp.txt ----
// An external request (the SCU's, on the IRL lines): one entry per vector, which leaves the queue when the CPU takes
// it or when withdrawInterrupt takes it back. The on-chip modules' are _onchipLines's (#94).
void Sh2::requestInterrupt(int32_t level, int32_t vector)
	{
		level &= 0xF; vector &= 0xFF;
		for(auto& q : this->irqPending)
			if(q.source == IRQ_EXTERNAL && q.vector == vector) { q.level = level; if(level > this->irqLevelMax) this->irqLevelMax = level; return; }
		this->irqPending.push_back({ level, vector, IRQ_EXTERNAL });
		// Highest level in the queue, so runDry can decide in O(1) whether there is something
		// SERVABLE without walking it (see the comment on its guard).
		if(level > this->irqLevelMax) this->irqLevelMax = level;
	}

	// NMI (Non Maskable Interrupt): the SMPC uses it to wake the SH-2 up after
	// a clock change (CKCHG320/CKCHG352). Unlike normal
	// interrupts, the SR's IMASK does NOT filter it: it is always served. It is essential
	// because the BIOS does "SLEEP; BRA self" (parks itself) right after requesting the
	// CKCHG, with IMASK at 15: without NMI NOTHING wakes it up and the CPU sleeps
	// forever (the cycles stay frozen and it looks like the emulator hung).
	void Sh2::requestNmi()
	{
		this->nmiPending = true;
	}

	// Serves the NMI: pushes SR and PC like a normal exception, but with FIXED vector 11
	// (SH-2 table) and without looking at IMASK. The SH-2 enters with IMASK at 15.
	void Sh2::_serveNmi()
	{
		this->nmiPending = false;
		this->sleeping = false;
		this->idle = false;                   // waking from idle: the PC goes to the handler, not to the loop
		this->r[15] = (this->r[15] - 4) | 0;
		this->writeLong(static_cast<uint32_t>(this->r[15]), static_cast<uint32_t>(this->sr));
		this->r[15] = (this->r[15] - 4) | 0;
		this->writeLong(static_cast<uint32_t>(this->r[15]), static_cast<uint32_t>(this->pc));
		this->sr = (this->sr & ~0xF0) | 0xF0;
		this->pc = this->readLong(static_cast<uint32_t>(this->vbr + 11 * 4));
		this->cycles += SH2_NMI_MODULE_CYCLES;
	}

	// Handles an interrupt: pushes SR and PC, raises IMASK to the level, jumps to the vector.
	void Sh2::_serveInterrupt(int32_t level, int32_t vector, bool irl)
	{
		if(this->traceEvents)
			std::printf("ev irq l=%d v=%02x m=%08x mc=%lld\n", level, vector, this->pc, static_cast<long long>(this->cycles));
		this->sleeping = false;
		this->idle = false;                   // waking from idle: the PC goes to the handler, not to the loop
		this->r[15] = (this->r[15] - 4) | 0;
		this->writeLong(static_cast<uint32_t>(this->r[15]), static_cast<uint32_t>(this->sr));
		this->r[15] = (this->r[15] - 4) | 0;
		this->writeLong(static_cast<uint32_t>(this->r[15]), static_cast<uint32_t>(this->pc));
		this->sr = (this->sr & ~0xF0) | ((level & 0xF) << 4);
		this->pc = this->readLong(static_cast<uint32_t>(this->vbr + vector * 4));
		this->cycles += irl ? SH2_IRL_CYCLES : SH2_NMI_MODULE_CYCLES;
	}

	// Takes an address error or an illegal instruction exception (#16): SR is stacked, then the PC the
	// caller gives, the start address is read from VBR + vector x 4 and the jump is not a delayed branch
	// (4.1.2 item 2, p. 66; 4.3.2, p. 72; 4.5.3, p. 74-75). Unlike an interrupt, IMASK is not touched
	// (p. 66: address error and instruction exception handling do not alter the I3-I0 bits).
	// An address error of the stacking or of the vector read (SP or VBR off a multiple of four, 4.8.1 and
	// 4.8.2, p. 76) raises aeCpu like any other access, and the next instruction boundary takes it.
	void Sh2::_exception(uint32_t vector, uint32_t savedPc)
	{
		if(this->traceEvents)
			std::printf("ev exc v=%02x m=%08x mc=%lld\n", vector, savedPc, static_cast<long long>(this->cycles));
		this->sleeping = false;   // a DMA address error also ends SLEEP (14.3.2, p. 389)
		this->idle = false;       // the PC goes to the handler, not to the loop
		// Its stacking is exception handling, not the instruction's access: an error there is taken at once.
		const bool executing = this->executing;
		this->executing = false;
		this->r[15] = static_cast<int32_t>(static_cast<uint32_t>(this->r[15]) - 4);
		this->writeLong(static_cast<uint32_t>(this->r[15]), this->sr);
		this->r[15] = static_cast<int32_t>(static_cast<uint32_t>(this->r[15]) - 4);
		this->writeLong(static_cast<uint32_t>(this->r[15]), savedPc);
		this->pc = this->readLong(this->vbr + vector * 4);
		this->executing = executing;
		this->cycles += SH2_EXCEPTION_CYCLES;
	}

	// An access of table 4.6 (p. 71) by the CPU: the error is held until the instruction ends (4.3.2, p. 72:
	// the bus cycle carrying the error finishes and the running instruction completes) and `late` more
	// instructions complete (_aeLate, #44); then an instruction boundary takes it (_takeAddressErrors). The
	// bus cycle itself is not stopped: the accessors still make it.
	// What a misaligned access reads or writes, "the data accessed cannot be guaranteed" (2.2.2, p. 18), is the
	// console's since #81: the address bits the size doesn't use are dropped (_busRead, _busWrite, _cacheRead,
	// _cacheWriteHit). //? The stacking with R15 off a multiple of four, the stacked write data being
	//? undefined (4.8.3, p. 77), takes the same rule; not measured.
	// An error while another waits is not accepted: one exception, at the first one's time, which the next
	// instruction's access may still put one later (AE_LATE_NEXT_ON_BUS, cheviman/saturn-fullset#364: rows 09-10 err twice and 21 once,
	// and R6 is 1 in all three).
	// The plain one-late error outside a slot, with the faulting instruction first in its fetch longword, waits
	// for the next instruction's access (aeNext, _aeNextAccess).
	//ok, 08-12-2026 (cheviman/saturn-fullset#364)
	void Sh2::_addressError(uint32_t addr, uint32_t size, const char* what, uint32_t late)
	{
		if(this->aeMuted || this->aeCpu) return;   // 4.8.3; one error at a time is enough to take it
		const uint32_t at = this->pc - 2;   // the instruction making the access (_aeLate)
		this->aeCpu = true;
		this->aeLate = late;
		this->aePc = at;
		this->aeNext = this->executing && !this->inSlot && (at & 2) == 0 && late == AE_LATE_ACCESS;
		if(addressErrorHook) addressErrorHook(*this, addr, size);
		// The same error at the same PC as the last one is counted without its head (#71).
		if(this->alertAddressError != Alert::Off && !this->_warnAgain(what, size, addr, 0) && !this->_warnCapped(what))
		{
			char head[128];
			std::snprintf(head, sizeof head, "address error: %s of %u byte(s) at 0x%08X", what, size, addr);
			const size_t keptBefore = this->warnFolded.size();
			this->_warnKeep(what, size, addr, 0, this->_warn(head));
			this->_warnInFamily(what, head, keptBefore);
		}
	}

	// Takes the address errors that wait, the CPU's first: table 4.1 (p. 65) puts the CPU address error above
	// the DMA one, and both above NMI and the interrupts. The PC stacked is the instruction that would run
	// next (table 4.11, p. 76), which is this->pc at an instruction boundary: after a delay slot it is
	// already the branch target, as 4.6.1 (p. 75) requires. While it stacks, the errors of its own stacking
	// are not accepted (4.8.3, p. 77): with SP off a multiple of four there is one address error, not a loop.
	// With the alert at Stop the CPU halts instead, the error still pending.
	void Sh2::_takeAddressErrors()
	{
		if(!(this->aeCpu || this->aeDma) || this->halted) return;
		if(this->alertAddressError == Alert::Stop)
		{
			this->halted = true;
			return;
		}
		const uint32_t vector = this->aeCpu ? VEC_CPU_ADDRESS_ERROR : VEC_DMA_ADDRESS_ERROR;
		if(this->aeCpu) { this->aeCpu = false; this->aeLate = 0; this->aeNext = false; }
		else this->aeDma = false;
		this->aeMuted = true;
		this->_exception(vector, this->pc);
		this->aeMuted = false;
	}

	// How many instructions complete after the one whose access errs before the CPU takes the error (#44,
	// the AE_LATE_ macros): the accesses of an instruction come late, exception handling's own come at once; a
	// word write's one more by its place in its fetch longword (#81, AE_LATE_WORD_WRITE), and a delay slot's one
	// more there (cheviman/saturn-fullset#364, AE_LATE_NEXT_ON_BUS). this->pc is past the instruction when
	// its access is made, in a delay slot too (jumpDelayed), so the instruction is at pc - 2.
	//? A word write in a slot at A1 clear: not measured, it keeps its own count (#223).
	//ok, 21-12-2026 (#44, #81, #323, cheviman/saturn-fullset#364)
	uint32_t Sh2::_aeLate(uint32_t addr, uint32_t size, bool write) const
	{
		if(!this->executing) return AE_LATE_NOW;
		const bool firstHalf = ((this->pc - 2) & 2) == 0;
		const bool offBoundary = (addr & (size - 1)) != 0;   // errs for its address, as in RAM (#323, row 45)
		if(write && addr >= ONCHIP_PERIPHERAL_BASE && !offBoundary) return firstHalf ? AE_LATE_ONCHIP_WRITE_FIRST : AE_LATE_ONCHIP_WRITE;
		if(write && size == 2 && firstHalf) return AE_LATE_WORD_WRITE;
		if(this->inSlot && firstHalf) return AE_LATE_ACCESS + AE_LATE_NEXT_ON_BUS;
		return AE_LATE_ACCESS;
	}

	// A CPU data access while an error waits for the next instruction's (aeNext): made by an instruction after the
	// faulting one, the error waits one more (AE_LATE_NEXT_ON_BUS, cheviman/saturn-fullset#364); the faulting instruction's own don't count.
	void Sh2::_aeNextAccess()
	{
		if(!this->executing || this->pc - 2 == this->aePc) return;
		this->aeLate += AE_LATE_NEXT_ON_BUS;
		this->aeNext = false;
	}

	// A CPU address error waits at this boundary while instructions are still to complete before it. While it
	// waits no other exception is accepted: it is already under way, and the interrupts rank below it (table 4.1,
	// p. 65). In SLEEP no instruction completes, so it is taken.
	//? Whether an interrupt is accepted between the faulting instruction and the late error is not measured.
	bool Sh2::_aeWaits() const
	{
		return this->aeCpu && this->aeLate > 0 && !this->sleeping && !this->halted;
	}

	// An instruction (or a delay slot) completed: if an error was already waiting before it began, one fewer is
	// left. The instruction whose access erred doesn't count for its own error.
	void Sh2::_aeCount(bool pendingBefore)
	{
		if(pendingBefore && this->aeCpu && this->aeLate > 0) this->aeLate--;
		if(pendingBefore) this->aeNext = false;   // the next instruction ended with no access of its own
	}


	// Reset: the SH-2 reads the initial PC and SP from the vector table (at boot, the BIOS).
	void Sh2::reset()
	{
		// Clear all state: a warm reset must not drag old registers along.
		for(int i = 0; i < 15; i++) this->r[i] = 0;
		this->pr = 0; this->gbr = 0; this->vbr = 0; this->mach = 0; this->macl = 0;

		this->pc = this->readLong(0x00000000);
		this->countedForget();
		this->idle = false; this->idleBackPC = -1; this->writeOnWrap = false; this->readInternalReg = false;   // the PC jumped to the vector: cut idle detection
		this->r[15] = static_cast<int32_t>(this->readLong(0x00000004));
		this->sr = 0x000000F0;                // IMASK = 15 (interrupts masked)
		this->halted = false;
		this->sleeping = false;
		this->nmiPending = false;
		this->irqHold = false;
		this->aeCpu = false; this->aeLate = 0; this->aePc = 0; this->aeNext = false; this->aeDma = false; this->aeMuted = false; this->executing = false;
		this->inSlot = false; this->slotIllegal = false;
		this->irqPending = {};
		this->irqLevelMax = -1;
		this->cycles = 0;

		this->divu.dvsr = 0; this->divu.dvdnth = 0; this->divu.dvdntl = 0;
		this->divu.dvdntuh = 0; this->divu.dvdntul = 0; this->divu.dvcr = 0; this->divu.vcrdiv = 0;
		for(int ch = 0; ch < 2; ch++)
		{
			this->dmac.sar[ch] = 0; this->dmac.dar[ch] = 0; this->dmac.tcr[ch] = 0;
			this->dmac.chcr[ch] = 0; this->dmac.vcrdma[ch] = 0;
			this->dmac.drcr[ch] = 0;   // initialized to H'00 by a reset
		}
		this->dmac.dmaor = 0;
		this->dmac.teRead[0] = false; this->dmac.teRead[1] = false; this->dmac.dmaorRead = 0;
		this->_resetInternalReg();
		// The MASTER bit (15) is NOT cleared: it is set by a pin of the chip, not by reset. The rest
		// of BCR1 returns to its power-on value H'03F0 (Yabause, OnchipReset).
		this->bcr1 = (this->bcr1 & 0x8000) | 0x03F0;
	}

	// Reset values of the on-chip registers. Most start at zero, but a
	// few do NOT, and setting them to zero is not "almost the same": with OCRA=0 instead of H'FFFF the
	// output compare A matches as soon as the FRC starts running, and if the game turned on CCLRA
	// the FRC stays STUCK at 0 forever (every timeout that looks at it hangs).
	// All the values are the SH7604's register initial values, as the chip leaves them
	// after a power-on reset.
	void Sh2::_resetInternalReg()
	{
		this->timersLeft = this->timersSpan = 0;
		auto& b = this->internalRegs;
		b.fill(0);
		// --- SCI ---
		b[0x01] = 0xFF;    // BRR    (0xFFFFFE01) bit rate register
		b[0x03] = 0xFF;    // TDR    (0xFFFFFE03) transmit data register
		b[0x04] = 0x84;    // SSR    (0xFFFFFE04) TDRE=1 + TEND=1: the transmitter starts empty
		// The transmitter state goes with the reset. It is MANDATORY to restore it here and not only in
		// the constructor: cpu.reset() sets this.cycles to 0, and an old tsrUntil measured against
		// the previous counter would stay in the future forever — the transmitter would never
		// start again. It is measurement trap cheviman/saturn-link#2, now on the emulator side.
		this->sci.tsrUntil = 0; this->_sciRecalc();
		this->sci.rxStart = 0; this->sci.rxDue = 0;   // RSR's character goes with it
		this->sciDue = INT64_MAX;
		this->sciFlushed = 0;   // what it counted went with TSR (#144)
		this->sci.flagsRead = 0;
		// --- FRT ---
		// CAREFUL with TIER: its H'01 is NOT an enabled interrupt. Bit 0 is a
		// reserved bit that ALWAYS reads 1; ICIE/OCIAE/OCIBE/OVIE all start at 0.
		b[0x10] = 0x01;    // TIER   (0xFFFFFE10)
		b[0x17] = 0xE0;    // TOCR   (0xFFFFFE17) bits 7-5 reserved, read 1
		// ICR (0xFFFFFEE0): a reset initializes ICR to H'8000 or H'0000 depending on the level of the
		// NMI pin. At rest the line is HIGH -the NMI is triggered on the falling
		// edge-, so the reset value is H'8000. The read rebuilds it anyway (see
		// readInternal), but the raw bank has to stay consistent.
		b[0xE0] = 0x80; b[0xE1] = 0x00;
		this->frt.ocra = 0xFFFF;   // OCRA (0xFFFFFE14/15, OCRS=0)
		this->frt.ocrb = 0xFFFF;   // OCRB (0xFFFFFE14/15, OCRS=1)
		this->frt.remainder = 0;
		this->frt.flagsRead = 0;
		//? TEMP's value after a reset is not in the manual (11.3 names no initial value): 0 is taken. A program that
		//? reads FRCL or writes FRCL before any access to the upper byte gets it.
		this->frt.temp = 0;
		// --- WDT ---
		// The READ addresses are FE80/FE81/FE83 (writes go to FE80/FE82 with the
		// magic byte, see _writeWdt).
		b[0x80] = 0x18;    // WTCSR  (0xFFFFFE80). Bits 4-3 are reserved and read 1
		b[0x81] = 0x00;    // WTCNT  (0xFFFFFE81). Initialized to H'00 by a reset
		b[0x83] = 0x1F;    // RSTCSR (0xFFFFFE83). Bits 4-0 are reserved and read 1
		this->wdt.remainder = 0;
		// The internal reset a watchdog overflow makes comes here too: WOVF was just raised, and nobody read it.
		this->wdt.ovfRead = false; this->wdt.wovfRead = false;
		// --- BSC's refresh timer (#77) ---
		// RTCSR, RTCNT and RTCOR are H'0000 after a reset (table 7.2, p. 134), which the fill above left:
		// count-up disabled.
		this->rtc.remainder = 0; this->rtc.cmfRead = false;
		// Sync the cached FRT/WDT/refresh timer prescaler with the freshly reset registers.
		this->_frtRecalc(); this->_wdtRecalc(); this->_rtcRecalc();
		// The cache: CCR is H'00 after a reset (table 8.1, p. 214), the cache off and no CCR write pending. The
		// arrays are not initialized by a reset (8.5.1, p. 226): the lines stay as they were.
		this->cacheCcr = 0; this->cacheOn = false; this->ccrPending = 0; this->icLastLine = -1;
		this->busWait = 0; this->busCarry = 0; this->busFree = 0; this->writeBufFree = 0;   // the cycle counter starts again (#23)
		this->busHolds.clear(); this->busRan.clear(); this->busRanDone = 0;
		// And the fetch page shortcut: between the reset and now the memory map could have
		// changed (a new BIOS, a cartridge), and its buffer would be left hanging from the old one.
		this->invalidateFetch();
		// --- Power-down ---
		b[0x91] = 0x60;    // SBYCR  (0xFFFFFE91)
		// --- BSC ---
		// Like BCR1, the real register is the LOW 16 bits of the long, so the
		// value is left in the low half: both the long and the word read it correctly.
		// BCR1 does not go here: it has the MASTER bit, which reset CANNOT overwrite (see reset()).
		b[0x1E6] = 0x00; b[0x1E7] = 0xFC;   // BCR2 (0xFFFFFFE4) = H'00FC
		b[0x1EA] = 0xAA; b[0x1EB] = 0xFF;   // WCR  (0xFFFFFFE8) = H'AAFF
		// --- UBC ---
		// Every register is H'0000 after a power-on reset (table 6.1, p. 109), which the fill above left.
		//? "Value undefined after a manual reset" (table 6.1, note 1): this reset is the only one there is here.
		this->ubc.seqA = false;
		this->_ubcRecalc();
	}

	// FRT input capture: the DOORBELL the two SH-2s use to signal each other. On the Saturn the
	// FTI pin (input capture) of each one is wired so that the OTHER CPU triggers it
	// by writing a WORD to a bus address: 0x21000000 rings the doorbell of the
	// SLAVE and 0x21800000 that of the MASTER (see the routing in bus.js _mmioWrite).
	// Raises ICF (bit 7 of FTCSR) and copies FRC into FICR. The slave's command dispatcher
	// that the game leaves in WRAM polls EXACTLY this bit:
	//     MOV.B @R12,R2   ; R12 = 0xFFFFFE11 (FTCSR)
	//     AND R13,R2      ; R13 = 0x80 (ICF)
	//     CMP/EQ R13,R2   ; did a command arrive?
	//     MOV.B R14,@R12  ; acknowledges it (clears FTCSR) and jumps to the handler
	// NO LONGER A -ISM: this was ported from Yabause (sh2core.c,
	// SSH2InputCaptureWriteWord / MSH2InputCaptureWriteWord) and marked as such. It is
	// confirmed now, with the exact addresses: the FRT input capture can be
	// triggered on the slave CPU by storing any 16-bit word at address 21000000H.
	// The same FRT input capture can also be triggered on the master CPU by storing any
	// 16-bit word at address 21800000H. That matches exactly what we already had,
	// including that it is a 16-BIT (word) write
	// and not a byte or long one.
	// How the slave is left at power-on is confirmed as well: the boot ROM
	// sets VBR=0x6000400, SP=0x6001000 and enables the FRT capture
	// interrupt (64H, level 15) — so the doorbell comes in through vector 0x64 at
	// level 15, which is the ICIE below.
// ---- from fix_c.cpp.txt ----
void Sh2::inputCapture()
	{
		this->_timersSync();
		auto& b = this->internalRegs;
		this->_ftcsrSet(0x80);                 // ICF (Input Capture Flag)
		b[0x18] = b[0x12]; b[0x19] = b[0x13];  // FICR = copy of the current FRC
		this->countedForget();                 // the wait that polls ICF has its answer (#372)
		// It also interrupts if TIER has ICIE (bit 7) enabled: _ftcsrSet's line (#94). The slave's dispatcher
		// leaves it OFF (TIER=0x01) and polls the flag. Level = IPRB>>8 (0x60), vector = VCRC>>8 (0x66).
	}

	// ---------- SH7604 on-chip FRT (Free-Running Timer) ----------
	// The FRC (free-running counter, 0xFFFFFE12/13) is a 16-bit counter that counts up
	// on its own with the CPU clock divided by the TCR prescaler. It is THE stopwatch that
	// a game has at hand without depending on the VDP or anyone else; the typical
	// pattern is:
	//     start = FRC; while((FRC - start) < N);      // wait N ticks
	// With the FRC stuck always returning the last value written, that subtraction gives 0
	// FOREVER: the game spins eternally and does NOT throw any error. It is a silent hang.
	// Level of all the FRT interrupts: IPRB bits 11-8 (FRTIP, 0xFFFFFE60).

	// Runs the FRT for the given CPU cycles. The prescaler gathers the loose cycles in
	// this.frt.remainder until a counter tick is completed.
	// Recalculates the FRT's cached prescaler from TCR. Called ONLY when the game
	// writes TCR (0xFFFFFE16) and at reset — not on every instruction.
	// TCR bits 1-0 = CKS1/CKS0: 00 = f/8, 01 = f/32, 10 = f/128, 11 = EXTERNAL clock
	// through the FTCI pin. On the Saturn FTCI is not wired, so with CKS=11 the FRC does not
	// advance (active=false, it is not an oversight).
	void Sh2::_frtRecalc()
	{
		uint32_t cks = this->internalRegs[0x16] & 0x3;
		this->frt.active  = (cks != 3);
		this->frt.shift   = 3 + cks * 2;               // /8 -> 3, /32 -> 5, /128 -> 7
		this->frt.period = 1 << this->frt.shift;
	}

// Inline on every instruction's path: the timers' count, two calls each a step (out of line they made Daytona's race
// about 13 % dearer, MSVC's /O2; #143), and step()'s three parts, which go into step() inline, so the interpreter's step
// is one function as it was before cheviman/saturn-recomp#4; stepBegin, stepFetch and stepEnd are the same parts out of
// line, for a translated instruction (sh2-block.h).
#if defined(_MSC_VER)
#define SH2_STEP_INLINE __forceinline
#else
#define SH2_STEP_INLINE inline __attribute__((always_inline))
#endif

	// Runs the FRT for the given cycles using the CACHED prescaler. The common path
	// (total < period) is just adding to the remainder: no reading TCR or recalculating the shift.
	// The slow path (>= period, i.e. a tick) is identical to the original.
	SH2_STEP_INLINE void Sh2::_frtRun(uint32_t cycles)
	{
		auto& f = this->frt;
		if(!f.active) return;
		uint32_t total = f.remainder + cycles;
		if(total < f.period){ f.remainder = total; return; }
		f.remainder = total & (f.period - 1);
		uint32_t steps = total >> f.shift;
		while(steps-- > 0) this->_frtIncrement();
	}

	// The three on-chip timers' cycles kept in one count (timersLeft, of the timersSpan they had when it was worked out) until
	// something can come of them: between two events a tick only moves FRC, WTCNT or RTCNT, and whoever reads or writes a register
	// has them brought to date first.
	SH2_STEP_INLINE void Sh2::_timersRun(uint32_t cycles)
	{
		if(cycles < this->timersLeft){ this->timersLeft -= cycles; return; }
		this->_timersEvent(cycles);
	}

	// The cycles that reach the event, through each timer's own ticks.
	void Sh2::_timersEvent(uint32_t cycles)
	{
		this->_timersSync();
		this->_frtRun(cycles);
		this->_wdtRun(cycles);
		this->_rtcRun(cycles);
		this->_timersPlan();
	}

	// The cycles counted since the last time go to the timers. None of them has an event in them.
	void Sh2::_timersSync()
	{
		const uint32_t owed = this->timersSpan - this->timersLeft;
		if(owed == 0) return;
		this->timersSpan = this->timersLeft;
		if(this->frt.active)
		{
			auto& b = this->internalRegs;
			const uint32_t total = this->frt.remainder + owed;
			const uint32_t frc = ((b[FRT_FRCH] << 8) | b[FRT_FRCL]) + (total >> this->frt.shift);
			this->frt.remainder = total & (this->frt.period - 1);
			b[FRT_FRCH] = static_cast<uint8_t>(frc >> 8); b[FRT_FRCL] = static_cast<uint8_t>(frc);
		}
		if(this->wdt.active)
		{
			const uint32_t total = this->wdt.remainder + owed;
			this->wdt.remainder = total & (this->wdt.period - 1);
			this->internalRegs[0x81] = static_cast<uint8_t>(this->internalRegs[0x81] + (total >> this->wdt.shift));
		}
		this->_rtcRun(owed);
	}

	// How many cycles until the timers' next event, it included: what timersLeft starts at. The counters are up to date.
	void Sh2::_timersPlan()
	{
		uint32_t k = TIMERS_NO_EVENT;

		// FRT: the FRC goes up by 1 every `period` cycles. It does something observable when it reaches
		// OCRA, OCRB or 0 (overflow -> OVF, and it may interrupt). The closest one is taken.
		const auto& f = this->frt;
		if(f.active)
		{
			auto& b = this->internalRegs;
			const uint16_t frc = ((b[0x12] << 8) | b[0x13]) & 0xFFFF;
			// Distance in ticks. A 0 means "it is already there", i.e. it goes all the way
			// around (65536) before matching again. 32 bits and not 16: 65536 does not fit in a
			// uint16_t, and as 0 it made `ticks - 1` wrap and lifted the cap (sh2.js's numbers keep
			// 65536). //ok, 22-11-2026 (#37)
			auto dist = [frc](uint32_t obj) -> uint32_t { uint32_t d = (obj - frc) & 0xFFFF; return d == 0 ? 0x10000 : d; };
			const uint32_t ticks = std::min({dist(f.ocra), dist(f.ocrb), dist(0)});
			// Cycles until THAT tick: what is left to complete the tick in progress, plus the
			// whole periods of the ticks that follow. 1 is subtracted to stay on the cycle
			// BEFORE: step() does the tick.
			const uint32_t until = (f.period - f.remainder) + (uint32_t)(ticks - 1) * f.period - 1;
			if(until < k) k = until;
			// A shorter prescaler written over a longer one's cycles leaves whole ticks owed, which the sum above can't take:
			// the next step makes them, one by one.
			if(f.remainder >= f.period) k = 0;
		}

		// WDT: same, but its counter is 8 bits and the only event is the overflow
		// (H'FF -> H'00), which depending on the mode interrupts (interval) or resets the chip
		// (watchdog). With TME off it does not count and there is nothing to wait for.
		const auto& w = this->wdt;
		if(w.active)
		{
			const uint8_t cnt = this->internalRegs[0x81] & 0xFF;
			// The ones left to wrap around to 0: 256 with WTCNT at 0, which a uint8_t made 0, the
			// same slip as the FRT's dist above. //ok, 22-11-2026 (#37)
			const uint32_t ticks = 0x100 - cnt;
			const uint32_t until = (w.period - w.remainder) + (uint32_t)(ticks - 1) * w.period - 1;
			if(until < k) k = until;
			if(w.remainder >= w.period) k = 0;   // the FRT's case
		}

		// The BSC's refresh timer (#77): its event is RTCNT matching RTCOR. Only a match that changes something
		// stops the jump: one that sets CMF, or one with CMIE on, which asks for the interrupt again. With CMF
		// already set and CMIE off, as the BIOS leaves the master, a match only takes RTCNT back to 0, which
		// _rtcAdvance works out for the whole jump; capping there would end every jump within 216 cycles.
		const auto& t = this->rtc;
		if(t.active)
		{
			const auto& b = this->internalRegs;
			if(!(b[RTCSR_BYTE] & RTCSR_CMF) || (b[RTCSR_BYTE] & RTCSR_CMIE))
			{
				uint32_t ticks = (b[RTCOR_BYTE] - b[RTCNT_BYTE]) & (RTC_TURN - 1);
				if(ticks == 0) ticks = RTC_TURN;
				const uint32_t until = (t.period - t.remainder) + (ticks - 1) * t.period - 1;
				if(until < k) k = until;
			}
		}
		this->timersLeft = this->timersSpan = k + 1;
	}

	// The hardware raises one of FTCSR's flags. One that was 0 has not been read as 1 yet, whatever was read before.
	//? A flag raised again while it is still 1 changes nothing here, so one that had been read can still be cleared by
	//? the next 0 and that second event is lost with it. The manual says nothing of it.
	void Sh2::_ftcsrSet(uint8_t flag)
	{
		auto& b = this->internalRegs;
		if(!(b[FTCSR_OFF] & flag)) this->frt.flagsRead &= static_cast<uint8_t>(~flag);
		b[FTCSR_OFF] |= flag;
		this->_onchipLines();
	}

	// One FRC tick: increments and evaluates overflow and both output compares.
	// The flags are raised on EXACT EQUALITY, not on crossing: the set condition
	// is that the FRC value becomes equal to OCRA. The difference
	// matters with OCR=0, where the match falls right when the counter wraps around.
	//? Yabause (sh2core.c FRTExec) uses a crossing test "frctemp >= ocra && frcold < ocra",
	//? which with OCRA=0 NEVER matches, and it also sends all three interrupts to the
	//? input capture vector (vcrc >> 8). Here we follow the hardware, not Yabause. //ok, 16-07-2026
	void Sh2::_frtIncrement()
	{
		auto& b = this->internalRegs;
		uint32_t frc = (((b[0x12] << 8) | b[0x13]) + 1) & 0xFFFF;

		// Overflow: OVF (FTCSR bit 1) is raised when going from H'FFFF to H'0000.
		// Interrupts if OVIE (TIER bit 1): _ftcsrSet's line. Vector FOVV = VCRD bits 14-8 (0xFFFFFE68).
		if(frc == 0) this->_ftcsrSet(0x02);

		// Output compare A: OCFA (FTCSR bit 3), interrupts if OCIAE (TIER bit 3), through _ftcsrSet's line.
		// The clear by CCLRA is applied AFTER evaluating comparator B: on the chip both
		// look at the SAME FRC value on the same edge, so clearing first would
		// force a match on an OCRB=0.
		bool clear = false;
		if(frc == this->frt.ocra)
		{
			this->_ftcsrSet(0x08);
			clear = (b[0x11] & 0x01) != 0;   // CCLRA (FTCSR bit 0): the FRC goes back to 0
		}
		// Output compare B: OCFB (FTCSR bit 2), interrupts if OCIBE (TIER bit 2). It shares
		// the FOCV vector with A (VCRC bits 6-0, 0xFFFFFE67): it is the same OCI line.
		if(frc == this->frt.ocrb)
		{
			this->_ftcsrSet(0x04);
		}
		if(clear) frc = 0;

		b[0x12] = frc >> 8; b[0x13] = frc & 0xFF;
	}

	// OCRA and OCRB share the address 0xFFFFFE14/15: the OCRS bit (bit 4) of TOCR
	// picks which of the two the access hits. It does NOT affect the operation of the
	// comparators, only access from the CPU.
	bool Sh2::_ocrIsB() const { return (this->internalRegs[0x17] & 0x10) != 0; }

	// A byte of OCRA or OCRB. Reading these two registers moves both their high and low bytes straight
	// to the CPU, bypassing TEMP (11.3, p. 304): TEMP is left as it is.
	uint32_t Sh2::_readOcr(uint32_t off) const
	{
		const uint32_t v = this->_ocrIsB() ? this->frt.ocrb : this->frt.ocra;
		return (off == FRT_OCRH) ? ((v >> 8) & 0xFF) : (v & 0xFF);
	}

	// A byte written to OCRA or OCRB goes through TEMP as FRC's (11.3, p. 304; #120): the upper byte is only stored
	// in TEMP, and the lower byte's write puts the 16 bits in the register TOCR's OCRS picks at that moment.
	void Sh2::_writeOcr(uint32_t off, uint32_t value)
	{
		if(off == FRT_OCRH) { this->frt.temp = static_cast<uint8_t>(value); return; }
		const uint32_t v = (static_cast<uint32_t>(this->frt.temp) << 8) | (value & 0xFF);
		if(this->_ocrIsB()) this->frt.ocrb = v; else this->frt.ocra = v;
	}

	// ---------- SH7604 on-chip WDT (Watchdog Timer) ----------
	// A single channel, with
	// TWO modes selected by the WT/IT bit of WTCSR:
	//   - Interval timer (WT/IT=0): every WTCNT overflow raises OVF and requests an
	//     ITI interrupt. It is a normal periodic timer.
	//   - Watchdog (WT/IT=1): the software has to rewrite WTCNT before it
	//     overflows; if it does not, the chip outputs WDTOVF and -if RSTE is set- it
	//     resets itself.
	// Until today the three registers were stored raw: WTCNT never ran, so
	// interval mode never fired its IRQ and a watchdog reset never happened.
	// On top of that, writing was BROKEN (see _writeWdt).

	// WTCNT prescaler by CKS2-CKS0 (WTCSR bits 2-0):
	//   000 = /2, 001 = /64, 010 = /128, 011 = /256, 100 = /512, 101 = /1024,
	//   110 = /4096, 111 = /8192. CAREFUL: the jump from /2 to /64 is NOT a regular progression
	//   like the FRT's, it is the hardware's table as is. Matches Yabause (sh2core.c:1546-1571).
	//ok, 16-07-2026

static const uint32_t WDT_SHIFT[8] = { 1, 6, 7, 8, 9, 10, 12, 13 };

	// Runs the WDT for the given CPU cycles. The prescaler gathers the loose cycles in
	// this.wdt.remainder until a tick is completed, same as the FRT.
	// Recalculates the WDT's cached prescaler from WTCSR. Called ONLY when
	// WTCSR (0x80) is written and at reset.
	// TME (WTCSR bit 5) is the ONLY thing that gates counting: when the timer enable bit (TME)
	// goes to 1, the watchdog timer counter begins to count.
	//? Yabause also stops the counter if OVF or WOVF are set (sh2core.c:2041). The
	//? hardware does NOT do that: the interval timer overflows AGAIN AND
	//? AGAIN, with an ITI on every overflow: the hardware raises a new interval timer
	//? interrupt (ITI) EACH TIME the WTCNT overflows. With Yabause's brake, a game that never
	//? clears OVF would get ONE SINGLE ITI in the whole session. We go with the hardware: here only TME stops it.
	void Sh2::_wdtRecalc()
	{
		uint32_t w = this->internalRegs[0x80];
		this->wdt.active  = (w & 0x20) != 0;
		this->wdt.shift   = WDT_SHIFT[w & 0x7];
		this->wdt.period = 1 << this->wdt.shift;
	}

	// Runs the WDT for the given cycles with the CACHED prescaler (same scheme as the FRT).
	SH2_STEP_INLINE void Sh2::_wdtRun(uint32_t cycles)
	{
		auto& w = this->wdt;
		if(!w.active) return;
		uint32_t total = w.remainder + cycles;
		if(total < w.period){ w.remainder = total; return; }
		w.remainder = total & (w.period - 1);
		uint32_t steps = total >> w.shift;
		while(steps-- > 0 && w.active) this->_wdtIncrement();   // the watchdog's overflow stops it with ticks still to go (#392)
	}

	// One WTCNT tick: increments and, if it overflowed from H'FF to H'00, acts according to the mode.
	void Sh2::_wdtIncrement()
	{
		auto& b = this->internalRegs;
		uint32_t cnt = (b[0x81] + 1) & 0xFF;
		b[0x81] = cnt;
		if(cnt != 0) return;   // overflows (changes from H'FF to H'00)

		if(b[0x80] & 0x40) this->_wdtOverflowWatchdog();
		else               this->_wdtOverflowInterval();
	}

	// Overflow in INTERVAL TIMER mode (WT/IT=0): OVF + ITI interrupt.
	void Sh2::_wdtOverflowInterval()
	{
		auto& b = this->internalRegs;
		// OVF (WTCSR bit 7). Never raised in watchdog timer mode. Raised from 0, it has not been read as 1 yet (#140).
		if(!(b[WDT_WTCSR] & WTCSR_OVF)) this->wdt.ovfRead = false;
		b[WDT_WTCSR] |= WTCSR_OVF;
		// ITI, held while OVF is 1 (#94). Level = IPRA bits 7-4 (WDTIP, 0xFFFFFEE2) and vector = VCRWDT bits 14-8
		// (WITV, 0xFFFFFEE4). IPRA is a big-endian word: its bits 7-4 are the
		// HIGH nibble of the byte at 0xFEE3.
		this->_onchipLines();
	}

	// Overflow in WATCHDOG mode (WT/IT=1): WOVF and, with RSTE, internal reset of the chip.
	// Yabause does not even try: "Watchdog Timer
	// Mode(untested) / LOG(Watchdog timer(WDT mode) overflow not implemented)"
	// (sh2core.c:2065-2068).
	void Sh2::_wdtOverflowWatchdog()
	{
		auto& b = this->internalRegs;
		// WOVF (RSTCSR bit 7). Not set in interval timer mode. Raised from 0, it has not been read as 1 yet (#140).
		if(!(b[WDT_RSTCSR] & RSTCSR_WOVF)) this->wdt.wovfRead = false;
		b[WDT_RSTCSR] |= RSTCSR_WOVF;
		// RSTE=0 (initial value) means not reset when WTCNT overflows: the LSI is not reset
		// internally, but WTCNT and WTCSR are reset within the WDT. The chip stays alive
		// but the WDT itself resets.
		if(!(b[0x83] & 0x40))
		{
			b[0x81] = 0x00;   // WTCNT
			b[0x80] = 0x18;   // WTCSR (the reserved bits 4-3 read 1 again)
			this->wdt.remainder = 0;
			this->_wdtRecalc();   // TME is 0 now: the count stops (12.4.5, #392)
			return;
		}
		// RSTE=1: a reset of the chip is raised inside the chip at the very moment
		// the WDTOVF signal fires when WTCNT overflows. RSTS selects power-on or
		// manual reset; here both fall into the same reset() (we do not model the difference,
		// which is that a manual reset respects the bus transfers in progress).
		// RSTCSR is NOT reinitialized: it is set to H'1F when a reset arrives
		// on the RES pin, but an internal reset from a WDT overflow leaves it alone.
		// Thanks to that the software can read
		// WOVF=1 at boot and know it was woken by the watchdog and not by the reset button.
		uint32_t rstcsr = b[0x83];
		if(watchdogHook) watchdogHook(*this);
		this->reset();
		this->internalRegs[0x83] = rstcsr;
	}

	// Writing the WDT registers. IT IS DIFFERENT FROM ALL THE REST OF THE CHIP:
	// these registers have to be written with a WORD
	// store, and WTCNT and WTCSR share the same write address. The value
	// goes into the LOWER byte of that word, while the upper one has to hold
	// H'5A (for WTCNT) or H'A5 (for WTCSR).
	// WITHOUT this the generic path stored the two raw bytes: a "MOV.W R0,@R1" with
	// R0=0xA518 (that is, WTCSR <- 0x18, the most ordinary thing in the world) left WTCSR=0xA5 -the
	// MAGIC byte- and WTCNT=0x18. Both registers ended up with garbage from a single write.
	// It takes the WHOLE range 0x80-0x83 so that no access slips through to the raw
	// path: the only valid WDT writes are a word to 0x80 and a word to 0x82.
	// 0x81 (WTCNT) and 0x83 (RSTCSR) are READ addresses, and writing them
	// would dodge the magic byte, which is exactly the protection the chip wants.
	//ok, 16-07-2026
	void Sh2::_writeWdt(uint32_t off, uint32_t value, uint32_t size)
	{
		auto& b = this->internalRegs;
		// Word only. It cannot be accessed via byte or longword transfer instructions.
		if(size != 2) return;
		uint32_t high = (value >> 8) & 0xFF, data = value & 0xFF;

		if(off == 0x80)
		{
			if(high == 0x5A) { b[0x81] = data; return; }               // WTCNT
			if(high != 0xA5) return;                                   // invalid magic byte
			// WTCSR, bit by bit:
			//   7   OVF   R/(W): writing 0 to bit 7 is the only way to clear the flag, and only after OVF was read
			//             as 1 (#140, p. 322: the flag clears once OVF is read and a 0 is written to OVF). A 1, or a 0
			//             with no such read, leaves it as it was. It is the same pattern as the FRT's FTCSR.
			//             //? Yabause does "WTCSR = (u8)val | 0x18" (sh2core.c:1577), which
			//             //? lets a write of 1 RAISE OVF by hand and fire an ITI on its own.
			//             //? The hardware does not allow it.
			//   6-5 WT/IT and TME: normal R/W.
			//   4-3 reserved: always read 1.
			//   2-0 CKS2-CKS0: normal R/W.
			uint32_t tmeBefore = b[0x80] & 0x20;
			const bool clearOvf = !(data & WTCSR_OVF) && this->wdt.ovfRead;
			b[0x80] = ((b[0x80] & WTCSR_OVF) && !clearOvf ? WTCSR_OVF : 0) | (data & 0x67) | 0x18;
			if(clearOvf) this->wdt.ovfRead = false;
			this->_onchipLines();   // a cleared OVF drops ITI (#94)
			// Reset puts H'00 into WTCNT, and clearing the TME bit to 0 does the same.
			// Yabause does not do this: it only turns off its isenable flag and WTCNT
			// stays where it was.
			if(tmeBefore && !(b[0x80] & 0x20)) { b[0x81] = 0x00; this->wdt.remainder = 0; }
			this->_wdtRecalc();   // TME/CKS may have changed the cached prescaler
			return;
		}
		if(off == 0x82)
		{
			// RSTCSR. Two different protocols:
			//   A500H  -> clears WOVF, if it was read as 1 (#140), and does NOT touch RSTE/RSTS.
			//   5AxxH  -> writes RSTE (bit 6) and RSTS (bit 5) and does NOT touch WOVF.
			if(value == 0xA500)
			{
				if(this->wdt.wovfRead) { b[WDT_RSTCSR] &= static_cast<uint8_t>(~RSTCSR_WOVF); this->wdt.wovfRead = false; }
				return;
			}
			if(high == 0x5A) b[0x83] = (b[0x83] & 0x80) | (data & 0x60) | 0x1F;
		}
	}

	// ---------- SH7604 bus state controller: the refresh timer (#77) ----------
	// RTCNT is an 8-bit counter that "counts up with input clocks", the one RTCSR's CKS2-CKS0 pick; RTCOR is
	// "constantly compared" with it, and once the two match, RTCSR's compare match flag goes set and RTCNT
	// resets to 0 (7.2.6 and 7.2.7, pp. 147-148). The refresh it requests for the DRAM is the
	// memory's business; what a program sees is the counter, CMF and, with CMIE, the CMI interrupt. The
	// Saturn's BIOS leaves the master's at CLK/4 with RTCOR H'36 and CMIE off (the console's sdk/tests/
	// bus_timing, 27-11-2026: RTCSR H'0088), so its CMF is set 216 cycles after that and stays set.
	// The refresh cycles themselves hold the external bus (_refreshRecalc, _refreshed; #125).

	// Recalculates the cached prescaler from RTCSR's CKS2-CKS0: at reset and when RTCSR is written.
	void Sh2::_rtcRecalc()
	{
		const uint32_t cks = (this->internalRegs[RTCSR_BYTE] & RTCSR_CKS) >> RTCSR_CKS_SHIFT;
		this->rtc.active = (cks != 0);
		this->rtc.shift  = RTC_SHIFT[cks];
		this->rtc.period = 1u << this->rtc.shift;
		this->_refreshRecalc();
	}

	// What the refresh takes of the external bus, from MCR, RTCSR and RTCOR, left on the bus for both CPUs' writes: at
	// reset, when one of the three is written and when a state is loaded. Only the master's controller refreshes: MCR's
	// RFSH has no meaning in slave mode and always reads back as 0 (7.2.4, p. 144).
	//? Self-refresh (RMODE 1) takes nothing here: the Saturn's software runs auto-refresh.
	void Sh2::_refreshRecalc()
	{
		if(this->slave) return;
		const auto& b = this->internalRegs;
		const uint32_t mcr = (static_cast<uint32_t>(b[BSC_MCR + 2]) << 8) | b[BSC_MCR + 3];
		const uint32_t cor = b[RTCOR_BYTE] ? b[RTCOR_BYTE] : RTC_TURN;
		const bool on = this->rtc.active && (mcr & MCR_RFSH) && !(mcr & MCR_RMODE);
		const uint32_t tras = MCR_TRAS_CYCLES_FIRST + ((mcr >> MCR_TRAS_SHIFT) & MCR_TRAS_MASK);
		const uint32_t takes = REFRESH_PRECHARGE_ALL_CYCLES + ((mcr & MCR_TRP) ? REFRESH_TRP_NOP_CYCLES : 0)
			+ REFRESH_COMMAND_CYCLES + tras + REFRESH_PAST_TRAS_CYCLES;
		this->bus.refreshEvery = on ? static_cast<int64_t>(cor) * this->rtc.period * 100 : 0;
		this->bus.refreshTakes = on ? takes * 100 : 0;
	}

	// An SDRAM write's start on the external bus once the refresh due by then has had it (#125): a refresh request arriving
	// while an external area access is in progress waits until that access cycle finishes (7.2.4, p. 144), so it runs from
	// the request or from the end of the write under way, the later of the two. One request before the write before this
	// one left the buffer has run already. Reads and the other writes take none: their figures (bus_timing) were measured
	// with the refresh running and keep it inside.
	//? The requests' phase is the system clock's multiples, not RTCNT's: not measured.
	int64_t Sh2::_refreshed(int64_t start) const
	{
		const int64_t every = this->bus.refreshEvery;
		if(every == 0) return start;
		const int64_t base = this->busClock * 100;
		const int64_t due = (start + base) / every * every - base;
		if(due <= this->writeBufFree) return start;
		return std::max(start, std::max(due, this->busFree) + this->bus.refreshTakes);
	}

	// Runs the refresh timer for the given CPU cycles, with the cached prescaler (the FRT's scheme).
	SH2_STEP_INLINE void Sh2::_rtcRun(uint32_t elapsed)
	{
		auto& t = this->rtc;
		if(!t.active) return;
		const uint32_t total = t.remainder + elapsed;
		if(total < t.period){ t.remainder = total; return; }
		t.remainder = total & (t.period - 1);
		this->_rtcAdvance(total >> t.shift);
	}

	// RTCNT goes up `ticks` times. The match is on the count, the tick that makes RTCNT equal to RTCOR: that
	// tick resets it to 0 and counting resumes (7.5.7, p. 174), so from 0 the next match is RTCOR ticks away,
	// and a whole turn with RTCOR at 0 (0 is reached by wrapping, 7.2.6). Worked out in one go and not tick by
	// tick: a dry jump (runDry) can cover thousands of ticks, and between two matches nothing but the counter
	// changes. Several matches in one go leave what one leaves, CMF set and the request made: both are levels,
	// not counts.
	//? The CPU writing RTCNT equal to RTCOR is not taken as a match: the manual's advice to write RTCOR - 1
	//? into RTCNT to trigger an immediate refresh (7.5.7, p. 174) speaks of the count's match.
	//? Not measured on the console, and neither is the phase of the prescaler when CKS2-CKS0 are written.
	void Sh2::_rtcAdvance(uint32_t ticks)
	{
		auto& b = this->internalRegs;
		const uint32_t cnt = b[RTCNT_BYTE], cor = b[RTCOR_BYTE];
		uint32_t dist = (cor - cnt) & (RTC_TURN - 1);
		if(dist == 0) dist = RTC_TURN;
		if(ticks < dist){ b[RTCNT_BYTE] = (cnt + ticks) & (RTC_TURN - 1); return; }
		const uint32_t turn = (cor == 0) ? RTC_TURN : cor;
		b[RTCNT_BYTE] = ((ticks - dist) % turn) & (RTC_TURN - 1);
		b[RTCSR_BYTE] |= RTCSR_CMF;
		// The CMI line: per section 7.2.7 (p. 148) the interrupt request stays asserted until CMF in RTSCR is cleared,
		// and only while CMIE enables it (7.2.5): _onchipLines (#94).
		this->_onchipLines();
	}

	// Takes back an external request not served yet: the SCU's line drops for its status and mask before the CPU
	// accepts it (#98). Returns whether it was waiting. The on-chip modules' lines are withdrawn by _onchipLines.
	bool Sh2::withdrawInterrupt(int32_t vector)
	{
		vector &= 0xFF;
		for(size_t i = 0; i < this->irqPending.size(); i++)
		{
			if(this->irqPending[i].source != IRQ_EXTERNAL || this->irqPending[i].vector != vector) continue;
			this->irqPending.erase(this->irqPending.begin() + i);
			this->_irqMaxRecalc();
			return true;
		}
		return false;
	}

	// Whether an external request with this vector waits in the queue, not taken yet: the SCU doesn't pass a source
	// again while its request waits (#280).
	bool Sh2::interruptWaiting(int32_t vector) const
	{
		vector &= 0xFF;
		for(const auto& q : this->irqPending)
			if(q.source == IRQ_EXTERNAL && q.vector == vector) return true;
		return false;
	}

	// The highest level in the queue, cached for runDry and step() (irqLevelMax).
	void Sh2::_irqMaxRecalc()
	{
		int32_t mx = -1;
		for(const auto& q : this->irqPending) if(q.level > mx) mx = q.level;
		this->irqLevelMax = mx;
	}

	// Writing the BSC's registers from BCR2 to RTCOR (BCR1 is apart, for its MASTER bit). A write is a
	// longword whose upper 16 bits are H'A55A; any other is not performed (7.1.4, p. 133; table 7.2, p. 134).
	// The register takes the low 16 bits and its upper half reads 0; read as 32 bits, the upper half
	// returns 0.
	//? BCR2, WCR and MCR are kept as written: their reserved bits are not masked. Nothing in the native
	//? reads them back but the program.
	void Sh2::_writeBsc(uint32_t off, uint32_t value, uint32_t size)
	{
		if(size != 4 || (value >> 16) != BSC_WRITE_KEY) return;
		auto& b = this->internalRegs;
		const uint32_t data = value & 0xFFFF;
		const uint32_t reg = off & ~3u;
		b[reg] = 0; b[reg + 1] = 0;
		if(reg == BSC_RTCNT || reg == BSC_RTCOR)
		{
			// "Bits 15 to 8 always read 0" (7.2.6, 7.2.7): an 8-bit register.
			b[reg + 2] = 0; b[reg + 3] = data & 0xFF;
			this->_refreshRecalc();
			return;
		}
		if(reg != BSC_RTCSR)
		{
			b[reg + 2] = (data >> 8) & 0xFF; b[reg + 3] = data & 0xFF;
			this->_refreshRecalc();
			return;
		}
		// RTCSR (7.2.5, pp. 146-147): CMIE and CKS2-CKS0 are R/W, bits 15-8 and 2-0 read 0. CMF is only
		// cleared, by a 0 written after the RTCSR read that showed CMF set to 1; a 1 leaves it as it was.
		bool cmf = (b[RTCSR_BYTE] & RTCSR_CMF) != 0;
		if(cmf && !(data & RTCSR_CMF) && this->rtc.cmfRead){ cmf = false; this->rtc.cmfRead = false; }
		const uint32_t cksBefore = b[RTCSR_BYTE] & static_cast<uint32_t>(RTCSR_CKS);
		b[reg + 2] = 0;
		b[RTCSR_BYTE] = static_cast<uint8_t>((data & RTCSR_RW) | (cmf ? RTCSR_CMF : 0));
		// Selecting a clock through the CKS2-CKS0 bits makes RTCNT count up from whatever value it holds
		// at that point (7.5.7, p. 174): the counter is left as it is; the prescaler starts again.
		if((b[RTCSR_BYTE] & static_cast<uint32_t>(RTCSR_CKS)) != cksBefore){ this->rtc.remainder = 0; this->_rtcRecalc(); }
		this->_onchipLines();
	}

	// CPU power-on (Yabause's SH2PowerOn): loads the PC and the stack pointer from the
	// vector table VBR points to. It is NOT a reset: it is what the SMPC does when it
	// sends SSHON to start the slave running (which was left reset, with VBR=0, since
	// the console reset) without touching the rest of its state.
// ---- from fix_d.cpp.txt ----
void Sh2::turnOn()
{
	this->countedForget();
	this->pc = this->readLong(this->vbr);
	this->r[15] = static_cast<int32_t>(this->readLong((this->vbr + 4)));
}


// ---------- CPU memory accesses ----------
// Every access goes through here: if it falls in the SH7604's on-chip peripheral area
// the CPU itself handles it; if not, it goes out to the bus.
bool Sh2::isInternalReg(uint32_t addr) { return addr >= 0xFFFFFE00; }

// Cache DATA ARRAY (partition 110 = 0xC0000000-0xDFFFFFFF): the 4 KB of the
// cache addressable as RAM ("cache-as-RAM", an SDK technique with the cache in
// two-way mode; data array, read/write space, 4 KB, mirrored across
// the whole partition). BEFORE, it fell to the bus masked to 27 bits -> the Boot
// ROM page: writes were silently swallowed and reads returned bytes from the
// BIOS — SILENT corruption that the MMIO radar cannot see (the page is valid).
//ok, 18-07-2026
bool Sh2::isDataArray(uint32_t addr) { return (addr >> 29) == 6; }

// CACHE PURGE area (0x40000000-0x5FFFFFFF, i.e. addr>>>29 === 2): writing there
// invalidates the cache line that contains the mirrored address; it does NOT write to
// memory. It is a NO-OP (Yabause, memory.c MappedMemoryWrite*Nocache: "case 0x2:
// // Purge Area / return;").
// It is ESSENTIAL for the slave: the BIOS boot loop purges and polls
//     MOV.L R0,@R3   ; R3 = 0x46000240, R0 = 0  -> purges the mailbox line
//     MOV.L @R1,R4   ; R1 = 0x06000240          -> reads the mailbox
//     CMP/EQ R4,R6   ; R6 = 0x32524459 ("2RDY") -> the magic value the master leaves
// Since the bus masks to 27 bits (addr & 0x07FFFFFF), without this 0x46000240
// would fall on WRAM 0x06000240 and the slave would ERASE the mailbox it polls on every
// pass: it would never boot.
bool Sh2::isPurge(uint32_t addr) { return (addr >> 29) == 2; }

// A loop that polls an internal COUNTER that goes up on its own with the clock -the timer's FRC
// (0x12-0x13) or the watchdog's WTCNT (0x81)- is NOT idle even if the CPU state looks
// stable for an instant: the counter advances anyway and the loop is waiting for it. Status flags,
// on the other hand (FTCSR/ICF at 0x11, TIER...), are events set by ANOTHER chip, not by the passing of
// time, so polling them IS idle. Telling the three offsets apart is what makes
// the slave's spin on ICF get skipped but the FRC timeout not. The BSC's RTCNT (#77), its longword at 0x1F4 or
// its word at 0x1F6, is a counter of the same kind.
bool Sh2::_isInternalCounter(uint32_t addr) { uint32_t o = addr & 0x1FF; return o == 0x12 || o == 0x13 || o == 0x81 || (o >= BSC_RTCNT && o <= RTCNT_BYTE); }

// ---------- The cache's geometry, CCR and the LRU (#22) ----------
// SH7604 hardware manual, section 8: 4 ways of 64 entries, 16-byte lines; the entry is A9-A4 and the tag A28-A10
// (8.1 and figure 8.2, p. 213-214).
#define CACHE_LINE_SHIFT	4		// 16-byte lines
#define CACHE_BYTE_MASK		0xFu		// the byte in the line, A3-A0
#define CACHE_ENTRY_MASK	0x3Fu		// 64 entries, A9-A4 once shifted
#define CACHE_WAYS		4
#define CACHE_WAY_SHIFT		10		// the data array's way bits, A11-A10 (8.4.8, figure 8.10, p. 225)
#define CACHE_ARRAY_MASK	0xFFFu		// the 4 KB data array, mirrored across its partition
#define CACHE_TAG_MASK		0x1FFFFC00u	// the tag address, A28-A10
#define CACHE_TAG_VALID		0x1u		// the valid bit, kept beside the tag in cacheTags (A3-A0 are never a tag)
#define CACHE_LINE_LONGS	4		// a line is filled by four longword reads (8.1, p. 213)
// Where a line's 16 bytes are in cacheData: way << 10 | entry << 4, the data array's own map (8.4.8, p. 224).
#define CACHE_LINE_OFFSET(entry, way)	(((way) << CACHE_WAY_SHIFT) | ((entry) << CACHE_LINE_SHIFT))
// The address array's map (8.4.9, figure 8.11, p. 226): read, the tag A28-A10, the LRU information in D9-D4 and the
// valid bit in D2; written, the tag and the valid bit come from the address (A28-A10, A2) and the LRU from D9-D4.
#define ADDRESS_ARRAY_LRU_SHIFT	4
#define ADDRESS_ARRAY_VALID	0x4u
// CCR, H'FFFFFE92 (8.2, table 8.1 and the bits, pp. 214-215).
#define CCR_OFF			0x92		// its offset in the on-chip bank
#define CCR_CE			0x01		// cache enable
#define CCR_ID			0x02		// instruction replacement disable
#define CCR_OD			0x04		// data replacement disable
#define CCR_TW			0x08		// two-way mode: ways 2 and 3 cache, ways 0 and 1 RAM
#define CCR_CP			0x10		// cache purge; always reads 0
#define CCR_RESERVED		0x20		// always reads 0
#define CCR_WAY_SHIFT		6		// W1-W0: the way the address array is accessed in
// A write to CCR lands with the instruction fetches after it, counted in longwords (the SH-2 fetches a longword at a
// time), not in instructions: on the console (SAROO, 04-12-2026, ccr_way 0.1.0, #154) the cache address array read
// after a write of W1-W0 gave the new way from the first longword fetched after the write's own when the code ran
// through the cache-through partition, and only from the second when it ran from the cache (every fetch a hit):
//	the read after the write	cache-through	cached
//	in the write's longword		before		before
//	in the next longword		new		before
//	two longwords on		new		new
// A read of CCR waits for the write (7.11.2, pp. 210-211). sh2_cache 0.2.0's loads after a write of CE (cheviman/saturn-fullset#242) fit it:
// the next instruction's load used the CCR before the write, eight NOPs' the new one.
//? Why a bus fetch lands it sooner than a cache hit (the time a bus fetch takes, most likely) is not measured, nor a
//? fetch that misses the cache: it is counted as a hit. A write with no fetch of another longword after it (a loop
//? within one longword) lands after CCR_LAND_CAP instructions here; the console was not measured there.
#define CCR_LAND_HIT_LONGWORDS	2
// The most instructions a write waits: ccr_way's control, sixteen NOPs, gave the new way on the console.
#define CCR_LAND_CAP		16
// The LRU information after a hit or a replacement in each way (table 8.3, p. 223): the bits the way keeps, and the
// bits it sets.
static const uint8_t CACHE_LRU_KEEP[CACHE_WAYS] = {0x07, 0x19, 0x2A, 0x34};
static const uint8_t CACHE_LRU_SET[CACHE_WAYS] = {0x00, 0x20, 0x14, 0x0B};
// The way replaced on a miss (table 8.4, p. 223): the way whose bits under its mask equal its value.
static const uint8_t CACHE_VICTIM_MASK[CACHE_WAYS] = {0x38, 0x26, 0x15, 0x0B};
static const uint8_t CACHE_VICTIM_BITS[CACHE_WAYS] = {0x38, 0x06, 0x01, 0x00};
// In two-way mode only ways 2 and 3 are replaced (8.4.5, p. 222; 8.5.4, p. 228), and bit 0 is the one bit of the
// LRU information between them (figure 8.8, p. 223): set, way 3 was the later and way 2 goes.
#define CACHE_LRU_2_3		0x01
// The contention of an instruction fetch and a data access on the cache (#75). The SH7604 hardware manual: the cache
// answers one access a cycle, address and data pipelined with the CPU's stages (8.4.1 and figure 8.3, pp. 216-217);
// an instruction fetch is always a longword, two instructions (BBRA's note on SZA1-SZA0, 6.2.3, p. 113); the pipeline has five
// stages, fetch, decode, execute, memory access and write-back (1.1, p. 2; figure 5.7, p. 101); and the tables'
// states are minimums that grow when a fetch and a data access contend (table 2.12's
// note, p. 32; table 2.17's, p. 41). So the memory access of instruction k is in the same cycle as the fetch of
// instruction k + 3, and when that fetch is a new longword from the cache, one of the two waits a cycle.
// The rule, which the console decides (sdk/tests/cache_timing, run on the console 29-11-2026, the master alone): a
// fetch that starts a longword sequentially and hits the cache, three instructions after one whose memory access went
// through the cache (a hit or a miss, the data or address array, a purge) or was a write with the cache on, costs a
// cycle; a branch target's fetch costs nothing (its fetch comes after the branch's execute stage, past that memory
// access). The console: cached loads with 0 to 3 NOPs after each 1.48, 1.99, 1.48, 1.98, and the data array's 1.50,
// 2.00, 1.50, 2.00, which is the rule (half the loads meet a fetch at 0 and 2 NOPs, all at 1 and 3); the native
// measures the same to a tick. A store with three NOPs after each 2.10, the native 2.07.
//? The manual gives no more: which of the two waits, and what a miss or a multi-state instruction between does.
// Stores with one or two NOPs after each keep the bus's pace on the console (2.61 and 1.68, a loop of 33 cycles as
// with none): that is the write's, the buffer's and the refresh's (_busWaitAdd, #125), not this rule's.
//? With the rule X-Men vs. Street Fighter's title loses sprites (#126).
#define CACHE_CONTENTION_HUNDREDTHS	100	// one cycle, in the bus wait's hundredths
#define CACHE_CONTENTION_DISTANCE	3	// the fetch three instructions after the memory access
#define CACHE_LONGWORD_MASK		3u	// a fetch starts a longword at a multiple of 4
#define CACHE_FETCH_STEP		2	// the next instruction in sequence
#define CACHE_OWED_BITS		8	// an instruction's owed hundredths in Sh2::cacheOwedHistory (at most 100)
#define CACHE_OWED_MASK		0xFFu

// ---------- The cache: the instruction fetch ----------
// FETCH. With the cache off (CE=0) or outside the cacheable partition (addr>>>29 != 0)
// it goes straight to the bus, same as before: a game that does not turn it on changes in nothing.
// A word never crosses a line (instructions are aligned to 2 and the line is
// 16), so reading the two bytes from the same line is enough.
uint16_t Sh2::readInstr(uint32_t addr)
{
	// #75: what each of the last instructions' access owes a fetch, CACHE_OWED_BITS each, the instruction before
	// this fetch's lowest.
	this->cacheOwedHistory = (this->cacheOwedHistory << CACHE_OWED_BITS) | this->cacheOwedThis;
	this->cacheOwedThis = 0;
	// A CCR write not landed yet: a fetch that starts another longword counts (CCR_LAND_HIT_LONGWORDS).
	if(this->ccrPending != 0 && (addr & ~CACHE_LONGWORD_MASK) != this->ccrLong) this->_ccrFetch(addr);
	const bool sequential = addr == this->lastFetchAddr + CACHE_FETCH_STEP;
	this->lastFetchAddr = addr;
	// A fetch that starts a longword in sequence meets the memory access of three instructions before (#75).
	const uint32_t contention = (sequential && (addr & CACHE_LONGWORD_MASK) == 0)
		? (this->cacheOwedHistory >> (CACHE_OWED_BITS * (CACHE_CONTENTION_DISTANCE - 1))) & CACHE_OWED_MASK : 0;
	if(!this->cacheOn || (addr >> 29) != 0)
	{
		if(Sh2Counters* k = counters[this->slave]) k->fetchesUncached++;   // #292
		// A fetch that reaches the bus costs this CPU the bus's time (#23): the cacheable partition with the cache
		// off, or the cache-through one.
		if((addr >> 29) <= 1) this->_busFetchAdd(addr, false);
		// With the cache on it meets the memory access of three instructions before as a hit does: a purge write from
		// the cache-through partition costs 6.89 a write on the console against its NOPs' 6.38 (bus_timing's
		// PURGE_WL_CT and NOPS_CT, #124), the half cycle the cached kernel's purge costs (PURGE_WL 1.50, #75's rule).
		//? Measured for the purge only: a load or store through the cache from code that fetches past it is charged
		//? the same.
		if(this->cacheOn) this->busWait += contention;
		// PAGE SHORTCUT. Fetch is 13% of the frame (V8 profile, 25-07-2026) and almost
		// all of that cost is PATH, not work: readInstr -> SH2.readWord (two
		// range checks) -> Bus.readWord (the page table). Three calls and four
		// tests to get two bytes out of a Uint8Array.
		// But the PC does not jump pages: it stays in the SAME 64 KB page as the previous
		// fetch except on a long jump. Remembering its buffer, the common case comes down to
		// one comparison and two reads, with no calls. It is the same pattern that already worked
		// with the timers' prescaler and with icLastLine below: cache what almost
		// never changes and recalculate only when it changes.
		if((addr >> 16) == this->_fetchPage)
		{
			const uint8_t* b = this->_fetchBuf;
			uint32_t m = this->_fetchMask;
			return static_cast<uint16_t>(((static_cast<uint16_t>(b[addr & m]) << 8) | b[(addr + 1) & m]) );
		}
		return this->_fetchSlow(addr);
	}
	// LAST LINE shortcut: code runs almost always in order, so two
	// consecutive fetches fall in the same 16-byte line. Remembering it avoids redoing the
	// search through the 4 ways in the common case (without this the cache cost ~4% of the frame).
	// The hit still updates the LRU information, as every hit does (8.4.5, p. 222).
	// A hit that starts a longword in sequence pays the contention above (#75).
	if(static_cast<int32_t>(addr >> CACHE_LINE_SHIFT) == this->icLastLine)
	{
		this->busWait += contention;
		this->_cacheTouch(this->icLastEntry, this->icLastWay);
		const uint8_t* du = this->cacheData.data() + this->icLastOff + (addr & CACHE_BYTE_MASK);
		return static_cast<uint16_t>((static_cast<uint16_t>(du[0]) << 8) | du[1]);
	}
	const uint32_t entry = (addr >> CACHE_LINE_SHIFT) & CACHE_ENTRY_MASK;
	int32_t way = this->_cacheFind(addr);
	if(way < 0)
	{
		if(Sh2Counters* k = counters[this->slave]) k->fetchMissed(addr);   // #292, #229: at the address fetched
		// ID: a miss reads the instruction and replaces nothing (CCR, p. 215; 8.4.5, p. 222).
		if(this->cacheCcr & CCR_ID)
		{
			this->_busFetchAdd(addr, false);
			return this->bus.readWord(addr);
		}
		way = static_cast<int32_t>(this->_cacheFill(addr, entry));
		this->_busFetchAdd(addr & ~CACHE_BYTE_MASK, true);   // the line fill's bus time (#23)
	}
	else this->busWait += contention;
	this->_cacheTouch(entry, static_cast<uint32_t>(way));
	// Feeds the shortcut above.
	this->icLastLine = static_cast<int32_t>(addr >> CACHE_LINE_SHIFT);
	this->icLastEntry = entry; this->icLastWay = static_cast<uint32_t>(way);
	this->icLastOff = CACHE_LINE_OFFSET(entry, static_cast<uint32_t>(way));
	const uint8_t* d = this->cacheData.data() + this->icLastOff + (addr & CACHE_BYTE_MASK);
	return static_cast<uint16_t>((static_cast<uint16_t>(d[0]) << 8) | d[1]);
}

// Long path of the fetch: resolves the address and, if it fell in flat memory (RAM or ROM
// from the bus page table), leaves that page cached for the next fetches.
//
// NOTHING that is not flat memory is cached, and that is why the shortcut is safe:
//   - the CPU's own internal registers (0xFFFFFE00+) and the cache data array
//     (0xC0000000): they do not go out to the bus, SH2.readWord resolves them.
//   - MMIO: it has no entry in the page table (this.bus.pages[p] is undefined),
//     so it goes through readWord and is NOT cached.
// The cache is invalidated when the bus rebuilds its pages (Bus._buildPages, e.g.
// when a cartridge is inserted) and on CPU reset.
//
// A word never crosses a page: instructions are aligned to 2 and pages are
// 64 KB, so addr and addr+1 always fall in the same one.
uint16_t Sh2::_fetchSlow(uint32_t addr)
{
	if(this->isInternalReg(addr) || this->isDataArray(addr)) return this->readWord(addr);
	uint32_t a = addr & 0x07FFFFFF;
	// A bus WITHOUT a page table cannot provide the shortcut, and they exist: the SH-2 tests
	// run it against a fake bus that only implements read/write. There the answer goes
	// through the normal path and the shortcut simply never kicks in.
	const Page* pages = this->bus.pages;
	const Page* e = pages ? &pages[a >> 16] : nullptr;
	if(e && !e->buf) e = nullptr;   // a page without memory is MMIO
	if(!e) return this->bus.readWord(addr);      // MMIO (or a bus without pages): no shortcut possible
	this->_fetchPage  = addr >> 16;
	this->_fetchBuf  = e->buf;
	this->_fetchMask = e->mask;
	const uint8_t* b = e->buf;
	uint32_t m = e->mask;
	return static_cast<uint16_t>(((static_cast<uint16_t>(b[a & m]) << 8) | b[(a + 1) & m]) );
}

// Drops the fetch page shortcut. Called by reset and by the bus when it rebuilds its
// pages: if that page's buffer changed, the shortcut would be reading the old one.
void Sh2::invalidateFetch()
{
	this->_fetchPage = -1;
	this->_fetchBuf = nullptr;
	this->_fetchMask = 0;
}

// The way of the entry whose valid line holds the address, or -1 on a miss. The tags of all four ways are
// compared, in two-way mode too (8.4.5, p. 222).
int32_t Sh2::_cacheFind(uint32_t addr) const
{
	const uint32_t want = (addr & CACHE_TAG_MASK) | CACHE_TAG_VALID;
	const uint32_t* t = this->cacheTags.data() + (((addr >> CACHE_LINE_SHIFT) & CACHE_ENTRY_MASK) << 2);
	if(t[0] == want) return 0;
	if(t[1] == want) return 1;
	if(t[2] == want) return 2;
	if(t[3] == want) return 3;
	return -1;
}

// The way a miss replaces, by the entry's LRU information (table 8.4, p. 223), or by bit 0 alone in two-way mode.
//? LRU information that matches no row of table 8.4 can only come from an address array write of a value other
//? than 0, which the manual forbids (8.4.5, p. 222) without saying what is replaced then: way 3 here.
uint32_t Sh2::_cacheVictim(uint32_t entry) const
{
	const uint8_t lru = this->cacheLru[entry];
	if(this->cacheCcr & CCR_TW) return (lru & CACHE_LRU_2_3) ? 2 : 3;
	for(uint32_t w = 0; w < CACHE_WAYS; w++)
		if((lru & CACHE_VICTIM_MASK[w]) == CACHE_VICTIM_BITS[w]) return w;
	return CACHE_WAYS - 1;
}

// A hit or a replacement in the way updates the entry's LRU information (table 8.3, p. 223).
void Sh2::_cacheTouch(uint32_t entry, uint32_t way)
{
	uint8_t& lru = this->cacheLru[entry];
	lru = static_cast<uint8_t>((lru & CACHE_LRU_KEEP[way]) | CACHE_LRU_SET[way]);
}

// A miss's replacement (8.4.1, pp. 217-218): the way the LRU information picks gets the address's tag and its valid
// bit, and the line is read with four longwords, from the one after the longword that missed, so that one comes
// last. Returns the way. The caller charges the fill's bus time and touches the LRU.
uint32_t Sh2::_cacheFill(uint32_t addr, uint32_t entry)
{
	const uint32_t way = this->_cacheVictim(entry);
	this->cacheTags[(entry << 2) | way] = (addr & CACHE_TAG_MASK) | CACHE_TAG_VALID;
	if(static_cast<int32_t>(entry) == (this->icLastLine & static_cast<int32_t>(CACHE_ENTRY_MASK))) this->icLastLine = -1;
	uint8_t* d = this->cacheData.data() + CACHE_LINE_OFFSET(entry, way);
	const uint32_t line = addr & ~CACHE_BYTE_MASK;
	for(uint32_t k = 1; k <= CACHE_LINE_LONGS; k++)
	{
		const uint32_t o = ((addr & CACHE_BYTE_MASK & ~3u) + 4 * k) & CACHE_BYTE_MASK;
		const uint32_t v = this->bus.readLong(line | o);
		d[o] = static_cast<uint8_t>(v >> 24); d[o + 1] = static_cast<uint8_t>(v >> 16);
		d[o + 2] = static_cast<uint8_t>(v >> 8); d[o + 3] = static_cast<uint8_t>(v);
	}
	return way;
}

// A data read of the cache area with the cache on (8.4.1, p. 216): a hit is read from the line; a miss replaces a
// line and is read from it, or with OD set, is read from memory and replaces nothing (CCR, p. 215; 8.4.5, p. 222).
// A read misaligned for its size (an address error, table 4.6) reads the line's word or longword at the address
// with A0, or A1-A0, dropped: the console's cached rows gave the cache-through rows' bytes (#81, _busRead).
uint32_t Sh2::_cacheRead(uint32_t addr, uint32_t size)
{
	const uint32_t entry = (addr >> CACHE_LINE_SHIFT) & CACHE_ENTRY_MASK;
	int32_t way = this->_cacheFind(addr);
	if(way < 0)
	{
		if(this->cacheCcr & CCR_OD)
		{
			this->_busWaitAdd(addr, size, false);
			return this->_busRead(addr, size);
		}
		way = static_cast<int32_t>(this->_cacheFill(addr, entry));
		// The fill's bus time, the one an instruction miss's fill is charged (#23: measured from a data miss's).
		this->_busFetchAdd(addr & ~CACHE_BYTE_MASK, true);
	}
	this->_cacheTouch(entry, static_cast<uint32_t>(way));
	const uint8_t* d = this->cacheData.data() + CACHE_LINE_OFFSET(entry, static_cast<uint32_t>(way));
	const uint32_t o = addr & CACHE_BYTE_MASK & ~(size - 1);
	uint32_t v = 0;
	for(uint32_t k = 0; k < size; k++) v = (v << 8) | d[(o + k) & CACHE_BYTE_MASK];
	return v;
}

// A write to the cache area with the cache on (8.4.2, p. 219): the cache is write-through, so the caller has
// written memory; a hit writes the line as well and updates the LRU information, a miss writes nothing to the cache.
// A misaligned write lands where its bus cycle did, at the address with A0, or A1-A0, dropped (#81: the console's
// cached rows left the line as memory, F blank).
void Sh2::_cacheWriteHit(uint32_t addr, uint32_t value, uint32_t size)
{
	const int32_t way = this->_cacheFind(addr);
	if(way < 0) return;
	const uint32_t entry = (addr >> CACHE_LINE_SHIFT) & CACHE_ENTRY_MASK;
	this->_cacheTouch(entry, static_cast<uint32_t>(way));
	uint8_t* d = this->cacheData.data() + CACHE_LINE_OFFSET(entry, static_cast<uint32_t>(way));
	const uint32_t o = addr & CACHE_BYTE_MASK & ~(size - 1);
	for(uint32_t k = 0; k < size; k++) d[(o + k) & CACHE_BYTE_MASK] = static_cast<uint8_t>(value >> (8 * (size - 1 - k)));
}

// An associative purge (8.4.7, p. 224): a write to the purge area clears the valid bit of every way of the entry
// whose tag is the address's; the LRU information is left as it was (8.4.5 lists what rewrites it, p. 222). Writes
// from the OTHER CPU and from the DMA purge nothing: there is no snoop (8.5.2, p. 227).
//? Table 8.2 (p. 216) purges whatever CE is; with CE clear it is not measured. A purge takes 2 cycles (8.4.7):
//? not charged past the instruction's state.
void Sh2::_cachePurgeLine(uint32_t addr)
{
	const uint32_t entry = (addr >> CACHE_LINE_SHIFT) & CACHE_ENTRY_MASK;
	const uint32_t want = (addr & CACHE_TAG_MASK) | CACHE_TAG_VALID;
	uint32_t* t = this->cacheTags.data() + (entry << 2);
	for(uint32_t w = 0; w < CACHE_WAYS; w++)
		if(t[w] == want) t[w] &= ~CACHE_TAG_VALID;
	if(static_cast<int32_t>(entry) == (this->icLastLine & static_cast<int32_t>(CACHE_ENTRY_MASK))) this->icLastLine = -1;
}

// The data array read or written directly (8.4.8, p. 224), by its offset: byte, word or longword, big-endian. With
// two-way mode ways 0 and 1 are the 2 KB of RAM; the ways in use as cache are the cache's lines, and writing them
// leaves the cache and memory apart, as the manual warns (p. 225).
uint32_t Sh2::_arrayRead(uint32_t off, uint32_t size) const
{
	const uint8_t* c = this->cacheData.data();
	uint32_t v = 0;
	for(uint32_t k = 0; k < size; k++) v = (v << 8) | c[(off + k) & CACHE_ARRAY_MASK];
	return v;
}

void Sh2::_arrayWrite(uint32_t off, uint32_t value, uint32_t size)
{
	uint8_t* c = this->cacheData.data();
	for(uint32_t k = 0; k < size; k++) c[(off + k) & CACHE_ARRAY_MASK] = static_cast<uint8_t>(value >> (8 * (size - 1 - k)));
}

// The address array (8.4.9, pp. 225-226): the entry comes from A9-A4 and the way from CCR's W1-W0.
// A write goes to the way W1-W0 select, whatever any other way's tag: figure 8.11 takes the tag and V from the
// address and compares nothing (#119's text speaks of "the way that matches"; the manual's selection is taken).
//? It is accessed in longwords only (p. 225); a byte or word read gives those bytes of the longword here, a byte or
//? word write is taken as the longword's: what the console does with them is not measured.
// Which way a read sees after a write of W1-W0 is the landed one: the console's measurement is at CCR_LAND_HIT_LONGWORDS
// (ccr_way 0.1.0, #154). It also explains sh2_cache 0.4.0's two layouts (cheviman/saturn-fullset#243): the read in the write's longword gave
// the way before, the one in the next longword, through the cache-through partition, the new one.
//? The console's read gives bits 31-29, 3, 1 and 0 that the manual leaves out of figure 8.11 (ccr_way: E5000805,
//? 6500080C, E5000807 for the same tag); what they hold is not known, so here they read 0.
uint32_t Sh2::_addressArrayRead(uint32_t addr, uint32_t size) const
{
	const uint32_t entry = (addr >> CACHE_LINE_SHIFT) & CACHE_ENTRY_MASK;
	const uint32_t way = static_cast<uint32_t>(this->cacheCcr) >> CCR_WAY_SHIFT;
	const uint32_t t = this->cacheTags[(entry << 2) | way];
	const uint32_t v = (t & CACHE_TAG_MASK) | (static_cast<uint32_t>(this->cacheLru[entry]) << ADDRESS_ARRAY_LRU_SHIFT)
		| ((t & CACHE_TAG_VALID) ? ADDRESS_ARRAY_VALID : 0);
	if(size == 4) return v;
	const uint32_t shift = 8 * (4 - size - (addr & (4 - size)));
	return (v >> shift) & ((1u << (8 * size)) - 1);
}

void Sh2::_addressArrayWrite(uint32_t addr, uint32_t value, uint32_t size)
{
	(void)size;
	const uint32_t entry = (addr >> CACHE_LINE_SHIFT) & CACHE_ENTRY_MASK;
	const uint32_t way = static_cast<uint32_t>(this->cacheCcr) >> CCR_WAY_SHIFT;
	this->cacheTags[(entry << 2) | way] = (addr & CACHE_TAG_MASK) | ((addr & ADDRESS_ARRAY_VALID) ? CACHE_TAG_VALID : 0);
	this->cacheLru[entry] = static_cast<uint8_t>((value >> ADDRESS_ARRAY_LRU_SHIFT) & CACHE_ENTRY_MASK);
	if(static_cast<int32_t>(entry) == (this->icLastLine & static_cast<int32_t>(CACHE_ENTRY_MASK))) this->icLastLine = -1;
}

// A write to CCR (writeInternal): the reserved bit reads 0 (p. 214) and the write lands with the fetches after it
// (CCR_LAND_HIT_LONGWORDS), in the order written. The last fetch is the writing instruction's (or its delay slot's).
// A write made before an earlier one has landed waits behind it and takes its own time: a flush's CCR off, purge and
// restore, one after the other, purge (#347: with one pending write, the restore took the purge's place and a stack
// line stayed stale, so an RTE returned to what the line held).
//? #154's record (ccr_way 0.1.0) has one write at a time: how two closer than a longword land isn't measured.
//? The console's row for it: a line read and then changed through the cache-through area; CCR = 0, CCR = 0x10 and
//? CCR = 1 in three MOV.B with nothing between, from the cache; eight NOPs; the line read: the new value.
void Sh2::_ccrWrite()
{
	this->internalRegs[CCR_OFF] &= static_cast<uint8_t>(~CCR_RESERVED);
	static_assert(CCR_PENDING == CCR_LAND_CAP, "one write an instruction, and each lands within the cap");
	// Writes made with no instruction run between them (a test's) fill the queue: the oldest has landed.
	if(this->ccrPending == CCR_PENDING) this->_ccrLand();
	this->ccrQueue[this->ccrPending++] = { static_cast<uint8_t>(this->internalRegs[CCR_OFF]), 0, CCR_LAND_CAP };
	this->ccrLong = this->lastFetchAddr & ~CACHE_LONGWORD_MASK;
}

// A fetch of another longword while CCR writes wait: one that reaches the bus (the cache off as CCR stands, or the
// cache-through partition) lands them, a cache hit counts towards each one's CCR_LAND_HIT_LONGWORDS (#154). Called
// before the fetch is made, so the instruction it fetches runs with what lands here.
void Sh2::_ccrFetch(uint32_t addr)
{
	this->ccrLong = addr & ~CACHE_LONGWORD_MASK;
	for(uint32_t k = 0; k < this->ccrPending; k++) this->ccrQueue[k].hits++;
	while(this->ccrPending != 0 && (!this->cacheOn || (addr >> 29) != 0 || this->ccrQueue[0].hits >= CCR_LAND_HIT_LONGWORDS))
		this->_ccrLand();
}

// Every write that waits lands: a read of CCR.
void Sh2::_ccrChange()
{
	while(this->ccrPending != 0) this->_ccrLand();
}

// The oldest write that waits lands: CE, ID, OD, TW and the way take effect, and CP purges the whole cache: the valid
// bits and the LRU information go to 0 (8.4.6, p. 224), and the bit reads 0 again (p. 214).
void Sh2::_ccrLand()
{
	const uint8_t ccr = this->ccrQueue[0].value;
	for(uint32_t k = 1; k < this->ccrPending; k++) this->ccrQueue[k - 1] = this->ccrQueue[k];
	this->ccrPending--;
	this->cacheCcr = static_cast<uint8_t>(ccr & ~CCR_CP);
	this->cacheOn = (ccr & CCR_CE) != 0;
	if(ccr & CCR_CP)
	{
		for(uint32_t& t : this->cacheTags) t &= ~CACHE_TAG_VALID;
		this->cacheLru.fill(0);
		this->icLastLine = -1;
		this->internalRegs[CCR_OFF] &= static_cast<uint8_t>(~CCR_CP);
	}
}

// ---------- What a bus cycle reaches (#81) ----------
// The console (docs/decisions.md, #81: sdk/tests/sh2_exceptions 0.4.2 on a US Model 2, 30-11-2026) drops the
// address bits an access's size doesn't use: A0 for a word, A1-A0 for a longword on high work RAM's 32-bit bus,
// cache-through and cached alike. On low work RAM, in area 0 (A26-A25 = 00: CS0, the BIOS ROM, the SMPC, backup RAM
// and low work RAM, a 16-bit bus), a longword is two word cycles, the upper half at the address with A0 dropped and
// the lower at that address with A1 SET, not + 2: with A1 already set both reach the same word, so a write leaves
// the lower half (8485C3C4 of C1C2C3C4 at +6) and a read gives the word twice (86878687). An aligned longword is the
// same either way. The manual shows the aligned cycles alone (7.3, figures 7.2-7.4, p. 148) and leaves a misaligned
// one's data open (2.2.2, p. 18). Mednafen aligns both buses down, which low work RAM's +6 and +7 rows refute.
//? Only low work RAM was measured of area 0; the split is the bus state controller's per area, so the area takes
//? it. Not measured: the A-bus and B-bus (one 32-bit cycle here, which the SCU splits: a longword at the CD block's
//? CR4 reached the register A5-A2 pick, #82, which both rules give), the on-chip modules and the cache's arrays
//? (the address as given, as before #81), the DMAC's transfers (bus.readLong as given).
#define BSC_AREA_SHIFT		25	// A26-A25 pick the external space's area, CS0 to CS3
#define BSC_AREA_MASK		3u
#define BSC_AREA_16BIT		0u	// area 0, the 16-bit one on the Saturn

static inline bool busIs16(uint32_t addr) { return ((addr >> BSC_AREA_SHIFT) & BSC_AREA_MASK) == BSC_AREA_16BIT; }

// Behind the SCU, on the B-bus, a misaligned longword write is two word writes from the address with A0 dropped: the
// upper half there and the lower half at the next word, + 2, which with A1 set is the next longword's first word
// (cheviman/saturn-fullset#364: sdk/tests/sh2_write_error 0.1.0 on a US console with SAROO, folder "C-364 wrerr 904837a", 08-12-2026; sound
// RAM at 0x25A5A5A8 filled 80818283 84858687 88898A8B, C1C2C3C4 written at +1 gave 80818283 C1C2C3C4 88898A8B, at +2
// and at +3 80818283 8485C1C2 C3C48A8B). Not #81's rule for high work RAM (the longword at the address with A1-A0
// dropped) nor low work RAM's (both halves at the address with A0 dropped, A1 set). Why: the B-bus is 16 bits wide,
// and the SCU writes a longword on it as two words, its 32bit data going out in two halves (SCU User's Manual,
// the DSP's DMA command, p. 132), at the address it is given, which only drops what a word doesn't use.
// The B-bus is the SCU's Sound, VDP1 and VDP2 regions, 0x05A00000-0x05FBFFFF (SCU User's Manual, figure 1.3, p. 4;
// the SCU's registers at 0x05FE0000 are its own, not the B-bus).
//? Only sound RAM was measured; the split is the SCU's B-bus interface's, so the whole B-bus takes it. Not measured:
//? a misaligned read there (the longword with A1-A0 dropped, as before), the same write through the cache area with
//? the line loaded (_cacheWriteHit writes the line at the longword with A1-A0 dropped, as before), and the A-bus,
//? 16 bits too but where a longword at the CD block's CR4 reached the register A5-A2 pick (#82), which both rules give (#221).
#define BBUS_FIRST		0x05A00000u	// figure 1.3: Sound Region
#define BBUS_END		0x05FC0000u	// figure 1.3: the end of the VDP 2 Region
#define BBUS_ADDRESS_MASK	0x07FFFFFFu	// A26-A0: the cache and cache-through partitions reach the same space (table 7.3, p. 135)

static inline bool busIsB(uint32_t addr)
{
	const uint32_t a = addr & BBUS_ADDRESS_MASK;
	return a >= BBUS_FIRST && a < BBUS_END;
}

// What the bus answers to a read of the size, with no cache in the way.
uint32_t Sh2::_busRead(uint32_t addr, uint32_t size)
{
	if(size == 1) return this->bus.readByte(addr);
	if(size == 2) return this->bus.readWord(addr & ~1u);
	if((addr & 2) && busIs16(addr))
	{
		const uint32_t word = addr & ~1u;
		return (static_cast<uint32_t>(this->bus.readWord(word)) << 16) | this->bus.readWord(word);
	}
	return this->bus.readLong(addr & ~3u);
}

// What a write of the size puts on the bus, _busRead's mirror: a misaligned longword in a 16-bit area writes its two
// halves to the same word, the upper first, so the lower stays.
// On the B-bus a misaligned longword with A1 set writes its halves to two words, + 2 (busIsB, cheviman/saturn-fullset#364).
void Sh2::_busWrite(uint32_t addr, uint32_t value, uint32_t size)
{
	if(size == 1) this->bus.writeByte(addr, static_cast<uint8_t>(value));
	else if(size == 2) this->bus.writeWord(addr & ~1u, static_cast<uint16_t>(value));
	else if((addr & 2) && busIs16(addr))
	{
		const uint32_t word = addr & ~1u;
		this->bus.writeWord(word, static_cast<uint16_t>(value >> 16));
		this->bus.writeWord(word, static_cast<uint16_t>(value));
	}
	else if((addr & 2) && busIsB(addr))
	{
		// With A1 clear the two words are the longword at the address with A1-A0 dropped: the write is as before.
		const uint32_t word = addr & ~1u;
		this->bus.writeWord(word, static_cast<uint16_t>(value >> 16));
		this->bus.writeWord(word + 2, static_cast<uint16_t>(value));
	}
	else this->bus.writeLong(addr & ~3u, value);
}

// A data read after the on-chip modules: the partition decides (table 8.2, p. 216). The data array and the address
// array are the cache's own; the cache area with the cache on goes through it, but TAS.B's read never does (8.4.4,
// p. 221); the rest reaches the bus.
uint32_t Sh2::_memRead(uint32_t addr, uint32_t size)
{
	const uint32_t part = addr >> 29;
	if(part == PART_DATA_ARRAY) { this->cacheOwedThis = CACHE_CONTENTION_HUNDREDTHS; return this->_arrayRead(addr & CACHE_ARRAY_MASK, size); }
	if(part == PART_ADDRESS_ARRAY) { this->cacheOwedThis = CACHE_CONTENTION_HUNDREDTHS; return this->_addressArrayRead(addr, size); }
	if(part == PART_CACHE && this->cacheOn && !this->cacheThroughRead)
	{
		this->cacheOwedThis = CACHE_CONTENTION_HUNDREDTHS;
		return this->_cacheRead(addr, size);
	}
	this->_busWaitAdd(addr, size, false);
	return this->_busRead(addr, size);
}

// A data write after the on-chip modules: the data array, an associative purge, the address array, or the bus, and
// with the cache on a write to the cache area also writes a line that holds it (write-through, 8.4.2, p. 219). A
// write to the cache-through area writes no line, even one that holds the address (8.4.3, p. 220).
void Sh2::_memWrite(uint32_t addr, uint32_t value, uint32_t size)
{
	const uint32_t part = addr >> 29;
	if(part == PART_DATA_ARRAY) { this->cacheOwedThis = CACHE_CONTENTION_HUNDREDTHS; this->_arrayWrite(addr & CACHE_ARRAY_MASK, value, size); return; }
	if(part == PART_PURGE) { this->cacheOwedThis = CACHE_CONTENTION_HUNDREDTHS; this->_cachePurgeLine(addr); return; }
	if(part == PART_ADDRESS_ARRAY) { this->cacheOwedThis = CACHE_CONTENTION_HUNDREDTHS; this->_addressArrayWrite(addr, value, size); return; }
	// The 101 partition is reserved (table 7.3, p. 135: reserved areas must not be accessed, as that causes operating
	// errors). Before cheviman/saturn-fullset#364 the native took its A26-A0 and wrote there, so s9's 0xA5A5A5A9 reached sound RAM at 0x5A5A8.
	// The console doesn't (con-r5, 08-12-2026, folder "C-364 wrerr 904837a", sdk/tests/sh2_write_error 0.1.0): row 13
	// left sound RAM's 0x5A5A4-0x5A5AF as the fill, where row 12, the same code and timing through the cache-through
	// partition, showed both writes. So a write there reaches no memory here.
	//? Not sound RAM at 5A5A8 (con-r5, C-364, row 13 against row 12), nor two frames later, nor an aligned write's
	//? target in sound RAM or high work RAM, nor anything the scan read (sh2_write_error 0.2.0, rows 15-17). What the
	//? bus does with it, a read there (still A26-A0) and the write's bus time are not measured; nor is the 100
	//? partition (H'80000000-H'9FFFFFFF, reserved too), which still writes A26-A0 (#222).
	//ok, 08-12-2026 (cheviman/saturn-fullset#364)
	if(part == PART_RESERVED_101) return;
	// A write's memory access meets the fetch as a cached load's does, through the cache or past it (#75): see
	// _busWaitAdd, whose write figure has that cycle taken out.
	if(this->cacheOn && part <= PART_CACHE_THROUGH) this->cacheOwedThis = CACHE_CONTENTION_HUNDREDTHS;
	this->_busWaitAdd(addr, size, true);
	this->_busWrite(addr, value, size);
	if(part == PART_CACHE && this->cacheOn) this->_cacheWriteHit(addr, value, size);
}

// ---------- What the bus holds this CPU for (#23) ----------
// The console's figures (sdk/tests/bus_timing) and the model are in docs/decisions.md; the table by page is
// SystemBus::_buildWaits's. Everything here is in hundredths of a cycle.
//
// An access that reaches the bus: through the cache-through partition (001), or through the cacheable one (000)
// with the cache off. The other partitions are the chip's own (table 8.2, p. 216) and the callers resolve them
// before. With the cache on, a read of the cacheable partition goes through the cache (_cacheRead), which calls this
// only for a miss with OD set; a write goes to the bus all the same (write-through).
// A hit costs more than its state when its access meets a fetch in the cache, and a write too: readInstr charges it
// (#75).
//
// It first waits for the bus, the other SH-2's cycle on it included (_busGrant). The bus state
// controller provides a single-level write buffer (SH7604 manual 7.11.2, pp. 210-211): a write is done for the CPU once
// the buffer takes it, so it waits only for the buffer (writeBufFree), while any read operation must fully complete
// before proceeding, including any prior writes (busFree). A read then holds the CPU its figure; a write
// holds it less and keeps the external bus for its hold, from the later of its request and the end of the write
// before.
// When the buffer is free again, and where the refresh goes, is by area. SDRAM (high work RAM, BusWaits::sdram): free
// as the external bus starts the write in it, a refresh due by then first (_refreshed), its holds without the
// refresh's share. On the console that is what keeps stores with a NOP or two after each at the bus's pace across a
// loop's branch (cache_timing's CACHED_S1 and S2, #125). Anywhere else: free as the write ends, the refresh inside the
// hold as it is inside the reads' figures. With SDRAM's rule there, a memcpy into VDP2 VRAM with the display off costs
// 6.08 cycles a longword against the console's 6.22 (sdk/tests/compress's control, 29-11-2026, #76); with this one,
// 6.23. Freed at the write's end but with #125's holds and refresh, bus_timing's VDP2 VRAM and colour RAM stores in a
// row and its spaced sound RAM store miss the console by 1.9 to 3.9%.
//? Why SDRAM differs is not in the manual; what is known is that its write's last two cycles are the SDRAM's own
//? (Trwl and Tap, figure 7.18). Spaced stores outside SDRAM have no console figure with one or two NOPs between.
// A chip that grants its accesses by slots (VDP2 VRAM, #76) adds what it holds the access for, by the beam
// (Bus::slotWait): a read waits for it, a write only when the chip's buffer is full.
//? The other SH-2 is not made to wait for that time: the pair against a VDP2 VRAM access with the display on is not
//? measured, and against one with the display off the model already holds the bus too long (#78).
void Sh2::_busWaitAdd(uint32_t addr, uint32_t size, bool write)
{
	const BusWaits* w = this->bus.waits;
	const uint32_t part = addr >> 29;
	if(!w || part > PART_CACHE_THROUGH) return;
	const BusWaits& e = w[(addr & 0x07FFFFFF) >> 16];
	const uint32_t i = size >> 1;
	const int64_t now = this->cycles * 100 + this->busWait;
	// A read waits until every write has ended on the external bus (the CPU stalls until the
	// operation ends, 7.11.2, p. 211); a write only until the write buffer is free.
	const int64_t ready = write ? this->writeBufFree : this->busFree;
	const uint32_t stall = (ready > now) ? static_cast<uint32_t>(ready - now) : 0;
	uint32_t wait = stall;
	// now on the system clock, which the two SH-2 share.
	const int64_t base = this->busClock * 100;
	if(write)
	{
		// The write figure is the spaced write's (bus_timing), whose store meets the fetch three instructions on:
		// with the cache on, readInstr charges that cycle when the fetch is there, so the write keeps the rest (#75;
		// cache_timing's store with three NOPs after each, which meets it too, costs the console 2.10 and bus_timing's
		// spaced write 2.00).
		//? With the cache off the fetch goes to the bus and the figure is kept whole: not measured.
		const uint32_t own = (this->cacheOn && e.write[i] > CACHE_CONTENTION_HUNDREDTHS)
			? e.write[i] - CACHE_CONTENTION_HUNDREDTHS : e.write[i];
		this->busWait += wait + own;
		// The write is in the buffer. The external bus takes it as the write before it ends and keeps it its hold. A
		// chip that grants its accesses by slots holds the external cycle, so the buffer with it.
		int64_t start = std::max(now + wait, this->busFree);
		if(e.sdram) start = this->_refreshed(start);
		if(e.slots) start += this->bus.slotWait(addr, size, true, start + this->busClock * 100);
		if(this->slave) start = this->_busSlave(start + base, e.hold[i]) - base;
		if(this->busRecords) this->_busRecord(start + base, e.hold[i], now + base, e.sdram ? BUS_WRITE_SDRAM : BUS_WRITE);
		this->busFree = start + e.hold[i];
		this->writeBufFree = e.sdram ? start : this->busFree;
	}
	else
	{
		if(e.slots) wait += this->bus.slotWait(addr, size, false, now + this->busClock * 100 + wait);
		// The access has the bus for its figure and its state.
		if(this->slave)
		{
			const int64_t want = now + base + wait + this->busArbitration;
			wait += static_cast<uint32_t>(this->_busSlave(want, e.read[i] + 100) - want);
		}
		if(this->busRecords) this->_busRecord(now + base + wait, e.read[i] + 100, now + base, BUS_READ);
		this->busWait += wait + e.read[i] + this->busArbitration;
	}
}

// An instruction fetch that reaches the bus (the cache off, or outside its partition): its own cost, as a read's
// wait. fill: false for a fetch, true for a cache miss's line fill, an instruction's or a load's: the line comes with
// the same four longword reads (_cacheFill), so both cost the area's fill, measured on loads (#23, #189).
//? With the cache off, measured from high work RAM only (the NOPs): the table charges no other area's fetch.
//? The fill has the bus from its grant to its end (the manual's 7.10: no release inside a line fill).
void Sh2::_busFetchAdd(uint32_t addr, bool fill)
{
	const BusWaits* w = this->bus.waits;
	if(!w) return;
	const BusWaits& e = w[(addr & 0x07FFFFFF) >> 16];
	const uint32_t cost = fill ? e.fill : e.fetch;
	if(cost == 0) return;
	// The slave's bus request on a fetch (#124). //? A line fill on the slave is not measured: charged as the master's.
	const uint32_t request = fill ? 0 : this->busFetchArbitration;
	const int64_t now = this->cycles * 100 + this->busWait;
	const uint32_t stall = (this->busFree > now) ? static_cast<uint32_t>(this->busFree - now) : 0;
	const int64_t base = this->busClock * 100;
	uint32_t wait = stall;
	if(this->slave)
	{
		const int64_t want = now + base + wait + request;
		wait += static_cast<uint32_t>(this->_busSlave(want, cost + 100) - want);
	}
	if(this->busRecords) this->_busRecord(now + base + wait, cost + 100, now + base, BUS_READ);
	this->busWait += wait + cost + request;
}

// The master's cycle on the bus. One asked for while the slave had it is the next (_busGrant), though the slave's turn
// was over before the master asked (#378): without it a slave writing in a row took two writes to each of the master's
// reads, 16.76 cycles a read for the 13.3 of a read and a write with its hand-back. A write before it that left idle
// bus behind it is what a push can be taken up by: after a read or a fetch the CPU had stalled, and all it does later
// moves with it.
void Sh2::_busRecord(int64_t start, uint32_t hold, int64_t request, BusBuffer buffer)
{
	uint32_t absorb = 0;
	if(!this->busHolds.empty() && this->busHolds.back().buffer != BUS_READ && request > this->busHolds.back().end)
		absorb = static_cast<uint32_t>(request - this->busHolds.back().end);
	this->busHolds.push_back({ start, start + hold, absorb, static_cast<uint16_t>(buffer),
		static_cast<uint16_t>(request < this->busTaken && start >= this->busTaken) });
}

// The slave is past the master's cycle at busCursor: on to the next one. The idle bus before that one takes up what
// moved the bus and not the CPU: a CPU that stalled asks for its next cycle as much later.
void Sh2::_busPass()
{
	std::vector<BusHold>& h = this->busOther->busHolds;
	BusHold& e = h[this->busCursor++];
	e.start += this->busPush;
	e.end += this->busPush;
	if(e.buffer == BUS_READ) this->busStall = this->busPush;
	if(this->busCursor == h.size()) return;
	const int64_t left = std::max<int64_t>(this->busStall, this->busPush - h[this->busCursor].absorb);
	h[this->busCursor].absorb -= static_cast<uint32_t>(this->busPush - left);
	this->busPush = left;
}

// The slave wants the bus at `want` for `hold`: when it gets it. A master's cycle running then ends first; one that
// would start before the slave lets go starts when it does.
int64_t Sh2::_busGrant(int64_t want, uint32_t hold)
{
	std::vector<BusHold>& h = this->busOther->busHolds;
	while(this->busCursor < h.size() && h[this->busCursor].end + this->busPush <= want) this->_busPass();
	// The master's cycle goes first when it is running, or when it waited out the slave's last one: a slave releases
	// the bus as each access ends (7.10, p. 201), however soon it wants it again.
	if(this->busCursor < h.size() && (h[this->busCursor].owed || h[this->busCursor].start + this->busPush < want))
	{
		want = std::max(want, h[this->busCursor].end + this->busPush);
		this->_busPass();
	}
	this->busDone = want + hold + SH2_BUS_HAND_BACK;
	if(this->busCursor < h.size() && h[this->busCursor].start + this->busPush < this->busDone)
	{
		this->busPush = this->busDone - h[this->busCursor].start;
		h[this->busCursor].owed = 1;
	}
	return want;
}

// A slave's access. Outside its own segment it runs ahead of the master, in the doorbell's burst
// (cheviman/saturn-fullset#688): it takes the bus as asked and is kept, for the master's cycles of that time to wait
// for it once they are recorded.
int64_t Sh2::_busSlave(int64_t want, uint32_t hold)
{
	if(this->busOther) return this->_busGrant(want, hold);
	if(this->busRan.size() < BUS_HOLDS_MOST) this->busRan.push_back({ want, want + hold, 0, 0, 0 });
	return want;
}

// Called by the scheduler around each CPU's turn (#378). other: the master's turn takes the slave that runs after it,
// the slave's takes the master; nullptr when this CPU is alone.
//? Against a B-bus access (VDP2 VRAM with the display off) the console differs from the model by 11% (#78): the
//? master is held off the bus for the slave's whole figure, and when the C-bus is let go inside it is not measured.
void Sh2::busSegmentBegin(Sh2* other, int64_t clock)
{
	this->busClock = clock - this->cycles;
	if(!this->slave)
	{
		this->busRecords = other != nullptr;
		if(!other) this->busHolds.clear();
		return;
	}
	this->busOther = other;
	if(!other) return;
	this->busCursor = 0;
	this->busPush = 0;
	this->busStall = 0;
	this->busDone = 0;
	// The accesses it made ahead of the master, while the master has a cycle recorded for them to meet. Past the last
	// one, those over by where the master stands meet none, and the rest wait for the cycles of its next segment, which
	// come after what these pushed it.
	const int64_t master = (other->cycles + other->busClock) * 100 + other->busWait;
	size_t ran = this->busRanDone;
	for(; ran < this->busRan.size(); ran++)
	{
		const BusHold& a = this->busRan[ran];
		if(this->busCursor < other->busHolds.size()) this->_busGrant(a.start, static_cast<uint32_t>(a.end - a.start));
		else if(a.end + SH2_BUS_HAND_BACK > master) break;
	}
	// A master that walks the doorbell's addresses keeps the slave far ahead, tens of thousands of accesses waiting
	// (tests/machine/exception_storm): dropping them from the front each segment cost 70 ms a frame.
	if(ran * 2 >= this->busRan.size())
	{
		this->busRan.erase(this->busRan.begin(), this->busRan.begin() + static_cast<ptrdiff_t>(ran));
		ran = 0;
	}
	this->busRanDone = ran;
}

void Sh2::busSegmentEnd()
{
	this->busRecords = false;
	if(!this->busOther) return;
	Sh2& m = *this->busOther;
	// The master's cycles over by where the slave stands are done with; what it has not reached stays for its next
	// turn, at its pushed times.
	const int64_t at = (this->cycles + this->busClock) * 100 + this->busWait;
	while(this->busCursor < m.busHolds.size() && m.busHolds[this->busCursor].end + this->busPush <= at) this->_busPass();
	const size_t reached = this->busCursor;
	while(this->busCursor < m.busHolds.size()) this->_busPass();
	// A write it left in the buffer went out as late as it was pushed: what comes next finds the buffer and the bus
	// free that much later (7.11.2, p. 211).
	if(!m.busHolds.empty() && m.busHolds.back().buffer != BUS_READ)
	{
		const BusHold& w = m.busHolds.back();
		m.busFree = std::max(m.busFree, w.end - m.busClock * 100);
		m.writeBufFree = std::max(m.writeBufFree, (w.buffer == BUS_WRITE_SDRAM ? w.start : w.end) - m.busClock * 100);
	}
	m.busHolds.erase(m.busHolds.begin(), m.busHolds.begin() + static_cast<ptrdiff_t>(reached));
	// The master waited as long as its last read or fetch was pushed, and the bus is the slave's until it lets go.
	m.busWait += static_cast<uint32_t>(this->busStall);
	if(this->busDone)
	{
		m.busFree = std::max(m.busFree, this->busDone - m.busClock * 100);
		m.busTaken = this->busDone;
	}
	this->busOther = nullptr;
}

// Each access first checks table 4.6 (p. 71, accessErrs): the error waits for the instruction's end
// (_addressError) and the access goes on. Writes to the synchronous DRAM mode space never err (note 1).
//ok, 22-11-2026 (#16)
void (*Sh2::accessHook)(Sh2& c, uint32_t addr, uint32_t size, bool write, uint32_t value) = nullptr;
void (*Sh2::illegalHook)(Sh2& c, uint16_t op, uint32_t address, uint32_t vector) = nullptr;
void (*Sh2::addressErrorHook)(Sh2& c, uint32_t address, uint32_t size) = nullptr;
void (*Sh2::watchdogHook)(Sh2& c) = nullptr;
Sh2Counters* Sh2::counters[2] = { nullptr, nullptr };

uint8_t Sh2::readByte(uint32_t addr)  { if(accessHook) accessHook(*this, addr, 1, false, 0); if(this->aeNext) this->_aeNextAccess(); if(this->ubc.data && this->ubc.mayMatch(addr)) return static_cast<uint8_t>(this->_ubcRead(addr, 1)); if(accessErrs(addr, 1)) this->_addressError(addr, 1, "byte read", this->_aeLate(addr, 1, false)); if(this->isInternalReg(addr)){ if(this->_isInternalCounter(addr)) this->readInternalReg = true; return this->readInternal(addr, 1) & 0xFF; }   return static_cast<uint8_t>(this->_memRead(addr, 1)); }
uint16_t Sh2::readWord(uint32_t addr)  { if(accessHook) accessHook(*this, addr, 2, false, 0); if(this->aeNext) this->_aeNextAccess(); if(this->ubc.data && this->ubc.mayMatch(addr)) return static_cast<uint16_t>(this->_ubcRead(addr, 2)); if(accessErrs(addr, 2)) this->_addressError(addr, 2, "word read", this->_aeLate(addr, 2, false)); if(this->isInternalReg(addr)){ if(this->_isInternalCounter(addr)) this->readInternalReg = true; return this->readInternal(addr, 2) & 0xFFFF; } return static_cast<uint16_t>(this->_memRead(addr, 2)); }
uint32_t Sh2::readLong(uint32_t addr)  { if(accessHook) accessHook(*this, addr, 4, false, 0); if(this->aeNext) this->_aeNextAccess(); if(this->ubc.data && this->ubc.mayMatch(addr)) return this->_ubcRead(addr, 4); if(accessErrs(addr, 4)) this->_addressError(addr, 4, "longword read", this->_aeLate(addr, 4, false)); if(this->isInternalReg(addr)){ if(this->_isInternalCounter(addr)) this->readInternalReg = true; return this->readInternal(addr, 4); }    return this->_memRead(addr, 4); }

// this.writeOnWrap marks that the loop pass touched memory: if it wrote, it is NOT
// an idle loop (it moves state forward outside the registers), so it is not skipped.
// Writes from THIS CPU write a line of its cache that holds the address (_memWrite), and those to the purge area
// clear the mirrored line. Those from the OTHER CPU and from the DMA reach no line: that non-coherence is what
// saves the SF Alpha's slave (see the constructor).
void Sh2::writeByte(uint32_t addr, uint32_t value) { if(accessHook) accessHook(*this, addr, 1, true, value); if(this->aeNext) this->_aeNextAccess(); if(this->ubc.data && this->ubc.mayMatch(addr)) this->_ubcCycle(addr, 1, true, false, false, value & 0xFF); if(accessErrs(addr, 1) && !isSdramMode(addr)) this->_addressError(addr, 1, "byte write", this->_aeLate(addr, 1, true)); this->writeOnWrap = true; if(this->isInternalReg(addr)) this->writeInternal(addr, value, 1); else this->_memWrite(addr, value & 0xFF, 1); }
void Sh2::writeWord(uint32_t addr, uint32_t value) { if(accessHook) accessHook(*this, addr, 2, true, value); if(this->aeNext) this->_aeNextAccess(); if(this->ubc.data && this->ubc.mayMatch(addr)) this->_ubcCycle(addr, 2, true, false, false, value & 0xFFFF); if(accessErrs(addr, 2) && !isSdramMode(addr)) this->_addressError(addr, 2, "word write", this->_aeLate(addr, 2, true)); this->writeOnWrap = true; if(this->isInternalReg(addr)) this->writeInternal(addr, value, 2); else this->_memWrite(addr, value & 0xFFFF, 2); }
void Sh2::writeLong(uint32_t addr, uint32_t value) { if(accessHook) accessHook(*this, addr, 4, true, value); if(this->aeNext) this->_aeNextAccess(); if(this->ubc.data && this->ubc.mayMatch(addr)) this->_ubcCycle(addr, 4, true, false, false, value); if(accessErrs(addr, 4) && !isSdramMode(addr)) this->_addressError(addr, 4, "longword write", this->_aeLate(addr, 4, true)); this->writeOnWrap = true; if(this->isInternalReg(addr)) this->writeInternal(addr, value, 4); else this->_memWrite(addr, value, 4); }

// The SCI's registers (offsets from H'FFFFFE00) and the bits the transmitter uses: SH7604 hardware
// manual, section 13.2, table 13.2 (p. 335) for the addresses, 13.2.5 SMR (p. 336), 13.2.6 SCR
// (p. 339) and 13.2.7 SSR (p. 342) for the bits.
#define SCI_SMR		0x00	// serial mode register
#define SCI_SCR		0x02	// serial control register
#define SCI_TDR		0x03	// transmit data register
#define SCI_SSR		0x04	// serial status register
#define SCI_RDR		0x05	// receive data register, read only
#define SMR_CA		0x80	// C/A: 1 = clocked synchronous mode
#define SMR_CHR		0x40	// CHR: 1 = 7-bit data in asynchronous mode
#define SCR_TIE		0x80	// TIE: the transmit-data-empty interrupt (TXI) enabled
#define SCR_TE		0x20	// TE: transmitter enabled
#define SCR_TEIE	0x04	// TEIE: the transmit-end interrupt (TEI) enabled
#define SCR_RE		0x10	// RE: receiver enabled
#define SCR_MPIE	0x08	// MPIE: characters with a multiprocessor bit of 0 are passed over (13.3.3)
#define SCR_CKE1	0x02	// CKE1: the clock comes in on SCK (table 13.10)
#define SMR_PE		0x20	// parity on
#define SMR_OE		0x10	// odd parity in place of even
#define SMR_STOP	0x08	// two stop bits
#define SMR_MP		0x04	// multiprocessor format (table 13.11)
#define SMR_CKS		0x03
#define SSR_ORER	0x20
#define SSR_FER		0x10
#define SSR_PER		0x08
#define SSR_MPB		0x02	// the multiprocessor bit received, read only
#define SSR_TDRE	0x80	// TDRE: TDR holds no valid data
#define SSR_TEND	0x04	// TEND: the transmission ended
#define SSR_MPBT	0x01	// MPBT: the multiprocessor bit to send, read/write
#define SSR_RDRF	0x40	// RDRF: RDR holds received data
#define SSR_ERRORS	0x38	// ORER, FER and PER: the receive errors, whose interrupt is ERI (13.4, p. 380)
#define SCR_RIE		0x40	// RIE: the receive interrupts (RXI and ERI) enabled (13.2.6, p. 339)
// TDRE, RDRF, ORER, FER and PER: per the manual (13.2.7, p. 342; TDRE's own, p. 343; #140), each of these
// flags can be reset to 0 only after it has been read once following its transition to 1. TEND and MPB are read only.
#define SSR_FLAGS	0xF8
#define SCI_ASKS_TXI	0x01	// _sciAsks's bits
#define SCI_ASKS_TEI	0x02

// ---------- On-chip peripherals: read ----------
// The DIVU registers are mirrored at 0x100-0x11C and 0x120-0x13C, hence
// the & ~0x20 to normalize the offset.
// THE SCI CHARACTER TIME. It is resolved ON THE READ of SSR and not with a tick per
// instruction: the transmitter state is only observable through that register, so
// as long as nobody asks it costs nothing — the same criterion CA and the SCSP's MIDI
// flags already use, and the one that avoids the fat the timers had before 24-07.
//
// The model comes entirely from the chip's specified SCI behavior, not from an emulator:
//  - TSR: the SCI moves transmit data held in TDR into TSR, then shifts that data
//    serially out of the TxD pin. Once a single data byte has gone, the SCI itself
//    fetches the following transmit byte out of TDR into TSR and starts sending again. If the
//    TDRE bit inside SSR holds 1, though, the SCI will not move the TDR contents into TSR
//  - TDRE: the flag becomes 1 on chip reset, whenever the TE bit in SCR gets
//    cleared to 0, or when the TDR contents are loaded into TSR.
// In other words: TDRE is released by the TRANSFER TO TSR, and that transfer can only happen when TSR
// has finished shifting out the previous character. That is what sets the pace of the burst.
//ok, 29-07-2026
//
// THE NEXT CHARACTER STARTS WHERE THE LAST ONE ENDED, not where somebody looked (#31). The SCI checks
// TDRE when it outputs the stop bit; with TDRE at 0 it loads TDR into TSR, outputs the stop bit and
// begins the next frame (SH7604 manual, 13.3.2, "Transmitting Serial Data", step 3, p. 359). sh2.js
// loads it at the SSR read that notices the end, so the gap between two characters was the program's
// polling and the idle skip's, and no byte landed on the cycle the bit-rate formula gives. Here the
// load is dated at the old tsrUntil, so the state this leaves depends only on `cycles`: it can be
// called at any moment after the end (an SSR read, a write to the SCI, a step, runDry) and it gives the
// same result. Not between frames: its interrupts' place in the queue is the step's, after the timers'
// (sciFlush, #144). A loop because by then up to two characters may have ended:
// TSR's and the one waiting in TDR. This departs from htmlsaturn, which stays as it is (docs/decisions.md).
//? TEND and the load are dated at the end of the last stop bit, not at its start, where the manual's
//? step 3 and figure 13.6 put the check: a program that clears TDRE during the stop bit gets its
//? character one character later than the chip would send it. No measurement decides it yet.
//ok, 22-11-2026
// The on-chip modules' interrupt requests (#94). Per 7.2.7, p. 148, the CMF bit in RTSCR staying set
// keeps the request asserted; the other modules' flags behave the same way: each request is a line,
// held while its flag and its enable bit are both 1, dropped when either is cleared, by the program or by the
// module. So a handler that returns (RTE lowers the mask) with the flag still 1 is interrupted again, and a flag
// cleared before the CPU takes the request withdraws it. The queue keeps one entry per line that holds, with the
// level and vector the interrupt controller gives it now; step() takes the highest level above the mask, and
// within a level the default priority of table 5.4 (pp. 87-88), IrqSource's order: within IPRA's DMAC unit
// channel 0 before 1 and in its WDT unit the WDT's ITI before the BSC's CMI (5.3.1, p. 89); the SCI's ERI, RXI,
// TXI, TEI; the FRT's ICI, OCI, OVI. An entry the CPU takes stays while its line holds.
// Called after every change of a flag, an enable bit, a level or a vector: the modules raising their flags, the
// program's writes to their registers and to the interrupt controller's.
//? A line at level 0 is never accepted ("a reset assigns priority level 0", 5.2.5, p. 86, and IMASK is never
//? below 0), so it is not queued.
//? The ITI line is OVF alone: the WDT has no enable bit, OVF "is not set in watchdog timer mode" (12.2.2, p. 322),
//? and whether WT/IT set to 1 with OVF still 1 withdraws ITI is not said.
void Sh2::_onchipLines()
{
	const auto& b = this->internalRegs;
	const uint8_t tier = b[FRT_TIER], ftcsr = b[FTCSR_OFF], scr = b[SCI_SCR], ssr = b[SCI_SSR];
	const uint8_t rtcsr = b[RTCSR_BYTE];
	const int32_t divuLevel = (b[INTC_IPRA_HIGH] >> 4) & LEVEL_MASK, dmacLevel = b[INTC_IPRA_HIGH] & LEVEL_MASK;
	const int32_t wdtLevel = (b[INTC_IPRA_LOW] >> 4) & LEVEL_MASK;
	const int32_t sciLevel = (b[INTC_IPRB] >> 4) & LEVEL_MASK, frtLevel = b[INTC_IPRB] & LEVEL_MASK;
	const uint32_t chcrEnd = CHCR_TE | CHCR_IE;
	struct Line
	{
		bool on;
		int32_t level;
		int32_t vector;
	};
	// By IrqSource, from IRQ_DIVU on.
	const Line lines[IRQ_SOURCES - IRQ_DIVU] = {
		{ (this->divu.dvcr & DVCR_OVF) && (this->divu.dvcr & DVCR_OVFIE), divuLevel, static_cast<int32_t>(this->divu.vcrdiv & VECTOR_MASK) },
		{ (this->dmac.chcr[0] & chcrEnd) == chcrEnd, dmacLevel, static_cast<int32_t>(this->dmac.vcrdma[0] & VECTOR_MASK) },
		{ (this->dmac.chcr[1] & chcrEnd) == chcrEnd, dmacLevel, static_cast<int32_t>(this->dmac.vcrdma[1] & VECTOR_MASK) },
		{ (b[WDT_WTCSR] & WTCSR_OVF) != 0, wdtLevel, b[INTC_VCRWDT_WITV] & VECTOR_MASK },
		{ (rtcsr & RTCSR_CMF) && (rtcsr & RTCSR_CMIE), wdtLevel, b[INTC_VCRWDT_BCMV] & VECTOR_MASK },
		{ (scr & SCR_RIE) && (ssr & SSR_ERRORS), sciLevel, b[INTC_VCRA_SERV] & VECTOR_MASK },
		{ (scr & SCR_RIE) && (ssr & SSR_RDRF), sciLevel, b[INTC_VCRA_SRXV] & VECTOR_MASK },
		{ (scr & SCR_TIE) && (ssr & SSR_TDRE), sciLevel, b[INTC_VCRB_TXI] & VECTOR_MASK },
		{ (scr & SCR_TEIE) && (ssr & SSR_TEND), sciLevel, b[INTC_VCRB_TEI] & VECTOR_MASK },
		{ (tier & ftcsr & FRT_ICF) != 0, frtLevel, b[INTC_VCRC_FICV] & VECTOR_MASK },
		{ (tier & ftcsr & FRT_OCF) != 0, frtLevel, b[INTC_VCRC_FOCV] & VECTOR_MASK },
		{ (tier & ftcsr & FRT_OVF) != 0, frtLevel, b[INTC_VCRD_FOVV] & VECTOR_MASK },
	};
	auto& q = this->irqPending;
	q.erase(std::remove_if(q.begin(), q.end(), [](const Irq& e) { return e.source >= IRQ_DIVU; }), q.end());
	for(int32_t i = 0; i < IRQ_SOURCES - IRQ_DIVU; i++)
		if(lines[i].on && lines[i].level > 0) q.push_back({ lines[i].level, lines[i].vector, IRQ_DIVU + i });
	this->_irqMaxRecalc();
}

void Sh2::_sciPutToDay()
{
	Sci& s = this->sci;
	uint8_t* b = this->internalRegs.data();
	// The transmitter's events and the receiver's in the order of their cycles; each one that isn't pending is 0.
	while(true)
	{
		const bool tx = s.tsrUntil != 0 && this->cycles >= s.tsrUntil;   // 0: transmitter stopped; future: still going out
		const bool rx = s.rxDue != 0 && this->cycles >= s.rxDue;
		if(rx && (!tx || s.rxDue < s.tsrUntil)) { this->_sciReceive(); continue; }
		if(!tx) break;
		const int64_t end = s.tsrUntil;
		s.tsrUntil = 0;                           // TSR became free
		// The character left TxD whole: it goes out, unless sciFlush gave it already.
		if(this->sciFlushed != 0) this->sciFlushed--;
		else if(this->sciOut) this->sciOut(*this, end, s.tsr);
		// With TDRE at 0 there is valid data waiting in TDR: it is loaded and the next one starts.
		// With TDRE at 1 there is nothing to send, and only then is TEND raised.
		if(!(b[SCI_SSR] & SSR_TDRE) && this->_sciMaySend()) this->_sciLoadTsr(end);
		else
		{
			const uint32_t before = this->_sciAsks();
			b[SCI_SSR] |= SSR_TEND;               // TEND: the transmission finished
			this->_sciLines(before);
		}
		this->_dmaSci();                              // TDR freed by the load asks the DMAC (#352)
	}
	this->_sciDueRecalc();
}

void Sh2::_sciDueRecalc()
{
	const Sci& s = this->sci;
	const int64_t tx = s.tsrUntil != 0 ? s.tsrUntil : INT64_MAX;
	const int64_t rx = s.rxDue != 0 ? s.rxDue : INT64_MAX;
	this->sciDue = std::min(tx, rx);
}

// Whether TSR may take TDR: TE, and in clocked synchronous mode no receive error flag standing (13.5, "Receive Error
// Flags and Transmitter Operation", p. 381).
bool Sh2::_sciMaySend() const
{
	const uint8_t* b = this->internalRegs.data();
	if(!(b[SCI_SCR] & SCR_TE)) return false;
	return !((b[SCI_SMR] & SMR_CA) && (b[SCI_SSR] & SSR_ERRORS));
}

// SMR's format (13.2.5) with BRR's and CKS's bit time (_sciRecalc's formula). With MP the parity settings are
// ignored (13.3.3, "Communication Formats", p. 365); in clocked mode the data are eight bits with nothing else.
SciFormat Sh2::sciFormat() const
{
	const uint8_t* b = this->internalRegs.data();
	const uint8_t smr = b[SCI_SMR];
	SciFormat f;
	f.clocked = (smr & SMR_CA) != 0;
	f.bit = static_cast<int64_t>(f.clocked ? 16 : 128) * (1 << (2 * (smr & SMR_CKS))) * (b[0x01] + 1);
	if(f.clocked) return f;
	f.data = (smr & SMR_CHR) ? 7 : 8;
	f.multi = (smr & SMR_MP) != 0;
	if(!f.multi && (smr & SMR_PE)) f.parity = (smr & SMR_OE) ? SciFormat::ODD : SciFormat::EVEN;
	f.stop = (smr & SMR_STOP) ? 2 : 1;
	return f;
}

// THE RECEIVER (#348; SH7604 hardware manual 13.3.2 and 13.5). It waits for the line to fall from mark to the start
// bit, then reads each bit in the middle of its own bit time, on the rising edge of the eighth of the sixteen base
// clock pulses (figure 13.21, p. 382), and at the sample of the first stop bit it checks and moves RSR to RDR. It is
// resolved as the transmitter is, by the cycle: rxDue is that sample's, found ahead on the line.
//? The edge is taken where the line falls, not on the 16x base clock: up to a sixteenth of a bit early.
//? The manual says nothing of a start bit that reads 1 at its middle (a glitch, or a slower sender): it is taken
//? as a start bit whatever it reads.
//? In clocked mode each character on the line carries its own clock pulses, and the receiver reads each bit at its
//? rising edge, mid bit (figure 13.14, p. 372); with the internal clock the bit time is the receiver's own. Who
//? starts the internal clock of a receive-only SCI, and the clock it puts out on SCK, are not modeled.
//? With the external clock in asynchronous mode (CKE1) the bit time is the sender's: the clock is its own.
void Sh2::_sciRxSchedule(int64_t from)
{
	Sci& s = this->sci;
	const uint8_t* b = this->internalRegs.data();
	s.rxStart = 0;
	s.rxDue = 0;
	// "Serial receiving cannot continue while ORER [FER, PER] is set to 1" (13.2.7, pp. 343-344).
	if(this->sciIn == nullptr || !(b[SCI_SCR] & SCR_RE) || (b[SCI_SSR] & SSR_ERRORS)) return;
	const SciFormat own = this->sciFormat();
	const bool external = (b[SCI_SCR] & SCR_CKE1) != 0;
	int64_t after = from;
	SciChar c;
	while(this->sciIn->next(after, own, c))
	{
		int64_t edge = -1;
		if(own.clocked)
		{
			if(c.start >= from) edge = c.start;   // joined half way, a character is not received
		}
		else
		{
			// The line's falls in this character: its start, and each 1 followed by a 0.
			bool high = true;
			for(int k = 0; k < c.count && edge < 0; k++)
			{
				const bool level = (c.bits >> k) & 1;
				const int64_t at = c.start + k * c.bit;
				if(high && !level && at >= from) edge = at;
				high = level;
			}
		}
		if(edge >= 0)
		{
			const int64_t bit = external ? c.bit : own.bit;
			s.rxStart = edge;
			s.rxDue = edge + (own.checked() - 1) * bit + bit / 2;
			return;
		}
		after = c.end();
	}
}

// The character whose last sample is at rxDue, as RSR holds it and what SSR makes of it. Changes nothing.
Sh2::SciReceived Sh2::_sciSample() const
{
	const uint8_t* b = this->internalRegs.data();
	const SciFormat own = this->sciFormat();
	const int n = own.checked();
	// The bit time the schedule took, an odd one (a sender's, by the external clock) included.
	const int64_t bit = ((this->sci.rxDue - this->sci.rxStart) * 2 + 2 * n - 2) / (2 * n - 1);
	uint32_t samples = 0;
	int64_t after = this->sci.rxStart;
	SciChar c;
	bool have = this->sciIn != nullptr && this->sciIn->next(after, own, c);
	for(int k = 0; k < n; k++)
	{
		const int64_t at = this->sci.rxStart + k * bit + bit / 2;
		while(have && c.end() <= at) { after = c.end(); have = this->sciIn->next(after, own, c); }
		if(!have || c.level(at)) samples |= 1u << k;
	}

	SciReceived r;
	r.rdr = b[SCI_RDR];
	r.ssr = b[SCI_SSR];
	r.scr = b[SCI_SCR];
	if(this->sciIn == nullptr) return r;   // the line was taken away (a state loaded with nothing connected)
	uint8_t data;
	bool fer = false, per = false;
	if(own.clocked) data = static_cast<uint8_t>(samples);
	else
	{
		data = static_cast<uint8_t>((samples >> 1) & (own.data == 7 ? 0x7F : 0xFF));
		const bool ninth = (samples >> (1 + own.data)) & 1;
		fer = !((samples >> (n - 1)) & 1);
		if(own.multi)
		{
			// MPIE: until a character with the multiprocessor bit comes, nothing is moved to RDR and no error or
			// flag is taken; that one clears MPIE and is received as any other (13.2.6, pp. 340-341).
			if((r.scr & SCR_MPIE) && !ninth) return r;
			r.scr &= static_cast<uint8_t>(~SCR_MPIE);
			r.ssr = static_cast<uint8_t>((r.ssr & ~SSR_MPB) | (ninth ? SSR_MPB : 0));
		}
		else if(own.parity != SciFormat::NONE)
		{
			unsigned ones = ninth ? 1 : 0;
			for(int i = 0; i < own.data; i++) ones += (data >> i) & 1;
			per = (ones & 1) != (own.parity == SciFormat::ODD ? 1u : 0u);
		}
	}
	// Table 13.14 (p. 381): with RDRF still set the character is lost, its framing and parity errors flagged too;
	// else it goes to RDR, and RDRF is set only with no error.
	//? A 7-bit character is put in RDR with its bit 7 at 0: the manual doesn't say what that bit reads.
	const bool overrun = (r.ssr & SSR_RDRF) != 0;
	if(fer) r.ssr |= SSR_FER;
	if(per) r.ssr |= SSR_PER;
	if(overrun) r.ssr |= SSR_ORER;
	else
	{
		r.rdr = data;
		if(!fer && !per) r.ssr |= SSR_RDRF;
	}
	return r;
}

void Sh2::_sciReceive()
{
	uint8_t* b = this->internalRegs.data();
	const int64_t at = this->sci.rxDue;
	const SciReceived r = this->_sciSample();
	b[SCI_RDR] = r.rdr;
	b[SCI_SCR] = r.scr;
	// The flags that go up have not been read as 1 yet (#140).
	this->_ssrSet(static_cast<uint8_t>(r.ssr & ~b[SCI_SSR] & SSR_FLAGS));
	b[SCI_SSR] = r.ssr;
	this->_sciRxSchedule(at);
	this->_dmaSci();        // RXI as the DMAC's request (#352), before the CPU's line is looked at
	this->_onchipLines();   // RXI and ERI
	// A CPU in a proven idle loop, polling SSR, must run it again.
	this->idle = false;
}

void Sh2::sciRxRefresh()
{
	// Nothing else is brought up to date: the transmitter's end is the step's to take (#144).
	// A character under way is kept; one only found ahead is looked for again, with what the line holds now.
	if(this->sci.rxDue == 0 || this->sci.rxStart > this->cycles) this->_sciRxSchedule(this->cycles);
	this->_sciDueRecalc();
}

// Which of the transmitter's interrupts are asked for now (#138): TXI fires when SSR's TDRE bit becomes 1
// with TIE at 1, TEI when TEND is, with TEIE at 1 (SH7604 manual, 13.4, p. 380).
uint32_t Sh2::_sciAsks() const
{
	const uint8_t* b = this->internalRegs.data();
	return ((b[SCI_SSR] & SSR_TDRE) && (b[SCI_SCR] & SCR_TIE) ? SCI_ASKS_TXI : 0)
		| ((b[SCI_SSR] & SSR_TEND) && (b[SCI_SCR] & SCR_TEIE) ? SCI_ASKS_TEI : 0);
}

// Called after each change of TDRE, TEND, TIE or TEIE, with what _sciAsks gave before it: TXI and TEI are lines of
// their flag and enable bit (per 13.2.6, p. 339 the request drops when you reset TDRE to 0 or disable TIE; see the
// TEI note, p. 341), so when either changes _onchipLines puts the queue in step (#94). A program with TIE and TEIE
// at 0 never gets past the comparison.
//? TIE set to 1 with TDRE already 1 asks at once. 13.3.2 (step 2, p. 359) only speaks of the load that sets
//? TDRE, but the rules above clear the request by its flag or its enable bit, as a level's. Not measured.
//? TEI's note also clears its request when TDRE is cleared: with TSR free the load that follows clears TEND,
//? so it is the same here.
// Per 13.4, p. 380, each request goes to the interrupt controller on its own: with one vector for both
// (STXV equal to STEV) each is still its own entry, TXI's first (table 5.4, p. 88; table 13.13), and with one vector a
// program can't tell which it got (#144).
void Sh2::_sciLines(uint32_t before)
{
	if(this->_sciAsks() != before) this->_onchipLines();
}

// Between frames, so --sci-out has the characters of the frame that ended (#31) without changing the machine
// (#144). Since #138 an end can ask for TXI or TEI, and one taken here went before what the next step's timers
// ask for, where without the option it goes after it: at one level, the CPU took them in another order. So the
// characters that ended are given and not taken: the step takes them, as it does without the option.
void Sh2::sciFlush()
{
	if(!this->sciOut) return;
	this->sciFlushed = this->_sciEnded([this](int index, int64_t end, uint8_t byte) {
		if(index >= this->sciFlushed) this->sciOut(*this, end, byte);
	});
}

// Goes through the characters that ended by this cycle and _sciPutToDay hasn't taken, in order, as its loop would,
// and changes nothing: TSR's, and TDR's if it was loaded at that end. Returns how many there are, 0 to 2.
uint8_t Sh2::_sciEnded(const std::function<void(int index, int64_t end, uint8_t byte)>& each) const
{
	const uint8_t* b = this->internalRegs.data();
	bool next = !(b[SCI_SSR] & SSR_TDRE) && this->_sciMaySend();
	int64_t end = this->sci.tsrUntil;
	uint8_t byte = this->sci.tsr;
	uint8_t count = 0;
	while(end != 0 && this->cycles >= end)
	{
		if(each) each(count, end, byte);
		count++;
		end = next ? end + this->sci.cyclesChar : 0;
		byte = this->_sciTdr();
		next = false;   // the load sets TDRE
	}
	return count;
}

// What TxD sends of TDR. With 7-bit data the MSB of TDR is not transmitted (SMR CHR, 13.2.5, p. 337); in clocked
// synchronous mode the data are always eight bits, whatever CHR says.
uint8_t Sh2::_sciTdr() const
{
	const uint8_t* b = this->internalRegs.data();
	const bool sevenBits = !(b[SCI_SMR] & SMR_CA) && (b[SCI_SMR] & SMR_CHR);
	return b[SCI_TDR] & (sevenBits ? 0x7F : 0xFF);
}

// Moves TDR to TSR at cycle `start`: TDRE goes back to 1 and TSR stays busy for as long as the
// character lasts. The character is taken here, not when it ends: TDRE is 1 from now on, so the
// program may already write the next one into TDR while this one is shifting out.
void Sh2::_sciLoadTsr(int64_t start)
{
	uint8_t* b = this->internalRegs.data();
	const uint32_t before = this->_sciAsks();
	this->_ssrSet(SSR_TDRE);                  // TDRE = 1 (TDR became free)
	b[SCI_SSR] &= ~SSR_TEND;                  // TEND = 0 (a transmission is in progress)
	this->_sciLines(before);                  // TXI, "at this time" (13.3.2, step 2, p. 359)
	this->sci.tsr = this->_sciTdr();
	this->sci.tsrUntil = start + this->sci.cyclesChar;
	this->_sciDueRecalc();
	if(this->sciLine) this->sciLine(*this, this->sciFormat().make(this->sci.tsr, (b[SCI_SSR] & SSR_MPBT) != 0, start));
}

// The SCI raises SSR's flags. One that was 0 has not been read as 1 yet, whatever was read before (#140, as FTCSR's
// _ftcsrSet).
void Sh2::_ssrSet(uint8_t flags)
{
	uint8_t& ssr = this->internalRegs[SCI_SSR];
	this->sci.flagsRead &= static_cast<uint8_t>(~(flags & ~ssr));
	ssr |= flags;
}

// Character length IN CPU CYCLES, recalculated only when the game touches SMR or BRR
// (it writes them once per session). Caching it is the same lesson as the timers'
// prescaler, which was recalculated 642k times per frame.
//
// Solving the chip's bit-rate formula:
//     asynchronous:  N = f / (256 x 2^(2n-1) x B) x 10^6 - 1
//     synchronous:   N = f / ( 32 x 2^(2n-1) x B) x 10^6 - 1
// The value we need is not B but the CYCLES PER BIT, which are f/B — and there the
// frequency CANCELS OUT, so there is no need to know at how many MHz the chip runs:
//     cycles per bit = 256 x 2^(2n-1) x (N+1)  =  128 x 4^n x (N+1)   (asynchronous)
//     cycles per bit =  32 x 2^(2n-1) x (N+1)  =   16 x 4^n x (N+1)   (synchronous)
// VERIFIED against the chip's own bit-rate table: with f=14.7456 MHz and 9600 bit/s it gives
// n=0, N=11 with 0.00% error, and 14.7456e6 / (128 x 12) = 9600 exactly.
//
// Bits per character (SMR):
//   asynchronous: 1 start + 8 or 7 data (CHR) + the multiprocessor bit with MP, else parity if PE + 1 or 2 stop
//   synchronous:  8, with no start or stop (no stop bits are added)
void Sh2::_sciRecalc()
{
	uint8_t* b = this->internalRegs.data();
	uint32_t smr = b[0x00], n = smr & 0x3, brr = b[0x01];
	bool sync = (smr & 0x80) != 0;
	uint32_t cyclesPerBit = (sync ? 16 : 128) * static_cast<uint32_t>(std::pow(4, n)) * (brr + 1);
	uint32_t bits = sync ? 8
		: 1 + ((smr & 0x40) ? 7 : 8) + ((smr & (SMR_PE | SMR_MP)) ? 1 : 0) + ((smr & 0x08) ? 2 : 1);
	//? With SCK as an input (CKE1) the transmitter is still timed by BRR, not by the clock on the pin (13.2.6,
	// p. 340); the receiver takes the sender's (#348).
	this->sci.cyclesChar = cyclesPerBit * bits;
}
// ---- from fix_e.cpp.txt ----
uint32_t Sh2::readInternal(uint32_t addr, uint32_t size)
	{
		this->_timersSync();
		const uint32_t off = (addr & 0x1FF);
		// The SCI and the FRT are 8-bit modules (#120): a word or a longword read of theirs is taken as its bytes read
		// in order, the upper first, which is the order 11.3 (p. 304) asks a program for FRC's two halves.
		//? The manual doesn't say how the chip splits a word access to an 8-bit module, only that the FRT's data bus
		//? is 8 bits wide. A longword there is an address error (table 4.6), whose data isn't guaranteed either.
		if(size != 1 && off < ONCHIP_8BIT_END)
		{
			uint32_t v = 0;
			for(uint32_t i = 0; i < size; i++) v = (v << 8) | this->readInternal(addr + i, 1);
			return v;
		}
		// FRC and FICR go through TEMP (11.3, p. 304; figure 11.3): reading the upper byte sends it to the CPU and moves
		// the lower byte to TEMP, and reading the lower byte gives TEMP. So the two reads are one count even when the FRC
		// counts between them; read from the live counter, one across a carry of its lower byte was 256 low (#120).
		if(off == FRT_FRCH || off == FRT_FICRH)
		{
			this->frt.temp = this->internalRegs[off + 1];
			return this->internalRegs[off];
		}
		if(off == FRT_FRCL || off == FRT_FICRL) return this->frt.temp;
		// A read of CCR waits for a write to it that hasn't landed (7.11.2, pp. 210-211; CCR_LAND_HIT_LONGWORDS).
		if(this->ccrPending != 0 && off <= CCR_OFF && off + size > CCR_OFF) this->_ccrChange();
		// SSR: it is the only point through which the transmitter is observed. See _sciPutToDay. The flags it shows at 1
		// are the ones a 0 can clear (13.2.7, p. 342; #140).
		if(off == SCI_SSR)
		{
			this->_sciPutToDay();
			this->sci.flagsRead |= this->internalRegs[SCI_SSR] & SSR_FLAGS;
		}
		if(off == SCI_RDR) this->_sciPutToDay();
		// WTCSR's OVF and RSTCSR's WOVF read at 1: the read their clear asks for (12.2.2, 12.2.3; #140).
		if(off <= WDT_WTCSR && off + size > WDT_WTCSR && (this->internalRegs[WDT_WTCSR] & WTCSR_OVF))
			this->wdt.ovfRead = true;
		if(off <= WDT_RSTCSR && off + size > WDT_RSTCSR && (this->internalRegs[WDT_RSTCSR] & RSTCSR_WOVF))
			this->wdt.wovfRead = true;
		// The DMAC is resolved BEFORE the switch: its registers are NOT mirrored and the
		// DIVU's & ~0x20 would clobber them (VCRDMA0, at 0x1A0, would fall on SAR0, at 0x180).
		if(off >= 0x180 && off <= 0x1B3) return this->_readDmac(off, size);
		if((off == 0x71 || off == 0x72) && size == 1) return this->dmac.drcr[off - 0x71];   // DRCR (#352)
		// BCR1: also before the switch (the & ~0x20 would send it to 0x1C0). The real
		// register is the LOW 16 bits of the long at 0x1E0, so the long is read at 0x1E0
		// and the word at 0x1E2 (Yabause: "real BCR1 register is located at 0x1E2-0x1E3;
		// Sega Rally OK"). This is where the MASTER bit lives, which the BIOS checks to know whether it is the
		// slave: see the constructor's comment.
		if(off == 0x1E0 && size == 4) return this->bcr1;
		if(off == 0x1E2 && size == 2) return this->bcr1 & 0xFFFF;
		// FTCSR read: the flags it shows at 1 are the ones a 0 can clear (11.2.5, pp. 300-301).
		if(off <= FTCSR_OFF && off + size > FTCSR_OFF)
			this->frt.flagsRead |= this->internalRegs[FTCSR_OFF] & FTCSR_FLAGS;
		// RTCSR read with CMF at 1: the read CMF's clear asks for (7.2.5, p. 146). Only an access that
		// carries the register's low byte, the longword at 0x1F0 or the word at 0x1F2 (table 7.2, p. 134).
		if(off <= RTCSR_BYTE && off + size > RTCSR_BYTE && (this->internalRegs[RTCSR_BYTE] & RTCSR_CMF))
			this->rtc.cmfRead = true;
		// OCRA/OCRB: they share an address, the OCRS bit of TOCR breaks the tie.
		if(off == FRT_OCRH || off == FRT_OCRL) return this->_readOcr(off);
		// ICR (0xFFFFFEE0): the last value written is NOT returned. It is built like this:
		//   bit 15 NMIL  (R)   level of the NMI pin — this bit cannot be modified
		//   bits 14-9         reserved: these bits always read 0
		//   bit  8 NMIE  (R/W) NMI edge (0 = falling, initial)
		//   bits 7-1          reserved: always read 0
		//   bit  0 VECMD (R/W) 0 = auto-vector (initial), 1 = external vector
		// Returning the written value broke all three things: NMIL came out with whatever the game
		// had put there, the reserved bits did not read 0, and the reset did not leave H'8000.
		//? NMIL is ALWAYS answered as 1 (pin high = NMI inactive, which is its rest state: the NMI is
		//? detected on the FALLING edge). We do not model the interval during which the line is low
		//? during the pulse because our NMI comes in through requestNmi(), which is an edge with no
		//? duration. If some day a game measures the pulse width, the missing piece goes here.
		if(off == 0xE0 || off == 0xE1)
		{
			auto& b = this->internalRegs;
			const uint32_t icr = 0x8000 | (b[0xE0] & 0x01 ? 0x0100 : 0) | (b[0xE1] & 0x01);
			if(size == 1) return (off == 0xE0) ? (icr >> 8) & 0xFF : icr & 0xFF;
			return icr & 0xFFFF;
		}
		switch(off & ~0x20)
		{
			case 0x100: return this->divu.dvsr;      // DVSR
			case 0x104: return this->divu.dvdntl;    // DVDNT: returns the quotient
			case 0x108: return this->divu.dvcr;      // DVCR
			case 0x10C: return this->divu.vcrdiv;    // VCRDIV
			case 0x110: return this->divu.dvdnth;    // DVDNTH: remainder
			case 0x114: return this->divu.dvdntl;    // DVDNTL: quotient
			case 0x118: return this->divu.dvdntuh;   // DVDNTUH
			case 0x11C: return this->divu.dvdntul;   // DVDNTUL
		}
		// Remaining registers: the last value written is returned (big-endian).
		auto& b = this->internalRegs;
		if(size == 1) return b[off];
		if(size == 2) return (b[off] << 8) | b[(off + 1) & 0x1FF];
		return (((b[off] << 24) | (b[(off + 1) & 0x1FF] << 16) |
			(b[(off + 2) & 0x1FF] << 8) | b[(off + 3) & 0x1FF]));
	}

	// ---------- What a debugger reads of the CPU's own areas (#166) ----------
// The cache's address and data arrays (partitions 011 and 110, table 7.3) and the on-chip modules from H'FFFFFE00.
bool Sh2::peekable(uint32_t addr) const
{
	const uint32_t part = addr >> 29;
	return part == PART_ADDRESS_ARRAY || part == PART_DATA_ARRAY || addr >= ONCHIP_PERIPHERAL_BASE;
}

// The byte a program's read of `addr` would give, with nothing changed: the registers readInternal makes, TEMP's
// path for FRC and FICR (the caller keeps `temp`, from frt.temp, along a run of bytes read upper first), CCR as the
// write that is landing leaves it, and SSR with the characters that ended by now taken.
uint8_t Sh2::peekByte(uint32_t addr, uint8_t& temp) const
{
	const uint32_t part = addr >> 29;
	if(part == PART_DATA_ARRAY) return static_cast<uint8_t>(this->_arrayRead(addr & CACHE_ARRAY_MASK, 1));
	if(part == PART_ADDRESS_ARRAY) return static_cast<uint8_t>(this->_addressArrayRead(addr, 1));
	const uint32_t off = addr & 0x1FF;
	const_cast<Sh2*>(this)->_timersSync();   // the counts brought to now, which changes nothing a program sees
	const auto& b = this->internalRegs;
	// A long register's byte at its offset, big-endian.
	auto byteOf = [off](uint32_t v) -> uint8_t { return static_cast<uint8_t>(v >> (8 * (3 - (off & 3)))); };
	if(off == FRT_FRCH || off == FRT_FICRH) { temp = b[off + 1]; return b[off]; }
	if(off == FRT_FRCL || off == FRT_FICRL) return temp;
	if(off == FRT_OCRH || off == FRT_OCRL) return static_cast<uint8_t>(this->_readOcr(off));
	// A read of CCR waits for a write that is landing (7.11.2), which also leaves CP at 0.
	if(off == CCR_OFF) return static_cast<uint8_t>(b[CCR_OFF] & ~CCR_CP);
	// The receiver's character, if its last sample is past: what _sciReceive would leave, on a copy.
	const bool received = this->sci.rxDue != 0 && this->cycles >= this->sci.rxDue;
	if(off == SCI_RDR && received) return this->_sciSample().rdr;
	if(off == SCI_SSR)
	{
		// _sciPutToDay's end of the character in TSR, on a copy: TDR's, if written, is loaded (TDRE up, TEND down) and
		// may have ended too; else TEND.
		uint8_t ssr = received ? this->_sciSample().ssr : b[SCI_SSR];
		if(this->sci.tsrUntil != 0 && this->cycles >= this->sci.tsrUntil)
		{
			if(!(ssr & SSR_TDRE) && (b[SCI_SCR] & SCR_TE))
			{
				ssr = static_cast<uint8_t>((ssr | SSR_TDRE) & ~SSR_TEND);
				if(this->cycles >= this->sci.tsrUntil + this->sci.cyclesChar) ssr |= SSR_TEND;
			}
			else ssr |= SSR_TEND;
		}
		return ssr;
	}
	if(off >= 0x180 && off <= 0x1B3) return byteOf(this->_dmacValue(off));
	if(off == 0x71 || off == 0x72) return static_cast<uint8_t>(this->dmac.drcr[off - 0x71]);
	if(off >= 0x1E0 && off <= 0x1E3) return byteOf(this->bcr1);
	if(off == 0xE0 || off == 0xE1)
	{
		const uint32_t icr = 0x8000 | (b[0xE0] & 0x01 ? 0x0100 : 0) | (b[0xE1] & 0x01);
		return static_cast<uint8_t>(off == 0xE0 ? icr >> 8 : icr);
	}
	if(off >= 0x100 && off < 0x140)
	{
		// The divider's registers and their mirrors at 120H, as readInternal's switch picks them.
		switch(off & ~0x23u)
		{
			case 0x100: return byteOf(this->divu.dvsr);
			case 0x104: return byteOf(this->divu.dvdntl);
			case 0x108: return byteOf(this->divu.dvcr);
			case 0x10C: return byteOf(this->divu.vcrdiv);
			case 0x110: return byteOf(this->divu.dvdnth);
			case 0x114: return byteOf(this->divu.dvdntl);
			case 0x118: return byteOf(this->divu.dvdntuh);
			case 0x11C: return byteOf(this->divu.dvdntul);
		}
	}
	return b[off];
}

// ---------- On-chip peripherals: write ----------
	void Sh2::writeInternal(uint32_t addr, uint32_t value, uint32_t size)
	{
		this->_timersSync();
		this->timersLeft = this->timersSpan = 0;   // the write may move the next event
		const uint32_t off = (addr & 0x1FF);
		// A word or a longword written to the SCI or the FRT is its bytes written in order, the upper first, as its
		// read (readInternal, the same //?). So FRC's word goes through TEMP as its two byte writes, and FTCSR's
		// byte of a word written at H'FE10 keeps FTCSR's rule (#120, #140).
		if(size != 1 && off < ONCHIP_8BIT_END)
		{
			for(uint32_t i = 0; i < size; i++) this->writeInternal(addr + i, (value >> ((size - 1 - i) * 8)) & 0xFF, 1);
			return;
		}
		// FRC goes through TEMP (11.3, p. 304; figure 11.2): the upper byte written is stored in TEMP, and the lower
		// byte's write puts the 16 bits in FRC (#120). ICR is read only (table 11.2): a write to it changes nothing.
		//? Whether a write to ICR's upper byte still lands in TEMP is not said: it is taken as not.
		if(off == FRT_FRCH) { this->frt.temp = static_cast<uint8_t>(value); return; }
		if(off == FRT_FRCL)
		{
			this->internalRegs[FRT_FRCH] = this->frt.temp;
			this->internalRegs[FRT_FRCL] = static_cast<uint8_t>(value);
			return;
		}
		if(off == FRT_FICRH || off == FRT_FICRL) return;
		// DRCR0 and DRCR1 are the DMAC's too, a byte each (9.2.6, p. 242). Until #352 their write was kept here and never
		// reached the channel.
		if((off >= 0x180 && off <= 0x1B3) || ((off == 0x71 || off == 0x72) && size == 1)) { this->_writeDmac(off, value, size); return; }
		// BCR1: only written as a LONG (Yabause has no word case). The high 16 bits
		// of the value are the write key 0xA55A and are discarded; bit 15
		// (MASTER) CANNOT be overwritten: the chip sets it. The BIOS writes 0xA55A03F1.
		if(off == 0x1E0 && size == 4) { this->bcr1 = (this->bcr1 & 0x8000) | (value & 0x1FF7); return; }
		// The rest of the BSC, BCR2 to RTCOR (#77): the H'A55A key, and the refresh timer.
		if(off >= BSC_BCR2 && off < BSC_END) { this->_writeBsc(off, value, size); return; }
		// OCRA/OCRB: they share an address, the OCRS bit of TOCR breaks the tie.
		if(off == FRT_OCRH || off == FRT_OCRL) { this->_writeOcr(off, value); return; }
		// WDT (0x80-0x83): the write carries a magic byte and cannot be resolved with the
		// generic path.
		if(off >= 0x80 && off <= 0x83) { this->_writeWdt(off, value, size); return; }
		// FTCSR (0xFFFFFE11): it is R/(W). The flags (bits 7 and 3-1) can ONLY be CLEARED, and only by
		// writing a 0 to one that was READ while it was 1 (11.2.5, pp. 300-301: reading ICF while it is
		// 1 and then writing 0 to it clears it, and the same applies to the other three). Writing a 1
		// leaves a flag as it was. Until cheviman/saturn-fullset#327 any 0 cleared one, so a flag raised between a program's
		// read of FTCSR and its write was lost: Janus's FRT overflow handler clears OVF with
		// FTCSR &= ~OVF, and the other SH-2's notification (ICF) landed there, after which each CPU
		// waited for the other. Bit 0 (CCLRA) is normal R/W. Without this a game that writes FTCSR to
		// turn on CCLRA could raise flags by hand and fire interrupts on its own.
		if(off == 0x11 && size == 1)
		{
			auto& f = this->internalRegs;
			const uint8_t clears = static_cast<uint8_t>(~value & FTCSR_FLAGS & this->frt.flagsRead);
			f[0x11] = static_cast<uint8_t>((f[0x11] & FTCSR_FLAGS & ~clears) | (value & FTCSR_CCLRA));
			this->frt.flagsRead &= static_cast<uint8_t>(~clears);
			this->_onchipLines();   // a cleared flag drops its line (#94)
			return;
		}
		// The SCI's SSR (0xFFFFFE04): SAME CLASS AS FTCSR, and we stored it raw.
		//
		// WHY IT MATTERS, measured on 28-07-2026 with diag/sci-usage.mjs: **7 of the 10 games
		// use the SCI** (daytona, daycce, rally, vc, vf2, touring, xmenvs). They all do the
		// same: configure SMR/BRR, turn on TE in SCR, load TDR and then POLL
		// SSR waiting for TDRE. With the register stored raw, the TDRE the game clears is
		// raised again by NOBODY, so that wait runs until the game's own timeout:
		// the SSR reads came out at 32,770, 65,538 and 98,306 — exact multiples of 32,768,
		// which is the game's retry counter reaching its limit IN FULL, again and again.
		// That is ~262,000 instructions thrown away per attempt, i.e. ALMOST A FRAME AND A HALF of
		// CPU each time, and that shifts the phase of everything else in the frame.
		// (PENDING.md had the SCI down as "dev/debug, no game uses it". It was false.)
		//
		// The Serial Status Register:
		//   bit 7 TDRE  R/(W)  can only be cleared by writing 0 after reading 1
		//   bit 6 RDRF  R/(W)  same      bits 5-3 ORER/FER/PER  R/(W)  same
		//   bit 2 TEND  (R)    READ ONLY
		//   bit 1 MPB   (R)    READ ONLY
		//   bit 0 MPBT  R/W
		// And what was missing altogether: **TDRE is set back to 1 by the HARDWARE when it moves
		// the data from TDR to TSR**. That transfer is immediate if the transmitter is free; what
		// takes time is shifting the character out of the pin, and that is signaled by TEND, not TDRE.
		// Every write to the SCI first brings the transmitter up to this cycle (#31): a character that
		// already ended is out before TE goes off (it is not aborted), and TSR is free for a TDRE that
		// is cleared after the end even if nobody read SSR in between.
		if(off <= SCI_RDR) this->_sciPutToDay();
		if(off == SCI_RDR && size == 1) return;   // read only (13.2.2, p. 335)
		if(off == 0x04 && size == 1)
		{
			auto& b = this->internalRegs;
			// The clear-with-zero ones: a 0 clears one only if it was read as 1 since it was raised (#140); writing 1
			// leaves them as they were. MPBT is normal R/W; TEND and MPB are not overwritten.
			const uint8_t old = b[SCI_SSR];
			uint8_t clears = static_cast<uint8_t>(~value & SSR_FLAGS & this->sci.flagsRead & old);
			// ★ WITH THE TRANSMITTER OFF, TDRE CANNOT BE CLEARED. The TE bit of SCR
			// works like this:
			//   0 — Transmitter disabled. The TDRE flag (transmit data register empty) of the
			//    serial status register (SSR) stays LOCKED AT 1.
			//   1 — Transmitter enabled. Serial transmission begins once data is in
			//    TDR and the program has cleared TDRE (transmit data register empty)
			//    in SSR to 0.
			// Without this the chip enters a state it never leaves, and it is MEASURED
			// (diag/sci-trace.mjs, Daytona USA frame 1106): the game clears TDRE with TE=0, and
			// only AFTERWARDS turns on TE. Since the load from TDR to TSR is triggered by clearing TDRE and
			// that trigger had already gone by, it was left at TDRE=0 / TEND=1 / TSR free, i.e. "there is data
			// waiting" with nobody ever moving it — and the game polled the 32,767 passes
			// of its timeout INSIDE a critical section with IMASK=15. It never came back from there.
			// With the lock, that write clears nothing, the game sees TDRE=1, sends the byte with TE
			// already on, and the flow continues the way the hardware does it.
			//ok, 29-07-2026
			if(!(b[SCI_SCR] & SCR_TE)) clears &= static_cast<uint8_t>(~SSR_TDRE);
			b[SCI_SSR] = static_cast<uint8_t>((old & ~clears & ~SSR_MPBT) | (value & SSR_MPBT));
			this->sci.flagsRead &= static_cast<uint8_t>(~clears);
			// The last error flag cleared: the receiver waits for a start bit again, from now.
			if((old & SSR_ERRORS) && !(b[SCI_SSR] & SSR_ERRORS)) { this->_sciRxSchedule(this->cycles); this->_sciDueRecalc(); }
			// Before the load below, which sets TDRE again. RDRF's and the errors' lines (RXI, ERI) too: no transmitter
			// state shows them.
			this->_onchipLines();
			// TDR -> TSR: clearing TDRE is the signal that TDR holds valid data. The SCI moves it
			// to TSR *when TSR is free*, and only then does TDRE go back to 1.
			// If TSR is still busy with the previous character, TDRE stays at 0 and it is raised by
			// _sciPutToDay when the character time is up: THAT is the real pace of
			// the burst, and it is what did not exist before.
			if(!(b[0x04] & 0x80) && this->sci.tsrUntil == 0 && this->_sciMaySend())
			{
				this->_sciLoadTsr(this->cycles);
				this->_dmaSci();
			}
			return;
		}
		const int32_t v = static_cast<int32_t>(value);
		switch(off & ~0x20)
		{
			case 0x100: this->divu.dvsr = static_cast<uint32_t>(v); return;                       // DVSR
			case 0x104: this->divide32(v); return;                        // DVDNT: starts 32/32
			// DVCR's OVF and OVFIE, and VCRDIV, are OVFI's line (#94).
			case 0x108: this->divu.dvcr = value & 0x3; this->_onchipLines(); return;         // DVCR
			case 0x10C: this->divu.vcrdiv = value & 0xFFFF; this->_onchipLines(); return;    // VCRDIV
			case 0x110: this->divu.dvdnth = static_cast<uint32_t>(v); return;                     // DVDNTH
			case 0x114: this->divide64(v); return;                        // DVDNTL: starts 64/32
			case 0x118: this->divu.dvdntuh = static_cast<uint32_t>(v); return;                    // DVDNTUH
			case 0x11C: this->divu.dvdntul = static_cast<uint32_t>(v); return;                    // DVDNTUL
		}
		// SMR (0x00) and BRR (0x01) set the character length; SCR (0x02) the TE bit. All three
		// go through the raw path below and then the transmitter is readjusted.
		if(off <= 0x02)
		{
			auto& b = this->internalRegs;
			const bool teBefore = (b[0x02] & 0x20) != 0;
			const bool reBefore = (b[SCI_SCR] & SCR_RE) != 0;
			if(size == 1) b[off] = value & 0xFF;
			else { b[off] = (value >> 8) & 0xFF; b[(off + 1) & 0x1FF] = value & 0xFF; }
			if(off <= 0x01) this->_sciRecalc();
			// TDRE is set to 1 when the TE bit in SCR is cleared to 0: turning off
			// the transmitter leaves it empty and stops TSR.
			if(teBefore && !(b[0x02] & 0x20)){ this->_ssrSet(SSR_TDRE | SSR_TEND); this->sci.tsrUntil = 0; }
			// RE off drops the character under way, the flags staying (13.2.6, p. 340); RE on, or a new format, looks
			// at the line again from now.
			const bool re = (b[SCI_SCR] & SCR_RE) != 0;
			if(!re || !reBefore || off <= 0x01 || this->sci.rxStart > this->cycles) this->_sciRxSchedule(this->cycles);
			this->_sciDueRecalc();
			// RIE's lines (RXI, ERI) as well as the transmitter's (#94).
			this->_onchipLines();
			this->_dmaSci();   // TIE or RIE may raise the DMAC's request (#352)
			return;
		}
		auto& b = this->internalRegs;
		if(size == 1) b[off] = value & 0xFF;
		else if(size == 2) { b[off] = (value >> 8) & 0xFF; b[(off + 1) & 0x1FF] = value & 0xFF; }
		else {
			b[off] = (value >> 24) & 0xFF; b[(off + 1) & 0x1FF] = (value >> 16) & 0xFF;
			b[(off + 2) & 0x1FF] = (value >> 8) & 0xFF; b[(off + 3) & 0x1FF] = value & 0xFF;
		}
		// TCR (0x16) sets the FRT's cached prescaler: if the write touches it, recalculate.
		if(off <= 0x16 && off + size > 0x16) this->_frtRecalc();
		// TIER's enable bits and the interrupt controller's levels and vectors (IPRB, VCRA-VCRD; IPRA, VCRWDT) change
		// the on-chip lines' requests (#94).
		auto touches = [off, size](uint32_t first, uint32_t end) { return off < end && off + size > first; };
		if(touches(FRT_TIER, FRT_TIER + 1) || touches(INTC_IPRB, INTC_VCRD_END) || touches(INTC_IPRA_HIGH, INTC_IPRA_END))
			this->_onchipLines();
		// CCR (0x92) turns the cache on/off (CE) and purges it (CP), once the write lands (_ccrWrite).
		if(off <= CCR_OFF && off + size > CCR_OFF) this->_ccrWrite();
		// The UBC's registers (#67): what the bus cycles are compared against is put together again.
		if(off < UBC_END && off + size > UBC_FIRST) this->_ubcRecalc();
	}

	// ---------- SH7604 user break controller (0xFFFFFF40-0xFFFFFF79) (#67) ----------
	// Section 6 of the hardware manual (pp. 107-127). The registers are the raw bank's bytes; after a write
	// their reserved bits are put back to 0 there and the values are gathered in this->ubc.
	//? A byte access to them is "not permitted" (table 6.1, note 2) and is already an address error (table 4.6:
	//? a byte access to H'FFFFFF00-H'FFFFFFFF); the byte is still stored, like any access that errs.
	//? BBRA, BBRB and BRCR are 16 bits and their access size is "16, 32": the longword is taken as the register
	//? in its upper half and nothing in the lower, as the bank's big-endian bytes give it. Not measured.
	//? Section 6.3.7 item 4 (p. 126) says a new value normally takes effect only after three cycles: here
	//? they are valid for the next bus cycle.
	void Sh2::_ubcRecalc()
	{
		auto& b = this->internalRegs;
		b[UBC_BBRA] &= BBR_WRITABLE >> 8; b[UBC_BBRA + 1] &= BBR_WRITABLE & 0xFF;
		b[UBC_BBRB] &= BBR_WRITABLE >> 8; b[UBC_BBRB + 1] &= BBR_WRITABLE & 0xFF;
		b[UBC_BRCR] &= BRCR_WRITABLE >> 8; b[UBC_BRCR + 1] &= BRCR_WRITABLE & 0xFF;
		auto word = [&b](uint32_t off) -> uint32_t { return (static_cast<uint32_t>(b[off]) << 8) | b[off + 1]; };
		Ubc& u = this->ubc;
		u.bara = (word(UBC_BARAH) << 16) | word(UBC_BARAL);
		u.bamra = (word(UBC_BAMRAH) << 16) | word(UBC_BAMRAL);
		u.bbra = static_cast<uint16_t>(word(UBC_BBRA));
		u.barb = (word(UBC_BARBH) << 16) | word(UBC_BARBL);
		u.bamrb = (word(UBC_BAMRBH) << 16) | word(UBC_BAMRBL);
		u.bbrb = static_cast<uint16_t>(word(UBC_BBRB));
		u.bdrb = (word(UBC_BDRBH) << 16) | word(UBC_BDRBL);
		u.bdmrb = (word(UBC_BDMRBH) << 16) | word(UBC_BDMRBL);
		u.brcr = static_cast<uint16_t>(word(UBC_BRCR));
		// A channel breaks only with its three groups set (6.3.1 item 1, p. 120); in the compatible mode
		// channel B's registers are not valid (6.3.8 item 1, p. 127: only table 6.2's are).
		auto can = [](uint16_t bbr, uint16_t cp, uint16_t id) -> bool
		{
			return (bbr & cp) && (bbr & id) && (bbr & (BBR_RW_WRITE | BBR_RW_READ));
		};
		const uint16_t bbrb = (u.brcr & BRCR_UMD) ? u.bbrb : static_cast<uint16_t>(0);
		u.data = can(u.bbra, BBR_CP_CPU, BBR_ID_DATA) || can(bbrb, BBR_CP_CPU, BBR_ID_DATA);
		// An instruction fetch is a read (6.3.6's example C, p. 124: set for write, it does not break).
		u.fetch = (can(u.bbra, BBR_CP_CPU, BBR_ID_FETCH) && (u.bbra & BBR_RW_READ))
			|| (can(bbrb, BBR_CP_CPU, BBR_ID_FETCH) && (bbrb & BBR_RW_READ));
		// The DMAC fetches no instruction (6.3.6's DMAC example, p. 125).
		u.dma = can(u.bbra, BBR_CP_PERIPHERAL, BBR_ID_DATA) || can(bbrb, BBR_CP_PERIPHERAL, BBR_ID_DATA);
		// The sequence is channel A, then channel B: outside it there is no channel A to remember.
		if(!(u.brcr & BRCR_UMD) || !(u.brcr & BRCR_SEQ)) u.seqA = false;
		//? EBBE: the cycles of an external bus master while this chip has released the bus (6.3.4, p. 122). On
		//? the Saturn each SH-2 would see the other's and the SCU's that way; which of them reach the comparator
		//? is not known here, so none is compared, and a program that sets the bit is told.
		if((u.brcr & BRCR_EBBE) && this->alertIllegal != Alert::Off)
			this->_warn("user break controller: EBBE is set in BRCR, and an external bus master's cycles are not compared (#67)");
	}

	// Whether a bus cycle meets a channel's conditions: 0 is channel A, 1 is channel B.
	bool Sh2::_ubcChannel(int channel, uint32_t addr, uint32_t size, bool write, bool fetch, bool peripheral, uint32_t value) const
	{
		const Ubc& u = this->ubc;
		const bool compatible = !(u.brcr & BRCR_UMD);
		if(channel && compatible) return false;   // 6.3.8 item 1 (p. 127)
		const uint16_t bbr = channel ? u.bbrb : u.bbra;
		// The three groups (6.2.3, pp. 112-113). A group at 00 has neither of its bits, so it never passes.
		if(!(bbr & (peripheral ? BBR_CP_PERIPHERAL : BBR_CP_CPU))) return false;
		if(!(bbr & (fetch ? BBR_ID_FETCH : BBR_ID_DATA))) return false;
		if(!(bbr & (write ? BBR_RW_WRITE : BBR_RW_READ))) return false;
		// The operand size, when it is a condition. An instruction is a word access (6.2.3's note, p. 113),
		// and so is given here as size 2.
		const uint16_t sz = bbr & BBR_SZ;
		if(sz != 0 && sz != (size == 1 ? BBR_SZ_BYTE : size == 2 ? BBR_SZ_WORD : BBR_SZ_LONG)) return false;
		// The address, less the bits the mask register takes out of the condition (6.2.2, p. 112). A data
		// access is compared from the bit its size starts at (table 6.3, p. 121): a longword's bits 31-2, a
		// word's 31-1, a byte's 31-0; the compatible mode always compares the 32 (6.3.8 item 2, p. 127). A
		// fetch compares them all too: 6.3.6's example C (p. 124) does not break for an odd address.
		uint32_t ignored = channel ? u.bamrb : u.bamra;
		if(!fetch && !compatible) ignored |= size - 1;
		if(((addr ^ (channel ? u.barb : u.bara)) & ~ignored) != 0) return false;
		// Channel B's data, in a data access only: if channel B is selected for an instruction fetch cycle,
		// the value in break data register B (BDRB) is disregarded (6.3.2 item 5, p. 121). A word or a byte is
		// compared with the register's low bits; bits 31-16 of BDRB and BDMRB carry no weight (6.3.3 item 3, p. 122).
		//? The manual asks for a byte's value in both bits 15-8 and 7-0, which says the byte arrives on one
		//? lane or the other; which one is not said. It is compared with bits 7-0: a program that sets both as
		//? asked gets the same answer either way.
		//? DBEB with no operand size set ("specify the operand size", 6.2.7 note 1, p. 116): the access's own
		//? size is used.
		if(channel && !fetch && (u.brcr & BRCR_DBEB))
		{
			uint32_t compared = ~u.bdmrb;
			if(size == 2) compared &= 0xFFFF;
			else if(size == 1) compared &= 0xFF;
			if(((value ^ u.bdrb) & compared) != 0) return false;
		}
		return true;
	}

	// A bus cycle of the CPU (an instruction fetch, a data access, the stacking and the vector read of
	// exception handling: 6.3.3 item 1, p. 121) or of the on-chip DMAC goes past the comparator. Returns true
	// when it asked for the user break interrupt.
	// The interrupt is level 15 and waits like any other while SR's mask is 15 (6.3.1 item 3, p. 120): it goes
	// in the queue step() serves, at its front, since at level 15 it is above IRL15 (table 5.4, p. 87) and the
	// first of a level is the one served.
	//? The flags are "set when conditions match" and "not cleared" by the chip (6.2.9): a match with a flag
	//? already at 1 asks again, and one request is kept (the queue holds one per vector). Whether the chip
	//? would hold a second request apart is not said.
	//? In the sequence, each channel's flag is set by its own match, as its bit's description reads, and only
	//? channel B's match after channel A's asks for the interrupt; whether channel B's flag is set without the
	//? sequence met is not said. Channel A's match is forgotten once the sequence is met.
	bool Sh2::_ubcCycle(uint32_t addr, uint32_t size, bool write, bool fetch, bool peripheral, uint32_t value)
	{
		const bool a = this->_ubcChannel(0, addr, size, write, fetch, peripheral, value);
		const bool b = this->_ubcChannel(1, addr, size, write, fetch, peripheral, value);
		if(!a && !b) return false;
		Ubc& u = this->ubc;
		const bool compatible = !(u.brcr & BRCR_UMD);
		bool asks = false;
		uint16_t flags = 0;
		if(!compatible && (u.brcr & BRCR_SEQ))
		{
			// Channel A and B conditions are considered matched only when B matches in a later bus cycle than the one
			// where A matched (6.3.7 item 2, p. 126): channel B is looked at first, against the channel A of the
			// cycles before this one.
			if(b)
			{
				flags |= peripheral ? BRCR_CMFPB : BRCR_CMFCB;
				if(u.seqA) { asks = true; u.seqA = false; }
			}
			if(a)
			{
				flags |= peripheral ? BRCR_CMFPA : BRCR_CMFCA;
				u.seqA = true;
			}
		}
		else
		{
			if(a) flags |= peripheral ? BRCR_CMFPA : BRCR_CMFCA;
			if(b) flags |= peripheral ? BRCR_CMFPB : BRCR_CMFCB;
			asks = true;
		}
		// In the compatible mode, a match of the break conditions sets no flag (6.3.8 item 1, p. 127).
		if(!compatible)
		{
			u.brcr |= flags;
			this->internalRegs[UBC_BRCR] = static_cast<uint8_t>(u.brcr >> 8);
			this->internalRegs[UBC_BRCR + 1] = static_cast<uint8_t>(u.brcr & 0xFF);
		}
		if(!asks) return false;
		for(const auto& q : this->irqPending)
			if(q.source == IRQ_BREAK) return true;
		this->irqPending.insert(this->irqPending.begin(), { UBC_LEVEL, VEC_USER_BREAK, IRQ_BREAK });
		if(UBC_LEVEL > this->irqLevelMax) this->irqLevelMax = UBC_LEVEL;
		return true;
	}

	// The fetch of the instruction step() is about to execute, with the break before or after it (PCBA, PCBB;
	// the compatible mode's is before: 6.3.8 item 1, p. 127).
	// Before: the PC saved is the one matching the break condition, and the user break interrupt fires ahead
	// of the instruction being fetched (6.3.5 item 1, p. 122), so with SR's mask at 14 or lower it is taken
	// here; at 15 it waits and the instruction runs (6.3.1 item 3). The handler's first instruction is fetched
	// too and goes past the comparator the same way, now with the mask at 15.
	// After: the request waits for the next instruction boundary, where step() serves it with the PC "executed
	// after the one that matches" stacked (6.3.5 item 2).
	// It is called once the instruction is sure to run: overrun-fetched instructions (those grabbed at a branch
	// or while switching into an interrupt handler and never executed) are excluded (6.3.2 item 3, p. 121).
	// While an address error waits nothing is accepted (step(), _aeWaits).
	//? With both channels matching one fetch, one before and one after, it is taken before.
	// On the instruction after an LDC, STC, LDS or STS a break before execution is not taken here (waits): the request
	// stays pending, the instruction runs, and step() serves it at the next boundary, before the first instruction
	// where the interrupt is then taken (6.3.2 item 3, p. 121; table 4.10; #149).
	void Sh2::_ubcFetch(bool waits)
	{
		for(;;)
		{
			const uint32_t pc = this->pc;
			// No instruction is fetched there: it is an address error (step(), table 4.6).
			if((pc & 1) || pc >= ONCHIP_PERIPHERAL_BASE) return;
			const Ubc& u = this->ubc;
			const bool compatible = !(u.brcr & BRCR_UMD);
			const bool beforeA = this->_ubcChannel(0, pc, 2, false, true, false, 0) && (compatible || !(u.brcr & BRCR_PCBA));
			const bool beforeB = this->_ubcChannel(1, pc, 2, false, true, false, 0) && !(u.brcr & BRCR_PCBB);
			// In the sequence only channel B's match can ask (6.3.7 item 3 wants channel A's set before).
			const bool before = (!compatible && (u.brcr & BRCR_SEQ)) ? beforeB : (beforeA || beforeB);
			if(!this->_ubcCycle(pc, 2, false, true, false, 0)) return;
			if(!before || waits || ((this->sr >> 4) & 0xF) >= UBC_LEVEL) return;
			for(size_t i = 0; i < this->irqPending.size(); i++)
				if(this->irqPending[i].source == IRQ_BREAK) { this->irqPending.erase(this->irqPending.begin() + i); break; }
			this->_irqMaxRecalc();
			this->_serveInterrupt(UBC_LEVEL, VEC_USER_BREAK, false);
		}
	}

	// A data read of the CPU with a channel able to match one: the read is made through the same accessor,
	// with the comparator off for it, and then compared with the value it gave (channel B's data condition
	// needs it; 6.3.3 item 3, p. 121).
	uint32_t Sh2::_ubcRead(uint32_t addr, uint32_t size)
	{
		this->ubc.data = false;
		const uint32_t value = size == 1 ? this->readByte(addr) : size == 2 ? this->readWord(addr) : this->readLong(addr);
		this->ubc.data = true;
		this->_ubcCycle(addr, size, false, false, false, value);
		return value;
	}

	// ---------- SH7604 on-chip DMAC (0xFFFFFF80-0xFFFFFFB3) ----------
	// Ported from Yabause (sh2core.c: OnchipRead/WriteLong, DMAExec, DMATransfer).
	//? HLE: the transfer is INSTANTANEOUS when armed, not cycle by cycle. Yabause does
	//? the same unless asked for fine timing (use_sh2_dma_timing). //!wip, 16-07-2026

	// Full value (32 bits) of the DMAC register that contains the offset.
// ---- from fix_f.cpp.txt ----
uint32_t Sh2::_dmacValue(uint32_t off) const
	{
		switch(off & ~0x3)
		{
			case 0x180: return this->dmac.sar[0]    ;   // SAR0
			case 0x184: return this->dmac.dar[0]    ;   // DAR0
			case 0x188: return this->dmac.tcr[0]    ;   // TCR0
			case 0x18C: return this->dmac.chcr[0]   ;   // CHCR0
			case 0x190: return this->dmac.sar[1]    ;   // SAR1
			case 0x194: return this->dmac.dar[1]    ;   // DAR1
			case 0x198: return this->dmac.tcr[1]    ;   // TCR1
			case 0x19C: return this->dmac.chcr[1]   ;   // CHCR1
			case 0x1A0: return this->dmac.vcrdma[0] ;   // VCRDMA0
			case 0x1A8: return this->dmac.vcrdma[1] ;   // VCRDMA1
			case 0x1B0: return this->dmac.dmaor     ;   // DMAOR
		}
		return 0;   // reserved holes in the map (0x1A4, 0x1AC...)
	}

	// Read of a DMAC register respecting the access width (big-endian).
	uint32_t Sh2::_readDmac(uint32_t off, uint32_t size)
	{
		// A read that carries CHCR's TE or DMAOR's AE and NMIF at 1 is the read their clear asks for (#140).
		auto carries = [off, size](uint32_t byte) { return off <= byte && off + size > byte; };
		if(carries(DMAC_CHCR0_LOW) && (this->dmac.chcr[0] & CHCR_TE)) this->dmac.teRead[0] = true;
		if(carries(DMAC_CHCR1_LOW) && (this->dmac.chcr[1] & CHCR_TE)) this->dmac.teRead[1] = true;
		if(carries(DMAC_DMAOR_LOW)) this->dmac.dmaorRead |= static_cast<uint8_t>(this->dmac.dmaor & DMAOR_FLAGS);
		const uint32_t v = this->_dmacValue(off);
		if(size == 4) return v;
		const uint32_t offset = (4 - size - (off & 3)) * 8;
		return (v >> offset) & (size == 2 ? 0xFFFF : 0xFF);
	}

	// Write of a DMAC register. 8/16-bit accesses are read-modify-write
	// on the whole register so as not to lose the rest of the bits.
	void Sh2::_writeDmac(uint32_t off, uint32_t value, uint32_t size)
	{
		// DRCR0/DRCR1: which source the transfer request comes from (see _dmaExecute). 8 bits, RS1-RS0 the two low
		// ones, the rest reserved (9.2.6, p. 242).
		if(off == 0x71 || off == 0x72)
		{
			this->dmac.drcr[off - 0x71] = value & 0x3;
			this->_dmaSci();
			return;
		}
		uint32_t v = value;
		if(size != 4)
		{
			const uint32_t offset = (4 - size - (off & 3)) * 8;
			const uint32_t m = (((size == 2 ? 0xFFFF : 0xFF) << offset));
			v = ((this->_dmacValue(off) & ~m) | ((value << offset) & m));
		}
		switch(off & ~0x3)
		{
			case 0x180: this->dmac.sar[0] = v; return;
			case 0x184: this->dmac.dar[0] = v; return;
			case 0x188: this->dmac.tcr[0] = v & 0xFFFFFF; return;
			case 0x190: this->dmac.sar[1] = v; return;
			case 0x194: this->dmac.dar[1] = v; return;
			case 0x198: this->dmac.tcr[1] = v & 0xFFFFFF; return;
			case 0x1A0: this->dmac.vcrdma[0] = v & 0xFFFF; this->_onchipLines(); return;   // the lines' vectors (#94)
			case 0x1A8: this->dmac.vcrdma[1] = v & 0xFFFF; this->_onchipLines(); return;
			// CHCR: arming the channel (DE=1, TE=0) with the DMAC enabled starts the
			// transfer. It is THE trigger games wait for.
			// TE is only cleared, by a 0 written after it was read as 1 (9.2.4, p. 240; table 9.2 note 1; #140): a 1
			// written doesn't raise it, and a 0 with no such read leaves it at 1, which keeps the channel from starting
			// ("transfer is not enabled" while TE is 1, 9.2.4). A byte or word write that misses TE's byte carries its
			// old value (the read-modify-write above), so it is written as it was.
			case 0x18C:
			case 0x19C:
			{
				const int channel = ((off & ~0x3) == 0x18C) ? 0 : 1;
				uint32_t& chcr = this->dmac.chcr[channel];
				const bool clearTe = !(v & CHCR_TE) && this->dmac.teRead[channel];
				const uint32_t te = (chcr & CHCR_TE) && !clearTe ? CHCR_TE : 0;
				chcr = (v & 0xFFFF & ~static_cast<uint32_t>(CHCR_TE)) | te;
				if(clearTe) this->dmac.teRead[channel] = false;
				this->_onchipLines();   // TE and IE are the channel's line (#94)
				if((this->dmac.dmaor & 7) == 1 && (chcr & 0x3) == 1) this->_dmaExecute();
				this->_dmaSci();
				return;
			}
			// DMAOR: enabling the DMAC (DME) starts the channels that were already armed. AE and NMIF are only
			// cleared, by a 0 written after they were read as 1 (table 9.2, p. 235, note 2; #140): no write raises them.
			case 0x1B0:
			{
				const uint32_t old = this->dmac.dmaor;
				const uint8_t clears = static_cast<uint8_t>(~v & DMAOR_FLAGS & this->dmac.dmaorRead & old);
				this->dmac.dmaor = (v & 0xF & ~static_cast<uint32_t>(DMAOR_FLAGS)) | (old & DMAOR_FLAGS & ~static_cast<uint32_t>(clears));
				this->dmac.dmaorRead &= static_cast<uint8_t>(~clears);
				if((this->dmac.dmaor & 7) == 1) this->_dmaExecute();
				this->_dmaSci();
				return;
			}
		}
	}

	// DMAExec: runs the armed channels (DE=1, TE=0). With AE (address error) or NMIF
	// on, the DMAC does not start.
	// THE CHANNEL ONLY STARTS BY ITSELF IN AUTO-REQUEST. CHCR bit 9 = AR:
	// 0 selects module request mode (the reset value), 1 selects auto-request mode, and the bit
	// chooses whether the transfer request comes from within the DMAC itself or from an external
	// source / the on-chip SCI module.
	// With AR=0 the request has to be brought by the source DRCR selects:
	// RS1/RS0 = 00 DREQ (external pin), 01 SCI RXI, 10 SCI TXI, 11 prohibited.
	// The SCI's two requests start such a channel a byte at a time, in _dmaSci (#352), not here.
	//? There is no record of the DREQ pin being wired on the Saturn, same as the FRT's FTCI: a channel that selects
	//? it is started by NOBODY. If some day a program expects it to transfer, the missing piece is whoever asserts
	//? DREQ, and it goes in that place — not by loosening this gate.
	// Before, it ALWAYS started with DE=1, i.e. treating everything as auto-request. Measured on
	// 28-07-2026 over 6 games and 1,500 frames: **all 4,025 armed channels have AR=1**
	// (sfa 292, sonic 629, vc 3,006, touring 76, rally 22; daytona does not use the on-chip DMAC),
	// so the gate does not change the behavior of any of them — it is there for accuracy and for the
	// other 490 discs, not to fix a symptom.
	// ✔ AUDITED AGAINST THE CHIP'S SPEC AND CORRECT (29-07-2026) — do not re-audit.
	// The gate is `chcr & 0x203 === 0x201`, i.e. DE=1 (bit 0), TE=0 (bit 1) and **AR=1** (bit 9).
	// The DE bit: in auto-request the transfer starts as soon as this bit and the
	// DME bit of DMAOR both read 1... **In the modes where the request is external or
	// comes from an on-chip peripheral module, the transfer starts once that DMA
	// transfer request arrives**, and only while this bit and DME stay set
	// to 1.
	// In other words: with AR=0 writing DE=1 starts NOTHING, and that is exactly what we do.
	//
	// The THREE request sources that would remain with AR=0 (DRCR) and why none of them fires:
	//   RS=00 external DREQ  -> there is no record of the pin being wired on the Saturn (same case as
	//                          the FRT's FTCI).
	//   RS=01 SCI RXI, 10 TXI -> _dmaSci (#348's receiver, #352). The 7 games that use the SCI arm no channel with
	//                          AR=0: all 4,025 armed channels of 6 of them over 1,500 frames had AR=1.
	//? What is still missing from this chip is not the gate but the TIME: the transfer runs
	//? entirely inside the CHCR write, with zero latency. It is the "the hardware
	//? TAKES TIME" pattern unresolved here, but there is no measured symptom that can be attributed to it.
	//ok, 29-07-2026
	void Sh2::_dmaExecute()
	{
		if(this->dmac.dmaor & 0x6) return;
		if((this->dmac.chcr[0] & 0x203) == 0x201) this->_dmaTransfer(0);
		// An address error of channel 0 stops both: "all channels stop their transfers" (p. 283) (#16).
		if(this->dmac.dmaor & 0x6) return;
		if((this->dmac.chcr[1] & 0x203) == 0x201) this->_dmaTransfer(1);
	}

	// DMATransfer: moves a channel's block and, when done, SETS TE (bit 1) in
	// CHCR. That bit is the one games poll ("spin while CHCR & 3 == 1"), so
	// without setting it they are left waiting forever.
	// THE SCI's REQUESTS (#352; SH7604 hardware manual). DRCR's RS1-RS0 = 01 selects RXI and 10 TXI (9.2.6, p. 242)
	// for a channel with AR = 0 (table 9.3, p. 247). The request is the SCI's interrupt signal, so RIE or TIE must be
	// set (9.3.2, p. 249), and it moves one byte, from RDR or to TDR in dual address mode (table 9.6, p. 248; cycle
	// steal only, table 9.8 note 3, p. 257). The DMAC's read of RDR clears RDRF and its write of TDR clears TDRE, with
	// no read of SSR (13.4, p. 380).
	//? The manual says the signal goes to the CPU as well, and has the program keep it under I3-I0 (9.3.2, p. 249).
	//? Here the DMAC's transfer is made at the cycle the flag rises, with no time of its own, so the CPU never finds
	//? the request standing. What a CPU that accepts it sees on the console, while the transfer is under way, is not
	//? modelled.
	//? A flag that already stands when the channel is enabled is taken then: table 9.6 calls the request "edge", and
	//? the manual doesn't say whether one raised before is kept.
	//? Settings the manual rules out move nothing here, the console's answer to them unknown: a size other than byte
	//? (table 9.8 note 4), a source other than RDR for RXI or a destination other than TDR for TXI (note 2), TXI with
	//? the transmitter off (TDRE stays at 1). CHCR's DS, DL and TA aren't looked at (the note in 9.2.6 asks DS = 1,
	//? DL = 0).
	bool Sh2::_dmaSciAsks(int channel) const
	{
		const uint32_t chcr = this->dmac.chcr[channel];
		// DE = 1, TE = 0, TS = byte, AR = 0; DME = 1, AE = 0, NMIF = 0.
		if((chcr & (CHCR_AR | CHCR_TS | CHCR_TE | CHCR_DE)) != CHCR_DE || (this->dmac.dmaor & 7) != 1) return false;
		const uint8_t* b = this->internalRegs.data();
		const uint8_t scr = b[SCI_SCR], ssr = b[SCI_SSR];
		switch(this->dmac.drcr[channel])
		{
			case DRCR_RXI:
				return (scr & SCR_RIE) && (ssr & SSR_RDRF) && this->dmac.sar[channel] == SCI_RDR_ADDRESS;
			case DRCR_TXI:
				return (scr & SCR_TIE) && (scr & SCR_TE) && (ssr & SSR_TDRE) && this->dmac.dar[channel] == SCI_TDR_ADDRESS;
		}
		return false;
	}

	// Serves the requests that stand, channel 0 first (the fixed priority, 9.3.3, p. 249).
	//? Round-robin (DMAOR's PR) between the two channels is not modelled for them.
	// It ends: an RXI transfer takes RDRF down, and a TXI one leaves TDRE at 0 once TSR is busy.
	void Sh2::_dmaSci()
	{
		while(true)
		{
			const int channel = this->_dmaSciAsks(0) ? 0 : this->_dmaSciAsks(1) ? 1 : -1;
			if(channel < 0) return;
			this->_dmaTransfer(channel, true);
			this->_onchipLines();   // the flag's line is down, and the channel's may be up
			this->idle = false;     // memory or SSR changed under a proven idle loop
		}
	}

	void Sh2::_dmaTransfer(int channel, bool sciRequest)
	{
		const uint32_t chcr = this->dmac.chcr[channel];
		if(this->bus.alertHook && !(chcr & 0x2))
		{
			const uint32_t to = this->dmac.dar[channel] & 0x07FFFFFF;
			if(to >= 0x05C00000 && to < 0x05C80000)
			{
				// TS (CHCR bits 11-10, p. 232): 1, 2 and 4 bytes a count, 16 as four counts of 4.
				const uint32_t ts = (chcr >> 10) & 3;
				this->bus.alertHook("dma-write", to, this->dmac.tcr[channel] * (ts == 0 ? 1u : ts == 1 ? 2u : 4u), "SH-2 DMAC");
			}
		}
		if(!(chcr & 0x2))   // TE off: there is transfer left to do
		{
			// SM (bits 13-12) and DM (bits 15-14): 0 = fixed, 1 = increment, 2 = decrement.
			int incSrc = 0, incDst = 0;
			switch(chcr & 0x3000) { case 0x1000: incSrc = 1; break; case 0x2000: incSrc = -1; break; }
			switch(chcr & 0xC000) { case 0x4000: incDst = 1; break; case 0x8000: incDst = -1; break; }

			// TS (bits 11-10): 0 = byte, 1 = word, 2 = long, 3 = 16-byte block (by longs).
			const int ts = (chcr >> 10) & 0x3;
			int width = (ts == 0) ? 1 : (ts == 1) ? 2 : 4;
			incSrc *= width; incDst *= width;

			uint32_t sar = this->dmac.sar[channel];
			uint32_t dar = this->dmac.dar[channel];
			const uint32_t cnt = this->dmac.tcr[channel];
			uint32_t left = 0;
			// A request of the SCI's moves one unit (#352); TCR 0 stands for 16,777,216 (9.2.3, p. 236).
			const uint32_t units = sciRequest ? 1 : cnt;
			if(sciRequest) left = (cnt - 1) & 0x00FFFFFF;
			const bool fromRdr = sciRequest && this->dmac.drcr[channel] == DRCR_RXI;
			const bool toTdr = sciRequest && !fromRdr;
			// The CD block's board (#313): each of the transfer's accesses of it runs it to that access's cycle, and a
			// data port access the FIFO can't serve holds the DMAC, and this CPU with it, until DREQ1's unit (Bus::slotWait).
			//? The DMAC's own cycles are not modelled (above): the accesses fall at the instruction that started it, one
			//? after another's wait. Whether the CPU goes on from its cache meanwhile (cycle steal) isn't either.
			const auto boardWait = [this](uint32_t addr, uint32_t size, bool write)
			{
				const BusWaits* w = this->bus.waits;
				if(!w || !w[(addr & 0x07FFFFFF) >> 16].board) return;
				const int64_t now = this->cycles * 100 + this->busWait;
				this->busWait += this->bus.slotWait(addr, static_cast<uint32_t>(size), write, now + this->busClock * 100);
			};
			for(uint32_t i = 0; i < units; i++)
			{
				// Table 4.6 holds for the DMAC as bus master too (16-byte transfers are longword accesses,
				// note 2). The transfer with the error is still made, read and write, and SAR, DAR and TCR
				// count it; then AE is set and the DMAC stops (9.2.7, p. 243; p. 283) and the CPU takes the
				// DMA address error, vector 10, at its next instruction boundary (#16).
				const bool errs = accessErrs(sar, static_cast<uint32_t>(width)) || accessErrs(dar, static_cast<uint32_t>(width));
				boardWait(sar, static_cast<uint32_t>(width), false);
				boardWait(dar, static_cast<uint32_t>(width), true);
				if(sciRequest)
				{
					// RDR and TDR are on the chip, not on the bus (#352).
					uint8_t* b = this->internalRegs.data();
					const uint8_t v = fromRdr ? b[SCI_RDR] : this->bus.readByte(sar);
					if(this->ubc.dma)
					{
						this->_ubcCycle(sar, 1, false, false, true, v);
						this->_ubcCycle(dar, 1, true, false, true, v);
					}
					const uint8_t flag = fromRdr ? SSR_RDRF : SSR_TDRE;
					if(!toTdr) this->bus.writeByte(dar, v);
					else b[SCI_TDR] = v;
					b[SCI_SSR] &= static_cast<uint8_t>(~flag);
					this->sci.flagsRead &= static_cast<uint8_t>(~flag);
					// TSR free takes TDR at once, as when the CPU clears TDRE.
					if(toTdr && this->sci.tsrUntil == 0 && this->_sciMaySend()) this->_sciLoadTsr(this->cycles);
				}
				else if(this->ubc.dma)
				{
					// The DMAC's read and write are peripheral cycles for the UBC (6.2.3, p. 112; #67), each a
					// data access of the transfer's size (the size the CPU/DMAC data access operand
					// specifies, p. 113).
					const uint32_t v = (width == 1) ? this->bus.readByte(sar) : (width == 2) ? this->bus.readWord(sar) : this->bus.readLong(sar);
					this->_ubcCycle(sar, static_cast<uint32_t>(width), false, false, true, v);
					this->_ubcCycle(dar, static_cast<uint32_t>(width), true, false, true, v);
					if(width == 1)      this->bus.writeByte(dar, v);
					else if(width == 2) this->bus.writeWord(dar, v);
					else                 this->bus.writeLong(dar, v);
				}
				else if(width == 1) this->bus.writeByte(dar, this->bus.readByte(sar));
				else if(width == 2) this->bus.writeWord(dar, this->bus.readWord(sar));
				else                 this->bus.writeLong(dar, this->bus.readLong(sar));
				sar = (sar + incSrc);
				dar = (dar + incDst);
				if(errs)
				{
					left = cnt - i - 1;
					if(!(this->dmac.dmaor & DMAOR_AE)) this->dmac.dmaorRead &= static_cast<uint8_t>(~DMAOR_AE);   // raised: not read (#140)
					this->dmac.dmaor |= DMAOR_AE;
					this->aeDma = true;
					if(this->bus.alertHook) this->bus.alertHook("dma-bad-transfer", sar - incSrc, width, "an SH-2 DMAC address error");
					if(this->alertAddressError != Alert::Off)
					{
						char head[128];
						std::snprintf(head, sizeof head, "DMA address error: channel %d, %d-byte transfer from 0x%08X to 0x%08X",
							channel, width, sar - incSrc, dar - incDst);
						this->_warn(head);
					}
					break;
				}
			}
			this->dmac.sar[channel] = sar;
			this->dmac.dar[channel] = dar;
			this->dmac.tcr[channel] = left;
			// TE remains clear when the transfer halts due to an NMI interrupt or a DMA address error
			// (9.2.4, p. 240), unless the transfer with the error was the last one (p. 283).
			if(left != 0) return;
		}

		// TE: transfer finished. It was 0 (the channel only runs with TE at 0): it has not been read as 1 yet (#140).
		this->dmac.teRead[channel] = false;
		this->dmac.chcr[channel] |= CHCR_TE;
		// IE (bit 2): the transfer end interrupt, a line held while TE and IE are 1 (#94). The level comes from IPRA
		// (bits 11-8) and the vector from the channel's VCRDMA.
		this->_onchipLines();
	}

	// Division overflow: sets OVF, and with OVFIE the OVFI line holds (#94). The level comes from IPRA (bits 15-12),
	// which lives in the on-chip area (0xFFFFFEE2).
	void Sh2::_divOverflow()
	{
		this->divu.dvcr |= DVCR_OVF;
		this->_onchipLines();
	}

	// The DIVU's datapath, the two divisions' (#205). The 32/32 division is the 64/32 one on DVDNT sign-extended: a
	// DVDNT write puts the value in DVDNTL and its sign in all of DVDNTH (10.2.2, p. 290; 10.2.5, p. 291), and the
	// console's run of #205 read DVDNT and DVDNTL equal after every division.
	//
	// Overflow: a divisor of 0, or the dividend's magnitude in ones' complement (the dividend itself when positive,
	// ~dividend when negative) at or past 2^31 times the divisor's magnitude. The manual says the results fall
	// outside what signed 32-bit values can represent, and two negatives with the maximum quotient and a remainder
	// (10.3.3, p. 293); the console's run (sh2_divu, 08-12-2026, folder `B-519 divu 904837a`, all 15 rows, its SUM
	// 571865D6) disagrees at three points, and this rule gives all three:
	// - 2^31 / -1 in 64/32 overflows, though its quotient, -2^31, fits;
	// - H'80000000 / -1 in 32/32 doesn't, though its quotient, 2^31, doesn't fit: it wraps to H'80000000,
	//   remainder 0;
	// - two negatives whose quotient is H'7FFFFFFF with a remainder don't overflow.
	// Where this rule and Mednafen's (a quotient-range test with the second point as an exception) disagree, a
	// negative 64/32 dividend of exactly -2^31 times a positive divisor, the console sides with this rule: its run of
	// sh2_divu_edges (08-12-2026, folder `C-519 divuedges c610814`, SUM 95983909) left -2^31 / 1, -2^32 / 2 and
	// -2^33 / 4 at OVF 0, quotient H'80000000, remainder 0.
	//
	// On an overflow the unit runs DIVU_OVERFLOW_STEPS non-restoring steps on the 64-bit dividend, the divisor
	// aligned to its high word: subtract the divisor when the partial result's sign is the divisor's, add it when
	// not, then shift left by one with the quotient bit (1 when the new sign is the divisor's) into bit 0. DVDNTH is
	// the high word that leaves, and DVDNTL its low word with OVFIE at 1 (the console: FFFFFFFE, FFFFFFFC and
	// 0000000A on the rows that overflowed, 00000003 for 2^32 / -1 with OVFIE 1). The steps are Mednafen's
	// DIVU64_Partial's (emu/CREDITS.md); the console is what checked them.
	// A divisor of 0 goes through the same steps: sh2_divu_edges' rows 23-26 (64/32 and 32/32, OVFIE 0 and 1) gave
	// on the console the values they leave.
	void Sh2::_divide(uint64_t dividend)
	{
		const uint32_t divisor = this->divu.dvsr;
		const bool dividendNegative = (dividend >> 63) != 0;
		const bool divisorNegative = (divisor >> 31) != 0;
		const uint64_t ones = dividendNegative ? ~dividend : dividend;
		// H'80000000's magnitude is 2^31: in 64 bits it doesn't wrap.
		const uint64_t magnitude = divisorNegative ? static_cast<uint64_t>(~divisor) + 1 : divisor;

		if(divisor != 0 && (ones >> DIVU_QUOTIENT_BITS) < magnitude)
		{
			// No overflow. -2^63 always overflows above (its ~ is 2^63-1), so the host's division can't trap on
			// -2^63 / -1. Both truncate toward zero, as the console's rows that fit. A quotient of 2^31 (a negative
			// dividend of exactly 2^31 times a negative divisor) wraps to H'80000000, as the console's 32/32 row.
			const int64_t a = static_cast<int64_t>(dividend);
			const int64_t b = static_cast<int32_t>(divisor);
			this->divu.dvdntl = static_cast<uint32_t>(a / b);
			this->divu.dvdnth = static_cast<uint32_t>(a % b);
		}
		else
		{
			const uint64_t aligned = static_cast<uint64_t>(divisor) << 32;
			uint64_t partial = dividend;
			bool sign = dividendNegative;
			for(int32_t step = 0; step < DIVU_OVERFLOW_STEPS; step++)
			{
				partial = (sign == divisorNegative) ? partial - aligned : partial + aligned;
				sign = (partial >> 63) != 0;
				partial = (partial << 1) | ((sign == divisorNegative) ? 1u : 0u);
			}
			this->divu.dvdnth = static_cast<uint32_t>(partial >> 32);
			if(this->divu.dvcr & DVCR_OVFIE) this->divu.dvdntl = static_cast<uint32_t>(partial);
			else this->divu.dvdntl = (dividendNegative != divisorNegative) ? DIVU_DVDNTL_MINUS : DIVU_DVDNTL_PLUS;
			this->_divOverflow();
		}
		this->divu.dvdntul = this->divu.dvdntl;
		this->divu.dvdntuh = this->divu.dvdnth;
	}

	// DIVU: 32/32 division (triggered by writing DVDNT): the dividend sign-extended into DVDNTH. Quotient -> DVDNTL
	// (DVDNT reads it), remainder -> DVDNTH.
	void Sh2::divide32(int32_t dividend)
	{
		this->_divide(static_cast<uint64_t>(static_cast<int64_t>(dividend)));
	}

	// DIVU: 64/32 division (triggered by writing DVDNTL). The dividend is DVDNTH:DVDNTL, signed, put together
	// unsigned (in C++17 a signed shift of DVDNTH's bit 31 into bit 63 is undefined). Quotient -> DVDNTL,
	// remainder -> DVDNTH.
	void Sh2::divide64(int32_t low)
	{
		this->_divide((static_cast<uint64_t>(this->divu.dvdnth) << 32) | static_cast<uint32_t>(low));
	}
// ---- from fix_g.cpp.txt ----
// step()'s work before the fetch: the timers' first cycle, the address errors that wait, the NMI and the interrupts,
// a halted, sleeping or idle CPU, and a fetch that errs. -1 when an instruction is to be fetched at the PC, else
// what step() returns.
SH2_STEP_INLINE int32_t Sh2::_stepBegin(StepFrame& frame)
{
	// The FRT runs on the CPU clock, and it goes BEFORE everything for two reasons:
	// 1) It does NOT stop in SLEEP: the CPU halts
	//    right after SLEEP executes, but the on-chip peripheral
	//    modules keep clocking while sleeping. An output compare or
	//    the FRC overflow are among the few things that can WAKE the CPU, so
	//    it has to keep counting even if below we exit through sleeping.
	// 2) Running it first, the interrupt it raises is handled in this same
	//    step() and not in the next one.
	this->_timersRun(1);
	// The WDT goes next to the FRT for the same two reasons. It is another on-chip module,
	// so it does not stop in SLEEP either: all on-chip peripherals keep running in sleep
	// mode, with no exception, and the interval mode's ITI
	// is one of the things that can WAKE the CPU. Careful with STANDBY,
	// which is something else: there everything does stop, but to enter standby the hardware
	// requires TME=0 (the chip cannot enter standby with the TME bit still set to
	// 1), so the WDT is already stopped by TME before entering.
	// The BSC's refresh timer (#77) is one more on-chip module, and its CMI can wake the CPU as well.
	// The SCI's character that ended by now, so its interrupt is asked at its own cycle (#138) and not when the
	// program next reads SSR. The receiver's samples (#348) are in the same figure: one comparison for both, against
	// INT64_MAX with nothing going out or coming in.
	if(this->cycles >= this->sciDue) this->_sciPutToDay();
	// The exceptions taken from here on count with the instruction for the timers (below, `cost`).
	frame.cyclesStart = this->cycles;

	// Address errors go before NMI and the interrupts (table 4.1, p. 65): the one an instruction (or its delay
	// slot, or the exception it took) made is taken here, at a boundary (#16), once the instructions the console
	// completes after it have run (#44). While it waits, nothing else is accepted (_aeWaits).
	frame.aeWaits = this->_aeWaits();
	// The instruction before this boundary was an LDC, STC, LDS or STS: no interrupt is accepted here, the NMI, the
	// requests and the user break among them, and each waits for the next boundary; address errors are accepted
	// (SH7604 hardware manual 4.6.2 and table 4.10, p. 75; 6.3.2 items 3 and 4, p. 121; #149). It is this boundary's
	// alone, so it is taken down here whatever follows. A delayed branch and its slot are one step, so nothing is
	// accepted between them already (4.6.1).
	const bool held = this->irqHold;
	this->irqHold = false;
	// A CPU marked idle would spend this step without running the instruction the hold waits for.
	if(held && (this->nmiPending || this->irqLevelMax > static_cast<int32_t>((this->sr >> 4) & 0xF))) this->idle = false;
	if(!frame.aeWaits)
	{
		if(this->aeCpu || this->aeDma) this->_takeAddressErrors();

		// The NMI goes FIRST and IMASK does not filter it: it is the only one that can bring the
		// CPU out of a SLEEP done with IMASK at 15 (see requestNmi).
		if(!held && this->nmiPending)
			this->_serveNmi();
		// Serve the pending interrupt with the HIGHEST level above IMASK, and within a level the first in table 5.4's
		// default priority (IrqSource's order; 5.2.5, p. 86: equal levels keep that default order).
		else if(!held && this->irqLevelMax > static_cast<int32_t>((this->sr >> 4) & 0xF))
		{
			const uint32_t imask = (this->sr >> 4) & 0xF;
			int best = -1; uint32_t bestLevel = imask;
			for(size_t i = 0; i < this->irqPending.size(); i++)
			{
				const auto& q = this->irqPending[i];
				if(static_cast<uint32_t>(q.level) > bestLevel || (best >= 0 && static_cast<uint32_t>(q.level) == bestLevel && q.source < this->irqPending[best].source))
				{
					bestLevel = q.level; best = (int)i;
				}
			}
			if(best >= 0)
			{
				const auto irq = this->irqPending[best];
				// An on-chip module's request is its line: it stays while the flag and the enable bit hold, and is
				// taken again once the mask is below its level (#94). The others leave when they are taken.
				if(irq.source < IRQ_DIVU)
				{
					this->irqPending.erase(this->irqPending.begin() + best);
					// Recalculate the maximum: the highest one was just removed. It is O(n) but
					// happens once per interrupt served, not per step.
					this->_irqMaxRecalc();
				}
				// An external one's vector comes from the chip that asked, which takes it as its acknowledge (#107)
				if(irq.source == IRQ_EXTERNAL) this->bus.externalInterruptTaken(*this, irq.vector);
				this->_serveInterrupt(irq.level, irq.vector, irq.source == IRQ_EXTERNAL);
			}
		}
		// An interrupt stacked with SP off a multiple of four: its address error starts the moment
		// the current exception handler finishes (4.8.3, p. 77).
		if(this->aeCpu || this->aeDma) this->_takeAddressErrors();
	}
	// The counters (#229, #292): the exception handling taken at this boundary goes to the address it landed on.
	Sh2Counters* const k = counters[this->slave];
	if(k && this->cycles != frame.cyclesStart) k->exception(this->pc, static_cast<uint64_t>(this->cycles - frame.cyclesStart));

	if(this->halted)
	{
		if(k) k->idled(this->pc, static_cast<uint64_t>(this->cycles - frame.cyclesStart));
		return 0;
	}
	// A sleeping CPU spends the cycle the FRT and the WDT just ran: its clock stays alive during SLEEP (peripheral
	// modules keep operating while the CPU sleeps), and `cycles` is that clock. Returning without the cycle left
	// the counter one behind the timers at every step a sleeping CPU took, i.e. at every FRT event a dry jump
	// (runDry) stops on: -17 cycles over 80 fields of field_length 0.3.0 in 320 mode (#84). The same as an idle
	// CPU below. //ok, 28-11-2026 (#84)
	if(this->sleeping){ this->cycles++; if(k) k->idled(this->pc, static_cast<uint64_t>(this->cycles - frame.cyclesStart)); return 1; }

	// Idle skip: in a spin loop confirmed idle, spinning is a no-op (same state, no
	// writes). The timers and IRQs already ran above, so the CPU spends the cycle
	// without executing the loop. this.idle is cleared every chunk (stepsBlock) and when serving an IRQ.
	if(this->idle){ this->cycles++; if(k) k->idled(this->pc, static_cast<uint64_t>(this->cycles - frame.cyclesStart)); return 1; }

	// The PC is recorded BEFORE the fetch: that way the second to last in the history is the
	// instruction that jumped into nothing, and the last one the first opcode of zeros.
	// The UBC's break on an instruction fetch (#67): the instruction at the PC is about to be fetched and run,
	// so its address goes past the comparator, and a break before execution is taken here.
	if(this->ubc.fetch) this->_ubcFetch(frame.aeWaits || held);

	if(this->tracing){ this->histPc[this->histIdx] = (int32_t)this->pc; this->histIdx = (this->histIdx + 1) & 15; }

	const uint32_t pcBefore = this->pc;
	frame.pcBefore = pcBefore;
	// An instruction fetched from an odd address or from the on-chip peripheral modules is an address
	// error (table 4.6, p. 71): nothing is executed and the error is taken at once.
	//? The PC stacked is the address that could not be fetched, the address where the instruction that
	//? follows the last one executed would have begun (4.3.2, p. 72); the manual says no more for a
	//? fetch, so it waits for the console (#16).
	//? The rest of the I/O area (H'E0000000-H'FFFFFDFF) is reserved space (table 7.3, p. 135): a fetch
	//? there is not in table 4.6 and is let through.
	//? A late error still waiting (#44) is taken here with the fetch's: no instruction can complete. Not measured.
	if((pcBefore & 1) || pcBefore >= ONCHIP_PERIPHERAL_BASE)
	{
		this->_addressError(pcBefore, 2, "instruction fetch", AE_LATE_NOW);
		this->aeLate = 0;
		this->aeNext = false;
		if(this->aeCpu || this->aeDma) this->_takeAddressErrors();
		const uint32_t cost = (uint32_t)(this->cycles - frame.cyclesStart);
		if(cost > 1)
		{
			this->_timersRun(cost - 1);
		}
		// The fetch's address error is exception handling, at the handler it lands on; the step runs no instruction.
		if(k){ k->exception(this->pc, cost - k->stepGiven); k->idled(pcBefore, cost); }
		return 1;
	}
	return -1;
}

// step()'s fetch, through the instruction cache.
SH2_STEP_INLINE uint16_t Sh2::_stepFetch()
{
	const uint16_t op = this->readInstr(this->pc);   // through the instruction cache (or directly if it is off)
	this->pc = (this->pc + 2) & 0xFFFFFFFF;
	return op;
}

// step()'s work after the instruction: the late address errors, the instruction's states (SH2_CYCLES), the timers'
// rest, the idle loop's detection.
SH2_STEP_INLINE void Sh2::_stepEnd(const StepFrame& frame, uint16_t op)
{
	this->_aeCount(frame.aeWaits);
	// A CCR write with no fetch of another longword after it lands after CCR_LAND_CAP instructions.
	if(this->ccrPending != 0)
	{
		for(uint32_t k = 0; k < this->ccrPending; k++) this->ccrQueue[k].left--;
		while(this->ccrPending != 0 && this->ccrQueue[0].left == 0) this->_ccrLand();
	}
	// REAL cost of the instruction (see SH2_CYCLES above), not a fixed 1. The
	// conditionals that branch add their extra from group8(), so here the table is read
	// AFTER executing: if it were added before, group8's += would be overwritten.
	this->cycles += SH2_CYCLES[op & 0xFFFF];
	// What the bus held the CPU in it (#23), counted by the timers with the rest: its whole cycles, the hundredths
	// left carried to the next instruction.
	const uint32_t held = this->busWait + this->busCarry;
	this->cycles += held / 100;
	this->busCarry = held % 100;
	this->busWait = 0;
	// The FRT and the WDT count the instruction's cycles, not one per instruction (#17). One was
	// advanced at the start of step(), so the rest goes here, with the extra cycles of a taken
	// branch (group 8) that execute() adds.
	//? One cycle before the instruction and the rest after it: where inside the instruction the
	//? real timers tick is not measured.
	const uint32_t cost = (uint32_t)(this->cycles - frame.cyclesStart);
	this->_timersRun(cost - 1);
	// The counters (#229, #292): the step's cycles, less what its exception or its slot already took, are the
	// instruction's.
	if(Sh2Counters* k = counters[this->slave]) k->ran(frame.pcBefore, cost);

	// Idle loop detection: if it was a short branch BACKWARD (delta <= 16 bytes, a
	// loop of <= 8 instructions) and the complete architectural state was IDENTICAL to that of
	// the previous pass through the same target, WITHOUT having written memory, the loop is not
	// progressing -> it is provably idle (not a heuristic) and we mark it to skip it.
	const uint32_t delta = (frame.pcBefore - this->pc) & 0xFFFFFFFF;
	// Limit of the back-branch we consider an idle loop: 44 bytes (<= 22 instructions).
	// Proven transparent (final state hash IDENTICAL at 16, 32 and 44 in the 5 games):
	// _snapEqual() gates EVERY skip, so a larger limit only enables skipping
	// slightly longer loops, it never skips too much. At 32 the 24-byte spin-wait of the
	// SF Alpha's slave falls into the idle-skip (Sebas: "+100%").
	// At 44 the DAYTONA's slave one falls in too, which measures 42 bytes (0x6034f34-0x6034f5e, 8
	// instructions) and spun 40,680 times per frame -325,437 steps- burning 27.7%
	// of the frame to do nothing. Measured interleaved A/B with the minimum of each branch:
	//    daytona +46.4%   sonic +0.4%   rally -0.1%   sfa -2.5%
	// The SF Alpha's -2.5% is the real price: more back-branches qualify, i.e. more
	// calls to _snapEqual() (22 registers) in loops that are NOT idle. It is paid because
	// it is on the order of the noise and on the other side there are 46 points.
	//? Do NOT raise it "just in case": at 64 the SF Alpha sinks -29.1% from that same cost,
	//? and the Daytona gains nothing more (its loop already fits in 44). The limit is raised when
	//? there is a measured loop that does not fit, not before.
	if(this->countedWatch) this->_countedWatch(frame, op, held);
	if(delta != 0 && delta <= 44)
	{
		if(this->pc == this->idleBackPC && !this->writeOnWrap && !this->readInternalReg && this->_snapEqual())
			this->idle = true;
		else { this->_countedPass(op); this->idleBackPC = (int32_t)this->pc; this->_saveSnap(); }
		this->writeOnWrap = false;
		this->readInternalReg = false;
	}
}

int32_t Sh2::step()
{
	StepFrame frame;
	const int32_t early = this->_stepBegin(frame);
	if(early >= 0)
		return early;
	const uint16_t op = this->_stepFetch();
	this->executing = true;
	this->execute(op);
	this->executing = false;
	this->_stepEnd(frame, op);
	return 1;
}

int32_t Sh2::stepBegin(StepFrame& frame) { return this->_stepBegin(frame); }
uint16_t Sh2::stepFetch() { return this->_stepFetch(); }
void Sh2::stepEnd(const StepFrame& frame, uint16_t op) { this->_stepEnd(frame, op); }

// ------------------------------------------------------------------------------
// DRY RUN: spend in one go the cycles in which the CPU is not going to do ANYTHING.
//
// Measured on 25-07-2026 with diag/instr-per-frame.mjs: 58-74% of the master's steps
// are IDLE-SKIP (the SF Alpha's slave, 97%). In the Rally that is ~235,000 passes per
// frame that enter step(), run two timers ONE cycle at a time, check for an IRQ, charge
// one cycle and leave. The useful work of those passes is "let time go by".
//
// Here we compute HOW MANY cycles can go by without anything in the chip changing state, and
// charge them in one go. It is transparent BY CONSTRUCTION, not by luck: the cap is the
// cycle BEFORE the next tick that could do something observable, so inside the
// jump there is no event to miss. The tick itself is still executed by step(),
// on its exact cycle and through the usual path.
//
// Returns the cycles skipped (0 = nothing to skip, keep going step by step).
// It can only be called by someone who knows the CPU is not going to execute instructions: idle
// (spin-loop proven by _snapEqual) or sleeping (SLEEP waiting for an IRQ).
int32_t Sh2::runDry(int32_t cyclesMax)
{
	const int32_t k = this->_dryCap(cyclesMax);
	if(k <= 0) return 0;
	this->_dryPass(k);
	return k;
}

// The cycles that can go by, cyclesMax at most, before anything but the time changes: 0 when step() has something to do.
int32_t Sh2::_dryCap(int32_t cyclesMax)
{
	if(cyclesMax <= 0) return 0;
	// With something pending to serve NOTHING is skipped: step() handles that right away,
	// and besides it is what brings the CPU out of idle or SLEEP.
	if(this->nmiPending) return 0;
	if(this->aeCpu || this->aeDma) return 0;   // an address error waits for step() too (#16)
	// BUT "pending" is NOT "there is something in the queue": it is that there is something that can be SERVED.
	// The SAME criterion as step() a few lines above —level > IMASK— is used, and not one
	// of its own, because any difference between the two jams this again.
	//
	// THE BUG IT FIXES (27-07-2026, Sebas sent it for review): looking at irqPending.length
	// alone SELF-BLOCKS with a masked IRQ. Measured on the Rally's master: the queue
	// stays with levels 14 and 15 while SR has IMASK at 15, i.e. NEITHER of the
	// two exceeds the mask and step() is never going to serve them. With the old check,
	// 100% of the 17,845,320 calls over 40 frames left through here without even evaluating
	// the jump: the CPU stayed marked idle, step() came in through its early-return and left, and
	// the runFrame loop called it 446,919 TIMES PER FRAME to spend one cycle
	// each time.
	//
	// Jumping with masked IRQs in the queue is correct: in a dry run NO code is executed,
	// so SR does not change and those IRQs remain unservable for the whole jump.
	// The ones that could appear in the middle are those of the on-chip timers, and the jump is already
	// capped at their next event (the FRT/WDT calculation below); external ones
	// arrive through requestInterrupt and at most wait as long as the chunk lasts, same as today.
	// The check goes against irqLevelMax (cached) and NOT by walking the queue: this path
	// runs millions of times per frame and walking it cost -8.5% in the SF Alpha,
	// so the fix was eating its own gain.
	if(this->irqLevelMax > ((int32_t)((this->sr >> 4) & 0xF))) return 0;

	uint32_t k = cyclesMax;
	if(this->timersLeft == 0) this->_timersPlan();
	if(this->timersLeft - 1 < k) k = this->timersLeft - 1;

	// SCI (#31): the end of a character raises TDRE or TEND, which a loop polling SSR is waiting for,
	// so it is an event like the timers' and the jump stops on the cycle before it. Without the cap the
	// poll loop is idle (SSR's value doesn't change while the character goes out) and the jump went
	// past the end up to the chunk's, so the program wrote its next character late. It is brought up
	// to date first: the state depends only on the cycle (_sciPutToDay), and a character that ended
	// with nobody polling would otherwise stop every jump until somebody read SSR.
	// The receiver's sample (#348) is such an event too.
	const bool wasIdle = this->idle;
	this->_sciPutToDay();
	if(wasIdle && !this->idle) return 0;   // a character came in: the loop runs again
	// An end it just found may have asked for an interrupt (#138), and that is step()'s.
	if(this->irqLevelMax > ((int32_t)((this->sr >> 4) & 0xF))) return 0;
	if(this->sciDue != INT64_MAX)
	{
		const int64_t until = this->sciDue - this->cycles - 1;   // > 0 after _sciPutToDay, or 0
		if(until < static_cast<int64_t>(k)) k = static_cast<uint32_t>(until);
	}

	return static_cast<int32_t>(k);
}

// k cycles go by, no more than _dryCap's.
void Sh2::_dryPass(uint32_t k)
{
	// The time that goes by holds instructions a spinning CPU would have run: the hold of the last one is over (#149).
	this->irqHold = false;
	// The timers advance anyway (they keep counting in SLEEP: the built-in peripheral
	// modules remain active even during sleep mode). With the cap above, none of them
	// reaches a tick with consequences inside this block.
	this->_timersRun(k);
	this->cycles += k;
	if(Sh2Counters* counters_ = counters[this->slave]) counters_->idled(this->pc, k);   // #229, #292
}

// ---------- The wait that counts its looks ----------
// Janus's slave waits for work polling ICF, and once in 256 looks reads another flag through the bus, so that its wait
// doesn't hold the master's. It counts them down with DT: no two passes leave the same state, the idle proof above never
// holds, and the slave ran its wait whole, 219,000 instructions a field of the 290,000 it runs (driver1-saturn, #372).
// The pass is as provable: all it does is take 1 from a register nothing else of it reads. Unlike the idle skip,
// which spends cycles standing on the loop's first instruction, whole passes are taken here, so the CPU leaves the wait on
// the instruction and the cycle it would have.

// An instruction a counted wait may have, reg being the register it counts in: none that reads or writes reg but its DT,
// and no access but FTCSR's byte, which no bus carries and which changes by an event only (_isInternalCounter).
bool Sh2::_countedAllowed(uint16_t op, int32_t reg) const
{
	const int32_t n = (op >> 8) & 0xF, m = (op >> 4) & 0xF;

	if(op == 0x0009) return true;                                     // NOP
	switch(op & 0xFF00)
	{
		case 0x8900: case 0x8B00: case 0x8D00: case 0x8F00: return true;	// BT, BF, BT/S, BF/S
		case 0x8800: case 0xC800: return reg != 0;                       // CMP/EQ #imm,R0; TST #imm,R0
		case 0x8400:                                                     // MOV.B @(disp,Rm),R0
			return reg != 0 && m != 0 && m != reg && static_cast<uint32_t>(this->r[m]) + (op & 0xF) == FTCSR_ADDRESS;
	}
	switch(op & 0xF0FF)
	{
		case 0x4010: case 0x4011: case 0x4015: return (op & 0xFF) == 0x10 ? n == reg : n != reg;	// DT; CMP/PZ; CMP/PL
	}
	if((op & 0xF00F) == 0x2008) return n != reg && m != reg;           // TST Rm,Rn
	if((op & 0xF00F) == 0x6000)                                        // MOV.B @Rm,Rn
		return n != reg && m != reg && n != m && static_cast<uint32_t>(this->r[m]) == FTCSR_ADDRESS;
	return false;
}

// Each instruction of a watched pass, once run.
void Sh2::_countedWatch(const StepFrame& frame, uint16_t op, uint32_t held)
{
	if(!this->countedClean) return;
	if(this->countedSteps < this->countedEnds.size()) this->countedEnds[this->countedSteps] = static_cast<int32_t>(this->cycles - this->countedFrom);
	this->countedSteps++;
	if((op & 0xF0FF) == 0x4010) this->countedDts++;
	// Run in line but for the branch that closes the pass, which has no slot: what a slot held isn't seen here
	const bool inLine = this->pc == ((frame.pcBefore + 2) & 0xFFFFFFFF);
	const bool closes = static_cast<int32_t>(this->pc) == this->idleBackPC && ((op & 0xFD00) == 0x8900);
	// A whole cycle of the bus's: something of the pass went out to it
	if(held >= 100 || !(inLine || closes) || !this->_countedAllowed(op, this->countedReg)) this->countedClean = false;
}

// A short backward branch whose pass wasn't idle: whether it was one of a counted wait, against _saveSnap's state.
void Sh2::_countedPass(uint16_t op)
{
	int32_t reg = -1;

	if(this->pc == static_cast<uint32_t>(this->idleBackPC) && !this->writeOnWrap && !this->readInternalReg && (op & 0xFD00) == 0x8900)
		reg = this->_snapCounted();
	const int64_t cost = this->cycles - this->countedFrom;
	this->counted = reg >= 0 && this->countedWatch && this->countedClean && reg == this->countedReg && this->countedDts == 1 &&
		this->countedSteps <= this->histPc.size() &&
		cost == this->countedCost && this->busCarry == this->countedCarry;
	this->countedWatch = this->countedClean = reg >= 0;
	this->countedReg = reg;
	this->countedDts = 0;
	this->countedPass = this->countedSteps;
	this->countedSteps = 0;
	this->countedCost = cost;
	this->countedCarry = this->busCarry;
	this->countedFrom = this->cycles;
}

// The one register that went down by 1 since _saveSnap, with the rest as it was; or -1.
int32_t Sh2::_snapCounted() const
{
	const auto& s = this->idleSnap;
	int32_t reg = -1;

	for(int32_t k = 0; k < 16; k++)
	{
		if(s[k] == this->r[k]) continue;
		if(reg >= 0 || static_cast<uint32_t>(s[k]) - 1u != static_cast<uint32_t>(this->r[k])) return -1;
		reg = k;
	}
	return (s[16] == (int32_t)this->sr && s[17] == (int32_t)this->gbr && s[18] == (int32_t)this->vbr && s[19] == (int32_t)this->pr &&
		s[20] == this->mach && s[21] == this->macl) ? reg : -1;
}

int32_t Sh2::runCounted(int32_t cyclesMax, int32_t quietMax)
{
	// Once a proof: the pass that comes next runs, and proves it again
	this->counted = false;
	// What the slave's turn left the master to wait (#378) goes with the next instruction
	if(this->busWait != 0) return 0;
	// A user break channel that matched one of the pass's cycles matched in the ones before too: its flag is up, and an
	// interrupt it asked for is _dryCap's to see
	if(accessHook) return 0;
	const int64_t cost = this->countedCost;
	// The pass that takes the register to 0 leaves the loop: it is run
	const int64_t left = static_cast<uint32_t>(this->r[this->countedReg]) - 1u;
	int64_t cap;
	if(quietMax > 0 && this->busAhead() == 0 && this->busRanDone == this->busRan.size())
	{
		// A pass more, for the one quietMax ends in
		cap = this->_dryCap(static_cast<int32_t>(quietMax + cost));
		this->countedHead = this->cycles;
		this->countedQuiet = this->cycles + std::min<int64_t>(cap / cost, left) * cost;
		cap = std::min<int64_t>(cap, cyclesMax);
	}
	else cap = this->_dryCap(cyclesMax);
	const int64_t passes = std::min<int64_t>(cap / cost, left);
	if(passes <= 0) return 0;
	const uint32_t k = static_cast<uint32_t>(passes * cost);
	this->_dryPass(k);
	this->r[this->countedReg] = static_cast<int32_t>(static_cast<uint32_t>(this->r[this->countedReg]) - static_cast<uint32_t>(passes));
	this->idleSnap[this->countedReg] = this->r[this->countedReg];
	// The trail of PCs as the passes would have left it: its last countedPass are the pass's
	if(this->tracing)
	{
		this->histIdx = static_cast<int32_t>(this->countedTrail(this->histPc, static_cast<uint32_t>(this->histIdx), passes) &
			(this->histPc.size() - 1));
	}
	this->countedFrom = this->cycles;
	return static_cast<int32_t>(k);
}

int64_t Sh2::countedStop(int64_t at) const
{
	const int64_t pass = (at - this->countedHead) / this->countedCost, into = (at - this->countedHead) % this->countedCost;
	int64_t end = 0;
	for(uint32_t k = 0; end < into; k++) end = this->countedEnds[k];
	return this->countedHead + pass * this->countedCost + end;
}

// Snapshot of the complete architectural state (R0-15 + SR, GBR, VBR, PR, MACH, MACL).
// Unrolled on purpose: it is called on every short back-branch, it is a hot path.
void Sh2::_saveSnap()
{
	auto& s = this->idleSnap; auto& r = this->r;
	s[0]=r[0];s[1]=r[1];s[2]=r[2];s[3]=r[3];s[4]=r[4];s[5]=r[5];s[6]=r[6];s[7]=r[7];
	s[8]=r[8];s[9]=r[9];s[10]=r[10];s[11]=r[11];s[12]=r[12];s[13]=r[13];s[14]=r[14];s[15]=r[15];
	s[16]=(int32_t)this->sr; s[17]=(int32_t)this->gbr; s[18]=(int32_t)this->vbr; s[19]=(int32_t)this->pr; s[20]=this->mach; s[21]=this->macl;
}
// true if the current state is identical to the last snapshot: the CPU came back to the same exact
// point, so the loop did nothing observable in that pass.
bool Sh2::_snapEqual()
{
	const auto& s = this->idleSnap; auto& r = this->r;
	return s[0]==r[0]&&s[1]==r[1]&&s[2]==r[2]&&s[3]==r[3]&&s[4]==r[4]&&s[5]==r[5]&&s[6]==r[6]&&s[7]==r[7]&&
		s[8]==r[8]&&s[9]==r[9]&&s[10]==r[10]&&s[11]==r[11]&&s[12]==r[12]&&s[13]==r[13]&&s[14]==r[14]&&s[15]==r[15]&&
		s[16]==(int32_t)this->sr&&s[17]==(int32_t)this->gbr&&s[18]==(int32_t)this->vbr&&s[19]==(int32_t)this->pr&&s[20]==this->mach&&s[21]==this->macl;
}

// Executes the "delay slot" (instruction following a branch) and then jumps.
// At the moment the branch executes, this.pc points to the delay slot.
void Sh2::jumpDelayed(uint32_t dest)
{
	// The delay slot is an INSTRUCTION: it goes through the cache just like the normal fetch. Reading it
	// with readWord skipped the cache, and with that the SF Alpha's slave died anyway
	// even though its loop was cached (the bra came out of the cache but its delay slot was
	// read from memory already erased by the master).
	const uint32_t slotPc = this->pc;
	// The UBC's break on the slot's fetch (#67), before or after: the interrupt is raised ahead of the
	// first instruction it is then accepted on (6.3.2 items 3
	// and 4, p. 121), which is the branch's target: step() serves the request there.
	//? The PC stacked is then the target's: the break happens ahead of the instruction on which the
	//? following interrupt gets accepted, so the PC stored points at the break (6.3.5 item 1, p. 122),
	//? read as the address where the break is taken, not the slot's. The console is to say.
	if(this->ubc.fetch && !(slotPc & 1) && slotPc < ONCHIP_PERIPHERAL_BASE) this->_ubcCycle(slotPc, 2, false, true, false, 0);
	// The counters (#229, #292): what the bus holds the CPU for from the slot's fetch on is the slot's.
	const uint32_t busWaitBefore = this->busWait;
	const uint16_t slot = this->readInstr(this->pc);
	this->pc = (this->pc + 2) & 0xFFFFFFFF;
	// An instruction that rewrites the PC in a delay slot is an illegal slot instruction, like undefined
	// code there (4.5.3, p. 74; the list is note 2 of table 4.1, p. 65): it is not executed and the PC
	// stacked is the branch's target (table 4.11, p. 76). An address error of the slot (or of the branch)
	// waits: "neither address errors nor interrupts are accepted" after a delayed branch (4.6.1, p. 75), so
	// step() takes it with the PC at the target.
	// The slot is an instruction of its own for a late address error (#44): one the branch or an instruction
	// before it made counts it.
	const bool aePendingBefore = this->aeCpu;
	this->inSlot = true;
	if(rewritesPc(slot)) this->slotIllegal = true;
	else
	{
		this->execute(slot);   // undefined code there sets slotIllegal in illegal()
		// The slot is an instruction with its own execution states (SH7604 manual, tables 2.12-2.17, pp.35-41:
		// BRA's 2 states don't hold its slot's), and step() charges only the branch's. Before, every delayed
		// branch cost its slot's states less than on the console: cheviman/saturn-fullset#114's DT; NOP x4; BF/S; NOP loop, 8 cycles
		// by the tables, measured 7 (#52). Undefined code is charged here as step() charges it outside a slot.
		this->cycles += SH2_CYCLES[slot];
		// The slot is an instruction at its own address, with its states and the whole cycles of the bus time it
		// added; its branch keeps the hundredths, which _stepEnd carries with the step's.
		if(Sh2Counters* k = counters[this->slave]) k->slot(slotPc, SH2_CYCLES[slot] + (this->busWait - busWaitBefore) / 100);
	}
	this->inSlot = false;
	this->_aeCount(aePendingBefore);
	if(this->halted) return;   // a slot that hangs the CPU (TAS.B, #46) keeps its own PC
	this->pc = dest;
	if(this->slotIllegal)
	{
		this->slotIllegal = false;
		this->_illegal(slot, slotPc, VEC_SLOT_ILLEGAL, dest);
	}
}

// true for the instructions that rewrite the PC (note 2 of table 4.1, p. 65): JMP, JSR, BRA, BSR,
// RTS, RTE, plus BT, BF, TRAPA, BF/S, BT/S, BSRF and BRAF. Their codes: tables 2.16 and 2.17 (pp. 39-41).
static bool rewritesPc(uint16_t op)
{
	switch(op >> 12)
	{
		case 0xA: case 0xB: return true;                     // BRA, BSR
		case 0x8: return ((op >> 8) & 0x9) == 0x9;           // BT 1001, BF 1011, BT/S 1101, BF/S 1111
		case 0xC: return (op & 0xFF00) == 0xC300;            // TRAPA
		case 0x4: return (op & 0xF0DF) == 0x400B;            // JSR 0100mmmm00001011, JMP 0100mmmm00101011
		case 0x0: return op == 0x000B || op == 0x002B ||     // RTS, RTE
			(op & 0xF0DF) == 0x0003;                         // BSRF 0000mmmm00000011, BRAF 0000mmmm00100011
	}
	return false;
}
// ---- from fix_h.cpp.txt ----
void Sh2::execute(uint16_t op)
{
	switch(op >> 12)
	{
		case 0x0: group0(op); break;
		case 0x1: opMovLStoreDisp(op); break;   // MOV.L Rm, @(disp,Rn)
		case 0x2: group2(op); break;
		case 0x3: group3(op); break;
		case 0x4: group4(op); break;
		case 0x5: opMovLLoadDisp(op); break;    // MOV.L @(disp,Rm), Rn
		case 0x6: group6(op); break;
		case 0x7: opAddImm(op); break;          // ADD #imm, Rn
		case 0x8: group8(op); break;
		case 0x9: opMovWLoadPc(op); break;      // MOV.W @(disp,PC), Rn
		case 0xA: opBra(op); break;             // BRA disp
		case 0xB: opBsr(op); break;             // BSR disp
		case 0xC: groupC(op); break;
		case 0xD: opMovLLoadPc(op); break;      // MOV.L @(disp,PC), Rn
		case 0xE: opMovImm(op); break;          // MOV #imm, Rn
		default:
			illegal(op);
	}
}

// ---------- Group 0x0nnn ----------
void Sh2::group0(uint16_t op)
{
	switch(op & 0xF)
	{
		case 0x2: // STC (various control registers to Rn)
			switch((op >> 4) & 0xF)
			{
				case 0x0: opStcSr(op); break;   // STC SR, Rn
				case 0x1: opStcGbr(op); break;  // STC GBR, Rn
				case 0x2: opStcVbr(op); break;  // STC VBR, Rn
				default: illegal(op);
			}
			break;

		case 0x3: // indirect branches with delay slot
			switch((op >> 4) & 0xF)
			{
				case 0x0: opBsrf(op); break; // BSRF Rm
				case 0x2: opBraf(op); break; // BRAF Rm
				// PREF @Rn (0000nnnn10000011) is not among the SH7604's codes (tables 2.12-2.17, pp. 33-41), and the
				// console takes it as undefined code: vector 4 with its own address stacked, none of the three ADDs
				// after it run (#43's disc, row 34, US Model 2 with SAROO 0.9; docs/decisions.md). So it falls to
				// illegal() like any other undefined code, vector 6 in a delay slot (#45). htmlsaturn and Yabause
				// run it as a no-op.
				default: illegal(op);
			}
			break;

		case 0x4: opMovBStoreR0(op); break; // MOV.B Rm, @(R0,Rn)
		case 0x5: opMovWStoreR0(op); break; // MOV.W Rm, @(R0,Rn)
		case 0x6: opMovLStoreR0(op); break; // MOV.L Rm, @(R0,Rn)

		case 0x7: opMulL(op); break; // MUL.L Rm, Rn -> MACL

		case 0x8: // instructions with no operand
			switch(op)
			{
				case 0x0008: opClrt(op); break;
				case 0x0018: opSett(op); break;
				case 0x0028: opClrmac(op); break;
				default: illegal(op);
			}
			break;

		case 0x9:
			if(op == 0x0009)      { opNop(op); }
			else if(op == 0x0019) { opDiv0u(op); }
			else if((op & 0xF0FF) == 0x0029) { opMovt(op); }
			else illegal(op);
			break;

		case 0xA: // STS (MACH/MACL/PR to Rn)
			switch((op >> 4) & 0xF)
			{
				case 0x0: opStsMach(op); break;  // STS MACH, Rn
				case 0x1: opStsMacl(op); break;  // STS MACL, Rn
				case 0x2: opStsPr(op); break;    // STS PR, Rn
				default: illegal(op);
			}
			break;

		case 0xB: // RTS / RTE / SLEEP
			if(op == 0x000B)      { opRts(op); }
			else if(op == 0x002B) { opRte(op); }
			else if(op == 0x001B) { opSleep(op); }
			else illegal(op);
			break;

		case 0xC: opMovBLoadR0(op); break; // MOV.B @(R0,Rm), Rn (signed)
		case 0xD: opMovWLoadR0(op); break; // MOV.W @(R0,Rm), Rn (signed)
		case 0xE: opMovLLoadR0(op); break; // MOV.L @(R0,Rm), Rn

		case 0xF: opMacL(op); break; // MAC.L @Rm+, @Rn+

		default:
			illegal(op);
	}
}

// ---------- Group 0x2nnn ----------
void Sh2::group2(uint16_t op)
{
	switch(op & 0xF)
	{
		case 0x0: opMovBStore(op); break;
		case 0x1: opMovWStore(op); break;
		case 0x2: opMovLStore(op); break;
		case 0x4: opMovBStoreDec(op); break;
		case 0x5: opMovWStoreDec(op); break;
		case 0x6: opMovLStoreDec(op); break;
		case 0x7: opDiv0s(op); break;
		case 0x8: opTst(op); break;
		case 0x9: opAnd(op); break;
		case 0xA: opXor(op); break;
		case 0xB: opOr(op); break;
		case 0xC: opCmpStr(op); break;
		case 0xD: opXtrct(op); break;
		case 0xE: opMuluW(op); break;
		case 0xF: opMulsW(op); break;
		default:
			illegal(op);
	}
}

// ---------- Group 0x3nnn (register-register arithmetic and comparison) ----------
void Sh2::group3(uint16_t op)
{
	switch(op & 0xF)
	{
		case 0x0: opCmpEq(op); break;                       // CMP/EQ
		case 0x2: opCmpHs(op); break;                       // CMP/HS
		case 0x3: opCmpGe(op); break;                       // CMP/GE
		case 0x6: opCmpHi(op); break;                       // CMP/HI
		case 0x7: opCmpGt(op); break;                       // CMP/GT

		case 0x4: opDiv1(op); break;                        // DIV1

		case 0x5: opDmuluL(op); break;                      // DMULU.L (unsigned, 64 bits)
		case 0xD: opDmulsL(op); break;                      // DMULS.L (signed, 64 bits)

		case 0x8: opSub(op); break;                         // SUB
		case 0xA: opSubc(op); break;                        // SUBC
		case 0xB: opSubv(op); break;                        // SUBV
		case 0xC: opAdd(op); break;                         // ADD
		case 0xE: opAddc(op); break;                        // ADDC
		case 0xF: opAddv(op); break;                        // ADDV

		default:
			illegal(op);
	}
}

// ---------- Group 0x4nnn (shifts, system control, indirect jumps) ----------
void Sh2::group4(uint16_t op)
{
	// MAC.W @Rm+,@Rn+ is 0100nnnnmmmm1111: the m field varies, so it cannot be
	// dispatched by (op & 0xFF) like the rest of the group. It is handled separately.
	if((op & 0xF) == 0xF)
	{
		opMacW(op);
		return;
	}

	switch(op & 0xFF)
	{
		case 0x00: opShll(op); break;
		case 0x01: opShlr(op); break;
		case 0x04: opRotl(op); break;
		case 0x05: opRotr(op); break;
		case 0x08: opShll2(op); break;
		case 0x09: opShlr2(op); break;
		case 0x18: opShll8(op); break;
		case 0x19: opShlr8(op); break;
		case 0x28: opShll16(op); break;
		case 0x29: opShlr16(op); break;
		case 0x20: opShal(op); break;
		case 0x21: opShar(op); break;
		case 0x24: opRotcl(op); break;
		case 0x25: opRotcr(op); break;
		case 0x10: opDt(op); break;
		case 0x11: opCmpPz(op); break;
		case 0x15: opCmpPl(op); break;
		case 0x0B: opJsr(op); break;
		case 0x2B: opJmp(op); break;
		case 0x1B: opTasB(op); break;
		case 0x0E: opLdcSr(op); break;
		case 0x1E: opLdcGbr(op); break;
		case 0x2E: opLdcVbr(op); break;
		case 0x0A: opLdsMach(op); break;
		case 0x1A: opLdsMacl(op); break;
		case 0x2A: opLdsPr(op); break;
		case 0x02: opStsLMach(op); break;
		case 0x12: opStsLMacl(op); break;
		case 0x22: opStsLPr(op); break;
		case 0x03: opStcLSr(op); break;
		case 0x13: opStcLGbr(op); break;
		case 0x23: opStcLVbr(op); break;
		case 0x06: opLdsLMach(op); break; // LDS.L MACH
		case 0x16: opLdsLMacl(op); break; // LDS.L MACL
		case 0x26: opLdsLPr(op); break; // LDS.L PR
		case 0x07: opLdcLSr(op); break; // LDC.L SR
		case 0x17: opLdcLGbr(op); break; // LDC.L GBR
		case 0x27: opLdcLVbr(op); break; // LDC.L VBR
		default:
			illegal(op);
	}
}

// ---------- Group 0x6nnn (register/indirect MOV and unary ops) ----------
void Sh2::group6(uint16_t op)
{
	switch(op & 0xF)
	{
		case 0x0: opMovBLoad(op); break;
		case 0x1: opMovWLoad(op); break;
		case 0x2: opMovLLoad(op); break;
		case 0x3: opMov(op); break;
		case 0x4: opMovBLoadInc(op); break;
		case 0x5: opMovWLoadInc(op); break;
		case 0x6: opMovLLoadInc(op); break;
		case 0x7: opNot(op); break;
		case 0x8: opSwapB(op); break;
		case 0x9: opSwapW(op); break;
		case 0xA: opNegc(op); break;
		case 0xB: opNeg(op); break;
		case 0xC: opExtuB(op); break;
		case 0xD: opExtuW(op); break;
		case 0xE: opExtsB(op); break;
		case 0xF: opExtsW(op); break;
		default:
			illegal(op);
	}
}

// ---------- Group 0x8nnn (MOV with R0 disp, CMP/EQ imm, conditional branches) ----------
void Sh2::group8(uint16_t op)
{
	switch((op >> 8) & 0xF)
	{
		case 0x0: opMovBStoreDispR0(op); break;
		case 0x1: opMovWStoreDispR0(op); break;
		case 0x4: opMovBLoadDispR0(op); break;
		case 0x5: opMovWLoadDispR0(op); break;
		case 0x8: opCmpEqImm(op); break;
		case 0x9: opBt(op); break;
		case 0xB: opBf(op); break;
		case 0xD: opBtS(op); break;
		case 0xF: opBfS(op); break;
		default:
			illegal(op);
	}
}
// ---- from fix_i.cpp.txt ----
void Sh2::groupC(uint16_t op)
{
	switch((op >> 8) & 0xF)
	{
		case 0x0: opMovBStoreGbr(op); break;
		case 0x1: opMovWStoreGbr(op); break;
		case 0x2: opMovLStoreGbr(op); break;
		case 0x3: opTrapa(op); break;
		case 0x4: opMovBLoadGbr(op); break;
		case 0x5: opMovWLoadGbr(op); break;
		case 0x6: opMovLLoadGbr(op); break;
		case 0x7: opMova(op); break;
		case 0x8: opTstImm(op); break;
		case 0x9: opAndImm(op); break;
		case 0xA: opXorImm(op); break;
		case 0xB: opOrImm(op); break;
		case 0xC: opTstB(op); break;
		case 0xD: opAndB(op); break;
		case 0xE: opXorB(op); break;
		case 0xF: opOrB(op); break;
		default:
			this->illegal(op);
	}
}

// ---------- Arithmetic with carry/overflow ----------
void Sh2::addc(int n, int m)
{
	// JS numbers don't wrap at 32 bits: the carry is seen in the 64-bit sum.
	const uint64_t sum = static_cast<uint64_t>(static_cast<uint32_t>(this->r[n])) + static_cast<uint32_t>(this->r[m]) + (this->flagT() ? 1 : 0);
	this->setFlagT(sum > 0xFFFFFFFF ? true : false);
	this->r[n] = static_cast<int32_t>(sum);
}

void Sh2::addv(int n, int m)
{
	const int32_t dst = this->r[n], src = this->r[m];
	const int32_t res = static_cast<int32_t>(dst + src);
	this->setFlagT((((dst ^ res) & (src ^ res)) < 0) ? true : false);
	this->r[n] = res;
}

void Sh2::subc(int n, int m)
{
	// JS numbers don't wrap at 32 bits: the borrow is the 64-bit result going negative.
	const int64_t remaining = static_cast<int64_t>(static_cast<uint32_t>(this->r[n])) - static_cast<uint32_t>(this->r[m]) - (this->flagT() ? 1 : 0);
	this->setFlagT(remaining < 0 ? true : false);
	this->r[n] = static_cast<int32_t>(remaining);
}

void Sh2::subv(int n, int m)
{
	const int32_t dst = this->r[n], src = this->r[m];
	const int32_t res = static_cast<int32_t>(dst - src);
	this->setFlagT((((dst ^ src) & (dst ^ res)) < 0) ? true : false);
	this->r[n] = res;
}

void Sh2::negc(int n, int m)
{
	// JS numbers don't wrap at 32 bits: the borrow is the 64-bit result going negative.
	const int64_t remaining = (0 - static_cast<int64_t>(static_cast<uint32_t>(this->r[m])) - (this->flagT() ? 1 : 0));
	this->setFlagT(remaining < 0 ? true : false);
	this->r[n] = static_cast<int32_t>(remaining);
}

// ---------- Step-by-step division (the SH-2's DIV1 algorithm) ----------
void Sh2::div1(int m, int n)
{
	const bool oldQ = this->flagQ();
	const bool M = this->flagM();
	this->setFlagQ((static_cast<uint32_t>(this->r[n]) >> 31) & 1);
	//? Known divergence vs Yabause, only with n==m: the SH-2 reads Rm
	//? BEFORE the shift of Rn (tmp2 = R[m]) and Yabause reads it after. We follow
	//? the hardware. With n!=m they are identical and no compiler emits DIV1 Rn,Rn.
	const uint32_t tmp2 = static_cast<uint32_t>(this->r[m]);
	this->r[n] = static_cast<int32_t>((static_cast<uint32_t>(this->r[n]) << 1) | (this->flagT() ? 1 : 0));
	const uint32_t tmp0 = static_cast<uint32_t>(this->r[n]);
	uint32_t tmp1;

	// Subtract if oldQ==M, add otherwise.
	if(oldQ == M)
	{
		this->r[n] = static_cast<int32_t>(static_cast<uint32_t>(this->r[n]) - tmp2);
		tmp1 = (static_cast<uint32_t>(this->r[n]) > tmp0) ? 1 : 0;
	}
	else
	{
		this->r[n] = static_cast<int32_t>(static_cast<uint32_t>(this->r[n]) + tmp2);
		tmp1 = (static_cast<uint32_t>(this->r[n]) < tmp0) ? 1 : 0;
	}

	// The Q update rule depends on M (not on whether it subtracted or added).
	if(M == false)
		this->setFlagQ(this->flagQ() ? (tmp1 ? false : true) : (tmp1 ? true : false));
	else
		this->setFlagQ(this->flagQ() ? (tmp1 ? true : false) : (tmp1 ? false : true));

	this->setFlagT((this->flagQ() == M) ? true : false);
}

// ---------- 64-bit multiplications ----------
void Sh2::dmul(int n, int m, bool withSign)
{
	// 64-bit product without BigInt (avoids ~7 heap allocs per MUL/DMUL). The core is the
	// UNSIGNED product by 16-bit halves; for signed, the adjustment subtracts each negative
	// operand from hi. Verified bit by bit vs BigInt in the mul64 oracle (1.2M cases, 0 failures).
	const int32_t a = static_cast<int32_t>(this->r[n]), b = static_cast<int32_t>(this->r[m]);
	const uint16_t aLo = a & 0xFFFF, aHi = static_cast<uint16_t>(static_cast<uint32_t>(a) >> 16), bLo = b & 0xFFFF, bHi = static_cast<uint16_t>(static_cast<uint32_t>(b) >> 16);
	const uint32_t p0 = aLo * bLo, p1 = aHi * bLo, p2 = aLo * bHi, p3 = aHi * bHi;
	const uint32_t c = (p0 >> 16) + (p1 & 0xFFFF) + (p2 & 0xFFFF);
	this->macl = static_cast<int32_t>(((c & 0xFFFF) << 16) | (p0 & 0xFFFF));
	uint32_t hi = static_cast<uint32_t>(p3 + (p1 >> 16) + (p2 >> 16) + (c >> 16));
	if(withSign) { if(a < 0) hi = static_cast<uint32_t>(hi - static_cast<uint32_t>(b)); if(b < 0) hi = static_cast<uint32_t>(hi - static_cast<uint32_t>(a)); }
	this->mach = static_cast<int32_t>(hi);
}

// MAC.W @Rm+, @Rn+ : multiplies signed words and accumulates into MACH:MACL.
void Sh2::macWord(int n, int m)
{
	const int32_t valN = static_cast<int32_t>(static_cast<int16_t>(this->readWord(static_cast<uint32_t>(this->r[n]))));
	this->r[n] = static_cast<int32_t>(this->r[n] + 2);
	const int32_t valM = static_cast<int32_t>(static_cast<int16_t>(this->readWord(static_cast<uint32_t>(this->r[m]))));
	this->r[m] = static_cast<int32_t>(this->r[m] + 2);
	const int32_t prod = valN * valM;   // 16x16 signed: always fits in 32 bits
	// SATURATION MODE (SR's S bit): with S=1, MAC.W is 16x16+32 -> 32
	// ONLY on MACL, clamped to H'80000000..H'7FFFFFFF. Overflow detection is
	// by SIGNS, exactly as in the instruction's pseudocode: dest = sign of the old MACL, src =
	// sign of the product + dest, ans = sign of the new MACL + dest; there was overflow if ans==1,
	// and src tells the side (0 = it went over the top, 2 = under the bottom).
	// MACH IS NOT TOUCHED: the "MACH |= 1" in the pseudocode is SH-1 ONLY (it is marked
	// as SH-1-specific, under #if SH1).
	// The descriptive text contradicts it without distinguishing CPUs; the specific annotation wins.
	if(this->sr & 0x2)
	{
		const int dest = static_cast<int32_t>(this->macl) < 0 ? 1 : 0;
		const int src  = (static_cast<int32_t>(prod) < 0 ? 1 : 0) + dest;
		const int32_t newMacl = static_cast<int32_t>(static_cast<uint32_t>(this->macl) + static_cast<uint32_t>(prod));
		const int ans = (newMacl < 0 ? 1 : 0) + dest;
		this->macl = newMacl;
		if(ans == 1)
		{
			if(src == 0)      this->macl = static_cast<int32_t>(0x7FFFFFFF);
			else if(src == 2) this->macl = static_cast<int32_t>(0x80000000);
		}
		return;
	}
	// 64-bit accumulation without BigInt: the 16x16 product fits in 32 and is added to mach:macl
	// with a manual carry (verified bit by bit vs BigInt in the mul64 oracle).
	const int32_t pLo = static_cast<int32_t>(prod), pHi = prod < 0 ? -1 : 0;
	// JS numbers don't wrap: the carry out of MACL is seen in a 64-bit sum.
	const uint64_t sumLo = static_cast<uint64_t>(static_cast<uint32_t>(this->macl)) + static_cast<uint32_t>(pLo);
	const uint32_t carry = sumLo >= 4294967296ull ? 1 : 0;
	this->macl = static_cast<int32_t>(static_cast<uint32_t>(sumLo));
	this->mach = static_cast<int32_t>(static_cast<uint32_t>(this->mach) + static_cast<uint32_t>(pHi) + carry);
}

// MAC.L @Rm+, @Rn+ : multiplies signed longs and accumulates.
void Sh2::macLong(int n, int m)
{
	const int32_t valN = static_cast<int32_t>(this->readLong(static_cast<uint32_t>(this->r[n])));
	this->r[n] = static_cast<int32_t>(static_cast<uint32_t>(this->r[n]) + 4);
	const int32_t valM = static_cast<int32_t>(this->readLong(static_cast<uint32_t>(this->r[m])));
	this->r[m] = static_cast<int32_t>(static_cast<uint32_t>(this->r[m]) + 4);
	const uint32_t aLo = static_cast<uint32_t>(valN) & 0xFFFF, aHi = static_cast<uint32_t>(valN) >> 16, bLo = static_cast<uint32_t>(valM) & 0xFFFF, bHi = static_cast<uint32_t>(valM) >> 16;
	const uint32_t p0 = aLo * bLo, p1 = aHi * bLo, p2 = aLo * bHi, p3 = aHi * bHi;
	const uint32_t c = (p0 >> 16) + (p1 & 0xFFFF) + (p2 & 0xFFFF);
	const uint32_t pLo = ((c & 0xFFFF) << 16) | (p0 & 0xFFFF);
	uint32_t pHi = p3 + (p1 >> 16) + (p2 >> 16) + (c >> 16);
	if(valN < 0) pHi = pHi - static_cast<uint32_t>(valM);
	if(valM < 0) pHi = pHi - static_cast<uint32_t>(valN);
	// JS numbers don't wrap: the carry out of MACL is seen in a 64-bit sum.
	const uint64_t sumLo = static_cast<uint64_t>(static_cast<uint32_t>(this->macl)) + pLo;
	const uint32_t carry = sumLo >= 4294967296ull ? 1 : 0;
	const int32_t res0 = static_cast<int32_t>(static_cast<uint32_t>(sumLo));
	const int32_t res2 = static_cast<int32_t>(static_cast<uint32_t>(this->mach) + pHi + carry);
	if(this->sr & 0x2)
	{
		// THE SATURATED ACCUMULATOR IS 48 BITS, AND IT HAS TO BE BUILT AS SUCH. The
		// MAC.L operation with S=1 starts like this:
		//     Res2 = MACH & 0x0000FFFF;
		//     if (Res2 & 0x00008000) Res2 |= 0xFFFF0000;   // sign extension of bit 15
		//     Res2 += ...
		// i.e. it adds onto the LOW 16 bits of MACH WITH THE SIGN EXTENDED, not onto the
		// raw 32. The difference is not cosmetic: the high 16 of MACH are garbage that
		// saturation mode itself PRESERVES without using (see the final MACH, below), so
		// adding them in brings in a gigantic value and both clamp comparisons fire
		// when they should not.
		//
		// THIS WAS THE SEGA TOURING CAR BLACK CAR BUG (25-07-2026). The slave does
		// geometry and lighting with MAC.L and S=1: 34,680 per 10 frames, of which
		// 2,300 over-saturated (typical: MACH 0xFFFF0000 -> clamp to 0xFFFF8000,
		// when in 48 bits 0xFFFF0000 has its low 16 at ZERO and is not negative). The
		// light level always came out at the minimum, the slave always wrote CMDCOLR=0x200
		// (a bank whose index 6 is 0x0001, black) and the car was drawn as a silhouette.
		int32_t r0 = res0;
		int32_t r2 = static_cast<int32_t>(static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(this->mach & 0xFFFF))) + pHi + carry);   // MACH sign-extended from bit 15
		if(r2 < 0 && static_cast<uint32_t>(r2) < 0xFFFF8000)      { r2 = static_cast<int32_t>(0xFFFF8000); r0 = static_cast<int32_t>(0x00000000); }
		else if(r2 > 0 && static_cast<uint32_t>(r2) > 0x00007FFF) { r2 = static_cast<int32_t>(0x00007FFF); r0 = static_cast<int32_t>(0xFFFFFFFF); }
		this->macl = r0;
		this->mach = static_cast<int32_t>((r2 & 0xFFFF) | (this->mach & 0xFFFF0000));
		return;
	}
	this->macl = res0;
	this->mach = res2;
}

// ---------- Shifts and rotations (set T with the bit shifted out) ----------
void Sh2::shll(int n)  { this->setFlagT((static_cast<uint32_t>(this->r[n]) >> 31) & 1); this->r[n] = static_cast<int32_t>(static_cast<uint32_t>(this->r[n]) << 1); }
void Sh2::shlr(int n)  { this->setFlagT(this->r[n] & 1); this->r[n] = static_cast<int32_t>(static_cast<uint32_t>(this->r[n]) >> 1); }
void Sh2::shal(int n)  { this->setFlagT((static_cast<uint32_t>(this->r[n]) >> 31) & 1); this->r[n] = static_cast<int32_t>(static_cast<uint32_t>(this->r[n]) << 1); }
void Sh2::shar(int n)  { this->setFlagT(this->r[n] & 1); this->r[n] = this->r[n] >> 1; }   // arithmetic: >> on int32_t (defined since C++20, what every compiler does)
void Sh2::rotl(int n)  { this->setFlagT((static_cast<uint32_t>(this->r[n]) >> 31) & 1); this->r[n] = static_cast<int32_t>((static_cast<uint32_t>(this->r[n]) << 1) | (this->flagT() ? 1 : 0)); }
void Sh2::rotr(int n)  { this->setFlagT(this->r[n] & 1); this->r[n] = static_cast<int32_t>((static_cast<uint32_t>(this->r[n]) >> 1) | (static_cast<uint32_t>(this->flagT() ? 1 : 0) << 31)); }

void Sh2::rotcl(int n)
{
	const int bit = (static_cast<uint32_t>(this->r[n]) >> 31) & 1;
	this->r[n] = static_cast<int32_t>((static_cast<uint32_t>(this->r[n]) << 1) | (this->flagT() ? 1 : 0));
	this->setFlagT(bit);
}
void Sh2::rotcr(int n)
{
	const int bit = this->r[n] & 1;
	this->r[n] = static_cast<int32_t>((static_cast<uint32_t>(this->r[n]) >> 1) | (static_cast<uint32_t>(this->flagT() ? 1 : 0) << 31));
	this->setFlagT(bit);
}

// TAS.B @Rn : atomic test-and-set. T = (byte==0), then sets bit 7.
// Its address error is on time (AE_LATE_TAS, #44). In the I/O partition outside the on-chip modules it takes
// none and the console hangs (#46, #43's disc 0.1.0, row 40 at H'E0003000: no handler ran, nothing after
// it was drawn): the CPU halts there, as on a bus that never answers.
//? Why it hangs is not measured (a guess: the locked read-modify-write cycle of 8.4.4, p. 220, that no device
//? answers); whether the bus stays locked for the other SH-2 and the DMAC too is not either: only this CPU stops.
//? What a plain read or write there does is disc 0.3.0's row 52; until then they go to the bus as before.
void Sh2::tas(int n)
{
	const uint32_t addr = static_cast<uint32_t>(this->r[n]);
	if(tasHangs(addr))
	{
		this->pc = (this->pc - 2) & 0xFFFFFFFF;   // it never completes: the PC stays on it
		this->halted = true;
		if(this->alertAddressError != Alert::Off)   // the address-error alert's log: the access of table 4.6's row
		{
			char head[128];
			std::snprintf(head, sizeof head, "TAS.B at 0x%08X, in the I/O partition outside the on-chip modules: the console hangs (#46)", addr);
			this->_warn(head);
		}
		return;
	}
	if(tasErrs(addr)) this->_addressError(addr, 1, "TAS.B", AE_LATE_TAS);   // table 4.6 (#16)
	// Its read is cache-through even in the cache area; its write compares the tags and writes a line that holds the
	// address, as any write (8.4.4, p. 221).
	this->cacheThroughRead = true;
	const uint8_t val = this->readByte(addr);
	this->cacheThroughRead = false;
	this->setFlagT((val == 0) ? true : false);
	this->writeByte(addr, val | 0x80);
}

// TRAPA #imm : software exception.
// Its stacking is exception handling (4.8.3, p. 77): an address error there is taken at once (#44).
void Sh2::trapa(uint8_t imm)
{
	const bool executing = this->executing;
	this->executing = false;
	this->r[15] = static_cast<int32_t>(this->r[15] - 4);
	this->writeLong(static_cast<uint32_t>(this->r[15]), static_cast<uint32_t>(this->sr));
	this->r[15] = static_cast<int32_t>(this->r[15] - 4);
	this->writeLong(static_cast<uint32_t>(this->r[15]), this->pc);
	this->pc = this->readLong(static_cast<uint32_t>(this->vbr + (imm << 2)));
	this->executing = executing;
}

// RTE : return from exception (with delay slot). Restores PC and SR from the stack.
void Sh2::rte()
{
	const uint32_t newPc = this->readLong(static_cast<uint32_t>(this->r[15]));
	this->r[15] = static_cast<int32_t>(this->r[15] + 4);
	const uint32_t newSr = this->readLong(static_cast<uint32_t>(this->r[15])) & 0x000003F3;
	this->r[15] = static_cast<int32_t>(this->r[15] + 4);
	this->sr = newSr;
	this->jumpDelayed(newPc);
}

// The post-mortem of a program's error: what happened, then where it came from. A 0x0000 is not an
// opcode left to implement, it is the core executing empty RAM because someone sent it there. The PC says
// where it died; PR says who called it, and the pointer-looking registers, with what data.
// Costs zero on the hot path: it only runs once it has already failed.
// Before #16 its numbers were decimal digits behind a "0x", zero-padded with std::string(n - length, '0'):
// a number longer than its field (any opcode from 10000, an address from 100,000,000) threw
// std::length_error, so most undefined codes aborted the emulator instead of halting the CPU.
std::string Sh2::_dump(const std::string& head)
{
	char buf[160];
	std::string msg = "[" + this->name + "] " + head;
	std::snprintf(buf, sizeof buf, "\n  PC=0x%08X   PR=0x%08X (who called it)   VBR=0x%08X   SR=0x%04X",
		this->pc, this->pr, this->vbr, this->sr);
	msg += buf;
	for(int i = 0; i < 16; i++)
	{
		std::snprintf(buf, sizeof buf, "%sR%d=0x%08X", (i & 7) == 0 ? "\n  " : "  ", i, static_cast<uint32_t>(this->r[i]));
		msg += buf;
	}
	// The jump trail, if tracing was on (cpuSlave.tracing = true). From the
	// oldest to the newest: the second to last is the instruction that jumped into empty memory.
	if(this->tracing)
	{
		msg += "\n  last PCs (old -> new):";
		for(int i = 0; i < 16; i++)
		{
			std::snprintf(buf, sizeof buf, "%s0x%08X", (i & 7) == 0 ? "\n  " : " ", static_cast<uint32_t>(this->histPc[(this->histIdx + i) & 15]));
			msg += buf;
		}
	}
	return msg;
}

// Undefined code reached the decoder (every `default:` of execute() and its groups). It was a halt
// before #16; the SH7604 takes an exception (4.5.3 and 4.5.4, pp. 74-75): in a delay slot the slot
// illegal instruction, vector 6, taken by jumpDelayed once the branch is done; anywhere else the general
// illegal instruction, vector 4, with the PC of the undefined code itself (table 4.11, p. 76).
// A defined opcode that the emulator did not implement would land here too and would be taken as undefined
// code: none does. emu/tests/sh2/exceptions.cpp runs the 65,536 codes against the 142 instruction codes of
// tables 2.12-2.17 (pp. 33-41) and fails if one is missing.
void Sh2::illegal(uint32_t op)
{
	if(this->inSlot)
	{
		this->slotIllegal = true;
		return;
	}
	const uint32_t addr = static_cast<uint32_t>(this->pc - 2);
	this->_illegal(static_cast<uint16_t>(op), addr, VEC_GENERAL_ILLEGAL, addr);
}

// Takes a general (4) or slot (6) illegal instruction exception, after the illegal-opcode alert.
void Sh2::_illegal(uint16_t op, uint32_t addr, uint32_t vector, uint32_t savedPc)
{
	if(illegalHook) illegalHook(*this, op, addr, vector);
	// The same code at the same address and PC as the last alert is counted without its head (#71).
	static constexpr char ILLEGAL_HEAD[] = "%s: 0x%04X at 0x%08X (vector %u)";
	if(this->alertIllegal != Alert::Off && !this->_warnAgain(ILLEGAL_HEAD, op, addr, vector) && !this->_warnCapped(ILLEGAL_HEAD))
	{
		char head[128];
		std::snprintf(head, sizeof head, ILLEGAL_HEAD,
			vector == VEC_SLOT_ILLEGAL ? "illegal slot instruction" : "undefined code", op, addr, vector);
		// 0x0000 does not exist as an instruction: the core is not missing it, the core got lost.
		const size_t keptBefore = this->warnFolded.size();
		this->_warnKeep(ILLEGAL_HEAD, op, addr, vector,
			this->_warn(head, op == 0x0000 ? "\n  (0x0000 is not an opcode: it is executing empty memory)" : ""));
		this->_warnInFamily(ILLEGAL_HEAD, head, keptBefore);
	}
	if(this->alertIllegal == Alert::Stop)
	{
		this->halted = true;
		return;
	}
	this->_exception(vector, savedPc);
}

}

namespace saturn
{

// The JS used console.warn; the debugger's log takes over later (docs/debug-contract.md, section 9).
void Sh2::log(LogLevel level, const std::string& msg)
{
	std::fprintf(stderr, "[sh2 %s] %s%s\n", name.c_str(), level == LogLevel::Error ? "ERROR " : (level == LogLevel::Warn ? "warn " : ""), msg.c_str());
}

// The most warnings kept to fold (#59), and so the most heads written: past it a new one is only counted
// (#122). A program that walks through memory meets a new PC every time, and writing each would only grow.
// 4,096 is far above the different alerts a run has met so far (one to a few dozen).
static constexpr size_t WARN_FOLD_MAX = 4096;
// The most heads written for one kind of alert at one PC (#122): enough to see which way its values go.
static constexpr uint32_t WARN_FAMILY_MAX = 16;

// An alert's warning, folded (#59, sh2.h): the first time a head is met at a PC it is written with its dump
// and note; after that it is counted. A warning written for the first time writes the pending counts first,
// so what came before it stays before it.
size_t Sh2::_warn(const std::string& head, const std::string& note)
{
	char pcText[12];
	std::snprintf(pcText, sizeof pcText, "@%08X", static_cast<uint32_t>(this->pc));
	const std::string key = head + pcText;
	const auto it = this->warnIndex.find(key);
	if(it != this->warnIndex.end())
	{
		this->_warnCount(it->second);
		return it->second;
	}
	if(this->warnFolded.size() >= WARN_FOLD_MAX)
	{
		if(!this->warnFullSaid)
		{
			this->warnFlush();
			this->warnFullSaid = true;
			this->log(LogLevel::Warn, "[" + this->name + "] " + std::to_string(WARN_FOLD_MAX) +
				" different warnings met: new ones are counted from here on, not written");
		}
		this->warnUnkept++;
		return WARN_NOT_KEPT;
	}
	this->warnFlush();
	const size_t index = this->warnFolded.size();
	this->warnIndex.emplace(key, index);
	this->warnFolded.push_back({ head, static_cast<uint32_t>(this->pc), 0 });
	this->log(LogLevel::Warn, this->_dump(head) + note);
	return index;
}

void Sh2::_warnCount(size_t index)
{
	if(this->warnFolded[index].count++ == 0) this->warnPending.push_back(index);
}

bool Sh2::_warnCapped(const char* kind)
{
	if(this->warnFamilies.empty()) return false;
	const auto it = this->warnFamilies.find({ kind, static_cast<uint32_t>(this->pc) });
	if(it == this->warnFamilies.end() || it->second.written < WARN_FAMILY_MAX) return false;
	if(it->second.more++ == 0) this->warnFamiliesPending.push_back(&it->second);
	return true;
}

// Counts the head _warn just took into its family, if it was a new one (warnFolded grew): so the families
// are no more than the heads kept.
void Sh2::_warnInFamily(const char* kind, const std::string& head, size_t keptBefore)
{
	if(this->warnFolded.size() == keptBefore) return;
	WarnFamily& f = this->warnFamilies[{ kind, static_cast<uint32_t>(this->pc) }];
	if(f.written++ == 0) f.head = head;
}

// The last alert again (#71, sh2.h's WarnLast): the same fields at the same PC give the same head and key, which
// _warn finds folded and counts. warnFolded only grows, so the entry it gave stays that warning's.
bool Sh2::_warnAgain(const char* kind, uint32_t a, uint32_t b, uint32_t c)
{
	const WarnLast& w = this->warnLast;
	if(w.index == WARN_NOT_KEPT || w.kind != kind || w.a != a || w.b != b || w.c != c || w.pc != static_cast<uint32_t>(this->pc))
		return false;
	this->_warnCount(w.index);
	return true;
}

// Remembers the alert _warn just took and the entry it folded it in. One _warn left out of the fold (WARN_NOT_KEPT)
// leaves nothing to count in: the next one goes through _warn.
void Sh2::_warnKeep(const char* kind, uint32_t a, uint32_t b, uint32_t c, size_t index)
{
	this->warnLast = { kind, a, b, c, static_cast<uint32_t>(this->pc), index };
}

// Writes the counts of the warnings that came again since they, or their last count, were written, in the
// order they were first written, then the families' and the unkept ones' counts.
void Sh2::warnFlush()
{
	std::sort(this->warnPending.begin(), this->warnPending.end());
	for(size_t i : this->warnPending)
	{
		WarnFolded& w = this->warnFolded[i];
		char buf[80];
		std::snprintf(buf, sizeof buf, " (PC=0x%08X): %llu more time%s, not written again", w.pc,
			static_cast<unsigned long long>(w.count), w.count == 1 ? "" : "s");
		this->log(LogLevel::Warn, "[" + this->name + "] " + w.head + buf);
		w.count = 0;
	}
	this->warnPending.clear();
	for(WarnFamily* f : this->warnFamiliesPending)
	{
		this->log(LogLevel::Warn, "[" + this->name + "] " + f->head + ": " + std::to_string(f->more) +
			" more of its kind at that PC with other values, not written");
		f->more = 0;
	}
	this->warnFamiliesPending.clear();
	if(this->warnUnkept != 0)
	{
		this->log(LogLevel::Warn, "[" + this->name + "] " + std::to_string(this->warnUnkept) + " more warnings, new ones, not written");
		this->warnUnkept = 0;
	}
}

Sh2::~Sh2()
{
	this->warnFlush();
}

}
