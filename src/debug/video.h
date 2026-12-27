/**
 *    Name:         video.h
 *    Description:  The debugging core's video viewers (#262): what the video hardware does with the program's data.
 *                  VDP1's command list as its walk reads it, each table decoded with the dots it writes and its time;
 *                  VDP2's screens as it obeys their registers, its cycle patterns bank by bank; and the VRAM each of
 *                  them reads. The MCP's tools and the window's development layer (#266) show the same data.
 *    Version:      0.2.0
 *    Created:      21-12-2026
 *    Modified:     26-12-2026 (0.2.0: #322), 21-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <functional>
#include <string>
#include <vector>

// Every call observes, as the debugging core's other reads (debugger.h): the machine is saved before and put back
// after, so a run that calls them is the run that doesn't, byte for byte. They decode with the chips' own code: the
// VDP1's walk draws the list again (Vdp1::dotRecord), the VDP2's decoding is the one it composes the frame with
// (Vdp2::configFromRegisters, _readPatternsCycle). Between two frames only, as a screenshot: a stop that holds a frame
// is refused with the reason. Throws DebugError (debugger.h).
namespace saturn
{
namespace debug
{
	// ---- VDP1 ----

	// A command table (ST-013-R3 chapter 6, the command table's 20H bytes, p. 70 on), decoded.
	struct Vdp1Table
	{
		int index = 0;              // in the walk's order
		uint32_t address = 0;       // in VDP1 VRAM
		std::array<uint16_t, 16> words{};   // the table's 16 words as VRAM holds them: CMDCTRL first
		// CMDCTRL: END (bit 15, never in the list: the walk stops there), JP (bits 14-12), ZP (11-8), Dir (5-4),
		// Comm (3-0), p. 70.
		bool skip = false;          // JP's bit 14: the table is read and nothing drawn
		const char* jump = "next";  // JP's bits 13-12: next, assign, call or return
		const char* command = "";   // Comm: normal sprite, scaled sprite, distorted sprite, polygon, polyline, line,
		                            // user clipping, system clipping, local coordinates, or invalid (which ends the list)
		int zoomPoint = 0;          // ZP, a scaled sprite's
		int direction = 0;          // Dir: bit 0 the character turned over left to right, bit 1 top to bottom
		uint32_t link = 0;          // CMDLINK * 8: where assign and call go
		// CMDPMOD (p. 79): MSB on (15), high-speed shrink (12), pre-clipping disabled (11), the user clipping (10-9),
		// mesh (8), end code disabled (7), transparent dot disabled (6), the colour mode (5-3) and calculation (2-0).
		bool msbOn = false, highSpeedShrink = false, preClippingOff = false, mesh = false, endCodeOff = false,
			transparentOff = false;
		int userClipping = 0;
		int colorMode = 0;
		int colorCalculation = 0;
		uint16_t color = 0;         // CMDCOLR: a colour bank, a lookup table's address / 8, or an RGB colour
		uint32_t character = 0;     // CMDSRCA * 8
		int characterWidth = 0;     // CMDSIZE's bits 13-8 * 8
		int characterHeight = 0;    // and its bits 7-0
		std::array<int32_t, 4> x{}, y{};    // vertices A to D as the VDP1 takes them (13 bits, vdp1.h's VDP1_VERTEX_BITS)
		uint32_t gouraud = 0;       // CMDGRDA * 8
		// The time: the table's fetch and what it drew, in VDP1 (system) clocks (vdp1.h's costs, #157 #207), and the
		// clock the table's fetch starts at, counted from the drawing's start.
		double cycles = 0;
		double start = 0;
		// The frame buffer dots the table wrote (Vdp1::DotRecord), and their box in the bank: -1 with none.
		size_t dots = 0;
		int left = -1, top = -1, right = -1, bottom = -1;
	};

	struct Vdp1List
	{
		std::vector<Vdp1Table> tables;
		// How the walk ended: "end" (the draw end table, at `end`), "invalid" (an invalid command, the list's last
		// table, ends it without its draw end), or "limit" (the walk's 4000 tables without a draw end: a loop).
		std::string ended;
		uint32_t end = 0;
		double cycles = 0;          // every table's, the draw end's fetch included
		// The bank drawn: its dots across and down and its bits a dot (TVMR, ST-013-R3 4.1), and whether it is drawn a
		// line in two (FBCR's DIE, double interlace).
		int bankWidth = 0, bankHeight = 0, bits = 16;
		bool doubleInterlace = false;
	};

	// The list VDP1 VRAM holds now, walked from its top as a drawing walks it and drawn again into the draw bank, with
	// the registers the drawing takes (local coordinates and clipping as the last walk left them, TVMR, FBCR's
	// switch settings) and the bank erased as a drawing's start erases it.
	// `dots`, when given: each table's dots, as bank dot indices (y * bankWidth + x), in the order written.
	//? The list is VRAM's now, not the one the frame on screen was drawn from: a program that wrote the next list
	//? since shows that one. A list past a field (transfer-over, ST-013-R3 4.6) is drawn whole: `start` and `cycles`
	//? say how far the field's time reached.
	Vdp1List vdp1List(std::vector<std::vector<uint32_t>>* dots = nullptr);

	// Calls `compose` with the VDP1's list drawn again without what `off` names (Vdp1::VIEW_*), shown in place of
	// the frame on screen, and puts the chips back: the machine never sees it (docs/debug-contract.md section 8).
	// `off` 0: only `compose`. Between two frames, with no composition in hand. Throws DebugError.
	//? The list is VRAM's now, as vdp1List's: a program that wrote the next one since shows that one. A frame that
	//? drew over what the last left (no erase) shows the list alone.
	void withVdp1Off(unsigned off, const std::function<void()>& compose);

	// The frame as screenshot composes it, with the dots table `index` wrote tinted: a PNG. A bank dot (x, y) is the
	// frame's dot (x, y).
	//? So it is in the frames the VDP2 reads the bank dot for dot (no rotation of the sprite layer, a 16-bit bank or
	//? an 8-bit one at its width); in the others the tint is put where the bank's dot would be, not measured.
	std::vector<uint8_t> vdp1Highlight(int index, int& width, int& height);

	// ---- VDP2 ----

	// A screen as the VDP2 composes it (Vdp2::LayerConfig): what its registers say, decoded by the VDP2's own code.
	struct Vdp2Screen
	{
		std::string name;           // nbg0-nbg3, rbg0, rbg1
		bool drawn = true;          // false: the cycle patterns leave it out of the frame (see cycleFaults)
		bool bitmap = false;
		int cellDots = 8;           // a cell's dots a side (8 or 16), CHCTLA/B's character size
		int colors = 16;            // 16, 256, 2048, 32768 or 16770000 (CHCTLA/B's NxCHCN, ST-058-R2 p. 60)
		int nameWords = 1;          // PNCN: a pattern name's words, 1 or 2
		int planeWidth = 1, planeHeight = 1;    // PLSZ: pages across and down
		int planes = 0;             // the map's planes (4 for NBGs, 16 for rotation screens)
		std::vector<uint32_t> planeAddresses;   // each plane's start in VDP2 VRAM
		uint32_t planeBytes = 0;    // one plane's pattern names
		int bitmapWidth = 0, bitmapHeight = 0;
		uint32_t bitmapAddress = 0;
		double scrollX = 0, scrollY = 0;        // with the fraction
		double zoomX = 1, zoomY = 1;            // the coordinate increment: 1 is the dot as it is
		int priority = 0;           // PRINA-PRIR
		bool colorCalculation = false;
		int ratio = 0;              // CCRNA-CCRR's ratio, 0-31
		int colorRamOffset = 0;     // CRAOFA/B, as an index into colour RAM
		bool transparentCode = true;    // TPON clear: dot code 0 is transparent
		bool lineScroll = false, verticalCellScroll = false, lineColor = false, shadow = false;
		int mosaicX = 1, mosaicY = 1;
		std::array<int, 3> colorOffset{};       // CLOFEN's offset in force, 0 0 0 without
	};

	// The cycle patterns as the VDP2 obeys them (ST-058-R2 pp. 31-41).
	struct Vdp2Cycles
	{
		uint16_t ramctl = 0;
		bool splitA = false, splitB = false;    // RAMCTL VRAMD, VRBMD
		int timings = 8;            // T0-T7, or T0-T3 in hi-res and exclusive monitor
		std::array<uint16_t, 8> registers{};    // CYCA0L, CYCA0U, CYCA1L, CYCA1U, CYCB0L, CYCB0U, CYCB1L, CYCB1U
		// [bank a0, a1, b0, b1][T0-T7]: the register's 4-bit value, and what the VDP2 does in that slot (15, no
		// access, where the register is ignored: a bank not split, one a rotation screen takes, T4-T7 in hi-res)
		std::array<std::array<int, 8>, 4> value{}, obeyed{};
		std::vector<std::string> faults;        // "<screen> <read> <detail>" (Vdp2::CycleFault)
	};
	// An access command's name, Table 3.5 (p. 40): "nbg0 pattern name" ... "nbg3 character", "not allowed",
	// "nbg0 vertical cell scroll", "nbg1 vertical cell scroll", "cpu", "none".
	const char* cycleName(int value);

	struct Vdp2State
	{
		bool displayOff = false;    // TVMD's DISP clear: no screen is read
		std::vector<Vdp2Screen> screens;    // the screens BGON shows, in its order
		std::array<int, 3> back{};          // the back screen's colour (its first line's when it has one a line)
		Vdp2Cycles cycles;
	};
	Vdp2State vdp2State();

	// ---- VRAM occupancy ----

	// A range of a memory and what reads it there.
	struct VramRegion
	{
		uint32_t start = 0;         // from the memory's first byte
		uint32_t end = 0;           // past its last
		std::string what;           // e.g. "vdp1 table 3 command", "nbg0 pattern names plane 0", "nbg1 characters"
		std::vector<std::string> writers;   // who wrote its bytes last, with load's recordWrites; empty without it
	};
	// memory: "vdp1-vram", "vdp2-vram" or "cram". The ranges in address order; two readers of one byte give two
	// ranges. What VDP1 VRAM holds is what the walk read (tables, characters, lookup tables, Gouraud tables); VDP2
	// VRAM's, what the screens shown read (pattern names, characters, bitmaps, the back screen's and line tables);
	// colour RAM's, the palettes the screens' pattern names and the sprites' colour banks pick.
	// Also (#322): the line scroll and vertical cell scroll tables, the rotation screens' parameter and coefficient
	// tables, and in colour RAM the entries the sprites' palette dots on screen read.
		// Writers (#321) need load's recordWrites; `namer` names one (without it: "master 06004012"). "sound-ram" is a map
	// of them alone, nothing in it being described by a register: the runs of bytes one writer wrote, what "written".
	struct VramWriter
	{
		std::string who;            // "master", "slave", "68000", "scu-dma", "scu-dsp"
		int level = -1;             // the SCU DMA's
		uint32_t pc = 0;            // the instruction: an SH-2's (for scu-dma, the one that enabled the level), the 68000's
		uint32_t ret = 0;           // an SH-2's PR then: its function's return address, to name who asked for the load
	};
	using WriterNamer = std::function<std::string(const VramWriter&)>;
	std::vector<VramRegion> vramMap(const std::string& memory, const WriterNamer& namer = nullptr);
}
}
