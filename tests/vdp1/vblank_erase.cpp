/**
 *    Name:         vblank_erase.cpp
 *    Description:  The VDP1's erase in the V blank against the console (#315), through the whole machine. The erase
 *                  and change of FBCR 11B with TVMR's VBE ("Erase by V-blank and change in next field", ST-013-R3 4.2,
 *                  p. 39) erases only in the V blank: an area takes (X3 - X1 + 1) x (Y3 - Y1 + 1) x 8 of its dots
 *                  (4.4, p. 49), from its top row down, and what is left of a larger area keeps what was drawn there.
 *                  How far it goes is the console's (saturn-fullset's docs/decisions.md, #381, a US console,
 *                  08-12-2026), past the manual's Table 4.5: (the raster's dots - 60) x (the rasters not displayed - 1).
 *                  With the frame buffers filled by hand, an area as large as the screen, and a drawing of nothing
 *                  started by the change (PTM 10B), it checks the bank handed to drawing:
 *                  - NTSC 320 x 224: the console's first row kept is 191; 190 rows of 328 and 304 dots of the next;
 *                  - NTSC 352 x 224: 186, and row 185 from dot 268 (+-15) on; 185 rows of 360 and 280 dots;
 *                  - NTSC 352 x 240: 108, and row 107 from dots 168 to 176 on; 107 rows and 200 dots;
 *                  - PAL 320 x 240: more dots than the area's 78,720, so all of it (the region's control);
 *                  - the 1-cycle mode (FCM 0) erases during the display (4.4, p. 48, VBE 0), so all of the area at
 *                    NTSC 320 x 224 (the control of the erase that isn't the blank's).
 *                  The controls: the native before #315 (fd10e27a) erases the whole area, and the one at da355734
 *                  stops at Table 4.5's rows (179, 175 and 103): the three NTSC cases fail on both.
 *    Version:      0.2.0
 *    Created:      21-12-2026
 *    Modified:     22-12-2026
 *    Author:       Sebastian Toyos
 */
#include "machine/machine.h"

#include <cstdint>
#include <cstdio>
#include <exception>
#include <string>
#include <vector>

namespace
{
	using namespace saturn::machine;

	// The boot ROM's size (512 KB) and where the program starts, past the vectors.
	constexpr size_t ROM_BYTES = 0x80000;
	constexpr uint32_t CODE_AT = 0x200;
	// Power-on reset: the SH-2 takes its PC from vector 0 and its SP from vector 1 (SH7604 manual, table 4.4).
	constexpr uint32_t RESET_SP = 0x06100000;
	// BRA to itself and its delay slot (SH7604 manual, table 2.16): the CPU only waits.
	constexpr uint16_t BRA_SELF = 0xAFFE, NOP = 0x0009;

	// The VDP1's registers through the cache-through area (ST-013-R3 Table 4.1, p. 34).
	constexpr uint32_t VDP1_REGS = 0x25D00000;
	constexpr uint32_t TVMR = VDP1_REGS + 0x0, FBCR = VDP1_REGS + 0x2, PTMR = VDP1_REGS + 0x4;
	constexpr uint32_t EWDR = VDP1_REGS + 0x6, EWLR = VDP1_REGS + 0x8, EWRR = VDP1_REGS + 0xA;
	// TVM 000: 16 bits a dot, 512 x 256 (4.1, p. 36); VBE, bit 3: erase in the V blank, with FCM 1 and FCT 1 (p. 36).
	constexpr uint16_t TVMR_16 = 0x0, TVMR_VBE = 0x8;
	constexpr uint16_t FBCR_ONE_CYCLE = 0x0, FBCR_CHANGE = 0x3;   // FCM 0; FCM 1 with FCT 1 (4.2, p. 38)
	constexpr uint16_t PTM_ON_CHANGE = 0x2;                       // PTM 10B: drawing starts with the change (4.3, p. 45)
	constexpr uint16_t CMD_END = 0x8000;                          // CMDCTRL's END bit (7.1, p. 110)
	// The VDP2's TVMD (ST-058-R2 pp. 16-17): DISP on, HRESO in bits 2-0 (0: 320, 1: 352), VRESO in bits 5-4 (0: 224
	// lines, 1: 240).
	constexpr uint32_t TVMD = 0x25F80000;
	constexpr uint16_t TVMD_320_224 = 0x8000, TVMD_352_224 = 0x8001, TVMD_352_240 = 0x8011, TVMD_320_240 = 0x8010;

	// The frame buffer's geometry at TVM 000 (TVMR's table, p. 36).
	constexpr uint32_t FB_WIDTH = 512, FB_HEIGHT = 256;
	// The values: EWDR, the bank drawn's and the bank displayed's, three a CPU would never mix up.
	constexpr uint16_t ERASED = 0x8421, DRAWN = 0x1111, SHOWN = 0x2222;

	int failures = 0;

	void check(bool ok, const std::string& what)
	{
		std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
		if(!ok) failures++;
	}

	std::vector<uint8_t> romIdle()
	{
		std::vector<uint8_t> rom(ROM_BYTES, 0);
		const auto putLong = [&rom](uint32_t at, uint32_t v)
		{
			rom[at] = static_cast<uint8_t>(v >> 24); rom[at + 1] = static_cast<uint8_t>(v >> 16);
			rom[at + 2] = static_cast<uint8_t>(v >> 8); rom[at + 3] = static_cast<uint8_t>(v);
		};
		putLong(0, CODE_AT);
		putLong(4, RESET_SP);
		rom[CODE_AT] = BRA_SELF >> 8; rom[CODE_AT + 1] = BRA_SELF & 0xFF;
		rom[CODE_AT + 2] = NOP >> 8; rom[CODE_AT + 3] = NOP & 0xFF;
		return rom;
	}

	void fill(std::vector<uint8_t>& bank, uint16_t v)
	{
		for(size_t i = 0; i + 1 < bank.size(); i += 2) { bank[i] = static_cast<uint8_t>(v >> 8); bank[i + 1] = static_cast<uint8_t>(v); }
	}

	uint16_t dot(const std::vector<uint8_t>& bank, uint32_t x, uint32_t y)
	{
		const size_t at = (static_cast<size_t>(y) * FB_WIDTH + x) * 2;
		return static_cast<uint16_t>((bank[at] << 8) | bank[at + 1]);
	}

	// The drawing bank is the CPU's (bus.vdp1Fb), the display bank the VDP1's own (Figure 2.1's note 2, p. 18).
	std::vector<uint8_t>& drawn() { return bus.vdp1Fb; }
	std::vector<uint8_t>& shown() { return vdp1->_fbDisplay; }

	// One case: the erase area from dot 0 of line 0 to the end of dot X3 * 8 - 1 (p. 47) and line Y3, and the dots the
	// erase must reach in it from the top: `rows` whole rows, then `rest` dots of the next. The bank handed to drawing
	// must hold EWDR there and SHOWN everywhere else, and the bank displayed must hold DRAWN.
	struct Case
	{
		std::string name;
		bool pal;
		uint16_t tvmd;
		uint16_t fbcr;     // the change asked for: the erase and change, with VBE, or the 1-cycle mode
		uint32_t x3, y3;
		uint32_t rows, rest;
	};

	std::string where(const std::vector<uint8_t>& bank, const Case& c)
	{
		// The first dot down the area's first column that isn't EWDR, and the first one along the row past the rows.
		uint32_t y = 0;
		while(y <= c.y3 && dot(bank, 0, y) == ERASED) y++;
		uint32_t x = 0;
		if(y <= c.y3) while(x < c.x3 * 8 && dot(bank, x, y) == ERASED) x++;
		char s[96];
		std::snprintf(s, sizeof s, "erased up to row %u and %u dots of the next", static_cast<unsigned>(y), static_cast<unsigned>(x));
		return s;
	}

	bool erasedAsAsked(const std::vector<uint8_t>& bank, const Case& c)
	{
		for(uint32_t y = 0; y < FB_HEIGHT; y++)
			for(uint32_t x = 0; x < FB_WIDTH; x++)
			{
				const bool in = x < c.x3 * 8 && y <= c.y3;
				const bool erased = in && (y < c.rows || (y == c.rows && x < c.rest));
				if(dot(bank, x, y) != (erased ? ERASED : SHOWN)) return false;
			}
		return true;
	}

	bool holdsAll(const std::vector<uint8_t>& bank, uint16_t v)
	{
		for(uint32_t y = 0; y < FB_HEIGHT; y++)
			for(uint32_t x = 0; x < FB_WIDTH; x++)
				if(dot(bank, x, y) != v) return false;
		return true;
	}

	void run(const Case& c)
	{
		build();
		const std::vector<uint8_t> rom = romIdle();
		applyBios("vblank_erase.bin", rom.data(), rom.size());
		if(c.pal)
		{
			bus.areaCode = saturn::SystemBus::SMPC_AREA_EU_PAL;
			bus._applyRegionTvstat();
		}
		check(bus.isPal() == c.pal, c.name + ": the region is " + (c.pal ? "PAL" : "NTSC"));
		bus.vdp1Vram[0] = static_cast<uint8_t>(CMD_END >> 8);
		bus.vdp1Vram[1] = static_cast<uint8_t>(CMD_END & 0xFF);
		runFrame();
		// Manual mode, its change asked for and no erase (VBE 0): the frames after it leave both banks as filled.
		bus.writeWord(TVMD, c.tvmd);
		bus.writeWord(TVMR, TVMR_16);
		bus.writeWord(EWDR, ERASED);
		bus.writeWord(EWLR, 0);
		bus.writeWord(EWRR, static_cast<uint16_t>((c.x3 << 9) | c.y3));
		bus.writeWord(PTMR, PTM_ON_CHANGE);
		bus.writeWord(FBCR, FBCR_CHANGE);
		runFrame();
		runFrame();
		fill(drawn(), DRAWN);
		fill(shown(), SHOWN);
		// runFrame() ends at V-Blank-IN: VBE and FBCR written here are written right after it, as p. 38 asks.
		if(c.fbcr == FBCR_CHANGE) bus.writeWord(TVMR, TVMR_16 | TVMR_VBE);
		bus.writeWord(FBCR, c.fbcr);
		runFrame();
		check(holdsAll(shown(), DRAWN), c.name + ": the change displays the bank drawn");
		check(erasedAsAsked(drawn(), c), c.name + ": the bank handed to drawing is erased " +
			(c.rows > c.y3 ? std::string("over the whole area") : "over " + std::to_string(c.rows) + " rows and " +
				std::to_string(c.rest) + " dots") + " (" + where(drawn(), c) + ")");
	}
}

int main()
{
	try
	{
		// Rows: the blank's dots over (X3 - X1 + 1) x 8 a row; the rest: what is left of them. The dots, from the
		// console's rows: 1648 x 38 (190.9 rows), 1760 x 38 (185.8) and 1760 x 22 (107.6).
		run({"NTSC 320x224, erase in the V blank", false, TVMD_320_224, FBCR_CHANGE, 40, 223, 190, 304});
		run({"NTSC 352x224, erase in the V blank", false, TVMD_352_224, FBCR_CHANGE, 44, 223, 185, 280});
		run({"NTSC 352x240, erase in the V blank", false, TVMD_352_240, FBCR_CHANGE, 44, 239, 107, 200});
		run({"PAL 320x240, erase in the V blank", true, TVMD_320_240, FBCR_CHANGE, 40, 239, 240, 0});
		run({"NTSC 320x224, the 1-cycle mode", false, TVMD_320_224, FBCR_ONE_CYCLE, 40, 223, 224, 0});
	}
	catch(const std::exception& e)
	{
		std::printf("FAIL %s\n", e.what());
		return 1;
	}
	std::printf("%d failures\n", failures);
	return failures ? 1 : 0;
}
