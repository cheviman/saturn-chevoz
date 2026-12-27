/**
 *    Name:         vdp1_timing_test.h
 *    Description:  The VDP1 timing disc's cases and record (#428): lists of known commands, each timed from the
 *                  PTMR write that starts it to its draw end (EDSR's CEF), with COPR's progress on the way, on the
 *                  master's FRT. Shared by main.c and sdk/tests/vdp1_timing.py, which parses this file. With
 *                  VT_PARTS at 1 the cases are the second disc's (#524, vdp1_timing_parts.h); the kinds, the
 *                  CMDPMOD bits and the record serve both.
 *    Version:      0.3.0
 *    Created:      03-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */

#ifndef VDP1_TIMING_TEST_H
#define VDP1_TIMING_TEST_H

// 1 builds the second disc (#524); 2 the third (saturn-chevoz#226, #296).
#ifndef VT_PARTS
#define VT_PARTS		0
#endif

// ---------- The cases ----------
// CASE(name, kind, count, side, position, colour mode, pmod, gap):
//	kind		what each of the count commands is (VT_KIND_*)
//	count		how many of them, between the list's preamble and its draw end command
//	side		a polygon's or sprite's side in dots (squares)
//	position	where it is against the system clipping area, 320 x 224 (VT_POS_*)
//	colour mode	a sprite's colour mode, CMDPMOD bits 5-3 (ST-013-R3, CMDPMOD, p. 79): 0-4 the bank and lookup
//			table modes, 5 RGB
//	pmod		CMDPMOD bits on top of the case's own (VT_PMOD_*)
//	gap		the poll loop's wait between two reads, in loop iterations: the control that the reads from
//			the CPU don't slow the drawing (the same list with a gap must end at the same time, give or take
//			one read)
// Every list starts with the same preamble (the system clipping area and the local coordinates) and ends with a
// draw end command; END is the preamble and the draw end alone, the floor every other case is read against.
#define VT_KIND_END		0
#define VT_KIND_SKIP		1	// CMDCTRL JP 100B, "skip, next": the table scan halts here and the table
				// is left unread (ST-013-R3, 3.1, the command table flow)
#define VT_KIND_LOCAL		2	// a local coordinate command: processed, no dots
#define VT_KIND_POLYGON		3
#define VT_KIND_SPRITE		4	// a normal sprite

#define VT_POS_IN		0	// at (8, 8), inside the area
#define VT_POS_RIGHT		1	// wholly right of the area
#define VT_POS_STRADDLE		2	// half inside, across the right edge
#define VT_POS_BELOW		3	// wholly below the area
#define VT_POS_ENTER		4	// starts far left of the area and ends inside it: lines that come in

// CMDPMOD (ST-013-R3, p. 79).
#define VT_PMOD_NONE		0x0000
#define VT_PMOD_PCLP		0x0800	// bit 11, pre-clipping disable
#define VT_PMOD_MESH		0x0100	// bit 8
#define VT_PMOD_ECD_SPD		0x00C0	// bits 7 and 6: no end codes, transparent dots drawn (every dot is written)
#define VT_PMOD_SHADOW		0x0001	// colour calculation 001B
#define VT_PMOD_HALF_LUM	0x0002	// 010B
#define VT_PMOD_HALF_TRANS	0x0003	// 011B
#define VT_PMOD_GOURAUD		0x0004	// 100B

#if VT_PARTS == 2
#include "vdp1_timing_shrink.h"
#elif VT_PARTS
#include "vdp1_timing_parts.h"
#else
#define VT_CASES(CASE) \
	CASE(END,		VT_KIND_END,		0,	0,	VT_POS_IN,	0, VT_PMOD_NONE,	0) \
	CASE(SKIP_16,		VT_KIND_SKIP,		16,	0,	VT_POS_IN,	0, VT_PMOD_NONE,	0) \
	CASE(SKIP_64,		VT_KIND_SKIP,		64,	0,	VT_POS_IN,	0, VT_PMOD_NONE,	0) \
	CASE(SKIP_256,		VT_KIND_SKIP,		256,	0,	VT_POS_IN,	0, VT_PMOD_NONE,	0) \
	CASE(SKIP_1024,		VT_KIND_SKIP,		1024,	0,	VT_POS_IN,	0, VT_PMOD_NONE,	0) \
	CASE(LOCAL_16,		VT_KIND_LOCAL,		16,	0,	VT_POS_IN,	0, VT_PMOD_NONE,	0) \
	CASE(LOCAL_64,		VT_KIND_LOCAL,		64,	0,	VT_POS_IN,	0, VT_PMOD_NONE,	0) \
	CASE(LOCAL_256,		VT_KIND_LOCAL,		256,	0,	VT_POS_IN,	0, VT_PMOD_NONE,	0) \
	CASE(LOCAL_1024,	VT_KIND_LOCAL,		1024,	0,	VT_POS_IN,	0, VT_PMOD_NONE,	0) \
	CASE(POLY_8,		VT_KIND_POLYGON,	16,	8,	VT_POS_IN,	0, VT_PMOD_NONE,	0) \
	CASE(POLY_16,		VT_KIND_POLYGON,	16,	16,	VT_POS_IN,	0, VT_PMOD_NONE,	0) \
	CASE(POLY_32,		VT_KIND_POLYGON,	16,	32,	VT_POS_IN,	0, VT_PMOD_NONE,	0) \
	CASE(POLY_64,		VT_KIND_POLYGON,	16,	64,	VT_POS_IN,	0, VT_PMOD_NONE,	0) \
	CASE(POLY_128,		VT_KIND_POLYGON,	16,	128,	VT_POS_IN,	0, VT_PMOD_NONE,	0) \
	CASE(SPR64_M0,		VT_KIND_SPRITE,		16,	64,	VT_POS_IN,	0, VT_PMOD_ECD_SPD,	0) \
	CASE(SPR64_M1,		VT_KIND_SPRITE,		16,	64,	VT_POS_IN,	1, VT_PMOD_ECD_SPD,	0) \
	CASE(SPR64_M2,		VT_KIND_SPRITE,		16,	64,	VT_POS_IN,	2, VT_PMOD_ECD_SPD,	0) \
	CASE(SPR64_M3,		VT_KIND_SPRITE,		16,	64,	VT_POS_IN,	3, VT_PMOD_ECD_SPD,	0) \
	CASE(SPR64_M4,		VT_KIND_SPRITE,		16,	64,	VT_POS_IN,	4, VT_PMOD_ECD_SPD,	0) \
	CASE(SPR64_M5,		VT_KIND_SPRITE,		16,	64,	VT_POS_IN,	5, VT_PMOD_ECD_SPD,	0) \
	CASE(SPR16_M0,		VT_KIND_SPRITE,		16,	16,	VT_POS_IN,	0, VT_PMOD_ECD_SPD,	0) \
	CASE(SPR32_M0,		VT_KIND_SPRITE,		16,	32,	VT_POS_IN,	0, VT_PMOD_ECD_SPD,	0) \
	CASE(SPR8_M5,		VT_KIND_SPRITE,		16,	8,	VT_POS_IN,	5, VT_PMOD_ECD_SPD,	0) \
	CASE(SPR16_M5,		VT_KIND_SPRITE,		16,	16,	VT_POS_IN,	5, VT_PMOD_ECD_SPD,	0) \
	CASE(SPR32_M5,		VT_KIND_SPRITE,		16,	32,	VT_POS_IN,	5, VT_PMOD_ECD_SPD,	0) \
	CASE(POLY64_SHAD,	VT_KIND_POLYGON,	16,	64,	VT_POS_IN,	0, VT_PMOD_SHADOW,	0) \
	CASE(POLY64_HLUM,	VT_KIND_POLYGON,	16,	64,	VT_POS_IN,	0, VT_PMOD_HALF_LUM,	0) \
	CASE(POLY64_HTRN,	VT_KIND_POLYGON,	16,	64,	VT_POS_IN,	0, VT_PMOD_HALF_TRANS,	0) \
	CASE(POLY64_GOUR,	VT_KIND_POLYGON,	16,	64,	VT_POS_IN,	0, VT_PMOD_GOURAUD,	0) \
	CASE(POLY64_MESH,	VT_KIND_POLYGON,	16,	64,	VT_POS_IN,	0, VT_PMOD_MESH,	0) \
	CASE(RIGHT_PC0,		VT_KIND_POLYGON,	16,	64,	VT_POS_RIGHT,	0, VT_PMOD_NONE,	0) \
	CASE(RIGHT_PC1,		VT_KIND_POLYGON,	16,	64,	VT_POS_RIGHT,	0, VT_PMOD_PCLP,	0) \
	CASE(STRAD_PC0,		VT_KIND_POLYGON,	16,	64,	VT_POS_STRADDLE,0, VT_PMOD_NONE,	0) \
	CASE(STRAD_PC1,		VT_KIND_POLYGON,	16,	64,	VT_POS_STRADDLE,0, VT_PMOD_PCLP,	0) \
	CASE(BELOW_PC0,		VT_KIND_POLYGON,	16,	64,	VT_POS_BELOW,	0, VT_PMOD_NONE,	0) \
	CASE(BELOW_PC1,		VT_KIND_POLYGON,	16,	64,	VT_POS_BELOW,	0, VT_PMOD_PCLP,	0) \
	CASE(ENTER_PC0,		VT_KIND_POLYGON,	16,	64,	VT_POS_ENTER,	0, VT_PMOD_NONE,	0) \
	CASE(ENTER_PC1,		VT_KIND_POLYGON,	16,	64,	VT_POS_ENTER,	0, VT_PMOD_PCLP,	0) \
	CASE(POLY64_GAP16,	VT_KIND_POLYGON,	16,	64,	VT_POS_IN,	0, VT_PMOD_NONE,	16) \
	CASE(POLY64_GAP64,	VT_KIND_POLYGON,	16,	64,	VT_POS_IN,	0, VT_PMOD_NONE,	64) \
	CASE(POLY64_GAP256,	VT_KIND_POLYGON,	16,	64,	VT_POS_IN,	0, VT_PMOD_NONE,	256)

#define VT_CASE_COUNT		41
// The cases whose COPR timeline is kept (their first run): SKIP_64, POLY_64 and SPR64_M5, by their index in
// VT_CASES.
#define VT_TIMELINE_CASE_0	2
#define VT_TIMELINE_CASE_1	12
#define VT_TIMELINE_CASE_2	19
#endif

// Each case is run this many times in a row: the spread says how far one run is from the next.
#define VT_REPEATS		3
// The cases whose COPR timeline is kept.
#define VT_TIMELINES		3
// The first changes of COPR kept for a timeline case.
#define VT_TIMELINE_ENTRIES	32

// ---------- The record ----------
// In VDP2 VRAM at VT_RECORD_OFFSET (from VDP2 VRAM's start, as the emulator's dump is), where bus_timing keeps its
// own (bus_timing_test.h: below the area the VDP2 cases use); 32-bit words, big-endian:
//	VT_W_MAGIC				VT_MAGIC
//	VT_W_RUNS + 3 (k * VT_REPEATS + r)	case k's run r: the ticks from the PTMR write to the read that saw CEF,
//	          + 1, + 2			the reads made, and the first read's EDSR
//	VT_W_TIMELINE + 2 (t * ENTRIES + e)	timeline t's change e: COPR, and the ticks at the read that saw it
//	              + 1
//	VT_W_TIMELINE_COUNT + t			timeline t's changes kept
//	VT_W_DONE				VT_DONE, written last
//	VT_W_DOTS + k				the second disc's: the dots case k left in the frame buffer
#define VT_RECORD_OFFSET	0x5C000
#define VT_MAGIC		0x56313254UL	// "V12T"
#define VT_DONE			0x444F4E45UL	// "DONE"
#define VT_W_MAGIC		0
#define VT_W_RUNS		1
#define VT_RUN_WORDS		3
#define VT_W_TIMELINE		(VT_W_RUNS + VT_RUN_WORDS * VT_CASE_COUNT * VT_REPEATS)
#define VT_W_TIMELINE_COUNT	(VT_W_TIMELINE + 2 * VT_TIMELINES * VT_TIMELINE_ENTRIES)
#define VT_W_DONE		(VT_W_TIMELINE_COUNT + VT_TIMELINES)
#if VT_PARTS
#define VT_W_DOTS		(VT_W_DONE + 1)
#define VT_RECORD_WORDS		(VT_W_DOTS + VT_CASE_COUNT)
#else
#define VT_RECORD_WORDS		(VT_W_DONE + 1)
#endif

// A run that hasn't seen CEF after this many ticks is given up: 4,194,304 cycles, sixteen times POLY_128's 262,144
// dots at a cycle a dot.
#define VT_TIMEOUT_TICKS	0x80000UL
// The ticks a timed-out run records.
#define VT_TIMED_OUT		0xFFFFFFFFUL

// The FRT at phi/8 (cpu_frt_init's CPU_FRT_CLOCK_DIV_8): one tick per 8 CPU cycles, as bus_timing counts it.
#define VT_CYCLES_PER_TICK	8

// VDP1 VRAM past the command tables (main.c's MAX_TABLES of 32 bytes, 0x8060): the character, the colour lookup
// table and the Gouraud shading table the cases share.
#define CHAR_OFFSET		0x40000
#define LUT_OFFSET		0x48000
#define GOURAUD_OFFSET		0x48100

#endif /* VDP1_TIMING_TEST_H */
