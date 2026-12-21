/**
 *    Name:         manual_erase.cpp
 *    Description:  The VDP1's manual erase and manual change against ST-013-R3 4.2, pp. 38-39 (#161), through the whole
 *                  machine. FBCR is written from the host at V-Blank-IN, where runFrame() ends, so in the V blank: the
 *                  next V-Blank-OUT takes it (p. 38, "updated at the time of a field change"; #212 measured where).
 *                  With the frame buffers filled by hand, the bank drawn with one value and the bank displayed with
 *                  another, it checks:
 *                  - FCM 1 and FCT 0, "Erase in next field": the next field still shows the display bank as it was
 *                    (Table 4.3(a): "Display and erase/write"), the field after it shows it holding EWDR inside the
 *                    erase area and as it was outside, and the bank drawn is never touched;
 *                  - a drawing started in that blank (PTM 01B) doesn't erase the bank drawn either: what the CPU wrote
 *                    into it stays, as sdk/samples/blend's render callback needs;
 *                  - erase, then FCM 1 and FCT 1 in the next blank (Table 4.3(a)'s rows): the change comes at that
 *                    blank's V-Blank-OUT ("Change in next field"), the bank drawn is displayed and the erased one is
 *                    handed to drawing;
 *                  - the change alone erases nothing (p. 39, Change (Manual Mode): "erase/write is not performed").
 *                  The control: the native before #161 (1d14c11) erased when the next drawing started, the bank about
 *                  to be drawn: the display bank's erase, the drawing started in the erase's blank and the bank handed
 *                  back after erase and change fail (4 failures).
 *    Version:      0.1.0
 *    Created:      21-12-2026
 *    Modified:     21-12-2026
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
	constexpr uint16_t TVMR_16 = 0x0;                              // TVM 000: 16 bits a dot, 512 x 256 (4.1, p. 36)
	constexpr uint16_t FBCR_ERASE = 0x2, FBCR_CHANGE = 0x3;       // FCM 1 with FCT 0 or 1 (4.2, p. 38)
	constexpr uint16_t PTM_ON_WRITE = 0x1;                         // 4.3, p. 45
	constexpr uint16_t CMD_END = 0x8000;                           // CMDCTRL's END bit (7.1, p. 110)
	// The erase area (4.4, pp. 46-47): EWLR's X1 in 8 dots (bits 14-9) and Y1 (bits 8-0); EWRR's X3 in 8 dots (bits
	// 15-9), the area ending before dot X3 * 8, and Y3 (bits 8-0). Dots 8 to 319 of lines 4 to 199.
	constexpr uint32_t AREA_X1 = 1, AREA_Y1 = 4, AREA_X3 = 40, AREA_Y3 = 199;
	constexpr uint16_t EWLR_AREA = (AREA_X1 << 9) | AREA_Y1, EWRR_AREA = (AREA_X3 << 9) | AREA_Y3;
	// The VDP2's TVMD (ST-058-R2 p. 16): the display on, 320 x 224.
	constexpr uint32_t TVMD = 0x25F80000;
	constexpr uint16_t TVMD_DISP = 0x8000;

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

	// What a bank holds: `inside` in the whole erase area and `outside` everywhere else.
	bool holds(const std::vector<uint8_t>& bank, uint16_t inside, uint16_t outside)
	{
		for(uint32_t y = 0; y < FB_HEIGHT; y++)
			for(uint32_t x = 0; x < FB_WIDTH; x++)
			{
				const bool in = x >= AREA_X1 * 8 && x < AREA_X3 * 8 && y >= AREA_Y1 && y <= AREA_Y3;
				if(dot(bank, x, y) != (in ? inside : outside)) return false;
			}
		return true;
	}

	std::string what(const std::vector<uint8_t>& bank)
	{
		char s[64];
		std::snprintf(s, sizeof s, "%04X inside the area, %04X outside", dot(bank, AREA_X1 * 8, AREA_Y1), dot(bank, 0, 0));
		return s;
	}

	// The drawing bank is the CPU's (bus.vdp1Fb), the display bank the VDP1's own (Figure 2.1's note 2, p. 18).
	std::vector<uint8_t>& drawn() { return bus.vdp1Fb; }
	std::vector<uint8_t>& shown() { return vdp1->_fbDisplay; }

	// The machine in manual mode with the banks known, at V-Blank-IN: a change asked for to leave the 1-cycle mode
	// (p. 39's Change: "normally used when switching from the 1-cycle mode to the manual mode"), a field with nothing
	// asked for, then the banks filled and one more such field, which must leave them as they are.
	void setUp(const std::string& name)
	{
		build();
		const std::vector<uint8_t> rom = romIdle();
		applyBios("manual_erase.bin", rom.data(), rom.size());
		bus.vdp1Vram[0] = static_cast<uint8_t>(CMD_END >> 8);
		bus.vdp1Vram[1] = static_cast<uint8_t>(CMD_END & 0xFF);
		runFrame();
		bus.writeWord(TVMD, TVMD_DISP);
		bus.writeWord(TVMR, TVMR_16);
		bus.writeWord(EWDR, ERASED);
		bus.writeWord(EWLR, EWLR_AREA);
		bus.writeWord(EWRR, EWRR_AREA);
		bus.writeWord(FBCR, FBCR_CHANGE);
		runFrame();
		runFrame();
		fill(drawn(), DRAWN);
		fill(shown(), SHOWN);
		runFrame();
		check(holds(drawn(), DRAWN, DRAWN) && holds(shown(), SHOWN, SHOWN), name + ": a field with nothing asked for in manual mode leaves both banks");
	}

	void testErase()
	{
		const std::string name = "erase";
		setUp(name);
		bus.writeWord(FBCR, FBCR_ERASE);
		runFrame();
		check(holds(shown(), SHOWN, SHOWN), name + ": the next field shows the display bank as it was (" + what(shown()) + ")");
		check(holds(drawn(), DRAWN, DRAWN), name + ": the bank drawn isn't touched in the erase's field (" + what(drawn()) + ")");
		runFrame();
		check(holds(shown(), ERASED, SHOWN), name + ": the field after it shows the display bank erased, the area only (" + what(shown()) + ")");
		check(holds(drawn(), DRAWN, DRAWN), name + ": the bank drawn is still not touched (" + what(drawn()) + ")");
	}

	void testEraseWithDrawing()
	{
		const std::string name = "erase with a drawing started in its blank";
		setUp(name);
		bus.writeWord(FBCR, FBCR_ERASE);
		bus.writeWord(PTMR, PTM_ON_WRITE);
		runFrame();
		check(holds(drawn(), DRAWN, DRAWN), name + ": what the CPU wrote into the bank drawn stays (" + what(drawn()) + ")");
		runFrame();
		check(holds(shown(), ERASED, SHOWN), name + ": the display bank is the one erased (" + what(shown()) + ")");
	}

	void testEraseThenChange()
	{
		const std::string name = "erase, then change";
		setUp(name);
		bus.writeWord(FBCR, FBCR_ERASE);
		runFrame();
		bus.writeWord(FBCR, FBCR_CHANGE);
		runFrame();
		check(holds(shown(), DRAWN, DRAWN), name + ": the change is this blank's, the bank drawn displayed (" + what(shown()) + ")");
		check(holds(drawn(), ERASED, SHOWN), name + ": the erased bank is handed to drawing (" + what(drawn()) + ")");
	}

	void testChange()
	{
		const std::string name = "change";
		setUp(name);
		bus.writeWord(FBCR, FBCR_CHANGE);
		runFrame();
		check(holds(shown(), DRAWN, DRAWN), name + ": the change is this blank's, the bank drawn displayed (" + what(shown()) + ")");
		check(holds(drawn(), SHOWN, SHOWN), name + ": nothing erased (" + what(drawn()) + ")");
	}
}

int main()
{
	try
	{
		testErase();
		testEraseWithDrawing();
		testEraseThenChange();
		testChange();
	}
	catch(const std::exception& e)
	{
		std::printf("FAIL %s\n", e.what());
		return 1;
	}
	std::printf("%d failures\n", failures);
	return failures ? 1 : 0;
}
