/**
 *    Name:         draw_time.cpp
 *    Description:  The VDP1's drawing on the system clock (#146) against the console's time (#157), through the whole
 *                  machine. An SH-2 program, written here from the SH7604 manual's code tables, stands for the BIOS:
 *                  it writes 01B to PTMR, which starts the drawing (ST-013-R3 4.3, p. 45), and counts its loops until
 *                  the SCU's interrupt status shows the sprite draw end (SCU User's Manual, IST bit 13, p. 58). The
 *                  lists are the ones sdk/tests/vdp1_timing's two discs timed on a console (06-12-2026, the figures
 *                  on #157, and 18-12-2026, on #207), written into VDP1 VRAM by the test. It checks:
 *                  - every case's time from the PTMR write to the draw end, less SKIP_16's, is the console's least
 *                    figure less SKIP_16's, within the two cases' poll spacing on the console (their cycles over
 *                    their reads): what the console's poll loop can't tell apart. The difference cancels the poll
 *                    loop's own latency, which the native's CPU sets, not its VDP1;
 *                  - SCL_32's and SCL_H32's times less SCL_64's, within the few cycles the console's three runs hold
 *                    them to (#376), which the check above, two passes wide, doesn't see;
 *                  - a list longer than its field is cut at the change: ten polygons the size of the screen, in
 *                    1-cycle mode, leave BEF at 0 ("transfer-over", 4.6, p. 52-53) and no draw end;
 *                  - a list whose table links to itself has no draw end to fetch: CEF stays 0 (4.6, p. 53), and the
 *                    machine goes on (the walk stops at VDP1_VRAM_TABLES and waits for the change).
 *                  - ENDR (4.5, p. 51), written by the program once COPR reaches a polygon's table, stops the drawing
 *                    there: later polygons aren't drawn, no draw end, CEF at 0, COPR kept, no resume in the next field
 *                    (#158). Its control, the same list with no ENDR, draws every polygon;
 *                  - a state saved in a drawing that has walked more than 4000 tables loads and goes on as the run that
 *                    didn't stop (#172).
 *                  The control: the same test on the native before #207 (9c1ec2dc), which charged only #157's parts:
 *                  it fails 56 of the checks (POLY_32 of the first disc, 55 of the second's 66 compared) and passes the
 *                  rest.
 *    Version:      0.4.2
 *    Created:      03-12-2026
 *    Modified:     28-12-2026 (0.4.2: #376, the sprites drawn shorter than their character),
 *                  21-12-2026 (0.4.1: the discs' header from chevoz's copy of saturn-fullset's, #300),
 *                  18-12-2026 (#207: the second disc's 72 cases)
 *    Author:       Sebastian Toyos
 */
#include "machine/machine.h"

// The second disc's cases are its own table, the one its program is built from (#207).
#define VT_PARTS	1
#include "../../third_party/saturn-fullset/sdk/tests/vdp1_timing/vdp1_timing_test.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <string>
#include <vector>

namespace
{
	using namespace saturn::machine;

	// The boot ROM's size (512 KB) and where the program starts, past the vectors.
	constexpr size_t ROM_BYTES = 0x80000;
	constexpr uint32_t CODE_AT = 0x100;
	// Power-on reset: the SH-2 takes its PC from vector 0 and its SP from vector 1 (SH7604 manual, table 4.4); the
	// status register's mask starts at 15, so no interrupt is taken and the SCU's status bit is read instead.
	constexpr uint32_t RESET_SP = 0x06100000;

	// The VDP1's registers through the cache-through area (ST-013-R3 Table 4.1, p. 34): TVMR, FBCR, PTMR; EDSR.
	constexpr uint32_t VDP1_REGS = 0x25D00000;
	constexpr uint32_t TVMR = VDP1_REGS + 0x0, FBCR = VDP1_REGS + 0x2, PTMR = VDP1_REGS + 0x4;
	constexpr uint32_t EDSR_OFFSET = 0x10;
	constexpr uint32_t EDSR_BEF = 0x1, EDSR_CEF = 0x2;   // 4.6, p. 52
	constexpr uint32_t TVMR_NORMAL = 0x0;    // 16 bits a pixel, 512 x 256 (4.1, p. 36)
	constexpr uint32_t FBCR_ONE_CYCLE = 0x0; // FCM 0: the frame changes every field (4.2, p. 38)
	constexpr uint32_t FBCR_NO_CHANGE = 0x2; // FCM 1, FCT 0: no change until one is asked for
	constexpr uint32_t PTM_ON_WRITE = 0x1;   // 4.3, p. 45
	// ENDR, which forces the drawing to end (4.5, p. 51), and COPR, the table the VDP1 is at (4.8, p. 55).
	constexpr uint32_t ENDR = VDP1_REGS + 0xC, COPR = VDP1_REGS + 0x14;
	constexpr uint32_t COPR_OFFSET = 0x14;
	// When the program writes ENDR: never (the control), once COPR reaches a table, or once the draw end came.
	enum class Endr { NEVER, AT_TABLE, AFTER_END };
	// The table of the polygon ENDR is written in: the sixth polygon's (tables 0 and 1 are the preamble's), so some
	// polygons are before it and some after.
	constexpr int ENDR_TABLE = 7;
	// The list ENDR cuts: polygons of 32 x 32 in rows of 8, far enough apart to tell which were drawn.
	constexpr int ENDR_POLYGONS = 16;
	constexpr int ENDR_SIDE = 32, ENDR_STEP = 36, ENDR_ROW = 8;
	// The skipped tables that take the drawing's command count past the 4000 a state's check read (#172): their time is
	// 16.471 cycles each (vdp1.h, VDP1_TABLE_COST), so 4500 of them fit the field with the polygons still to come.
	constexpr int SKIPPED_TABLES = 4500;
	// The SCU's interrupt status (SCU User's Manual Figure 3.22, p. 58): bit 13, the sprite draw end.
	constexpr uint32_t SCU_IST = 0x25FE00A4;
	constexpr uint32_t IST_OFFSET = 0xA4;
	constexpr uint32_t IST_SPRITE_END = 1u << 13;
	// Where the program keeps its count, and where it marks the draw end it saw: work RAM high, cache-through.
	constexpr uint32_t COUNT_AT = 0x26000F00, DONE_AT = 0x26000F04;
	constexpr uint32_t WRAM_H = 0x26000000;

	// The command tables (ST-013-R3 chapter 7): 20H bytes apart, CMDCTRL at +00H, CMDLINK at +02H, CMDCOLR at +06H,
	// the vertices from +0CH (XA, YA, XB, YB, XC, YC, XD, YD).
	constexpr uint32_t TABLE_BYTES = 0x20;
	constexpr uint16_t CMD_POLYGON = 0x0004, CMD_SYSTEM_CLIP = 0x0009, CMD_LOCAL = 0x000A, CMD_END = 0x8000;
	constexpr uint16_t JP_ASSIGN = 0x1000;   // jump mode 001B: to CMDLINK (7.1, p. 110)
	constexpr uint16_t RGB_WHITE = 0xFFFF;
	constexpr int SCREEN_W = 320, SCREEN_H = 224;
	constexpr int SMALL_SIDE = 16;
	// Polygons the size of the screen, more than two fields' drawing (main).
	constexpr int LONG_POLYGONS = 10;
	// The fields a case is run for: its draw end comes in the second at the latest (ENTER_PC1).
	constexpr int FRAMES_CASE = 3;

	// The SH7604's instruction codes (hardware manual, tables 2.12-2.16).
	uint16_t movlPc(int n, int disp) { return static_cast<uint16_t>(0xD000 | (n << 8) | (disp & 0xFF)); }   // MOV.L @(disp,PC),Rn  1101nnnndddddddd
	uint16_t movwStore(int n, int m) { return static_cast<uint16_t>(0x2001 | (n << 8) | (m << 4)); }        // MOV.W Rm,@Rn          0010nnnnmmmm0001
	uint16_t movlStore(int n, int m) { return static_cast<uint16_t>(0x2002 | (n << 8) | (m << 4)); }        // MOV.L Rm,@Rn          0010nnnnmmmm0010
	uint16_t movlLoad(int n, int m) { return static_cast<uint16_t>(0x6002 | (n << 8) | (m << 4)); }         // MOV.L @Rm,Rn          0110nnnnmmmm0010
	uint16_t tst(int n, int m) { return static_cast<uint16_t>(0x2008 | (n << 8) | (m << 4)); }              // TST Rm,Rn             0010nnnnmmmm1000
	uint16_t addImm(int n, int i) { return static_cast<uint16_t>(0x7000 | (n << 8) | (i & 0xFF)); }         // ADD #imm,Rn           0111nnnniiiiiiii
	uint16_t bt(int disp) { return static_cast<uint16_t>(0x8900 | (disp & 0xFF)); }                         // BT disp               10001001dddddddd
	uint16_t bra(int disp) { return static_cast<uint16_t>(0xA000 | (disp & 0xFFF)); }                       // BRA disp              1010dddddddddddd
	uint16_t movImm(int n, int i) { return static_cast<uint16_t>(0xE000 | (n << 8) | (i & 0xFF)); }         // MOV #imm,Rn           1110nnnniiiiiiii
	uint16_t movwLoad(int n, int m) { return static_cast<uint16_t>(0x6001 | (n << 8) | (m << 4)); }         // MOV.W @Rm,Rn          0110nnnnmmmm0001
	uint16_t cmpHs(int n, int m) { return static_cast<uint16_t>(0x3002 | (n << 8) | (m << 4)); }            // CMP/HS Rm,Rn          0011nnnnmmmm0010
	uint16_t bf(int disp) { return static_cast<uint16_t>(0x8B00 | (disp & 0xFF)); }                         // BF disp               10001011dddddddd
	const uint16_t NOP = 0x0009;

	void putLong(std::vector<uint8_t>& rom, uint32_t at, uint32_t v)
	{
		rom[at] = static_cast<uint8_t>(v >> 24); rom[at + 1] = static_cast<uint8_t>(v >> 16);
		rom[at + 2] = static_cast<uint8_t>(v >> 8); rom[at + 3] = static_cast<uint8_t>(v);
	}

	// The program: TVMR, FBCR, then PTMR (01B); with Endr::AT_TABLE, a loop on COPR until it reaches ENDR_TABLE's table
	// and 0000H to ENDR; then the loop: read IST, count, store the count, until bit 13; then the mark, ENDR if asked
	// for after the end, and a jump to itself. MOV.L @(disp,PC) reads (PC & ~3) + 4 + disp * 4 (table 2.12's note); BT,
	// BF and BRA go to PC + 4 + disp * 2 (table 2.16).
	std::vector<uint8_t> romOf(uint32_t tvmr, uint32_t fbcr, Endr endr)
	{
		std::vector<uint8_t> rom(ROM_BYTES, 0);
		putLong(rom, 0, CODE_AT);
		putLong(rom, 4, RESET_SP);
		struct Literal { int reg; uint32_t value; };
		const std::vector<Literal> literals = {
			{ 1, TVMR }, { 2, tvmr }, { 8, FBCR }, { 9, fbcr }, { 10, PTMR }, { 11, PTM_ON_WRITE },
			{ 3, SCU_IST }, { 4, IST_SPRITE_END }, { 6, COUNT_AT }, { 7, DONE_AT },
			// COPR holds the table's address / 8 (4.8, p. 55).
			{ 12, COPR }, { 13, ENDR_TABLE * TABLE_BYTES / 8 }, { 14, ENDR },
		};
		std::vector<uint16_t> code;
		std::vector<uint32_t> loadAt;
		for(size_t i = 0; i < literals.size(); i++) { loadAt.push_back(CODE_AT + 2 * static_cast<uint32_t>(code.size())); code.push_back(0); }
		code.push_back(movImm(5, 0));          // r5 = 0, the count
		code.push_back(movwStore(1, 2));       // TVMR
		code.push_back(movwStore(8, 9));       // FBCR
		code.push_back(movwStore(10, 11));     // PTMR: the drawing starts
		const auto forceEnd = [&code]() { code.push_back(movImm(0, 0)); code.push_back(movwStore(14, 0)); };
		if(endr == Endr::AT_TABLE)
		{
			const uint32_t waitAt = CODE_AT + 2 * static_cast<uint32_t>(code.size());
			code.push_back(movwLoad(0, 12));   // r0 = COPR (under 8000H: no sign to extend)
			code.push_back(cmpHs(0, 13));      // T = r0 >= ENDR_TABLE's COPR
			const uint32_t bfAt = CODE_AT + 2 * static_cast<uint32_t>(code.size());
			code.push_back(bf((static_cast<int>(waitAt) - static_cast<int>(bfAt + 4)) / 2));
			forceEnd();
		}
		const uint32_t loopAt = CODE_AT + 2 * static_cast<uint32_t>(code.size());
		code.push_back(movlLoad(0, 3));        // r0 = IST
		code.push_back(addImm(5, 1));          // count
		code.push_back(movlStore(6, 5));       // @COUNT_AT = r5
		code.push_back(tst(0, 4));             // T = (r0 & bit 13) == 0
		const uint32_t btAt = CODE_AT + 2 * static_cast<uint32_t>(code.size());
		code.push_back(bt((static_cast<int>(loopAt) - static_cast<int>(btAt + 4)) / 2));
		code.push_back(movlStore(7, 4));       // @DONE_AT = bit 13: the draw end was seen
		if(endr == Endr::AFTER_END) forceEnd();
		const uint32_t braAt = CODE_AT + 2 * static_cast<uint32_t>(code.size());
		code.push_back(bra((static_cast<int>(braAt) - static_cast<int>(braAt + 4)) / 2));
		code.push_back(NOP);
		const uint32_t poolAt = (CODE_AT + 2 * static_cast<uint32_t>(code.size()) + 3) & ~3u;
		for(size_t i = 0; i < literals.size(); i++)
		{
			const uint32_t at = poolAt + 4 * static_cast<uint32_t>(i);
			putLong(rom, at, literals[i].value);
			const uint32_t base = (loadAt[i] & ~3u) + 4;
			code[(loadAt[i] - CODE_AT) / 2] = movlPc(literals[i].reg, static_cast<int>((at - base) / 4));
		}
		for(size_t i = 0; i < code.size(); i++)
		{
			rom[CODE_AT + 2 * i] = static_cast<uint8_t>(code[i] >> 8);
			rom[CODE_AT + 2 * i + 1] = static_cast<uint8_t>(code[i]);
		}
		return rom;
	}

	// A list, as the words of its tables (ST-013-R3 chapter 7, Figure 8.3): CMDCTRL +00H, CMDLINK +02H, CMDPMOD +04H,
	// CMDCOLR +06H, CMDSRCA +08H, CMDSIZE +0AH, the vertices from +0CH (XA, YA, XB, YB, XC, YC, XD, YD), CMDGRDA +1CH.
	struct Table { uint16_t ctrl, link, pmod, colr, srca, size; int16_t v[8]; uint16_t grda; };

	// The first disc's cases (sdk/tests/vdp1_timing/vdp1_timing_test.h), with the console's least cycles and the reads
	// of its first run (#157's photos, 06-12-2026).
	enum Kind { SKIP, LOCAL, POLYGON, SPRITE };
	enum Position { IN, RIGHT, STRADDLE, BELOW, ENTER };
	constexpr uint16_t PMOD_NONE = 0x0000, PMOD_PCLP = 0x0800, PMOD_MESH = 0x0100, PMOD_ECD_SPD = 0x00C0;
	constexpr uint16_t PMOD_SHADOW = 0x1, PMOD_HALF_LUM = 0x2, PMOD_HALF_TRANS = 0x3, PMOD_GOURAUD = 0x4;
	struct Case { const char* name; Kind kind; int count; int side; Position position; int colorMode; uint16_t pmod;
		int64_t consoleLeast; int64_t consoleReads; bool fitted; };
	// RIGHT_PC1 is the model's miss here (vdp1.h: 3.2 cycles a line over it): printed, not counted.
	const Case CASES[] = {
		{ "SKIP_16", SKIP, 16, 0, IN, 0, PMOD_NONE, 304, 4, true },
		{ "SKIP_64", SKIP, 64, 0, IN, 0, PMOD_NONE, 1136, 8, true },
		{ "SKIP_256", SKIP, 256, 0, IN, 0, PMOD_NONE, 4240, 45, true },
		{ "SKIP_1024", SKIP, 1024, 0, IN, 0, PMOD_NONE, 16896, 176, true },
		{ "LOCAL_16", LOCAL, 16, 0, IN, 0, PMOD_NONE, 304, 4, true },
		{ "LOCAL_64", LOCAL, 64, 0, IN, 0, PMOD_NONE, 1072, 12, true },
		{ "LOCAL_256", LOCAL, 256, 0, IN, 0, PMOD_NONE, 4240, 45, true },
		{ "LOCAL_1024", LOCAL, 1024, 0, IN, 0, PMOD_NONE, 16896, 176, true },
		{ "POLY_8", POLYGON, 16, 8, IN, 0, PMOD_NONE, 4912, 52, true },
		{ "POLY_16", POLYGON, 16, 16, IN, 0, PMOD_NONE, 10288, 109, true },
		{ "POLY_32", POLYGON, 16, 32, IN, 0, PMOD_NONE, 26800, 280, true },
		{ "POLY_64", POLYGON, 16, 64, IN, 0, PMOD_NONE, 91888, 694, true },
		{ "POLY_128", POLYGON, 16, 128, IN, 0, PMOD_NONE, 340816, 3551, true },
		{ "SPR64_M0", SPRITE, 16, 64, IN, 0, PMOD_ECD_SPD, 91984, 959, true },
		{ "SPR64_M1", SPRITE, 16, 64, IN, 1, PMOD_ECD_SPD, 92272, 962, true },
		{ "SPR64_M2", SPRITE, 16, 64, IN, 2, PMOD_ECD_SPD, 91984, 959, true },
		{ "SPR64_M3", SPRITE, 16, 64, IN, 3, PMOD_ECD_SPD, 91984, 959, true },
		{ "SPR64_M4", SPRITE, 16, 64, IN, 4, PMOD_ECD_SPD, 91984, 959, true },
		{ "SPR64_M5", SPRITE, 16, 64, IN, 5, PMOD_ECD_SPD, 91984, 695, true },
		{ "SPR16_M0", SPRITE, 16, 16, IN, 0, PMOD_ECD_SPD, 11632, 122, true },
		{ "SPR32_M0", SPRITE, 16, 32, IN, 0, PMOD_ECD_SPD, 26896, 281, true },
		{ "SPR8_M5", SPRITE, 16, 8, IN, 5, PMOD_ECD_SPD, 5584, 60, true },
		{ "SPR16_M5", SPRITE, 16, 16, IN, 5, PMOD_ECD_SPD, 11632, 123, true },
		{ "SPR32_M5", SPRITE, 16, 32, IN, 5, PMOD_ECD_SPD, 26896, 281, true },
		{ "POLY64_SHAD", POLYGON, 16, 64, IN, 0, PMOD_SHADOW, 557400, 5807, true },
		{ "POLY64_HLUM", POLYGON, 16, 64, IN, 0, PMOD_HALF_LUM, 91888, 958, true },
		{ "POLY64_HTRN", POLYGON, 16, 64, IN, 0, PMOD_HALF_TRANS, 557400, 5807, true },
		{ "POLY64_GOUR", POLYGON, 16, 64, IN, 0, PMOD_GOURAUD, 96784, 1010, true },
		{ "POLY64_MESH", POLYGON, 16, 64, IN, 0, PMOD_MESH, 91888, 958, true },
		{ "RIGHT_PC0", POLYGON, 16, 64, RIGHT, 0, PMOD_NONE, 21712, 227, true },
		{ "RIGHT_PC1", POLYGON, 16, 64, RIGHT, 0, PMOD_PCLP, 88624, 924, false },
		{ "STRAD_PC0", POLYGON, 16, 64, STRADDLE, 0, PMOD_NONE, 56464, 589, true },
		{ "STRAD_PC1", POLYGON, 16, 64, STRADDLE, 0, PMOD_PCLP, 56368, 589, true },
		{ "BELOW_PC0", POLYGON, 16, 64, BELOW, 0, PMOD_NONE, 21712, 227, true },
		{ "BELOW_PC1", POLYGON, 16, 64, BELOW, 0, PMOD_PCLP, 91792, 957, true },
		{ "ENTER_PC0", POLYGON, 16, 64, ENTER, 0, PMOD_NONE, 107536, 1121, true },
		{ "ENTER_PC1", POLYGON, 16, 64, ENTER, 0, PMOD_PCLP, 594368, 6192, true },
	};
	// The disc's places (main.c): inside at (8, 8), wholly right at X 400, across the right edge half in, wholly
	// below at Y 300, and lines from X -400 into the area.
	constexpr int IN_X = 8, IN_Y = 8, RIGHT_X = 400, BELOW_Y = 300, ENTER_LEFT_X = -400;
	// VDP1 VRAM past the tables: the character, the lookup table and the Gouraud table (main.c's offsets).
	// They are vdp1_timing_test.h's CHAR_OFFSET, LUT_OFFSET and GOURAUD_OFFSET.
	constexpr uint16_t CMD_SPRITE = 0x0000, JP_SKIP_NEXT = 0x4000;
	constexpr uint16_t POLYGON_COLOR = 0xA108;   // RGB1555(1, 31, 8, 8), main.c's
	constexpr uint16_t GOURAUD_MIDDLE = 0x4210;   // the four corners at 10H: the colour isn't changed

	// The second disc's characters of transparent dots and with end codes (parts.h, parts.c).
	constexpr uint32_t CHAR_CLEAR_AT = 0x49000, CHAR_END_AT = 0x4A000;
	constexpr uint32_t CHAR_END_WORDS = 64 * 64 / 4, CHAR_END_ROW_WORDS = 64 / 4, CHAR_END_WORD = 3;
	constexpr uint16_t CHAR_FILL = 0x5555, CHAR_END_FILL = 0x55FF;
	// CMDCTRL's commands (ST-013-R3 7.1, p. 110): a scaled sprite, its zoom point upper left (bits 11-8, 5), a distorted
	// sprite, a polyline, a line, the user clipping area.
	constexpr uint16_t CMD_SCALED = 0x0001, ZOOM_UPPER_LEFT = 0x0500, CMD_DISTORTED = 0x0002, CMD_POLYLINE = 0x0005;
	constexpr uint16_t CMD_LINE = 0x0006, CMD_USER_CLIP = 0x0008;
	// TVMR's TVM (4.1, p. 36) and FBCR's DIE and DIL (4.2, p. 39).
	constexpr uint32_t TVM_8 = 0x1, TVM_ROT_16 = 0x2, TVM_ROT_8 = 0x3, FBCR_DIE = 0x8, FBCR_DIL = 0x4;

	// The second disc's table (vdp1_timing_parts.h), and the console's least cycles and first run's reads for each of
	// its cases, in its order (#207's photos, 18-12-2026; sdk/tests/vdp1_timing.py's PARTS_CONSOLE).
	struct Part { const char* name; int kind, count, character, side, shape, colorMode; uint16_t pmod; int buffer, window, gap; };
#define CASE_ENTRY(name, kind, count, character, side, shape, colorMode, pmod, buffer, window, gap) \
		{ #name, kind, count, character, side, shape, colorMode, static_cast<uint16_t>(pmod), buffer, window, gap },
	const Part PARTS[VT_CASE_COUNT] = { VT_CASES(CASE_ENTRY) };
#undef CASE_ENTRY
	struct Figure { const char* name; int64_t least, reads; };
	const Figure PARTS_CONSOLE[VT_CASE_COUNT] = {
		{ "END", 24, 1 },
		{ "SKIP_16", 304, 4 },
		{ "POLY_64", 91872, 917 },
		{ "SPR64_M0", 91968, 918 },
		{ "SCL_64", 91960, 919 },
		{ "SCL_32", 76928, 768 },
		{ "SCL_W32", 152336, 1151 },
		{ "SCL_H32", 46736, 467 },
		{ "SCL_W16", 114936, 1147 },
		{ "SCL_W8", 90272, 901 },
		{ "SCL_W128", 171192, 1708 },
		{ "SCL_H128", 182536, 1822 },
		{ "SCL_128", 340872, 3400 },
		{ "SCL_ZP32", 76920, 768 },
		{ "SCL_W32_HS", 52552, 525 },
		{ "SCL_W16_HS", 82640, 825 },
		{ "SCL_W8_HS", 59176, 591 },
		{ "SCL_W16_M1", 115136, 1150 },
		{ "SCL_W16_M4", 114928, 1147 },
		{ "SCL_W16_M5", 114936, 1147 },
		{ "SCL_W8_M5", 90664, 905 },
		{ "SCL_W8_M5HS", 59480, 595 },
		{ "SCL_96_48", 99088, 989 },
		{ "SCL_S16", 11640, 118 },
		{ "SCL_STRAD", 56568, 565 },
		{ "SCL_ENTER0", 107712, 1075 },
		{ "SCL_ENTER1", 594704, 5932 },
		{ "SCL_GAP64", 152512, 206 },
		{ "SPR64_SHAD", 557792, 5563 },
		{ "SPR_STRAD", 56568, 565 },
		{ "SPR64_TRANS", 91960, 918 },
		{ "SPR64_ECD0", 91976, 918 },
		{ "SPR64_END", 46136, 461 },
		{ "DST_64", 91968, 918 },
		{ "DST_16", 11640, 117 },
		{ "DST_W32", 152344, 1520 },
		{ "DST_SHX", 91760, 916 },
		{ "DST_SHY", 131488, 1312 },
		{ "DST_DIAM", 169688, 1282 },
		{ "POLY_SHX", 91664, 915 },
		{ "POLY_SHY", 131480, 1312 },
		{ "POLY_DIAM", 169592, 1693 },
		{ "LINE_H16", 5728, 59 },
		{ "LINE_H64", 9432, 64 },
		{ "LINE_H256", 24280, 244 },
		{ "LINE_V64", 9448, 95 },
		{ "LINE_D64", 9440, 95 },
		{ "LINE_GOUR", 10944, 111 },
		{ "LINE_OUT", 4120, 42 },
		{ "PLINE_64", 26480, 265 },
		{ "UC_ALL", 91872, 917 },
		{ "UC_LEFT", 58568, 585 },
		{ "UC_RIGHT", 58568, 585 },
		{ "UC_FAR", 21768, 218 },
		{ "UC_LEFT_OUT", 91872, 917 },
		{ "UC_LEFT_PC1", 58472, 584 },
		{ "UC_SPR", 91960, 918 },
		{ "UC_DST", 91968, 918 },
		{ "POLY64_MON", 557392, 5559 },
		{ "SPR64_MON", 557792, 5563 },
		{ "POLY64_8B", 85648, 855 },
		{ "POLY128_8B", 315808, 3150 },
		{ "SPR64_8B", 85744, 856 },
		{ "SCL_W32_8B", 149232, 1489 },
		{ "DST_64_8B", 85656, 855 },
		{ "POLY64_R16", 91872, 918 },
		{ "SPR64_R16", 91960, 918 },
		{ "POLY64_R8", 85648, 855 },
		{ "POLY64_DI0", 91864, 917 },
		{ "SPR64_DI0", 91968, 918 },
		{ "DST_64_DI0", 91968, 918 },
		{ "POLY64_DI1", 91864, 917 },
	};
	// The model's misses on it (the "//?" of vdp1.h): printed, not counted.
	const std::vector<std::string> PARTS_NOT_FITTED = { "DST_SHX", "POLY_SHX", "SCL_W8_M5", "SCL_W8_M5HS" };
	// SKIP_16's place in it; the one before, END, isn't compared: its one read saw CEF already set.
	constexpr int PART_SKIP_16 = 1;

	// The shapes, as parts.c's _shapes: the vertices A to D, the last dots included.
	struct Shape { int16_t v[8]; };
	constexpr Shape rect(int x, int y, int w, int h)
	{
		return { { static_cast<int16_t>(x), static_cast<int16_t>(y), static_cast<int16_t>(x + w - 1), static_cast<int16_t>(y),
			static_cast<int16_t>(x + w - 1), static_cast<int16_t>(y + h - 1), static_cast<int16_t>(x), static_cast<int16_t>(y + h - 1) } };
	}
	Shape shapeOf(int shape)
	{
		switch(shape)
		{
			case VT_SHAPE_64: return rect(8, 8, 64, 64);
			case VT_SHAPE_32: return rect(8, 8, 32, 32);
			case VT_SHAPE_16: return rect(8, 8, 16, 16);
			case VT_SHAPE_128: return rect(8, 8, 128, 128);
			case VT_SHAPE_W32: return rect(8, 8, 32, 64);
			case VT_SHAPE_W16: return rect(8, 8, 16, 64);
			case VT_SHAPE_W8: return rect(8, 8, 8, 64);
			case VT_SHAPE_W128: return rect(8, 8, 128, 64);
			case VT_SHAPE_H32: return rect(8, 8, 64, 32);
			case VT_SHAPE_H128: return rect(8, 8, 64, 128);
			case VT_SHAPE_96_48: return rect(8, 8, 96, 48);
			case VT_SHAPE_STRADDLE: return rect(288, 8, 64, 64);
			case VT_SHAPE_ENTER: return rect(-400, 8, 472, 64);
			case VT_SHAPE_SHEAR_X: return { { 8, 8, 71, 8, 103, 71, 40, 71 } };
			case VT_SHAPE_SHEAR_Y: return { { 8, 8, 71, 40, 71, 103, 8, 71 } };
			case VT_SHAPE_DIAMOND: return { { 72, 8, 135, 71, 72, 134, 9, 71 } };
			case VT_SHAPE_LINE_16: return { { 8, 8, 23, 8, 0, 0, 0, 0 } };
			case VT_SHAPE_LINE_64: return { { 8, 8, 71, 8, 0, 0, 0, 0 } };
			case VT_SHAPE_LINE_256: return { { 8, 8, 263, 8, 0, 0, 0, 0 } };
			case VT_SHAPE_LINE_V64: return { { 8, 8, 8, 71, 0, 0, 0, 0 } };
			case VT_SHAPE_LINE_D64: return { { 8, 8, 71, 71, 0, 0, 0, 0 } };
			case VT_SHAPE_LINE_OUT: return { { 400, 8, 463, 8, 0, 0, 0, 0 } };
			default: return { { 8, 8, 31, 31, 0, 0, 0, 0 } };   // VT_SHAPE_ZOOM_32
		}
	}

	// The screen of user_init and the disc's preamble: the system clipping area and the local coordinates at 0.
	std::vector<Table> preamble()
	{
		std::vector<Table> list;
		list.push_back({ CMD_SYSTEM_CLIP, 0, 0, 0, 0, 0, { 0, 0, 0, 0, SCREEN_W - 1, SCREEN_H - 1, 0, 0 }, 0 });
		list.push_back({ CMD_LOCAL, 0, 0, 0, 0, 0, { 0, 0, 0, 0, 0, 0, 0, 0 }, 0 });
		return list;
	}

	std::vector<Table> listOf(const Case& c)
	{
		std::vector<Table> list = preamble();
		int x = IN_X, y = IN_Y;
		if(c.position == RIGHT) x = RIGHT_X;
		if(c.position == STRADDLE) x = SCREEN_W - c.side / 2;
		if(c.position == BELOW) y = BELOW_Y;
		const int right = x + c.side - 1, bottom = y + c.side - 1;
		if(c.position == ENTER) x = ENTER_LEFT_X;
		for(int k = 0; k < c.count; k++)
		{
			Table t = { 0, 0, 0, 0, 0, 0, { 0, 0, 0, 0, 0, 0, 0, 0 }, 0 };
			switch(c.kind)
			{
				case SKIP: t.ctrl = CMD_LOCAL | JP_SKIP_NEXT; break;
				case LOCAL: t.ctrl = CMD_LOCAL; break;
				case POLYGON:
					t.ctrl = CMD_POLYGON; t.pmod = c.pmod; t.colr = POLYGON_COLOR;
					t.v[0] = static_cast<int16_t>(x); t.v[1] = static_cast<int16_t>(y);
					t.v[2] = static_cast<int16_t>(right); t.v[3] = static_cast<int16_t>(y);
					t.v[4] = static_cast<int16_t>(right); t.v[5] = static_cast<int16_t>(bottom);
					t.v[6] = static_cast<int16_t>(x); t.v[7] = static_cast<int16_t>(bottom);
					if(c.pmod & PMOD_GOURAUD) t.grda = static_cast<uint16_t>(GOURAUD_OFFSET >> 3);
					break;
				case SPRITE:
					t.ctrl = CMD_SPRITE; t.pmod = static_cast<uint16_t>(c.pmod | (c.colorMode << 3));
					t.colr = (c.colorMode == 1) ? static_cast<uint16_t>(LUT_OFFSET >> 3) : 0;
					t.srca = static_cast<uint16_t>(CHAR_OFFSET >> 3);
					t.size = static_cast<uint16_t>(((c.side / 8) << 8) | c.side);
					t.v[0] = static_cast<int16_t>(x); t.v[1] = static_cast<int16_t>(y);
					break;
			}
			list.push_back(t);
		}
		list.push_back({ CMD_END, 0, 0, 0, 0, 0, { 0, 0, 0, 0, 0, 0, 0, 0 }, 0 });
		return list;
	}

	// A case of the second disc, as parts.c makes it: the preamble, the user clipping area if it has one, its commands.
	std::vector<Table> listOf(const Part& p)
	{
		std::vector<Table> list = preamble();
		if(p.window != VT_WINDOW_NONE)
		{
			const int16_t left = p.window == VT_WINDOW_RIGHT ? 40 : p.window == VT_WINDOW_FAR ? 200 : 0;
			const int16_t right = p.window == VT_WINDOW_LEFT ? 39 : SCREEN_W - 1;
			list.push_back({ CMD_USER_CLIP, 0, 0, 0, 0, 0, { left, 0, 0, 0, right, SCREEN_H - 1, 0, 0 }, 0 });
		}
		Table t = { 0, 0, static_cast<uint16_t>(p.pmod | (p.colorMode << 3)), POLYGON_COLOR, 0, 0, { 0, 0, 0, 0, 0, 0, 0, 0 }, 0 };
		const Shape shape = shapeOf(p.shape);
		for(int k = 0; k < 8; k++) t.v[k] = shape.v[k];
		switch(p.kind)
		{
			case VT_KIND_SKIP: t = { static_cast<uint16_t>(CMD_LOCAL | JP_SKIP_NEXT), 0, 0, 0, 0, 0, { 0, 0, 0, 0, 0, 0, 0, 0 }, 0 }; break;
			case VT_KIND_POLYGON: t.ctrl = CMD_POLYGON; break;
			case VT_KIND_SPRITE: t.ctrl = CMD_SPRITE; break;
			case VT_KIND_SCALED: t.ctrl = CMD_SCALED; break;
			case VT_KIND_ZOOMED: t.ctrl = CMD_SCALED | ZOOM_UPPER_LEFT; break;
			case VT_KIND_DISTORTED: t.ctrl = CMD_DISTORTED; break;
			case VT_KIND_LINE: t.ctrl = CMD_LINE; break;
			case VT_KIND_POLYLINE: t.ctrl = CMD_POLYLINE; break;
		}
		if(p.kind >= VT_KIND_SPRITE && p.kind <= VT_KIND_DISTORTED)
		{
			t.colr = (p.colorMode == 1) ? static_cast<uint16_t>(LUT_OFFSET >> 3) : 0;
			t.srca = static_cast<uint16_t>((p.character == VT_CHAR_END ? CHAR_END_AT : p.character == VT_CHAR_CLEAR ? CHAR_CLEAR_AT : CHAR_OFFSET) >> 3);
			t.size = static_cast<uint16_t>(((p.side / 8) << 8) | p.side);
		}
		if((p.pmod & VT_PMOD_GOURAUD) != 0) t.grda = static_cast<uint16_t>(GOURAUD_OFFSET >> 3);
		for(int k = 0; k < p.count; k++) list.push_back(t);
		list.push_back({ CMD_END, 0, 0, 0, 0, 0, { 0, 0, 0, 0, 0, 0, 0, 0 }, 0 });
		return list;
	}

	uint32_t tvmrOf(const Part& p)
	{
		return p.buffer == VT_BUFFER_8 ? TVM_8 : p.buffer == VT_BUFFER_ROT_16 ? TVM_ROT_16 : p.buffer == VT_BUFFER_ROT_8 ? TVM_ROT_8 : TVMR_NORMAL;
	}

	uint32_t fbcrOf(const Part& p)
	{
		return FBCR_NO_CHANGE | (p.buffer == VT_BUFFER_DIE_EVEN ? FBCR_DIE : p.buffer == VT_BUFFER_DIE_ODD ? FBCR_DIE | FBCR_DIL : 0);
	}

	// Polygons the size of the screen at (0, 0), the last one linked to itself or followed by the draw end.
	std::vector<Table> polygonsOf(int polygons, int side, bool selfLinked)
	{
		std::vector<Table> list = preamble();
		const int16_t s = static_cast<int16_t>(side - 1);
		for(int k = 0; k < polygons; k++)
			list.push_back({ CMD_POLYGON, 0, 0, RGB_WHITE, 0, 0, { 0, 0, s, 0, s, s, 0, s }, 0 });
		if(selfLinked)
		{
			// The last polygon jumps to its own table: CMDLINK is the address / 8 (7.1, p. 110).
			Table& last = list.back();
			last.ctrl |= JP_ASSIGN;
			last.link = static_cast<uint16_t>((static_cast<uint32_t>(list.size() - 1) * TABLE_BYTES) / 8);
		}
		else list.push_back({ CMD_END, 0, 0, 0, 0, 0, { 0, 0, 0, 0, 0, 0, 0, 0 }, 0 });
		return list;
	}

	void putWord(std::vector<uint8_t>& mem, uint32_t at, uint16_t v)
	{
		mem[at] = static_cast<uint8_t>(v >> 8);
		mem[at + 1] = static_cast<uint8_t>(v);
	}

	// The bus keeps its memories as fixed arrays of bytes, big-endian as the console's.
	template<typename Mem>
	uint32_t longAt(const Mem& mem, uint32_t at)
	{
		return (static_cast<uint32_t>(mem[at]) << 24) | (static_cast<uint32_t>(mem[at + 1]) << 16) |
			(static_cast<uint32_t>(mem[at + 2]) << 8) | mem[at + 3];
	}

	int failures = 0;

	void check(bool ok, const std::string& what)
	{
		std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
		if(!ok) failures++;
	}

	// What a field's end left: the program's count and mark, the draw end's status bit, EDSR.
	// The VDP1's drawStarted and drawEnded: the PTMR write's cycle and the draw end's, -1 if none came.
	struct Field { uint32_t count; bool seen; bool ist; uint32_t edsr; int64_t started; int64_t ended; uint32_t copr; };

	// A machine with the program for a BIOS and the list in VDP1 VRAM, the frame buffer cleared.
	void setUp(const std::vector<Table>& list, uint32_t fbcr, Endr endr, uint32_t tvmr = TVMR_NORMAL)
	{
		build();
		const std::vector<uint8_t> rom = romOf(tvmr, fbcr, endr);
		applyBios("draw_time.bin", rom.data(), rom.size());
		for(size_t i = 0; i < bus.vdp1Fb.size(); i++) bus.vdp1Fb[i] = 0;
		for(size_t t = 0; t < list.size(); t++)
		{
			const uint32_t at = static_cast<uint32_t>(t) * TABLE_BYTES;
			putWord(bus.vdp1Vram, at + 0x00, list[t].ctrl);
			putWord(bus.vdp1Vram, at + 0x02, list[t].link);
			putWord(bus.vdp1Vram, at + 0x04, list[t].pmod);
			putWord(bus.vdp1Vram, at + 0x06, list[t].colr);
			putWord(bus.vdp1Vram, at + 0x08, list[t].srca);
			putWord(bus.vdp1Vram, at + 0x0A, list[t].size);
			for(int k = 0; k < 8; k++) putWord(bus.vdp1Vram, at + 0x0C + 2 * static_cast<uint32_t>(k), static_cast<uint16_t>(list[t].v[k]));
			putWord(bus.vdp1Vram, at + 0x1C, list[t].grda);
		}
		for(uint32_t k = 0; k < 4; k++) putWord(bus.vdp1Vram, GOURAUD_OFFSET + 2 * k, GOURAUD_MIDDLE);
		// SPR64_END's character (parts.c): 64 x 64 dots of 4 bits, the end code at dots 14 and 15 of each line.
		for(uint32_t k = 0; k < CHAR_END_WORDS; k++)
			putWord(bus.vdp1Vram, CHAR_END_AT + 2 * k, (k % CHAR_END_ROW_WORDS == CHAR_END_WORD) ? CHAR_END_FILL : CHAR_FILL);
	}

	std::vector<Field> run(const std::vector<Table>& list, uint32_t fbcr, int frames, Endr endr = Endr::NEVER, uint32_t tvmr = TVMR_NORMAL)
	{
		setUp(list, fbcr, endr, tvmr);
		std::vector<Field> fields;
		for(int f = 0; f < frames; f++)
		{
			runFrame();
			Field field;
			field.count = longAt(bus.wramHigh, COUNT_AT - WRAM_H);
			field.seen = longAt(bus.wramHigh, DONE_AT - WRAM_H) != 0;
			field.ist = (longAt(bus.scuRegs, IST_OFFSET) & IST_SPRITE_END) != 0;
			field.edsr = vdp1->_reg(EDSR_OFFSET);
			field.started = vdp1->drawStarted;
			field.ended = vdp1->drawEnded;
			field.copr = vdp1->_reg(COPR_OFFSET);
			fields.push_back(field);
		}
		return fields;
	}

	// The polygons of the list ENDR cuts, left to right then top to bottom.
	std::vector<Table> endrList()
	{
		std::vector<Table> list = preamble();
		for(int k = 0; k < ENDR_POLYGONS; k++)
		{
			const int16_t x = static_cast<int16_t>(IN_X + (k % ENDR_ROW) * ENDR_STEP);
			const int16_t y = static_cast<int16_t>(IN_Y + (k / ENDR_ROW) * ENDR_STEP);
			const int16_t r = static_cast<int16_t>(x + ENDR_SIDE - 1), b = static_cast<int16_t>(y + ENDR_SIDE - 1);
			list.push_back({ CMD_POLYGON, 0, 0, RGB_WHITE, 0, 0, { x, y, r, y, r, b, x, b }, 0 });
		}
		list.push_back({ CMD_END, 0, 0, 0, 0, 0, { 0, 0, 0, 0, 0, 0, 0, 0 }, 0 });
		return list;
	}

	// Whether the polygon k of endrList() was drawn: its middle dot, in the drawing bank (16 bits a dot, 512 a line).
	bool drawn(int k)
	{
		const uint32_t x = IN_X + (k % ENDR_ROW) * ENDR_STEP + ENDR_SIDE / 2;
		const uint32_t y = IN_Y + (k / ENDR_ROW) * ENDR_STEP + ENDR_SIDE / 2;
		const uint32_t at = (y * 512 + x) * 2;
		return bus.vdp1Fb[at] == (RGB_WHITE >> 8) && bus.vdp1Fb[at + 1] == (RGB_WHITE & 0xFF);
	}

	// ENDR (ST-013-R3 4.5, p. 51): ends the drawing in progress, which cannot resume after that;
	// CEF is the draw end command's fetch (4.6, p. 52), so no CEF and no interrupt; COPR keeps the
	// table the drawing ended at (4.8, p. 55).
	void checkEndr()
	{
		const std::vector<Table> list = endrList();
		const int endTable = static_cast<int>(list.size()) - 1;
		// The control: no ENDR, the whole list.
		std::vector<Field> f = run(list, FBCR_NO_CHANGE, FRAMES_CASE);
		int missing = 0;
		for(int k = 0; k < ENDR_POLYGONS; k++) missing += drawn(k) ? 0 : 1;
		check(missing == 0 && f.back().ist && (f.back().edsr & EDSR_CEF) != 0 && f.back().copr == endTable * TABLE_BYTES / 8,
			"no ENDR (the control): " + std::to_string(missing) + " of " + std::to_string(ENDR_POLYGONS) +
			" polygons missing, draw end " + std::to_string(f.back().ist) + ", EDSR " + std::to_string(f.back().edsr) + ", COPR " + std::to_string(f.back().copr));

		f = run(list, FBCR_NO_CHANGE, FRAMES_CASE, Endr::AT_TABLE);
		const int cut = ENDR_TABLE - 2;   // the polygon the VDP1 is at when ENDR is written: past the two preamble tables
		int before = 0, after = 0;
		for(int k = 0; k < cut; k++) before += drawn(k) ? 1 : 0;
		for(int k = cut + 1; k < ENDR_POLYGONS; k++) after += drawn(k) ? 1 : 0;
		check(before == cut && after == 0, "ENDR in polygon " + std::to_string(cut) + ": " + std::to_string(before) + " of " +
			std::to_string(cut) + " polygons before it drawn, " + std::to_string(after) + " after it");
		check(!f.back().ist && !f.back().seen && (f.back().edsr & EDSR_CEF) == 0 && f.back().ended < 0,
			"ENDR: no draw end, no interrupt, CEF at 0 (EDSR " + std::to_string(f.back().edsr) + ")");
		check(f[0].copr == ENDR_TABLE * TABLE_BYTES / 8 && f.back().copr == f[0].copr,
			"ENDR: COPR stays at the table it ended in (" + std::to_string(f[0].copr) + " and " + std::to_string(f.back().copr) + ")");

		// A list longer than its field, in manual mode with no change: without ENDR it goes on in the next field (the
		// control); cut, it is never resumed.
		const std::vector<Table> longList = polygonsOf(LONG_POLYGONS, SCREEN_W, false);
		const std::vector<Field> whole = run(longList, FBCR_NO_CHANGE, FRAMES_CASE);
		const std::vector<Field> ended = run(longList, FBCR_NO_CHANGE, FRAMES_CASE, Endr::AT_TABLE);
		check(whole.back().ist && !ended.back().ist && ended[1].copr == ENDR_TABLE * TABLE_BYTES / 8 && ended.back().copr == ended[1].copr,
			"ENDR in a list of two fields: the control ends it (draw end " + std::to_string(whole.back().ist) +
			"), cut it is never resumed (draw end " + std::to_string(ended.back().ist) + ", COPR " + std::to_string(ended.back().copr) + ")");

		// ENDR with no drawing in progress: the finished one keeps its CEF.
		f = run(list, FBCR_NO_CHANGE, FRAMES_CASE, Endr::AFTER_END);
		check(f.back().seen && (f.back().edsr & EDSR_CEF) != 0, "ENDR after the draw end: CEF stays 1 (EDSR " + std::to_string(f.back().edsr) + ")");
	}

	// A state saved in a timed drawing that has walked more than 4000 tables loads and goes on as the run that didn't
	// stop (#172).
	void checkStateMidDraw()
	{
		std::vector<Table> list = preamble();
		for(int k = 0; k < SKIPPED_TABLES; k++)
			list.push_back({ static_cast<uint16_t>(CMD_LOCAL | JP_SKIP_NEXT), 0, 0, 0, 0, 0, { 0, 0, 0, 0, 0, 0, 0, 0 }, 0 });
		const std::vector<Table> polygons = polygonsOf(LONG_POLYGONS, SCREEN_W, false);
		list.insert(list.end(), polygons.begin() + 2, polygons.end());   // its preamble is in already

		setUp(list, FBCR_NO_CHANGE, Endr::NEVER);
		runFrame();
		check(vdp1->_activeDraw && vdp1->_drawGuard > 4000, "a drawing in progress after a field, " + std::to_string(vdp1->_drawGuard) +
			" tables walked: past 4000");
		const std::vector<uint8_t> mid = saveState();
		for(int k = 1; k < FRAMES_CASE; k++) runFrame();
		const std::vector<uint8_t> whole = saveState();
		const bool ends = (vdp1->_reg(EDSR_OFFSET) & EDSR_CEF) != 0;
		std::string refused;
		try { loadState(mid); }
		catch(const std::exception& e) { refused = e.what(); }
		check(refused.empty(), "the state of that field loads" + (refused.empty() ? std::string() : ": " + refused));
		if(!refused.empty()) return;
		for(int k = 1; k < FRAMES_CASE; k++) runFrame();
		check(ends && saveState() == whole, "run on, it ends as the run that didn't stop (the machine's whole state equal)");
	}
}

int main()
{
	// Each case's time from the PTMR write to the draw end, with no change asked for: the longest, ENTER_PC1, is
	// 594,368 cycles, less than two fields of about 447,000 (263 lines of 1,700 cycles at 26.8 MHz).
	const Case& anchor = CASES[0];
	const std::vector<Field> a = run(listOf(anchor), FBCR_NO_CHANGE, FRAMES_CASE);
	const int64_t anchorTime = a.back().ended - a.back().started;
	check(a.back().ended >= 0, std::string(anchor.name) + ": the draw end comes (" + std::to_string(anchorTime) + " cycles)");
	for(const Case& c : CASES)
	{
		if(&c == &anchor) continue;
		const std::vector<Field> f = run(listOf(c), FBCR_NO_CHANGE, FRAMES_CASE);
		const Field& last = f.back();
		if(last.ended < 0) { check(false, std::string(c.name) + ": no draw end in " + std::to_string(FRAMES_CASE) + " fields"); continue; }
		const int64_t native = (last.ended - last.started) - anchorTime;
		const int64_t console = c.consoleLeast - anchor.consoleLeast;
		// One pass of the console's poll loop each: its cycles over its reads.
		const int64_t tolerance = c.consoleLeast / c.consoleReads + anchor.consoleLeast / anchor.consoleReads;
		const std::string what = std::string(c.name) + ": " + std::to_string(native) + " cycles over SKIP_16, the console's " +
			std::to_string(console) + " (within " + std::to_string(tolerance) + ")";
		if(!c.fitted) { std::printf("not fitted (vdp1.h) %s, off by %lld\n", what.c_str(), static_cast<long long>(native - console)); continue; }
		check(std::llabs(native - console) <= tolerance, what);
	}

	// Sprites drawn with half their character's rows, against the same sprite whole (#376). A draw end lies between the
	// longest of a case's runs less a pass of the poll loop and the shortest: with the console's 91,960-92,072 for
	// SCL_64, 76,928-77,024 for SCL_32 and 46,736-46,840 for SCL_H32, and passes of 100.06, 100.17 and 100.08 cycles,
	// those two are 12, 4 and 4 cycles apart, and the differences are held to 16. Without
	// VDP1_SHRINK_ROWS_PART_COST both are 81 or more under.
	{
		const auto timeOf = [](const char* name) -> int64_t
		{
			for(const Part& p : PARTS)
			{
				if(std::string(p.name) != name) continue;
				const std::vector<Field> f = run(listOf(p), fbcrOf(p), FRAMES_CASE, Endr::NEVER, tvmrOf(p));
				return f.back().ended < 0 ? -1 : f.back().ended - f.back().started;
			}
			return -1;
		};
		const struct { const char* name; int64_t least, most; } SHORTER[] = { { "SCL_32", -15048, -15032 }, { "SCL_H32", -45236, -45220 } };
		const int64_t whole = timeOf("SCL_64");
		for(const auto& s : SHORTER)
		{
			const int64_t t = timeOf(s.name), over = t - whole;
			check(whole >= 0 && t >= 0 && over >= s.least - 1 && over <= s.most + 1, std::string(s.name) + ": " + std::to_string(over) +
				" cycles over SCL_64, the console's " + std::to_string(s.least) + " to " + std::to_string(s.most));
		}
	}

	// The second disc's, the same way against its own SKIP_16 (#207).
	const Figure& skip = PARTS_CONSOLE[PART_SKIP_16];
	for(int k = PART_SKIP_16 + 1; k < VT_CASE_COUNT; k++)
	{
		const Part& p = PARTS[k];
		const Figure& figure = PARTS_CONSOLE[k];
		if(std::string(p.name) != figure.name) { check(false, std::string("the console's figures out of the table's order: ") + p.name + ", " + figure.name); continue; }
		const std::vector<Field> f = run(listOf(p), fbcrOf(p), FRAMES_CASE, Endr::NEVER, tvmrOf(p));
		const Field& last = f.back();
		if(last.ended < 0) { check(false, std::string(p.name) + ": no draw end in " + std::to_string(FRAMES_CASE) + " fields"); continue; }
		const int64_t native = (last.ended - last.started) - anchorTime;
		const int64_t console = figure.least - skip.least;
		const int64_t tolerance = figure.least / figure.reads + skip.least / skip.reads;
		const std::string what = std::string(p.name) + ": " + std::to_string(native) + " cycles over SKIP_16, the console's " +
			std::to_string(console) + " (within " + std::to_string(tolerance) + ")";
		bool fitted = true;
		for(const std::string& miss : PARTS_NOT_FITTED) if(miss == p.name) fitted = false;
		if(!fitted) { std::printf("not fitted (vdp1.h) %s, off by %lld\n", what.c_str(), static_cast<long long>(native - console)); continue; }
		check(std::llabs(native - console) <= tolerance, what);
	}

	// Ten polygons the size of the screen in 1-cycle mode, each about 91,000 cycles (224 lines of 320 dots inside, 96
	// below): about 910,000, two fields. The change cuts the list: BEF 0 and no draw end.
	{
		const std::vector<Field> f = run(polygonsOf(LONG_POLYGONS, SCREEN_W, false), FBCR_ONE_CYCLE, 3);
		check(!f[0].ist && !f[0].seen, "ten screen-sized polygons, 1-cycle mode: no draw end in the field PTMR was written in");
		check((f[0].edsr & EDSR_BEF) == 0, "ten screen-sized polygons, 1-cycle mode: BEF at 0 after the change, transfer-over (EDSR " +
			std::to_string(f[0].edsr) + ")");
	}
	// A table that links to itself: no draw end to fetch, and the machine runs its three fields.
	{
		const std::vector<Field> f = run(polygonsOf(1, SMALL_SIDE, true), FBCR_NO_CHANGE, 3);
		check(f.size() == 3 && !f[2].ist && (f[2].edsr & EDSR_CEF) == 0, "a list that links to itself: no draw end and CEF at 0 after three fields (EDSR " +
			std::to_string(f[2].edsr) + ")");
	}
	checkEndr();
	checkStateMidDraw();
	powerOff();
	std::printf(failures ? "FAILED: %d\n" : "all passed\n", failures);
	return failures ? 1 : 0;
}
