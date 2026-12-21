/**
 *    Name:         hcounter.cpp
 *    Description:  HCNT (0x25F80008) is the screen's horizontal coordinate (ST-058-R2 p. 369), latched by a read of
 *                  EXTEN with EXLTEN 0. The console's reading (cheviman/saturn-fullset#773's case c773, 14-12-2026:
 *                  a level-2 DMA list in the V blank read VCNT 226 with HCNT 870 on one disc and 872 on the other,
 *                  past the 854 a plain count of a 427-dot line reaches) and the layout taken from Mednafen (see the
 *                  comment over _hCounterOfDot): the counter is 0 at the display's first dot, counts on through the
 *                  right border, and at the H-sync, where the V counter steps, holds HCOUNT_SYNC_AT plus what its 9
 *                  bits lack of the line, so the sync's first dot reads 0x1B0 and the dot before the display's reads
 *                  0x1FF. The control is the code before #273 (HCNT = the line's dot << 1), under which the console's
 *                  two cases, the sync's and the display's cases fail.
 *    Version:      0.1.0
 *    Created:      21-12-2026
 *    Modified:     21-12-2026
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

	// VDP2 registers on the SH-2's bus (ST-058-R2): TVMD p. 16, EXTEN p. 19, HCNT p. 23, VCNT p. 24
	constexpr uint32_t VDP2_REG_BASE = 0x25F80000u;
	constexpr uint32_t TVMD = 0x00, EXTEN = 0x02, HCNT = 0x08, VCNT = 0x0A;
	constexpr uint16_t TVMD_DISP = 0x8000;

	struct Rig
	{
		std::unique_ptr<saturn::SystemBus> bus = std::make_unique<saturn::SystemBus>();
		saturn::Scheduler plan{};
		int32_t lines;
		int64_t lineCycles;

		Rig(uint32_t hreso) : lines(static_cast<int32_t>(saturn::SystemBus::FIELD_LINES_NTSC))
		{
			bus->areaCode = 0;
			bus->connectScheduler(&plan);
			bus->writeWord(VDP2_REG_BASE + TVMD, static_cast<uint16_t>(TVMD_DISP | hreso));   // VRESO 0: 224 lines
			bus->writeWord(VDP2_REG_BASE + EXTEN, 0);   // EXLTEN 0: reading EXTEN latches the counters
			lineCycles = saturn::SystemBus::CYCLES_PER_DOT * (hreso & 1
				? saturn::SystemBus::POINTS_PER_LINE_352 : saturn::SystemBus::POINTS_PER_LINE);
			// As Machine::runFrame starts a field: VBlank-IN now, the display the last linesVisibleTv() lines
			plan.bootFrame(lines * lineCycles, lines, static_cast<int32_t>(bus->linesVisibleTv()));
		}

		// The register `reg` after a latch in the middle of the scheduler's line `line`, at its dot `dot`, counted
		// from the V counter's step (VBlank-IN's line is 0)
		uint16_t readAt(int32_t line, uint32_t dot, uint32_t reg)
		{
			plan.cycle = plan.frameStart + line * lineCycles
				+ static_cast<int64_t>(dot) * saturn::SystemBus::CYCLES_PER_DOT + saturn::SystemBus::CYCLES_PER_DOT / 2;
			bus->readWord(VDP2_REG_BASE + EXTEN);
			return bus->readWord(VDP2_REG_BASE + reg);
		}

		uint16_t hcntAt(int32_t line, uint32_t dot) { return readAt(line, dot, HCNT); }
		uint16_t vcntAt(int32_t line, uint32_t dot) { return readAt(line, dot, VCNT); }
	};

	void expect(const std::string& name, uint32_t got, uint32_t want)
	{
		if(got == want) printf("PASS %s\n", name.c_str());
		else
		{
			printf("FAIL %s: read %u, expected %u\n", name.c_str(), got, want);
			g_fail = true;
		}
	}
}

int main()
{
	// The 320 family (HRESO 0), the scheduler's line 2: the console read VCNT 226 with HCNT 870 and 872 there
	{
		Rig r(0);
		expect("ntsc_320_vcnt_226", r.vcntAt(2, 3), 226);
		expect("ntsc_320_console_870", r.hcntAt(2, 3), 870);
		expect("ntsc_320_console_872", r.hcntAt(2, 4), 872);
		expect("ntsc_320_sync_first_dot", r.hcntAt(2, 0), 864);   // the H-sync's first dot, 0x1B0
		expect("ntsc_320_before_display", r.hcntAt(2, 79), 1022);   // the dot before the display's first, 0x1FF
		expect("ntsc_320_display_first_dot", r.hcntAt(2, 80), 0);   // the display's first dot
		expect("ntsc_320_display_last_dot", r.hcntAt(2, 399), 638);
		expect("ntsc_320_line_last_dot", r.hcntAt(2, 426), 692);
	}

	// The 352 family (HRESO 1): the same 80 dots from the V counter's step to the display, a longer line
	{
		Rig r(1);
		expect("ntsc_352_sync_first_dot", r.hcntAt(2, 0), 864);
		expect("ntsc_352_before_display", r.hcntAt(2, 79), 1022);
		expect("ntsc_352_display_first_dot", r.hcntAt(2, 80), 0);
		expect("ntsc_352_line_last_dot", r.hcntAt(2, 454), 748);
	}

	printf(g_fail ? "vdp2_hcounter: FAIL\n" : "vdp2_hcounter: all passed\n");
	return g_fail ? 1 : 0;
}
