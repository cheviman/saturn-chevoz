/**
 *    Name:         line_registers.cpp
 *    Description:  The VDP2's registers written during the display apply from the line they are written before
 *                  (#339). An SH-2 program stands for the BIOS: it waits for the SCU's timer 0 (compare N) and
 *                  writes CRAOFA, CRAOFB, CLOFSL, PRINA and SCXIN0, and at V-Blank-IN writes them back. The frame
 *                  must be, from line 0 to N - 1, the frame of the program that never writes the second values, and
 *                  from line N on, that of the program that has them all frame: timer 0's counter is cleared at
 *                  V-Blank-OUT and counts H-Blank-INs (SCU User's Manual), so the Nth is the one before line N.
 *                  Controls: each register alone changes the picture; a compare value the counter never reaches
 *                  leaves the first values' frame. The composing thread (#162) gives the same frame.
 *                  #360: the same at 320x448, double-density interlace. A field's line N is the picture's lines 2N and
 *                  2N + 1, one of each field. With both fields written the picture splits at 2 x 105; written in the odd
 *                  field only (TVSTAT's ODD), the odd field's lines (0, 2, 4...) split and the others are the first
 *                  values', whichever field the last frame scanned. The core before fails both: the picture whole
 *                  with the registers of the frame's end.
 *    Version:      0.2.0
 *    Created:      26-12-2026
 *    Modified:     28-12-2026 (0.2.0: #360), 26-12-2026
 *    Author:       Sebastian Toyos
 */
#include "machine/machine.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace
{
	using namespace saturn::machine;

	// The boot ROM's size (512 KB) and where the program starts, past the vectors; power-on takes the PC from vector
	// 0 and the SP from vector 1 (SH7604 manual, table 4.4).
	constexpr size_t ROM_BYTES = 0x80000;
	constexpr uint32_t CODE_AT = 0x200;
	constexpr uint32_t RESET_SP = 0x06100000;

	// The SCU's registers through the cache-through area (SCU User's Manual): timer 0's compare, timer 1's mode
	// (bit 0 enables both timers), the interrupt status, whose bit a write of 0 clears.
	constexpr uint32_t T0C = 0x25FE0090, T1MD = 0x25FE0098, IST = 0x25FE00A4;
	constexpr uint8_t IST_VBLANK_IN = 0x01, IST_TIMER0 = 0x08;
	// TVSTAT's ODD, bit 1 (ST-058-R2 p.22), and TVMD for 320x224 and, LSMD 11B, 320x448 (p.16)
	constexpr uint32_t TVSTAT = 0x04;
	constexpr uint8_t TVSTAT_ODD = 0x02;
	constexpr uint16_t TV_224 = 0x8000, TV_448 = 0x80C0;

	// VDP2 registers, ST-058-R2
	constexpr uint32_t VDP2 = 0x25F80000;
	constexpr uint32_t TVMD = 0x00, RAMCTL = 0x0E, CYCA0L = 0x10, BGON = 0x20, CHCTLA = 0x28, SCXIN0 = 0x70,
		BKTAU = 0xAC, BKTAL = 0xAE, CRAOFA = 0xE4, CRAOFB = 0xE6, CLOFEN = 0x110, CLOFSL = 0x112, COBR = 0x11A,
		PRISA = 0xF0, PRINA = 0xF8;

	constexpr int WIDTH = 320, HEIGHT = 224;
	constexpr size_t RGBA = 4;
	constexpr uint32_t FB_WIDTH = 512;
	constexpr uint32_t SPRITE_X = 200, SPRITE_W = 16;
	constexpr int HOLE_X = 208, HOLE_W = 8;   // NBG0 shows the sprite here whatever its priority
	constexpr uint16_t SPRITE_DOT = 5;    // a type 0 palette dot: color code 5, priority and ratio registers 0

	// The five registers the program writes: the values of the frame's start and those from timer 0 on
	struct Write { uint32_t reg; uint16_t first, then; const char* name; };
	const std::array<Write, 5> WRITES = {{
		{ CRAOFA, 0x0000, 0x0001, "CRAOFA" },   // NBG0's color RAM page
		{ CRAOFB, 0x0000, 0x0010, "CRAOFB" },   // the sprite's
		{ CLOFSL, 0x0000, 0x0001, "CLOFSL" },   // NBG0 takes color offset B
		{ PRINA,  0x0007, 0x0005, "PRINA" },    // NBG0 over the sprite (6), then under it
		{ SCXIN0, 0x0000, 0x0003, "SCXIN0" },
	}};
	constexpr uint32_t TIMER_LINE = 105;
	constexpr uint32_t NEVER = 0x3FF;   // past the field's lines

	int failures = 0;
	int checks = 0;

	void check(bool ok, const std::string& what)
	{
		checks++;
		std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
		if(!ok) failures++;
	}

	// The program in SH-2 words, its longs in a pool after the code.
	struct Program
	{
		std::vector<uint16_t> code;
		std::vector<std::pair<size_t, uint32_t>> literals;   // the instruction that loads it, the value

		void load(int rn, uint32_t v) { literals.emplace_back(code.size(), v); code.push_back(static_cast<uint16_t>(0xD000 | (rn << 8))); }   // MOV.L @(disp,PC),Rn
		void word(uint32_t addr, uint16_t v) { load(4, addr); load(0, v); code.push_back(0x2401); }   // MOV.W R0,@R4
		void longw(uint32_t addr, uint32_t v) { load(4, addr); load(0, v); code.push_back(0x2402); }  // MOV.L R0,@R4
		void wait(uint8_t bit)
		{
			load(1, IST);
			code.push_back(0x6012);                                   // MOV.L @R1,R0
			code.push_back(static_cast<uint16_t>(0xC800 | bit));      // TST #bit,R0: T when it is 0
			code.push_back(0x89FC);                                   // BT to the MOV.L
			load(0, ~static_cast<uint32_t>(bit));
			code.push_back(0x2102);                                   // MOV.L R0,@R1: clears it
		}

		void into(std::vector<uint8_t>& rom)
		{
			if((CODE_AT / 2 + code.size()) & 1) code.push_back(0x0009);
			const size_t pool = code.size();
			for(size_t i = 0; i < literals.size(); i++)
			{
				const uint32_t at = CODE_AT + static_cast<uint32_t>(literals[i].first) * 2;
				const uint32_t target = CODE_AT + static_cast<uint32_t>(pool) * 2 + static_cast<uint32_t>(i) * 4;
				code[literals[i].first] |= static_cast<uint16_t>((target - ((at & ~3u) + 4)) / 4);
			}
			for(const auto& l : literals)
			{
				code.push_back(static_cast<uint16_t>(l.second >> 16));
				code.push_back(static_cast<uint16_t>(l.second & 0xFFFF));
			}
			for(size_t i = 0; i < code.size(); i++)
			{
				rom[CODE_AT + i * 2] = static_cast<uint8_t>(code[i] >> 8);
				rom[CODE_AT + i * 2 + 1] = static_cast<uint8_t>(code[i] & 0xFF);
			}
		}
	};

	// The program: every frame, `blank` at V-Blank-IN and `display` when timer 0 reaches `line`; with `oddOnly`, in the
	// odd field only.
	std::vector<uint8_t> rom(uint32_t line, const std::array<uint16_t, 5>& blank, const std::array<uint16_t, 5>& display,
		bool oddOnly)
	{
		std::vector<uint8_t> out(ROM_BYTES, 0);
		const uint32_t vectors[2] = { CODE_AT, RESET_SP };
		for(int i = 0; i < 8; i++) out[i] = static_cast<uint8_t>(vectors[i / 4] >> (24 - 8 * (i % 4)));
		Program p;
		p.longw(T0C, line);
		p.longw(T1MD, 1);
		p.longw(IST, 0);
		const size_t top = p.code.size();
		p.wait(IST_VBLANK_IN);
		for(size_t i = 0; i < WRITES.size(); i++) p.word(VDP2 + WRITES[i].reg, blank[i]);
		p.longw(IST, ~static_cast<uint32_t>(IST_TIMER0));
		if(line != NEVER)
		{
			p.wait(IST_TIMER0);
			size_t skip = 0;
			if(oddOnly)
			{
				p.load(1, VDP2 + TVSTAT);
				p.code.push_back(0x6011);                                              // MOV.W @R1,R0
				p.code.push_back(static_cast<uint16_t>(0xC800 | TVSTAT_ODD));          // TST #bit,R0: T when it is 0
				skip = p.code.size();
				p.code.push_back(0x8900);                                              // BT past the writes
			}
			for(size_t i = 0; i < WRITES.size(); i++) p.word(VDP2 + WRITES[i].reg, display[i]);
			// BT's target is PC + 4 + 2 x disp
			if(oddOnly) p.code[skip] |= static_cast<uint16_t>(p.code.size() - skip - 2);
		}
		const int back = static_cast<int>(top) - static_cast<int>(p.code.size()) - 2;
		p.code.push_back(static_cast<uint16_t>(0xA000 | (back & 0xFFF)));   // BRA to the top
		p.code.push_back(0x0009);
		p.into(out);
		return out;
	}

	void put16(std::vector<uint8_t>& v, size_t at, uint16_t w)
	{
		v[at] = static_cast<uint8_t>(w >> 8);
		v[at + 1] = static_cast<uint8_t>(w & 0xFF);
	}

	// A 320x224 or 320x448 screen: NBG0 a 256 color 512x256 bitmap of vertical and slanted stripes over two pages of color RAM,
	// color offset B redder, and a sprite dot column in the VDP1's display bank.
	void scene(uint16_t tvmd)
	{
		const auto reg = [](uint32_t r, uint16_t v) { bus.writeWord(VDP2 + r, v); };
		reg(TVMD, tvmd);
		reg(RAMCTL, 0x1000);           // CRMD 1: 2048 colors of 5 bits a channel
		reg(CYCA0L, 0x44FF);           // NBG0's bitmap of 256 colors: two reads (Table 3.3)
		reg(CYCA0L + 2, 0xFFFF);
		for(uint32_t r = CYCA0L + 4; r < CYCA0L + 16; r += 2) reg(r, 0xFFFF);
		reg(BGON, 0x0001);
		reg(CHCTLA, 0x0012);           // N0BMEN, N0CHCN 1 (256 colors)
		reg(BKTAU, 0x0003);
		reg(BKTAL, 0);
		reg(CLOFEN, 0x0001);
		reg(COBR, 0x0040);
		reg(PRISA, 0x0006);
		for(const Write& w : WRITES) reg(w.reg, w.first);
		for(int y = 0; y < 256; y++)
			for(int x = 0; x < 512; x++)
				bus.vdp2Vram[static_cast<size_t>(y) * 512 + x] =
					static_cast<uint8_t>(x >= HOLE_X && x < HOLE_X + HOLE_W ? 0 : 1 + (x + y / 16) % 13);   // dot 0: transparent
		put16(bus.vdp2Vram, 0x60000, 0x1000);   // the back screen's color
		for(int i = 0; i < 16; i++)
		{
			put16(bus.cram, i * 2, static_cast<uint16_t>(i * 2));                     // page 0: reds
			put16(bus.cram, (0x100 + i) * 2, static_cast<uint16_t>((i * 2) << 5));    // page 1: greens
		}
	}

	void sprite()
	{
		auto& bank = vdp1->_fbDisplay;
		std::fill(bank.begin(), bank.end(), uint8_t(0));
		for(uint32_t y = 0; y < HEIGHT; y++)
			for(uint32_t x = SPRITE_X; x < SPRITE_X + SPRITE_W; x++)
				put16(bank, (static_cast<size_t>(y) * FB_WIDTH + x) * 2, SPRITE_DOT);
	}

	struct Frame { std::vector<uint8_t> here, apart; };

	// The last of `frames` of the program, the third by default, composed on this thread and on the composing thread.
	Frame run(uint32_t line, const std::array<uint16_t, 5>& blank, const std::array<uint16_t, 5>& display,
		uint16_t tvmd = TV_224, bool oddOnly = false, int frames = 3)
	{
		build();
		const std::vector<uint8_t> program = rom(line, blank, display, oddOnly);
		applyBios("line_registers.bin", program.data(), program.size());
		scene(tvmd);
		for(int f = 0; f < frames; f++) runFrame();
		sprite();
		Frame out;
		std::string error;
		bool displayOff = false;
		if(!composeFrameApart([&out](const saturn::Vdp2& frame, int64_t, bool) { out.apart = frame.fb; }, error) || !finishFrames(error) ||
			!composeFrame(displayOff, error))
			throw std::runtime_error(error);
		out.here = vdp2->fb;
		return out;
	}

	// A 448-line picture: `split`'s line y from `from` on where its field (y & 1) is one of `fields`' bits, `first`'s line
	// anywhere else.
	bool woven(const std::vector<uint8_t>& got, const std::vector<uint8_t>& first, const std::vector<uint8_t>& split,
		int from, int fields)
	{
		constexpr size_t ROW = WIDTH * RGBA;
		if(got.size() != 2 * HEIGHT * ROW || first.size() != got.size() || split.size() != got.size()) return false;
		for(int y = 0; y < 2 * HEIGHT; y++)
		{
			const std::vector<uint8_t>& want = (y >= from && (fields & (1 << (y & 1)))) ? split : first;
			if(std::memcmp(got.data() + static_cast<size_t>(y) * ROW, want.data() + static_cast<size_t>(y) * ROW, ROW))
				return false;
		}
		return true;
	}

	bool rows(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, int first, int end)
	{
		return a.size() == WIDTH * HEIGHT * RGBA && b.size() == a.size() &&
			!std::memcmp(a.data() + static_cast<size_t>(first) * WIDTH * RGBA, b.data() + static_cast<size_t>(first) * WIDTH * RGBA,
				static_cast<size_t>(end - first) * WIDTH * RGBA);
	}
}

int main()
{
	try
	{
		std::array<uint16_t, 5> first{}, then{};
		for(size_t i = 0; i < WRITES.size(); i++) { first[i] = WRITES[i].first; then[i] = WRITES[i].then; }

		const Frame a = run(NEVER, first, first);
		const Frame b = run(NEVER, then, then);
		check(rows(a.here, a.here, 0, HEIGHT) && !rows(a.here, b.here, 0, 1) && !rows(a.here, b.here, HEIGHT - 1, HEIGHT),
			"the two sets of values give two pictures, top and bottom");
		for(size_t i = 0; i < WRITES.size(); i++)
		{
			std::array<uint16_t, 5> one = first;
			one[i] = then[i];
			check(!rows(run(NEVER, one, one).here, a.here, 0, HEIGHT), std::string("control: ") + WRITES[i].name + " alone changes the picture");
		}
		check(rows(run(NEVER, first, then).here, a.here, 0, HEIGHT), "control: a timer that never comes leaves the first values' picture");

		const Frame split = run(TIMER_LINE, first, then);
		const int n = static_cast<int>(TIMER_LINE);
		check(rows(split.here, a.here, 0, n), "lines 0 to 104 are the first values'");
		check(rows(split.here, b.here, n, HEIGHT), "lines 105 to 223 are the values' written from timer 0");
		check(rows(split.apart, split.here, 0, HEIGHT), "the composing thread gives the same frame");

		// A second frame composed by parts and then one without a write: nothing of the parts is left.
		check(rows(run(NEVER, first, first).here, a.here, 0, HEIGHT), "a frame without writes after one by parts is whole");

		// #360: double-density interlace
		const Frame da = run(NEVER, first, first, TV_448);
		const Frame db = run(NEVER, then, then, TV_448);
		check(woven(db.here, da.here, db.here, 0, 3) && !woven(da.here, db.here, db.here, 0, 0),
			"448 lines: the two sets of values give two pictures");
		check(woven(run(NEVER, first, then, TV_448).here, da.here, db.here, 0, 0),
			"448 lines, control: a timer that never comes leaves the first values' picture");
		const Frame both = run(TIMER_LINE, first, then, TV_448);
		check(woven(both.here, da.here, db.here, 2 * n, 3), "448 lines: both fields split at line 210");
		check(both.apart == both.here, "448 lines: the composing thread gives the same frame");
		// two frame counts one apart, so the last frame's display scans each field once
		for(int frames = 4; frames <= 5; frames++)
		{
			const Frame odd = run(TIMER_LINE, first, then, TV_448, true, frames);
			const std::string at = "448 lines, " + std::to_string(frames) + " frames: ";
			check(woven(odd.here, da.here, db.here, 2 * n, 1), at + "written in the odd field, only its lines split");
			check(odd.apart == odd.here, at + "the composing thread gives the same frame");
		}
	}
	catch(const std::exception& e)
	{
		std::printf("FAIL %s\n", e.what());
		return 1;
	}
	std::printf("%d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}
