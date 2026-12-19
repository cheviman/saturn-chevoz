/**
 *    Name:         vcounter.cpp
 *    Description:  VCNT (18000AH) counts the field's lines from the display's first (#139): that line reads 0 and the
 *                  V blank's first reads the display's line count, in each VRESO (224, 240, 256 lines) and on NTSC
 *                  and PAL. VCNT is the line on the TV screen: a window's vertical coordinate is the V counter value
 *                  seen on screen (ST-058-R2 p. 369), and windows count from the display's first line. The scheduler's
 *                  frame starts at VBlank-IN, so the display's first line is its line (field lines - display lines).
 *                  The control is the count from VBlank-IN put back in SystemBus::_vCounterLine: every case fails but
 *                  the one without a clock.
 *    Version:      0.1.0
 *    Created:      02-12-2026
 *    Modified:     02-12-2026
 *    Author:       Sebastian Toyos
 */
#include "system_bus/system_bus.h"
#include "scheduler/scheduler.h"

#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>

namespace
{
	bool g_fail = false;

	// VDP2 registers on the SH-2's bus (ST-058-R2): TVMD p. 16, EXTEN p. 19, VCNT p. 24
	constexpr uint32_t VDP2_REG_BASE = 0x25F80000u;
	constexpr uint32_t TVMD = 0x00, EXTEN = 0x02, VCNT = 0x0A;
	constexpr uint16_t TVMD_DISP = 0x8000;
	constexpr uint32_t TVMD_VRESO_SHIFT = 4;    // VRESO1-0, bits 5-4: 224, 240, 256 lines
	constexpr uint32_t TVMD_LSMD_SHIFT = 6;     // LSMD1-0, bits 7-6: 11B double-density interlace
	constexpr uint16_t LSMD_DOUBLE = 3;
	constexpr int32_t VRESO_LINES[3] = { 224, 240, 256 };

	// The field's lines (system_bus.h: 263 measured on the console, 313 PAL) and a line's cycles in the 320 family
	constexpr int32_t NTSC_LINES = static_cast<int32_t>(saturn::SystemBus::FIELD_LINES_NTSC);
	constexpr int32_t PAL_LINES = static_cast<int32_t>(saturn::SystemBus::FIELD_LINES_PAL);
	constexpr int64_t LINE_CYCLES = saturn::SystemBus::CYCLES_PER_DOT * saturn::SystemBus::POINTS_PER_LINE;
	constexpr int64_t MID_LINE = LINE_CYCLES / 2;   // a read inside the line, not on its edge

	struct Rig
	{
		std::unique_ptr<saturn::SystemBus> bus = std::make_unique<saturn::SystemBus>();
		saturn::Scheduler plan{};
		int32_t lines;

		Rig(bool pal, int vreso, uint16_t lsmd = 0) : lines(pal ? PAL_LINES : NTSC_LINES)
		{
			bus->areaCode = pal ? saturn::SystemBus::SMPC_AREA_MASK_PAL : 0;
			bus->connectScheduler(&plan);
			bus->writeWord(VDP2_REG_BASE + TVMD, static_cast<uint16_t>(TVMD_DISP | (lsmd << TVMD_LSMD_SHIFT)
				| (static_cast<uint32_t>(vreso) << TVMD_VRESO_SHIFT)));
			bus->writeWord(VDP2_REG_BASE + EXTEN, 0);   // EXLTEN 0: reading EXTEN latches the counters
			// As Machine::runFrame starts a field: VBlank-IN now, the display the last linesVisibleTv() lines
			plan.bootFrame(lines * LINE_CYCLES, lines, static_cast<int32_t>(bus->linesVisibleTv()));
		}

		// VCNT in the middle of the scheduler's line `line` (VBlank-IN's is 0), latched by a read of EXTEN
		uint16_t vcntAt(int32_t line)
		{
			plan.cycle = plan.frameStart + line * LINE_CYCLES + MID_LINE;
			bus->readWord(VDP2_REG_BASE + EXTEN);
			return bus->readWord(VDP2_REG_BASE + VCNT);
		}
	};

	void expect(const std::string& name, uint32_t got, uint32_t want)
	{
		if(got == want) printf("PASS %s\n", name.c_str());
		else
		{
			printf("FAIL %s: VCNT %u, expected %u\n", name.c_str(), got, want);
			g_fail = true;
		}
	}
}

int main()
{
	for(int pal = 0; pal < 2; pal++)
		for(int vreso = 0; vreso < 3; vreso++)
		{
			Rig r(pal != 0, vreso);
			const int32_t display = VRESO_LINES[vreso];
			const int32_t firstDisplayed = r.lines - display;   // the scheduler's line where VBlank-OUT comes
			const std::string tag = std::string(pal ? "pal_" : "ntsc_") + std::to_string(display) + "_";
			expect(tag + "display_first_line_reads_0", r.vcntAt(firstDisplayed), 0);
			expect(tag + "display_line_10", r.vcntAt(firstDisplayed + 10), 10);
			expect(tag + "display_last_line", r.vcntAt(r.lines - 1), static_cast<uint32_t>(display - 1));
			expect(tag + "blank_first_line_reads_display_lines", r.vcntAt(0), static_cast<uint32_t>(display));
			//? The blank's later lines count on from it: the console's value there is not measured (#139)
			expect(tag + "blank_last_line", r.vcntAt(firstDisplayed - 1), static_cast<uint32_t>(r.lines - 1));
		}

	// Double-density interlace (LSMD 11B): VCT9-VCT1 carry the line and VCT0 the field (VCNT's table, the 1996
	// correction kept in _vcntOfLine), so the display's tenth line reads 10 << 1 with the native's fixed field bit
	{
		Rig r(false, 0, LSMD_DOUBLE);
		const int32_t firstDisplayed = r.lines - VRESO_LINES[0];
		expect("ntsc_224_double_density_line_0", r.vcntAt(firstDisplayed), 0);
		expect("ntsc_224_double_density_line_10", r.vcntAt(firstDisplayed + 10), 10u << 1);
	}

	// A bus without the system clock (a test's rig) derives the line from the master's cycles: with none, VCNT
	// keeps its reset value
	{
		const auto bus = std::make_unique<saturn::SystemBus>();   // its memories are megabytes: not on the stack
		bus->readWord(VDP2_REG_BASE + EXTEN);
		expect("no_clock_no_cpu", bus->readWord(VDP2_REG_BASE + VCNT), 0);
	}

	printf(g_fail ? "vdp2_vcounter: FAIL\n" : "vdp2_vcounter: all passed\n");
	return g_fail ? 1 : 0;
}
