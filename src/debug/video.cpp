/**
 *    Name:         video.cpp
 *    Description:  The debugging core's video viewers of debug/video.h (#262) over the machine of machine/machine.h.
 *    Version:      0.2.1
 *    Created:      21-12-2026
 *    Modified:     26-12-2026 (0.2.1: #344, the coefficient table in colour RAM; 0.2.0: #322, the scroll and rotation tables and the sprites' colours), 21-12-2026 (0.1.1: NxCHCN's reserved codes map nothing)
 *    Author:       Sebastian Toyos
 */
#include "debug/video.h"
#include "system_bus/write_record.h"
#include "debug/debugger.h"

#include "machine/machine.h"
#include "machine/png.h"
#include "vdp1/vdp1.h"
#include "vdp2/vdp2.h"

#include <cstddef>
#include <algorithm>
#include <map>
#include <memory>
#include <utility>

namespace saturn
{
namespace debug
{
	namespace
	{
		using namespace saturn::machine;

		// VDP1 VRAM: 512 KB (ST-013-R3 2.1, the address map); VDP2 VRAM: 512 KB (ST-058-R2 p. 18); colour RAM: 4 KB
		// (p. 42). The VDP2 wraps its reads in them (vdp2.cpp's & 0x7FFFF and & 0xFFF).
		constexpr uint32_t VDP1_VRAM_BYTES = 0x80000;
		constexpr uint32_t VDP2_VRAM_BYTES = 0x80000;
		constexpr uint32_t CRAM_BYTES = 0x1000;
		// A command table: 20H bytes apart, 1EH read (ST-013-R3 5.4, p. 66; 3.1).
		constexpr uint32_t TABLE_BYTES = 0x20;
		constexpr int TABLE_WORDS = 16;
		// CMDCTRL (6.1, p. 70): END, JP (SKIP and the jump), ZP, Dir, Comm.
		constexpr uint16_t CTRL_END = 0x8000;
		constexpr uint16_t CTRL_SKIP = 0x4000;
		constexpr int CTRL_JUMP_SHIFT = 12, CTRL_JUMP_MASK = 0x3;
		constexpr int CTRL_ZP_SHIFT = 8, CTRL_ZP_MASK = 0xF;
		constexpr int CTRL_DIR_SHIFT = 4, CTRL_DIR_MASK = 0x3;
		constexpr uint16_t CTRL_COMM = 0x000F;
		// Table 6.1 (p. 70), with the codes the walk draws as their neighbours (vdp1.cpp's _drawCommands: 3 as 2, 7 as 5,
		// B as 8); C to F are invalid and end the list.
		const char* const COMMAND_NAMES[16] = { "normal sprite", "scaled sprite", "distorted sprite", "distorted sprite",
			"polygon", "polyline", "line", "polyline", "user clipping", "system clipping", "local coordinates",
			"user clipping", "invalid", "invalid", "invalid", "invalid" };
		constexpr int COMM_SPRITE_LAST = 0x3;       // 0-3 read a character pattern (Table 6.1's textured draw commands)
		constexpr int COMM_DRAW_LAST = 0x7;         // 0-7 draw; 8-B set registers
		// Jump Mode (p. 72): JP's bits 13-12.
		const char* const JUMP_NAMES[4] = { "next", "assign", "call", "return" };
		// CMDPMOD (6.3, p. 79).
		constexpr uint16_t PMOD_MSB_ON = 0x8000, PMOD_HSS = 0x1000, PMOD_PCLP = 0x0800, PMOD_MESH = 0x0100,
			PMOD_ECD = 0x0080, PMOD_SPD = 0x0040, PMOD_GOURAUD = 0x0004;
		constexpr int PMOD_CLIP_SHIFT = 9, PMOD_CLIP_MASK = 0x3;
		constexpr int PMOD_MODE_SHIFT = 3, PMOD_MODE_MASK = 0x7;
		constexpr int PMOD_CC_MASK = 0x7;
		// The colour modes (p. 89): 0 a 16-colour bank and 1 a lookup table, 4 bits a dot; 2, 3 and 4 a 64-, 128- and
		// 256-colour bank, 8 bits a dot; 5 RGB, 16 bits a dot. 6 and 7 are not modes.
		const int MODE_DOT_BITS[8] = { 4, 4, 8, 8, 8, 16, 0, 0 };
		constexpr int MODE_LOOKUP = 1;
		constexpr uint32_t LOOKUP_TABLE_BYTES = 0x20;   // 16 words (5.2, p. 62)
		constexpr uint32_t GOURAUD_TABLE_BYTES = 0x08;  // 4 words (5.3, p. 64)
		// CMDSIZE (6.6, p. 104): bits 13-8 the width / 8, bits 7-0 the height.
		constexpr int SIZE_X_SHIFT = 8, SIZE_X_MASK = 0x3F, SIZE_X_UNIT = 8, SIZE_Y_MASK = 0xFF;
		// The VDP1's registers the walk leaves (vdp1.h): EDSR's CEF, COPR.
		constexpr uint32_t EDSR = 0x10, COPR = 0x14;
		constexpr uint16_t EDSR_CEF = 0x2;
		// The address fields are the byte address / 8 (CMDLINK, CMDSRCA, CMDCOLR's lookup table, CMDGRDA).
		constexpr uint32_t ADDRESS_UNIT = 8;
		// The tint of vdp1Highlight: the table's dots in magenta, the rest of the frame at a quarter.
		constexpr uint8_t TINT_R = 255, TINT_G = 0, TINT_B = 255;
		constexpr int DIM_SHIFT = 2;

		void requireVideo(const char* what)
		{
			if(!cpu || !cpuSlave || !vdp1 || !vdp2) throw DebugError("no machine: load first");
			if(frameIsHeld())
				throw DebugError(std::string("a stop holds the frame where it stands: ") + what + " is read between two frames, and run 1 ends it");
		}

		uint16_t word(const std::vector<uint8_t>& memory, uint32_t at, uint32_t size)
		{
			return static_cast<uint16_t>((memory[at % size] << 8) | memory[(at + 1) % size]);
		}

		// The machine saved and put back around what the viewers make the chips do (redraw, decode): a run that looks is
		// the run that doesn't. The chips' members a state doesn't keep are put back from copies.
		class PutBack
		{
		public:
			PutBack() : state_(saveState()), vdp1_(*vdp1), vdp2_(*vdp2) {}
			~PutBack()
			{
				vdp1->dotRecord = nullptr;
				loadState(state_);
				*vdp1 = vdp1_;
				*vdp2 = vdp2_;
			}
			PutBack(const PutBack&) = delete;
			PutBack& operator=(const PutBack&) = delete;
		private:
			std::vector<uint8_t> state_;
			Vdp1 vdp1_;
			Vdp2 vdp2_;
		};

		double clocks(int64_t units) { return static_cast<double>(units) / static_cast<double>(VDP1_COST_UNIT); }
	}

	Vdp1List vdp1List(std::vector<std::vector<uint32_t>>* dots)
	{
		requireVideo("the VDP1's list");
		Vdp1List out;
		Vdp1::DotRecord record;
		uint16_t edsr = 0, copr = 0;
		{
			PutBack putBack;
			// A drawing's start (vdp1.cpp's plot and trigger): the bank's geometry and the colour RAM mode, the erase the
			// start makes, and the walk from the list's top, here untimed: the whole list at once (a rig's _plotWhole).
			vdp1->_configureGeometry();
			vdp1->_cramMode = vdp1->_readModeCram();
			vdp1->workerMode = false;
			vdp1->_activeDraw = false;
			vdp1->_erase();
			vdp1->dotRecord = &record;
			vdp1->_drawCommands();
			vdp1->dotRecord = nullptr;
			out.bankWidth = static_cast<int>(vdp1->_fbWidth);
			out.bankHeight = static_cast<int>(vdp1->_fbHeight);
			out.bits = vdp1->_fbBpp == 1 ? 8 : 16;
			out.doubleInterlace = vdp1->_interlaced == 2;
			edsr = vdp1->_reg(EDSR);
			copr = vdp1->_reg(COPR);
		}

		const std::vector<uint8_t>& vram = bus.vdp1Vram;
		int64_t at = 0;
		size_t from = 0;
		for(size_t i = 0; i < record.tables.size(); i++)
		{
			Vdp1Table t;
			t.index = static_cast<int>(i);
			t.address = record.tables[i];
			for(int w = 0; w < TABLE_WORDS; w++) t.words[w] = word(vram, t.address + 2 * w, VDP1_VRAM_BYTES);
			const uint16_t ctrl = t.words[0];
			t.skip = (ctrl & CTRL_SKIP) != 0;
			t.jump = JUMP_NAMES[(ctrl >> CTRL_JUMP_SHIFT) & CTRL_JUMP_MASK];
			t.command = COMMAND_NAMES[ctrl & CTRL_COMM];
			t.zoomPoint = (ctrl >> CTRL_ZP_SHIFT) & CTRL_ZP_MASK;
			t.direction = (ctrl >> CTRL_DIR_SHIFT) & CTRL_DIR_MASK;
			t.link = static_cast<uint32_t>(t.words[1]) * ADDRESS_UNIT;
			const uint16_t pmod = t.words[2];
			t.msbOn = (pmod & PMOD_MSB_ON) != 0;
			t.highSpeedShrink = (pmod & PMOD_HSS) != 0;
			t.preClippingOff = (pmod & PMOD_PCLP) != 0;
			t.userClipping = (pmod >> PMOD_CLIP_SHIFT) & PMOD_CLIP_MASK;
			t.mesh = (pmod & PMOD_MESH) != 0;
			t.endCodeOff = (pmod & PMOD_ECD) != 0;
			t.transparentOff = (pmod & PMOD_SPD) != 0;
			t.colorMode = (pmod >> PMOD_MODE_SHIFT) & PMOD_MODE_MASK;
			t.colorCalculation = pmod & PMOD_CC_MASK;
			t.color = t.words[3];
			t.character = static_cast<uint32_t>(t.words[4]) * ADDRESS_UNIT;
			t.characterWidth = ((t.words[5] >> SIZE_X_SHIFT) & SIZE_X_MASK) * SIZE_X_UNIT;
			t.characterHeight = t.words[5] & SIZE_Y_MASK;
			// The vertices as the walk takes them: _readCommand's (13 bits, the sign at bit 12).
			const Vdp1::Command c = vdp1->_readCommand(t.address);
			t.x = { c.xa, c.xb, c.xc, c.xd };
			t.y = { c.already, c.yb, c.yc, c.yd };
			t.gouraud = static_cast<uint32_t>(t.words[14]) * ADDRESS_UNIT;
			t.start = clocks(at);
			const int64_t spent = VDP1_TABLE_COST + record.costs[i];
			t.cycles = clocks(spent);
			at += spent;

			const size_t to = record.ends[i];
			t.dots = to - from;
			for(size_t k = from; k < to; k++)
			{
				const int x = static_cast<int>(record.dots[k] % static_cast<uint32_t>(out.bankWidth));
				const int y = static_cast<int>(record.dots[k] / static_cast<uint32_t>(out.bankWidth));
				if(t.left < 0 || x < t.left) t.left = x;
				if(t.right < 0 || x > t.right) t.right = x;
				if(t.top < 0 || y < t.top) t.top = y;
				if(t.bottom < 0 || y > t.bottom) t.bottom = y;
			}
			if(dots) dots->emplace_back(record.dots.begin() + static_cast<std::ptrdiff_t>(from), record.dots.begin() + static_cast<std::ptrdiff_t>(to));
			from = to;
			out.tables.push_back(t);
		}

		// How the walk ended (vdp1.cpp's untimed _drawCommands): CEF at 1 and COPR at the draw end table when it fetched
		// one (4.6, p. 53); an invalid command is the last table walked, CEF left at 0; else its 4000 tables ran out.
		if(edsr & EDSR_CEF)
		{
			out.ended = "end";
			out.end = static_cast<uint32_t>(copr) * ADDRESS_UNIT;
			at += VDP1_TABLE_COST;
		}
		else if(!out.tables.empty() && std::string(out.tables.back().command) == "invalid") out.ended = "invalid";
		else out.ended = "limit";
		out.cycles = clocks(at);
		return out;
	}

	void withVdp1Off(unsigned off, const std::function<void()>& compose)
	{
		if(!off) { compose(); return; }
		requireVideo("the VDP1 without its textures");
		PutBack putBack;
		vdp1->_configureGeometry();
		vdp1->_cramMode = vdp1->_readModeCram();
		vdp1->workerMode = false;
		vdp1->_activeDraw = false;
		vdp1->_erase();
		vdp1->viewOff = off;
		vdp1->_drawCommands();
		vdp1->_fbDisplay.assign(bus.vdp1Fb.begin(), bus.vdp1Fb.end());
		compose();
	}

	std::vector<uint8_t> vdp1Highlight(int index, int& width, int& height)
	{
		requireVideo("a VDP1 table's dots");
		std::vector<std::vector<uint32_t>> dots;
		const Vdp1List list = vdp1List(&dots);
		if(index < 0 || static_cast<size_t>(index) >= dots.size())
			throw DebugError("the list has " + std::to_string(dots.size()) + " tables: no table " + std::to_string(index));

		std::vector<uint8_t> rgba;
		bool displayOff = false;
		std::string error;
		{
			PutBack putBack;
			if(!composeFrame(displayOff, error)) throw DebugError("VDP1 compose: " + error);
			width = vdp2->width;
			height = vdp2->height;
			rgba = vdp2->fb;
		}
		for(size_t i = 0; i + 3 < rgba.size(); i += 4)
		{
			rgba[i] = static_cast<uint8_t>(rgba[i] >> DIM_SHIFT);
			rgba[i + 1] = static_cast<uint8_t>(rgba[i + 1] >> DIM_SHIFT);
			rgba[i + 2] = static_cast<uint8_t>(rgba[i + 2] >> DIM_SHIFT);
		}
		for(uint32_t d : dots[static_cast<size_t>(index)])
		{
			const int x = static_cast<int>(d % static_cast<uint32_t>(list.bankWidth));
			const int y = static_cast<int>(d / static_cast<uint32_t>(list.bankWidth));
			if(x >= width || y >= height) continue;
			const size_t o = (static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)) * 4;
			rgba[o] = TINT_R; rgba[o + 1] = TINT_G; rgba[o + 2] = TINT_B;
		}
		return encodePng(width, height, rgba);
	}

	// ============================================================================
	//   VDP2
	// ============================================================================
	namespace
	{
		// Table 3.5 (p. 40): the access commands, 0-F.
		const char* const CYCLE_NAMES[16] = { "nbg0 pattern name", "nbg1 pattern name", "nbg2 pattern name",
			"nbg3 pattern name", "nbg0 character", "nbg1 character", "nbg2 character", "nbg3 character", "not allowed",
			"not allowed", "not allowed", "not allowed", "nbg0 vertical cell scroll", "nbg1 vertical cell scroll", "cpu",
			"none" };
		// RAMCTL (p. 29): VRAMD, VRBMD; the cycle pattern registers from 180010H, L then U for A0, A1, B0, B1 (p. 39).
		constexpr uint32_t REG_RAMCTL = 0x0E, REG_CYCA0L = 0x10;
		constexpr uint16_t RAMCTL_VRAMD = 0x100, RAMCTL_VRBMD = 0x200;
		constexpr int CYCLE_REGISTERS = 8, CYCLE_FIELDS = 4, CYCLE_FIELD_BITS = 4, CYCLE_FIELD_MASK = 0xF;
		// LNCLEN (1800E8H, p. 172): a screen's line colour bit, LCEN of NBG0-RBG0 and the sprite's.
		constexpr uint32_t REG_LNCLEN = 0xE8;
		constexpr uint32_t REG_RPTAU = 0xBC, REG_RPTAL = 0xBE, ROTATION_TABLE_BYTES = 0x60;
		constexpr uint16_t LNCLEN_SCREENS = 0x3F;
		// A character pattern's bits a dot by NxCHCN (p. 60), and the colours they name.
		const int COLORS[5] = { 16, 256, 2048, 32768, 16770000 };
		const int DOT_BITS[5] = { 4, 8, 16, 16, 32 };
		// NxCHCN's codes 5-7 are reserved (p. 60): a register a program set to one maps nothing rather than reading
		// past the table.
		int dotBits(int colornumber) { return colornumber >= 0 && colornumber < 5 ? DOT_BITS[colornumber] : 0; }
		constexpr int CELL_DOTS = 8;
		// A page: 64 x 64 cells of 8 x 8 dots, or 32 x 32 of 16 x 16 (p. 63); a plane's bytes are its pages' names.
		constexpr uint32_t PAGE_BYTES_1WORD_8 = 0x2000, PAGE_BYTES_1WORD_16 = 0x800;
		// A line of the back screen's and the line colour screen's tables: one word (pp. 173-175).
		constexpr uint32_t LINE_ENTRY_BYTES = 2;
		// TVMD's DISP, bit 15 (p. 16).
		constexpr uint16_t TVMD_DISP = 0x8000;

		uint16_t reg2(uint32_t o) { return word(bus.vdp2Regs, o, static_cast<uint32_t>(bus.vdp2Regs.size())); }

		Vdp2Screen screenOf(const Vdp2::LayerConfig& l, bool drawn)
		{
			Vdp2Screen s;
			s.name = l.name;
			s.drawn = drawn;
			s.bitmap = l.bitmap;
			s.cellDots = CELL_DOTS * (l.patternwh ? l.patternwh : 1);
			s.colors = (l.colornumber >= 0 && l.colornumber < 5) ? COLORS[l.colornumber] : 0;
			s.priority = l.priority;
			s.colorCalculation = l.ccEnable;
			// _alphaOfRatio: the top image's share in 32nds, 31 - the ratio, when the screen's calculation is on.
			s.ratio = l.ccEnable ? VDP2_CC_RATIO_MAX - (l.alpha & VDP2_CC_RATIO_MAX) : 0;
			s.colorRamOffset = l.offsetCram;
			s.transparentCode = l.transparency;
			s.scrollX = l.scrollX;
			s.scrollY = l.scrollY;
			s.zoomX = l.coordincx;
			s.zoomY = l.coordincy;
			s.lineScroll = l.lineScroll != 0;
			s.verticalCellScroll = l.vcsc;
			s.lineColor = l.lncEnable;
			s.shadow = l.sdEnable;
			s.mosaicX = l.mosaicX;
			s.mosaicY = l.mosaicY;
			s.colorOffset = l.offsetColor;
			if(l.bitmap)
			{
				s.bitmapWidth = l.cellw;
				s.bitmapHeight = l.cellh;
				s.bitmapAddress = l.charBase;
				return s;
			}
			s.nameWords = l.patterndatasize;
			s.planeWidth = l.planew;
			s.planeHeight = l.planeh;
			s.planeAddresses = l.planetbl;
			s.planes = static_cast<int>(l.planetbl.size());
			// _calcPlaneAddr's unit: a plane's pages times a page's names.
			const uint32_t page = (l.patternwh == 1 ? PAGE_BYTES_1WORD_8 : PAGE_BYTES_1WORD_16) * static_cast<uint32_t>(l.patterndatasize);
			s.planeBytes = page * static_cast<uint32_t>(l.planew * l.planeh);
			return s;
		}

		// The configuration the VDP2 composes the frame with, and the screens it leaves out, decoded with the machine
		// put back after.
		struct Decoded
		{
			std::unique_ptr<Vdp2::Vdp2Config> cfg;
			Vdp2::PatternsCycle cycle;
		};
		Decoded decodeVdp2()
		{
			Decoded d;
			PutBack putBack;
			d.cfg.reset(vdp2->configFromRegisters());
			d.cycle = vdp2->_readPatternsCycle();
			return d;
		}
	}

	const char* cycleName(int value) { return CYCLE_NAMES[value & CYCLE_FIELD_MASK]; }

	Vdp2State vdp2State()
	{
		requireVideo("the VDP2's screens");
		const Decoded d = decodeVdp2();
		Vdp2State out;
		out.displayOff = d.cfg->displayOff;
		out.back = d.cfg->bs.color;
		for(const auto& l : d.cfg->layers) out.screens.push_back(screenOf(l, true));
		for(const auto& l : d.cfg->leftOut) out.screens.push_back(screenOf(l, false));
		// BGON's order (configFromRegisters adds them so), the screens left out back in their places.
		const auto rank = [](const std::string& n) {
			static const char* const ORDER[] = { "rbg1", "nbg0", "nbg1", "nbg2", "nbg3", "rbg0" };
			for(int i = 0; i < 6; i++) if(n == ORDER[i]) return i;
			return 6;
		};
		std::stable_sort(out.screens.begin(), out.screens.end(),
			[&](const Vdp2Screen& a, const Vdp2Screen& b) { return rank(a.name) < rank(b.name); });

		Vdp2Cycles& c = out.cycles;
		c.ramctl = reg2(REG_RAMCTL);
		c.splitA = (c.ramctl & RAMCTL_VRAMD) != 0;
		c.splitB = (c.ramctl & RAMCTL_VRBMD) != 0;
		c.timings = d.cycle.timings;
		for(int r = 0; r < CYCLE_REGISTERS; r++) c.registers[static_cast<size_t>(r)] = reg2(REG_CYCA0L + 2 * static_cast<uint32_t>(r));
		for(int b = 0; b < 4; b++)
			for(int k = 0; k < 8; k++)
			{
				// T0-T3 in the L register's nibbles from the top, T4-T7 in the U's (p. 39).
				const uint16_t r = c.registers[static_cast<size_t>(2 * b + k / CYCLE_FIELDS)];
				const int shift = (CYCLE_FIELDS - 1 - k % CYCLE_FIELDS) * CYCLE_FIELD_BITS;
				c.value[static_cast<size_t>(b)][static_cast<size_t>(k)] = (r >> shift) & CYCLE_FIELD_MASK;
				c.obeyed[static_cast<size_t>(b)][static_cast<size_t>(k)] = d.cycle.cmd[static_cast<size_t>(b)][static_cast<size_t>(k)];
			}
		for(const auto& f : d.cfg->cycleFaults) c.faults.push_back(f.screen + " " + f.read + " " + f.detail);
		return out;
	}

	// ============================================================================
	//   VRAM OCCUPANCY
	// ============================================================================
	namespace
	{
		void add(std::vector<VramRegion>& out, uint32_t start, uint32_t bytes, uint32_t size, const std::string& what)
		{
			if(bytes == 0) return;
			start %= size;
			const uint32_t end = start + bytes > size ? size : start + bytes;
			//? A range that wraps past the memory's end (the chips wrap their reads) is cut at the end.
			out.push_back({ start, end, what, {} });
		}

		// Ranges of one reader joined where they touch or overlap.
		void addJoined(std::vector<VramRegion>& out, std::vector<std::pair<uint32_t, uint32_t>> ranges, const std::string& what)
		{
			std::sort(ranges.begin(), ranges.end());
			for(size_t i = 0; i < ranges.size();)
			{
				uint32_t start = ranges[i].first, end = ranges[i].second;
				size_t j = i + 1;
				while(j < ranges.size() && ranges[j].first <= end) { end = std::max(end, ranges[j].second); j++; }
				out.push_back({ start, end, what, {} });
				i = j;
			}
		}

		void vdp1Map(std::vector<VramRegion>& out)
		{
			const Vdp1List list = vdp1List();
			for(const Vdp1Table& t : list.tables)
			{
				const std::string table = "vdp1 table " + std::to_string(t.index) + " ";
				add(out, t.address, TABLE_BYTES, VDP1_VRAM_BYTES, table + t.command);
				const int comm = t.words[0] & CTRL_COMM;
				if(t.skip || comm > COMM_DRAW_LAST) continue;
				// A drawing command's tables (3.1, steps 5 and 6): the Gouraud table when CMDPMOD asks for it, the colour
				// lookup table in colour mode 1 and the character pattern of a textured one.
				if(t.words[2] & PMOD_GOURAUD) add(out, t.gouraud, GOURAUD_TABLE_BYTES, VDP1_VRAM_BYTES, table + "gouraud table");
				if(comm > COMM_SPRITE_LAST) continue;
				if(t.colorMode == MODE_LOOKUP)
					add(out, static_cast<uint32_t>(t.color) * ADDRESS_UNIT, LOOKUP_TABLE_BYTES, VDP1_VRAM_BYTES, table + "lookup table");
				const uint32_t bits = static_cast<uint32_t>(MODE_DOT_BITS[t.colorMode]);
				add(out, t.character, static_cast<uint32_t>(t.characterWidth * t.characterHeight) * bits / 8, VDP1_VRAM_BYTES,
					table + "character");
			}
			if(list.ended == "end") add(out, list.end, TABLE_BYTES, VDP1_VRAM_BYTES, "vdp1 draw end");
		}

		// What a cell screen's map reads: its planes' pattern names and the characters and palettes they name.
		void cellScreenMap(const Vdp2::LayerConfig& l, std::vector<VramRegion>* vram, std::vector<VramRegion>* cram)
		{
			const Vdp2Screen s = screenOf(l, true);
			// each plane with its bytes: parameter B's planes have B's size (RBPLSZ, #379)
			std::vector<std::pair<uint32_t, uint32_t>> planes;
			for(uint32_t at : l.planetbl) planes.push_back({ at, s.planeBytes });
			if(!l.planetbl2.empty())
			{
				const uint32_t bytesB = s.planeBytes / static_cast<uint32_t>(l.planew * l.planeh)
					* static_cast<uint32_t>(l.sizeB.planew * l.sizeB.planeh);
				for(uint32_t at : l.planetbl2) planes.push_back({ at, bytesB });
			}
			std::sort(planes.begin(), planes.end());
			planes.erase(std::unique(planes.begin(), planes.end()), planes.end());
			const uint32_t nameBytes = static_cast<uint32_t>(l.patterndatasize) * 2;
			const uint32_t cellBytes = static_cast<uint32_t>(CELL_DOTS * CELL_DOTS * dotBits(l.colornumber) / 8 * l.patternwh * l.patternwh);
			// A palette's colour RAM entries: 16 or 256 colours; 2048 take the whole of it from the offset; RGB none.
			const int paletteEntries = l.colornumber == 0 ? 16 : l.colornumber == 1 ? 256 : l.colornumber == 2 ? 2048 : 0;
			const uint32_t entryBytes = l.colorMode == 2 ? 4 : 2;
			std::vector<std::pair<uint32_t, uint32_t>> characters, palettes;
			const Vdp2& chip = *vdp2;
			for(const auto& [plane, planeBytes] : planes)
			{
				if(vram) add(*vram, plane, planeBytes, VDP2_VRAM_BYTES, l.name + " pattern names");
				for(uint32_t at = plane; at < plane + planeBytes; at += nameBytes)
				{
					const int t1 = word(bus.vdp2Vram, at, VDP2_VRAM_BYTES);
					const int t2 = nameBytes == 4 ? word(bus.vdp2Vram, at + 2, VDP2_VRAM_BYTES) : 0;
					const Vdp2::PatternName name = chip.patternName(l, nameBytes == 4, t1, t2);
					const uint32_t c = name.character % VDP2_VRAM_BYTES;
					if(cellBytes) characters.push_back({ c, std::min(c + cellBytes, VDP2_VRAM_BYTES) });
					if(paletteEntries)
					{
						const uint32_t p = (static_cast<uint32_t>(l.offsetCram + name.palette) * entryBytes) % CRAM_BYTES;
						palettes.push_back({ p, std::min(p + static_cast<uint32_t>(paletteEntries) * entryBytes, CRAM_BYTES) });
					}
				}
			}
			if(vram) addJoined(*vram, characters, l.name + " characters");
			if(cram) addJoined(*cram, palettes, l.name + " palettes");
		}

		// The tables a screen's scroll and rotation registers place (#322), as the renderer reads them.
		// ST-058-R2 ch. 5: a line scroll entry is a long for each of X, Y and zoom that is on, one entry every 1, 2, 4
		// or 8 lines; the vertical cell scroll table a long a cell column (the partly shown one too), the two NBGs'
		// interleaved.
		void scrollTableMap(const Vdp2::LayerConfig& l, std::vector<VramRegion>& out)
		{
			const uint32_t lines = static_cast<uint32_t>(vdp2->height);
			if(l.lineScroll && l.lineInc > 0)
			{
				const uint32_t each = ((l.lineScroll & 1) + ((l.lineScroll >> 1) & 1) + ((l.lineScroll >> 2) & 1)) * 4;
				const uint32_t entries = (lines + static_cast<uint32_t>(l.lineInc) - 1) / static_cast<uint32_t>(l.lineInc);
				add(out, l.lineScrollTbl, entries * each, VDP2_VRAM_BYTES, l.name + " line scroll table");
			}
			if(l.vcsc)
				add(out, l.vcscBase, static_cast<uint32_t>((vdp2->width >> 3) + 1) * static_cast<uint32_t>(l.vcscStep), VDP2_VRAM_BYTES,
					l.name + " vertical cell scroll table");
		}

		// A rotation parameter's table (60H bytes, ch. 6: A's at RPTA with bit 7 as 0, B's 80H past it) and, when its
		// coefficients are on, the entries the screen's dots read: KTAOF and KAst plus delta KAst a line and delta KAx
		// a dot, the extremes being at the screen's corners.
		// With RAMCTL's CRKTE the coefficient table is in colour RAM's latter half (Vdp2::_readCoef) and listed there.
		//? RPRCTL's per-line reads of KAst move the entries: the frame-end read is taken.
		void rotationMap(const std::string& name, const Vdp2::LayerConfig::RotationParams& p, std::vector<VramRegion>* vram,
			std::vector<VramRegion>* cram)
		{
			const std::string which = p.which == 0 ? "A" : "B";
			const uint32_t rpta = (static_cast<uint32_t>(reg2(REG_RPTAU)) << 16 | reg2(REG_RPTAL)) << 1;
			const uint32_t at = p.which == 0 ? (rpta & 0x7FF7C) : ((rpta & 0x7FFFC) | 0x80);
			if(vram) add(*vram, at, ROTATION_TABLE_BYTES, VDP2_VRAM_BYTES, name + " rotation parameter table " + which);
			std::vector<VramRegion>* out = p.coefInCram ? cram : vram;
			if(!p.coefenab || !out) return;
			// where the table's addresses run: all VRAM, or colour RAM's latter half
			const uint32_t base = p.coefInCram ? CRAM_BYTES / 2 : 0;
			const uint32_t space = p.coefInCram ? CRAM_BYTES / 2 : VDP2_VRAM_BYTES;
			const double down = p.deltaKAst * (vdp2->height - 1), across = p.deltaKAx * (vdp2->width - 1);
			const int64_t first = static_cast<int64_t>(std::floor(std::min(0.0, down) + std::min(0.0, across)));
			const int64_t last = static_cast<int64_t>(std::floor(std::max(0.0, down) + std::max(0.0, across)));
			const int64_t size = p.coefdatasize;
			const uint32_t bytes = static_cast<uint32_t>(std::min<int64_t>((last - first + 1) * size, space));
			const uint32_t start = static_cast<uint32_t>(p.coeftbladdr + first * size) & (space - 1);
			const std::string what = name + " coefficient table " + which;
			add(*out, base + start, std::min(bytes, space - start), base + space, what);
			// past the end the address wraps to the start
			if(start + bytes > space) add(*out, base, start + bytes - space, base + space, what);
		}

		// The colour RAM entries the sprites' palette dots on screen read (#322; SPCTL and CRAOFB, ch. 9 and 10).
		void spriteColorMap(uint32_t entryBytes, std::vector<VramRegion>& out)
		{
			std::vector<bool> used(CRAM_BYTES / entryBytes);
			{
				PutBack putBack;
				vdp1->spriteColorEntries(used);
			}
			std::vector<std::pair<uint32_t, uint32_t>> ranges;
			for(uint32_t i = 0; i < used.size(); i++)
				if(used[i]) ranges.push_back({ i * entryBytes, (i + 1) * entryBytes });
			addJoined(out, ranges, "sprite colours");
		}

		void vdp2Map(std::vector<VramRegion>* vram, std::vector<VramRegion>* cram)
		{
			const Decoded d = decodeVdp2();
			if(d.cfg->displayOff) return;
			std::vector<const Vdp2::LayerConfig*> screens;
			for(const auto& l : d.cfg->layers) screens.push_back(&l);
			for(const auto& l : d.cfg->leftOut) screens.push_back(&l);
			for(const Vdp2::LayerConfig* l : screens)
			{
				if(l->bitmap)
				{
					if(vram)
					{
						const uint32_t bytes = static_cast<uint32_t>(l->cellw * l->cellh * dotBits(l->colornumber) / 8);
						add(*vram, l->charBase, bytes, VDP2_VRAM_BYTES, l->name + " bitmap");
						// parameter B's, where the screen switches parameters (RPMD 2 and 3, #381)
						if(l->rotMode && l->charBaseB != l->charBase)
							add(*vram, l->charBaseB, bytes, VDP2_VRAM_BYTES, l->name + " bitmap B");
					}
					const int entries = l->colornumber == 0 ? 16 : l->colornumber == 1 ? 256 : l->colornumber == 2 ? 2048 : 0;
					const uint32_t entryBytes = l->colorMode == 2 ? 4 : 2;
					if(cram && entries)
						add(*cram, static_cast<uint32_t>(l->offsetCram + l->paladdr) * entryBytes, static_cast<uint32_t>(entries) * entryBytes,
							CRAM_BYTES, l->name + " palette");
				}
				else cellScreenMap(*l, vram, cram);
				if(vram) scrollTableMap(*l, *vram);
				if(l->type == "rbg")
				{
					rotationMap(l->name, l->rot, vram, cram);
					if(l->rotMode) rotationMap(l->name, l->rot2, vram, cram);
				}
			}
			const uint32_t lines = static_cast<uint32_t>(vdp2->height);
			if(vram)
			{
				const auto& bs = d.cfg->bs;
				add(*vram, bs.address, bs.lines.empty() ? LINE_ENTRY_BYTES : LINE_ENTRY_BYTES * lines, VDP2_VRAM_BYTES, "back screen");
				if(reg2(REG_LNCLEN) & LNCLEN_SCREENS)
				{
					const auto& ls = d.cfg->lncl;
					add(*vram, ls.address, ls.lines.empty() ? LINE_ENTRY_BYTES : LINE_ENTRY_BYTES * lines, VDP2_VRAM_BYTES, "line colour screen");
				}
			}
			// Colour RAM mode 2 has longs, the others words (RAMCTL's CRMD).
			if(cram) spriteColorMap(((reg2(REG_RAMCTL) >> 12) & 3) == 2 ? 4 : 2, *cram);
		}
	}

	namespace
	{
		// The record's writer of a byte as the face's; its name is kept for the next byte of the same one.
		class Names
		{
		public:
			explicit Names(const WriterNamer& namer) : namer_(namer) {}
			const std::string& of(const WriteRecord::Writer& w)
			{
				const auto key = std::make_pair(static_cast<uint64_t>(w.who) << 40 | static_cast<uint64_t>(w.level) << 32 | w.pc, w.ret);
				const auto found = names_.find(key);
				if(found != names_.end()) return found->second;
				static const char* const WHO[] = { "", "master", "slave", "68000", "scu-dma", "scu-dsp" };
				VramWriter v;
				v.who = WHO[static_cast<int>(w.who)];
				if(w.who == Initiator::SCU_DMA) v.level = w.level;
				v.pc = w.pc;
				v.ret = w.ret;
				std::string name;
				if(namer_) name = namer_(v);
				else
				{
					char pc[16];
					std::snprintf(pc, sizeof(pc), " %08X", static_cast<unsigned>(v.pc));
					name = v.who + (v.level >= 0 ? " " + std::to_string(v.level) : "") + pc;
				}
				return names_.emplace(key, name).first->second;
			}
		private:
			const WriterNamer& namer_;
			std::map<std::pair<uint64_t, uint32_t>, std::string> names_;
		};
	}

	std::vector<VramRegion> vramMap(const std::string& memory, const WriterNamer& namer)
	{
		requireVideo("a VRAM map");
		std::vector<VramRegion> out;
		if(memory == "vdp1-vram") vdp1Map(out);
		else if(memory == "vdp2-vram") vdp2Map(&out, nullptr);
		else if(memory == "cram") vdp2Map(nullptr, &out);
		else if(memory != "sound-ram" || !bus.writeRecord)
			throw DebugError("no VRAM map of " + memory + ": vdp1-vram, vdp2-vram, cram, or sound-ram with the writes recorded");
		if(bus.writeRecord)
		{
			const WriteRecord::Memory m = memory == "vdp1-vram" ? WriteRecord::VDP1_VRAM : memory == "vdp2-vram" ? WriteRecord::VDP2_VRAM :
				memory == "cram" ? WriteRecord::CRAM : WriteRecord::SOUND_RAM;
			const std::vector<WriteRecord::Writer>& bytes = bus.writeRecord->of(m);
			Names names(namer);
			if(m == WriteRecord::SOUND_RAM)
				for(uint32_t at = 0; at < bytes.size(); at++)
				{
					if(bytes[at].who == Initiator::NONE) continue;
					const std::string& name = names.of(bytes[at]);
					if(out.empty() || out.back().end != at || out.back().writers[0] != name) out.push_back({ at, at, "written", { name } });
					out.back().end = at + 1;
				}
			else
				for(VramRegion& r : out)
					for(uint32_t at = r.start; at < r.end; at++)
					{
						if(bytes[at].who == Initiator::NONE) continue;
						const std::string& name = names.of(bytes[at]);
						if(std::find(r.writers.begin(), r.writers.end(), name) == r.writers.end()) r.writers.push_back(name);
					}
		}
		std::stable_sort(out.begin(), out.end(), [](const VramRegion& a, const VramRegion& b) { return a.start < b.start; });
		return out;
	}
}
}
