/**
 *    Name:         dsp_dis.h
 *    Description:  The SCU DSP's disassembler (#49): a command's 32-bit word as the text satdsp's assembler reads.
 *                  Its own file, apart from satdsp's command line, so the emulator (emu/) compiles it too and shows
 *                  the DSP's program in its dumps and its trace.
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */

#ifndef SATDSP_DSP_DIS_H
#define SATDSP_DSP_DIS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// The longest text dsp_disassemble writes, with its end: an operation command with its ALU, X-bus, Y-bus and
// D1-bus parts all there, "RL8  MOV MC3,X  MOV MC3,P  MOV MC3,Y  MOV MC3,A  MOV -128,WA0", is 60 characters, and as
// a data word's comment it has 16 before it and 16 after.
#define DSP_DISASSEMBLY_MAX		112

// Writes the command word holds into text (size bytes, DSP_DISASSEMBLY_MAX is enough) as dsp_assemble reads it,
// and returns text. The same text assembles back into the same word: a word that is no command is written as the
// data word it is, "DW 0x........"; one that is a command with a bit set where the command has no field, the same,
// with the command and those bits after it as a comment, "DW 0x........ ; <command>, and 0x........". Real programs
// have them: the BIOS's own (1.00a, U) holds 0x00861540, MOV M0,A and MOV 64,PL with bit 23 set, the X bus's choice
// of what goes to P without the bit that moves it.
const char *dsp_disassemble(uint32_t word, char *text, size_t size);

#ifdef __cplusplus
}
#endif

#endif
