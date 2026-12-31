/**
 *    Name:         line_tables.cpp
 *    Description:  The VDP2's back screen and line color screen tables read for the height the frame is drawn at
 *                  (#51): TVMD's vertical resolution changes between two frames and the second frame's lines past
 *                  the old height show the tables' entries for those lines, worked out by hand from ST-058-R2
 *                  (Figures 7.2 and 7.4, pp.173-175: one entry per line, both fields' lines stored together in
 *                  double-density interlace). The core before #51 fails grow_240, grow_448 and tvmd_between and
 *                  passes the controls (steady_224, shrink_224 and every first frame).
 *                  And a cell screen's horizontal line scroll past 1023 (#194), which the core before took modulo
 *                  1024 whatever the map's width: it fails map_2048 and wrap_2048 and passes map_1024.
 *    Version:      0.1.2
 *    Created:      28-11-2026
 *    Modified:     31-12-2026
 *    Author:       Sebastian Toyos
 */
#include "system_bus/system_bus.h"
#include "vdp2/vdp2.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace
{
	// the VDP2 register base on the Saturn bus
	constexpr uint32_t VDP2_REG_BASE = 0x05F80000u;
	// bytes per pixel in Vdp2::fb (RGBA)
	constexpr size_t RGBA = 4;

	// VDP2 registers (offsets from 25F80000H), ST-058-R2
	constexpr uint32_t TVMD = 0x00;      // TV screen mode, p.16
	constexpr uint32_t CYCA0L = 0x10;    // VRAM cycle pattern, VRAM-A0 T0-T3, p.39
	constexpr uint32_t CYCA0U = 0x12;    // VRAM-A0 T4-T7
	constexpr uint32_t CYCB0L = 0x18;    // VRAM-B0 T0-T3
	constexpr uint32_t CYCB0U = 0x1A;    // VRAM-B0 T4-T7
	constexpr uint32_t BGON = 0x20;      // screen display enable, p.48
	constexpr uint32_t CHCTLA = 0x28;    // character control A, p.60
	constexpr uint32_t PNCN0 = 0x30;     // pattern name control NBG0, p.76
	constexpr uint32_t PLSZ = 0x3A;      // plane size, p.80
	constexpr uint32_t MPOFN = 0x3C;     // map offset (bitmap base), p.85
	constexpr uint32_t MPABN0 = 0x40;    // map, NBG0's planes A and B, p.87
	constexpr uint32_t MPCDN0 = 0x42;    // and C and D
	constexpr uint32_t SCXIN0 = 0x70;    // NBG0's horizontal scroll, p.123
	constexpr uint32_t SCRCTL = 0x9A;    // line and vertical cell scroll control, p.137
	constexpr uint32_t LSTA0U = 0xA0;    // NBG0's line scroll table address, p.138
	constexpr uint32_t LSTA0L = 0xA2;
	constexpr uint32_t LCTAU = 0xA8;     // line color screen table address, p.173
	constexpr uint32_t LCTAL = 0xAA;
	constexpr uint32_t BKTAU = 0xAC;     // back screen table address, p.176
	constexpr uint32_t BKTAL = 0xAE;
	constexpr uint32_t LNCLEN = 0xE8;    // line color screen enable, p.231
	constexpr uint32_t CCCTL = 0xEC;     // color calculation control, p.240
	constexpr uint32_t PRINA = 0xF8;     // priority NBG0, p.225

	// TVMD values, p.16-17
	constexpr uint16_t TV_224 = 0x8000;           // 320x224, not interlaced
	constexpr uint16_t TV_240 = 0x8010;           // 320x240, VRESO 01 (bits 5-4), p.17
	constexpr uint16_t TV_448 = 0x80C0;           // 320x448, LSMD 11 (double-density interlace), p.16
	constexpr uint16_t TVMD_LSMD_MASK = 0xC0;
	constexpr uint16_t TVMD_LSMD_DOUBLE = 0xC0;

	constexpr int SCREEN_W = 320;

	// The common scene: NBG0 a 512x256 bitmap of 32,768 RGB colours at VRAM 0, priority 7
	constexpr uint16_t BGON_NBG0 = 0x0001;           // N0ON, transparency code on (N0TPON 0), p.48
	constexpr uint16_t CHCTLA_BITMAP_RGB = 0x0032;   // N0BMEN (bit 1), N0BMSZ 0 (512x256), N0CHCN 3 (bits 6-4), p.60
	constexpr uint16_t PRINA_NBG0_7 = 0x0007;
	constexpr int BITMAP_W = 512;
	constexpr int BITMAP_H = 256;
	// The bitmap's VRAM reads: 32,768 colours at x1 need 4 reads (Table 3.3, p.34); NBG0 character/bitmap reads (command 4) at T0-T3, every other timing no access (command 0xF, p.40).
	constexpr uint16_t CYC_NBG0_BITMAP_X4 = 0x4444;
	constexpr uint16_t CYC_NONE = 0xFFFF;

	// Back screen table: one entry per line (BKCLMD bit 15, p.176), address 0x60000
	constexpr uint16_t BKTAU_PER_LINE = 0x8003;      // BKCLMD bit 15, BKTA18-16 = 3
	constexpr uint32_t BACK_ADDR = 0x60000;

	// Line color screen table: one entry per line (LCCLMD bit 15, p.173), address 0x40000
	constexpr uint16_t LCTAU_PER_LINE = 0x8002;      // LCCLMD bit 15, LCTA18-16 = 2
	constexpr uint32_t LINE_ADDR = 0x40000;

	// Line color screen enable: NBG0 and sprites (p.231)
	constexpr uint16_t LNCLEN_NBG0_SPRITE = 0x0021;  // N0LCEN bit 0, SPLCEN bit 5
	// Color calculation: NBG0 added to second image (p.240)
	constexpr uint16_t CCCTL_NBG0_ADD = 0x0101;      // N0CCEN bit 0, CCMD bit 8

	// The line scroll's scene: NBG0 of 8x8 cells of 16 colours, one-word pattern names, every page of the map at 0
	constexpr uint16_t CYC_NBG0_CELLS = 0x04FF;      // its pattern name at T0 and its character at T1 (p.40)
	constexpr uint16_t PNCN0_ONE_WORD = 0x8002;      // N0PNB, and the character number's bits 14-10 at 2: from 0x10000 on
	constexpr uint32_t CELL_ADDR = 0x10000;
	constexpr uint16_t PLSZ_NBG0_2X1 = 0x0001;       // planes of 2 pages across and 1 down
	constexpr uint32_t PAGE_BYTES = 0x2000;          // 64x64 one-word names
	constexpr int PAGE_CELLS = 64;
	constexpr int MAP_PAGES = 4;                     // the 2x1 planes A and B; two 1x1 planes are the first two pages
	constexpr uint16_t SCRCTL_N0LSCX = 0x0002;
	constexpr uint32_t SCROLL_ADDR = 0x18000;

	// Colours (RGB555: B bits 14-10, G 9-5, R 4-0). Bit 15 set on the bitmap's pixels: a 32K-colour bitmap pixel with bit 15 at 0 is transparent.
	constexpr uint16_t TOP = 0xC10C;    // r5 12, g5 8, b5 16, bit 15
	constexpr std::array<int, 3> TOP_RGB = { 96, 64, 128 };
	constexpr int NBG0_LAST_X = 159;    // NBG0 covers x 0-159, the back screen shows at x 160-319
	constexpr int MAX_LINES = 448;

	using Rgb = std::array<int, 3>;

	Rgb add(const Rgb& a, const Rgb& b) { return { a[0] + b[0], a[1] + b[1], a[2] + b[2] }; }

	// Back screen table entry for line j: RGB555 with r5 = j & 31, g5 = (j >> 5) & 31, b5 = 5
	uint16_t backWord(int j)
	{
		const int r5 = j & 31;
		const int g5 = (j >> 5) & 31;
		const int b5 = 5;
		return static_cast<uint16_t>((b5 << 10) | (g5 << 5) | r5);
	}
	Rgb backRgb(int j)
	{
		const int r5 = j & 31;
		const int g5 = (j >> 5) & 31;
		const int b5 = 5;
		return { r5 * 8, g5 * 8, b5 * 8 };
	}

	// Line color table entry for line j is the colour RAM address j (11 bits, Figure 7.3; colour RAM mode 0, RAMCTL 0).
	// The colour RAM word at address j is RGB555 with r5 = j & 15, g5 = (j >> 4) & 15, b5 = (j >> 8) & 3.
	uint16_t lineWord(int j)
	{
		const int r5 = j & 15;
		const int g5 = (j >> 4) & 15;
		const int b5 = (j >> 8) & 3;
		return static_cast<uint16_t>((b5 << 10) | (g5 << 5) | r5);
	}
	Rgb lineRgb(int j)
	{
		const int r5 = j & 15;
		const int g5 = (j >> 4) & 15;
		const int b5 = (j >> 8) & 3;
		return { r5 * 8, g5 * 8, b5 * 8 };
	}

	struct Rig
	{
		std::unique_ptr<saturn::SystemBus> bus = std::make_unique<saturn::SystemBus>();
		std::unique_ptr<saturn::Vdp2> vdp2 = std::make_unique<saturn::Vdp2>(bus.get());

		void reg(uint32_t off, uint16_t v) { bus->writeWord(VDP2_REG_BASE + off, v); }
		void vramWord(uint32_t addr, uint16_t v)
		{
			bus->vdp2Vram[addr] = static_cast<uint8_t>(v >> 8);
			bus->vdp2Vram[addr + 1] = static_cast<uint8_t>(v & 0xFF);
		}
		// the bitmap's pixels with x0 <= x <= x1, every line; the rest stays 0 (transparent)
		void fillBitmap(int x0, int x1, uint16_t word)
		{
			for(int y = 0; y < BITMAP_H; y++)
				for(int x = x0; x <= x1; x++)
					vramWord(static_cast<uint32_t>((y * BITMAP_W + x) * 2), word);
		}
		void scene(uint16_t tvmd)
		{
			reg(TVMD, tvmd);
			reg(BGON, BGON_NBG0);
			reg(CHCTLA, CHCTLA_BITMAP_RGB);
			reg(CYCA0L, CYC_NBG0_BITMAP_X4);
			reg(CYCA0U, CYC_NONE);
			reg(CYCB0L, CYC_NONE);
			reg(CYCB0U, CYC_NONE);
			reg(MPOFN, 0);
			reg(PRINA, PRINA_NBG0_7);
			reg(BKTAU, BKTAU_PER_LINE);
			reg(BKTAL, 0);
			reg(LCTAU, LCTAU_PER_LINE);
			reg(LCTAL, 0);
			reg(LNCLEN, LNCLEN_NBG0_SPRITE);
			reg(CCCTL, CCCTL_NBG0_ADD);
			fillBitmap(0, NBG0_LAST_X, TOP);
			for(int j = 0; j < MAX_LINES; j++)
			{
				vramWord(BACK_ADDR + j * 2, backWord(j));
				vramWord(LINE_ADDR + j * 2, static_cast<uint16_t>(j));   // the colour RAM address j (Figure 7.3, p.173)
				// colour RAM word at address j
				bus->cram[j * 2] = static_cast<uint8_t>(lineWord(j) >> 8);
				bus->cram[j * 2 + 1] = static_cast<uint8_t>(lineWord(j) & 0xFF);
			}
		}
		bool frame(const char* name, int expectH)
		{
			const bool twoFields = (vdp2->_r(TVMD) & TVMD_LSMD_MASK) == TVMD_LSMD_DOUBLE;
			for(int f = 0; f < (twoFields ? 2 : 1); f++)
			{
				vdp2->fieldForced = f;
				std::unique_ptr<saturn::Vdp2::Vdp2Config> cfg(vdp2->configFromRegisters());
				if(cfg->displayOff)
				{
					std::printf("%s: no picture\n", name);
					return false;
				}
				// Every line drawn needs its entry: on the core before #51 the tables were read for the previous frame's
				// height, and a frame that grows it would read past their end in render(). A longer table (shrink_224 on
				// that core) is read inside its end, so the controls pass there.
				if(static_cast<int>(cfg->bs.lines.size()) < expectH || static_cast<int>(cfg->lncl.lines.size()) < expectH)
				{
					std::printf("%s: tables read for %zu and %zu lines, frame of %d\n", name, cfg->bs.lines.size(), cfg->lncl.lines.size(), expectH);
					return false;
				}
				vdp2->render(cfg.get());
			}
			return true;
		}
	};

	// The colour RAM address the map shows at column x: the cell's dots are 1 to 8 across, and the palette changes with
	// the cell, never the same 1024 dots further on
	int cellColour(int x)
	{
		const int cell = x >> 3;
		return (((cell ^ (cell >> 4)) & 15) << 4) | ((x & 7) + 1);
	}

	int cases = 0, failed = 0;

	// a frame() that could not render counts as one failed case (its message is printed there)
	void frameFailed() { cases++; failed++; }

	void checkFrame(const char* name, Rig& rig, int expectH)
	{
		cases++;
		const saturn::Vdp2& v = *rig.vdp2;
		if(v.width != SCREEN_W || v.height != expectH)
		{
			std::printf("%s: frame %dx%d, expected %dx%d\n", name, v.width, v.height, SCREEN_W, expectH);
			failed++;
			return;
		}
		int pdiff = 0, ldiff = 0, px = -1, py = -1, ly = -1;
		Rgb pe{}, pg{};
		for(int y = 0; y < v.height; y++)
		{
			for(int x = 0; x < v.width; x++)
			{
				const size_t o = (static_cast<size_t>(y) * v.width + x) * RGBA;
				const Rgb got = { v.fb[o], v.fb[o + 1], v.fb[o + 2] };
				const Rgb e = (x <= NBG0_LAST_X) ? add(TOP_RGB, lineRgb(y)) : backRgb(y);
				if(got != e)
				{
					if(pdiff == 0) { px = x; py = y; pe = e; pg = got; }
					pdiff++;
				}
			}
			// line color under the sprite layer
			for(int k = 0; k < 3; k++)
			{
				const uint8_t got = v.spriteLineColor[y * saturn::VDP2_SPRITE_LNC_BYTES + k];
				if(got != lineRgb(y)[k])
				{
					if(ldiff == 0) ly = y;
					ldiff++;
				}
			}
			const uint8_t on = v.spriteLineColor[y * saturn::VDP2_SPRITE_LNC_BYTES + saturn::VDP2_SPRITE_LNC_ON];
			if(on != 1)
			{
				if(ldiff == 0) ly = y;
				ldiff++;
			}
		}
		if(pdiff == 0 && ldiff == 0)
		{
			std::printf("%s: same frame\n", name);
			return;
		}
		if(pdiff > 0)
			std::printf("%s: %d of %d pixels differ, first at (%d,%d): expected %02x%02x%02x, got %02x%02x%02x",
				name, pdiff, v.width * v.height, px, py, pe[0], pe[1], pe[2], pg[0], pg[1], pg[2]);
		if(ldiff > 0)
		{
			if(pdiff > 0) std::printf(", ");
			std::printf("%d line color bytes differ, first at line %d", ldiff, ly);
		}
		std::printf("\n");
		failed++;
	}

	// A map of cells with a horizontal line scroll of `table` over a screen scroll of `scroll` (#194): the sum is the
	// first dot's column (p.131), and the map repeats past its width (p.114)
	void checkLineScroll(const char* name, uint16_t planes, int mapWidth, uint16_t scroll, uint16_t table)
	{
		cases++;
		Rig r;
		r.reg(TVMD, TV_224);
		r.reg(BGON, BGON_NBG0);
		r.reg(PRINA, PRINA_NBG0_7);
		r.reg(CYCA0L, CYC_NBG0_CELLS);
		for(uint32_t at : { CYCA0U, CYCB0L, CYCB0U }) r.reg(at, CYC_NONE);
		r.reg(PNCN0, PNCN0_ONE_WORD);
		r.reg(PLSZ, planes);
		// Planes B and D: the pages after A's. The map register counts pages, whatever the plane's size (Vdp2::_calcPlaneAddr)
		const uint16_t map = static_cast<uint16_t>((planes == PLSZ_NBG0_2X1 ? 2 : 1) << 8);
		r.reg(MPABN0, map);
		r.reg(MPCDN0, map);
		r.reg(SCXIN0, scroll);
		r.reg(SCRCTL, SCRCTL_N0LSCX);
		r.reg(LSTA0U, static_cast<uint16_t>(SCROLL_ADDR >> 17));
		r.reg(LSTA0L, static_cast<uint16_t>(SCROLL_ADDR >> 1));
		for(int page = 0; page < MAP_PAGES; page++)
			for(int row = 0; row < PAGE_CELLS; row++)
				for(int col = 0; col < PAGE_CELLS; col++)
					r.vramWord(page * PAGE_BYTES + (row * PAGE_CELLS + col) * 2,
						static_cast<uint16_t>((cellColour((page * PAGE_CELLS + col) * 8) >> 4) << 12));
		for(uint32_t row = 0; row < 8; row++) { r.vramWord(CELL_ADDR + row * 4, 0x1234); r.vramWord(CELL_ADDR + row * 4 + 2, 0x5678); }
		for(uint32_t line = 0; line < MAX_LINES; line++) r.vramWord(SCROLL_ADDR + line * 4, table);   // the integer part, bits 26-16
		for(int j = 0; j < 256; j++)
		{
			r.bus->cram[j * 2] = static_cast<uint8_t>(lineWord(j) >> 8);
			r.bus->cram[j * 2 + 1] = static_cast<uint8_t>(lineWord(j) & 0xFF);
		}
		std::unique_ptr<saturn::Vdp2::Vdp2Config> cfg(r.vdp2->configFromRegisters());
		r.vdp2->render(cfg.get());
		const saturn::Vdp2& v = *r.vdp2;
		for(int y = 0; y < v.height; y++)
			for(int x = 0; x < v.width; x++)
			{
				const int column = (scroll + table + x) % mapWidth;
				const Rgb want = lineRgb(cellColour(column));
				const size_t o = (static_cast<size_t>(y) * v.width + x) * RGBA;
				const Rgb got = { v.fb[o], v.fb[o + 1], v.fb[o + 2] };
				if(got == want) continue;
				std::printf("%s: (%d,%d) isn't the map's column %d: expected %02x%02x%02x, got %02x%02x%02x%s\n", name, x, y, column,
					want[0], want[1], want[2], got[0], got[1], got[2], got == lineRgb(cellColour(column % 1024)) ? ", column modulo 1024's" : "");
				failed++;
				return;
			}
		std::printf("%s: same frame\n", name);
	}
}

int main()
{
	// 1. steady_224 (control)
	{
		Rig r;
		r.scene(TV_224);
		if(r.frame("steady_224_first", 224)) checkFrame("steady_224_first", r, 224);
		else frameFailed();
		if(r.frame("steady_224", 224)) checkFrame("steady_224", r, 224);
		else frameFailed();
	}
	// 2. grow_240
	{
		Rig r;
		r.scene(TV_224);
		if(r.frame("grow_240_first", 224)) checkFrame("grow_240_first", r, 224);
		else frameFailed();
		r.reg(TVMD, TV_240);
		if(r.frame("grow_240", 240)) checkFrame("grow_240", r, 240);
		else frameFailed();
	}
	// 3. grow_448
	{
		Rig r;
		r.scene(TV_224);
		if(r.frame("grow_448_first", 224)) checkFrame("grow_448_first", r, 224);
		else frameFailed();
		r.reg(TVMD, TV_448);
		if(r.frame("grow_448", 448)) checkFrame("grow_448", r, 448);
		else frameFailed();
	}
	// 4. shrink_224 (control)
	{
		Rig r;
		r.scene(TV_240);
		// the Vdp2 starts at 224 lines: the first frame is configured at 240 first, so only the shrink is measured
		r.vdp2->configureResolution();
		if(r.frame("shrink_224_first", 240)) checkFrame("shrink_224_first", r, 240);
		else frameFailed();
		r.reg(TVMD, TV_224);
		if(r.frame("shrink_224", 224)) checkFrame("shrink_224", r, 224);
		else frameFailed();
	}
	// 5. tvmd_between
	{
		Rig r;
		r.scene(TV_224);
		if(r.frame("tvmd_between_first", 224)) checkFrame("tvmd_between_first", r, 224);
		else frameFailed();
		// The cfg is read at 224 and TVMD changes before it is drawn: render() draws 240 lines (its geometry is TVMD's
		// now), so it must read the tables again for them. On the core before #51 this render reads past the end of
		// the 224-entry tables (no table check here: that read is the case).
		std::unique_ptr<saturn::Vdp2::Vdp2Config> cfg(r.vdp2->configFromRegisters());
		if(!cfg->displayOff)
		{
			r.reg(TVMD, TV_240);
			r.vdp2->render(cfg.get());
			checkFrame("tvmd_between", r, 240);
		}
		else
		{
			std::printf("tvmd_between: no picture\n");
			frameFailed();
		}
	}
	// 6. #194: a line scroll past 1023 on a map 2048 dots wide, one that goes round it, and a map of 1024 (control)
	checkLineScroll("map_2048", PLSZ_NBG0_2X1, 2048, 0, 1404);
	checkLineScroll("wrap_2048", PLSZ_NBG0_2X1, 2048, 500, 1400);
	checkLineScroll("map_1024", 0, 1024, 0, 1404);
	std::printf("%d of %d line table cases\n", cases - failed, cases);
	return failed == 0 ? 0 : 1;
}
