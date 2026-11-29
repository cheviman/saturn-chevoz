/**
 *    Name:         window_offset.cpp
 *    Description:  The VDP2's window and color offset rules against frames worked out by hand from the VDP2
 *                  manual (ST-058-R2), #132: the sprite window (p.187), the color offset added after color
 *                  calculation with the top image's enable bits (p.251), and a normal window the chip
 *                  invalidates when WPEY0/WPEY1 is 1FCH-1FFH in interlaced hi-res (restriction on the window
 *                  position register, p.181), and #158: in double-density interlace the window's vertical
 *                  coordinates give the field's line, bit 0 invalid (Table 8.2, p.183). Each feature has its
 *                  controls, the same scene without it.
 *    Version:      0.2.1
 *    Created:      22-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */
#include "system_bus/system_bus.h"
#include "vdp1/vdp1.h"
#include "vdp2/vdp2.h"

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
	constexpr uint32_t CYCA0L = 0x10;    // VRAM cycle pattern, VRAM-A0 T0-T3, p.39
	constexpr uint32_t CYCA0U = 0x12;    // VRAM-A0 T4-T7
	constexpr uint32_t CYCB0L = 0x18;    // VRAM-B0 T0-T3
	constexpr uint32_t CYCB0U = 0x1A;    // VRAM-B0 T4-T7
	constexpr uint32_t BGON = 0x20;      // screen display enable, p.48
	constexpr uint32_t CHCTLA = 0x28;    // character control A, p.60
	constexpr uint32_t MPOFN = 0x3C;     // map offset (bitmap base), p.85
	constexpr uint32_t BKTAU = 0xAC;     // back screen table address, p.176
	constexpr uint32_t BKTAL = 0xAE;
	constexpr uint32_t WPSX0 = 0xC0;     // window position W0, p.181
	constexpr uint32_t WPSY0 = 0xC2;
	constexpr uint32_t WPEX0 = 0xC4;
	constexpr uint32_t WPEY0 = 0xC6;
	constexpr uint32_t WPSX1 = 0xC8;     // window position W1, p.181
	constexpr uint32_t WPSY1 = 0xCA;
	constexpr uint32_t WPEX1 = 0xCC;
	constexpr uint32_t WPEY1 = 0xCE;
	constexpr uint32_t WCTLA = 0xD0;     // window control NBG0 (low byte), p.193
	constexpr uint32_t SPCTL = 0xE0;     // sprite control, p.207
	constexpr uint32_t CCCTL = 0xEC;     // color calculation control, p.240
	constexpr uint32_t PRINA = 0xF8;     // priority NBG0, p.225
	constexpr uint32_t CLOFEN = 0x110;   // color offset enable, p.251
	constexpr uint32_t CLOFSL = 0x112;   // color offset select, p.252
	constexpr uint32_t COAR = 0x114;     // color offset A, p.253
	constexpr uint32_t COAG = 0x116;
	constexpr uint32_t COAB = 0x118;
	constexpr uint32_t COBR = 0x11A;     // color offset B, p.253
	constexpr uint32_t COBG = 0x11C;
	constexpr uint32_t COBB = 0x11E;

	// TVMD values: DISP (bit 15), LSMD (bits 7-6), HRESO (bits 2-0), p.16
	constexpr uint16_t TV_320 = 0x8000;           // 320x224, not interlaced
	constexpr uint16_t TV_640 = 0x8002;           // 640x224, not interlaced (Hi-Res graphic A)
	constexpr uint16_t TV_640_DOUBLE = 0x80C2;    // 640x448, double-density interlace
	constexpr uint16_t TV_640_SINGLE = 0x8082;    // 640x224, single-density interlace
	constexpr uint16_t TV_320_DOUBLE = 0x80C0;    // 320x448, double-density interlace
	constexpr uint16_t TVMD_LSMD_MASK = 0xC0;
	constexpr uint16_t TVMD_LSMD_DOUBLE = 0xC0;

	// The common scene: NBG0 a 512x256 bitmap of 32,768 RGB colours at VRAM 0, priority 7
	constexpr uint16_t BGON_NBG0 = 0x0001;           // N0ON, transparency code on (N0TPON 0), p.48
	constexpr uint16_t CHCTLA_BITMAP_RGB = 0x0032;   // N0BMEN (bit 1), N0BMSZ 0 (512x256), N0CHCN 3 (bits 6-4), p.60
	constexpr uint16_t PRINA_NBG0_7 = 0x0007;
	constexpr int BITMAP_W = 512;
	constexpr int BITMAP_H = 256;
	// The bitmap's VRAM reads (#130: a screen the cycle patterns don't feed is left out). The bitmap fills
	// VRAM-A (256 KB at 0); VRAM is not split (RAMCTL 0), so the A0 register is VRAM-A's (p.40). 32,768
	// colours at x1 need 4 reads (Table 3.3, p.34): NBG0 character/bitmap reads (command 4) at T0-T3, the
	// four timings a hi-res cycle has (p.31), so the same pattern feeds the 320 and 640 scenes; every other
	// timing no access (command 0xF, p.40).
	constexpr uint16_t CYC_NBG0_BITMAP_X4 = 0x4444;
	constexpr uint16_t CYC_NONE = 0xFFFF;
	// The back screen's colour word at VRAM ((BKTAU & 3) << 16 | BKTAL) * 2 = 0x60000, p.176
	constexpr uint16_t BKTAU_VALUE = 0x0003;
	constexpr uint32_t BACK_ADDR = 0x60000;

	// Colours (RGB555: B bits 14-10, G 9-5, R 4-0). Bit 15 set on the bitmap's pixels: a 32K-colour bitmap pixel
	// with bit 15 at 0 is transparent.
	constexpr uint16_t BACK = 0x1208;   // r5 8, g5 16, b5 4
	constexpr uint16_t TOP = 0xC10C;    // r5 12, g5 8, b5 16, bit 15
	constexpr std::array<int, 3> BACK_RGB = { 64, 128, 32 };   // r5 * 8, g5 * 8, b5 * 8
	constexpr std::array<int, 3> TOP_RGB = { 96, 64, 128 };

	// Colour offsets, signed 9 bits (a negative v is 0x200 + v), p.253
	constexpr uint16_t OFF_A_R = 0x028;   // +40
	constexpr uint16_t OFF_A_G = 0x19C;   // -100
	constexpr uint16_t OFF_A_B = 0x050;   // +80
	constexpr uint16_t OFF_B_R = 0x010;   // +16
	constexpr uint16_t OFF_B_G = 0x010;   // +16
	constexpr uint16_t OFF_B_B = 0x1E0;   // -32
	constexpr uint16_t CLOFEN_NBG0_BACK = 0x0021;   // N0COEN bit 0, BKCOEN bit 5, p.251
	constexpr uint16_t CLOFSL_BACK_B = 0x0020;      // BKCOSL bit 5: the back screen uses offset B, p.252
	constexpr uint16_t CCCTL_NBG0_ADD = 0x0101;     // N0CCEN bit 0, CCMD bit 8 (top + second image), p.240

	// WCTLA (low byte, NBG0), p.193
	constexpr uint16_t W0_INSIDE = 0x0003;          // N0W0E, N0W0A (inside is the drawn area)
	constexpr uint16_t W1_INSIDE = 0x000C;          // N0W1E, N0W1A
	constexpr uint16_t W0_W1_AND = 0x008F;          // both, inside, N0LOG (bit 7) = 1
	constexpr uint16_t SW_INSIDE = 0x0030;          // N0SWE (bit 5), N0SWA (bit 4)
	constexpr uint16_t SW_OUTSIDE = 0x0020;         // N0SWE only

	// SPCTL: type bits 3-0, SPWINEN bit 4, SPCLMD bit 5, p.207
	constexpr uint16_t SPCTL_WIN_TYPE2 = 0x0012;
	constexpr uint16_t SPCTL_WIN_TYPE7 = 0x0017;
	constexpr uint16_t SPCTL_TYPE2 = 0x0002;
	constexpr uint16_t SPCTL_WIN_TYPE8 = 0x0018;
	constexpr uint16_t SPCTL_WIN_RGB_TYPE2 = 0x0032;

	// VDP1 display bank words: MSB set (the window bit for types 2-7, p.187) and a pixel without it
	constexpr uint16_t SPRITE_WINDOW_DOT = 0x8001;
	constexpr uint16_t SPRITE_PLAIN_DOT = 0x0001;
	constexpr int VDP1_BANK_W = 512;

	using Rgb = std::array<int, 3>;
	using Expect = std::function<Rgb(int x, int y)>;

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
		// the bitmap's pixels with x0 <= x <= x1, every line; the rest stays 0 (transparent)
		void fillBitmap(int x0, int x1, uint16_t word)
		{
			for(int y = 0; y < BITMAP_H; y++)
				for(int x = x0; x <= x1; x++)
					vramWord(static_cast<uint32_t>((y * BITMAP_W + x) * 2), word);
		}
		void baseScene(uint16_t tvmd)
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
			reg(BKTAU, BKTAU_VALUE);
			reg(BKTAL, 0);
			vramWord(BACK_ADDR, BACK);
		}
		// a VDP1 display bank word, 16 bits per pixel, 512 wide
		void spriteDot(int x, int y, uint16_t w)
		{
			if(!vdp1) vdp1 = std::make_unique<saturn::Vdp1>(bus.get());
			const size_t o = static_cast<size_t>(y * VDP1_BANK_W + x) * 2;
			vdp1->_fbDisplay[o] = static_cast<uint8_t>(w >> 8);
			vdp1->_fbDisplay[o + 1] = static_cast<uint8_t>(w & 0xFF);
		}
		// renders the frame; both fields of a double-density one
		bool render()
		{
			if(vdp1) vdp1->publishSpriteWindow();
			const bool twoFields = (vdp2->_r(TVMD) & TVMD_LSMD_MASK) == TVMD_LSMD_DOUBLE;
			for(int f = 0; f < (twoFields ? 2 : 1); f++)
			{
				vdp2->fieldForced = f;
				std::unique_ptr<saturn::Vdp2::Vdp2Config> cfg(vdp2->configFromRegisters());
				if(cfg->displayOff) return false;
				vdp2->render(cfg.get());
			}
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

	// --- A. The color offset is added to the result of color calculation, with the top image's bits (p.251) ---
	// NBG0 covers x 0-159 and is added to the back screen (CCMD); the back screen alone shows at x 160-319.
	void offsetScene(Rig& r, uint16_t ccctl, uint16_t clofen)
	{
		r.baseScene(TV_320);
		r.fillBitmap(0, 159, TOP);
		r.reg(CCCTL, ccctl);
		r.reg(CLOFEN, clofen);
		r.reg(CLOFSL, CLOFSL_BACK_B);
		r.reg(COAR, OFF_A_R); r.reg(COAG, OFF_A_G); r.reg(COAB, OFF_A_B);
		r.reg(COBR, OFF_B_R); r.reg(COBG, OFF_B_G); r.reg(COBB, OFF_B_B);
	}

	void casesOffset()
	{
		{
			// TOP + BACK = (160, 192, 160), then NBG0's offset A: (200, 92, 240). The back screen's offset B is the
			// second image's and does not count. Where the back screen is the top image: BACK + B = (80, 144, 0).
			Rig r; offsetScene(r, CCCTL_NBG0_ADD, CLOFEN_NBG0_BACK);
			check("offset_after_add", r, 320, 224, [](int x, int) -> Rgb {
				return x < 160 ? Rgb{ 200, 92, 240 } : Rgb{ 80, 144, 0 };
			});
		}
		{
			// control, no color calculation: TOP + A = (136, 0 (64 - 100 clamps), 208); BACK + B = (80, 144, 0)
			Rig r; offsetScene(r, 0, CLOFEN_NBG0_BACK);
			check("offset_without_cc", r, 320, 224, [](int x, int) -> Rgb {
				return x < 160 ? Rgb{ 136, 0, 208 } : Rgb{ 80, 144, 0 };
			});
		}
		{
			// control, no offset: TOP + BACK = (160, 192, 160); BACK alone
			Rig r; offsetScene(r, CCCTL_NBG0_ADD, 0);
			check("cc_without_offset", r, 320, 224, [](int x, int) -> Rgb {
				return x < 160 ? add(TOP_RGB, BACK_RGB) : BACK_RGB;
			});
		}
	}

	// --- B. A normal window with WPEYx in 1FCH-1FFH is invalid in interlaced hi-res (p.181) ---
	// NBG0 covers the screen; W0 (or W1) draws it only inside x 0-xend. Valid: TOP x <= xend, BACK beyond.
	// Invalid: no window takes part and nothing is clipped: TOP everywhere.
	void windowScene(Rig& r, uint16_t tvmd, uint16_t wctl, uint16_t ex0, uint16_t ey0, uint16_t ex1, uint16_t ey1)
	{
		r.baseScene(tvmd);
		r.fillBitmap(0, BITMAP_W - 1, TOP);
		r.reg(WCTLA, wctl);
		r.reg(WPSX0, 0); r.reg(WPSY0, 0); r.reg(WPEX0, ex0); r.reg(WPEY0, ey0);
		r.reg(WPSX1, 0); r.reg(WPSY1, 0); r.reg(WPEX1, ex1); r.reg(WPEY1, ey1);
	}

	Expect drawnTo(int xend) { return [xend](int x, int) -> Rgb { return x <= xend ? TOP_RGB : BACK_RGB; }; }
	Rgb everywhereTop(int, int) { return TOP_RGB; }

	void casesWindow()
	{
		static const char* const names[] = { "w0_invalid_1FC", "w0_invalid_1FD", "w0_invalid_1FE", "w0_invalid_1FF" };
		for(uint16_t ye = 0x1FC; ye <= 0x1FF; ye++)
		{
			// hi-res double-density, WPEY0 in 1FCH-1FFH: the window is invalid
			Rig r; windowScene(r, TV_640_DOUBLE, W0_INSIDE, 199, ye, 0, 0);
			check(names[ye - 0x1FC], r, 640, 448, everywhereTop);
		}
		{
			// control: WPEY0 1FBH is a valid end (it covers all 448 lines); hi-res x is as written: 0-199
			Rig r; windowScene(r, TV_640_DOUBLE, W0_INSIDE, 199, 0x1FB, 0, 0);
			check("w0_valid_1FB", r, 640, 448, drawnTo(199));
		}
		{
			// control: not interlaced, the window stays valid
			Rig r; windowScene(r, TV_640, W0_INSIDE, 199, 0x1FF, 0, 0);
			check("w0_noninterlaced_1FF", r, 640, 224, drawnTo(199));
		}
		{
			// control: normal resolution, the window stays valid; the register's LSB is dropped (p.182): 199 -> 99
			Rig r; windowScene(r, TV_320_DOUBLE, W0_INSIDE, 199, 0x1FF, 0, 0);
			check("w0_normal_res_1FF", r, 320, 448, drawnTo(99));
		}
		{
			// single-density interlace: the restriction names interlace without picking one, so both
			Rig r; windowScene(r, TV_640_SINGLE, W0_INSIDE, 199, 0x1FF, 0, 0);
			check("w0_single_density_1FF", r, 640, 224, everywhereTop);
		}
		{
			// W1 the same: WPEY1 1FEH
			Rig r; windowScene(r, TV_640_DOUBLE, W1_INSIDE, 0, 0, 199, 0x1FE);
			check("w1_invalid_1FE", r, 640, 448, everywhereTop);
		}
		{
			// W0 (x 0-399) invalid, W1 (x 0-99) valid, logic bit 7 set: W1 alone decides. With both taking part
			// this logic would draw x 0-399.
			Rig r; windowScene(r, TV_640_DOUBLE, W0_W1_AND, 399, 0x1FF, 99, 0x1FB);
			check("w0_invalid_w1_valid_and", r, 640, 448, drawnTo(99));
		}
	}

	// --- D. In double-density interlace the window's vertical coordinates give the field's line (Table 8.2, p.183, #158) ---
	// NBG0 covers the screen, the window spans the whole width, so only its lines are tested; Rig::render() renders
	// both fields, so the frame's even lines are field 0's and its odd lines field 1's.
	constexpr uint16_t TV_320_SINGLE = 0x8080;   // 320x224, single-density interlace (DISP bit 15, LSMD 10B), p.16
	constexpr uint16_t W0_OUTSIDE = 0x0002;      // N0W0E only, the outside of W0 is the drawn area, p.193
	constexpr uint16_t WPEX_FULL = 0x3FF;        // past every mode's last dot (normal 0x3FF >> 1 = 511, hi-res 1023), p.181

	void windowYScene(Rig& r, uint16_t tvmd, uint16_t wctl, uint16_t sy0, uint16_t ey0, uint16_t sy1, uint16_t ey1)
	{
		r.baseScene(tvmd);
		r.fillBitmap(0, BITMAP_W - 1, TOP);
		r.reg(WCTLA, wctl);
		r.reg(WPSX0, 0); r.reg(WPSY0, sy0); r.reg(WPEX0, WPEX_FULL); r.reg(WPEY0, ey0);
		r.reg(WPSX1, 0); r.reg(WPSY1, sy1); r.reg(WPEX1, WPEX_FULL); r.reg(WPEY1, ey1);
	}

	Expect topOnLines(int y0, int y1) { return [y0, y1](int, int y) -> Rgb { return (y >= y0 && y <= y1) ? TOP_RGB : BACK_RGB; }; }
	Expect backOnLines(int y0, int y1) { return [y0, y1](int, int y) -> Rgb { return (y >= y0 && y <= y1) ? BACK_RGB : TOP_RGB; }; }

	void casesWindowY()
	{
		{
			// field lines 101 >> 1 = 50 to 200 >> 1 = 100, frame lines 100-201; as written it would be 101-200
			// (line 100 is field 0's, 201 field 1's)
			Rig r; windowYScene(r, TV_320_DOUBLE, W0_INSIDE, 101, 200, 0, 0);
			check("dd_w0_inside_101_200", r, 320, 448, topOnLines(100, 201));
		}
		{
			// field lines 50-100, frame lines 100-201, the same as written: an even start and odd end agree
			Rig r; windowYScene(r, TV_320_DOUBLE, W0_INSIDE, 100, 201, 0, 0);
			check("dd_w0_inside_100_201", r, 320, 448, topOnLines(100, 201));
		}
		{
			// field lines 16-32, frame lines 32-65 clipped; as written 33-64
			Rig r; windowYScene(r, TV_320_DOUBLE, W0_OUTSIDE, 33, 64, 0, 0);
			check("dd_w0_outside_33_64", r, 320, 448, backOnLines(32, 65));
		}
		{
			// field lines 3-4, frame lines 6-9; as written 7-8
			Rig r; windowYScene(r, TV_320_DOUBLE, W1_INSIDE, 0, 0, 7, 8);
			check("dd_w1_inside_7_8", r, 320, 448, topOnLines(6, 9));
		}
		{
			// start and end odd and equal: field line 0, frame lines 0-1; as written line 1 alone
			Rig r; windowYScene(r, TV_320_DOUBLE, W0_INSIDE, 1, 1, 0, 0);
			check("dd_w0_inside_1_1", r, 320, 448, topOnLines(0, 1));
		}
		{
			// hi-res too (Table 8.2's row is "Normal, Hi-Res"): field lines 150-151, frame lines 300-303
			Rig r; windowYScene(r, TV_640_DOUBLE, W0_INSIDE, 301, 302, 0, 0);
			check("dd_hires_w0_inside_301_302", r, 640, 448, topOnLines(300, 303));
		}
		{
			// not interlaced: coordinates as written (V8-V0, Table 8.2)
			Rig r; windowYScene(r, TV_320, W0_INSIDE, 101, 200, 0, 0);
			check("ni_w0_inside_101_200", r, 320, 224, topOnLines(101, 200));
		}
		{
			// single-density interlace: coordinates as written (V8-V0, Table 8.2)
			Rig r; windowYScene(r, TV_320_SINGLE, W0_INSIDE, 101, 200, 0, 0);
			check("sd_w0_inside_101_200", r, 320, 224, topOnLines(101, 200));
		}
		{
			// not interlaced, outside window: coordinates as written
			Rig r; windowYScene(r, TV_320, W0_OUTSIDE, 33, 64, 0, 0);
			check("ni_w0_outside_33_64", r, 320, 224, backOnLines(33, 64));
		}
		{
			// single-density interlace, W1: coordinates as written
			Rig r; windowYScene(r, TV_320_SINGLE, W1_INSIDE, 0, 0, 7, 8);
			check("sd_w1_inside_7_8", r, 320, 224, topOnLines(7, 8));
		}
		{
			// single-density hi-res: coordinates as written
			Rig r; windowYScene(r, TV_640_SINGLE, W0_INSIDE, 101, 200, 0, 0);
			check("sd_hires_w0_inside_101_200", r, 640, 224, topOnLines(101, 200));
		}
	}

	// --- C. The sprite window: the MSB of palette sprite data of types 2-7, MSB 1 inside (p.187) ---
	bool inRect(int x, int y) { return x >= 40 && x <= 119 && y >= 20 && y <= 99; }

	void spriteScene(Rig& r, uint16_t spctl, uint16_t wctl)
	{
		r.baseScene(TV_320);
		r.fillBitmap(0, BITMAP_W - 1, TOP);
		r.reg(SPCTL, spctl);
		r.reg(WCTLA, wctl);
		for(int y = 20; y <= 99; y++)
		{
			for(int x = 40; x <= 119; x++) r.spriteDot(x, y, SPRITE_WINDOW_DOT);
			for(int x = 200; x <= 239; x++) r.spriteDot(x, y, SPRITE_PLAIN_DOT);   // a sprite pixel, MSB 0: outside
		}
	}

	void casesSprite()
	{
		const Expect inside = [](int x, int y) -> Rgb { return inRect(x, y) ? TOP_RGB : BACK_RGB; };
		const Expect outside = [](int x, int y) -> Rgb { return inRect(x, y) ? BACK_RGB : TOP_RGB; };
		const Expect none = [](int, int) -> Rgb { return BACK_RGB; };
		{ Rig r; spriteScene(r, SPCTL_WIN_TYPE2, SW_INSIDE); check("sprite_window_inside", r, 320, 224, inside); }
		{ Rig r; spriteScene(r, SPCTL_WIN_TYPE2, SW_OUTSIDE); check("sprite_window_outside", r, 320, 224, outside); }
		{ Rig r; spriteScene(r, SPCTL_WIN_TYPE7, SW_INSIDE); check("sprite_window_type7", r, 320, 224, inside); }
		// controls: the layer does not use the window; SPWINEN off; type 8 (no window bit); SPCLMD 1 (not all
		// palette data). Without a window nothing is inside, so an "inside" window draws nothing.
		{ Rig r; spriteScene(r, SPCTL_WIN_TYPE2, 0); check("sprite_window_off_in_wctl", r, 320, 224, everywhereTop); }
		{ Rig r; spriteScene(r, SPCTL_TYPE2, SW_INSIDE); check("sprite_window_spwinen_off", r, 320, 224, none); }
		{ Rig r; spriteScene(r, SPCTL_WIN_TYPE8, SW_INSIDE); check("sprite_window_type8", r, 320, 224, none); }
		{ Rig r; spriteScene(r, SPCTL_WIN_RGB_TYPE2, SW_INSIDE); check("sprite_window_rgb_mode", r, 320, 224, none); }
	}
}

int main()
{
	casesOffset();
	casesWindow();
	casesWindowY();
	casesSprite();
	std::printf("VDP2 window and color offset: %d cases, %d differ\n", cases, failed);
	return failed == 0 ? 0 : 1;
}
