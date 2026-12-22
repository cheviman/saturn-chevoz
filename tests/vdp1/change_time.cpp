/**
 *    Name:         change_time.cpp
 *    Description:  When the VDP1 changes its frame buffers (#212), through the whole machine, against the console's
 *                  answer (sdk/tests/vdp1_change, 10-12-2026, docs/decisions.md). An SH-2 program, written here from the
 *                  SH7604 manual's code tables, stands for the BIOS: with FCM at 1 it draws a list of one draw end
 *                  command, waits for a line of the field by VCNT, writes FCM and FCT to FBCR (ST-013-R3 4.2, p. 38)
 *                  and polls EDSR until CEF goes to 0, which the change does (4.6, p. 52). It checks:
 *                  - written in the V blank, on any of its lines, the change comes at that blank's V-Blank-OUT, and
 *                    written in the display at the next one. Line 0 has both: the VDP1 takes FBCR some 180 cycles into
 *                    it (sdk/tests/vdp1_change_irq on the console, 18-12-2026, #304), so this
 *                    program's write, right as VCNT reads 0, is the blank's still, and vdp1_change's, which came after a
 *                    read of EDSR, was the next one's;
 *                  - the change is seen with VBLANK at 0 and VCNT at 0 or 1, and BEF takes CEF's 1;
 *                  - with FCT never written no change comes;
 *                  - the change puts in force the DIL of the FBCR it took (4.2, p. 43), in the 1-cycle mode: the
 *                    blank's and line 0's first cycles are that blank's, line 1 the next one's (//? the console has
 *                    shown it for FCM and FCT, not for DIL).
 *                  - written as V-Blank-OUT's interrupt handler starts, it is that blank's change too, the handler
 *                    running on the blank's last line (#297: the console's Janus callback read VCNT 511 there). With
 *                    the interrupt raised with line 0, as before #297, both fail.
 *                  The control: on the native that changed one line after V-Blank-IN (VDP1_CHANGE_LINE, a5a74ed9)
 *                  every change fails its line, and the blank's lines from 225 on their field too (15 failures).
 *    Version:      0.3.0
 *    Created:      12-12-2026
 *    Modified:     18-12-2026 (0.3.0: the change taken 180 cycles into line 0, #304; 0.2.0: #297, the write from V-Blank-OUT's handler)
 *    Author:       Sebastian Toyos
 */
#include "machine/machine.h"

#include <cstdint>
#include <cstdio>
#include <exception>
#include <string>
#include <vector>

namespace
{
	using namespace saturn::machine;

	// The boot ROM's size (512 KB) and where the program starts, past the vectors.
	constexpr size_t ROM_BYTES = 0x80000;
	constexpr uint32_t CODE_AT = 0x200;
	// Power-on reset: the SH-2 takes its PC from vector 0 and its SP from vector 1 (SH7604 manual, table 4.4).
	constexpr uint32_t RESET_SP = 0x06100000;
	// V-Blank-OUT's vector, 41H, and its bit in the SCU's interrupt mask register (ST-097-R5 Table 2.1 and IMS).
	constexpr uint32_t VBLANK_OUT_VECTOR_AT = 0x41 * 4;
	constexpr uint32_t SCU_IMS = 0x25FE00A0, IMS_ONLY_VBLANK_OUT = 0xFFFFFFFD;

	// The VDP1's registers through the cache-through area (ST-013-R3 Table 4.1, p. 34).
	constexpr uint32_t VDP1_REGS = 0x25D00000;
	constexpr uint32_t FBCR = VDP1_REGS + 0x2, PTMR = VDP1_REGS + 0x4, EDSR = VDP1_REGS + 0x10;
	constexpr uint32_t EDSR_BEF = 0x1, EDSR_CEF = 0x2;   // 4.6, p. 52
	constexpr uint32_t FBCR_FCM = 0x2, FBCR_FCM_FCT = 0x3;   // 4.2, p. 38
	constexpr uint32_t FBCR_ONE_CYCLE = 0x0, FBCR_DIL = 0x4;   // FCM 0, p. 38; DIL, p. 43
	constexpr uint32_t PTM_ON_WRITE = 0x1;   // 4.3, p. 45
	constexpr uint16_t CMD_END = 0x8000;   // CMDCTRL's END bit (7.1, p. 110)
	// The VDP2's (ST-058-R2): EXTEN, whose read latches the counters (p. 19), TVSTAT's VBLANK (p. 21) and VCNT (p. 24).
	constexpr uint32_t EXTEN = 0x25F80002, TVSTAT = 0x25F80004, VCNT = 0x25F8000A;
	constexpr uint32_t TVSTAT_VBLANK = 0x8;
	// TVMD (p. 16): the display on, 320 x 224. With it off TVSTAT's VBLANK reads 1 all the field (p. 21).
	constexpr uint32_t TVMD = 0x25F80000, TVMD_DISP = 0x8000;

	// Where the program keeps what it saw, in work RAM high through the cache-through area.
	constexpr uint32_t WRAM_H = 0x26000000;
	constexpr uint32_t SEEN_AT = WRAM_H + 0xF00;
	enum Seen { WROTE, EDSR_SEEN, TVSTAT_SEEN, VCNT_SEEN, DONE, WROTE_VCNT, SEEN_WORDS };

	// The displayed lines of that TVMD and the fields a case is run for: the write in the first or the
	// second, the change in the one after at the latest.
	constexpr int DISPLAY_LINES = 224;
	// Whether a write as VCNT comes to this line is the change's of the blank it is in or has just left.
	constexpr bool ofTheBlank(uint32_t line) { return line == 0 || line >= DISPLAY_LINES; }
	constexpr int FIELDS = 4;
	// The blank's last line as the native counts it, 263 lines a field on NTSC (the console's VCNT reads 511 there).
	constexpr uint32_t BLANK_LAST_LINE = 262;
	// A line of the blank well before its last, where the handler's case turns the interrupt on.
	constexpr uint32_t UNMASK_LINE = 240;
	// The line the console's change is seen by, after V-Blank-OUT.
	constexpr uint32_t CHANGE_SEEN_LINE = 1;

	// The SH7604's instruction codes (hardware manual, tables 2.12-2.16).
	uint16_t movlPc(int n, int disp) { return static_cast<uint16_t>(0xD000 | (n << 8) | (disp & 0xFF)); }   // MOV.L @(disp,PC),Rn
	uint16_t movwStore(int n, int m) { return static_cast<uint16_t>(0x2001 | (n << 8) | (m << 4)); }        // MOV.W Rm,@Rn
	uint16_t movlStore(int n, int m) { return static_cast<uint16_t>(0x2002 | (n << 8) | (m << 4)); }        // MOV.L Rm,@Rn
	uint16_t ldcSr(int m) { return static_cast<uint16_t>(0x400E | (m << 8)); }                             // LDC Rm,SR
	uint16_t movwLoad(int n, int m) { return static_cast<uint16_t>(0x6001 | (n << 8) | (m << 4)); }         // MOV.W @Rm,Rn
	uint16_t movlStoreAt(int n, int disp, int m) { return static_cast<uint16_t>(0x1000 | (n << 8) | (m << 4) | (disp & 0xF)); }   // MOV.L Rm,@(disp,Rn)
	uint16_t tst(int n, int m) { return static_cast<uint16_t>(0x2008 | (n << 8) | (m << 4)); }              // TST Rm,Rn
	uint16_t cmpEq(int n, int m) { return static_cast<uint16_t>(0x3000 | (n << 8) | (m << 4)); }            // CMP/EQ Rm,Rn
	uint16_t bt(int disp) { return static_cast<uint16_t>(0x8900 | (disp & 0xFF)); }                         // BT disp
	uint16_t bf(int disp) { return static_cast<uint16_t>(0x8B00 | (disp & 0xFF)); }                         // BF disp
	uint16_t bra(int disp) { return static_cast<uint16_t>(0xA000 | (disp & 0xFFF)); }                       // BRA disp
	const uint16_t NOP = 0x0009;

	void putLong(std::vector<uint8_t>& rom, uint32_t at, uint32_t v)
	{
		rom[at] = static_cast<uint8_t>(v >> 24); rom[at + 1] = static_cast<uint8_t>(v >> 16);
		rom[at + 2] = static_cast<uint8_t>(v >> 8); rom[at + 3] = static_cast<uint8_t>(v);
	}

	// The program. A branch's target is PC + 4 + disp * 2 (table 2.16), MOV.L @(disp,PC)'s (PC & ~3) + 4 + disp * 4
	// (table 2.12's note). inHandler: past its line the program unmasks V-Blank-OUT's interrupt and waits, and the write is
	// the first thing its handler does.
	std::vector<uint8_t> romOf(uint32_t line, uint32_t fbcrFirst, uint32_t fbcrAtLine, bool inHandler)
	{
		std::vector<uint8_t> rom(ROM_BYTES, 0);
		putLong(rom, 0, CODE_AT);
		putLong(rom, 4, RESET_SP);
		struct Literal { int reg; uint32_t value; size_t at; };
		std::vector<Literal> literals = {
			{ 1, FBCR, 0 }, { 2, fbcrFirst, 0 }, { 3, fbcrAtLine, 0 }, { 4, PTMR, 0 }, { 5, PTM_ON_WRITE, 0 },
			{ 6, EDSR, 0 }, { 7, EDSR_CEF, 0 }, { 8, EXTEN, 0 }, { 9, VCNT, 0 }, { 10, line, 0 }, { 11, TVSTAT, 0 }, { 12, SEEN_AT, 0 },
			{ 13, TVMD, 0 }, { 14, TVMD_DISP, 0 },
		};
		std::vector<uint16_t> code;
		const auto here = [&code]() { return static_cast<int>(code.size()); };
		for(Literal& literal : literals) { literal.at = code.size(); code.push_back(0); }
		const auto load = [&](int reg, uint32_t value) { literals.push_back({ reg, value, code.size() }); code.push_back(0); };
		code.push_back(movwStore(13, 14));  // TVMD: the display on
		code.push_back(movwStore(1, 2));    // FBCR: the mode, no change asked for
		code.push_back(movwStore(4, 5));    // PTMR: the list
		const int listAt = here();
		code.push_back(movwLoad(0, 6));     // r0 = EDSR
		code.push_back(tst(0, 7));          // T = CEF is 0
		code.push_back(bt(listAt - (here() + 2)));
		const int lineAt = here();
		code.push_back(movwLoad(0, 8));     // EXTEN: latches the counters
		code.push_back(movwLoad(0, 9));     // r0 = VCNT
		code.push_back(cmpEq(0, 10));
		code.push_back(bf(lineAt - (here() + 2)));
		if(inHandler)
		{
			load(13, SCU_IMS);
			load(14, IMS_ONLY_VBLANK_OUT);
			load(0, 0);
			code.push_back(movlStore(13, 14));
			code.push_back(ldcSr(0));           // SR 0: every level taken
			const int waitAt = here();
			code.push_back(bra(waitAt - (here() + 2)));
			code.push_back(NOP);
			putLong(rom, VBLANK_OUT_VECTOR_AT, CODE_AT + 2 * static_cast<uint32_t>(here()));
		}
		code.push_back(movwStore(1, 3));    // FBCR: what the case writes on its line
		code.push_back(movwLoad(0, 8));
		code.push_back(movwLoad(0, 9));
		code.push_back(movlStoreAt(12, WROTE_VCNT, 0));
		code.push_back(movlStoreAt(12, WROTE, 5));
		const int changeAt = here();
		code.push_back(movwLoad(0, 6));
		code.push_back(tst(0, 7));
		code.push_back(bf(changeAt - (here() + 2)));
		code.push_back(movlStoreAt(12, EDSR_SEEN, 0));
		code.push_back(movwLoad(0, 11));    // r0 = TVSTAT
		code.push_back(movlStoreAt(12, TVSTAT_SEEN, 0));
		code.push_back(movwLoad(0, 8));
		code.push_back(movwLoad(0, 9));
		code.push_back(movlStoreAt(12, VCNT_SEEN, 0));
		code.push_back(movlStoreAt(12, DONE, 5));
		const int endAt = here();
		code.push_back(bra(endAt - (here() + 2)));
		code.push_back(NOP);
		const uint32_t poolAt = (CODE_AT + 2 * static_cast<uint32_t>(code.size()) + 3) & ~3u;
		for(size_t i = 0; i < literals.size(); i++)
		{
			const uint32_t at = poolAt + 4 * static_cast<uint32_t>(i);
			putLong(rom, at, literals[i].value);
			const uint32_t base = ((CODE_AT + 2 * static_cast<uint32_t>(literals[i].at)) & ~3u) + 4;
			code[literals[i].at] = movlPc(literals[i].reg, static_cast<int>((at - base) / 4));
		}
		for(size_t i = 0; i < code.size(); i++)
		{
			rom[CODE_AT + 2 * i] = static_cast<uint8_t>(code[i] >> 8);
			rom[CODE_AT + 2 * i + 1] = static_cast<uint8_t>(code[i]);
		}
		return rom;
	}

	int failures = 0;

	void check(bool ok, const std::string& what)
	{
		std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
		if(!ok) failures++;
	}

	uint32_t seen(Seen word)
	{
		const size_t at = SEEN_AT - WRAM_H + 4 * static_cast<size_t>(word);
		return (static_cast<uint32_t>(bus.wramHigh[at]) << 24) | (static_cast<uint32_t>(bus.wramHigh[at + 1]) << 16) |
			(static_cast<uint32_t>(bus.wramHigh[at + 2]) << 8) | bus.wramHigh[at + 3];
	}

	// The fields (from V-Blank-IN to V-Blank-IN, runFrame) the write and the change were in, -1 for none.
	// dil: the first field whose change put DIL in force, as the drawing after it takes it.
	struct Outcome { int wrote; int changed; int dil; };

	Outcome run(uint32_t line, uint32_t fbcrFirst, uint32_t fbcrAtLine, bool inHandler = false)
	{
		build();
		const std::vector<uint8_t> rom = romOf(line, fbcrFirst, fbcrAtLine, inHandler);
		applyBios("change_time.bin", rom.data(), rom.size());
		bus.vdp1Vram[0] = static_cast<uint8_t>(CMD_END >> 8);
		bus.vdp1Vram[1] = static_cast<uint8_t>(CMD_END & 0xFF);
		Outcome out{ -1, -1, -1 };
		for(int f = 0; f < FIELDS; f++)
		{
			runFrame();
			if(out.wrote < 0 && seen(WROTE)) out.wrote = f;
			if(out.changed < 0 && seen(DONE)) out.changed = f;
			if(out.dil < 0 && (vdp1->_fbcrSwitch & FBCR_DIL)) out.dil = f;
		}
		return out;
	}

	void testLine(uint32_t line)
	{
		const Outcome out = run(line, FBCR_FCM, FBCR_FCM_FCT);
		const bool blank = ofTheBlank(line);
		const std::string name = "FCT written at VCNT " + std::to_string(line);
		if(out.wrote < 0 || out.changed < 0) { check(false, name + ": no write or no change"); return; }
		check(out.changed == out.wrote + (blank ? 0 : 1), name + ": the change is " + (blank ? "this blank's" : "the next blank's") +
			" (written in field " + std::to_string(out.wrote) + ", changed in " + std::to_string(out.changed) + ")");
		check((seen(TVSTAT_SEEN) & TVSTAT_VBLANK) == 0 && seen(VCNT_SEEN) <= CHANGE_SEEN_LINE,
			name + ": seen past V-Blank-OUT, on line 0 or 1 (VCNT " + std::to_string(seen(VCNT_SEEN)) + ")");
		check((seen(EDSR_SEEN) & EDSR_BEF) != 0, name + ": BEF takes CEF's 1");
	}

	void testHandler()
	{
		const Outcome out = run(UNMASK_LINE, FBCR_FCM, FBCR_FCM_FCT, true);
		const std::string name = "FCT written as V-Blank-OUT's handler starts";
		if(out.wrote < 0 || out.changed < 0) { check(false, name + ": no write or no change"); return; }
		check(seen(WROTE_VCNT) == BLANK_LAST_LINE, name + ": on the blank's last line (VCNT " + std::to_string(seen(WROTE_VCNT)) + ")");
		check(out.changed == out.wrote, name + ": the change is this blank's (written in field " + std::to_string(out.wrote) +
			", changed in " + std::to_string(out.changed) + ")");
		check((seen(TVSTAT_SEEN) & TVSTAT_VBLANK) == 0 && seen(VCNT_SEEN) <= CHANGE_SEEN_LINE,
			name + ": seen past V-Blank-OUT, on line 0 or 1 (VCNT " + std::to_string(seen(VCNT_SEEN)) + ")");
	}

	void testDil(uint32_t line)
	{
		const Outcome out = run(line, FBCR_ONE_CYCLE, FBCR_ONE_CYCLE | FBCR_DIL);
		const bool blank = ofTheBlank(line);
		check(out.wrote >= 0 && out.dil == out.wrote + (blank ? 0 : 1), "DIL written at VCNT " + std::to_string(line) +
			", 1-cycle mode: in force from " + (blank ? "this blank's" : "the next blank's") + " change (written in field " +
			std::to_string(out.wrote) + ", in force in " + std::to_string(out.dil) + ")");
	}
}

int main()
{
	try
	{
		// The display's first two lines, two of its middle and its last; the blank's first three, two of its middle and its
		// last, as the native counts them (224 to 262: the console's VCNT jumps from 232 to 489, #212's comment).
		for(const uint32_t line : { 0u, 1u, 8u, 100u, 223u, 224u, 225u, 226u, 240u, 255u, 262u }) testLine(line);
		testHandler();
		const Outcome none = run(100, FBCR_FCM, FBCR_FCM);
		check(none.wrote >= 0 && none.changed < 0, "FCT never written: no change in " + std::to_string(FIELDS) + " fields");
		for(const uint32_t line : { 0u, 1u, 100u, 225u, 255u }) testDil(line);
	}
	catch(const std::exception& e)
	{
		std::printf("FAIL %s\n", e.what());
		return 1;
	}
	std::printf("%d failures\n", failures);
	return failures ? 1 : 0;
}
