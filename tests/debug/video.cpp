/**
 *    Name:         video.cpp
 *    Description:  The debugging core's video viewers (#262) against a list and a setup whose answers come from the
 *                  manuals, not from the emulator: a synthetic boot ROM sets the VDP1 drawing every field and two VDP2
 *                  cell screens with their cycle patterns, and the test writes a command list into VDP1 VRAM.
 *                  - vdp1List: the tables in the walk's order (SKIP, CALL and RETURN followed, ST-013-R3 p. 72), each
 *                    decoded as written, and each table's dots exactly the ones its command must draw (a polygon's
 *                    edges and inside, 7.7; a line's dots end to end; a sprite's character at its size, 7.4), moved
 *                    by the local coordinates (7.3). Its control: a vertex moved by one in VRAM moves the dots.
 *                  - vdp2State: the screens BGON shows with what CHCTLA, PNCN, PLSZ, MPOFN/MPABN/MPCDN and PRINA say
 *                    (ST-058-R2), and the cycle patterns as written; with VRAM-A and VRAM-B not split, A1's and B1's
 *                    registers are ignored (p. 40), which is that check's control.
 *                  - vramMap: the tables, the sprite's character and the screens' pattern names where they were put.
 *                  - Observing changes nothing: the frame hashes and the state of a run that called every viewer at
 *                    every frame equal those of a run that didn't.
 *    Version:      0.2.1
 *    Created:      21-12-2026
 *    Modified:     26-12-2026 (0.2.1: #344, the coefficient table in colour RAM), 26-12-2026 (0.2.0: #322, the tables other registers place), 21-12-2026
 *    Author:       Sebastian Toyos
 */
#include "debug/debugger.h"
#include "debug/video.h"
#include "vdp1/vdp1.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace
{
	using namespace saturn::debug;

	constexpr size_t ROM_BYTES = 0x80000;
	constexpr uint32_t CODE_AT = 0x100;
	constexpr uint32_t RESET_SP = 0x06100000;

	// The registers, cache-through (SCU User's Manual, Figure 1.3, p. 4).
	constexpr uint32_t VDP1_REGS = 0x25D00000;
	constexpr uint32_t VDP2_REGS = 0x25F80000;
	constexpr uint32_t VDP1_VRAM = 0x25C00000;
	constexpr uint32_t VDP2_VRAM = 0x25E00000;
	// VDP1 (ST-013-R3 4.1-4.4, pp. 36-47): TVMR 0 (16 bits a dot, no rotation), FBCR 0 (1-cycle mode), PTMR 2 (a drawing
	// at every frame change), EWDR 0, the erase area (0,0)-(320,224): EWRR's X3 = 320 / 8 at bits 15-9, Y3 = 223.
	constexpr uint32_t TVMR = 0x0, FBCR = 0x2, PTMR = 0x4, EWDR = 0x6, EWLR = 0x8, EWRR = 0xA;
	// VDP2 (ST-058-R2): TVMD (p. 16) DISP with 320 x 224 NTSC; RAMCTL (p. 29) VRAMD and VRBMD, colour RAM mode 0;
	// the cycle patterns from 180010H (p. 39); BGON (p. 48); CHCTLA (p. 60); PNCN0, PNCN1 (p. 77); PLSZ (p. 66);
	// MPOFN, MPABN0, MPCDN0, MPABN1, MPCDN1 (p. 72); PRINA (p. 205).
	constexpr uint32_t TVMD = 0x00, RAMCTL = 0x0E, CYCA0L = 0x10, BGON = 0x20, CHCTLA = 0x28, PNCN0 = 0x30, PNCN1 = 0x32,
		PLSZ = 0x3A, MPOFN = 0x3C, MPABN0 = 0x40, MPCDN0 = 0x42, MPABN1 = 0x44, MPCDN1 = 0x46, PRINA = 0xF8;
	constexpr uint16_t TVMD_DISP = 0x8000;
	constexpr uint16_t RAMCTL_SPLIT = 0x0300;
	// The slots, T0-T3 in L and T4-T7 in U (Table 3.5, p. 40): A0 NBG0's pattern names and characters, B0 NBG1's (256
	// colours read twice, p. 34), A1 and B1 the CPU only where the other bank of the pair reads nothing: a CPU slot in A1
	// takes A0's read at the same timing (the VDP2's rule of #136, which vdp2State reports as a fault).
	// NBG1's pattern names go at T2, not at A0's T0: two pattern name reads of a pair at one timing (A0 with B0, p. 33)
	// lose one (#133), and its characters at T0 and T1, inside Table 3.4's range for names at T2 (p. 34).
	const uint16_t CYCLES[8] = { 0x04FF, 0xFFFF, 0xFFFF, 0xFFEE, 0x551F, 0xFFFF, 0xFFFF, 0xFFFE };
	// NBG0: 16 colours, 8 x 8 cells, a 1-word pattern name; NBG1: 256 colours (N1CHCN 1, bits 13-12), 2-word names.
	constexpr uint16_t CHCTLA_VALUE = 0x1000;
	constexpr uint16_t PNCN0_VALUE = 0x8000, PNCN1_VALUE = 0x0000;
	// Maps: a plane is one page (PLSZ 0); NBG0's planes A-D at maps 1-4, NBG1's at maps 3-6.
	constexpr uint16_t MPABN0_VALUE = 0x0201, MPCDN0_VALUE = 0x0403, MPABN1_VALUE = 0x0403, MPCDN1_VALUE = 0x0605;
	// A page of 64 x 64 cells of 8 x 8, a word a name: 2000H bytes (p. 63); a 2-word name twice that. A plane's address
	// is its map number times that (p. 72, the map offset 0).
	constexpr uint32_t PAGE_1WORD = 0x2000;
	constexpr uint16_t PRINA_VALUE = 0x0503;      // NBG0 3, NBG1 5

	// THE LIST (ST-013-R3 chapter 6). CMDCTRL: JP bits 14-12 (100B skip, 010B call, 011B return; p. 72), Comm bits 3-0
	// (Table 6.1, p. 70). Words +0CH on: XA, YA, XB, YB, XC, YC, XD, YD.
	constexpr uint16_t SPRITE = 0x0, POLYGON = 0x4, LINE = 0x6, USER_CLIP = 0x8, SYSTEM_CLIP = 0x9, LOCAL = 0xA, END = 0x8000;
	constexpr uint16_t JP_SKIP = 0x4000, JP_CALL = 0x2000, JP_RETURN = 0x3000;
	constexpr uint16_t RED = 0x801F, GREEN = 0x83E0, BLUE = 0xFC00, WHITE = 0xFFFF;   // RGB codes (Figure 6.13, p. 92)
	constexpr int LOCAL_X = 10, LOCAL_Y = 20;
	constexpr uint32_t SUB_AT = 0x400;            // the called table
	constexpr uint32_t CHARACTER_AT = 0x1000;     // the sprite's character, 8 x 4 dots of RGB (colour mode 5, p. 89)
	constexpr uint16_t PMOD_RGB_OPAQUE = (5 << 3) | 0x40 | 0x80;   // colour mode 5, SPD and ECD (p. 79): every dot drawn

	struct Table
	{
		uint32_t at;
		uint16_t w[16];
	};

	Table table(uint32_t at, uint16_t ctrl, uint16_t link, uint16_t pmod, uint16_t colr, uint16_t srca, uint16_t size,
		std::vector<int> xy)
	{
		Table t{ at, {} };
		t.w[0] = ctrl; t.w[1] = link; t.w[2] = pmod; t.w[3] = colr; t.w[4] = srca; t.w[5] = size;
		for(size_t i = 0; i < xy.size(); i++) t.w[6 + i] = static_cast<uint16_t>(xy[i] & 0xFFFF);
		return t;
	}

	// The list and, for each table in the walk's order, the dots it must draw on the bank (x, y).
	struct Expected
	{
		uint32_t at;
		const char* command;
		bool skip;
		const char* jump;
		std::set<std::pair<int, int>> dots;
	};

	std::set<std::pair<int, int>> box(int x0, int y0, int x1, int y1)
	{
		std::set<std::pair<int, int>> s;
		for(int y = y0; y <= y1; y++) for(int x = x0; x <= x1; x++) s.insert({ x, y });
		return s;
	}

	std::vector<Table> list(int moveX)
	{
		return {
			table(0x000, SYSTEM_CLIP, 0, 0, 0, 0, 0, { 0, 0, 0, 0, 319, 223 }),
			table(0x020, USER_CLIP, 0, 0, 0, 0, 0, { 0, 0, 0, 0, 319, 223 }),
			table(0x040, LOCAL, 0, 0, 0, 0, 0, { LOCAL_X, LOCAL_Y }),
			table(0x060, POLYGON, 0, 0, RED, 0, 0, { 0 + moveX, 0, 9, 0, 9, 4, 0 + moveX, 4 }),
			table(0x080, JP_SKIP | POLYGON, 0, 0, GREEN, 0, 0, { 100, 100, 120, 100, 120, 120, 100, 120 }),
			table(0x0A0, JP_CALL | POLYGON, SUB_AT / 8, 0, GREEN, 0, 0, { 5, 2, 14, 2, 14, 6, 5, 6 }),
			table(SUB_AT, JP_RETURN | POLYGON, 0, 0, BLUE, 0, 0, { 40, 0, 41, 0, 41, 1, 40, 1 }),
			table(0x0C0, LINE, 0, 0, WHITE, 0, 0, { 0, 10, 9, 10 }),
			table(0x0E0, SPRITE, 0, PMOD_RGB_OPAQUE, 0, CHARACTER_AT / 8, (1 << 8) | 4, { 60, 0 }),
			table(0x100, END, 0, 0, 0, 0, 0, {}),
		};
	}

	std::vector<Expected> expected()
	{
		return {
			{ 0x000, "system clipping", false, "next", {} },
			{ 0x020, "user clipping", false, "next", {} },
			{ 0x040, "local coordinates", false, "next", {} },
			// Each vertex moved by the local coordinates; a polygon draws its edges and inside (7.7).
			{ 0x060, "polygon", false, "next", box(LOCAL_X + 0, LOCAL_Y + 0, LOCAL_X + 9, LOCAL_Y + 4) },
			{ 0x080, "polygon", true, "next", {} },
			{ 0x0A0, "polygon", false, "call", box(LOCAL_X + 5, LOCAL_Y + 2, LOCAL_X + 14, LOCAL_Y + 6) },
			{ SUB_AT, "polygon", false, "return", box(LOCAL_X + 40, LOCAL_Y + 0, LOCAL_X + 41, LOCAL_Y + 1) },
			// RETURN goes back to the table after the call's (p. 72).
			{ 0x0C0, "line", false, "next", box(LOCAL_X + 0, LOCAL_Y + 10, LOCAL_X + 9, LOCAL_Y + 10) },
			// A normal sprite: the character at its size, its upper left at vertex A (7.4).
			{ 0x0E0, "normal sprite", false, "next", box(LOCAL_X + 60, LOCAL_Y + 0, LOCAL_X + 67, LOCAL_Y + 3) },
		};
	}

	// --- the boot ROM: word writes, then a loop ---
	uint16_t movlPc(int n, int disp) { return static_cast<uint16_t>(0xD000 | (n << 8) | (disp & 0xFF)); }
	uint16_t movwStore(int n, int m) { return static_cast<uint16_t>(0x2001 | (n << 8) | (m << 4)); }
	uint16_t bra(int disp) { return static_cast<uint16_t>(0xA000 | (disp & 0xFFF)); }
	const uint16_t NOP = 0x0009;

	void putLong(std::vector<uint8_t>& rom, uint32_t at, uint32_t v)
	{
		for(int i = 0; i < 4; i++) rom[at + static_cast<uint32_t>(i)] = static_cast<uint8_t>(v >> (24 - 8 * i));
	}

	struct Write { uint32_t at; uint16_t value; };

	std::vector<uint8_t> makeRom(bool split, const std::vector<Write>& extra = {})
	{
		std::vector<Write> writes = {
			{ VDP1_REGS + TVMR, 0 }, { VDP1_REGS + FBCR, 0 }, { VDP1_REGS + EWDR, 0 }, { VDP1_REGS + EWLR, 0 },
			{ VDP1_REGS + EWRR, static_cast<uint16_t>((320 / 8) << 9 | 223) }, { VDP1_REGS + PTMR, 2 },
			{ VDP2_REGS + RAMCTL, static_cast<uint16_t>(split ? RAMCTL_SPLIT : 0) }, { VDP2_REGS + CHCTLA, CHCTLA_VALUE },
			{ VDP2_REGS + PNCN0, PNCN0_VALUE }, { VDP2_REGS + PNCN1, PNCN1_VALUE }, { VDP2_REGS + PLSZ, 0 },
			{ VDP2_REGS + MPOFN, 0 }, { VDP2_REGS + MPABN0, MPABN0_VALUE }, { VDP2_REGS + MPCDN0, MPCDN0_VALUE },
			{ VDP2_REGS + MPABN1, MPABN1_VALUE }, { VDP2_REGS + MPCDN1, MPCDN1_VALUE }, { VDP2_REGS + PRINA, PRINA_VALUE },
			{ VDP2_REGS + BGON, 0x0003 }, { VDP2_REGS + TVMD, TVMD_DISP },
		};
		for(int r = 0; r < 8; r++) writes.push_back({ VDP2_REGS + CYCA0L + 2 * static_cast<uint32_t>(r), CYCLES[r] });

		writes.insert(writes.end(), extra.begin(), extra.end());   // written last: they stand
		std::vector<uint8_t> rom(ROM_BYTES, 0);
		putLong(rom, 0, CODE_AT);
		putLong(rom, 4, RESET_SP);
		std::vector<uint16_t> insts;
		std::vector<std::pair<size_t, uint32_t>> loads;   // the instruction's index, its literal
		for(const auto& w : writes)
		{
			loads.push_back({ insts.size(), w.at }); insts.push_back(1);    // MOV.L @(disp,PC),R1
			loads.push_back({ insts.size(), w.value }); insts.push_back(0);   // MOV.L @(disp,PC),R0
			insts.push_back(movwStore(1, 0));                                  // MOV.W R0,@R1
		}
		const size_t loopAt = insts.size();
		insts.push_back(bra(-2));      // BRA to itself: disp = (target - (pc + 4)) / 2
		insts.push_back(NOP);
		(void)loopAt;
		const uint32_t poolAt = (CODE_AT + 2 * static_cast<uint32_t>(insts.size()) + 3) & ~3u;
		for(size_t i = 0; i < loads.size(); i++)
		{
			const uint32_t lit = poolAt + 4 * static_cast<uint32_t>(i);
			putLong(rom, lit, loads[i].second);
			const uint32_t instAt = CODE_AT + 2 * static_cast<uint32_t>(loads[i].first);
			const int reg = insts[loads[i].first];
			insts[loads[i].first] = movlPc(reg, static_cast<int>((lit - ((instAt & ~3u) + 4)) / 4));
		}
		for(size_t i = 0; i < insts.size(); i++)
		{
			const uint32_t at = CODE_AT + 2 * static_cast<uint32_t>(i);
			rom[at] = static_cast<uint8_t>(insts[i] >> 8);
			rom[at + 1] = static_cast<uint8_t>(insts[i]);
		}
		return rom;
	}

	void writeList(int moveX)
	{
		for(const Table& t : list(moveX))
		{
			std::vector<uint8_t> bytes;
			for(uint16_t w : t.w) { bytes.push_back(static_cast<uint8_t>(w >> 8)); bytes.push_back(static_cast<uint8_t>(w)); }
			writeMemory(VDP1_VRAM + t.at, bytes);
		}
		std::vector<uint8_t> character(8 * 4 * 2);
		for(size_t i = 0; i < character.size(); i += 2) { character[i] = 0xFC; character[i + 1] = 0x1F; }   // magenta
		writeMemory(VDP1_VRAM + CHARACTER_AT, character);
	}

	int failures = 0;
	void check(bool ok, const std::string& what)
	{
		std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
		if(!ok) failures++;
	}

	std::string hex(uint32_t v)
	{
		char t[16];
		std::snprintf(t, sizeof(t), "%X", v);
		return t;
	}

	bool load(Session& s, const std::string& work, bool split, const std::vector<Write>& extra = {})
	{
		const std::string path = work + (split ? "/video-rom.bin" : "/video-rom-unsplit.bin");
		const std::vector<uint8_t> rom = makeRom(split, extra);
		std::filesystem::create_directories(work);
		std::ofstream f(path, std::ios::binary);
		f.write(reinterpret_cast<const char*>(rom.data()), static_cast<std::streamsize>(rom.size()));
		f.close();
		if(!f) { std::printf("cannot write %s\n", path.c_str()); return false; }
		LoadOptions opts;
		opts.bios = path;
		s.load(opts);
		return true;
	}

	// The list's checks; `moveX` moves the first polygon's left vertices (the control).
	bool listMatches(int moveX, bool report)
	{
		std::vector<std::vector<uint32_t>> dots;
		const Vdp1List got = vdp1List(&dots);
		const std::vector<Expected> want = expected();
		bool all = true;
		auto expect = [&](bool ok, const std::string& what) { if(report) check(ok, what); all = all && ok; };
		expect(got.tables.size() == want.size(), "vdp1List: " + std::to_string(got.tables.size()) + " tables, " +
			std::to_string(want.size()) + " expected");
		expect(got.ended == "end" && got.end == 0x100, "vdp1List: the walk ends at the draw end table, 100H (" + got.ended + " " + hex(got.end) + ")");
		expect(got.bankWidth == 512 && got.bankHeight == 256 && got.bits == 16, "vdp1List: the bank is 512 x 256, 16 bits (4.1, p. 36)");
		const std::vector<Table> written = list(moveX);
		for(size_t i = 0; i < want.size() && i < got.tables.size(); i++)
		{
			const Vdp1Table& t = got.tables[i];
			const Expected& e = want[i];
			const std::string name = "table " + std::to_string(i) + " at " + hex(e.at) + " (" + e.command + ")";
			expect(t.address == e.at, name + ": address " + hex(t.address));
			expect(std::string(t.command) == e.command && t.skip == e.skip && std::string(t.jump) == e.jump,
				name + ": decoded as " + t.command + (t.skip ? ", skip" : "") + ", jump " + t.jump);
			const auto w = std::find_if(written.begin(), written.end(), [&](const Table& x) { return x.at == e.at; });
			expect(w != written.end() && std::memcmp(w->w, t.words.data(), sizeof(w->w)) == 0, name + ": the words as written");
			std::set<std::pair<int, int>> drawn;
			for(uint32_t d : dots[i]) drawn.insert({ static_cast<int>(d % 512), static_cast<int>(d / 512) });
			const auto& want_ = e.dots;
			expect(drawn == want_ && t.dots == dots[i].size(), name + ": " + std::to_string(drawn.size()) + " dots drawn, " +
				std::to_string(want_.size()) + " expected");
		}
		const Vdp1Table& sprite = got.tables.back();
		expect(sprite.colorMode == 5 && sprite.transparentOff && sprite.endCodeOff && sprite.character == CHARACTER_AT &&
			sprite.characterWidth == 8 && sprite.characterHeight == 4, "the sprite's CMDPMOD, CMDSRCA and CMDSIZE decoded");
		const Vdp1Table& local = got.tables[2];
		expect(local.x[0] == LOCAL_X && local.y[0] == LOCAL_Y, "the local coordinates' vertex A");
		double sum = 0;
		for(const auto& t : got.tables) sum += t.cycles;
		expect(sum > 0 && got.cycles > sum && got.tables[3].start > 0, "the tables' times add up to the list's");
		return all;
	}

	std::vector<std::string> run(Session& s, int frames, bool observe)
	{
		std::vector<std::string> out;
		for(int f = 0; f < frames; f++)
		{
			s.run(1);
			if(observe)
			{
				vdp1List();
				vdp2State();
				vramMap("vdp1-vram");
				vramMap("vdp2-vram");
				vramMap("cram");
				int w = 0, h = 0;
				vdp1Highlight(3, w, h);
			}
			const FrameHash h = frameHash();
			out.push_back(std::to_string(h.frame) + " " + hex(h.picture) + " " + hex(h.state));
		}
		return out;
	}

	bool hasRegion(const std::vector<VramRegion>& map, uint32_t start, uint32_t end, const std::string& what)
	{
		for(const auto& r : map) if(r.start == start && r.end == end && r.what == what) return true;
		return false;
	}
}

int main(int argc, char* argv[])
{
	if(argc < 2)
	{
		std::printf("usage: video <workdir>\n");
		return 1;
	}
	const std::string work = argv[1];
	constexpr int FRAMES = 6;

	Session s;
	if(!load(s, work, true)) return 1;
	writeList(0);
	s.run(3);

	// ---- VDP1 ----
	listMatches(0, true);
	writeList(1);
	check(!listMatches(1, false), "control: the first polygon's left vertices moved by one fail the same checks");
	writeList(0);
	int w = 0, h = 0;
	const std::vector<uint8_t> png = vdp1Highlight(3, w, h);
	const Screenshot shot = screenshot();
	check(png.size() > 8 && std::memcmp(png.data(), "\x89PNG", 4) == 0 && w == 320 && h == 224 && png != shot.png,
		"vdp1Highlight: a 320 x 224 PNG, not the plain frame");
	bool threw = false;
	try { vdp1Highlight(99, w, h); } catch(const DebugError&) { threw = true; }
	check(threw, "vdp1Highlight refuses a table the list doesn't have");

	// ---- VDP2 ----
	const Vdp2State v = vdp2State();
	check(!v.displayOff && v.screens.size() == 2 && v.screens[0].name == "nbg0" && v.screens[1].name == "nbg1",
		"vdp2State: BGON's nbg0 and nbg1");
	if(v.screens.size() == 2)
	{
		const Vdp2Screen& n0 = v.screens[0];
		const Vdp2Screen& n1 = v.screens[1];
		check(n0.colors == 16 && n0.cellDots == 8 && n0.nameWords == 1 && !n0.bitmap && n0.priority == 3,
			"nbg0: 16 colours, 8 x 8 cells, 1-word names, priority 3");
		check(n1.colors == 256 && n1.cellDots == 8 && n1.nameWords == 2 && n1.priority == 5,
			"nbg1: 256 colours, 8 x 8 cells, 2-word names, priority 5");
		const std::vector<uint32_t> planes0 = { 1 * PAGE_1WORD, 2 * PAGE_1WORD, 3 * PAGE_1WORD, 4 * PAGE_1WORD };
		const std::vector<uint32_t> planes1 = { 3 * 2 * PAGE_1WORD, 4 * 2 * PAGE_1WORD, 5 * 2 * PAGE_1WORD, 6 * 2 * PAGE_1WORD };
		check(n0.planeAddresses == planes0 && n0.planeBytes == PAGE_1WORD, "nbg0: planes A-D at maps 1-4, 2000H each");
		check(n1.planeAddresses == planes1 && n1.planeBytes == 2 * PAGE_1WORD, "nbg1: planes A-D at maps 3-6, 4000H each");
	}
	bool asWritten = v.cycles.splitA && v.cycles.splitB && v.cycles.timings == 8;
	for(int b = 0; b < 4; b++)
		for(int k = 0; k < 8; k++)
		{
			const int value = (CYCLES[2 * b + k / 4] >> ((3 - k % 4) * 4)) & 0xF;
			asWritten = asWritten && v.cycles.value[b][k] == value && v.cycles.obeyed[b][k] == value;
		}
	for(int r = 0; r < 8; r++) asWritten = asWritten && v.cycles.registers[r] == CYCLES[r];
	check(asWritten, "vdp2State: every bank's slots as the cycle pattern registers hold them");
	check(std::string(cycleName(0)) == "nbg0 pattern name" && std::string(cycleName(5)) == "nbg1 character" &&
		std::string(cycleName(0xE)) == "cpu" && std::string(cycleName(0xF)) == "none", "cycleName: Table 3.5's names");

	// ---- VRAM ----
	const auto vdp1Map = vramMap("vdp1-vram");
	check(hasRegion(vdp1Map, 0x060, 0x080, "vdp1 table 3 polygon") && hasRegion(vdp1Map, SUB_AT, SUB_AT + 0x20, "vdp1 table 6 polygon") &&
		hasRegion(vdp1Map, CHARACTER_AT, CHARACTER_AT + 64, "vdp1 table 8 character") && hasRegion(vdp1Map, 0x100, 0x120, "vdp1 draw end"),
		"vramMap vdp1-vram: the tables, the sprite's 64-byte character and the draw end");
	const auto vdp2Map = vramMap("vdp2-vram");
	check(hasRegion(vdp2Map, 1 * PAGE_1WORD, 2 * PAGE_1WORD, "nbg0 pattern names") &&
		hasRegion(vdp2Map, 6 * 2 * PAGE_1WORD, 7 * 2 * PAGE_1WORD, "nbg1 pattern names") &&
		hasRegion(vdp2Map, 0, 32, "nbg0 characters") && hasRegion(vdp2Map, 0, 64, "nbg1 characters"),
		"vramMap vdp2-vram: each plane's pattern names; the zero names' character 0, 32 and 64 bytes");
	// ---- #322: the tables other registers place (ST-058-R2), set up here: LSTA0 and VCSTA (ch. 5; the address is
	// the register pair's bits 18-1 as VRAM words), RPTA and KTAOF (ch. 6), SPCTL and CRAOFB (ch. 9, 10) ----
	// NBG0: line scroll X and Y every line at 58000H (8 bytes a line, 224 lines) and vertical cell scroll at 50000H
	// (a long a column: 40 and the partly shown one). RBG0, parameter A: its table at 30000H (60H bytes);
	// coefficients of 2 words from KTAOF 1 (10000H entries of 4 bytes: 40000H), KAst 0, delta KAst 1.0, delta KAx 0:
	// an entry a line.
	const std::vector<Write> tableRegs = {
		{ VDP2_REGS + 0x9A, 0x0007 }, { VDP2_REGS + 0x9C, 0x0002 }, { VDP2_REGS + 0x9E, 0x8000 },
		{ VDP2_REGS + 0xA0, 0x0002 }, { VDP2_REGS + 0xA2, 0xC000 }, { VDP2_REGS + 0xB0, 0 }, { VDP2_REGS + 0xB4, 0x0001 },
		{ VDP2_REGS + 0xB6, 0x0001 }, { VDP2_REGS + 0xBC, 0x0001 }, { VDP2_REGS + 0xBE, 0x8000 }, { VDP2_REGS + BGON, 0x0013 } };
	// The map of a machine booted with `changed` over tableRegs.
	auto tablesWith = [&](const std::vector<Write>& changed, const std::string& memory = "vdp2-vram") {
		std::vector<Write> regs = tableRegs;
		regs.insert(regs.end(), changed.begin(), changed.end());
		Session t;
		if(!load(t, work, true, regs)) return std::vector<VramRegion>();
		t.run(3);
		auto longAt = [](uint32_t at, uint32_t v) { writeMemory(VDP2_VRAM + at, { static_cast<uint8_t>(v >> 24),
			static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v) }); };
		longAt(0x30000 + 0x54, 0);
		longAt(0x30000 + 0x58, 0x00010000);
		longAt(0x30000 + 0x5C, 0);
		return vramMap(memory);
	};
	auto tables = tablesWith({});
	check(hasRegion(tables, 0x58000, 0x58000 + 224 * 8, "nbg0 line scroll table"), "vramMap: nbg0's line scroll table, 8 bytes a line");
	check(hasRegion(tables, 0x50000, 0x50000 + 41 * 4, "nbg0 vertical cell scroll table"), "vramMap: the vertical cell scroll table, a long a column");
	check(hasRegion(tables, 0x30000, 0x30060, "rbg0 rotation parameter table A"), "vramMap: the rotation parameter table");
	check(hasRegion(tables, 0x40000, 0x40000 + 224 * 4, "rbg0 coefficient table A"), "vramMap: the coefficient table, an entry a line");
	// Controls: each start register moved by one unit moves its region, and the line interval shortens the table.
	tables = tablesWith({ { VDP2_REGS + 0xA2, 0xC002 }, { VDP2_REGS + 0x9E, 0x8002 } });
	check(hasRegion(tables, 0x58004, 0x58004 + 224 * 8, "nbg0 line scroll table") &&
		hasRegion(tables, 0x50004, 0x50004 + 41 * 4, "nbg0 vertical cell scroll table"),
		"control: LSTA0 and VCSTA moved by one unit move their tables 4 bytes");
	tables = tablesWith({ { VDP2_REGS + 0x9A, 0x0017 }, { VDP2_REGS + 0xB6, 0x0002 }, { VDP2_REGS + 0xBE, 0x8002 } });
	check(hasRegion(tables, 0x58000, 0x58000 + 112 * 8, "nbg0 line scroll table"), "control: a line interval of 2 halves the table");
	check(hasRegion(tables, 0x30004, 0x30064, "rbg0 rotation parameter table A"), "control: RPTA moved by one unit moves it 4 bytes");
	// (the table moved by 4 bytes reads its delta KAst as KAst: the entries' start is KTAOF's 80000H, which wraps to 0)
	check(std::any_of(tables.begin(), tables.end(), [](const VramRegion& r) { return r.what == "rbg0 coefficient table A" && r.start < 0x10000; }),
		"control: KTAOF moved by one moves the coefficient table");
	tables = tablesWith({ { VDP2_REGS + 0x9A, 0 }, { VDP2_REGS + 0xB4, 0 }, { VDP2_REGS + BGON, 0x0003 } });
	check(std::none_of(tables.begin(), tables.end(), [](const VramRegion& r) { return r.what.find("table") != std::string::npos; }),
		"control: the registers off, no table is listed");
	// #344: with RAMCTL's CRKTE (bit 15; colour RAM mode 1) the table is in colour RAM's latter half (6.4, p.163):
	// KTAOF places nothing there, so the 224 entries of 4 bytes from KAst 0 are 800H-B80H.
	tables = tablesWith({ { VDP2_REGS + 0x0E, 0x9000 } }, "cram");
	check(hasRegion(tables, 0x800, 0x800 + 224 * 4, "rbg0 coefficient table A"), "vramMap cram: the coefficient table with CRKTE");
	tables = tablesWith({ { VDP2_REGS + 0x0E, 0x9000 } });
	check(std::none_of(tables.begin(), tables.end(), [](const VramRegion& r) { return r.what.find("coefficient table") != std::string::npos; }),
		"vramMap vdp2-vram: no coefficient table with CRKTE");
	// The sprites' colour RAM: table 3's polygon drawn with the palette word 0123H, type 0 (11 bits of colour code),
	// SPCAOS 2 (+200H): entry 323H, at 646H in colour RAM mode 0.
	auto spriteEntry = [&](uint16_t craofb, uint32_t at) {
		Session t;
		if(!load(t, work, true, { { VDP2_REGS + 0xE0, 0 }, { VDP2_REGS + 0xE6, craofb } })) return false;
		writeList(0);
		writeMemory(VDP1_VRAM + 0x060 + 6, { 0x01, 0x23 });
		t.run(3);
		return hasRegion(vramMap("cram"), at, at + 2, "sprite colours");
	};
	check(spriteEntry(0x0020, 0x646), "vramMap cram: the sprite's palette dot through CRAOFB");
	check(spriteEntry(0x0000, 0x246), "control: SPCAOS 0 moves it to 246H");
	threw = false;
	try { vramMap("sound-ram"); } catch(const DebugError&) { threw = true; }
	check(threw, "vramMap refuses a memory it has no readers for");

	// ---- the cycle patterns' control: VRAM-A and VRAM-B not split ----
	Session unsplit;
	if(!load(unsplit, work, false)) return 1;
	unsplit.run(3);
	const Vdp2State u = vdp2State();
	bool ignored = !u.cycles.splitA && !u.cycles.splitB;
	for(int k = 0; k < 8; k++)
	{
		ignored = ignored && u.cycles.obeyed[1][k] == 0xF && u.cycles.obeyed[3][k] == 0xF;
		ignored = ignored && u.cycles.value[1][k] == ((CYCLES[2 + k / 4] >> ((3 - k % 4) * 4)) & 0xF);
	}
	check(ignored, "control: VRAM not split, A1's and B1's registers are held and ignored (p. 40)");

	// ---- observing changes nothing ----
	Session plain;
	if(!load(plain, work, true)) return 1;
	writeList(0);
	const auto plainRun = run(plain, FRAMES, false);
	const auto plainState = plain.saveState();
	Session observed;
	if(!load(observed, work, true)) return 1;
	writeList(0);
	const auto observedRun = run(observed, FRAMES, true);
	check(observedRun == plainRun && observed.saveState() == plainState,
		"a run that called every viewer at every frame is the run that didn't: frame hashes and state");
	Session control;
	if(!load(control, work, true)) return 1;
	writeList(1);
	check(run(control, FRAMES, false) != plainRun, "control: a list moved by one dot gives other frame hashes");

	// ---- the viewer's switches (#92) ----
	// Sprites in front of the planes, their RGB dots read as colours (SPCTL bit 5 and PRISA, ST-058-R2 ch. 9).
	Session layered;
	if(!load(layered, work, true, { { VDP2_REGS + 0xE0, 0x0020 }, { VDP2_REGS + 0xF0, 0x0707 } })) return 1;
	writeList(0);
	writeMemory(VDP1_VRAM + 0x60 + 4, { 0x01, 0x00 });   // the first polygon meshed (CMDPMOD bit 8, p. 79)
	layered.run(3);
	{
		const Screenshot sprites = screenshot();
		check(sprites.png != shot.png, "control: the sprite layer is on the screen");
		const auto before = frameHash();
		std::vector<uint8_t> wire, all, none;
		withVdp1Off(saturn::Vdp1::VIEW_NO_TEXTURE, [&] { wire = screenshot().png; });
		withVdp1Off(saturn::Vdp1::VIEW_NO_GOURAUD | saturn::Vdp1::VIEW_NO_MESH | saturn::Vdp1::VIEW_NO_HALF, [&] { all = screenshot().png; });
		withVdp1Off(0, [&] { none = screenshot().png; });
		check(wire != sprites.png, "the wireframe is another picture than the frame's");
		check(all != sprites.png, "without Gouraud, mesh and half transparency it is another picture too");
		check(none == sprites.png, "control: with nothing off the picture is the frame's");
		const auto after = frameHash();
		check(after.state == before.state && after.picture == before.picture && screenshot().png == sprites.png,
			"the switches change nothing in the machine");
	}

	std::printf(failures ? "FAILED: %d\n" : "all passed\n", failures);
	return failures ? 1 : 0;
}
