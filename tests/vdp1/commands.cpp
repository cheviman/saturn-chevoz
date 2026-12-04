/**
 *    Name:         commands.cpp
 *    Description:  The VDP1's drawing commands against the VDP1 User's Manual ST-013-R3 (#273). Every case draws a
 *                  scene worked out by hand from the manual, names the page and figure its pixels come from, and
 *                  compares the whole draw bank (512x256, 16 bits a dot) word for word with what the manual says.
 *                  Each list starts with the system clipping, user clipping and local coordinate commands, which
 *                  are undefined after a reset (p.111, p.113, p.117).
 *    Version:      0.1.3
 *    Created:      28-11-2026
 *    Modified:     04-12-2026
 *    Author:       Sebastian Toyos
 */
#include "system_bus/system_bus.h"
#include "vdp1/vdp1.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

//? The repository's copy of ST-013-R3 (htmlsaturn's docs/ST-013-R3-061694.md) holds pages 77 (character read
//? direction), 83 (pre-clipping, Figure 6.6), 86-88 (end code and transparent pixel, Figure 6.10) and 90 (modes 0
//? and 1, Figure 6.11) only as unreadable picture text. What these cases take from them is what the readable pages
//? repeat: Dir is CMDCTRL bits 5-4 (Figure 8.3, p.142), the end code and transparent pixel rules are CMDPMOD's
//? ECD and SPD rows on pp.145-147, and the code values (transparent 0, end codes FH, FFH and 7FFFH) are the ones
//? decisions.md (#129) and fbcr_latch.cpp already use. What the native does beyond them is #282 and #283.

namespace
{
	// VDP1 registers (offsets from 25D00000H), ST-013-R3
	constexpr uint32_t TVMR = 0x00;   // TV mode selection, p.36
	constexpr uint32_t FBCR = 0x02;   // frame buffer change mode, p.38

	// The draw bank with TVMR 0: 512x256, 16 bits per dot (p.36)
	constexpr int BANK_W = 512;
	constexpr int BANK_H = 256;

	// The command table (Figure 8.3, p.142): 20H bytes a command, fetched from address 0 (§5.4, p.66)
	constexpr uint32_t CMD_BYTES = 0x20;
	constexpr uint16_t CMD_END = 0x8000;   // CMDCTRL 8000H: the draw end command (7.10, p.132)

	// CMDCTRL (Figure 8.3, p.142; Table 8.3, p.145): command selection bits 3-0, Dir bits 5-4, ZP bits 11-8
	constexpr uint16_t CTRL_NORMAL = 0x0;      // normal sprite, 7.4 p.118
	constexpr uint16_t CTRL_SCALED = 0x1;      // scaled sprite, 7.5 p.120
	constexpr uint16_t CTRL_DISTORTED = 0x2;   // distorted sprite, 7.6 p.124
	constexpr uint16_t CTRL_POLYGON = 0x4;     // polygon, 7.7 p.126
	constexpr uint16_t CTRL_POLYLINE = 0x5;    // polyline, 7.8 p.128
	constexpr uint16_t CTRL_LINE = 0x6;        // line, 7.9 p.130
	constexpr uint16_t CTRL_USER_CLIP = 0x8;   // user clipping coordinate set, 7.2 p.112
	constexpr uint16_t CTRL_SYS_CLIP = 0x9;    // system clipping coordinate set, 7.1 p.110
	constexpr uint16_t CTRL_LOCAL = 0xA;       // local coordinate set, 7.3 p.116
	constexpr uint16_t CTRL_DIR_H = 0x0010;    // Dir bit 4: horizontal inversion (p.77, Figure 8.3 p.142)
	constexpr uint16_t CTRL_DIR_V = 0x0020;    // Dir bit 5: vertical inversion
	constexpr int CTRL_ZP_SHIFT = 8;           // zoom point, bits 11-8 (p.73)

	// CMDPMOD (p.79, Figure 8.3 p.142)
	constexpr uint16_t PMOD_MON = 0x8000;    // MSB on, bit 15, p.97
	constexpr uint16_t PMOD_HSS = 0x1000;    // high-speed shrink, bit 12, p.81
	constexpr uint16_t PMOD_PCLP = 0x0800;   // pre-clipping disable, bit 11, p.79
	constexpr uint16_t PMOD_CLIP = 0x0400;   // user clipping enable, bit 10, p.84
	constexpr uint16_t PMOD_CMOD = 0x0200;   // user clipping mode, bit 9: 1 draws outside, p.84
	constexpr uint16_t PMOD_MESH = 0x0100;   // mesh, bit 8, p.85
	constexpr uint16_t PMOD_ECD = 0x0080;    // end code disable, bit 7, p.86
	constexpr uint16_t PMOD_SPD = 0x0040;    // transparent pixel disable, bit 6, p.88
	constexpr int PMOD_MODE_SHIFT = 3;       // colour mode, bits 5-3 (p.89)
	constexpr uint16_t MODE_BANK16 = 0;      // 16 colours, colour bank, 4 bits a dot
	constexpr uint16_t MODE_LUT = 1;         // 16 colours, lookup table, 4 bits a dot
	constexpr uint16_t MODE_BANK64 = 2;      // 64 colours, colour bank, 8 bits a dot
	constexpr uint16_t MODE_BANK128 = 3;     // 128 colours, colour bank, 8 bits a dot
	constexpr uint16_t MODE_BANK256 = 4;     // 256 colours, colour bank, 8 bits a dot
	constexpr uint16_t MODE_RGB = 5;         // 32,768 colours, RGB, 16 bits a dot
	// colour calculation, bits 2-0 (p.93-95): bit 2 Gouraud, bit 1 half original, bit 0 half background
	constexpr uint16_t CC_REPLACE = 0;
	constexpr uint16_t CC_SHADOW = 1;
	constexpr uint16_t CC_HALF_LUM = 2;
	constexpr uint16_t CC_HALF_TRANS = 3;
	constexpr uint16_t CC_GOURAUD = 4;
	constexpr uint16_t CC_GOURAUD_HALF_LUM = 6;
	constexpr uint16_t CC_GOURAUD_HALF_TRANS = 7;

	constexpr uint16_t pmodMode(uint16_t mode) { return static_cast<uint16_t>(mode << PMOD_MODE_SHIFT); }

	// Where the tables go in VRAM: CMDSRCA, CMDCOLR (lookup table) and CMDGRDA hold the address divided by 8
	// (p.103, p.101, p.95), on 20H-byte boundaries (p.63, p.101, p.103)
	constexpr uint32_t ADDR_UNIT = 8;
	constexpr uint32_t CHAR_ADDR = 0x10000;
	constexpr uint32_t LUT_ADDR = 0x20000;
	constexpr uint32_t GRD_ADDR = 0x30000;
	constexpr uint16_t SIZE_X_UNIT = 8;   // CMDSIZE: width / 8 in bits 13-8, height in bits 7-0 (Table 8.5, p.149)

	// RGB code (Mode 5, p.91): MSB 1, then B, G, R in 5 bits each
	constexpr uint16_t RGB_MSB = 0x8000;
	constexpr uint16_t FB_MSB = 0x8000;   // the frame buffer word's MSB, what MSB on sets (p.97)
	constexpr uint16_t rgb(int r, int g, int b) { return static_cast<uint16_t>(RGB_MSB | (b << 10) | (g << 5) | r); }

	// The command table's slots: the three set commands every list starts with, then the case's commands
	constexpr uint32_t SLOT_SYS_CLIP = 0;
	constexpr uint32_t SLOT_USER_CLIP = 1;
	constexpr uint32_t SLOT_LOCAL = 2;
	constexpr uint32_t SLOT_FIRST = 3;

	// One command table's fields, as Figure 8.3 (p.142) lays them out
	struct Cmd
	{
		uint16_t ctrl = 0, link = 0, pmod = 0, colr = 0, srca = 0, size = 0;
		int xa = 0, ya = 0, xb = 0, yb = 0, xc = 0, yc = 0, xd = 0, yd = 0;
		uint16_t grda = 0;
	};

	struct Rig
	{
		std::unique_ptr<saturn::SystemBus> bus = std::make_unique<saturn::SystemBus>();
		std::unique_ptr<saturn::Vdp1> vdp1 = std::make_unique<saturn::Vdp1>(bus.get());
		std::vector<uint16_t> expect = std::vector<uint16_t>(static_cast<size_t>(BANK_W * BANK_H), 0);
		std::vector<Cmd> list;
		std::vector<Cmd> afterEnd;   // written after the draw end command: never fetched (7.10, p.132)
		int sysXC = BANK_W - 1, sysYC = BANK_H - 1;
		int userXA = 0, userYA = 0, userXC = BANK_W - 1, userYC = BANK_H - 1;
		int localX = 0, localY = 0;

		// TVMR 0 and FBCR 0, latched by a switch so the drawing starts from a known FBCR (p.35, #166)
		Rig()
		{
			reg(TVMR, 0);
			reg(FBCR, 0);
			vdp1->_swapBanks();
			std::fill(bus->vdp1Fb.begin(), bus->vdp1Fb.end(), uint8_t{0});
		}

		void reg(uint32_t off, uint16_t v)
		{
			bus->vdp1Regs[off] = static_cast<uint8_t>(v >> 8);
			bus->vdp1Regs[off + 1] = static_cast<uint8_t>(v & 0xFF);
		}
		void vram8(uint32_t a, uint8_t v) { bus->vdp1Vram[a] = v; }
		void vram16(uint32_t a, uint16_t v) { vram8(a, static_cast<uint8_t>(v >> 8)); vram8(a + 1, static_cast<uint8_t>(v & 0xFF)); }

		// the bank's word at (x, y), and the scene's background: written to the bank and to what is expected
		uint16_t dot(int x, int y) const
		{
			const size_t o = static_cast<size_t>(y * BANK_W + x) * 2;
			return static_cast<uint16_t>((bus->vdp1Fb[o] << 8) | bus->vdp1Fb[o + 1]);
		}
		void background(int x0, int y0, int x1, int y1, uint16_t v)
		{
			for(int y = y0; y <= y1; y++)
				for(int x = x0; x <= x1; x++)
				{
					const size_t o = static_cast<size_t>(y * BANK_W + x) * 2;
					bus->vdp1Fb[o] = static_cast<uint8_t>(v >> 8);
					bus->vdp1Fb[o + 1] = static_cast<uint8_t>(v & 0xFF);
					expect[static_cast<size_t>(y * BANK_W + x)] = v;
				}
		}
		void put(int x, int y, uint16_t v) { expect[static_cast<size_t>(y * BANK_W + x)] = v; }
		uint16_t expected(int x, int y) const { return expect[static_cast<size_t>(y * BANK_W + x)]; }
		void fill(int x0, int y0, int x1, int y1, uint16_t v)
		{
			for(int y = y0; y <= y1; y++)
				for(int x = x0; x <= x1; x++) put(x, y, v);
		}

		// characters at CHAR_ADDR, rows in order (p.103): 16 bits a dot, 8 bits a dot, and 4 bits a dot, the
		// left dot in the high nibble (Figure 6.11, p.90)
		void char16(int w, int h, uint16_t (*dotOf)(int row, int col))
		{
			for(int r = 0; r < h; r++)
				for(int c = 0; c < w; c++) vram16(CHAR_ADDR + static_cast<uint32_t>((r * w + c) * 2), dotOf(r, c));
		}
		void char8(const std::vector<uint8_t>& dots)
		{
			for(size_t i = 0; i < dots.size(); i++) vram8(CHAR_ADDR + static_cast<uint32_t>(i), dots[i]);
		}
		void char4(const std::vector<uint8_t>& codes)
		{
			for(size_t i = 0; i < codes.size(); i += 2)
				vram8(CHAR_ADDR + static_cast<uint32_t>(i / 2), static_cast<uint8_t>((codes[i] << 4) | (i + 1 < codes.size() ? codes[i + 1] : 0)));
		}
		void table16(uint32_t addr, const std::vector<uint16_t>& words)
		{
			for(size_t i = 0; i < words.size(); i++) vram16(addr + static_cast<uint32_t>(i * 2), words[i]);
		}

		// a sprite command over the character at CHAR_ADDR, w x h dots
		static Cmd sprite(uint16_t ctrl, uint16_t pmod, int w, int h)
		{
			Cmd c;
			c.ctrl = ctrl;
			c.pmod = pmod;
			c.srca = static_cast<uint16_t>(CHAR_ADDR / ADDR_UNIT);
			c.size = static_cast<uint16_t>(((w / SIZE_X_UNIT) << 8) | h);
			return c;
		}
		// a polygon, polyline or line over the four (two) vertices, in the colour given (Table 8.4, p.149)
		static Cmd shape(uint16_t ctrl, uint16_t pmod, uint16_t colr, int xa, int ya, int xb, int yb, int xc = 0, int yc = 0, int xd = 0, int yd = 0)
		{
			Cmd c;
			c.ctrl = ctrl;
			c.pmod = pmod;
			c.colr = colr;
			c.xa = xa; c.ya = ya; c.xb = xb; c.yb = yb; c.xc = xc; c.yc = yc; c.xd = xd; c.yd = yd;
			return c;
		}

		void write(uint32_t slot, const Cmd& c)
		{
			const uint32_t a = slot * CMD_BYTES;
			const uint16_t w[15] = { c.ctrl, c.link, c.pmod, c.colr, c.srca, c.size,
				static_cast<uint16_t>(c.xa), static_cast<uint16_t>(c.ya), static_cast<uint16_t>(c.xb), static_cast<uint16_t>(c.yb),
				static_cast<uint16_t>(c.xc), static_cast<uint16_t>(c.yc), static_cast<uint16_t>(c.xd), static_cast<uint16_t>(c.yd), c.grda };
			for(uint32_t i = 0; i < 15; i++) vram16(a + i * 2, w[i]);
		}

		// the list (the set commands, the case's commands, the draw end), drawn into the bank; then the bank
		// against what is expected, word for word. Returns what went wrong, or nothing
		std::string run()
		{
			if(!draw()) return "the drawing did not finish";
			int bad = 0;
			char first[160] = {0};
			for(int y = 0; y < BANK_H; y++)
				for(int x = 0; x < BANK_W; x++)
				{
					const uint16_t got = dot(x, y), want = expected(x, y);
					if(got == want) continue;
					if(!bad++) std::snprintf(first, sizeof first, "first at (%d,%d): %04X, expected %04X", x, y, got, want);
				}
			if(!bad) return {};
			char m[224];
			std::snprintf(m, sizeof m, "%d words differ, %s", bad, first);
			return m;
		}

		// the list drawn into the bank, for a case that checks only some dots (dot())
		bool draw()
		{
			Cmd s;
			s.ctrl = CTRL_SYS_CLIP; s.xc = sysXC; s.yc = sysYC;
			write(SLOT_SYS_CLIP, s);
			Cmd u;
			u.ctrl = CTRL_USER_CLIP; u.xa = userXA; u.ya = userYA; u.xc = userXC; u.yc = userYC;
			write(SLOT_USER_CLIP, u);
			Cmd l;
			l.ctrl = CTRL_LOCAL; l.xa = localX; l.ya = localY;
			write(SLOT_LOCAL, l);
			uint32_t slot = SLOT_FIRST;
			for(const Cmd& c : list) write(slot++, c);
			vram16(slot * CMD_BYTES, CMD_END);
			for(const Cmd& c : afterEnd) write(++slot, c);
			vdp1->_configureGeometry();
			return vdp1->_drawCommands();
		}
	};

	int checks = 0;
	int failed = 0;

	void check(const char* name, const char* source, const std::string& what)
	{
		checks++;
		if(what.empty()) { std::printf("ok   %s (%s)\n", name, source); return; }
		failed++;
		std::printf("FAIL %s (%s): %s\n", name, source, what.c_str());
	}

	// The RGB character most sprite cases draw, 16 x 4: every dot says where it comes from (MSB set, so none is
	// transparent, and none is RGB's end code 7FFFH)
	constexpr int CHAR_W = 16;
	constexpr int CHAR_H = 4;
	uint16_t whereDot(int r, int c) { return static_cast<uint16_t>(RGB_MSB | (r << 8) | c); }

	// ==== cases: the examples the groups below follow ====

	// 7.4 (p.118): a normal sprite is its character at vertex A, CMDSIZE's width and height (Table 8.5, p.149)
	void normalSprite()
	{
		Rig rig;
		rig.char16(CHAR_W, CHAR_H, whereDot);
		Cmd c = Rig::sprite(CTRL_NORMAL, pmodMode(MODE_RGB), CHAR_W, CHAR_H);
		c.xa = 16; c.ya = 8;
		rig.list.push_back(c);
		for(int r = 0; r < CHAR_H; r++)
			for(int col = 0; col < CHAR_W; col++) rig.put(16 + col, 8 + r, whereDot(r, col));
		check("normal sprite", "7.4 p.118, Table 8.5 p.149", rig.run());
	}

	// 7.3 (p.117): the local coordinates are added to the command's; negative vertices are two's complement (p.105)
	void normalSpriteLocal()
	{
		Rig rig;
		rig.localX = 100; rig.localY = 50;
		rig.char16(CHAR_W, CHAR_H, whereDot);
		Cmd c = Rig::sprite(CTRL_NORMAL, pmodMode(MODE_RGB), CHAR_W, CHAR_H);
		c.xa = 16 - 100; c.ya = 8 - 50;
		rig.list.push_back(c);
		for(int r = 0; r < CHAR_H; r++)
			for(int col = 0; col < CHAR_W; col++) rig.put(16 + col, 8 + r, whereDot(r, col));
		check("normal sprite, local coordinates", "7.3 p.117, p.105", rig.run());
	}

	// 7.7 (p.126): a polygon fills the quadrangle A, B, C, D, its vertices included, in the non-textured colour
	// (Table 8.4, p.149); four vertices at one point draw one pixel (p.127)
	void polygon()
	{
		Rig rig;
		const uint16_t red = rgb(31, 0, 0);
		rig.list.push_back(Rig::shape(CTRL_POLYGON, 0, red, 40, 20, 59, 20, 59, 29, 40, 29));
		rig.fill(40, 20, 59, 29, red);
		rig.list.push_back(Rig::shape(CTRL_POLYGON, 0, red, 70, 20, 70, 20, 70, 20, 70, 20));
		rig.put(70, 20, red);
		check("polygon, and four vertices at one point", "7.7 p.126-127", rig.run());
	}

	// ==== cases: sprites ====

	// The uniform character the scaled and zoom cases draw: every dot is the same green (p.73, p.75)
	uint16_t uniformDot(int, int) { return rgb(0, 31, 0); }

	// Figure 6.2 (p.75): the drawing area for a scaled sprite at zoom point zp, corners included
	void zoomCase(int zp, int x0, int y0, int x1, int y1)
	{
		Rig rig;
		rig.char16(CHAR_W, CHAR_H, uniformDot);
		Cmd c = Rig::sprite(CTRL_SCALED | static_cast<uint16_t>(zp << CTRL_ZP_SHIFT), pmodMode(MODE_RGB), CHAR_W, CHAR_H);
		if(zp == 0) { c.xa = 100; c.ya = 50; c.xc = 140; c.yc = 80; }
		else { c.xa = 100; c.ya = 50; c.xb = 40; c.yb = 30; }
		rig.list.push_back(c);
		rig.fill(x0, y0, x1, y1, rgb(0, 31, 0));
		check(("scaled sprite, zoom point " + std::to_string(zp)).c_str(), "Figure 6.2 p.75, Figure 6.1 p.73", rig.run());
	}

	// Figure 6.2 (p.75): odd display widths, where the figure's halves are rounded off
	void oddWidthCase(int zp, int x0, int y0)
	{
		Rig rig;
		rig.char16(CHAR_W, CHAR_H, whereDot);
		Cmd c = Rig::sprite(CTRL_SCALED | static_cast<uint16_t>(zp << CTRL_ZP_SHIFT), pmodMode(MODE_RGB), CHAR_W, CHAR_H);
		c.xa = 100; c.ya = 50; c.xb = 15; c.yb = 3;
		rig.list.push_back(c);
		for(int r = 0; r < CHAR_H; r++)
			for(int col = 0; col < CHAR_W; col++) rig.put(x0 + col, y0 + r, whereDot(r, col));
		check(("scaled sprite, zoom point " + std::to_string(zp) + ", odd width").c_str(), "Figure 6.2 p.75: XB/2 and (XB+1)/2 rounded off", rig.run());
	}

	// 7.4 (p.118), Dir bit 4 (p.77, Figure 8.3 p.142): horizontal inversion, the character's columns reversed
	void normalSpriteDirH()
	{
		Rig rig;
		rig.char16(CHAR_W, CHAR_H, whereDot);
		Cmd c = Rig::sprite(CTRL_NORMAL | CTRL_DIR_H, pmodMode(MODE_RGB), CHAR_W, CHAR_H);
		c.xa = 16; c.ya = 8;
		rig.list.push_back(c);
		for(int r = 0; r < CHAR_H; r++)
			for(int col = 0; col < CHAR_W; col++) rig.put(16 + col, 8 + r, whereDot(r, CHAR_W - 1 - col));
		check("normal sprite, horizontal inversion", "Dir bit 4, p.77, Figure 8.3 p.142", rig.run());
	}

	// 7.4 (p.118), Dir bit 5 (p.77, Figure 8.3 p.142): vertical inversion, the character's rows reversed
	void normalSpriteDirV()
	{
		Rig rig;
		rig.char16(CHAR_W, CHAR_H, whereDot);
		Cmd c = Rig::sprite(CTRL_NORMAL | CTRL_DIR_V, pmodMode(MODE_RGB), CHAR_W, CHAR_H);
		c.xa = 16; c.ya = 8;
		rig.list.push_back(c);
		for(int r = 0; r < CHAR_H; r++)
			for(int col = 0; col < CHAR_W; col++) rig.put(16 + col, 8 + r, whereDot(CHAR_H - 1 - r, col));
		check("normal sprite, vertical inversion", "Dir bit 5, p.77, Figure 8.3 p.142", rig.run());
	}

	// 7.5 (p.120): a scaled sprite at zoom point 0 is the character at its own size, from A to C
	void scaledSpriteOwnSize()
	{
		Rig rig;
		rig.char16(CHAR_W, CHAR_H, whereDot);
		Cmd c = Rig::sprite(CTRL_SCALED, pmodMode(MODE_RGB), CHAR_W, CHAR_H);
		c.xa = 16; c.ya = 8; c.xc = 31; c.yc = 11;
		rig.list.push_back(c);
		for(int r = 0; r < CHAR_H; r++)
			for(int col = 0; col < CHAR_W; col++) rig.put(16 + col, 8 + r, whereDot(r, col));
		check("scaled sprite, two points, the character's size", "7.5 p.120", rig.run());
	}

	// 7.5 (p.121): vertices A and C at one point draw one pixel
	void scaledSpriteOnePoint()
	{
		Rig rig;
		rig.char16(CHAR_W, CHAR_H, uniformDot);
		Cmd c = Rig::sprite(CTRL_SCALED, pmodMode(MODE_RGB), CHAR_W, CHAR_H);
		c.xa = 40; c.ya = 8; c.xc = 40; c.yc = 8;
		rig.list.push_back(c);
		rig.put(40, 8, rgb(0, 31, 0));
		check("scaled sprite, vertices A and C at one point", "7.5 p.121", rig.run());
	}

	// 7.6 (p.124): a distorted sprite is its character's rectangle, the four vertices in order
	void distortedSpriteRectangle()
	{
		Rig rig;
		rig.char16(CHAR_W, CHAR_H, whereDot);
		Cmd c = Rig::sprite(CTRL_DISTORTED, pmodMode(MODE_RGB), CHAR_W, CHAR_H);
		c.xa = 16; c.ya = 8; c.xb = 31; c.yb = 8; c.xc = 31; c.yc = 11; c.xd = 16; c.yd = 11;
		rig.list.push_back(c);
		for(int r = 0; r < CHAR_H; r++)
			for(int col = 0; col < CHAR_W; col++) rig.put(16 + col, 8 + r, whereDot(r, col));
		check("distorted sprite, the character's rectangle", "7.6 p.124", rig.run());
	}

	// 7.6 (p.124): the vertices mirrored, the character's columns reversed
	void distortedSpriteMirrored()
	{
		Rig rig;
		rig.char16(CHAR_W, CHAR_H, whereDot);
		Cmd c = Rig::sprite(CTRL_DISTORTED, pmodMode(MODE_RGB), CHAR_W, CHAR_H);
		c.xa = 31; c.ya = 8; c.xb = 16; c.yb = 8; c.xc = 16; c.yc = 11; c.xd = 31; c.yd = 11;
		rig.list.push_back(c);
		for(int r = 0; r < CHAR_H; r++)
			for(int col = 0; col < CHAR_W; col++) rig.put(31 - col, 8 + r, whereDot(r, col));
		check("distorted sprite, vertices mirrored", "7.6 p.124", rig.run());
	}

	// 7.6 (p.124): the two inversions cancel
	void distortedSpriteMirroredDirH()
	{
		Rig rig;
		rig.char16(CHAR_W, CHAR_H, whereDot);
		Cmd c = Rig::sprite(CTRL_DISTORTED | CTRL_DIR_H, pmodMode(MODE_RGB), CHAR_W, CHAR_H);
		c.xa = 31; c.ya = 8; c.xb = 16; c.yb = 8; c.xc = 16; c.yc = 11; c.xd = 31; c.yd = 11;
		rig.list.push_back(c);
		for(int r = 0; r < CHAR_H; r++)
			for(int col = 0; col < CHAR_W; col++) rig.put(16 + col, 8 + r, whereDot(r, col));
		check("distorted sprite, vertices mirrored and Dir inverted", "7.6 p.124: the two inversions cancel", rig.run());
	}

	void group_sprites()
	{
		normalSpriteDirH();
		normalSpriteDirV();
		scaledSpriteOwnSize();
		scaledSpriteOnePoint();
		zoomCase(0, 100, 50, 140, 80);
		zoomCase(5, 100, 50, 140, 80);
		zoomCase(6, 80, 50, 120, 80);
		zoomCase(7, 60, 50, 100, 80);
		zoomCase(9, 100, 35, 140, 65);
		zoomCase(10, 80, 35, 120, 65);
		zoomCase(11, 60, 35, 100, 65);
		zoomCase(13, 100, 20, 140, 50);
		zoomCase(14, 80, 20, 120, 50);
		zoomCase(15, 60, 20, 100, 50);
		oddWidthCase(6, 93, 50);
		oddWidthCase(10, 93, 49);
		oddWidthCase(15, 85, 47);
		distortedSpriteRectangle();
		distortedSpriteMirrored();
		distortedSpriteMirroredDirH();
	}

	// ==== cases: shapes ====

	// 7.8 (p.128): a polyline draws the segments between consecutive vertices, its vertices included
	void polylineRectangle()
	{
		Rig rig;
		const uint16_t blue = rgb(1, 0, 31);
		rig.list.push_back(Rig::shape(CTRL_POLYLINE, 0, blue, 40, 40, 59, 40, 59, 49, 40, 49));
		for(int x = 40; x <= 59; x++) { rig.put(x, 40, blue); rig.put(x, 49, blue); }
		for(int y = 40; y <= 49; y++) { rig.put(40, y, blue); rig.put(59, y, blue); }
		check("polyline, a rectangle's outline", "7.8 p.128", rig.run());
	}

	// 7.8 (p.129), p.95: half-transparency blends the drawn colour with the background; where two segments
	// meet at a corner the blend is applied twice, leaving 3/4 of the original and 1/4 of the background
	void polylineHalfTrans()
	{
		Rig rig;
		const uint16_t bg = rgb(0, 0, 0);
		const uint16_t pen = rgb(28, 0, 0);
		rig.background(30, 30, 69, 59, bg);
		rig.list.push_back(Rig::shape(CTRL_POLYLINE, CC_HALF_TRANS, pen, 40, 40, 59, 40, 59, 49, 40, 49));
		const uint16_t once = rgb(14, 0, 0);   // (28 + 0) / 2
		const uint16_t twice = rgb(21, 0, 0);  // the second segment over the first's 14: (28 + 14) / 2
		for(int x = 40; x <= 59; x++)
		{
			if(x != 40 && x != 59) { rig.put(x, 40, once); rig.put(x, 49, once); }
		}
		for(int y = 40; y <= 49; y++)
		{
			if(y != 40 && y != 49) { rig.put(40, y, once); rig.put(59, y, once); }
		}
		rig.put(40, 40, twice); rig.put(59, 40, twice); rig.put(59, 49, twice); rig.put(40, 49, twice);
		check("polyline, half-transparency twice at the corners", "7.8 p.129, p.95", rig.run());
	}

	// 7.9 (p.130): a line draws the segment between its two vertices, its vertices included
	void lineHorizontal()
	{
		Rig rig;
		const uint16_t yellow = rgb(31, 31, 0);
		rig.list.push_back(Rig::shape(CTRL_LINE, 0, yellow, 40, 60, 59, 60));
		for(int x = 40; x <= 59; x++) rig.put(x, 60, yellow);
		check("line, horizontal", "7.9 p.130", rig.run());
	}

	void lineVertical()
	{
		Rig rig;
		const uint16_t yellow = rgb(31, 31, 0);
		rig.list.push_back(Rig::shape(CTRL_LINE, 0, yellow, 70, 60, 70, 69));
		for(int y = 60; y <= 69; y++) rig.put(70, y, yellow);
		check("line, vertical", "7.9 p.130", rig.run());
	}

	void line45()
	{
		Rig rig;
		const uint16_t yellow = rgb(31, 31, 0);
		rig.list.push_back(Rig::shape(CTRL_LINE, 0, yellow, 80, 60, 89, 69));
		for(int i = 0; i <= 9; i++) rig.put(80 + i, 60 + i, yellow);
		check("line, 45 degrees", "7.9 p.130", rig.run());
	}

	// 7.9 (p.131): both vertices at one point draw one pixel
	void linePoint()
	{
		Rig rig;
		const uint16_t yellow = rgb(31, 31, 0);
		rig.list.push_back(Rig::shape(CTRL_LINE, 0, yellow, 100, 60, 100, 60));
		rig.put(100, 60, yellow);
		check("line, both vertices at one point", "7.9 p.131", rig.run());
	}

	// 7.10 (p.132): the draw end command stops the fetch; what follows it is not drawn
	void drawEnd()
	{
		Rig rig;
		rig.list.push_back(Rig::shape(CTRL_POLYGON, 0, rgb(31, 0, 0), 40, 20, 59, 20, 59, 29, 40, 29));
		rig.afterEnd.push_back(Rig::shape(CTRL_POLYGON, 0, rgb(1, 31, 0), 40, 80, 59, 80, 59, 89, 40, 89));
		rig.fill(40, 20, 59, 29, rgb(31, 0, 0));
		check("draw end: what follows it is not drawn", "7.10 p.132", rig.run());
	}

	// 7.3 (p.117): the local coordinates are added to the command's vertices
	void polygonLocal()
	{
		Rig rig;
		rig.localX = 10; rig.localY = 5;
		const uint16_t cyan = rgb(1, 31, 31);
		rig.list.push_back(Rig::shape(CTRL_POLYGON, 0, cyan, 30, 15, 49, 15, 49, 24, 30, 24));
		rig.fill(40, 20, 59, 29, cyan);
		check("polygon, local coordinates", "7.3 p.117", rig.run());
	}

	void group_shapes()
	{
		polylineRectangle();
		polylineHalfTrans();
		lineHorizontal();
		lineVertical();
		line45();
		linePoint();
		drawEnd();
		polygonLocal();
	}

	// ==== cases: colour ====

	// The lookup table of Figure 6.18 (p.101): lut[0] a dark grey, lut[k] a sweep, and two words the table writes
	// as they are like any other, with no separate meaning for palette bank code vs RGB code: lut[5] 0000H and
	// lut[6] a colour bank word
	static std::vector<uint16_t> lutTable()
	{
		std::vector<uint16_t> t(16);
		t[0] = rgb(1, 1, 1);
		for(int k = 1; k < 16; k++) t[k] = rgb(k, 0, 31 - k);
		t[5] = 0x0000;
		t[6] = 0x1234;
		return t;
	}

	// 1. Mode 0 (p.89): the bank's upper 12 bits stay, the dot's 4-bit code replaces the low bits (Figure 6.17, p.99)
	void colourBank16()
	{
		Rig rig;
		const std::vector<uint8_t> codes = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 1, 2 };
		rig.char4(codes);
		Cmd c = Rig::sprite(CTRL_NORMAL, pmodMode(MODE_BANK16), 16, 1);
		c.colr = 0x1230;
		c.xa = 16; c.ya = 8;
		rig.list.push_back(c);
		for(int i = 0; i < 16; i++) rig.put(16 + i, 8, 0x1230 | codes[i]);
		check("colour bank, 16 colours", "Mode 0 p.89, Figure 6.17 p.99", rig.run());
	}

	// 2. Mode 1 (Figure 6.18, p.101): the dot's code indexes the table; the table's word is the dot, 0 included
	void lookupTable()
	{
		Rig rig;
		const std::vector<uint16_t> lut = lutTable();
		rig.table16(LUT_ADDR, lut);
		const std::vector<uint8_t> codes = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 1, 2 };
		rig.char4(codes);
		rig.background(16, 8, 31, 8, 0x0FFF);
		Cmd c = Rig::sprite(CTRL_NORMAL, pmodMode(MODE_LUT), 16, 1);
		c.colr = static_cast<uint16_t>(LUT_ADDR / ADDR_UNIT);
		c.xa = 16; c.ya = 8;
		rig.list.push_back(c);
		for(int i = 0; i < 16; i++) rig.put(16 + i, 8, lut[codes[i]]);
		check("lookup table", "Figure 6.18 p.101, Figure 5.3 p.63", rig.run());
	}

	// 3. Mode 2 (p.91): the bank's upper 10 bits stay, the dot's low 6 bits replace them; the upper 2 bits of the
	// byte are ignored (Figure 6.17, p.99)
	void colourBank64()
	{
		Rig rig;
		std::vector<uint8_t> dots;
		for(int k = 1; k <= 16; k++) dots.push_back(static_cast<uint8_t>(0xC0 | k));
		rig.char8(dots);
		Cmd c = Rig::sprite(CTRL_NORMAL, pmodMode(MODE_BANK64), 16, 1);
		c.colr = 0x1240;
		c.xa = 16; c.ya = 8;
		rig.list.push_back(c);
		for(int k = 1; k <= 16; k++) rig.put(16 + k - 1, 8, static_cast<uint16_t>(0x1240 | k));
		check("colour bank, 64 colours", "Mode 2 p.91, Figure 6.17 p.99: the dot's upper 2 bits ignored", rig.run());
	}

	// 4. Mode 3 (p.91): the bank's upper 9 bits stay, the dot's low 7 bits replace them; the upper bit of the byte
	// is ignored (Figure 6.17, p.99)
	void colourBank128()
	{
		Rig rig;
		std::vector<uint8_t> dots;
		for(int k = 1; k <= 16; k++) dots.push_back(static_cast<uint8_t>(0x80 | k));
		rig.char8(dots);
		Cmd c = Rig::sprite(CTRL_NORMAL, pmodMode(MODE_BANK128), 16, 1);
		c.colr = 0x1280;
		c.xa = 16; c.ya = 8;
		rig.list.push_back(c);
		for(int k = 1; k <= 16; k++) rig.put(16 + k - 1, 8, static_cast<uint16_t>(0x1280 | k));
		check("colour bank, 128 colours", "Mode 3 p.91, Figure 6.17 p.99: the dot's upper bit ignored", rig.run());
	}

	// 5. Mode 4 (p.91): the bank's upper 8 bits stay, the dot's byte replaces the low 8 bits (Figure 6.17, p.99)
	void colourBank256()
	{
		Rig rig;
		const std::vector<uint8_t> dots = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 0xA5 };
		rig.char8(dots);
		Cmd c = Rig::sprite(CTRL_NORMAL, pmodMode(MODE_BANK256), 16, 1);
		c.colr = 0x1200;
		c.xa = 16; c.ya = 8;
		rig.list.push_back(c);
		for(int i = 0; i < 16; i++) rig.put(16 + i, 8, 0x1200 | dots[i]);
		check("colour bank, 256 colours", "Mode 4 p.91, Figure 6.17 p.99", rig.run());
	}

	// 6. SPD 0 (p.88): code 0 is transparent, the background shows (p.147)
	void transparentPixelBank16Spd0()
	{
		Rig rig;
		const std::vector<uint8_t> codes = { 0, 1, 0, 2, 0, 3, 0, 4, 0, 5, 0, 6, 0, 7, 0, 8 };
		rig.char4(codes);
		rig.background(16, 8, 31, 8, 0x0FFF);
		Cmd c = Rig::sprite(CTRL_NORMAL, pmodMode(MODE_BANK16), 16, 1);
		c.colr = 0x1230;
		c.xa = 16; c.ya = 8;
		rig.list.push_back(c);
		for(int i = 0; i < 16; i++)
			rig.put(16 + i, 8, codes[i] == 0 ? 0x0FFF : 0x1230 | codes[i]);
		check("transparent pixel, colour bank, SPD 0", "SPD p.88, p.147", rig.run());
	}

	// 7. SPD 1 (p.88): code 0 is not transparent, it is a normal colour (p.147)
	void transparentPixelBank16Spd1()
	{
		Rig rig;
		const std::vector<uint8_t> codes = { 0, 1, 0, 2, 0, 3, 0, 4, 0, 5, 0, 6, 0, 7, 0, 8 };
		rig.char4(codes);
		rig.background(16, 8, 31, 8, 0x0FFF);
		Cmd c = Rig::sprite(CTRL_NORMAL, pmodMode(MODE_BANK16) | PMOD_SPD, 16, 1);
		c.colr = 0x1230;
		c.xa = 16; c.ya = 8;
		rig.list.push_back(c);
		for(int i = 0; i < 16; i++)
			rig.put(16 + i, 8, 0x1230 | codes[i]);
		check("transparent pixel, colour bank, SPD 1", "SPD p.88, p.147", rig.run());
	}

	// 8. RGB, SPD 0 (p.88): 0x0000 is transparent, the background shows (p.147)
	void transparentPixelRgbSpd0()
	{
		Rig rig;
		for(int c = 0; c < 16; c++)
			rig.vram16(CHAR_ADDR + 2 * c, c % 2 == 0 ? 0x0000 : rgb(c, 0, 0));
		rig.background(16, 8, 31, 8, 0x0FFF);
		Cmd cmd = Rig::sprite(CTRL_NORMAL, pmodMode(MODE_RGB), 16, 1);
		cmd.xa = 16; cmd.ya = 8;
		rig.list.push_back(cmd);
		for(int c = 0; c < 16; c++)
			rig.put(16 + c, 8, c % 2 == 0 ? 0x0FFF : rgb(c, 0, 0));
		check("transparent pixel, RGB, SPD 0", "SPD p.88, p.147", rig.run());
	}

	// 9. RGB, SPD 1 (p.88): 0x0000 is not transparent, it is written (p.147)
	void transparentPixelRgbSpd1()
	{
		Rig rig;
		for(int c = 0; c < 16; c++)
			rig.vram16(CHAR_ADDR + 2 * c, c % 2 == 0 ? 0x0000 : rgb(c, 0, 0));
		rig.background(16, 8, 31, 8, 0x0FFF);
		Cmd cmd = Rig::sprite(CTRL_NORMAL, pmodMode(MODE_RGB) | PMOD_SPD, 16, 1);
		cmd.xa = 16; cmd.ya = 8;
		rig.list.push_back(cmd);
		for(int c = 0; c < 16; c++)
			rig.put(16 + c, 8, c % 2 == 0 ? 0x0000 : rgb(c, 0, 0));
		check("transparent pixel, RGB, SPD 1", "SPD p.88, p.147", rig.run());
	}

	// 10. Lookup table, SPD 0 (p.88): code 0 is transparent, the background shows (Figure 6.18, p.101)
	void transparentPixelLutSpd0()
	{
		Rig rig;
		const std::vector<uint16_t> lut = lutTable();
		rig.table16(LUT_ADDR, lut);
		const std::vector<uint8_t> codes = { 0, 1, 0, 2, 0, 3, 0, 4, 0, 5, 0, 6, 0, 7, 0, 8 };
		rig.char4(codes);
		rig.background(16, 8, 31, 8, 0x0FFF);
		Cmd c = Rig::sprite(CTRL_NORMAL, pmodMode(MODE_LUT), 16, 1);
		c.colr = static_cast<uint16_t>(LUT_ADDR / ADDR_UNIT);
		c.xa = 16; c.ya = 8;
		rig.list.push_back(c);
		for(int i = 0; i < 16; i++)
			rig.put(16 + i, 8, codes[i] == 0 ? 0x0FFF : lut[codes[i]]);
		check("transparent pixel, lookup table, SPD 0", "SPD p.88, Figure 6.18 p.101", rig.run());
	}

	// 11. Lookup table, SPD 1 (p.88): code 0 is not transparent, it indexes the table (Figure 6.18, p.101)
	void transparentPixelLutSpd1()
	{
		Rig rig;
		const std::vector<uint16_t> lut = lutTable();
		rig.table16(LUT_ADDR, lut);
		const std::vector<uint8_t> codes = { 0, 1, 0, 2, 0, 3, 0, 4, 0, 5, 0, 6, 0, 7, 0, 8 };
		rig.char4(codes);
		rig.background(16, 8, 31, 8, 0x0FFF);
		Cmd c = Rig::sprite(CTRL_NORMAL, pmodMode(MODE_LUT) | PMOD_SPD, 16, 1);
		c.colr = static_cast<uint16_t>(LUT_ADDR / ADDR_UNIT);
		c.xa = 16; c.ya = 8;
		rig.list.push_back(c);
		for(int i = 0; i < 16; i++)
			rig.put(16 + i, 8, lut[codes[i]]);
		check("transparent pixel, lookup table, SPD 1", "SPD p.88, Figure 6.18 p.101", rig.run());
	}

	// The command Daytona USA's race draws its cars with (#365): a distorted sprite, lookup table, PMOD 14C8H (HSS,
	// user clipping inside, ECD 1, SPD 1) or 1488H (SPD 0). A 16x8 character drawn 8 dots wide: HSS with EOS 0 (FBCR
	// 0) samples the even dots only (p.81, Figure 6.5 p.82), where a reduced line without it takes the odd ones;
	// ECD 1 draws code FH as the table's entry (p.86, p.145); SPD decides code 0 (p.88); user clipping keeps the
	// last two columns out (Figure 7.3(b), p.113).
	void raceCarCommand(bool spd)
	{
		Rig rig;
		const std::vector<uint16_t> lut = lutTable();
		rig.table16(LUT_ADDR, lut);
		const auto code = [](int r, int c) { return (r + c) & 0xF; };
		std::vector<uint8_t> codes;
		for(int r = 0; r < 8; r++)
			for(int c = 0; c < 16; c++) codes.push_back(static_cast<uint8_t>(code(r, c)));
		rig.char4(codes);
		rig.background(16, 8, 23, 15, 0x0FFF);
		rig.userXA = 16; rig.userYA = 8; rig.userXC = 21; rig.userYC = 15;
		Cmd c = Rig::sprite(CTRL_DISTORTED, static_cast<uint16_t>(PMOD_HSS | PMOD_CLIP | PMOD_ECD | (spd ? PMOD_SPD : 0) | pmodMode(MODE_LUT)), 16, 8);
		c.colr = static_cast<uint16_t>(LUT_ADDR / ADDR_UNIT);
		c.xa = 16; c.ya = 8; c.xb = 23; c.yb = 8; c.xc = 23; c.yc = 15; c.xd = 16; c.yd = 15;
		rig.list.push_back(c);
		for(int r = 0; r < 8; r++)
			for(int x = 0; x < 6; x++)
			{
				const int k = code(r, 2 * x);
				if(k != 0 || spd) rig.put(16 + x, 8 + r, lut[k]);
			}
		check(spd ? "distorted sprite, lookup table, HSS, ECD 1, SPD 1" : "distorted sprite, lookup table, HSS, ECD 1, SPD 0",
			"Figure 6.18 p.101, HSS p.81-82, ECD p.86, SPD p.88, Figure 7.3(b) p.113 (#365)", rig.run());
	}

	// 12. End codes, colour bank, ECD 0 (Figure 6.10, p.87): the first end code is transparent, the second stops
	// the line (p.147)
	void endCodesBank16Ecd0()
	{
		Rig rig;
		const std::vector<uint8_t> codes = { 1, 2, 15, 3, 4, 15, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14 };
		rig.char4(codes);
		rig.background(16, 8, 31, 8, 0x0FFF);
		Cmd c = Rig::sprite(CTRL_NORMAL, pmodMode(MODE_BANK16), 16, 1);
		c.colr = 0x1230;
		c.xa = 16; c.ya = 8;
		rig.list.push_back(c);
		rig.put(16, 8, 0x1231);
		rig.put(17, 8, 0x1232);
		rig.put(18, 8, 0x0FFF);
		rig.put(19, 8, 0x1233);
		rig.put(20, 8, 0x1234);
		for(int x = 21; x <= 31; x++) rig.put(x, 8, 0x0FFF);
		check("end codes, colour bank, ECD 0", "Figure 6.10 p.87, ECD p.147", rig.run());
	}

	// 13. End codes, colour bank, ECD 1 (p.147): the end codes are normal colours
	void endCodesBank16Ecd1()
	{
		Rig rig;
		const std::vector<uint8_t> codes = { 1, 2, 15, 3, 4, 15, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14 };
		rig.char4(codes);
		rig.background(16, 8, 31, 8, 0x0FFF);
		Cmd c = Rig::sprite(CTRL_NORMAL, pmodMode(MODE_BANK16) | PMOD_ECD, 16, 1);
		c.colr = 0x1230;
		c.xa = 16; c.ya = 8;
		rig.list.push_back(c);
		for(int i = 0; i < 16; i++)
			rig.put(16 + i, 8, 0x1230 | codes[i]);
		check("end codes, colour bank, ECD 1", "Figure 6.10 p.87, ECD p.147", rig.run());
	}

	// 14. End codes at the start of a line (Figure 6.10, p.87): the first end code is transparent, the second
	// stops the line, so nothing is drawn
	void endCodesAtStart()
	{
		Rig rig;
		const std::vector<uint8_t> codes = { 15, 15, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14 };
		rig.char4(codes);
		rig.background(16, 8, 31, 8, 0x0FFF);
		Cmd c = Rig::sprite(CTRL_NORMAL, pmodMode(MODE_BANK16), 16, 1);
		c.colr = 0x1230;
		c.xa = 16; c.ya = 8;
		rig.list.push_back(c);
		for(int x = 16; x <= 31; x++) rig.put(x, 8, 0x0FFF);
		check("end codes at the start of a line", "Figure 6.10 p.87", rig.run());
	}

	// 15. End codes, 256 colours (Figure 6.10, p.87): 0xFF is the end code, the first is transparent, the second
	// stops the line (p.147)
	void endCodesBank256()
	{
		Rig rig;
		const std::vector<uint8_t> dots = { 0x01, 0xFF, 0x02, 0xFF, 0x03, 0x04, 0x05, 0x06 };
		rig.char8(dots);
		rig.background(16, 8, 23, 8, 0x0FFF);
		Cmd c = Rig::sprite(CTRL_NORMAL, pmodMode(MODE_BANK256), 8, 1);
		c.colr = 0x1200;
		c.xa = 16; c.ya = 8;
		rig.list.push_back(c);
		rig.put(16, 8, 0x1201);
		rig.put(17, 8, 0x0FFF);
		rig.put(18, 8, 0x1202);
		for(int x = 19; x <= 23; x++) rig.put(x, 8, 0x0FFF);
		check("end codes, 256 colours", "Figure 6.10 p.87, ECD p.147", rig.run());
	}

	// 16. End codes, RGB (Figure 6.10, p.87): 0x7FFF is the end code, the first is transparent, the second stops
	// the line (p.147)
	void endCodesRgb()
	{
		Rig rig;
		const uint16_t dots[8] = { rgb(1, 0, 0), 0x7FFF, rgb(2, 0, 0), 0x7FFF, rgb(3, 0, 0), rgb(4, 0, 0), rgb(5, 0, 0), rgb(6, 0, 0) };
		for(int i = 0; i < 8; i++) rig.vram16(CHAR_ADDR + 2 * i, dots[i]);
		rig.background(16, 8, 23, 8, 0x0FFF);
		Cmd c = Rig::sprite(CTRL_NORMAL, pmodMode(MODE_RGB), 8, 1);
		c.xa = 16; c.ya = 8;
		rig.list.push_back(c);
		rig.put(16, 8, rgb(1, 0, 0));
		rig.put(17, 8, 0x0FFF);
		rig.put(18, 8, rgb(2, 0, 0));
		for(int x = 19; x <= 23; x++) rig.put(x, 8, 0x0FFF);
		check("end codes, RGB", "Figure 6.10 p.87, ECD p.147", rig.run());
	}

	// 16b. End codes in 64 and 128 colours (#283): the end code is the byte FFH, before the dot's upper bits are
	// ignored (Mode 2-3 p.91 say that of the palette code); 3FH, 7FH and BFH are colour 63 (127 for 7FH in 128
	// colours). ECD 0: the first FFH is transparent, the second stops the line; ECD 1: FFH is a colour. The control:
	// the native turned every byte whose low 6 bits are 3FH transparent in 64 colours and found no end code in 128.
	void endCodesBank8(uint16_t mode, bool ecd)
	{
		Rig rig;
		const std::vector<uint8_t> dots = { 0x01, 0x3F, 0x7F, 0xBF, 0x02, 0xFF, 0x03, 0xFF, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B };
		const uint8_t mask = mode == MODE_BANK64 ? 0x3F : 0x7F;
		const uint16_t bank = mode == MODE_BANK64 ? 0x1240 : 0x1280;
		rig.char8(dots);
		rig.background(16, 8, 31, 8, 0x0FFF);
		Cmd c = Rig::sprite(CTRL_NORMAL, pmodMode(mode) | (ecd ? PMOD_ECD : 0), 16, 1);
		c.colr = bank;
		c.xa = 16; c.ya = 8;
		rig.list.push_back(c);
		int ends = 0;
		for(int i = 0; i < 16; i++)
		{
			if(!ecd && dots[i] == 0xFF)
			{
				if(++ends == 2) break;   // the rest stays background
				continue;                // the first: transparent
			}
			rig.put(16 + i, 8, static_cast<uint16_t>(bank | (dots[i] & mask)));
		}
		const std::string name = std::string("end codes, ") + (mode == MODE_BANK64 ? "64" : "128") + " colours, ECD " + (ecd ? "1" : "0");
		check(name.c_str(), "Figure 6.10 p.87, ECD p.145-147, Mode 2-3 p.91 (#283)", rig.run());
	}

	// 16c. End codes with horizontal inversion (#283): the line meets them from its left end, the character's right
	// end first, so the first end code from the character's right is transparent and the second stops the line.
	// The reference is the console (#283's disc, 04-12-2026): the codes 1 2 F 3 4 F 5...E inverted keep the
	// character's dots 3, 4 and 6-F. The control: b1fcc595's rule, the codes met in the character's order.
	void endCodesInverted()
	{
		Rig rig;
		const std::vector<uint8_t> codes = { 1, 2, 15, 3, 4, 15, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14 };
		rig.char4(codes);
		rig.background(16, 8, 31, 8, 0x0FFF);
		Cmd c = Rig::sprite(CTRL_NORMAL | CTRL_DIR_H, pmodMode(MODE_BANK16), 16, 1);
		c.colr = 0x1230;
		c.xa = 16; c.ya = 8;
		rig.list.push_back(c);
		// the character's dot k lands at x = 31 - k: dots F-6 (x 16-25) are drawn, 5 (x 26) is the first end code,
		// 4 and 3 (x 27, 28) are drawn, 2 (x 29) stops the line, 1 and 0 (x 30, 31) stay background
		for(int k = 15; k >= 6; k--) rig.put(31 - k, 8, static_cast<uint16_t>(0x1230 | codes[k]));
		rig.put(27, 8, 0x1234);
		rig.put(28, 8, 0x1233);
		check("end codes, horizontal inversion", "#283's console disc, Dir bit 4 p.77", rig.run());
	}

	// 17. A non-textured part has no transparent pixel (#282): SPD and the transparent code are the character
	// pattern's (CMDPMOD bit 6, p.79; p.145-147), and colour mode 000B, which p.89 asks for non-textured parts, is
	// "only valid for sprites". Three polygons in colour mode 000 with CMDCOLR 8000H (RGB black), FC00H (RGB blue)
	// and 0000H are drawn with SPD 0 and with SPD 1. The control: the native drew none of them with SPD 0.
	void nonTexturedColours(bool spd)
	{
		Rig rig;
		const uint16_t colours[3] = { 0x8000, 0xFC00, 0x0000 };
		rig.background(40, 20, 63, 23, 0x0FFF);
		for(int k = 0; k < 3; k++)
		{
			const int x0 = 40 + k * 8, x1 = x0 + 3;
			rig.list.push_back(Rig::shape(CTRL_POLYGON, pmodMode(MODE_BANK16) | (spd ? PMOD_SPD : 0), colours[k], x0, 20, x1, 20, x1, 23, x0, 23));
			rig.fill(x0, 20, x1, 23, colours[k]);
		}
		check(spd ? "non-textured colours, SPD 1" : "non-textured colours, SPD 0", "SPD p.79 and p.145-147, colour mode p.89 (#282)", rig.run());
	}

	// 18. RGB words without the MSB (#282), as the console drew them (sdk/tests/vdp1_transp, 04-12-2026): over a
	// background of 0123H, an RGB sprite of the disc's words leaves 0000H, 0001H and 1234H with SPD 0 (bits 15 and
	// 14 both 0) and draws 7FFEH, 4210H, 8000H, FC00H and 801FH as they are; with SPD 1 every word is written.
	// The control: the native left every word without the MSB with SPD 0, 7FFEH and 4210H too.
	void rgbWordsWithoutMsb(bool spd)
	{
		Rig rig;
		const uint16_t words[8] = { 0x0000, 0x0001, 0x1234, 0x7FFE, 0x4210, 0x8000, 0xFC00, 0x801F };
		// The words the console left with SPD 0: the first three
		const int left = 3;
		const uint16_t back = 0x0123;
		for(int c = 0; c < 8; c++)
			rig.vram16(CHAR_ADDR + 2 * c, words[c]);
		rig.background(16, 8, 23, 8, back);
		Cmd cmd = Rig::sprite(CTRL_NORMAL, pmodMode(MODE_RGB) | (spd ? PMOD_SPD : 0), 8, 1);
		cmd.xa = 16; cmd.ya = 8;
		rig.list.push_back(cmd);
		for(int c = 0; c < 8; c++)
			rig.put(16 + c, 8, (spd || c >= left) ? words[c] : back);
		check(spd ? "RGB words without the MSB, SPD 1" : "RGB words without the MSB, SPD 0", "the console, #282's disc", rig.run());
	}

	void group_colour()
	{
		colourBank16();
		lookupTable();
		colourBank64();
		colourBank128();
		colourBank256();
		transparentPixelBank16Spd0();
		transparentPixelBank16Spd1();
		transparentPixelRgbSpd0();
		transparentPixelRgbSpd1();
		transparentPixelLutSpd0();
		transparentPixelLutSpd1();
		raceCarCommand(false);
		raceCarCommand(true);
		endCodesBank16Ecd0();
		endCodesBank16Ecd1();
		endCodesAtStart();
		endCodesBank256();
		endCodesRgb();
		endCodesBank8(MODE_BANK64, false);
		endCodesBank8(MODE_BANK64, true);
		endCodesBank8(MODE_BANK128, false);
		endCodesBank8(MODE_BANK128, true);
		endCodesInverted();
		nonTexturedColours(false);
		nonTexturedColours(true);
		rgbWordsWithoutMsb(false);
		rgbWordsWithoutMsb(true);
	}

	// ==== cases: clipping ====

	// The polygon every clipping case draws: (40,20)-(59,39) in magenta (31,0,31)
	static Cmd shapeP(uint16_t pmod)
	{
		return Rig::shape(CTRL_POLYGON, pmod, rgb(31, 0, 31), 40, 20, 59, 20, 59, 39, 40, 39);
	}

	// 7.1 (p.110-111, Figure 7.1): the system clipping line is drawn; the part of the polygon past it is not
	void sysClipLine()
	{
		Rig rig;
		rig.sysXC = 50; rig.sysYC = 30;
		rig.list.push_back(shapeP(0));
		rig.fill(40, 20, 50, 30, rgb(31, 0, 31));
		check("system clipping, its line drawn", "7.1 p.110-111, Figure 7.1", rig.run());
	}

	// Clip and Cmod (p.84), 7.2 (p.113, Figure 7.3(b)): user clipping enabled, Cmod 0 draws the inside of the
	// clip rectangle; the clip line itself is part of the inside
	void userClipInside()
	{
		Rig rig;
		rig.userXA = 44; rig.userYA = 24; rig.userXC = 52; rig.userYC = 32;
		rig.list.push_back(shapeP(PMOD_CLIP));
		rig.fill(44, 24, 52, 32, rgb(31, 0, 31));
		check("user clipping, inside", "Clip and Cmod p.84, 7.2 p.113, Figure 7.3(b)", rig.run());
	}

	// Clip and Cmod (p.84), 7.2 (p.113, Figure 7.3(c)): Cmod 1 draws the outside of the clip rectangle; the clip
	// line is part of the outside, so the inside (including the line) is not drawn
	void userClipOutside()
	{
		Rig rig;
		rig.userXA = 44; rig.userYA = 24; rig.userXC = 52; rig.userYC = 32;
		rig.list.push_back(shapeP(PMOD_CLIP | PMOD_CMOD));
		rig.fill(40, 20, 59, 39, rgb(31, 0, 31));
		rig.fill(44, 24, 52, 32, 0);
		check("user clipping, outside", "Clip and Cmod p.84, 7.2 p.113, Figure 7.3(c)", rig.run());
	}

	// Clip (p.84, Figure 7.3(a)): user clipping disabled; the user clip rectangle is ignored
	void userClipDisabled()
	{
		Rig rig;
		rig.userXA = 44; rig.userYA = 24; rig.userXC = 52; rig.userYC = 32;
		rig.list.push_back(shapeP(0));
		rig.fill(40, 20, 59, 39, rgb(31, 0, 31));
		check("user clipping disabled", "Clip p.84, Figure 7.3(a)", rig.run());
	}

	// 7.3 (p.117): the local coordinates shift the polygon's vertices but not the clipping rectangle, which is
	// in screen coordinates; the vertices are 10 less so the polygon still covers (40,20)-(59,39) on screen
	void userClipInsideLocal()
	{
		Rig rig;
		rig.localX = 10; rig.localY = 10;
		rig.userXA = 44; rig.userYA = 24; rig.userXC = 52; rig.userYC = 32;
		rig.list.push_back(Rig::shape(CTRL_POLYGON, PMOD_CLIP, rgb(31, 0, 31), 30, 10, 49, 10, 49, 29, 30, 29));
		rig.fill(44, 24, 52, 32, rgb(31, 0, 31));
		check("user clipping inside, with local coordinates", "7.3 p.117: the local coordinates don't move the clipping", rig.run());
	}

	// 7.2 (p.113, Figure 7.3(c)): system clipping is performed regardless of the user clipping mode; the polygon
	// is clipped to (40,20)-(55,35) by the system, then the user outside mode clears (44,24)-(52,32)
	void userClipOutsideSysClip()
	{
		Rig rig;
		rig.sysXC = 55; rig.sysYC = 35;
		rig.userXA = 44; rig.userYA = 24; rig.userXC = 52; rig.userYC = 32;
		rig.list.push_back(shapeP(PMOD_CLIP | PMOD_CMOD));
		rig.fill(40, 20, 55, 35, rgb(31, 0, 31));
		rig.fill(44, 24, 52, 32, 0);
		check("user clipping outside, inside the system clipping", "Clip and Cmod p.84, 7.2 p.113, Figure 7.3(c): system clipping is performed regardless", rig.run());
	}

	// Pclp (p.79, Figure 6.6 p.83): with pre-clipping enabled, a polygon entirely outside the system clipping
	// rectangle is not drawn
	void preClipOutside()
	{
		Rig rig;
		rig.sysXC = 50; rig.sysYC = 30;
		rig.list.push_back(Rig::shape(CTRL_POLYGON, 0, rgb(31, 0, 31), 60, 40, 79, 40, 79, 59, 60, 59));
		check("pre-clipping, a part entirely outside", "Pclp p.79, Figure 6.6 p.83", rig.run());
	}

	// Pclp (p.79, Figure 6.6 p.83): with pre-clipping disabled, a polygon entirely outside the system clipping
	// rectangle is still not drawn: Pclp turns off the calculation that judges whether clipping is needed, not
	// the clipping
	void preClipDisabledOutside()
	{
		Rig rig;
		rig.sysXC = 50; rig.sysYC = 30;
		rig.list.push_back(Rig::shape(CTRL_POLYGON, PMOD_PCLP, rgb(31, 0, 31), 60, 40, 79, 40, 79, 59, 60, 59));
		check("pre-clipping disabled, a part entirely outside", "Pclp p.79, Figure 6.6 p.83", rig.run());
	}

	// Pclp (p.79), 7.1 (p.111): with pre-clipping disabled, a polygon that crosses the system clipping boundary
	// is clipped to the boundary; the part inside is drawn
	void preClipDisabledCross()
	{
		Rig rig;
		rig.sysXC = 50; rig.sysYC = 30;
		rig.list.push_back(shapeP(PMOD_PCLP));
		rig.fill(40, 20, 50, 30, rgb(31, 0, 31));
		check("pre-clipping disabled, a part across the clipping", "Pclp p.79, 7.1 p.111", rig.run());
	}

	void group_clip()
	{
		sysClipLine();
		userClipInside();
		userClipOutside();
		userClipDisabled();
		userClipInsideLocal();
		userClipOutsideSysClip();
		preClipOutside();
		preClipDisabledOutside();
		preClipDisabledCross();
	}

	// ==== cases: calc ====

	// A Gouraud shading table's word (p.64-65): B, G, R in 5 bits each, as RGB code, without the MSB; 10H leaves a
	// colour as it is (Table 5.3)
	constexpr uint16_t grd(int r, int g, int b) { return static_cast<uint16_t>((b << 10) | (g << 5) | r); }

	// R +08H, G 0, B -08H
	constexpr uint16_t GRD_SHIFT = grd(0x18, 0x10, 0x08);

	// A polygon that fills (40,20)-(47,27), the shape every colour-calculation case draws
	static Cmd shapeQ(uint16_t pmod, uint16_t colr)
	{
		return Rig::shape(CTRL_POLYGON, pmod, colr, 40, 20, 47, 20, 47, 27, 40, 27);
	}

	// p.94: replace writes the colour as it is
	void calcReplace()
	{
		Rig rig;
		rig.background(40, 20, 47, 27, rgb(4, 8, 12));
		rig.list.push_back(shapeQ(CC_REPLACE, rgb(20, 12, 8)));
		rig.fill(40, 20, 47, 27, rgb(20, 12, 8));
		check("replace", "p.94", rig.run());
	}

	// p.94: shadow halves the background's luminance, whatever the part's colour; where the background's MSB is 0
	// (a colour bank word) nothing is done
	void calcShadow()
	{
		Rig rig;
		rig.background(40, 20, 43, 27, rgb(20, 12, 8));
		rig.background(44, 20, 47, 27, 0x0123);
		rig.list.push_back(shapeQ(CC_SHADOW, rgb(31, 31, 31)));
		rig.fill(40, 20, 43, 27, rgb(10, 6, 4));
		check("shadow", "p.94", rig.run());
	}

	// p.95: the same table twice quarters the luminance
	void calcShadowTwice()
	{
		Rig rig;
		rig.background(40, 20, 43, 27, rgb(20, 12, 8));
		rig.background(44, 20, 47, 27, 0x0123);
		rig.list.push_back(shapeQ(CC_SHADOW, rgb(31, 31, 31)));
		rig.list.push_back(shapeQ(CC_SHADOW, rgb(31, 31, 31)));
		rig.fill(40, 20, 43, 27, rgb(5, 3, 2));
		check("shadow twice", "p.95: the same table twice quarters the luminance", rig.run());
	}

	// p.94: transparent areas remain transparent
	void calcShadowSpriteTransparent()
	{
		Rig rig;
		// an 8 x 2 RGB character: transparent (0x0000) at even columns, white at odd
		for(int r = 0; r < 2; r++)
			for(int c = 0; c < 8; c++)
				rig.vram16(CHAR_ADDR + 2 * (r * 8 + c), c % 2 ? rgb(31, 31, 31) : 0x0000);
		rig.background(16, 8, 23, 9, rgb(20, 12, 8));
		Cmd cmd = Rig::sprite(CTRL_NORMAL, pmodMode(MODE_RGB) | CC_SHADOW, 8, 2);
		cmd.xa = 16; cmd.ya = 8;
		rig.list.push_back(cmd);
		for(int r = 0; r < 2; r++)
			for(int c = 0; c < 8; c++)
				rig.put(16 + c, 8 + r, c % 2 ? rgb(10, 6, 4) : rgb(20, 12, 8));
		check("shadow sprite, transparent dots", "p.94: transparent areas remain transparent", rig.run());
	}

	// p.95: half-luminance halves the colour's luminance and writes it
	void calcHalfLuminance()
	{
		Rig rig;
		rig.background(40, 20, 43, 27, rgb(4, 8, 12));
		rig.background(44, 20, 47, 27, 0x0123);
		rig.list.push_back(shapeQ(CC_HALF_LUM, rgb(20, 12, 8)));
		rig.fill(40, 20, 47, 27, rgb(10, 6, 4));
		check("half-luminance", "p.95", rig.run());
	}

	// p.95: half-transparency averages colour and background; MSB 0 underneath is replaced
	void calcHalfTransparency()
	{
		Rig rig;
		rig.background(40, 20, 43, 27, rgb(4, 8, 12));
		rig.background(44, 20, 47, 27, 0x0123);
		rig.list.push_back(shapeQ(CC_HALF_TRANS, rgb(20, 12, 8)));
		rig.fill(40, 20, 43, 27, rgb(12, 10, 10));
		rig.fill(44, 20, 47, 27, rgb(20, 12, 8));
		check("half-transparency", "p.95", rig.run());
	}

	// Table 5.3 p.65, p.95: Gouraud adds the table's offset to the colour
	void calcGouraud()
	{
		Rig rig;
		rig.table16(GRD_ADDR, { GRD_SHIFT, GRD_SHIFT, GRD_SHIFT, GRD_SHIFT });
		Cmd c = shapeQ(CC_GOURAUD, rgb(20, 12, 8));
		c.grda = static_cast<uint16_t>(GRD_ADDR / ADDR_UNIT);
		rig.list.push_back(c);
		rig.fill(40, 20, 47, 27, rgb(28, 12, 0));
		check("Gouraud", "Table 5.3 p.65, p.95", rig.run());
	}

	// p.64-65: below 00H is 00H, above 1FH is 1FH
	void calcGouraudClamped()
	{
		Rig rig;
		const uint16_t clamped = grd(0x1F, 0x00, 0x14);   // R +0FH, G -10H, B +04H
		rig.table16(GRD_ADDR, { clamped, clamped, clamped, clamped });
		Cmd c = shapeQ(CC_GOURAUD, rgb(20, 12, 8));
		c.grda = static_cast<uint16_t>(GRD_ADDR / ADDR_UNIT);
		rig.list.push_back(c);
		rig.fill(40, 20, 47, 27, rgb(31, 0, 12));
		check("Gouraud, clamped", "p.64-65: below 00H is 00H, above 1FH is 1FH", rig.run());
	}

	// p.65: the colours of the character pattern
	void calcGouraudSprite()
	{
		Rig rig;
		for(int r = 0; r < 2; r++)
			for(int c = 0; c < 8; c++)
				rig.vram16(CHAR_ADDR + 2 * (r * 8 + c), rgb(20, 12, 8));
		rig.table16(GRD_ADDR, { GRD_SHIFT, GRD_SHIFT, GRD_SHIFT, GRD_SHIFT });
		Cmd c = Rig::sprite(CTRL_NORMAL, pmodMode(MODE_RGB) | CC_GOURAUD, 8, 2);
		c.xa = 16; c.ya = 8;
		c.grda = static_cast<uint16_t>(GRD_ADDR / ADDR_UNIT);
		rig.list.push_back(c);
		rig.fill(16, 8, 23, 9, rgb(28, 12, 0));
		check("Gouraud on a sprite", "p.65: the colours of the character pattern", rig.run());
	}

	// p.64: two points for a line
	void calcGouraudLine()
	{
		Rig rig;
		rig.table16(GRD_ADDR, { GRD_SHIFT, GRD_SHIFT, GRD_SHIFT, GRD_SHIFT });
		Cmd c = Rig::shape(CTRL_LINE, CC_GOURAUD, rgb(20, 12, 8), 40, 40, 47, 40);
		c.grda = static_cast<uint16_t>(GRD_ADDR / ADDR_UNIT);
		rig.list.push_back(c);
		for(int x = 40; x <= 47; x++) rig.put(x, 40, rgb(28, 12, 0));
		check("Gouraud on a line", "p.64: two points for a line", rig.run());
	}

	// p.95: Gouraud and half-luminance
	void calcGouraudHalfLuminance()
	{
		Rig rig;
		rig.table16(GRD_ADDR, { GRD_SHIFT, GRD_SHIFT, GRD_SHIFT, GRD_SHIFT });
		Cmd c = shapeQ(CC_GOURAUD_HALF_LUM, rgb(20, 12, 8));
		c.grda = static_cast<uint16_t>(GRD_ADDR / ADDR_UNIT);
		rig.list.push_back(c);
		rig.fill(40, 20, 47, 27, rgb(14, 6, 0));
		check("Gouraud and half-luminance", "p.95", rig.run());
	}

	// p.95: Gouraud and half-transparency
	void calcGouraudHalfTransparency()
	{
		Rig rig;
		rig.background(40, 20, 43, 27, rgb(4, 8, 12));
		rig.background(44, 20, 47, 27, 0x0123);
		rig.table16(GRD_ADDR, { GRD_SHIFT, GRD_SHIFT, GRD_SHIFT, GRD_SHIFT });
		Cmd c = shapeQ(CC_GOURAUD_HALF_TRANS, rgb(20, 12, 8));
		c.grda = static_cast<uint16_t>(GRD_ADDR / ADDR_UNIT);
		rig.list.push_back(c);
		rig.fill(40, 20, 43, 27, rgb(16, 10, 6));
		rig.fill(44, 20, 47, 27, rgb(28, 12, 0));
		check("Gouraud and half-transparency", "p.95", rig.run());
	}

	// Gouraud with a different entry at each vertex (#285): the values for R, G, and B interpolated across
	// the four points (or two for lines) are added to the colour (p.64, Table 5.3 p.65), so the dot at
	// a vertex takes that vertex's entry. The colour is 10H in every channel, which an entry e turns into e, so a
	// vertex's dot is its entry as RGB code. Between the vertices only what the manual gives is checked: each channel
	// within its two vertices' entries and never turning back. The control: the native stepped before each dot (and
	// a line by its greedy length), so the first dot took a step from its vertex and the last stopped short.
	constexpr uint16_t GRD_NEUTRAL = 0x10;
	constexpr uint16_t GRD_VERTEX_A = grd(0x00, 0x1F, 0x10);
	constexpr uint16_t GRD_VERTEX_B = grd(0x1F, 0x10, 0x00);
	constexpr uint16_t GRD_VERTEX_C = grd(0x10, 0x00, 0x1F);
	constexpr uint16_t GRD_VERTEX_D = grd(0x1F, 0x1F, 0x00);
	constexpr uint16_t COLOUR_NEUTRAL = rgb(GRD_NEUTRAL, GRD_NEUTRAL, GRD_NEUTRAL);

	// the dot at (x, y) against a vertex's entry; "" when it is the entry's RGB code
	std::string vertexDot(const Rig& rig, const char* vertex, int x, int y, uint16_t entry)
	{
		const uint16_t got = rig.dot(x, y), want = static_cast<uint16_t>(RGB_MSB | entry);
		if(got == want) return {};
		char m[96];
		std::snprintf(m, sizeof m, "vertex %s (%d,%d): %04X, expected %04X", vertex, x, y, got, want);
		return m;
	}

	// a run of dots from one vertex's entry to another's: each channel within the two and monotonic
	std::string betweenDots(const Rig& rig, int x0, int y0, int dx, int dy, int n, uint16_t from, uint16_t to)
	{
		for(int ch = 0; ch < 3; ch++)
		{
			const int a = (from >> (5 * ch)) & 0x1F, b = (to >> (5 * ch)) & 0x1F;
			int prev = a;
			for(int k = 0; k < n; k++)
			{
				const int v = (rig.dot(x0 + k * dx, y0 + k * dy) >> (5 * ch)) & 0x1F;
				const bool inside = v >= std::min(a, b) && v <= std::max(a, b);
				const bool onward = (b >= a) ? v >= prev : v <= prev;
				if(!inside || !onward)
				{
					char m[128];
					std::snprintf(m, sizeof m, "(%d,%d) channel %d is %02X between %02X and %02X after %02X", x0 + k * dx, y0 + k * dy, ch, v, a, b, prev);
					return m;
				}
				prev = v;
			}
		}
		return {};
	}

	// a line's two dots at its vertices take A's and B's entries (two points, p.64); the issue's example, 1FH to 00H
	// over 16 dots, is its red channel
	void calcGouraudLineVertices()
	{
		Rig rig;
		rig.table16(GRD_ADDR, { GRD_VERTEX_B, GRD_VERTEX_A, GRD_NEUTRAL, GRD_NEUTRAL });
		Cmd c = Rig::shape(CTRL_LINE, CC_GOURAUD, COLOUR_NEUTRAL, 40, 40, 55, 40);
		c.grda = static_cast<uint16_t>(GRD_ADDR / ADDR_UNIT);
		rig.list.push_back(c);
		std::string what = rig.draw() ? std::string() : "the drawing did not finish";
		if(what.empty()) what = vertexDot(rig, "A", 40, 40, GRD_VERTEX_B);
		if(what.empty()) what = vertexDot(rig, "B", 55, 40, GRD_VERTEX_A);
		if(what.empty()) what = betweenDots(rig, 40, 40, 1, 0, 16, GRD_VERTEX_B, GRD_VERTEX_A);
		check("Gouraud on a line, each vertex its entry", "p.64, Table 5.3 p.65 (#285)", what);
	}

	// a polygon or a distorted sprite (CTRL_POLYGON or CTRL_DISTORTED) over (x0,y0)-(x0+15,y0+15), A to D clockwise
	// from the upper left (Figure 8.3 p.142): each corner takes its vertex's entry, and the four edges run between
	std::string gouraudQuad(uint16_t ctrl, int x0, int y0)
	{
		Rig rig;
		rig.table16(GRD_ADDR, { GRD_VERTEX_A, GRD_VERTEX_B, GRD_VERTEX_C, GRD_VERTEX_D });
		const int x1 = x0 + 15, y1 = y0 + 15;
		Cmd c;
		if(ctrl == CTRL_DISTORTED)
		{
			for(int r = 0; r < 16; r++)
				for(int col = 0; col < 16; col++) rig.vram16(CHAR_ADDR + 2 * (r * 16 + col), COLOUR_NEUTRAL);
			c = Rig::sprite(CTRL_DISTORTED, pmodMode(MODE_RGB) | CC_GOURAUD, 16, 16);
			c.xa = x0; c.ya = y0; c.xb = x1; c.yb = y0; c.xc = x1; c.yc = y1; c.xd = x0; c.yd = y1;
		}
		else c = Rig::shape(CTRL_POLYGON, CC_GOURAUD, COLOUR_NEUTRAL, x0, y0, x1, y0, x1, y1, x0, y1);
		c.grda = static_cast<uint16_t>(GRD_ADDR / ADDR_UNIT);
		rig.list.push_back(c);
		std::string what = rig.draw() ? std::string() : "the drawing did not finish";
		if(what.empty()) what = vertexDot(rig, "A", x0, y0, GRD_VERTEX_A);
		if(what.empty()) what = vertexDot(rig, "B", x1, y0, GRD_VERTEX_B);
		if(what.empty()) what = vertexDot(rig, "C", x1, y1, GRD_VERTEX_C);
		if(what.empty()) what = vertexDot(rig, "D", x0, y1, GRD_VERTEX_D);
		if(what.empty()) what = betweenDots(rig, x0, y0, 1, 0, 16, GRD_VERTEX_A, GRD_VERTEX_B);
		if(what.empty()) what = betweenDots(rig, x1, y0, 0, 1, 16, GRD_VERTEX_B, GRD_VERTEX_C);
		if(what.empty()) what = betweenDots(rig, x0, y1, 1, 0, 16, GRD_VERTEX_D, GRD_VERTEX_C);
		if(what.empty()) what = betweenDots(rig, x0, y0, 0, 1, 16, GRD_VERTEX_A, GRD_VERTEX_D);
		return what;
	}

	void calcGouraudPolygonVertices()
	{
		check("Gouraud on a polygon, each vertex its entry", "p.64, Table 5.3 p.65 (#285)", gouraudQuad(CTRL_POLYGON, 40, 60));
	}

	void calcGouraudDistortedVertices()
	{
		check("Gouraud on a distorted sprite, each vertex its entry", "p.64-65, Table 5.3 p.65 (#285)", gouraudQuad(CTRL_DISTORTED, 80, 60));
	}

	// Figure 6.8 p.85: the mesh draws only where (x + y) is even
	void calcMeshPolygon()
	{
		Rig rig;
		rig.list.push_back(shapeQ(PMOD_MESH, rgb(20, 12, 8)));
		for(int y = 20; y <= 27; y++)
			for(int x = 40; x <= 47; x++)
				if((x + y) % 2 == 0) rig.put(x, y, rgb(20, 12, 8));
		check("mesh, polygon", "Figure 6.8 p.85", rig.run());
	}

	// Figure 6.8 p.85: the mesh on a sprite
	void calcMeshSprite()
	{
		Rig rig;
		rig.char16(CHAR_W, CHAR_H, whereDot);
		Cmd c = Rig::sprite(CTRL_NORMAL, pmodMode(MODE_RGB) | PMOD_MESH, CHAR_W, CHAR_H);
		c.xa = 16; c.ya = 8;
		rig.list.push_back(c);
		for(int r = 0; r < CHAR_H; r++)
			for(int col = 0; col < CHAR_W; col++)
				if(((16 + col) + (8 + r)) % 2 == 0) rig.put(16 + col, 8 + r, whereDot(r, col));
		check("mesh, sprite", "Figure 6.8 p.85", rig.run());
	}

	// Figure 6.9 p.85: a 45-degree line from an odd point draws nothing
	void calcMeshLineOdd()
	{
		Rig rig;
		rig.list.push_back(Rig::shape(CTRL_LINE, PMOD_MESH, rgb(20, 12, 8), 41, 60, 50, 69));
		check("mesh, 45-degree line from an odd point", "Figure 6.9 p.85", rig.run());
	}

	// Figure 6.9 p.85: a 45-degree line from an even point draws the diagonal
	void calcMeshLineEven()
	{
		Rig rig;
		rig.list.push_back(Rig::shape(CTRL_LINE, PMOD_MESH, rgb(20, 12, 8), 40, 60, 49, 69));
		for(int i = 0; i <= 9; i++) rig.put(40 + i, 60 + i, rgb(20, 12, 8));
		check("mesh, 45-degree line from an even point", "Figure 6.9 p.85", rig.run());
	}

	// Figure 6.16 p.97: MSB on sets bit 15 of the background under non-transparent dots
	void calcMonSprite()
	{
		Rig rig;
		rig.background(16, 8, 23, 11, 0x0123);
		rig.background(24, 8, 31, 11, 0x0000);
		// a 16 x 4 RGB character: transparent where (r + c) % 4 == 0, white elsewhere
		for(int r = 0; r < CHAR_H; r++)
			for(int c = 0; c < CHAR_W; c++)
				rig.vram16(CHAR_ADDR + 2 * (r * CHAR_W + c), (r + c) % 4 == 0 ? 0x0000 : rgb(31, 31, 31));
		Cmd cmd = Rig::sprite(CTRL_NORMAL, pmodMode(MODE_RGB) | PMOD_MON, CHAR_W, CHAR_H);
		cmd.xa = 16; cmd.ya = 8;
		rig.list.push_back(cmd);
		for(int r = 0; r < CHAR_H; r++)
			for(int c = 0; c < CHAR_W; c++)
			{
				const int x = 16 + c, y = 8 + r;
				const uint16_t bg = (x >= 24) ? 0x0000 : 0x0123;
				rig.put(x, y, (r + c) % 4 == 0 ? bg : static_cast<uint16_t>(bg | FB_MSB));
			}
		check("MSB on, sprite", "Figure 6.16 p.97", rig.run());
	}

	// p.97: the non-textured colour is not reflected, the background's bit 15 is set
	void calcMonPolygon()
	{
		Rig rig;
		rig.background(40, 20, 43, 27, 0x0123);
		rig.background(44, 20, 47, 27, 0x0000);
		rig.list.push_back(shapeQ(PMOD_MON, rgb(31, 0, 0)));
		rig.fill(40, 20, 43, 27, 0x8123);
		rig.fill(44, 20, 47, 27, 0x8000);
		check("MSB on, polygon", "p.97: the non-textured colour is not reflected", rig.run());
	}

	// p.97: the non-textured colour is not reflected, so a polygon of colour 0000H sets bit 15 under every dot as
	// any other colour does (#282). The control: the native set none with 0000H.
	void calcMonPolygonColour0()
	{
		Rig rig;
		rig.background(40, 20, 43, 27, 0x0123);
		rig.background(44, 20, 47, 27, 0x0000);
		rig.list.push_back(shapeQ(PMOD_MON, 0x0000));
		rig.fill(40, 20, 43, 27, 0x8123);
		rig.fill(44, 20, 47, 27, 0x8000);
		check("MSB on, polygon of colour 0000H", "p.97: the non-textured colour is not reflected (#282)", rig.run());
	}

	// p.97: in the mesh condition, only the even (x + y) dots
	void calcMonMesh()
	{
		Rig rig;
		rig.background(40, 20, 43, 27, 0x0123);
		rig.background(44, 20, 47, 27, 0x0000);
		rig.list.push_back(shapeQ(PMOD_MON | PMOD_MESH, rgb(31, 0, 0)));
		for(int y = 20; y <= 27; y++)
			for(int x = 40; x <= 47; x++)
			{
				if((x + y) % 2 != 0) continue;
				const uint16_t bg = (x >= 44) ? 0x0000 : 0x0123;
				rig.put(x, y, static_cast<uint16_t>(bg | FB_MSB));
			}
		check("MSB on with mesh", "p.97: in the mesh condition", rig.run());
	}

	void group_calc()
	{
		calcReplace();
		calcShadow();
		calcShadowTwice();
		calcShadowSpriteTransparent();
		calcHalfLuminance();
		calcHalfTransparency();
		calcGouraud();
		calcGouraudClamped();
		calcGouraudSprite();
		calcGouraudLine();
		calcGouraudHalfLuminance();
		calcGouraudHalfTransparency();
		calcGouraudLineVertices();
		calcGouraudPolygonVertices();
		calcGouraudDistortedVertices();
		calcMeshPolygon();
		calcMeshSprite();
		calcMeshLineOdd();
		calcMeshLineEven();
		calcMonSprite();
		calcMonPolygon();
		calcMonPolygonColour0();
		calcMonMesh();
	}
}

int main()
{
	normalSprite();
	normalSpriteLocal();
	polygon();
	group_sprites();
	group_shapes();
	group_colour();
	group_clip();
	group_calc();

	std::printf("checks: %d of %d pass\n", checks - failed, checks);
	return failed ? 1 : 0;
}
