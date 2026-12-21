/**
 *    Name:         dsp_isa.h
 *    Description:  The SCU DSP's commands as 32-bit words (#49): every field's place and every code, for satdsp's
 *                  assembler (dsp_asm.c) and disassembler (dsp_dis.c), which the emulator compiles too.
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 *
 *    Source: the SCU User's Manual (ST-97-R5-072694, third version), chapter 4. Each group names its figure and
 *    page. Our copy of the manual lost some command pages as pictures (the even pages 94 to 104 and several of the
 *    conditional MVI and JMP pages): those codes are as emu/src/scu/scu.cpp decodes them, which is how MAME,
 *    Mednafen, Yabause and Kronos decode them too (#102), and each is marked here.
 */

#ifndef SATDSP_DSP_ISA_H
#define SATDSP_DSP_ISA_H

// Program RAM: 256 commands of 32 bits (4.1, p. 76); the program counter is 8 bits.
#define DSP_PROGRAM_WORDS		256
#define DSP_PC_MASK			0xFF
// Data RAM: 4 banks of 64 words of 32 bits (4.1, p. 76); CT0-CT3 are 6 bits.
#define DSP_RAM_BANKS			4
#define DSP_RAM_BANK_WORDS		64

// A command's class, bits 31-30: 00 an operation command (Figure 4.5, p. 92), 10 a load immediate (Figures 4.6 and
// 4.7, p. 120), 11 the rest, told apart by bits 29-28 (Figures 4.8 to 4.12). 01 is no command.
#define DSP_CLASS_SHIFT			30
#define DSP_CLASS_OPERATION		0x0UL
#define DSP_CLASS_MVI			0x2UL
#define DSP_CLASS_OTHER			0x3UL
// Bits 31-28 of the rest: DMA 1100 (Figures 4.8 and 4.9, p. 132), JMP 1101 (Figure 4.10, p. 141), the loop bottom
// 1110 (Figure 4.11, p. 153), END 1111 (Figure 4.12, p. 156).
#define DSP_KIND_SHIFT			28
#define DSP_KIND_DMA			0xCUL
#define DSP_KIND_JMP			0xDUL
#define DSP_KIND_LOOP			0xEUL
#define DSP_KIND_END			0xFUL

// --- The operation command (Figure 4.5, p. 92): ALU control in bits 29-26, X-bus control in 25-20, Y-bus control
// in 19-14, D1-bus control in 13-0. The four run in the same command.

// ALU control, bits 29-26. NOP p. 93, OR p. 95, ADD p. 97, AD2 p. 99, RR p. 101, RL p. 103; AND, XOR, SUB, SR, SL and
// RL8 are on the pages our copy lost (scu.cpp's codes).
#define DSP_ALU_SHIFT			26
#define DSP_ALU_MASK			0xFUL
#define DSP_ALU_NOP			0x0
#define DSP_ALU_AND			0x1
#define DSP_ALU_OR			0x2
#define DSP_ALU_XOR			0x3
#define DSP_ALU_ADD			0x4
#define DSP_ALU_SUB			0x5
#define DSP_ALU_AD2			0x6
#define DSP_ALU_SR			0x8
#define DSP_ALU_RR			0x9
#define DSP_ALU_SL			0xA
#define DSP_ALU_RL			0xB
#define DSP_ALU_RL8			0xF

// X-bus control. Bit 25: MOV [s],X, data RAM into RX (p. 107). Bits 24-23: 10 MOV MUL,P, the multiplier's output
// into PH and PL; 11 MOV [s],P, data RAM into PL, sign extended into PH (p. 108). Bits 22-20: the source both
// transfers read, one field for the two.
#define DSP_X_TO_RX			(1UL << 25)
#define DSP_X_P_SHIFT			23
#define DSP_X_P_MASK			0x3UL
#define DSP_X_P_NONE			0x0
#define DSP_X_P_MUL			0x2
#define DSP_X_P_RAM			0x3
#define DSP_X_SOURCE_SHIFT		20

// Y-bus control. Bit 19: MOV [s],Y, data RAM into RY. Bits 18-17: 01 CLR A (p. 113), 10 MOV ALU,A, 11 MOV [s],A,
// data RAM into ACL, sign extended into ACH (p. 115). Bits 16-14: the source, one field for the two transfers.
#define DSP_Y_TO_RY			(1UL << 19)
#define DSP_Y_A_SHIFT			17
#define DSP_Y_A_MASK			0x3UL
#define DSP_Y_A_NONE			0x0
#define DSP_Y_A_CLEAR			0x1
#define DSP_Y_A_ALU			0x2
#define DSP_Y_A_RAM			0x3
#define DSP_Y_SOURCE_SHIFT		14

// The X- and Y-bus source, 3 bits: data RAM 0 to 3 at CT0-CT3 (M0-M3), and with bit 2 the same and the bank's CT
// incremented after the command (MC0-MC3) (p. 107, p. 115).
#define DSP_BUS_SOURCE_MASK		0x7UL
#define DSP_BUS_SOURCE_INCREMENT	0x4

// D1-bus control. Bits 13-12: 01 MOV SImm,[d], a signed 8-bit immediate (bits 7-0) into the destination (p. 118);
// 11 MOV [s],[d] (p. 119). Bits 11-8: the destination. Bits 3-0: MOV [s],[d]'s source.
#define DSP_D1_SHIFT			12
#define DSP_D1_MASK			0x3UL
#define DSP_D1_NONE			0x0
#define DSP_D1_IMMEDIATE		0x1
#define DSP_D1_SOURCE			0x3
#define DSP_D1_DEST_SHIFT		8
#define DSP_D1_DEST_MASK		0xFUL
#define DSP_D1_SOURCE_MASK		0xFUL
#define DSP_D1_IMMEDIATE_MASK		0xFFUL
#define DSP_D1_IMMEDIATE_MIN		(-128)
#define DSP_D1_IMMEDIATE_MAX		127

// The D1 bus's and the load immediate's destinations (p. 118, p. 119, p. 121): data RAM 0 to 3 with its CT
// incremented (MC0-MC3), RX, PL, RA0, WA0, LOP; TOP and CT0-CT3 on the D1 bus only; PC by a load immediate only,
// which also copies the old PC into TOP (the subroutine call, 4.4 p. 90).
#define DSP_DEST_MC0			0x0
#define DSP_DEST_RX			0x4
#define DSP_DEST_PL			0x5
#define DSP_DEST_RA0			0x6
#define DSP_DEST_WA0			0x7
#define DSP_DEST_LOP			0xA
#define DSP_DEST_TOP			0xB
#define DSP_DEST_CT0			0xC
#define DSP_DEST_PC			0xC

// MOV [s],[d]'s source (p. 119): data RAM 0 to 3 (M0-M3), the same with its CT incremented (MC0-MC3), the ALU's
// output's low 32 bits (ALL) and its bits 47-16 (ALH).
#define DSP_SOURCE_M0			0x0
#define DSP_SOURCE_MC0			0x4
#define DSP_SOURCE_ALL			0x9
#define DSP_SOURCE_ALH			0xA

// --- The load immediate (Figures 4.6 and 4.7, p. 120): the destination in bits 29-26; bit 25 clear, a signed 25-bit
// immediate in bits 24-0, moved always; bit 25 set, the status in bits 24-19 and a signed 19-bit immediate in bits
// 18-0, moved when the status holds.
#define DSP_MVI_DEST_SHIFT		26
#define DSP_MVI_DEST_MASK		0xFUL
#define DSP_MVI_CONDITIONAL		(1UL << 25)
#define DSP_MVI_STATUS_SHIFT		19
#define DSP_MVI_STATUS_MASK		0x3FUL
#define DSP_MVI_IMMEDIATE_BITS		25
#define DSP_MVI_CONDITIONAL_BITS	19

// The status of a conditional load immediate and of a conditional jump: bit 5 the flag's value that makes it true
// (set: the flag is 1), bits 3-0 the flags it tests: Z 0001, S 0010, C 0100, T0 1000, and 0011 Z or S (true when
// either is 1; with bit 5 clear, when both are 0). MVI Z p. 122, C p. 126; JMP Z p. 143, S p. 145, C p. 147, T0 p. 149,
// ZS p. 151; the tests of a flag at 0 (NZ, NS, NC, NT0, NZS) are on pages our copy lost (scu.cpp's codes).
#define DSP_STATUS_TRUE			0x20
#define DSP_STATUS_Z			0x01
#define DSP_STATUS_S			0x02
#define DSP_STATUS_ZS			0x03
#define DSP_STATUS_C			0x04
#define DSP_STATUS_T0			0x08

// --- DMA (Figures 4.8 and 4.9, p. 132): bits 17-15 the address add mode, bit 14 hold (DMAH: RA0 or WA0 keeps its
// value), bit 13 where the count is (clear: the immediate in bits 7-0; set: the data RAM word bits 2-0 name), bit 12
// the direction (clear: the D0 bus into the DSP's RAM, from RA0; set: the DSP's RAM onto the D0 bus, to WA0), bit
// 10 program RAM as the destination, bits 9-8 the data RAM bank.
#define DSP_DMA_ADD_SHIFT		15
#define DSP_DMA_ADD_MASK		0x7UL
#define DSP_DMA_HOLD			(1UL << 14)
#define DSP_DMA_COUNT_RAM		(1UL << 13)
#define DSP_DMA_TO_D0			(1UL << 12)
#define DSP_DMA_PROGRAM_RAM		(1UL << 10)
#define DSP_DMA_RAM_SHIFT		8
#define DSP_DMA_RAM_MASK		0x3UL
#define DSP_DMA_COUNT_MASK		0xFFUL
#define DSP_DMA_COUNT_SOURCE_MASK	0x7UL
// The address add modes, by their code: the number added to RA0 or WA0 after each long word (p. 133).
#define DSP_DMA_ADD_MODES		8
#define DSP_DMA_ADD_NUMBERS		{ 0, 1, 2, 4, 8, 16, 32, 64 }
// Address add number defaults to 1 when not explicitly specified (p. 133).
#define DSP_DMA_ADD_DEFAULT		1

// --- JMP (Figure 4.10, p. 141): bit 25 set, a conditional jump with its status in bits 24-19 (as the load
// immediate's); the address in bits 7-0.
#define DSP_JMP_CONDITIONAL		(1UL << 25)
#define DSP_JMP_STATUS_SHIFT		19
#define DSP_JMP_STATUS_MASK		0x3FUL
#define DSP_JMP_ADDRESS_MASK		0xFFUL

// --- The loop bottom (Figure 4.11, p. 153) and END (Figure 4.12, p. 156): bit 27 tells BTM (clear) from LPS (set, p.
// 155) and END (clear, p. 157) from ENDI (set).
#define DSP_LOOP_LPS			(1UL << 27)
#define DSP_END_INTERRUPT		(1UL << 27)

// The commands that take no operand, whole.
#define DSP_WORD_NOP			0x00000000UL
#define DSP_WORD_BTM			(DSP_KIND_LOOP << DSP_KIND_SHIFT)
#define DSP_WORD_LPS			((DSP_KIND_LOOP << DSP_KIND_SHIFT) | DSP_LOOP_LPS)
#define DSP_WORD_END			(DSP_KIND_END << DSP_KIND_SHIFT)
#define DSP_WORD_ENDI			((DSP_KIND_END << DSP_KIND_SHIFT) | DSP_END_INTERRUPT)

#endif
