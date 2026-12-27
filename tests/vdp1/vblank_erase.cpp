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
 *                  In the rotation and HDTV modes (TVMR bits 1 and 2) nothing can be erased during the display (p. 48),
 *                  so the 1-cycle and the manual erases are the V blank's and reach the same dots (#318):
 *                  - rotation 8, NTSC 320 x 224, a 512 x 512 area (264 words a row, p. 49): 237 rows and 112 dots, in
 *                    the VBE, 1-cycle and manual erases;
 *                  - rotation 16, 320 x 224, 1-cycle: 190 rows and 304 dots;
 *                  - HDTV 352 x 240, 1-cycle: Table 4.5's 53,136 dots, 147 rows and 216 dots;
 *                  - high resolution 8 (TVMR 001B), 1-cycle: neither mode, the whole area (their control).
 *                  Before #318 the 1-cycle and manual cases of these modes erased the whole area: they fail on cad81ca2.
 *                  In 8 bits a dot X1 counts in 16 dots (pp. 46-47) and EWDR's upper byte is the even X dots', its lower
 *                  byte the odd ones' (the register's figure) (#343), with X1 above 0 and two bytes that differ:
 *                  - high resolution 8, 1-cycle, X1 1 X3 32: dots 16 to 511 of 256 rows;
 *                  - rotation 8, VBE and 1-cycle, X1 2 X3 32 (248 words a row): 252 rows, and 256 dots from dot 32;
 *                  - 16 bits, 1-cycle, X1 1 X3 40: dots 8 to 319 (their control).
 *                  The 8-bit ones fail on 78106e16, which starts at X1 x 8 and writes the lower byte to every dot.
 *                  The controls: the native before #315 (fd10e27a) erases the whole area, and the one at da355734
 *                  stops at Table 4.5's rows (179, 175 and 103): the three NTSC cases fail on both.
 *                  And with what the 1-cycle mode erases the bank a field displayed, handed back at the next change: EWDR
 *                  and the area in force at the change that displayed it (they change "with the switching of the frame
 *                  buffer", System Register Settings Switch Timing, p. 35). Written in the V blank after that field,
 *                  when its erase in the display is over, they are the next switch's, and so is FBCR 11B written
 *                  there: the bank is erased all the same (Daytona USA's race, the native's black first picture). On
 *                  8d5077f7 the erase took the registers of the change it was handed back at, or was left out: the
 *                  three cases fail.
 *    Version:      0.5.0
 *    Created:      21-12-2026
 *    Modified:     26-12-2026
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
	// TVM 001, 010, 011 and 100: high resolution 8, rotation 16, rotation 8 and HDTV (4.1, Table 4.2, p. 37).
	constexpr uint16_t TVMR_HIRES_8 = 0x1, TVMR_ROTATION_16 = 0x2, TVMR_ROTATION_8 = 0x3, TVMR_HDTV = 0x4;
	constexpr uint16_t FBCR_ONE_CYCLE = 0x0, FBCR_CHANGE = 0x3;   // FCM 0; FCM 1 with FCT 1 (4.2, p. 38)
	constexpr uint16_t FBCR_MANUAL_ERASE = 0x2;                   // FCM 1 with FCT 0: erase in next field (p. 38)
	constexpr uint16_t PTM_ON_CHANGE = 0x2;                       // PTM 10B: drawing starts with the change (4.3, p. 45)
	constexpr uint16_t CMD_END = 0x8000;                          // CMDCTRL's END bit (7.1, p. 110)
	// The VDP2's TVMD (ST-058-R2 pp. 16-17): DISP on, HRESO in bits 2-0 (0: 320, 1: 352), VRESO in bits 5-4 (0: 224
	// lines, 1: 240).
	constexpr uint32_t TVMD = 0x25F80000;
	constexpr uint16_t TVMD_320_224 = 0x8000, TVMD_352_224 = 0x8001, TVMD_352_240 = 0x8011, TVMD_320_240 = 0x8010;
	// HRESO 101B: HDTV, 352 dots (p. 17).
	constexpr uint16_t TVMD_HDTV_352 = 0x8005;

	// The frame buffer's geometry by TVM (Table 4.2, p. 37): 512 x 256 words, or 1024 x 256 bytes in high resolution 8
	// and 512 x 512 in rotation 8. X1 and X3 count in 8 dots of 16 bits and 16 of 8 bits (p. 46).
	struct Geometry
	{
		uint32_t width, height, bytes, unit;
	};
	Geometry geometry(uint16_t tvmr)
	{
		if(!(tvmr & 0x1)) return {512, 256, 2, 8};
		return (tvmr & 0x2) ? Geometry{512, 512, 1, 16} : Geometry{1024, 256, 1, 16};
	}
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

	// A dot as a word: an 8-bit one twice, so it compares with the words above, whose two bytes are alike in the 8-bit
	// cases.
	uint16_t dot(const std::vector<uint8_t>& bank, const Geometry& g, uint32_t x, uint32_t y)
	{
		const size_t at = (static_cast<size_t>(y) * g.width + x) * g.bytes;
		return static_cast<uint16_t>((bank[at] << 8) | bank[at + g.bytes - 1]);
	}

	// The drawing bank is the CPU's (bus.vdp1Fb), the display bank the VDP1's own (Figure 2.1's note 2, p. 18).
	std::vector<uint8_t>& drawn() { return bus.vdp1Fb; }
	std::vector<uint8_t>& shown() { return vdp1->_fbDisplay; }

	// One case: the erase area from dot 0 of line 0 to the end of dot X3 * 8 - 1 (p. 47) and line Y3, and the dots the
	// erase must reach in it from the top: `rows` whole rows, then `rest` dots of the next. The bank handed to drawing
	// must hold EWDR there and SHOWN everywhere else, and the bank displayed must hold DRAWN. The manual erase changes
	// nothing and erases the bank displayed, so for it the two checks are that bank's and the drawn one's.
	struct Case
	{
		std::string name;
		bool pal;
		uint16_t tvmd;
		uint16_t fbcr;     // the change asked for: the erase and change, with VBE, or the 1-cycle mode
		uint32_t x3, y3;
		uint32_t rows, rest;
		uint16_t tvmr = TVMR_16;
		uint16_t ewdr = ERASED;
		uint32_t x1 = 0;   // the register's X1; the rest of the last row counts from its dot
	};

	// What an erased dot holds: EWDR, and in 8 bits its upper byte at even X and its lower at odd X, twice as dot() reads.
	uint16_t erasedDot(const Case& c, uint32_t x)
	{
		if(geometry(c.tvmr).bytes == 2) return c.ewdr;
		return static_cast<uint16_t>(((x & 1) ? (c.ewdr & 0xFF) : (c.ewdr >> 8)) * 0x0101);
	}

	std::string where(const std::vector<uint8_t>& bank, const Case& c)
	{
		// The first dot down the area's first column that isn't EWDR, and the first one along the row past the rows.
		const Geometry g = geometry(c.tvmr);
		const uint32_t left = c.x1 * g.unit;
		uint32_t y = 0;
		while(y <= c.y3 && dot(bank, g, left, y) == erasedDot(c, left)) y++;
		uint32_t x = left;
		if(y <= c.y3) while(x < c.x3 * g.unit && dot(bank, g, x, y) == erasedDot(c, x)) x++;
		x -= left;
		char s[96];
		std::snprintf(s, sizeof s, "erased up to row %u and %u dots of the next", static_cast<unsigned>(y), static_cast<unsigned>(x));
		return s;
	}

	bool erasedAsAsked(const std::vector<uint8_t>& bank, const Case& c, uint16_t kept)
	{
		const Geometry g = geometry(c.tvmr);
		for(uint32_t y = 0; y < g.height; y++)
			for(uint32_t x = 0; x < g.width; x++)
			{
				const uint32_t left = c.x1 * g.unit;
				const bool in = x >= left && x < c.x3 * g.unit && y <= c.y3;
				const bool erased = in && (y < c.rows || (y == c.rows && x - left < c.rest));
				if(dot(bank, g, x, y) != (erased ? erasedDot(c, x) : kept)) return false;
			}
		return true;
	}

	bool holdsAll(const std::vector<uint8_t>& bank, const Case& c, uint16_t v)
	{
		const Geometry g = geometry(c.tvmr);
		for(uint32_t y = 0; y < g.height; y++)
			for(uint32_t x = 0; x < g.width; x++)
				if(dot(bank, g, x, y) != v) return false;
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
		bus.writeWord(TVMR, c.tvmr);
		bus.writeWord(EWDR, c.ewdr);
		bus.writeWord(EWLR, static_cast<uint16_t>(c.x1 << 9));
		bus.writeWord(EWRR, static_cast<uint16_t>((c.x3 << 9) | c.y3));
		bus.writeWord(PTMR, PTM_ON_CHANGE);
		bus.writeWord(FBCR, FBCR_CHANGE);
		runFrame();
		runFrame();
		fill(drawn(), DRAWN);
		fill(shown(), SHOWN);
		// runFrame() ends at V-Blank-IN: VBE and FBCR written here are written right after it, as p. 38 asks.
		if(c.fbcr == FBCR_CHANGE) bus.writeWord(TVMR, c.tvmr | TVMR_VBE);
		bus.writeWord(FBCR, c.fbcr);
		runFrame();
		const std::string over = c.rows > c.y3 ? std::string("over the whole area") : "over " + std::to_string(c.rows) +
			" rows and " + std::to_string(c.rest) + " dots";
		if(c.fbcr == FBCR_MANUAL_ERASE)
		{
			// The field this V-Blank-OUT starts erases the bank it displays (p. 38's table).
			runFrame();
			check(holdsAll(drawn(), c, DRAWN), c.name + ": the bank drawn is left");
			check(erasedAsAsked(shown(), c, SHOWN), c.name + ": the bank displayed is erased " + over + " (" +
				where(shown(), c) + ")");
			return;
		}
		check(holdsAll(shown(), c, DRAWN), c.name + ": the change displays the bank drawn");
		check(erasedAsAsked(drawn(), c, SHOWN), c.name + ": the bank handed to drawing is erased " + over + " (" +
			where(drawn(), c) + ")");
	}

	// Manual mode to the 1-cycle mode, then what the second change hands to drawing: the bank the first one displayed,
	// with the EWDR and area of the first. `ptm` and `fbcr` are what the V blank between the two leaves written.
	void handedBack(const std::string& name, uint16_t ptm, uint16_t fbcr)
	{
		build();
		const std::vector<uint8_t> rom = romIdle();
		applyBios("vblank_erase.bin", rom.data(), rom.size());
		bus.vdp1Vram[0] = static_cast<uint8_t>(CMD_END >> 8);
		bus.vdp1Vram[1] = static_cast<uint8_t>(CMD_END & 0xFF);
		runFrame();
		bus.writeWord(TVMD, TVMD_320_224);
		bus.writeWord(TVMR, TVMR_16);
		bus.writeWord(PTMR, ptm);
		bus.writeWord(FBCR, FBCR_CHANGE);
		runFrame();
		runFrame();
		bus.writeWord(EWDR, ERASED);
		bus.writeWord(EWLR, 0);
		bus.writeWord(EWRR, static_cast<uint16_t>((40 << 9) | 223));
		bus.writeWord(FBCR, FBCR_ONE_CYCLE);
		runFrame();
		fill(shown(), SHOWN);
		// The field is over (V-Blank-IN): another colour and a narrower area, for the next one.
		bus.writeWord(EWDR, DRAWN);
		bus.writeWord(EWRR, static_cast<uint16_t>((20 << 9) | 99));
		bus.writeWord(FBCR, fbcr);
		runFrame();
		const Case c{name, false, TVMD_320_224, fbcr, 40, 223, 224, 0};
		check(erasedAsAsked(drawn(), c, SHOWN), name + ": the bank handed back holds the first EWDR over the first area (" +
			where(drawn(), c) + ")");
	}
}

int main()
{
	try
	{
		handedBack("1-cycle, a drawing at each change", PTM_ON_CHANGE, FBCR_ONE_CYCLE);
		handedBack("1-cycle, no drawing", 0, FBCR_ONE_CYCLE);
		handedBack("1-cycle, FBCR 11B written in the blank", PTM_ON_CHANGE, FBCR_CHANGE);
		// Rows: the blank's dots over (X3 - X1 + 1) x 8 a row; the rest: what is left of them. The dots, from the
		// console's rows: 1648 x 38 (190.9 rows), 1760 x 38 (185.8) and 1760 x 22 (107.6).
		run({"NTSC 320x224, erase in the V blank", false, TVMD_320_224, FBCR_CHANGE, 40, 223, 190, 304});
		run({"NTSC 352x224, erase in the V blank", false, TVMD_352_224, FBCR_CHANGE, 44, 223, 185, 280});
		run({"NTSC 352x240, erase in the V blank", false, TVMD_352_240, FBCR_CHANGE, 44, 239, 107, 200});
		run({"PAL 320x240, erase in the V blank", true, TVMD_320_240, FBCR_CHANGE, 40, 239, 240, 0});
		run({"NTSC 320x224, the 1-cycle mode", false, TVMD_320_224, FBCR_ONE_CYCLE, 40, 223, 224, 0});
		// The rotation and HDTV modes (#318). 320 x 224's 62,624 dots over 264 a row and over 328; HDTV's 53,136 over 360.
		constexpr uint16_t BYTES = 0x8181;
		run({"rotation 8, erase in the V blank", false, TVMD_320_224, FBCR_CHANGE, 32, 511, 237, 112, TVMR_ROTATION_8, BYTES});
		run({"rotation 8, the 1-cycle mode", false, TVMD_320_224, FBCR_ONE_CYCLE, 32, 511, 237, 112, TVMR_ROTATION_8, BYTES});
		run({"rotation 8, the manual erase", false, TVMD_320_224, FBCR_MANUAL_ERASE, 32, 511, 237, 112, TVMR_ROTATION_8, BYTES});
		run({"rotation 16, the 1-cycle mode", false, TVMD_320_224, FBCR_ONE_CYCLE, 40, 223, 190, 304, TVMR_ROTATION_16});
		run({"HDTV 352x240, the 1-cycle mode", false, TVMD_HDTV_352, FBCR_ONE_CYCLE, 44, 239, 147, 216, TVMR_HDTV});
		run({"high resolution 8, the 1-cycle mode", false, TVMD_320_224, FBCR_ONE_CYCLE, 32, 255, 256, 0, TVMR_HIRES_8, BYTES});
		// X1 above 0, and in 8 bits EWDR's two bytes (#343).
		constexpr uint16_t EVEN_ODD = 0x4182;
		run({"high resolution 8, X1 1", false, TVMD_320_224, FBCR_ONE_CYCLE, 32, 255, 256, 0, TVMR_HIRES_8, EVEN_ODD, 1});
		run({"rotation 8, X1 2, erase in the V blank", false, TVMD_320_224, FBCR_CHANGE, 32, 511, 252, 256, TVMR_ROTATION_8, EVEN_ODD, 2});
		run({"rotation 8, X1 2, the 1-cycle mode", false, TVMD_320_224, FBCR_ONE_CYCLE, 32, 511, 252, 256, TVMR_ROTATION_8, EVEN_ODD, 2});
		run({"16 bits, X1 1, the 1-cycle mode", false, TVMD_320_224, FBCR_ONE_CYCLE, 40, 223, 224, 0, TVMR_16, ERASED, 1});
	}
	catch(const std::exception& e)
	{
		std::printf("FAIL %s\n", e.what());
		return 1;
	}
	std::printf("%d failures\n", failures);
	return failures ? 1 : 0;
}
