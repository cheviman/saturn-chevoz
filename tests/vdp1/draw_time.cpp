/**
 *    Name:         draw_time.cpp
 *    Description:  The VDP1's drawing takes the time of its list (#387), through the whole machine. An SH-2 program,
 *                  written here from the SH7604 manual's code tables, stands for the BIOS: it writes 01B to PTMR,
 *                  which starts the drawing (ST-013-R3 4.3, p. 45), and counts its loops until the SCU's interrupt
 *                  status shows the sprite draw end (SCU User's Manual, IST bit 13, p. 58), its count in work RAM at
 *                  every loop. The lists are written into VDP1 VRAM by the test.
 *                  What the manual says, and the test checks:
 *                  - the VDP1 draws its parts "1 pixel at a time" (1.1, p. 1): a list of more polygons ends later,
 *                    so the program's count grows with the list, from the draw end command alone up;
 *                  - a list that doesn't end by the next frame change (one line into the blanking, vdp1.h's
 *                    VDP1_CHANGE_LINE) is cut by it in
 *                    1-cycle mode ("transfer-over",
 *                    4.6, p. 52-53): no draw end interrupt, CEF 0 and, after the change, BEF 0;
 *                  - with no change (manual mode, FCM 1 and FCT 0: the back screen keeps drawing characters
 *                    until a change is specified, 4.2, p. 39) the same list goes on and ends in the next field;
 *                  - a list whose table links to itself has no draw end to fetch: CEF stays 0 (4.6, p. 53).
 *                  The control: the native before #387, which drew the whole list at the frame's end and raised the
 *                  draw end there, gives every short list the same count, ends the long one in its first field, and
 *                  ended the self-linked list after 4,000 commands with CEF at 1.
 *    Version:      0.1.0
 *    Created:      03-12-2026
 *    Modified:     03-12-2026
 *    Author:       Sebastian Toyos
 */
#include "machine/machine.h"

#include <cstdint>
#include <cstdio>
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
	// A list longer than a field: polygons the size of the screen against a field of about 449,000 cycles (263 lines
	// of 427 dots of 4 cycles). The native draws a polygon as lines along its longer side, with the extra dots that
	// join them (antialiasing), so one such polygon walks about 102,000 dots, not its 72,000 of area (measured here:
	// ten took 1,024,195 cycles from the PTMR write). Ten are more than two fields; five, about 512,000 cycles, more
	// than one and less than two.
	constexpr int LONG_POLYGONS = 10;
	constexpr int NEXT_FIELD_POLYGONS = 5;
	constexpr int FRAMES_SHORT = 2;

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
	const uint16_t NOP = 0x0009;

	void putLong(std::vector<uint8_t>& rom, uint32_t at, uint32_t v)
	{
		rom[at] = static_cast<uint8_t>(v >> 24); rom[at + 1] = static_cast<uint8_t>(v >> 16);
		rom[at + 2] = static_cast<uint8_t>(v >> 8); rom[at + 3] = static_cast<uint8_t>(v);
	}

	// The program: TVMR, FBCR, then PTMR (01B); then the loop: read IST, count, store the count, until bit 13; then
	// the mark, and a jump to itself. MOV.L @(disp,PC) reads (PC & ~3) + 4 + disp * 4 (table 2.12's note); BT and
	// BRA go to PC + 4 + disp * 2 (table 2.16).
	std::vector<uint8_t> romOf(uint32_t fbcr)
	{
		std::vector<uint8_t> rom(ROM_BYTES, 0);
		putLong(rom, 0, CODE_AT);
		putLong(rom, 4, RESET_SP);
		struct Literal { int reg; uint32_t value; };
		const std::vector<Literal> literals = {
			{ 1, TVMR }, { 2, TVMR_NORMAL }, { 8, FBCR }, { 9, fbcr }, { 10, PTMR }, { 11, PTM_ON_WRITE },
			{ 3, SCU_IST }, { 4, IST_SPRITE_END }, { 6, COUNT_AT }, { 7, DONE_AT },
		};
		std::vector<uint16_t> code;
		std::vector<uint32_t> loadAt;
		for(size_t i = 0; i < literals.size(); i++) { loadAt.push_back(CODE_AT + 2 * static_cast<uint32_t>(code.size())); code.push_back(0); }
		code.push_back(movImm(5, 0));          // r5 = 0, the count
		code.push_back(movwStore(1, 2));       // TVMR
		code.push_back(movwStore(8, 9));       // FBCR
		code.push_back(movwStore(10, 11));     // PTMR: the drawing starts
		const uint32_t loopAt = CODE_AT + 2 * static_cast<uint32_t>(code.size());
		code.push_back(movlLoad(0, 3));        // r0 = IST
		code.push_back(addImm(5, 1));          // count
		code.push_back(movlStore(6, 5));       // @COUNT_AT = r5
		code.push_back(tst(0, 4));             // T = (r0 & bit 13) == 0
		const uint32_t btAt = CODE_AT + 2 * static_cast<uint32_t>(code.size());
		code.push_back(bt((static_cast<int>(loopAt) - static_cast<int>(btAt + 4)) / 2));
		code.push_back(movlStore(7, 4));       // @DONE_AT = bit 13: the draw end was seen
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

	// A list, as the words of its tables.
	struct Table { uint16_t ctrl, link, colr; int16_t v[8]; };

	std::vector<Table> listOf(int polygons, int side, bool selfLinked)
	{
		std::vector<Table> list;
		list.push_back({ CMD_SYSTEM_CLIP, 0, 0, { 0, 0, 0, 0, SCREEN_W - 1, SCREEN_H - 1, 0, 0 } });
		list.push_back({ CMD_LOCAL, 0, 0, { 0, 0, 0, 0, 0, 0, 0, 0 } });
		const int16_t s = static_cast<int16_t>(side - 1);
		for(int k = 0; k < polygons; k++)
			list.push_back({ CMD_POLYGON, 0, RGB_WHITE, { 0, 0, s, 0, s, s, 0, s } });
		if(selfLinked)
		{
			// The last polygon jumps to its own table: CMDLINK is the address / 8 (7.1, p. 110).
			Table& last = list.back();
			last.ctrl |= JP_ASSIGN;
			last.link = static_cast<uint16_t>((static_cast<uint32_t>(list.size() - 1) * TABLE_BYTES) / 8);
		}
		else list.push_back({ CMD_END, 0, 0, { 0, 0, 0, 0, 0, 0, 0, 0 } });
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
	struct Field { uint32_t count; bool seen; bool ist; uint32_t edsr; };

	std::vector<Field> run(const std::vector<Table>& list, uint32_t fbcr, int frames)
	{
		build();
		const std::vector<uint8_t> rom = romOf(fbcr);
		applyBios("draw_time.bin", rom.data(), rom.size());
		for(size_t t = 0; t < list.size(); t++)
		{
			const uint32_t at = static_cast<uint32_t>(t) * TABLE_BYTES;
			putWord(bus.vdp1Vram, at + 0x00, list[t].ctrl);
			putWord(bus.vdp1Vram, at + 0x02, list[t].link);
			putWord(bus.vdp1Vram, at + 0x06, list[t].colr);
			for(int k = 0; k < 8; k++) putWord(bus.vdp1Vram, at + 0x0C + 2 * static_cast<uint32_t>(k), static_cast<uint16_t>(list[t].v[k]));
		}
		std::vector<Field> fields;
		for(int f = 0; f < frames; f++)
		{
			runFrame();
			Field field;
			field.count = longAt(bus.wramHigh, COUNT_AT - WRAM_H);
			field.seen = longAt(bus.wramHigh, DONE_AT - WRAM_H) != 0;
			field.ist = (longAt(bus.scuRegs, IST_OFFSET) & IST_SPRITE_END) != 0;
			field.edsr = vdp1->_reg(EDSR_OFFSET);
			fields.push_back(field);
		}
		return fields;
	}
}

int main()
{
	// Short lists, each ended in its field: the draw end command alone, then 8, 64 and 400 polygons of 16 x 16. The
	// program writes PTMR at the field's start, before the frame change one line on (vdp1.h's VDP1_CHANGE_LINE), which
	// in 1-cycle mode would cut any list longer than the 1,500 cycles or so left of that line: with no change asked
	// for, each one has the field.
	const int counts[] = { 0, 8, 64, 400 };
	uint32_t before = 0;
	for(size_t i = 0; i < sizeof counts / sizeof counts[0]; i++)
	{
		const std::vector<Field> f = run(listOf(counts[i], SMALL_SIDE, false), FBCR_NO_CHANGE, FRAMES_SHORT);
		const std::string name = std::to_string(counts[i]) + " polygons";
		check(f[0].seen, name + ": the draw end comes in the field PTMR was written in");
		if(i > 0)
			check(f[0].count > before, name + ": the program counts " + std::to_string(f[0].count) + " loops to the draw end, more than the " +
				std::to_string(before) + " of the list before");
		before = f[0].count;
	}

	// A list longer than a field, in 1-cycle mode: the change cuts it.
	{
		const std::vector<Field> f = run(listOf(LONG_POLYGONS, SCREEN_W, false), FBCR_ONE_CYCLE, 3);
		check(!f[0].ist && !f[1].ist && !f[2].ist, "a list longer than its field, 1-cycle mode: no draw end interrupt, in three fields");
		check((f[0].edsr & (EDSR_CEF | EDSR_BEF)) == 0, "a list longer than its field, 1-cycle mode: CEF and BEF at 0 after the change (EDSR " +
			std::to_string(f[0].edsr) + ")");
	}
	// The same list with no change: it ends in the next field.
	{
		const std::vector<Field> f = run(listOf(NEXT_FIELD_POLYGONS, SCREEN_W, false), FBCR_NO_CHANGE, 3);
		check(!f[0].ist, "a list longer than its field, no change: no draw end in its first field");
		check(f[1].ist && f[1].seen, "a list longer than its field, no change: its draw end in the next field");
		check((f[1].edsr & EDSR_CEF) != 0, "a list longer than its field, no change: CEF at 1 after its draw end");
	}
	// A table that links to itself: no draw end to fetch.
	{
		const std::vector<Field> f = run(listOf(1, SMALL_SIDE, true), FBCR_NO_CHANGE, 3);
		check(!f[2].ist && (f[2].edsr & EDSR_CEF) == 0, "a list that links to itself: no draw end and CEF at 0 after three fields (EDSR " +
			std::to_string(f[2].edsr) + ")");
	}
	powerOff();
	std::printf(failures ? "FAILED: %d\n" : "all passed\n", failures);
	return failures ? 1 : 0;
}
