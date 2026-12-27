/**
 *    Name:         beam_memory.cpp
 *    Description:  Each display line is composed with the VDP2 memory it had (#359). An SH-2 program stands for the
 *                  BIOS: at V-Blank-IN it writes one set of values to VRAM or colour RAM, and when the SCU's timer 0
 *                  reaches line 105 the other set. The frame must be, from line 0 to 104, the frame of the program that
 *                  only ever writes the first values, and from line 105 on that of the one that only writes the second:
 *                  what is written below the beam shows, what is written behind it doesn't, until the next frame.
 *                  Written so: two rows of a bitmap, one above and one below that line, by the CPU, by the SCU's DMA and
 *                  by the SCU DSP's; a colour of colour RAM; two entries of the line scroll table, of the back screen's,
 *                  of the line colour screen's and of window 0's; one entry of the vertical cell scroll table; two
 *                  coefficients of RBG0's table.
 *                  Controls: each write changes the picture both above and below the line, so a frame composed with
 *                  one memory can't pass; written in the V blank they are whole in the frame. The composing thread
 *                  (#162), a state saved after the frame and loaded (#91) and a second composing give the same frame,
 *                  and a debugger's write is seen on every line.
 *    Version:      0.2.0
 *    Created:      27-12-2026
 *    Modified:     27-12-2026
 *    Author:       Sebastian Toyos
 */
#include "machine/machine.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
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
	// (bit 0 enables both timers), the interrupt status, whose bit a write of 0 clears; and a DMA level's (read and
	// write addresses, count, address add, enable, mode), 20H apart.
	constexpr uint32_t T0C = 0x25FE0090, T1MD = 0x25FE0098, IST = 0x25FE00A4;
	constexpr uint8_t IST_VBLANK_IN = 0x01, IST_TIMER0 = 0x08;
	constexpr uint32_t DMA = 0x25FE0000, DMA_LEVEL = 0x20;
	constexpr uint32_t DMA_ADD = 0x101;    // read 4 bytes on, write 2
	constexpr uint32_t DMA_DIRECT = 0x07;  // direct mode, started by its enable bit
	constexpr uint32_t DMA_GO = 0x101;

	// The SCU DSP's ports (SCU User's Manual 3.3, pp. 50-54): program control (bit 15 loads the program counter,
	// bit 16 runs), program RAM data, data RAM address (bank in bits 7-6) and data.
	constexpr uint32_t PPAF = 0x25FE0080, PPD = 0x25FE0084, PDA = 0x25FE0088, PDD = 0x25FE008C;
	constexpr uint32_t PPAF_LOAD = 1u << 15, PPAF_RUN = PPAF_LOAD | (1u << 16);
	// Its commands (4.5): MVI imm,WA0 (WA0 counts long words); MOV 0,CT1; DMA MC1,D0,4 with add 001B, which writes
	// the B-bus's 16-bit words one after the other (p. 133); END.
	constexpr uint32_t DSP_MVI_WA0 = 0x9C000000, DSP_CLEAR_CT1 = 0x00001D00, DSP_DMA_OUT = 0xC0009104, DSP_END = 0xF0000000;
	constexpr uint32_t DSP_BANK1 = 0x40;
	constexpr uint32_t BUS_VRAM = 0x05E00000;

	// VDP2 registers, VRAM and colour RAM, ST-058-R2
	constexpr uint32_t VDP2 = 0x25F80000, VRAM = 0x25E00000, CRAM = 0x25F00000;
	constexpr uint32_t TVMD = 0x00, RAMCTL = 0x0E, CYCA0L = 0x10, BGON = 0x20, CHCTLA = 0x28, CHCTLB = 0x2A,
		SCRCTL = 0x9A, LSTA0U = 0xA0, LSTA0L = 0xA2, BKTAU = 0xAC, BKTAL = 0xAE, KTCTL = 0xB4, KTAOF = 0xB6,
		RPTAU = 0xBC, RPTAL = 0xBE, VCSTAU = 0x9C, VCSTAL = 0x9E, LCTAU = 0xA8, LCTAL = 0xAA, WPSY0 = 0xC2, WPEY0 = 0xC6,
		WCTLA = 0xD0, LWTA0U = 0xD8, LWTA0L = 0xDA, LNCLEN = 0xE8, CCCTL = 0xEC, PRINA = 0xF8, PRIR = 0xFC, CCRNA = 0x108;

	constexpr int WIDTH = 320, HEIGHT = 224;
	constexpr size_t RGBA = 4;
	constexpr uint32_t LINE = 105;
	constexpr uint32_t ROW_BYTES = 512;                  // a 512-wide bitmap of 256 colours
	constexpr uint32_t LINE_SCROLL_AT = 0x20000, ROTATION_AT = 0x50000, COEFFICIENTS_AT = 0x40000, BACK_AT = 0x60000;
	constexpr uint32_t WINDOW_AT = 0x68000, LINE_COLOUR_AT = 0x70000, CELL_SCROLL_AT = 0x78000;
	constexpr uint32_t CELL = 5;                         // the cell column whose vertical scroll is written
	constexpr uint32_t SOURCE = 0x06080000;              // the DMA's bytes, in work RAM-H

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

	// What the program writes in the V blank (set 0) or from line 105 on (set 1).
	enum Item { CPU_ROWS = 1, DMA_ROWS = 2, COLOUR = 4, SCROLL = 8, COEFFICIENT = 16, DSP_ROWS = 32, BACK = 64, LINE_COLOUR = 128, WINDOW = 256,
		CELL_SCROLL = 512 };
	constexpr int NBG_ITEMS = CPU_ROWS | DMA_ROWS | COLOUR | SCROLL;
	constexpr int DOTS = 16;   // dots of a row the CPU and the DMA write

	void writes(Program& p, int items, int set)
	{
		if(items & CPU_ROWS)
			for(const uint32_t row : { 20u, 180u })
				for(int i = 0; i < DOTS / 4; i++) p.longw(VRAM + row * ROW_BYTES + 4 * i, set ? 0x0B0B0B0Bu : 0x02020202u);
		if(items & DMA_ROWS)
		{
			int level = 0;
			for(const uint32_t row : { 40u, 200u })
			{
				const uint32_t at = DMA + DMA_LEVEL * level++;
				p.longw(at + 0x00, SOURCE + static_cast<uint32_t>(set) * DOTS);
				p.longw(at + 0x04, VRAM + row * ROW_BYTES);
				p.longw(at + 0x08, DOTS);
				p.longw(at + 0x0C, DMA_ADD);
				p.longw(at + 0x14, DMA_DIRECT);
				p.longw(at + 0x10, DMA_GO);
			}
		}
		if(items & COLOUR) p.word(CRAM + 3 * 2, set ? 0x7C00 : 0x03E0);   // the stripes' colour 3: blue, green
		if(items & SCROLL)
			for(const uint32_t line : { 60u, 160u }) p.longw(VRAM + LINE_SCROLL_AT + 4 * line, set ? 0x00050000u : 0u);
		if(items & DSP_ROWS)
		{
			p.longw(PPAF, PPAF_LOAD);
			for(const uint32_t row : { 50u, 190u })
			{
				p.longw(PPD, DSP_MVI_WA0 | ((BUS_VRAM + row * ROW_BYTES) >> 2));
				p.longw(PPD, DSP_CLEAR_CT1);
				p.longw(PPD, DSP_DMA_OUT);
			}
			p.longw(PPD, DSP_END);
			p.longw(PDA, DSP_BANK1);
			for(int i = 0; i < DOTS / 4; i++) p.longw(PDD, set ? 0x0B0B0B0Bu : 0x02020202u);
			p.longw(PPAF, PPAF_RUN);
		}
		if(items & BACK)   // blue, green
			for(const uint32_t line : { 60u, 160u }) p.word(VRAM + BACK_AT + 2 * line, set ? 0x7C00 : 0x03E0);
		if(items & LINE_COLOUR)   // colour RAM addresses: a red, the stripes' colour 3
			for(const uint32_t line : { 60u, 160u }) p.word(VRAM + LINE_COLOUR_AT + 2 * line, set ? 3 : 12);
		if(items & WINDOW)   // start and end of window 0 on a line, in half dots
			for(const uint32_t line : { 60u, 160u }) p.longw(VRAM + WINDOW_AT + 4 * line, set ? 0x00C80190u : 0x000000C8u);
		if(items & CELL_SCROLL) p.longw(VRAM + CELL_SCROLL_AT + 4 * CELL, set ? 0x00080000u : 0u);
		if(items & COEFFICIENT)   // kx and ky of one line, 16.16: 1 and 2
			for(const uint32_t line : { 70u, 170u }) p.longw(VRAM + COEFFICIENTS_AT + 4 * line, set ? 0x00020000u : 0x00010000u);
	}

	// Every frame: set `blank` of the items at V-Blank-IN and, from timer 0 on line 105, set `display`.
	std::vector<uint8_t> rom(int items, int blank, int display)
	{
		std::vector<uint8_t> out(ROM_BYTES, 0);
		const uint32_t vectors[2] = { CODE_AT, RESET_SP };
		for(int i = 0; i < 8; i++) out[i] = static_cast<uint8_t>(vectors[i / 4] >> (24 - 8 * (i % 4)));
		Program p;
		p.longw(T0C, LINE);
		p.longw(T1MD, 1);
		p.longw(IST, 0);
		const size_t top = p.code.size();
		p.wait(IST_VBLANK_IN);
		writes(p, items, blank);
		p.longw(IST, ~static_cast<uint32_t>(IST_TIMER0));
		if(display >= 0)
		{
			p.wait(IST_TIMER0);
			writes(p, items, display);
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

	void put32(std::vector<uint8_t>& v, size_t at, uint32_t w)
	{
		put16(v, at, static_cast<uint16_t>(w >> 16));
		put16(v, at + 2, static_cast<uint16_t>(w));
	}

	// A 320x224 screen of the back screen alone, or of one 256 color 512x256 bitmap of slanted stripes: NBG0 with line scroll, or RBG0 with a
	// rotation table that changes nothing and a coefficient a line. The case's table is on. All start with set 0.
	void scene(int items)
	{
		const bool rotation = (items & COEFFICIENT) != 0;
		const auto reg = [](uint32_t r, uint16_t v) { bus.writeWord(VDP2 + r, v); };
		reg(TVMD, 0x8000);
		reg(RAMCTL, 0x1000);           // CRMD 1: 2048 colors of 5 bits a channel
		reg(CYCA0L, 0x44FF);           // NBG0's bitmap of 256 colors: two reads (Table 3.3)
		reg(CYCA0L + 2, 0xFFFF);
		for(uint32_t r = CYCA0L + 4; r < CYCA0L + 16; r += 2) reg(r, 0xFFFF);
		reg(BKTAU, 0x0003);
		reg(BKTAL, 0);
		if(rotation)
		{
			reg(CHCTLB, 0x1200);       // R0BMEN, R0CHCN 1 (256 colors)
			reg(KTCTL, 0x0001);        // a table of 2-word coefficients for kx and ky (p.168)
			reg(KTAOF, 0x0001);        // at 40000H (p.170)
			reg(RPTAU, static_cast<uint16_t>((ROTATION_AT / 2) >> 16));
			reg(RPTAL, static_cast<uint16_t>(ROTATION_AT / 2));
			reg(PRIR, 0x0007);
			// The rotation parameter table (ST-058-R2 6.1): the screen as it is, one coefficient a line.
			const auto at = [](uint32_t offset, uint32_t v) { put32(bus.vdp2Vram, ROTATION_AT + offset, v); };
			at(0x10, 0x00010000);      // delta Yst
			at(0x14, 0x00010000);      // delta X
			at(0x1C, 0x00010000);      // A
			at(0x2C, 0x00010000);      // E
			at(0x4C, 0x00010000);      // kx
			at(0x50, 0x00010000);      // ky
			at(0x58, 0x00010000);      // delta KAst
			for(uint32_t line = 0; line < HEIGHT; line++) put32(bus.vdp2Vram, COEFFICIENTS_AT + 4 * line, 0x00010000);
			reg(BGON, 0x1010);         // R0ON, R0TPON
		}
		else
		{
			reg(CHCTLA, 0x0012);       // N0BMEN, N0CHCN 1 (256 colors)
			reg(SCRCTL, (items & CELL_SCROLL) ? 0x0001 : 0x0002);   // N0VCSC, or N0LSCX
			reg(LSTA0U, static_cast<uint16_t>((LINE_SCROLL_AT / 2) >> 16));
			reg(LSTA0L, static_cast<uint16_t>(LINE_SCROLL_AT / 2));
			reg(PRINA, 0x0007);
			reg(BGON, 0x0101);         // N0ON, N0TPON
		}
		if(items & CELL_SCROLL)
		{
			reg(CYCA0L, 0x44CF);       // and NBG0's vertical cell scroll table (Table 3.3)
			reg(VCSTAU, static_cast<uint16_t>((CELL_SCROLL_AT / 2) >> 16));
			reg(VCSTAL, static_cast<uint16_t>(CELL_SCROLL_AT / 2));
		}
		if(items & BACK)
		{
			reg(BGON, 0);              // the back screen alone
			reg(BKTAU, 0x8003);        // BKCLMD: a colour a line
			for(uint32_t line = 0; line < HEIGHT; line++) put16(bus.vdp2Vram, BACK_AT + 2 * line, 0x03E0);
		}
		if(items & LINE_COLOUR)
		{
			reg(LNCLEN, 0x0001);       // the line colour screen under NBG0
			reg(CCCTL, 0x0001);        // N0CCEN: NBG0 is mixed with it
			reg(CCRNA, 0x0010);
			reg(LCTAU, static_cast<uint16_t>(0x8000 | ((LINE_COLOUR_AT / 2) >> 16)));   // LCCLMD: a colour a line
			reg(LCTAL, static_cast<uint16_t>(LINE_COLOUR_AT / 2));
			for(uint32_t line = 0; line < HEIGHT; line++) put16(bus.vdp2Vram, LINE_COLOUR_AT + 2 * line, 12);
		}
		if(items & WINDOW)
		{
			reg(WCTLA, 0x0003);        // NBG0: window 0
			reg(WPSY0, 0);
			reg(WPEY0, HEIGHT - 1);
			reg(LWTA0U, static_cast<uint16_t>(0x8000 | ((WINDOW_AT / 2) >> 16)));       // W0LWE: a line table
			reg(LWTA0L, static_cast<uint16_t>(WINDOW_AT / 2));
			for(uint32_t line = 0; line < HEIGHT; line++) put32(bus.vdp2Vram, WINDOW_AT + 4 * line, 0x000000C8u);
		}
		for(int y = 0; y < 256; y++)
			for(int x = 0; x < 512; x++)
				bus.vdp2Vram[static_cast<size_t>(y) * ROW_BYTES + x] = static_cast<uint8_t>(1 + (x + y / 2) / 3 % 13);
		put16(bus.vdp2Vram, BACK_AT, 0x1000);
		for(int i = 0; i < 16; i++) put16(bus.cram, i * 2, static_cast<uint16_t>(i * 2));   // reds
		put16(bus.cram, 3 * 2, 0x03E0);
		for(int i = 0; i < DOTS; i++)
		{
			bus.wramHigh[(SOURCE & 0xFFFFF) + i] = 4;
			bus.wramHigh[(SOURCE & 0xFFFFF) + DOTS + i] = 12;
		}
	}

	struct Frame { std::vector<uint8_t> here, apart, again, loaded; bool logged = false; };

	std::vector<uint8_t> composed()
	{
		std::string error;
		bool displayOff = false;
		if(!composeFrame(displayOff, error)) throw std::runtime_error(error);
		return vdp2->fb;
	}

	void start(const std::vector<uint8_t>& program)
	{
		build();
		applyBios("beam_memory.bin", program.data(), program.size());
	}

	// The third frame of the program, composed on the composing thread, on this one twice, and from a state.
	Frame run(int items, int blank, int display)
	{
		const std::vector<uint8_t> program = rom(items, blank, display);
		start(program);
		scene(items);
		for(int f = 0; f < 3; f++) runFrame();
		Frame out;
		out.logged = !bus.beamLog.empty();
		std::string error;
		if(!composeFrameApart([&out](const saturn::Vdp2& frame, int64_t, bool) { out.apart = frame.fb; }, error) || !finishFrames(error))
			throw std::runtime_error(error);
		const std::vector<uint8_t> vram = bus.vdp2Vram, cram = bus.cram;
		out.here = composed();
		out.again = composed();
		if(vram != bus.vdp2Vram || cram != bus.cram) throw std::runtime_error("composing left the memory changed");
		const std::vector<uint8_t> state = saveState();
		start(program);
		loadState(state);
		out.loaded = composed();
		return out;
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
		const int n = static_cast<int>(LINE);
		struct Case { int items; const char* name; };
		const Case cases[] = {
			{ CPU_ROWS, "VRAM by the CPU" },
			{ DMA_ROWS, "VRAM by the SCU's DMA" },
			{ COLOUR, "colour RAM" },
			{ SCROLL, "the line scroll table" },
			{ NBG_ITEMS, "all four together" },
			{ COEFFICIENT, "the coefficient table" },
			{ DSP_ROWS, "VRAM by the SCU DSP's DMA" },
			{ BACK, "the back screen table" },
			{ LINE_COLOUR, "the line colour screen table" },
			{ WINDOW, "the window line table" },
			{ CELL_SCROLL, "the vertical cell scroll table" },
		};
		for(const Case& c : cases)
		{
			const std::string name = c.name;
			const Frame a = run(c.items, 0, -1);
			const Frame b = run(c.items, 1, -1);
			check(!a.logged && !b.logged, name + ": control, written in the V blank nothing is logged");
			check(!rows(a.here, b.here, 0, n) && !rows(a.here, b.here, n, HEIGHT),
				name + ": control, the two sets differ above line 105 and below it");
			const Frame split = run(c.items, 0, 1);
			check(rows(split.here, a.here, 0, n), name + ": lines 0 to 104 had the first values");
			// The four together take the program more than one line: from the next one on they are all in.
			const int from = c.items == NBG_ITEMS ? n + 1 : n;
			check(rows(split.here, b.here, from, HEIGHT), name + ": lines " + std::to_string(from) + " to 223 have the values written under the display");
			check(split.apart == split.here && split.again == split.here, name + ": the composing thread and a second composing agree");
			check(split.loaded == split.here, name + ": a state saved after the frame composes it the same");
		}

		// A debugger's write after the frame shows on every line: the dot of a row the program writes twice.
		start(rom(CPU_ROWS, 0, 1));
		scene(CPU_ROWS);
		for(int f = 0; f < 3; f++) runFrame();
		const std::vector<uint8_t> before = composed();
		bus.writeByte(VRAM + 20 * ROW_BYTES, 12);
		bus.beamForget(VRAM + 20 * ROW_BYTES, 1);
		const std::vector<uint8_t> after = composed();
		check(!rows(after, before, 20, 21), "a debugger's write to a row already shown is in the frame");
		check(rows(after, before, 0, 20) && rows(after, before, 21, HEIGHT), "and changes no other line");
	}
	catch(const std::exception& e)
	{
		std::printf("FAIL %s\n", e.what());
		return 1;
	}
	std::printf("%d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}
