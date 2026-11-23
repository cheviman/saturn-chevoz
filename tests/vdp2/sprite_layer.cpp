/**
 *    Name:         sprite_layer.cpp
 *    Description:  The sprite layer against frames worked out by hand from the VDP2 manual (ST-058-R2): its
 *                  color offset added after its color calculation, with the top image's enable bit (CLOFEN's
 *                  note, p.251, #157).
 *                  Each feature has its controls, the same scene without it. Built with
 *                  -DSPRITE_LAYER_BEFORE_157_159 against the core before #157 it composes as that core
 *                  can, and fails the feature scenes.
 *    Version:      0.1.0
 *    Created:      23-11-2026
 *    Modified:     23-11-2026
 *    Author:       Sebastian Toyos
 */
#include "system_bus/system_bus.h"
#include "vdp1/vdp1.h"
#include "vdp2/vdp2.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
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
	constexpr uint32_t WCTLC = 0xD4;     // window control sprite (bits 15-8), p.193
	constexpr uint32_t SPCTL = 0xE0;     // sprite control, p.207
	constexpr uint32_t CCCTL = 0xEC;     // color calculation control, p.240
	constexpr uint32_t PRISA = 0xF0;     // sprite priority, register 0 in bits 2-0, p.209
	constexpr uint32_t PRINA = 0xF8;     // priority NBG0, p.225
	constexpr uint32_t CCRSA = 0x100;    // sprite color calculation ratio, register 0 in bits 4-0, p.210
	constexpr uint32_t CLOFEN = 0x110;   // color offset enable, p.251
	constexpr uint32_t CLOFSL = 0x112;   // color offset select, p.252
	constexpr uint32_t COAR = 0x114;     // color offset A, p.253
	constexpr uint32_t COAG = 0x116;
	constexpr uint32_t COAB = 0x118;
	constexpr uint32_t COBR = 0x11A;     // color offset B, p.253
	constexpr uint32_t COBG = 0x11C;
	constexpr uint32_t COBB = 0x11E;

	// TVMD: DISP (bit 15), LSMD (bits 7-6), HRESO (bits 2-0), p.16. Every scene here is 320x224, not interlaced.
	constexpr uint16_t TV_320 = 0x8000;

	// The common scene: NBG0 a 512x256 bitmap of 32,768 RGB colours at VRAM 0, priority 7
	constexpr uint16_t BGON_NBG0 = 0x0001;           // N0ON, transparency code on (N0TPON 0), p.48
	constexpr uint16_t CHCTLA_BITMAP_RGB = 0x0032;   // N0BMEN (bit 1), N0BMSZ 0 (512x256), N0CHCN 3 (bits 6-4), p.60
	constexpr uint16_t PRINA_NBG0_7 = 0x0007;
	constexpr int BITMAP_W = 512;
	constexpr int BITMAP_H = 256;
	// The bitmap's VRAM reads (#130: a screen the cycle patterns don't feed is left out). The bitmap fills
	// VRAM-A (256 KB at 0); VRAM is not split (RAMCTL 0), so the A0 register is VRAM-A's (p.40). 32,768
	// colours at x1 need 4 reads (Table 3.3, p.34): NBG0 character/bitmap reads (command 4) at T0-T3, the
	// first four timings of the cycle; every other timing no access (command 0xF, p.40).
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

	// The VDP1 display bank: 16 bits per pixel, 512 wide (TVMR 0)
	constexpr int VDP1_BANK_W = 512;
	// PRISA register 0 (p.209): 7 ties NBG0's 7, and a tie goes to the sprite (p.224); 6 loses to it
	constexpr uint16_t PRIS_TIES_NBG0 = 0x0007;
	constexpr uint16_t PRIS_BELOW_NBG0 = 0x0006;

	// --- A. The sprite's color offset (#157) ---
	// NBG0 black: RGB 0 with bit 15 set, so it is opaque and covers the screen
	constexpr uint16_t NBG0_BLACK = 0x8000;
	// The sprite's palette entry 1 (Color RAM mode 0, RAMCTL 0: 1024 words of RGB555), black
	constexpr uint16_t SPR_BLACK = 0x0000;
	// A type 0 sprite pixel: PR 0, CC 0, palette index 1 (p.207)
	constexpr uint16_t SPR_DOT_TYPE0 = 0x0001;
	// SPCTL: type in bits 3-0, SPWINEN bit 4, SPCCN bits 10-8, SPCCCS bits 13-12, p.207
	constexpr uint16_t SPCTL_TYPE0_CCN7 = 0x0700;   // type 0, SPCCN 7, SPCCCS 0: color calculation with priority <= 7
	// CCRSA: the sprite's color calculation ratio, register 0 in bits 4-0, p.210
	constexpr uint16_t CCRSA_RATIO_16 = 0x0010;
	// CCCTL: SPCCEN bit 6 (the sprite's color calculation), p.240
	constexpr uint16_t CCCTL_SPCCEN = 0x0040;
	// CLOFEN: SPCOEN bit 6 (sprite), N0COEN bit 0 (NBG0), p.251
	constexpr uint16_t CLOFEN_SPCOEN = 0x0040;
	constexpr uint16_t CLOFEN_N0COEN = 0x0001;
	// CLOFSL: SPCOSL bit 6 = 0 (the sprite uses offset A), N0COSL bit 0 = 1 (NBG0 uses offset B), p.252
	constexpr uint16_t CLOFSL_SPR_A_NBG0_B = 0x0001;
	// Colour offsets, signed 9 bits (a negative v is 0x200 + v), p.253
	constexpr uint16_t SPR_OFF_R = 0x028;   // offset A red, +40
	constexpr uint16_t SPR_OFF_G = 0x0C8;   // offset A green, +200
	constexpr uint16_t SPR_OFF_B = 0x0FF;   // offset A blue, +255
	constexpr uint16_t NBG0_OFF_R = 0x010;  // offset B red, +16
	constexpr uint16_t NBG0_OFF_G = 0x064;  // offset B green, +100
	constexpr uint16_t NBG0_OFF_B = 0x100;  // offset B blue, -256

	using Rgb = std::array<int, 3>;
	using Expect = std::function<Rgb(int x, int y)>;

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
		// Color RAM mode 0 (RAMCTL 0): 1024 words of RGB555, written big-endian
		void cramWord(int index, uint16_t w)
		{
			bus->cram[index * 2] = static_cast<uint8_t>(w >> 8);
			bus->cram[index * 2 + 1] = static_cast<uint8_t>(w & 0xFF);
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
		// renders the frame and composes the sprite layer over it, as headless.cpp's writeFramePng does
		bool render()
		{
			if(vdp1) vdp1->publishSpriteWindow();
			vdp2->fieldForced = 0;
			std::unique_ptr<saturn::Vdp2::Vdp2Config> cfg(vdp2->configFromRegisters());
			if(!cfg) return false;
			vdp2->render(cfg.get());
			if(vdp1)
			{
#ifdef SPRITE_LAYER_BEFORE_157_159
				const std::vector<uint8_t>& s = vdp1->compose(&vdp2->priorities, &vdp2->fb, &vdp2->shadowOk);
#else
				const std::vector<uint8_t>& s = vdp1->compose(&vdp2->priorities, &vdp2->fb, &vdp2->shadowOk,
					&vdp2->fbBeforeOffset);
#endif
				std::vector<uint8_t>& fb = vdp2->fb;
				for(size_t i = 0, n = std::min(s.size(), fb.size()); i + 3 < n; i += 4)
				{
					if(s[i + 3] == 0) continue;
					fb[i] = s[i]; fb[i + 1] = s[i + 1]; fb[i + 2] = s[i + 2];
				}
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

	// --- A. The sprite's color offset is added to the result of its color calculation, with the top image's
	//        enable bit (CLOFEN's note, p.251, #157) ---
	// The sprite (x 40-119, y 20-99, black) and NBG0 (black, priority 7) cover the screen. Where the sprite's
	// priority ties NBG0's the sprite is the top image (p.224), so the sprite's enable bit decides there and
	// NBG0's away from it. Every colour is black, so the blend of sprite and layer is 0 whatever the ratio's
	// rounding: the frames depend only on where the offsets go.
	bool inRectA(int x, int y) { return x >= 40 && x <= 119 && y >= 20 && y <= 99; }

	void offsetScene(Rig& r, uint16_t ccctl, uint16_t clofen, uint16_t prisa)
	{
		r.baseScene(TV_320);
		r.fillBitmap(0, BITMAP_W - 1, NBG0_BLACK);
		r.reg(SPCTL, SPCTL_TYPE0_CCN7);
		r.reg(PRISA, prisa);
		r.reg(CCRSA, CCRSA_RATIO_16);
		r.reg(CCCTL, ccctl);
		r.reg(CLOFEN, clofen);
		r.reg(CLOFSL, CLOFSL_SPR_A_NBG0_B);
		r.reg(COAR, SPR_OFF_R); r.reg(COAG, SPR_OFF_G); r.reg(COAB, SPR_OFF_B);
		r.reg(COBR, NBG0_OFF_R); r.reg(COBG, NBG0_OFF_G); r.reg(COBB, NBG0_OFF_B);
		r.cramWord(1, SPR_BLACK);
		for(int y = 20; y <= 99; y++)
			for(int x = 40; x <= 119; x++) r.spriteDot(x, y, SPR_DOT_TYPE0);
	}

	void casesOffset()
	{
		{
			// The sprite (priority 7, ties NBG0's 7) is the top image and SPCCEN blends it with NBG0: black
			// blended with black is black, then the sprite's offset A: (40, 200, 255). NBG0 alone: black + B =
			// (16, 100, 0 (-256 clamps)).
			Rig r; offsetScene(r, CCCTL_SPCCEN, CLOFEN_SPCOEN | CLOFEN_N0COEN, PRIS_TIES_NBG0);
			check("sprite_top_cc_offsets", r, 320, 224, [](int x, int y) -> Rgb {
				return inRectA(x, y) ? Rgb{ 40, 200, 255 } : Rgb{ 16, 100, 0 };
			});
		}
		{
			// the sprite is still the top image, but CLOFEN carries only NBG0's bit, so the sprite keeps the
			// result of its color calculation, black, and NBG0's offset is not in it (the second image's offset
			// does not count); away from the sprite NBG0 is the top image and takes its offset B: (16, 100, 0).
			Rig r; offsetScene(r, CCCTL_SPCCEN, CLOFEN_N0COEN, PRIS_TIES_NBG0);
			check("sprite_top_cc_layer_offset_only", r, 320, 224, [](int x, int y) -> Rgb {
				return inRectA(x, y) ? Rgb{ 0, 0, 0 } : Rgb{ 16, 100, 0 };
			});
		}
		{
			// control: no enable bit set, every colour is black
			Rig r; offsetScene(r, CCCTL_SPCCEN, 0, PRIS_TIES_NBG0);
			check("sprite_top_cc_no_offsets", r, 320, 224, [](int, int) -> Rgb { return Rgb{ 0, 0, 0 }; });
		}
		{
			// control: no color calculation, the sprite's pixel is black and takes its offset A: (40, 200, 255);
			// NBG0 alone: black + B = (16, 100, 0)
			Rig r; offsetScene(r, 0, CLOFEN_SPCOEN | CLOFEN_N0COEN, PRIS_TIES_NBG0);
			check("sprite_top_no_cc_offsets", r, 320, 224, [](int x, int y) -> Rgb {
				return inRectA(x, y) ? Rgb{ 40, 200, 255 } : Rgb{ 16, 100, 0 };
			});
		}
		{
			// control: the sprite's priority 6 loses to NBG0's 7, so NBG0 is the top image everywhere and only
			// its offset B counts: black + B = (16, 100, 0)
			Rig r; offsetScene(r, CCCTL_SPCCEN, CLOFEN_SPCOEN | CLOFEN_N0COEN, PRIS_BELOW_NBG0);
			check("layer_over_cc_sprite", r, 320, 224, [](int, int) -> Rgb { return Rgb{ 16, 100, 0 }; });
		}
	}

}

int main()
{
	casesOffset();
	std::printf("Sprite layer offset: %d cases, %d differ\n", cases, failed);
	return failed == 0 ? 0 : 1;
}
