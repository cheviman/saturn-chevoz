/**
 *    Name:         compose.cpp
 *    Description:  The VDP2's composition against frames worked out by hand from the VDP2 manual (ST-058-R2),
 *                  #97: cell screens NBG0-NBG3, bitmaps, priorities, colour calculation, transparency, shadow
 *                  and the back screen; #115: the MSB shadow (the sprite shadow and the transparent shadow);
 *                  #116: the gradation calculation; #117: the sprite as one of the VDP2's images (a screen over a
 *                  sprite, the sprite's offset and ratio, the extended color calculation with the sprite as the top,
 *                  second and third image). Built with -DCOMPOSE_BEFORE_294 against the core before #117 the
 *                  sprite is put over the VDP2's frame, as that core did, and the #117 scenes fail.
 *                  saturn-fullset#264: a save state of another resolution.
 *    Version:      0.1.5
 *    Created:      28-11-2026
 *    Modified:     22-12-2026 (a state of another resolution loaded, with the gradation's buffers), 04-12-2026 (#117: the sprite among the images)
 *    Author:       Sebastian Toyos
 */
#include "machine/state_io.h"
#include "system_bus/system_bus.h"
#include "vdp1/vdp1.h"
#include "vdp2/vdp2.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace
{
	// the VDP2 register base on the Saturn bus (as cells.cpp: bus.writeWord(0x05F80000 + offset, value))
	constexpr uint32_t VDP2_REG_BASE = 0x05F80000u;
	// bytes per pixel in Vdp2::fb (RGBA)
	constexpr size_t RGBA = 4;

	// VDP2 registers (offsets from 25F80000H), ST-058-R2
	constexpr uint32_t TVMD = 0x00;      // TV screen mode, p.16
	constexpr uint32_t RAMCTL = 0x0E;    // VRAM control, p.45
	constexpr uint32_t CYCA0L = 0x10;    // VRAM cycle pattern, VRAM-A0 T0-T3, p.39
	constexpr uint32_t CYCA0U = 0x12;    // VRAM-A0 T4-T7
	constexpr uint32_t CYCA1L = 0x14;    // VRAM-A1 T0-T3
	constexpr uint32_t CYCA1U = 0x16;    // VRAM-A1 T4-T7
	constexpr uint32_t CYCB0L = 0x18;    // VRAM-B0 T0-T3
	constexpr uint32_t CYCB0U = 0x1A;    // VRAM-B0 T4-T7
	constexpr uint32_t CYCB1L = 0x1C;    // VRAM-B1 T0-T3
	constexpr uint32_t CYCB1U = 0x1E;    // VRAM-B1 T4-T7
	constexpr uint32_t BGON = 0x20;      // screen display enable, p.48
	constexpr uint32_t SFSEL = 0x24;     // special function code select, p.221
	constexpr uint32_t SFCODE = 0x26;    // special function code, p.222
	constexpr uint32_t CHCTLA = 0x28;    // character control A, p.60
	constexpr uint32_t CHCTLB = 0x2A;    // character control B, p.60
	constexpr uint32_t BMPNA = 0x2C;     // bitmap palette number A, p.111
	constexpr uint32_t PNCN0 = 0x30;     // pattern name control NBG0, p.70
	constexpr uint32_t PNCN_STRIDE = 2;  // PNCN1-3 follow every 2 bytes
	constexpr uint32_t PLSZ = 0x3A;      // plane size, p.78
	constexpr uint32_t MPOFN = 0x3C;     // map offset, p.85
	constexpr uint32_t MPABN0 = 0x40;    // map address A/B NBG0, p.86
	constexpr uint32_t MPCDN0 = 0x42;    // map address C/D NBG0, p.86
	constexpr uint32_t MAP_STRIDE = 4;   // NBG n's pair is at MPABN0 + n * MAP_STRIDE
	constexpr uint32_t LCTAU = 0xA8;     // line color screen table address, p.173
	constexpr uint32_t LCTAL = 0xAA;     // line color screen table address, lower word
	constexpr uint32_t BKTAU = 0xAC;     // back screen table address, p.176
	constexpr uint32_t BKTAL = 0xAE;     // back screen table address, lower word
	constexpr uint32_t SDCTL = 0xE2;     // shadow control, p.259
	constexpr uint32_t CRAOFA = 0xE4;    // color RAM address offset A, p.217
	constexpr uint32_t LNCLEN = 0xE8;    // line color screen enable, p.231
	constexpr uint32_t SFPRMD = 0xEA;    // special priority mode, p.229
	constexpr uint32_t CCCTL = 0xEC;     // color calculation control, p.240
	constexpr uint32_t SFCCMD = 0xEE;    // special color calculation mode, p.247
	constexpr uint32_t PRINA = 0xF8;     // priority NBG0 and NBG1, p.225
	constexpr uint32_t PRINB = 0xFA;     // priority NBG2 and NBG3, p.225
	constexpr uint32_t CCRNA = 0x108;    // color calculation ratio NBG0 and NBG1, p.243
	constexpr uint32_t CCRNB = 0x10A;    // color calculation ratio NBG2 and NBG3, p.243
	constexpr uint32_t CCRLB = 0x10E;    // color calculation ratio of the line color and back screens, p.243
	constexpr uint32_t CLOFEN = 0x110;   // color offset enable, p.251

	// TVMD values: DISP (bit 15), LSMD (bits 7-6), HRESO (bits 2-0), p.16
	constexpr uint16_t TV_320 = 0x8000;  // 320x224, not interlaced
	constexpr uint16_t TVMD_LSMD_MASK = 0xC0;
	constexpr uint16_t TVMD_LSMD_DOUBLE = 0xC0;
	constexpr int VDP1_BANK_W = 512;     // the VDP1 display bank's width at 16 bits a dot

	// Cycle patterns: VRAM-A's T0-T3 read the pattern names of NBG0-NBG3 (commands 0-3) and T4-T7 their
	// character patterns (commands 4-7), one read each, what 16 colours at x1 need (Tables 3.2 and 3.3, pp.33-34)
	constexpr uint16_t CYC_PN_NBG0_3 = 0x0123;
	constexpr uint16_t CYC_CG_NBG0_3 = 0x4567;
	constexpr uint16_t CYC_NONE = 0xFFFF;

	// Cell screen geometry, p.64
	constexpr uint32_t PAGE_BASE = 0x10000;   // NBG0's page in VRAM; NBG n's follows at n * PAGE_BYTES
	constexpr uint32_t PAGE_BYTES = 0x2000;   // 64 x 64 cells of 1 word
	constexpr int PAGE_CELLS = 64;            // cells per page row
	constexpr int CELL_PX = 8;                // cell width in dots
	constexpr int CHAR_BYTES = 32;            // 16-colour 8x8 character

	// Pattern name control: 1-word pattern names, p.70
	constexpr uint16_t PNCN_1WORD = 0x8000;

	// Back screen
	constexpr uint16_t BKTAU_VALUE = 0x0003;
	constexpr uint32_t BACK_ADDR = 0x60000;
	constexpr uint16_t BACK = 0x1208;         // r5 8, g5 16, b5 4
	constexpr std::array<int, 3> BACK_RGB = { 64, 128, 32 };

	// Colours in RGB555 (B bits 14-10, G 9-5, R 4-0); a channel's 8-bit value is the 5-bit one times 8, p.219
	constexpr uint16_t COL_RED = 0x001F;      // r5 31, g5 0, b5 0
	constexpr uint16_t COL_GREEN = 0x03E0;    // r5 0, g5 31, b5 0
	constexpr uint16_t COL_BLUE = 0x7C00;     // r5 0, g5 0, b5 31
	constexpr uint16_t COL_WHITE = 0x7FFF;    // r5 31, g5 31, b5 31

	using Rgb = std::array<int, 3>;
	using Expect = std::function<Rgb(int x, int y)>;
	// what an Expect returns for a pixel the manual leaves open (a //? in vdp2.cpp): check() does not compare it
	constexpr Rgb UNSPECIFIED = { -1, -1, -1 };

	Rgb add(const Rgb& a, const Rgb& b) { return { a[0] + b[0], a[1] + b[1], a[2] + b[2] }; }

	struct Rig
	{
		std::unique_ptr<saturn::SystemBus> bus = std::make_unique<saturn::SystemBus>();
		std::unique_ptr<saturn::Vdp2> vdp2 = std::make_unique<saturn::Vdp2>(bus.get());
		std::unique_ptr<saturn::Vdp1> vdp1;

		void reg(uint32_t off, uint16_t v) { bus->writeWord(VDP2_REG_BASE + off, v); }
		void vramWord(uint32_t addr, uint16_t v)
		{
			bus->vdp2Vram[addr] = static_cast<uint8_t>(v >> 8);
			bus->vdp2Vram[addr + 1] = static_cast<uint8_t>(v & 0xFF);
		}
		void cramWord(int index, uint16_t w)
		{
			bus->cram[index * 2] = static_cast<uint8_t>(w >> 8);
			bus->cram[index * 2 + 1] = static_cast<uint8_t>(w & 0xFF);
		}
		void solidChar(int charNo, int dot)
		{
			const uint32_t addr = static_cast<uint32_t>(charNo) * CHAR_BYTES;
			const uint8_t byte = static_cast<uint8_t>((dot << 4) | dot);
			for(int i = 0; i < CHAR_BYTES; i++)
				bus->vdp2Vram[addr + i] = byte;
		}
		void cellFill(int n, int cx0, int cx1, int cy0, int cy1, uint16_t pn)
		{
			const uint32_t page = PAGE_BASE + static_cast<uint32_t>(n) * PAGE_BYTES;
			for(int cy = cy0; cy <= cy1; cy++)
				for(int cx = cx0; cx <= cx1; cx++)
					vramWord(page + static_cast<uint32_t>(cy * PAGE_CELLS + cx) * 2, pn);
		}
		void cellScene()
		{
			reg(TVMD, TV_320);
			reg(RAMCTL, 0);
			reg(CYCA0L, CYC_PN_NBG0_3);
			reg(CYCA0U, CYC_CG_NBG0_3);
			reg(CYCA1L, CYC_NONE);
			reg(CYCA1U, CYC_NONE);
			reg(CYCB0L, CYC_NONE);
			reg(CYCB0U, CYC_NONE);
			reg(CYCB1L, CYC_NONE);
			reg(CYCB1U, CYC_NONE);
			reg(CHCTLA, 0);
			reg(CHCTLB, 0);
			for(int n = 0; n < 4; n++)
			{
				reg(PNCN0 + static_cast<uint32_t>(n) * PNCN_STRIDE, PNCN_1WORD);
				const int m = static_cast<int>((PAGE_BASE + static_cast<uint32_t>(n) * PAGE_BYTES) / PAGE_BYTES);
				const uint16_t mapVal = static_cast<uint16_t>((m << 8) | m);
				reg(MPABN0 + static_cast<uint32_t>(n) * MAP_STRIDE, mapVal);
				reg(MPCDN0 + static_cast<uint32_t>(n) * MAP_STRIDE, mapVal);
			}
			reg(PLSZ, 0);
			reg(MPOFN, 0);
			reg(BKTAU, BKTAU_VALUE);
			reg(BKTAL, 0);
			vramWord(BACK_ADDR, BACK);
		}
		uint16_t pn(int charNo, int palette)
		{
			return static_cast<uint16_t>((palette << 12) | charNo);
		}
		// a VDP1 display bank word, 16 bits per pixel, VDP1_BANK_W wide
		void spriteDot(int x, int y, uint16_t w)
		{
			if(!vdp1) vdp1 = std::make_unique<saturn::Vdp1>(bus.get());
			const size_t o = static_cast<size_t>(y * VDP1_BANK_W + x) * 2;
			vdp1->_fbDisplay[o] = static_cast<uint8_t>(w >> 8);
			vdp1->_fbDisplay[o + 1] = static_cast<uint8_t>(w & 0xFF);
		}
		// renders the frame (both fields of a double-density one) with the sprite layer's dots among the VDP2's
		// images, as machine::composeFrame does (#117). Built with -DCOMPOSE_BEFORE_294 against the core before
		// #117 it composes as that core could: the sprite put over the VDP2's finished frame.
		bool render()
		{
			if(vdp1) vdp1->publishSpriteWindow();
#if !defined(COMPOSE_BEFORE_294)
			if(vdp1) vdp1->publishSpriteLayer(vdp2->spriteDots);
#endif
			const bool twoFields = (vdp2->_r(TVMD) & TVMD_LSMD_MASK) == TVMD_LSMD_DOUBLE;
			for(int f = 0; f < (twoFields ? 2 : 1); f++)
			{
				vdp2->fieldForced = f;
				std::unique_ptr<saturn::Vdp2::Vdp2Config> cfg(vdp2->configFromRegisters());
				if(cfg->displayOff) return false;
				vdp2->render(cfg.get());
			}
#if defined(COMPOSE_BEFORE_294)
			if(vdp1)
			{
				const std::vector<uint8_t>& s = vdp1->compose(&vdp2->priorities, &vdp2->fb, &vdp2->shadowOk,
					&vdp2->fbBeforeOffset, &vdp2->spriteShown, &vdp2->_alpha, &vdp2->spriteLineColor);
				std::vector<uint8_t>& fb = vdp2->fb;
				for(size_t i = 0, n = std::min(s.size(), fb.size()); i + 3 < n; i += RGBA)
				{
					if(s[i + 3] == 0) continue;
					fb[i] = s[i]; fb[i + 1] = s[i + 1]; fb[i + 2] = s[i + 2];
				}
			}
#endif
			return true;
		}
	};

	int cases = 0, failed = 0;

	void check(const char* name, Rig& rig, int expectW, int expectH, const Expect& expect)
	{
		cases++;
		if(!rig.render()) { std::printf("%s: no picture\n", name); failed++; return; }
		const saturn::Vdp2& v = *rig.vdp2;
		if(v.width != expectW || v.height != expectH)
		{
			std::printf("%s: frame %dx%d, expected %dx%d\n", name, v.width, v.height, expectW, expectH);
			failed++;
			return;
		}
		int diff = 0, fx = -1, fy = -1;
		Rgb fe{}, fg{};
		for(int y = 0; y < v.height; y++)
		{
			for(int x = 0; x < v.width; x++)
			{
				const size_t o = (static_cast<size_t>(y) * v.width + x) * RGBA;
				const Rgb got = { v.fb[o], v.fb[o + 1], v.fb[o + 2] };
				const Rgb e = expect(x, y);
				if(e == UNSPECIFIED) continue;
				if(got != e)
				{
					if(diff == 0) { fx = x; fy = y; fe = e; fg = got; }
					diff++;
				}
			}
		}
		if(diff == 0) { std::printf("%s: same frame\n", name); return; }
		std::printf("%s: %d of %d pixels differ, first at (%d,%d): expected %02x%02x%02x, got %02x%02x%02x\n",
			name, diff, v.width * v.height, fx, fy, fe[0], fe[1], fe[2], fg[0], fg[1], fg[2]);
		failed++;
	}

	// Priority numbers (PRINA, PRINB, p.225): the first screen's in bits 2-0 (NBG0, NBG2), the second's in 10-8
	// (NBG1, NBG3); the sprite's register 0 (PRISA, p.209)
	constexpr uint16_t PRINA_N0_1 = 0x0001, PRINA_N0_5 = 0x0005, PRINA_N0_7 = 0x0007, PRINA_N1_1 = 0x0100;
	constexpr uint16_t PRINA_N0_2_N1_1 = 0x0102, PRINA_N0_3_N1_3 = 0x0303, PRINA_N0_4_N1_5 = 0x0504, PRINA_N0_6_N1_5 = 0x0506;
	constexpr uint16_t PRINB_N2_1 = 0x0001, PRINB_N2_4 = 0x0004, PRINB_N3_1 = 0x0100, PRINB_N3_6 = 0x0600;
	constexpr uint16_t PRINB_N2_3_N3_3 = 0x0303;
	constexpr uint16_t PRISA_S0_7 = 0x0007;
	// Color calculation ratios (CCRNA, p.243): N0CCRT in bits 4-0, N1CCRT in 12-8
	constexpr uint16_t CCRNA_N0_10_N1_3 = 0x030A, CCRNA_N0_20_N1_3 = 0x0314, CCRNA_N0_3_N1_20 = 0x1403, CCRNA_N0_10_N1_25 = 0x190A;
	// CRAOFA (p.217): N2CAOS 1 (bits 10-8), NBG2's colors 100H further in color RAM mode 0
	constexpr uint16_t CRAOFA_N2_1 = 0x0100;
	// Hi-res graphic A (HRESO 010B), 640x224, DISP (TVMD, p.16)
	constexpr uint16_t TV_640 = 0x8002;
	// Cycle patterns of the bitmap scenes (p.39-40), one 4-bit command a timing, T0 in bits 15-12: NBG0's character
	// read (4) at T0, at T0-T3; NBG1's (5) at T0-T1; F none
	constexpr uint16_t CYC_N0CG_T0 = 0x4FFF, CYC_N0CG_X4 = 0x4444, CYC_N1CG_X2 = 0x55FF;

	// --- Colours: a 5-bit channel's 8-bit value is the 5-bit one times 8 (Figure 10.6, p.219) ---
	struct Col { uint16_t w; Rgb rgb; };
	constexpr int RGB5_SCALE = 8;
	constexpr int RGB5_G_SHIFT = 5;
	constexpr int RGB5_B_SHIFT = 10;
	constexpr Col rgb5(int r5, int g5, int b5)
	{
		return { static_cast<uint16_t>((b5 << RGB5_B_SHIFT) | (g5 << RGB5_G_SHIFT) | r5), { r5 * RGB5_SCALE, g5 * RGB5_SCALE, b5 * RGB5_SCALE } };
	}
	constexpr Col C_A = rgb5(8, 0, 0);       // (64, 0, 0)
	constexpr Col C_B = rgb5(0, 8, 0);       // (0, 64, 0)
	constexpr Col C_C = rgb5(0, 0, 8);       // (0, 0, 64)
	constexpr Col C_B2 = rgb5(0, 16, 0);     // (0, 128, 0)
	constexpr Col C_C2 = rgb5(0, 0, 16);     // (0, 0, 128)
	constexpr Col C_D = rgb5(16, 8, 4);      // (128, 64, 32)
	constexpr Col C_E = rgb5(4, 4, 20);      // (32, 32, 160)
	constexpr Col C_RED = rgb5(31, 0, 0);    // (248, 0, 0)
	constexpr Col C_RED2 = rgb5(2, 0, 0);    // (16, 0, 0)
	constexpr Col C_BACK2 = rgb5(2, 30, 6);  // (16, 240, 48)
	constexpr int CHANNEL_MAX = 255;         // the add saturates at FFH (p.235)

	constexpr int HALF_X = 160;                   // the left half of the 320-dot screen
	constexpr int HALF_CELLS = HALF_X / CELL_PX;  // its cells
	constexpr int LAST_CELL_X = 39, LAST_CELL_Y = 27;   // 320 x 224 in 8 x 8 cells

	Rgb sat(const Rgb& a, const Rgb& b)
	{
		Rgb s = add(a, b);
		for(int& c : s) c = c > CHANNEL_MAX ? CHANNEL_MAX : c;
		return s;
	}
	Rgb half(const Rgb& a) { return { a[0] >> 1, a[1] >> 1, a[2] >> 1 }; }
	Expect everywhere(Rgb c) { return [c](int, int) -> Rgb { return c; }; }
	Expect leftRight(Rgb left, Rgb right) { return [left, right](int x, int) -> Rgb { return x < HALF_X ? left : right; }; }

	// --- More registers and bits (ST-058-R2) ---
	constexpr uint16_t BGON_N0 = 0x0001, BGON_N1 = 0x0002, BGON_N2 = 0x0004, BGON_N3 = 0x0008;   // xxON, p.48
	constexpr uint16_t BGON_N0TPON = 0x0100;      // N0TPON: NBG0's transparent code off, p.49
	constexpr uint16_t PNCN_2WORD = 0x0000;       // N0PNB 0: 2-word pattern names, p.70
	constexpr uint16_t CCCTL_N0 = 0x0001, CCCTL_N1 = 0x0002;   // N0CCEN, N1CCEN, p.240
	constexpr uint16_t CCCTL_LCCCEN = 0x0020;     // the line color screen's color calculation enable, p.240
	constexpr uint16_t CCCTL_CCMD = 0x0100;       // add as is, p.241
	constexpr uint16_t CCCTL_CCRTMD = 0x0200;     // the second image's ratio, p.241
	constexpr uint16_t CCCTL_EXCCEN = 0x0400;     // extended color calculation, p.241
	constexpr uint16_t RAMCTL_CRMD1 = 0x1000;     // color RAM mode 1 (2048 colors of RGB555), p.45
	constexpr uint16_t LNCLEN_N0 = 0x0001;        // N0LCEN, p.231
	constexpr uint16_t SDCTL_N0 = 0x0001;         // N0SDEN, p.259
	constexpr uint16_t SDCTL_BK = 0x0020;         // BKSDEN, p.259
	constexpr uint16_t SFPRMD_N0_CHAR = 0x0001;   // N0SPRM 01: the LSB per character, p.229
	constexpr uint16_t SFPRMD_N0_DOT = 0x0002;    // N0SPRM 10: the LSB per dot, p.229
	constexpr uint16_t SFCCMD_N0_CHAR = 0x0001;   // N0SCCM 01: per character, p.247
	constexpr uint16_t SFCCMD_N0_DOT = 0x0002;    // N0SCCM 10: per dot, p.247
	constexpr uint16_t SFCCMD_N0_MSB = 0x0003;    // N0SCCM 11: by the color data's MSB, p.247
	constexpr uint16_t SFSEL_N0_B = 0x0001;       // N0SFCS 1: NBG0 uses special function code B, p.221
	constexpr uint16_t SFCODE_A_DOTS_2_3 = 0x0002;   // SFCDA1: dots whose low 4 bits are 2 or 3, p.222
	constexpr uint16_t BKTAU_PER_LINE = 0x8003;   // BKCLMD (bit 15): one color a line, p.176
	constexpr uint16_t LCTAU_VALUE = 0x0003;      // the line color table at ((3 << 16) | 8000H) * 2 = 70000H, p.173
	constexpr uint16_t LCTAU_PER_LINE = 0x8003;   // LCCLMD (bit 15): one color a line, p.173
	constexpr uint16_t LCTAL_VALUE = 0x8000;
	constexpr uint32_t LNCL_ADDR = 0x70000;
	constexpr uint16_t CRAM_MSB = 0x8000;         // the color data's MSB, read by special color calculation mode 3, p.245

	// 2-word pattern names (Figure 4.7, p.69): a page of 64 x 64 cells of 2 words, here at 18000H (page number 6 of
	// 4000H, as the map registers take it for 2-word names and 1x1 cells, p.83), past the four 1-word pages
	constexpr uint32_t PAGE2_ADDR = 0x18000;
	constexpr uint32_t PAGE2_BYTES = 0x4000;
	constexpr uint16_t PN2_PR = 0x2000;           // bit 29, the special priority bit
	constexpr uint16_t PN2_CC = 0x1000;           // bit 28, the special color calculation bit

	// NBG0 with 2-word names, filling cells cx0..cx1 of every row with character `ch`, palette 0, and `flags`
	void nbg0TwoWords(Rig& r)
	{
		r.reg(PNCN0, PNCN_2WORD);
		const uint16_t m = static_cast<uint16_t>(PAGE2_ADDR / PAGE2_BYTES);
		r.reg(MPABN0, static_cast<uint16_t>((m << 8) | m));
		r.reg(MPCDN0, static_cast<uint16_t>((m << 8) | m));
	}
	void cellFill2(Rig& r, int cx0, int cx1, int ch, uint16_t flags)
	{
		for(int cy = 0; cy <= LAST_CELL_Y; cy++)
			for(int cx = cx0; cx <= cx1; cx++)
			{
				const uint32_t a = PAGE2_ADDR + static_cast<uint32_t>(cy * PAGE_CELLS + cx) * 4;
				r.vramWord(a, flags);
				r.vramWord(a + 2, static_cast<uint16_t>(ch));
			}
	}
	// screen n covering cells cx0..cx1 of every row with character `ch` (dot `ch`, colour `c` at index ch)
	void screen(Rig& r, int n, int cx0, int cx1, int ch, const Col& c)
	{
		r.solidChar(ch, ch);
		r.cramWord(ch, c.w);
		r.cellFill(n, cx0, cx1, 0, LAST_CELL_Y, r.pn(ch, 0));
	}

	// Two frames that must be the same (a rule the manual gives as a relation, not as a value: the ratio's
	// arithmetic is #50's)
	void checkSame(const char* name, Rig& a, Rig& b)
	{
		cases++;
		if(!a.render() || !b.render()) { std::printf("%s: no picture\n", name); failed++; return; }
		if(a.vdp2->fb != b.vdp2->fb) { std::printf("%s: the two frames differ\n", name); failed++; return; }
		std::printf("%s: same frame\n", name);
	}
	void checkDiffer(const char* name, Rig& a, Rig& b)
	{
		cases++;
		if(!a.render() || !b.render()) { std::printf("%s: no picture\n", name); failed++; return; }
		if(a.vdp2->fb == b.vdp2->fb) { std::printf("%s: the two frames are the same, they must differ\n", name); failed++; return; }
		std::printf("%s: frames differ, as they must\n", name);
	}

	// --- Bitmaps (4.9, pp.93-111) ---
	constexpr uint16_t CHCTLA_N0_BITMAP = 0x0002;     // N0BMEN, p.60
	constexpr uint16_t CHCTLA_N0_256 = 0x0010;        // N0CHCN 1
	constexpr uint16_t CHCTLA_N0_2048 = 0x0020;       // N0CHCN 2
	constexpr uint16_t CHCTLA_N0_32K = 0x0030;        // N0CHCN 3
	constexpr uint16_t CHCTLA_N0_1024X256 = 0x0008;   // N0BMSZ 2 (bits 3-2): 1024 x 256
	constexpr uint16_t CHCTLA_N1_BITMAP_256 = 0x1200; // N1BMEN (bit 9), N1CHCN 1 (bits 13-12)
	constexpr uint16_t MPOFN_N1_1 = 0x0010;           // N1MP 1: NBG1's bitmap at 20000H, p.85
	constexpr uint32_t N1_BITMAP_ADDR = 0x20000;
	constexpr uint16_t MPOFN_N0_1 = 0x0001;           // N0MP 1: NBG0's bitmap at 20000H, p.85
	constexpr uint32_t N0_BITMAP_ADDR = 0x20000;
	constexpr uint16_t BMPNA_N0_2 = 0x0002;           // N0BMP 2: palette number bits 6-4 = 2, p.111
	constexpr uint16_t BMPNA_N0_7 = 0x0007;
	constexpr uint16_t BMPNA_N1_1 = 0x0100;           // N1BMP 1 (bits 10-8)
	constexpr uint16_t BMPNA_N0_SPR = 0x0020;         // N0BMPR, p.111
	constexpr uint16_t SCXIN0 = 0x70;                 // NBG0's horizontal scroll, integer part, p.123
	constexpr int BMP_W = 512, BMP_W_WIDE = 1024, BMP_H = 256;
	// the cycle patterns of a bitmap NBG0 (NBG1): its character reads, command 4 (5), at T0 onwards, as many as its
	// colours take at x1 (Table 3.3, p.34): 1 for 16 colours, 2 for 256, 4 for 2048 and 32,768
	void bitmapScene(Rig& r, uint16_t tvmd, uint16_t chctla, uint16_t cycA0L)
	{
		r.cellScene();
		r.reg(TVMD, tvmd);
		r.reg(CYCA0L, cycA0L);
		r.reg(CYCA0U, CYC_NONE);
		r.reg(CHCTLA, chctla);
	}
	void dot4(Rig& r, uint32_t base, int w, int x, int y, int dot)
	{
		const uint32_t a = base + static_cast<uint32_t>(y * w + x) / 2;
		uint8_t& b = r.bus->vdp2Vram[a];
		b = (x & 1) ? static_cast<uint8_t>((b & 0xF0) | dot) : static_cast<uint8_t>((b & 0x0F) | (dot << 4));
	}

	void casesBitmap()
	{
		{
			// 16 colours, 512 x 256: the palette number is BMPNA's 3 bits over the dot's 4, a 0 between (Figure 4.18,
			// p.111): index (2 << 8) | 3 = 203H. The left half holds dot 3, the right dot 0, transparent (p.57).
			Rig r; bitmapScene(r, TV_320, CHCTLA_N0_BITMAP, CYC_N0CG_T0);
			r.reg(BGON, BGON_N0); r.reg(PRINA, PRINA_N0_1); r.reg(BMPNA, BMPNA_N0_2);
			for(int y = 0; y < BMP_H; y++) for(int x = 0; x < HALF_X; x++) dot4(r, 0, BMP_W, x, y, 3);
			r.cramWord(0x203, C_D.w);
			r.cramWord(3, C_E.w);   // what the dot would show without the palette number
			check("bitmap_nbg0_16_palette_number", r, 320, 224, leftRight(C_D.rgb, BACK_RGB));
		}
		{
			// 256 colours on NBG1 at 20000H: palette number N1BMP 1 over 8 dot bits, index 145H (Figure 4.18, p.111)
			Rig r; bitmapScene(r, TV_320, CHCTLA_N1_BITMAP_256, CYC_N1CG_X2);
			r.reg(BGON, BGON_N1); r.reg(PRINA, PRINA_N1_1); r.reg(MPOFN, MPOFN_N1_1); r.reg(BMPNA, BMPNA_N1_1);
			for(int y = 0; y < BMP_H; y++) for(int x = 0; x < HALF_X; x++) r.bus->vdp2Vram[N1_BITMAP_ADDR + y * BMP_W + x] = 0x45;
			r.cramWord(0x145, C_D.w);
			check("bitmap_nbg1_256_palette_number", r, 320, 224, leftRight(C_D.rgb, BACK_RGB));
		}
		{
			// 2048 colours: the dot is the whole 11-bit color code and the palette number is not used (p.111)
			Rig r; bitmapScene(r, TV_320, CHCTLA_N0_BITMAP | CHCTLA_N0_2048, CYC_N0CG_X4);
			r.reg(BGON, BGON_N0); r.reg(PRINA, PRINA_N0_1); r.reg(BMPNA, BMPNA_N0_7);
			for(int y = 0; y < BMP_H; y++) for(int x = 0; x < HALF_X; x++) r.vramWord(static_cast<uint32_t>((y * BMP_W + x) * 2), 0x1A5);
			r.cramWord(0x1A5, C_D.w);
			check("bitmap_nbg0_2048_no_palette_number", r, 320, 224, leftRight(C_D.rgb, BACK_RGB));
		}
		{
			// 1024 x 256 (N0BMSZ 2): scrolled 600 dots right, the screen's dot 0 is the bitmap's 600, which only a
			// 1024-wide bitmap holds apart from 88 (Table 4.9, p.93)
			Rig r; bitmapScene(r, TV_320, CHCTLA_N0_BITMAP | CHCTLA_N0_1024X256, CYC_N0CG_T0);
			r.reg(BGON, BGON_N0); r.reg(PRINA, PRINA_N0_1); r.reg(SCXIN0, 600);
			for(int y = 0; y < BMP_H; y++) for(int x = 600; x < 700; x++) dot4(r, 0, BMP_W_WIDE, x, y, 1);
			r.cramWord(1, C_D.w);
			check("bitmap_1024x256_scroll", r, 320, 224, [](int x, int) -> Rgb { return x < 100 ? C_D.rgb : BACK_RGB; });
		}
		{
			// Hi-res (640 dots) with a 512-wide bitmap: the image tiles horizontally (p.93); 32,768 colours,
			// 4 reads in T0-T3 (hi-res has 4 timings, p.31)
			Rig r; bitmapScene(r, TV_640, CHCTLA_N0_BITMAP | CHCTLA_N0_32K, CYC_N0CG_X4);
			r.reg(BGON, BGON_N0); r.reg(PRINA, PRINA_N0_1);
			for(int y = 0; y < BMP_H; y++) for(int x = 0; x < 100; x++) r.vramWord(static_cast<uint32_t>((y * BMP_W + x) * 2), static_cast<uint16_t>(CRAM_MSB | C_D.w));
			check("bitmap_512_repeats_in_hires", r, 640, 224, [](int x, int) -> Rgb { return (x % BMP_W) < 100 ? C_D.rgb : BACK_RGB; });
		}
	}

	// --- NBG2 and NBG3 (cell screens of 16 or 256 colours, no zoom: pp.47, 60) ---
	void casesNbg23()
	{
		// NBG2 alone: priority 1, character 1 dot 3 (blue), x 0-39 (320 px), all rows.
		// The back screen is behind but NBG2 covers the whole frame.
		{
			Rig r;
			r.cellScene();
			r.reg(BGON, BGON_N2);
			r.reg(PRINB, PRINB_N2_1);
			r.solidChar(1, 3);
			r.cramWord(3, COL_BLUE);
			r.cellFill(2, 0, 39, 0, 27, r.pn(1, 0));
			check("nbg2_alone", r, 320, 224, [](int, int) -> Rgb { return { 0, 0, 248 }; });
		}
		{
			// NBG2 alone, palette number 3 of the pattern name over the dot, plus CRAOFA's N2CAOS 1 (x 100H in color
			// RAM mode 0, p.217): index 100H + (3 << 4) + 5 = 135H
			Rig r; r.cellScene();
			r.reg(BGON, BGON_N2); r.reg(PRINB, PRINB_N2_1); r.reg(CRAOFA, CRAOFA_N2_1);
			r.solidChar(1, 5);
			r.cramWord(0x135, C_D.w);
			r.cramWord(0x035, C_E.w);   // without the offset
			r.cellFill(2, 0, LAST_CELL_X, 0, LAST_CELL_Y, r.pn(1, 3));
			check("nbg2_palette_and_cram_offset", r, 320, 224, everywhere(C_D.rgb));
		}
		{
			// NBG3 on the left half, its priority in PRINB bits 10-8 (p.225)
			Rig r; r.cellScene();
			r.reg(BGON, BGON_N3); r.reg(PRINB, PRINB_N3_1);
			screen(r, 3, 0, HALF_CELLS - 1, 2, C_RED);
			check("nbg3_left_half", r, 320, 224, leftRight(C_RED.rgb, BACK_RGB));
		}
	}

	// --- Priorities (11.1 and 11.2, pp.224-229) ---
	void casesPriority()
	{
		{
			// equal priority numbers: NBG0 over NBG1 over NBG2 over NBG3 (Table 11.1, p.224)
			Rig r; r.cellScene();
			r.reg(BGON, BGON_N0 | BGON_N1 | BGON_N2 | BGON_N3); r.reg(PRINA, PRINA_N0_3_N1_3); r.reg(PRINB, PRINB_N2_3_N3_3);
			screen(r, 0, 0, 9, 1, C_A); screen(r, 1, 0, 19, 2, C_B); screen(r, 2, 0, 29, 3, C_C); screen(r, 3, 0, LAST_CELL_X, 4, C_D);
			check("priority_equal_table_11_1", r, 320, 224, [](int x, int) -> Rgb {
				return x < 80 ? C_A.rgb : x < 160 ? C_B.rgb : x < 240 ? C_C.rgb : C_D.rgb;
			});
		}
		{
			// a higher number is in front whatever the screen: NBG3 6 over NBG0 5 (p.224)
			Rig r; r.cellScene();
			r.reg(BGON, BGON_N0 | BGON_N3); r.reg(PRINA, PRINA_N0_5); r.reg(PRINB, PRINB_N3_6);
			screen(r, 0, 0, LAST_CELL_X, 1, C_A); screen(r, 3, 0, HALF_CELLS - 1, 2, C_B);
			check("priority_number_wins", r, 320, 224, leftRight(C_B.rgb, C_A.rgb));
		}
		{
			// priority 0 is transparent (p.224): NBG0 at 0 shows nothing, NBG1 at 1 on the left half
			Rig r; r.cellScene();
			r.reg(BGON, BGON_N0 | BGON_N1); r.reg(PRINA, PRINA_N1_1);
			screen(r, 0, 0, LAST_CELL_X, 1, C_A); screen(r, 1, 0, HALF_CELLS - 1, 2, C_B);
			check("priority_zero_transparent", r, 320, 224, leftRight(C_B.rgb, BACK_RGB));
		}
		// Special priority per character (mode 1, p.227): NBG0's register 4, its cells' PR bit the LSB: 5 on the left
		// half (PR 1), 4 on the right; NBG1 at 5. Equal at 5, NBG0 is in front (Table 11.1); at 4 it is behind. NBG0
		// is drawn before NBG1 (register 4 < 5), so drawing order alone would put NBG1 everywhere.
		const auto spcScene = [](Rig& r, uint16_t sfprmd, uint16_t leftFlags) {
			r.cellScene(); nbg0TwoWords(r);
			r.reg(BGON, BGON_N0 | BGON_N1); r.reg(PRINA, PRINA_N0_4_N1_5); r.reg(SFPRMD, sfprmd);
			r.solidChar(1, 1); r.cramWord(1, C_A.w);
			cellFill2(r, 0, HALF_CELLS - 1, 1, leftFlags); cellFill2(r, HALF_CELLS, LAST_CELL_X, 1, 0);
			screen(r, 1, 0, LAST_CELL_X, 2, C_B);
		};
		{ Rig r; spcScene(r, SFPRMD_N0_CHAR, PN2_PR); check("special_priority_character", r, 320, 224, leftRight(C_A.rgb, C_B.rgb)); }
		// control: mode 0, the register's 4 everywhere
		{ Rig r; spcScene(r, 0, PN2_PR); check("special_priority_mode0_control", r, 320, 224, everywhere(C_B.rgb)); }
		{
			// the LSB from a character can make the number 0, transparent (p.229): register 1, PR 0 on the right half
			Rig r; r.cellScene(); nbg0TwoWords(r);
			r.reg(BGON, BGON_N0); r.reg(PRINA, PRINA_N0_1); r.reg(SFPRMD, SFPRMD_N0_CHAR);
			r.solidChar(1, 1); r.cramWord(1, C_A.w);
			cellFill2(r, 0, HALF_CELLS - 1, 1, PN2_PR); cellFill2(r, HALF_CELLS, LAST_CELL_X, 1, 0);
			check("special_priority_to_zero", r, 320, 224, leftRight(C_A.rgb, BACK_RGB));
		}
		// Special priority per dot (mode 2, p.227): the LSB is 1 only on dots in the special function code, in
		// characters with PR 1. Left half character 1 (dot 2, in code A's 2-3), right half character 3 (dot 4, not in it).
		const auto spdScene = [](Rig& r, uint16_t sfsel, uint16_t flags) {
			r.cellScene(); nbg0TwoWords(r);
			r.reg(BGON, BGON_N0 | BGON_N1); r.reg(PRINA, PRINA_N0_4_N1_5); r.reg(SFPRMD, SFPRMD_N0_DOT);
			r.reg(SFCODE, SFCODE_A_DOTS_2_3); r.reg(SFSEL, sfsel);
			r.solidChar(1, 2); r.cramWord(2, C_A.w);
			r.solidChar(3, 4); r.cramWord(4, C_C.w);
			cellFill2(r, 0, HALF_CELLS - 1, 1, flags); cellFill2(r, HALF_CELLS, LAST_CELL_X, 3, flags);
			screen(r, 1, 0, LAST_CELL_X, 5, C_B);
		};
		{ Rig r; spdScene(r, 0, PN2_PR); check("special_priority_dot", r, 320, 224, leftRight(C_A.rgb, C_B.rgb)); }
		// controls: PR 0 (the code alone does not do it); NBG0 on code B, which is empty
		{ Rig r; spdScene(r, 0, 0); check("special_priority_dot_needs_pr", r, 320, 224, everywhere(C_B.rgb)); }
		{ Rig r; spdScene(r, SFSEL_N0_B, PN2_PR); check("special_priority_dot_code_b", r, 320, 224, everywhere(C_B.rgb)); }
	}

	// --- Transparency (p.57; xxTPON, p.49) ---
	void casesTransparency()
	{
		// NBG0 (priority 2) has dot 1 on the left half and character 0 (every dot 0) on the right; NBG1 (1) under it
		const auto scene = [](Rig& r, uint16_t bgonExtra) {
			r.cellScene();
			r.reg(BGON, static_cast<uint16_t>(BGON_N0 | BGON_N1 | bgonExtra)); r.reg(PRINA, PRINA_N0_2_N1_1);
			screen(r, 0, 0, HALF_CELLS - 1, 1, C_A);
			r.cellFill(0, HALF_CELLS, LAST_CELL_X, 0, LAST_CELL_Y, r.pn(0, 0));
			r.cramWord(0, C_E.w);   // the palette's lead color, what dot 0 shows with the code off
			screen(r, 1, 0, LAST_CELL_X, 2, C_B);
		};
		{ Rig r; scene(r, 0); check("transparent_code_palette", r, 320, 224, leftRight(C_A.rgb, C_B.rgb)); }
		{ Rig r; scene(r, BGON_N0TPON); check("transparent_code_off", r, 320, 224, leftRight(C_A.rgb, C_E.rgb)); }
		// RGB: a dot whose MSB is 0 is transparent; with N0TPON its RGB shows (p.57)
		const auto rgbScene = [](Rig& r, uint16_t bgonExtra) {
			bitmapScene(r, TV_320, CHCTLA_N0_BITMAP | CHCTLA_N0_32K, CYC_N0CG_X4);
			r.reg(BGON, static_cast<uint16_t>(BGON_N0 | bgonExtra)); r.reg(PRINA, PRINA_N0_1);
			for(int y = 0; y < BMP_H; y++)
				for(int x = 0; x < BMP_W; x++)
					r.vramWord(static_cast<uint32_t>((y * BMP_W + x) * 2), x < HALF_X ? static_cast<uint16_t>(CRAM_MSB | C_D.w) : C_RED.w);
		};
		{ Rig r; rgbScene(r, 0); check("transparent_code_rgb_msb", r, 320, 224, leftRight(C_D.rgb, BACK_RGB)); }
		{ Rig r; rgbScene(r, BGON_N0TPON); check("transparent_code_rgb_off", r, 320, 224, leftRight(C_D.rgb, C_RED.rgb)); }
	}

	// --- Color calculation (chapter 12, pp.234-247) ---
	// Add mode (CCMD, p.241) gives exact values; the ratio's arithmetic is #50's, so the ratio modes are checked
	// as relations. NBG0 priority 6, NBG1 5, NBG2 4, each over the whole screen.
	void threeScreens(Rig& r, const Col& c0, const Col& c1, const Col& c2)
	{
		r.cellScene();
		r.reg(BGON, BGON_N0 | BGON_N1 | BGON_N2); r.reg(PRINA, PRINA_N0_6_N1_5); r.reg(PRINB, PRINB_N2_4);
		screen(r, 0, 0, LAST_CELL_X, 1, c0); screen(r, 1, 0, LAST_CELL_X, 2, c1); screen(r, 2, 0, LAST_CELL_X, 3, c2);
	}
	void lineColorTable(Rig& r, uint16_t lctau, int lines, const std::function<int(int)>& indexOfLine)
	{
		r.reg(LCTAU, lctau); r.reg(LCTAL, LCTAL_VALUE);
		for(int j = 0; j < lines; j++) r.vramWord(LNCL_ADDR + static_cast<uint32_t>(j) * 2, static_cast<uint16_t>(indexOfLine(j)));
	}
	constexpr int LNCL_INDEX = 0x20, LNCL_INDEX_ODD = 0x21;

	void casesColorCalc()
	{
		{
			// add: top + second, NBG0 over the back screen (p.235)
			Rig r; r.cellScene(); r.reg(BGON, BGON_N0); r.reg(PRINA, PRINA_N0_1); screen(r, 0, 0, LAST_CELL_X, 1, C_A);
			r.reg(CCCTL, CCCTL_N0 | CCCTL_CCMD);
			check("cc_add_over_back", r, 320, 224, everywhere(sat(C_A.rgb, BACK_RGB)));
		}
		{
			// addition results above FFH saturate to FFH (p.235)
			Rig r; threeScreens(r, C_RED, C_RED2, C_C);
			r.reg(CCCTL, CCCTL_N0 | CCCTL_CCMD);
			check("cc_add_saturates", r, 320, 224, everywhere({ CHANNEL_MAX, 0, 0 }));
		}
		{
			// between the top image and the second only (p.234): NBG0 + NBG1, NBG1's own color calculation (it is on)
			// not taking NBG2 in, as it would if each screen blended with what is under it
			Rig r; threeScreens(r, C_A, C_B, C_C);
			r.reg(CCCTL, CCCTL_N0 | CCCTL_N1 | CCCTL_CCMD);
			check("cc_top_and_second_only", r, 320, 224, everywhere(sat(C_A.rgb, C_B.rgb)));
		}
		{
			// the top image decides whether color calculation is done (p.241): NBG0 off over NBG1 on, no calculation
			Rig r; threeScreens(r, C_A, C_B, C_C);
			r.reg(CCCTL, CCCTL_N1 | CCCTL_CCMD);
			check("cc_top_image_enable_decides", r, 320, 224, everywhere(C_A.rgb));
		}
		{
			// CCRTMD (p.241): the ratio is the second image's screen's. The frame with NBG0's ratio 3 and NBG1's 20
			// under CCRTMD is the frame with NBG0's 20 under the top image's ratio.
			Rig a; threeScreens(a, C_D, C_E, C_C); a.reg(CCCTL, CCCTL_N0 | CCCTL_CCRTMD); a.reg(CCRNA, CCRNA_N0_3_N1_20);
			Rig b; threeScreens(b, C_D, C_E, C_C); b.reg(CCCTL, CCCTL_N0); b.reg(CCRNA, CCRNA_N0_20_N1_3);
			checkSame("cc_ratio_second_image", a, b);
			Rig c; threeScreens(c, C_D, C_E, C_C);
			checkDiffer("cc_ratio_blends", b, c);   // control: the ratio 20 does change the frame
		}
		{
			// without CCRTMD the second image's ratio does not count (p.235)
			Rig a; threeScreens(a, C_D, C_E, C_C); a.reg(CCCTL, CCCTL_N0); a.reg(CCRNA, CCRNA_N0_10_N1_3);
			Rig b; threeScreens(b, C_D, C_E, C_C); b.reg(CCCTL, CCCTL_N0); b.reg(CCRNA, CCRNA_N0_10_N1_25);
			checkSame("cc_ratio_top_image", a, b);
		}
		{
			// line color insertion (11.3, p.230; LNCLEN, p.231): NBG0 is the top image and its second image is the
			// line color screen, not NBG1
			Rig r; threeScreens(r, C_A, C_B, C_C);
			r.reg(CCCTL, CCCTL_N0 | CCCTL_CCMD); r.reg(LNCLEN, LNCLEN_N0);
			lineColorTable(r, LCTAU_VALUE, 1, [](int) { return LNCL_INDEX; });
			r.cramWord(LNCL_INDEX, C_C2.w);
			check("lnc_inserted", r, 320, 224, everywhere(sat(C_A.rgb, C_C2.rgb)));
		}
		{
			// one line color a line (LCCLMD, p.173): even lines index 20H, odd 21H
			Rig r; threeScreens(r, C_A, C_B, C_C);
			r.reg(CCCTL, CCCTL_N0 | CCCTL_CCMD); r.reg(LNCLEN, LNCLEN_N0);
			lineColorTable(r, LCTAU_PER_LINE, 224, [](int j) { return (j & 1) ? LNCL_INDEX_ODD : LNCL_INDEX; });
			r.cramWord(LNCL_INDEX, C_C2.w); r.cramWord(LNCL_INDEX_ODD, C_B2.w);
			check("lnc_per_line", r, 320, 224, [](int, int y) -> Rgb { return sat(C_A.rgb, (y & 1) ? C_B2.rgb : C_C2.rgb); });
		}
		{
			// added solely within the screen's second image section (p.231): NBG0 covers the left
			// half only; on the right NBG1 is the top image, without the addition, and adds the back screen
			Rig r; r.cellScene();
			r.reg(BGON, BGON_N0 | BGON_N1); r.reg(PRINA, PRINA_N0_6_N1_5);
			screen(r, 0, 0, HALF_CELLS - 1, 1, C_A); screen(r, 1, 0, LAST_CELL_X, 2, C_B);
			r.reg(CCCTL, CCCTL_N0 | CCCTL_N1 | CCCTL_CCMD); r.reg(LNCLEN, LNCLEN_N0);
			lineColorTable(r, LCTAU_VALUE, 1, [](int) { return LNCL_INDEX; });
			r.cramWord(LNCL_INDEX, C_C2.w);
			check("lnc_only_under_its_top_image", r, 320, 224, leftRight(sat(C_A.rgb, C_C2.rgb), sat(C_B.rgb, BACK_RGB)));
		}
	}

	// --- Extended color calculation (p.236, Figure 12.3 p.237, Table 12.2 p.238) ---
	void casesExtended()
	{
		{
			// color RAM mode 0, no line color: the second image's enable bit 1, 2:2:0, the second image is NBG1/2 + NBG2/2
			Rig r; threeScreens(r, C_A, C_B2, C_C2);
			r.reg(CCCTL, CCCTL_N0 | CCCTL_N1 | CCCTL_CCMD | CCCTL_EXCCEN);
			check("extended_2_2_0", r, 320, 224, everywhere(sat(C_A.rgb, add(half(C_B2.rgb), half(C_C2.rgb)))));
		}
		{
			// the second image's enable bit 0: 4:0:0, the second image as it is
			Rig r; threeScreens(r, C_A, C_B2, C_C2);
			r.reg(CCCTL, CCCTL_N0 | CCCTL_CCMD | CCCTL_EXCCEN);
			check("extended_second_off_4_0_0", r, 320, 224, everywhere(sat(C_A.rgb, C_B2.rgb)));
		}
		{
			// color RAM mode 1: the third image (NBG2) in palette format, 4:0:0 whatever the enable bits
			Rig r; threeScreens(r, C_A, C_B2, C_C2);
			r.reg(RAMCTL, RAMCTL_CRMD1);
			r.reg(CCCTL, CCCTL_N0 | CCCTL_N1 | CCCTL_CCMD | CCCTL_EXCCEN);
			check("extended_cram1_palette_third_4_0_0", r, 320, 224, everywhere(sat(C_A.rgb, C_B2.rgb)));
		}
		// with the line color screen inserted (mode 0): the line color is the second image, NBG1 the third
		const auto lncScene = [](Rig& r, uint16_t ccctl) {
			threeScreens(r, C_A, C_B2, C_C2);
			r.reg(CCCTL, static_cast<uint16_t>(CCCTL_N0 | CCCTL_CCMD | CCCTL_EXCCEN | ccctl)); r.reg(LNCLEN, LNCLEN_N0);
			lineColorTable(r, LCTAU_VALUE, 1, [](int) { return LNCL_INDEX; });
			r.cramWord(LNCL_INDEX, C_C2.w);
		};
		{
			// LCCCEN 1, the third image's enable bit 0: 2:2:0, line color/2 + NBG1/2
			Rig r; lncScene(r, CCCTL_LCCCEN);
			check("extended_lnc_2_2_0", r, 320, 224, everywhere(sat(C_A.rgb, add(half(C_C2.rgb), half(C_B2.rgb)))));
		}
		{
			// LCCCEN 1 and the third image's bit 1: 2:1:0 as our copy of Table 12.2 reads it (vdp2.cpp's //?), line
			// color/2 + NBG1/4, NBG2 (the fourth) left out
			Rig r; lncScene(r, CCCTL_LCCCEN | CCCTL_N1);
			const Rgb third = { C_B2.rgb[0] >> 2, C_B2.rgb[1] >> 2, C_B2.rgb[2] >> 2 };
			check("extended_lnc_2_1_0", r, 320, 224, everywhere(sat(C_A.rgb, add(half(C_C2.rgb), third))));
		}
		{
			// LCCCEN 0: 4:0:0, the line color as it is
			Rig r; lncScene(r, CCCTL_N1);
			check("extended_lnc_off_4_0_0", r, 320, 224, everywhere(sat(C_A.rgb, C_C2.rgb)));
		}
	}

	// --- Special color calculation (12.3, pp.245-247) ---
	void casesSpecialCc()
	{
		// NBG0 over the back screen, add mode, 2-word names: left half character 1, right half character 3
		const auto scene = [](Rig& r, uint16_t sfccmd, uint16_t leftFlags, uint16_t rightFlags, int leftDot, int rightDot) {
			r.cellScene(); nbg0TwoWords(r);
			r.reg(BGON, BGON_N0); r.reg(PRINA, PRINA_N0_1); r.reg(SFCCMD, sfccmd); r.reg(SFCODE, SFCODE_A_DOTS_2_3);
			r.reg(CCCTL, CCCTL_N0 | CCCTL_CCMD);
			r.solidChar(1, leftDot); r.cramWord(leftDot, C_A.w);
			r.solidChar(3, rightDot); r.cramWord(rightDot, C_A.w);
			cellFill2(r, 0, HALF_CELLS - 1, 1, leftFlags); cellFill2(r, HALF_CELLS, LAST_CELL_X, 3, rightFlags);
		};
		const Rgb blended = sat(C_A.rgb, BACK_RGB);
		// mode 1: the character's CC bit
		{ Rig r; scene(r, SFCCMD_N0_CHAR, PN2_CC, 0, 1, 5); check("special_cc_character", r, 320, 224, leftRight(blended, C_A.rgb)); }
		// control, mode 0: every character
		{ Rig r; scene(r, 0, PN2_CC, 0, 1, 5); check("special_cc_mode0_control", r, 320, 224, everywhere(blended)); }
		// mode 2: CC bit and the dot in the code: dot 2 (in code A) on the left, dot 4 on the right, both CC 1
		{ Rig r; scene(r, SFCCMD_N0_DOT, PN2_CC, PN2_CC, 2, 4); check("special_cc_dot", r, 320, 224, leftRight(blended, C_A.rgb)); }
		// control: the code alone, CC bit 0
		{ Rig r; scene(r, SFCCMD_N0_DOT, 0, 0, 2, 4); check("special_cc_dot_needs_cc_bit", r, 320, 224, everywhere(C_A.rgb)); }
		{
			// mode 3: the color data's MSB, on the left half's color only
			Rig r; scene(r, SFCCMD_N0_MSB, 0, 0, 1, 5);
			r.cramWord(1, static_cast<uint16_t>(CRAM_MSB | C_A.w));
			check("special_cc_msb", r, 320, 224, leftRight(blended, C_A.rgb));
		}
		{
			// mode 3 on an RGB screen: always (p.245)
			Rig r; bitmapScene(r, TV_320, CHCTLA_N0_BITMAP | CHCTLA_N0_32K, CYC_N0CG_X4);
			r.reg(BGON, BGON_N0); r.reg(PRINA, PRINA_N0_1); r.reg(SFCCMD, SFCCMD_N0_MSB); r.reg(CCCTL, CCCTL_N0 | CCCTL_CCMD);
			for(int y = 0; y < BMP_H; y++) for(int x = 0; x < BMP_W; x++) r.vramWord(static_cast<uint32_t>((y * BMP_W + x) * 2), static_cast<uint16_t>(CRAM_MSB | C_A.w));
			check("special_cc_msb_rgb_always", r, 320, 224, everywhere(blended));
		}
		{
			// a bitmap's special priority bit is BMPNA's (p.111, p.227): NBG0 a 16-colour bitmap at 20000H (N0MP 1,
			// clear of NBG1's characters and page) at register 4, mode 1, N0BMPR 1 gives 5, equal to NBG1's 5 and in
			// front of it; the cell scene's T4 reads its dots (one read, Table 3.3, p.34)
			Rig r; r.cellScene();
			r.reg(CHCTLA, CHCTLA_N0_BITMAP); r.reg(MPOFN, MPOFN_N0_1);
			r.reg(BGON, BGON_N0 | BGON_N1); r.reg(PRINA, PRINA_N0_4_N1_5); r.reg(SFPRMD, SFPRMD_N0_CHAR); r.reg(BMPNA, BMPNA_N0_SPR);
			for(int y = 0; y < BMP_H; y++) for(int x = 0; x < HALF_X; x++) dot4(r, N0_BITMAP_ADDR, BMP_W, x, y, 1);
			r.cramWord(1, C_A.w);
			screen(r, 1, 0, LAST_CELL_X, 2, C_B);
			check("special_priority_bitmap", r, 320, 224, leftRight(C_A.rgb, C_B.rgb));
		}
	}

	// --- The back screen (7.2, p.175) and shadow (chapter 14, pp.256-259) ---
	constexpr uint32_t SPCTL = 0xE0;              // sprite control: type 0, palette sprites (SPCLMD 0), p.207
	constexpr uint32_t PRISA = 0xF0;              // sprite priority register 0, bits 2-0, p.209
	constexpr uint16_t NORMAL_SHADOW_TYPE0 = 0x07FE;   // type 0's normal shadow: dot color bits 10-1 at 1, bit 0 at 0 (Figure 14.3, p.257)
	void shadowScene(Rig& r, uint16_t sdctl, bool nbg0)
	{
		r.cellScene();
		if(nbg0) { r.reg(BGON, BGON_N0); r.reg(PRINA, PRINA_N0_7); screen(r, 0, 0, LAST_CELL_X, 1, C_D); }
		r.reg(SDCTL, sdctl);
		r.reg(SPCTL, 0); r.reg(PRISA, PRISA_S0_7);   // the sprite's priority 7: ties NBG0's 7 and wins (p.224)
		for(int y = 0; y < 224; y++) for(int x = 0; x < HALF_X; x++) r.spriteDot(x, y, NORMAL_SHADOW_TYPE0);
	}

	void casesBackShadow()
	{
		{
			// one color a line (BKCLMD, p.176): even lines BACK, odd BACK2
			Rig r; r.cellScene(); r.reg(BGON, 0); r.reg(BKTAU, BKTAU_PER_LINE);
			for(int j = 0; j < 224; j++) r.vramWord(BACK_ADDR + static_cast<uint32_t>(j) * 2, (j & 1) ? C_BACK2.w : BACK);
			check("back_per_line", r, 320, 224, [](int, int y) -> Rgb { return (y & 1) ? C_BACK2.rgb : BACK_RGB; });
		}
		// normal shadow (p.256): the sprite is transparent and the screen under it, if its SDCTL bit is on, shows at
		// half brightness
		{ Rig r; shadowScene(r, SDCTL_N0, true); check("shadow_normal_nbg0", r, 320, 224, leftRight(half(C_D.rgb), C_D.rgb)); }
		{ Rig r; shadowScene(r, 0, true); check("shadow_refused_by_sdctl", r, 320, 224, everywhere(C_D.rgb)); }
		{ Rig r; shadowScene(r, SDCTL_BK, false); check("shadow_normal_back", r, 320, 224, leftRight(half(BACK_RGB), BACK_RGB)); }
	}
	// --- The gradation calculation (12.2, pp.238-239; CCCTL BOKEN and BOKN, p.240) ---
	// "(2 dots left display coordinates color data) : (1 dot left display coordinates color data) : (display
	// coordinates color data) = 1:1:2", each in quarters of its RGB data (p.238): the designated screen's own dots,
	// and the result is the second image wherever that screen is the top or the second image (Figure 12.4, p.239).
	// The colours are 5-bit values of multiples of 4, so the quarters are exact whichever width the chip divides at.
	constexpr uint16_t CCCTL_N2 = 0x0004;            // N2CCEN, p.240
	constexpr uint16_t CCCTL_BOKEN = 0x8000;         // BOKEN, bit 15, p.240
	constexpr uint16_t CCCTL_BOKN_NBG0 = 0x2000;     // BOKN 010: NBG0 or RBG1, bits 14-12, p.240
	constexpr uint16_t CCCTL_BOKN_NBG1 = 0x4000;     // BOKN 100: NBG1 or EXBG
	constexpr uint16_t CCCTL_BOKN_NBG2 = 0x5000;     // BOKN 101: NBG2
	constexpr uint16_t PRINA_N0_6_N1_4 = 0x0406;     // PRINA, p.225
	constexpr uint16_t PRINB_N2_2 = 0x0002;          // PRINB, p.225
	constexpr Col C_GP = rgb5(8, 0, 4);              // (64, 0, 32), a quarter (16, 0, 8)
	constexpr Col C_GQ = rgb5(0, 8, 12);             // (0, 64, 96), a quarter (0, 16, 24)
	constexpr int GRAD_A_CELLS = 10;                 // NBG0 (screen A of Figure 12.4) over x 0-79
	constexpr int GRAD_A_X = GRAD_A_CELLS * CELL_PX;
	constexpr int GRAD_B_X = HALF_X;                 // NBG1 (screen B) over x 0-159
	constexpr int GRAD_STRIPE = CELL_PX;             // the designated screen alternates its two colours every 8 dots
	constexpr int GRAD_LEFT_DOTS = 2;                // the line's first two dots have no two dots to their left

	Rgb quarter(const Rgb& c) { return { c[0] >> 2, c[1] >> 2, c[2] >> 2 }; }
	// the designated screen's dot at x, its stripes
	Rgb stripe(int x) { return ((x / GRAD_STRIPE) & 1) ? C_GQ.rgb : C_GP.rgb; }
	// the gradation's result at x (p.238), for x >= 2
	Rgb shaded(int x)
	{
		const Rgb a = quarter(stripe(x - 2)), b = quarter(stripe(x - 1)), c = quarter(stripe(x));
		return { a[0] + b[0] + 2 * c[0], a[1] + b[1] + 2 * c[1], a[2] + b[2] + 2 * c[2] };
	}
	// Figure 12.4's scene: screen A (NBG0, priority 6) over x 0-79, B (NBG1, 4) over x 0-159, C (NBG2, 2) over the
	// whole line in stripes; every screen's color calculation on, in add mode (exact values, p.235)
	void gradationScene(Rig& r, uint16_t ccctl)
	{
		r.cellScene();
		r.reg(BGON, BGON_N0 | BGON_N1 | BGON_N2); r.reg(PRINA, PRINA_N0_6_N1_4); r.reg(PRINB, PRINB_N2_2);
		screen(r, 0, 0, GRAD_A_CELLS - 1, 1, C_A); screen(r, 1, 0, HALF_CELLS - 1, 2, C_B);
		r.solidChar(3, 3); r.cramWord(3, C_GP.w); r.solidChar(4, 4); r.cramWord(4, C_GQ.w);
		for(int cx = 0; cx <= LAST_CELL_X; cx++) r.cellFill(2, cx, cx, 0, LAST_CELL_Y, r.pn((cx & 1) ? 4 : 3, 0));
		r.reg(CCCTL, static_cast<uint16_t>(CCCTL_N0 | CCCTL_N1 | CCCTL_N2 | CCCTL_CCMD | ccctl));
	}
	// NBG0 alone, a 32,768-colour bitmap in the same stripes, its color calculation on in add mode over the back
	// screen
	void gradationBitmap(Rig& r, uint16_t tvmd, uint16_t ccctl)
	{
		bitmapScene(r, tvmd, CHCTLA_N0_BITMAP | CHCTLA_N0_32K, CYC_N0CG_X4);
		r.reg(BGON, BGON_N0); r.reg(PRINA, PRINA_N0_1);
		for(int y = 0; y < BMP_H; y++)
			for(int x = 0; x < BMP_W; x++)
				r.vramWord(static_cast<uint32_t>((y * BMP_W + x) * 2), static_cast<uint16_t>(CRAM_MSB | (((x / GRAD_STRIPE) & 1) ? C_GQ.w : C_GP.w)));
		r.reg(CCCTL, static_cast<uint16_t>(CCCTL_N0 | CCCTL_CCMD | ccctl));
	}

	void casesGradation()
	{
		{
			// Figure 12.4 with NBG2 designated: where A is the top image its second is B, untouched; where B is the
			// top its second is C shaded; where C is the top its second (the back screen) is C shaded too
			Rig r; gradationScene(r, CCCTL_BOKEN | CCCTL_BOKN_NBG2);
			check("gradation_figure_12_4", r, 320, 224, [](int x, int) -> Rgb {
				if(x < GRAD_A_X) return sat(C_A.rgb, C_B.rgb);
				if(x < GRAD_B_X) return sat(C_B.rgb, shaded(x));
				return sat(stripe(x), shaded(x));
			});
		}
		{
			// control, BOKEN 0 with BOKN still NBG2: the plain top and second images
			Rig r; gradationScene(r, CCCTL_BOKN_NBG2);
			check("gradation_boken_off_control", r, 320, 224, [](int x, int) -> Rgb {
				if(x < GRAD_A_X) return sat(C_A.rgb, C_B.rgb);
				if(x < GRAD_B_X) return sat(C_B.rgb, stripe(x));
				return sat(stripe(x), BACK_RGB);
			});
		}
		{
			// control, BOKN NBG1: B (one colour) is shaded to itself where it is the top or the second image, and C is
			// not shaded. The line's first two dots, where B is the second image, are the manual's open point.
			Rig r; gradationScene(r, CCCTL_BOKEN | CCCTL_BOKN_NBG1);
			check("gradation_other_screen_control", r, 320, 224, [](int x, int) -> Rgb {
				if(x < GRAD_LEFT_DOTS) return UNSPECIFIED;
				if(x < GRAD_A_X) return sat(C_A.rgb, C_B.rgb);
				if(x < GRAD_B_X) return sat(C_B.rgb, C_B.rgb);
				return sat(stripe(x), BACK_RGB);
			});
		}
		{
			// an RGB format bitmap is shaded as a palette screen is: the top image NBG0 adds its own shaded dots
			Rig r; gradationBitmap(r, TV_320, CCCTL_BOKEN | CCCTL_BOKN_NBG0);
			check("gradation_bitmap_normal_mode", r, 320, 224, [](int x, int) -> Rgb {
				return x < GRAD_LEFT_DOTS ? UNSPECIFIED : sat(stripe(x), shaded(x));
			});
		}
		{
			// The gradation is for the Normal TV screen mode only (p.238): in hi-res the frame is the one
			// with BOKEN 0. What the chip does there is not in the manual; this pins vdp2.cpp's choice (its //?).
			Rig a; gradationBitmap(a, TV_640, CCCTL_BOKEN | CCCTL_BOKN_NBG0);
			Rig b; gradationBitmap(b, TV_640, CCCTL_BOKN_NBG0);
			checkSame("gradation_refused_hires", a, b);
		}
		{
			// "... and the color RAM mode is mode 0" (p.238): in color RAM mode 1 the frame is the one with BOKEN 0,
			// the same choice as hi-res
			Rig a; gradationScene(a, CCCTL_BOKEN | CCCTL_BOKN_NBG2); a.reg(RAMCTL, RAMCTL_CRMD1);
			Rig b; gradationScene(b, CCCTL_BOKN_NBG2); b.reg(RAMCTL, RAMCTL_CRMD1);
			checkSame("gradation_refused_cram_mode1", a, b);
		}
	}

	// --- The MSB shadow (chapter 14, Figure 14.5 and SDCTL, p.259), #115 ---
	constexpr uint16_t SDCTL_TPSDSL = 0x0100;     // TPSDSL (bit 8): enables the transparent shadow sprite, p.259
	constexpr uint32_t PRISB = 0xF2;              // sprite priority register 2 in bits 2-0, p.209
	constexpr uint16_t PRISB_S2_7 = 0x0007;
	constexpr uint16_t SPCTL_SPWINEN = 0x0010;    // the sprite window on: types 2-7's MSB is its bit, p.187 and p.207
	constexpr uint16_t SPCTL_SPCLMD = 0x0020;     // palette and RGB mixed: an MSB of 1 is an RGB dot, p.203 and p.207
	constexpr uint16_t SPRITE_MSB = 0x8000;       // the SD bit of types 2-7 (Figure 14.5, p.259)
	constexpr uint16_t TRANSPARENT_SHADOW = 0x8000;   // MSB 1 and the other 15 bits 0 (Figure 14.5, p.259)
	constexpr uint16_t NORMAL_SHADOW_TYPE2 = 0x07FE;  // type 2's normal shadow (Figure 14.3, p.257)
	constexpr int MSB_TYPE_FIRST = 2, MSB_TYPE_LAST = 7;   // the types whose bit 15 is the shadow bit (p.259)
	constexpr int SPRITE_COLOR = 5;               // a dot color every type 2-7 holds in its low 9 bits and none takes
	                                              // for a normal shadow; types 2-7 with PR and CC bits 0 take sprite
	                                              // registers 0 (PRISA, CCRSA)
	constexpr Col C_SPRITE = C_E;
	constexpr Col C_RGB_DOT = rgb5(SPRITE_COLOR, 0, 0);   // 8005H read as RGB: r5 5 (Figure 9.2, p.203)

	// NBG0 (C_D at priority 7, or none: the back screen) and the left half of the screen covered by sprite dots 'w'
	// of type 'type' at sprite priority 7, which ties NBG0's 7 and wins (p.224). Sprite color 5 is C_SPRITE.
	void msbScene(Rig& r, uint16_t sdctl, bool nbg0, uint16_t spctl, uint16_t w)
	{
		r.cellScene();
		if(nbg0) { r.reg(BGON, BGON_N0); r.reg(PRINA, PRINA_N0_7); screen(r, 0, 0, LAST_CELL_X, 1, C_D); }
		r.reg(SDCTL, sdctl);
		r.reg(SPCTL, spctl); r.reg(PRISA, PRISA_S0_7); r.reg(PRISB, PRISB_S2_7);
		r.cramWord(SPRITE_COLOR, C_SPRITE.w);
		for(int y = 0; y < 224; y++) for(int x = 0; x < HALF_X; x++) r.spriteDot(x, y, w);
	}

	void casesMsbShadow()
	{
		char name[64];
		for(int t = MSB_TYPE_FIRST; t <= MSB_TYPE_LAST; t++)
		{
			const uint16_t type = static_cast<uint16_t>(t);
			// The transparent shadow: the dot is not drawn and the screen under it, if its SDCTL bit is on, shows at half
			// brightness, as the normal shadow (SDCTL's shadow enable bits are for the normal and the transparent shadow)
			std::snprintf(name, sizeof name, "msb_transparent_type%d", t);
			{ Rig r; msbScene(r, SDCTL_TPSDSL | SDCTL_N0, true, type, TRANSPARENT_SHADOW); check(name, r, 320, 224, leftRight(half(C_D.rgb), C_D.rgb)); }
			std::snprintf(name, sizeof name, "msb_transparent_back_type%d", t);
			{ Rig r; msbScene(r, SDCTL_TPSDSL | SDCTL_BK, false, type, TRANSPARENT_SHADOW); check(name, r, 320, 224, leftRight(half(BACK_RGB), BACK_RGB)); }
			// The sprite shadow: the dot is drawn and darkened itself, whatever SDCTL holds (a sprite used as
			// a shadow applies the shadow function to itself, p.259)
			std::snprintf(name, sizeof name, "msb_sprite_type%d", t);
			{ Rig r; msbScene(r, 0, true, type, static_cast<uint16_t>(SPRITE_MSB | SPRITE_COLOR)); check(name, r, 320, 224, leftRight(half(C_SPRITE.rgb), C_D.rgb)); }
			// Control: the same dot without the MSB is a plain sprite dot
			std::snprintf(name, sizeof name, "msb_control_no_msb_type%d", t);
			{ Rig r; msbScene(r, SDCTL_TPSDSL | SDCTL_N0, true, type, SPRITE_COLOR); check(name, r, 320, 224, leftRight(C_SPRITE.rgb, C_D.rgb)); }
		}
		// Controls of the transparent shadow: TPSDSL 0 leaves the word transparent and the screen whole; with TPSDSL
		// 1 a screen whose SDCTL bit is off is not darkened
		{ Rig r; msbScene(r, SDCTL_N0, true, 2, TRANSPARENT_SHADOW); check("msb_transparent_tpsdsl_off", r, 320, 224, everywhere(C_D.rgb)); }
		{ Rig r; msbScene(r, SDCTL_TPSDSL | SDCTL_BK, true, 2, TRANSPARENT_SHADOW); check("msb_transparent_nbg0_sden_off", r, 320, 224, everywhere(C_D.rgb)); }
		// Control: a word that meets the normal shadow's condition is a normal shadow with its MSB at 1 too (the X bits of
		// Figure 14.5 must not meet it): with N0SDEN NBG0 is darkened, without it the dot leaves NBG0 whole
		{ Rig r; msbScene(r, SDCTL_N0, true, 2, static_cast<uint16_t>(SPRITE_MSB | NORMAL_SHADOW_TYPE2)); check("msb_normal_wins", r, 320, 224, leftRight(half(C_D.rgb), C_D.rgb)); }
		{ Rig r; msbScene(r, 0, true, 2, static_cast<uint16_t>(SPRITE_MSB | NORMAL_SHADOW_TYPE2)); check("msb_normal_wins_sden_off", r, 320, 224, everywhere(C_D.rgb)); }
		// Control: a type without the shadow bit. Type 0's bits 15-14 are the priority (Figure 9.1, p.201): 8005H is
		// register 2's priority 7 and color 5, drawn whole
		{ Rig r; msbScene(r, SDCTL_TPSDSL | SDCTL_N0, true, 0, static_cast<uint16_t>(SPRITE_MSB | SPRITE_COLOR)); check("msb_control_type0", r, 320, 224, leftRight(C_SPRITE.rgb, C_D.rgb)); }
		// Control: palette and RGB mixed (SPCLMD 1) makes the MSB the RGB flag and the shadow bit is taken as 0 (p.203):
		// 8005H is an RGB dot, drawn whole
		{ Rig r; msbScene(r, 0, true, static_cast<uint16_t>(SPCTL_SPCLMD | 2), static_cast<uint16_t>(SPRITE_MSB | SPRITE_COLOR)); check("msb_control_rgb_mode", r, 320, 224, leftRight(C_RGB_DOT.rgb, C_D.rgb)); }
		// Control: with the sprite window on (SPWINEN) the MSB of types 2-7 is the window's bit (p.187), read here as
		// that alone (vdp1.cpp's //?): 8005H is drawn whole, no window being enabled on the sprite layer
		{ Rig r; msbScene(r, 0, true, static_cast<uint16_t>(SPCTL_SPWINEN | 2), static_cast<uint16_t>(SPRITE_MSB | SPRITE_COLOR)); check("msb_control_sprite_window", r, 320, 224, leftRight(C_SPRITE.rgb, C_D.rgb)); }
	}

	// --- The sprite as one of the VDP2's images (#117) ---
	// A sprite dot is an image at its pixel with its own priority number, in front of the scroll screens at an equal
	// number (Table 11.1, p.224); a screen in front of it blends with it, its second image (12.1, p.234), and the
	// extended color calculation takes it as the second, third or fourth image (Figure 12.3, p.237, Table 12.2,
	// p.238). The add mode (CCMD, p.235) gives exact values; the ratio is checked as a relation (#50).
	constexpr uint32_t CLOFSL = 0x112;            // color offset select, p.252 (0: offset A)
	constexpr uint32_t COAR = 0x114;              // color offset A, red, a signed 9-bit value, p.253
	constexpr uint32_t CCRSA = 0x100;             // sprite color calculation ratio registers 0 (bits 4-0) and 1, p.210
	constexpr uint16_t CCCTL_SPCCEN = 0x0040;     // SPCCEN, bit 6: the sprite's color calculation enable, p.240
	constexpr uint16_t CLOFEN_SPCOEN = 0x0040;    // SPCOEN, bit 6: the sprite's color offset enable, p.251
	constexpr uint16_t COAR_16 = 0x0010;          // +16 on red
	constexpr int OFFSET_RED = 16;
	// SPCTL: type 0, SPCCCS 0 (priority <= condition number) with SPCCN 7, so the sprite's color calculation condition
	// holds at any priority number (p.205, p.208); the dot's PR and CC bits 0 take registers 0 (PRISA, CCRSA)
	constexpr uint16_t SPCTL_SPCCN_7 = 0x0700;
	constexpr uint16_t PRISA_S0_5 = 0x0005, PRISA_S0_6 = 0x0006;
	constexpr uint16_t PRINA_N0_7_N1_5 = 0x0507, PRINA_N0_7_N1_6 = 0x0607;
	constexpr uint16_t CCRSA_S0_20 = 0x0014;
	constexpr int SPRITE_DOT = 5;                 // the sprite's color code: a type 0 word with PR and CC bits 0

	// sprite dots of color `c` (at color RAM SPRITE_DOT) over x < x1, every line, at priority register 0's `prisa`
	void spriteLayer(Rig& r, int x1, uint16_t prisa, const Col& c)
	{
		r.reg(SPCTL, SPCTL_SPCCN_7); r.reg(PRISA, prisa);
		r.cramWord(SPRITE_DOT, c.w);
		for(int y = 0; y < 224; y++) for(int x = 0; x < x1; x++) r.spriteDot(x, y, SPRITE_DOT);
	}
	// NBG0 (C_A, priority 7) over the whole screen, a sprite (C_B2, priority 5) under it on the left half
	void screenOverSprite(Rig& r)
	{
		r.cellScene(); r.reg(BGON, BGON_N0); r.reg(PRINA, PRINA_N0_7);
		screen(r, 0, 0, LAST_CELL_X, 1, C_A);
		spriteLayer(r, HALF_X, PRISA_S0_5, C_B2);
	}

	void casesSpriteImage()
	{
		{
			// A screen in front of a sprite: NBG0's second image is the sprite on the left, the back screen on the
			// right (p.234)
			Rig r; screenOverSprite(r); r.reg(CCCTL, CCCTL_N0 | CCCTL_CCMD);
			check("sprite_second_image_of_a_screen", r, 320, 224, leftRight(sat(C_A.rgb, C_B2.rgb), sat(C_A.rgb, BACK_RGB)));
		}
		{
			// Control: NBG0 without its color calculation hides the sprite under it whole
			Rig r; screenOverSprite(r);
			check("sprite_under_a_screen_control", r, 320, 224, everywhere(C_A.rgb));
		}
		{
			// Control: at an equal priority number the sprite is in front (Table 11.1, p.224): the sprite at 7, as it
			// is (SPCCEN 0), and NBG0's color calculation over the back screen on the right
			Rig r; screenOverSprite(r); r.reg(PRISA, PRISA_S0_7); r.reg(CCCTL, CCCTL_N0 | CCCTL_CCMD);
			check("sprite_in_front_at_equal_number", r, 320, 224, leftRight(C_B2.rgb, sat(C_A.rgb, BACK_RGB)));
		}
		{
			// The color offset is the top image's (CLOFEN's note, p.251): the sprite's offset (SPCOEN) does not reach
			// the pixels where it is the second image under NBG0
			Rig r; screenOverSprite(r); r.reg(CCCTL, CCCTL_N0 | CCCTL_CCMD);
			r.reg(CLOFEN, CLOFEN_SPCOEN); r.reg(CLOFSL, 0); r.reg(COAR, COAR_16);
			check("sprite_offset_not_as_second_image", r, 320, 224, leftRight(sat(C_A.rgb, C_B2.rgb), sat(C_A.rgb, BACK_RGB)));
		}
		{
			// Control: where the sprite is the top image (at 7, in front) its offset is added
			Rig r; screenOverSprite(r); r.reg(PRISA, PRISA_S0_7);
			r.reg(CLOFEN, CLOFEN_SPCOEN); r.reg(CLOFSL, 0); r.reg(COAR, COAR_16);
			check("sprite_offset_as_top_image", r, 320, 224, leftRight(add(C_B2.rgb, { OFFSET_RED, 0, 0 }), C_A.rgb));
		}
		{
			// CCRTMD (p.235): with NBG0 over a sprite on the whole screen, the ratio is the sprite's, the second
			// image's: the frame with NBG0's ratio 3 and the sprite's 20 under CCRTMD is the frame with NBG0's 20
			// under the top image's ratio (the ratio's arithmetic is #50's)
			Rig a; screenOverSprite(a); spriteLayer(a, 320, PRISA_S0_5, C_B2);
			a.reg(CCCTL, CCCTL_N0 | CCCTL_CCRTMD); a.reg(CCRNA, CCRNA_N0_3_N1_20); a.reg(CCRSA, CCRSA_S0_20);
			Rig b; screenOverSprite(b); spriteLayer(b, 320, PRISA_S0_5, C_B2);
			b.reg(CCCTL, CCCTL_N0); b.reg(CCRNA, CCRNA_N0_20_N1_3);
			checkSame("sprite_ratio_as_second_image", a, b);
			Rig c; screenOverSprite(c); spriteLayer(c, 320, PRISA_S0_5, C_B2);
			checkDiffer("sprite_ratio_blends", b, c);   // control: the ratio 20 does change the frame
		}
		{
			// A sprite that is the top image, with the extended color calculation (p.236): its second image NBG0 (C_B2,
			// priority 6) has its enable bit at 1, so 2:2:0 (Table 12.2, color RAM mode 0, no line color), NBG0/2 +
			// NBG1/2. On the right NBG0 is the top image, its second image NBG1 with enable bit 0: 4:0:0.
			Rig r; threeScreens(r, C_B2, C_C2, C_C); spriteLayer(r, HALF_X, PRISA_S0_7, C_A);
			r.reg(CCCTL, CCCTL_SPCCEN | CCCTL_N0 | CCCTL_CCMD | CCCTL_EXCCEN);
			check("extended_sprite_top_2_2_0", r, 320, 224, leftRight(sat(C_A.rgb, add(half(C_B2.rgb), half(C_C2.rgb))), sat(C_B2.rgb, C_C2.rgb)));
		}
		{
			// Control: the same without EXCCEN, the second image as it is
			Rig r; threeScreens(r, C_B2, C_C2, C_C); spriteLayer(r, HALF_X, PRISA_S0_7, C_A);
			r.reg(CCCTL, CCCTL_SPCCEN | CCCTL_N0 | CCCTL_CCMD);
			check("extended_sprite_top_off_control", r, 320, 224, leftRight(sat(C_A.rgb, C_B2.rgb), sat(C_B2.rgb, C_C2.rgb)));
		}
		{
			// A sprite that is the second image (NBG0 at 7 over it, NBG1 at 5 under it), its color calculation on
			// (SPCCEN and the condition met): 2:2:0, the sprite/2 + NBG1/2 (Table 12.2); on the right NBG1 is the
			// second image, enable bit 0: 4:0:0
			Rig r; r.cellScene(); r.reg(BGON, BGON_N0 | BGON_N1); r.reg(PRINA, PRINA_N0_7_N1_5);
			screen(r, 0, 0, LAST_CELL_X, 1, C_A); screen(r, 1, 0, LAST_CELL_X, 2, C_C2);
			spriteLayer(r, HALF_X, PRISA_S0_6, C_B2);
			r.reg(CCCTL, CCCTL_N0 | CCCTL_SPCCEN | CCCTL_CCMD | CCCTL_EXCCEN);
			check("extended_sprite_second_2_2_0", r, 320, 224, leftRight(sat(C_A.rgb, add(half(C_B2.rgb), half(C_C2.rgb))), sat(C_A.rgb, C_C2.rgb)));
		}
		{
			// Control: SPCCEN 0, the sprite's enable bit 0: 4:0:0, the sprite as it is
			Rig r; r.cellScene(); r.reg(BGON, BGON_N0 | BGON_N1); r.reg(PRINA, PRINA_N0_7_N1_5);
			screen(r, 0, 0, LAST_CELL_X, 1, C_A); screen(r, 1, 0, LAST_CELL_X, 2, C_C2);
			spriteLayer(r, HALF_X, PRISA_S0_6, C_B2);
			r.reg(CCCTL, CCCTL_N0 | CCCTL_CCMD | CCCTL_EXCCEN);
			check("extended_sprite_second_spccen_off", r, 320, 224, leftRight(sat(C_A.rgb, C_B2.rgb), sat(C_A.rgb, C_C2.rgb)));
		}
		{
			// A sprite that is the third image (NBG0 at 7, NBG1 at 6 with its enable bit at 1, the sprite at 5): 2:2:0,
			// NBG1/2 + the sprite/2; on the right the third image is the back screen
			Rig r; r.cellScene(); r.reg(BGON, BGON_N0 | BGON_N1); r.reg(PRINA, PRINA_N0_7_N1_6);
			screen(r, 0, 0, LAST_CELL_X, 1, C_A); screen(r, 1, 0, LAST_CELL_X, 2, C_B2);
			spriteLayer(r, HALF_X, PRISA_S0_5, C_C2);
			r.reg(CCCTL, CCCTL_N0 | CCCTL_N1 | CCCTL_CCMD | CCCTL_EXCCEN);
			check("extended_sprite_third_2_2_0", r, 320, 224, leftRight(sat(C_A.rgb, add(half(C_B2.rgb), half(C_C2.rgb))), sat(C_A.rgb, add(half(C_B2.rgb), half(BACK_RGB)))));
		}
	}
}

namespace
{
	// --- A save state of another resolution (saturn-fullset#264) with the gradation's buffers (#116) ---
	// The load changes the VDP2's width and height, so the next render's _resize() finds nothing to change: the load
	// itself has to give the gradation's buffers the new frame's size, or render() clears lines past their end.
	constexpr uint16_t TV_320_DOUBLE = TV_320 | TVMD_LSMD_DOUBLE;   // 320x448, double-density interlace (p.16)
	constexpr size_t OFFSET_CHANNELS = 3;   // _gradDots' bytes a dot: red, green and blue (vdp2.cpp's VDP2_OFFSET_CHANNELS)
	constexpr uint8_t STALE_BYTE = 0xFF;   // what the buffers hold before the load: a render that read it would differ

	// Loads into a VDP2 that has drawn `fromTvmd` the state of one that has drawn `toTvmd`. The same scene in both, so
	// the frame after the load is the one of the VDP2 the state came from.
	void checkLoadedState(const char* name, uint16_t fromTvmd, uint16_t toTvmd)
	{
		cases++;
		Rig saved; gradationBitmap(saved, toTvmd, CCCTL_BOKEN | CCCTL_BOKN_NBG0);
		Rig loaded; gradationBitmap(loaded, fromTvmd, CCCTL_BOKEN | CCCTL_BOKN_NBG0);
		if(!saved.render() || !loaded.render()) { std::printf("%s: no picture\n", name); failed++; return; }
		saturn::Vdp2& v = *loaded.vdp2;
		if(v.width == saved.vdp2->width && v.height == saved.vdp2->height)
		{
			std::printf("%s: both frames are %dx%d, the case needs two sizes\n", name, v.width, v.height);
			failed++;
			return;
		}
		std::fill(v._gradDots.begin(), v._gradDots.end(), STALE_BYTE);
		std::fill(v._gradOn.begin(), v._gradOn.end(), STALE_BYTE);

		saturn::StateIo out;
		saved.vdp2->serialize(out);
		saturn::StateIo in(out.data);
		v.serialize(in);
		loaded.reg(TVMD, toTvmd);   // the registers are the bus's part of the state

		// Checked before any render: with the old size, render() itself would write out of bounds.
		const size_t dots = static_cast<size_t>(v.width) * v.height;
		const size_t dotBytes = dots * OFFSET_CHANNELS;
		if(v._gradOn.size() != dots || v._gradDots.size() != dotBytes)
		{
			std::printf("%s: %dx%d after the load, _gradOn has %zu entries (expected %zu), _gradDots %zu bytes (expected %zu)\n",
				name, v.width, v.height, v._gradOn.size(), dots, v._gradDots.size(), dotBytes);
			failed++;
			return;
		}
		if(!saved.render() || !loaded.render()) { std::printf("%s: no picture after the load\n", name); failed++; return; }
		if(v.fb != saved.vdp2->fb) { std::printf("%s: the frame after the load differs\n", name); failed++; return; }
		std::printf("%s: same frame\n", name);
	}

	void casesLoadedState()
	{
		checkLoadedState("state_320x224_loads_640x224", TV_320, TV_640);
		checkLoadedState("state_640x224_loads_320x224", TV_640, TV_320);
		checkLoadedState("state_320x224_loads_320x448", TV_320, TV_320_DOUBLE);
		checkLoadedState("state_320x448_loads_320x224", TV_320_DOUBLE, TV_320);
	}
}

int main()
{
	casesBitmap();
	casesNbg23();
	casesPriority();
	casesTransparency();
	casesColorCalc();
	casesExtended();
	casesSpecialCc();
	casesBackShadow();
	casesGradation();
	casesMsbShadow();
	casesSpriteImage();
	casesLoadedState();
	std::printf("VDP2 composition: %d cases, %d differ\n", cases, failed);
	return failed == 0 ? 0 : 1;
}
