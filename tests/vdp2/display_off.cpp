/**
 *    Name:         display_off.cpp
 *    Description:  The frame with the display off (TVMD DISP 0, #249) from registers: the VDP2 still gives a frame,
 *                  at the resolution TVMD's other bits set, all of it the blanking's colour, with no screen and no
 *                  sprite in it, whatever BDCLMD and the back screen hold. Its control is the same scene with DISP 1,
 *                  which shows NBG0, the back screen and the sprite. The colour expected is the reading of
 *                  ST-058-R2 that vdp2.cpp's VDP2_BLANKING_RGB explains (black), not a measurement: the console's
 *                  photo of sdk/tests/dispoff settles it, and this test follows it.
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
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
	constexpr uint32_t SPCTL = 0xE0;     // sprite control, p.207
	constexpr uint32_t PRISA = 0xF0;     // sprite priority, register 0 in bits 2-0, p.209
	constexpr uint32_t PRINA = 0xF8;     // priority NBG0, p.225

	// TVMD (p.16; the bit configuration map, p.267): DISP bit 15, BDCLMD bit 8 (the border: 0 black, 1 the back
	// screen), LSMD bits 7-6, VRESO bits 5-4, HRESO bits 2-0
	constexpr uint16_t TVMD_DISP = 0x8000;
	constexpr uint16_t TVMD_BDCLMD = 0x0100;
	constexpr uint16_t TVMD_320X224 = 0x0000;   // HRESO 000B 320 dots, VRESO 00B 224 lines
	constexpr uint16_t TVMD_352X240 = 0x0011;   // HRESO 001B 352 dots, VRESO 01B 240 lines
	constexpr int W_320 = 320;
	constexpr int H_224 = 224;
	constexpr int W_352 = 352;
	constexpr int H_240 = 240;

	// The scene: NBG0 a 512x256 bitmap of 32,768 RGB colours at VRAM 0, priority 7, opaque in x 0-159 only
	constexpr uint16_t BGON_NBG0 = 0x0001;           // N0ON, p.48
	constexpr uint16_t CHCTLA_BITMAP_RGB = 0x0032;   // N0BMEN (bit 1), N0BMSZ 0 (512x256), N0CHCN 3 (bits 6-4), p.60
	constexpr uint16_t PRINA_NBG0_7 = 0x0007;
	constexpr int BITMAP_W = 512;
	constexpr int BITMAP_H = 256;
	constexpr int NBG0_LAST_X = 159;
	// The bitmap's VRAM reads (#130): 32,768 colours at x1 need 4 reads (Table 3.3, p.34), NBG0 bitmap reads
	// (command 4) at T0-T3 of VRAM-A0; every other timing no access (command 0xF, p.40)
	constexpr uint16_t CYC_NBG0_BITMAP_X4 = 0x4444;
	constexpr uint16_t CYC_NONE = 0xFFFF;
	// The back screen's colour word at VRAM ((BKTAU & 3) << 16 | BKTAL) * 2 = 0x60000, one colour (BKCLMD 0), p.176
	constexpr uint16_t BKTAU_VALUE = 0x0003;
	constexpr uint32_t BACK_ADDR = 0x60000;

	// Colours (RGB555: B bits 14-10, G 9-5, R 4-0; bit 15 set on the bitmap's pixels, which are transparent at 0)
	constexpr uint16_t BACK_RED = 0x001F;     // r5 31: the probe disc's back screen
	constexpr uint16_t NBG0_GREEN = 0x83E0;   // g5 31, bit 15
	constexpr uint16_t SPR_BLUE = 0x7C00;     // b5 31, the sprite's palette entry 1
	constexpr std::array<int, 3> BACK_RGB = { 248, 0, 0 };
	constexpr std::array<int, 3> NBG0_RGB = { 0, 248, 0 };
	constexpr std::array<int, 3> SPR_RGB = { 0, 0, 248 };
	// The blanking's colour, vdp2.cpp's VDP2_BLANKING_RGB: black, the manual's reading (#249)
	constexpr std::array<int, 3> BLANK_RGB = { 0, 0, 0 };

	// The sprite: type 0 (SPCTL 0, p.207), priority register 0 at 7 ties NBG0's and a tie goes to the sprite
	// (p.224); palette index 1 (Color RAM mode 0, RAMCTL 0). It covers y 0-111, every column.
	constexpr uint16_t SPCTL_TYPE0 = 0x0000;
	constexpr uint16_t PRIS_TIES_NBG0 = 0x0007;
	constexpr uint16_t SPR_DOT_TYPE0 = 0x0001;
	constexpr int SPRITE_LAST_Y = 111;
	// The VDP1 display bank: 16 bits per pixel, 512 wide (TVMR 0)
	constexpr int VDP1_BANK_W = 512;

	using Rgb = std::array<int, 3>;
	using Expect = std::function<Rgb(int x, int y)>;

	struct Rig
	{
		std::unique_ptr<saturn::SystemBus> bus = std::make_unique<saturn::SystemBus>();
		std::unique_ptr<saturn::Vdp2> vdp2 = std::make_unique<saturn::Vdp2>(bus.get());
		std::unique_ptr<saturn::Vdp1> vdp1 = std::make_unique<saturn::Vdp1>(bus.get());
		bool displayOff = false;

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
		void spriteDot(int x, int y, uint16_t w)
		{
			const size_t o = static_cast<size_t>(y * VDP1_BANK_W + x) * 2;
			vdp1->_fbDisplay[o] = static_cast<uint8_t>(w >> 8);
			vdp1->_fbDisplay[o + 1] = static_cast<uint8_t>(w & 0xFF);
		}
		// NBG0 green in x 0-159, the back screen red, the sprite blue over y 0-111; TVMD as given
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
			reg(BKTAU, BKTAU_VALUE);
			reg(BKTAL, 0);
			vramWord(BACK_ADDR, BACK_RED);
			for(int y = 0; y < BITMAP_H; y++)
				for(int x = 0; x <= NBG0_LAST_X; x++)
					vramWord(static_cast<uint32_t>((y * BITMAP_W + x) * 2), NBG0_GREEN);
			reg(SPCTL, SPCTL_TYPE0);
			reg(PRISA, PRIS_TIES_NBG0);
			cramWord(1, SPR_BLUE);
			for(int y = 0; y <= SPRITE_LAST_Y; y++)
				for(int x = 0; x < VDP1_BANK_W; x++) spriteDot(x, y, SPR_DOT_TYPE0);
		}
		// renders the frame and composes the sprite layer over it, as headless.cpp's writeFramePng does
		void render()
		{
			vdp1->publishSpriteWindow();
			vdp2->fieldForced = 0;
			std::unique_ptr<saturn::Vdp2::Vdp2Config> cfg(vdp2->configFromRegisters());
			displayOff = cfg->displayOff;
			vdp2->render(cfg.get());
			const std::vector<uint8_t>& s = vdp1->compose(&vdp2->priorities, &vdp2->fb, &vdp2->shadowOk,
				&vdp2->fbBeforeOffset, &vdp2->spriteShown, &vdp2->_alpha, &vdp2->spriteLineColor);
			std::vector<uint8_t>& fb = vdp2->fb;
			for(size_t i = 0, n = std::min(s.size(), fb.size()); i + 3 < n; i += 4)
			{
				if(s[i + 3] == 0) continue;
				fb[i] = s[i]; fb[i + 1] = s[i + 1]; fb[i + 2] = s[i + 2];
			}
		}
	};

	int cases = 0, failed = 0;

	void check(const char* name, uint16_t tvmd, bool expectOff, int expectW, int expectH, const Expect& expect)
	{
		cases++;
		Rig rig;
		rig.scene(tvmd);
		rig.render();
		const saturn::Vdp2& v = *rig.vdp2;
		if(rig.displayOff != expectOff)
		{
			std::printf("%s: displayOff %d, expected %d\n", name, rig.displayOff ? 1 : 0, expectOff ? 1 : 0);
			failed++;
			return;
		}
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

	// the control's picture: the sprite over the top 112 lines, NBG0 in x 0-159 below it, the back screen elsewhere
	Rgb picture(int x, int y)
	{
		if(y <= SPRITE_LAST_Y) return SPR_RGB;
		return x <= NBG0_LAST_X ? NBG0_RGB : BACK_RGB;
	}
	Rgb blank(int, int) { return BLANK_RGB; }
}

int main()
{
	// The control: DISP 1, the scene as the VDP2 shows it
	check("disp_on_control", TVMD_DISP | TVMD_320X224, false, W_320, H_224, picture);
	check("disp_on_control_bdclmd", TVMD_DISP | TVMD_BDCLMD | TVMD_320X224, false, W_320, H_224, picture);
	// DISP 0: the same registers and memories, the whole frame the blanking's colour, with BDCLMD at 0 and at 1
	check("disp_off", TVMD_320X224, true, W_320, H_224, blank);
	check("disp_off_bdclmd", TVMD_BDCLMD | TVMD_320X224, true, W_320, H_224, blank);
	// DISP 0 keeps the resolution TVMD's other bits give
	check("disp_off_352x240", TVMD_352X240, true, W_352, H_240, blank);

	std::printf("%d cases, %d failed\n", cases, failed);
	return failed == 0 ? 0 : 1;
}
