/**
 *    Name:         cram_mode2.cpp
 *    Description:  A palette sprite takes color RAM's colors as the VDP2 gives them (#121): in color RAM mode 2 the 8
 *                  bits of each channel (ST-058-R2 3.4, p.42), in modes 0 and 1 the 5 bits with three 0 bits below
 *                  (the same page), alone and through the sprite's color calculation (p.234-235). The mode 0 case is
 *                  the control: it passes with the old 5-bit read too, the mode 2 ones don't. Since #117 the sprite
 *                  is composed by the VDP2 among its images, over the back screen here (p.176).
 *                  And a palette dot whose color calculation goes by its color data's MSB takes color RAM's, not its
 *                  own word's (#342; p.42 and p.205).
 *    Version:      0.3.0
 *    Created:      02-12-2026
 *    Modified:     04-12-2026 (#117: composed through the VDP2; the ratio case with two equal 8-bit images is gone,
 *                  the back screen has 5 bits a channel);
 *                  25-12-2026 (#342: the MSB)
 *    Author:       Sebastian Toyos
 */
#include "system_bus/system_bus.h"
#include "vdp1/vdp1.h"
#include "vdp2/vdp2.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace
{
	// the VDP2 register base on the Saturn bus (as cells.cpp: bus.writeWord(0x05F80000 + offset, value))
	constexpr uint32_t VDP2_REG_BASE = 0x05F80000u;
	// VDP2 registers (offsets from 25F80000H), ST-058-R2; SPCTL: sprite type 0, palette data alone
	constexpr uint32_t TVMD = 0x00;     // TV screen mode, p.16
	constexpr uint32_t RAMCTL = 0x0E;   // CRMD, the color RAM mode, in bits 13-12 (p.42)
	constexpr uint32_t BKTAU = 0xAC;    // back screen table address, p.176
	constexpr uint32_t BKTAL = 0xAE;
	constexpr uint32_t CCCTL = 0xEC;    // color calculation control (p.240)
	constexpr uint32_t PRISA = 0xF0;    // sprite priority, register 0 in bits 2-0 (p.209)
	constexpr uint32_t SPCTL = 0xE0;    // sprite control (p.207)
	// SPCTL: type 0 (bits 3-0), SPCCCS 0 (bits 13-12: priority <= condition number) and SPCCN 7 (bits 10-8), so the
	// sprite's color calculation condition holds at any priority (p.205)
	constexpr uint16_t SPCTL_TYPE0_SPCCN_7 = 0x0700;
	// Type 1 (PR in bits 15-13, Figure 9.1) with SPCCCS 3, the color data's MSB
	constexpr uint16_t SPCTL_TYPE1_MSB = 0x3001;
	constexpr uint32_t PRISC = 0xF4;    // register 4 in bits 2-0: the one of a type 1 word with its MSB at 1 alone
	constexpr uint16_t TV_320 = 0x8000; // DISP, 320x224 (p.16)
	constexpr uint16_t CRMD_SHIFT = 12;
	constexpr uint16_t CCCTL_SPCCEN = 0x40;   // sprite color calculation enable
	constexpr uint16_t CCCTL_CCMD = 0x100;    // add as it is, saturating at FFH (p.235)
	constexpr uint16_t PRISA_S0_1 = 0x0001;   // register 0's priority 1: over the back screen (a 0 is not shown, p.224)
	// The back screen's one colour at VRAM ((BKTAU & 3) << 16 | BKTAL) * 2 = 0x60000 (BKCLMD 0, p.176)
	constexpr uint16_t BKTAU_VALUE = 0x0003;
	constexpr uint32_t BACK_ADDR = 0x60000;

	constexpr int BANK_W = 512;     // the VDP1's bank with TVMR 0, 16 bits a dot (ST-013-R3 p.36)
	constexpr int SCREEN_W = 320;   // the screen with TVMD 0
	constexpr int DOT_X = 5, DOT_Y = 3;
	constexpr uint16_t INDEX = 0x105;   // a type 0 word: priority and ratio bits 0, color 105H (Figure 9.1, p.201)

	using Rgb = std::array<int, 3>;

	struct Rig
	{
		uint16_t spctl = SPCTL_TYPE0_SPCCN_7, word = INDEX;
		std::unique_ptr<saturn::SystemBus> bus = std::make_unique<saturn::SystemBus>();
		std::unique_ptr<saturn::Vdp2> vdp2 = std::make_unique<saturn::Vdp2>(bus.get());
		std::unique_ptr<saturn::Vdp1> vdp1 = std::make_unique<saturn::Vdp1>(bus.get());

		void vdp2Reg(uint32_t off, uint16_t v) { bus->writeWord(VDP2_REG_BASE + off, v); }
		// mode 2: a long a color, 00BBGGRR (Figure 3.10); modes 0 and 1: a word, 0 B5 G5 R5
		void colorLong(uint16_t index, const Rgb& c)
		{
			const size_t o = static_cast<size_t>(index) * 4;
			bus->cram[o] = 0; bus->cram[o + 1] = static_cast<uint8_t>(c[2]);
			bus->cram[o + 2] = static_cast<uint8_t>(c[1]); bus->cram[o + 3] = static_cast<uint8_t>(c[0]);
		}
		void colorWord(uint16_t index, int r5, int g5, int b5)
		{
			const uint16_t w = static_cast<uint16_t>((b5 << 10) | (g5 << 5) | r5);
			bus->cram[index * 2] = static_cast<uint8_t>(w >> 8);
			bus->cram[index * 2 + 1] = static_cast<uint8_t>(w & 0xFF);
		}
		// One palette dot in the bank, switched to the display bank, composed by the VDP2 over its back screen, whose
		// colour is given in 5 bits a channel (r5, g5, b5)
		Rgb compose(int r5, int g5, int b5)
		{
			vdp2Reg(TVMD, TV_320);
			vdp2Reg(PRISA, PRISA_S0_1);
			vdp2Reg(PRISC, PRISA_S0_1);
			vdp2Reg(SPCTL, spctl);
			vdp2Reg(BKTAU, BKTAU_VALUE);
			vdp2Reg(BKTAL, 0);
			const uint16_t back = static_cast<uint16_t>((b5 << 10) | (g5 << 5) | r5);
			bus->vdp2Vram[BACK_ADDR] = static_cast<uint8_t>(back >> 8);
			bus->vdp2Vram[BACK_ADDR + 1] = static_cast<uint8_t>(back & 0xFF);
			const size_t o = static_cast<size_t>(DOT_Y * BANK_W + DOT_X) * 2;
			bus->vdp1Fb[o] = static_cast<uint8_t>(word >> 8);
			bus->vdp1Fb[o + 1] = static_cast<uint8_t>(word & 0xFF);
			vdp1->_swapBanks();
			vdp1->publishSpriteWindow();
			vdp1->publishSpriteLayer(vdp2->spriteDots);
			vdp2->fieldForced = 0;
			std::unique_ptr<saturn::Vdp2::Vdp2Config> cfg(vdp2->configFromRegisters());
			vdp2->render(cfg.get());
			const size_t q = static_cast<size_t>(DOT_Y * SCREEN_W + DOT_X) * 4;
			if(vdp2->width != SCREEN_W) return {-1, -1, -1};
			return {vdp2->fb[q], vdp2->fb[q + 1], vdp2->fb[q + 2]};
		}
	};

	int checks = 0;
	int failed = 0;

	void check(const char* name, const Rgb& got, const Rgb& want)
	{
		checks++;
		if(got == want) { std::printf("ok   %s\n", name); return; }
		failed++;
		std::printf("FAIL %s: %d,%d,%d, expected %d,%d,%d\n", name, got[0], got[1], got[2], want[0], want[1], want[2]);
	}

	// Color RAM mode 2: the 8 bits of each channel come out as they are
	void mode2(const char* name, const Rgb& c)
	{
		Rig rig;
		rig.vdp2Reg(RAMCTL, 2 << CRMD_SHIFT);
		rig.colorLong(INDEX, c);
		check(name, rig.compose(0, 0, 0), c);
	}
}

int main()
{
	// control: mode 0, 5 bits a channel with three 0 bits below (p.42)
	{
		Rig rig;
		rig.colorWord(INDEX, 31, 16, 1);
		check("control: mode 0, 5 bits a channel", rig.compose(0, 0, 0), {248, 128, 8});
	}
	mode2("mode 2, a full channel stays 255", {255, 129, 7});
	mode2("mode 2, the low three bits", {1, 2, 4});

	// color calculation by adding (CCMD): top and second image added, saturating at FFH (p.235); the back screen's
	// 1, 1, 12 in 5 bits are 8, 8, 96
	{
		Rig rig;
		rig.vdp2Reg(RAMCTL, 2 << CRMD_SHIFT);
		rig.vdp2Reg(CCCTL, CCCTL_SPCCEN | CCCTL_CCMD);
		rig.colorLong(INDEX, {255, 129, 7});
		check("mode 2, added to the back screen", rig.compose(1, 1, 12), {255, 137, 103});
	}

	// #342: the condition by the MSB, with the word's bit and color RAM's in their four ways, added to a back screen
	// of 8, 8, 96: only color RAM's counts
	for(int way = 0; way < 4; way++)
	{
		const bool inWord = (way & 1) != 0, inCram = (way & 2) != 0;
		Rig rig;
		rig.spctl = SPCTL_TYPE1_MSB;
		rig.word = static_cast<uint16_t>(INDEX | (inWord ? 0x8000 : 0));
		rig.vdp2Reg(CCCTL, CCCTL_SPCCEN | CCCTL_CCMD);
		rig.colorWord(INDEX, 10, 11, 12);
		if(inCram) rig.bus->cram[INDEX * 2] |= 0x80;
		const std::string name = std::string("by the MSB: the word's ") + (inWord ? "1" : "0") + ", color RAM's " + (inCram ? "1" : "0");
		check(name.c_str(), rig.compose(1, 1, 12), inCram ? Rgb{88, 96, 192} : Rgb{80, 88, 96});
	}

	std::printf("%d checks, %d failed\n", checks, failed);
	return failed ? 1 : 0;
}
