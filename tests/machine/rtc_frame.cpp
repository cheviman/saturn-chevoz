/**
 *    Name:         rtc_frame.cpp
 *    Description:  The console's RTC advances by the emulated time of each field (#215), through the whole machine: a
 *                  program of two instructions stands for the BIOS and spins, on NTSC and PAL, in the 320 and the 352
 *                  families (the VDP2's HRESO and the clock CKCHG chose). After each field the RTC reads the exact
 *                  integer arithmetic of the fields run: their SH-2 cycles at the clock of ST-169-R1 p. 3 (Table
 *                  1.1), the lines per field and four cycles a dot (#60, the console's field_length), floored to ms.
 *                  PAL 320's field 125 ends on a whole millisecond (2504 ms), where a sum in doubles read one less.
 *                  In interlace (TVMD LSMD 10B or 11B) NTSC's two fields add up to 525 lines, 262.5 each (#334: the
 *                  console's 477,750 cycles a field at 704x480, sdk/tests/sgl_field, US Model 2, 23-12-2026), and a
 *                  state saved with a 262-line field in hand loads.
 *                  The control, run on the code of before (a fixed 1001/60 ms or 20 ms a field): NTSC reads less
 *                  than the exact figure from field 7 and PAL from field 32; the test states how far for its last.
 *    Version:      0.2.0
 *    Created:      09-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */
#include "machine/machine.h"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace
{
	using namespace saturn::machine;

	// The boot ROM's size (512 KB) and where the program starts, past the vectors.
	constexpr size_t ROM_BYTES = 0x80000;
	constexpr uint32_t CODE_AT = 0x100;
	// Power-on reset: the SH-2 takes its PC from vector 0 and its SP from vector 1 (SH7604 manual, table 4.4).
	constexpr uint32_t RESET_SP = 0x06100000;
	// BRA to itself and a NOP in its slot (SH7604 manual, table 2.16: BRA is 1010dddddddddddd, PC + 4 + disp * 2, so
	// disp -2).
	constexpr uint16_t BRA_SELF = 0xAFFE, NOP = 0x0009;

	// The console's date at power on, as the bus sets it: 1996-01-01 12:00:00 UTC (system_bus.cpp, rtcMs's start).
	constexpr int64_t RTC_START_MS = 820497600000LL;

	// The system clock in Hz (ST-169-R1 p. 3, Table 1.1) and the field: NTSC's 263 lines (the console's
	// sdk/tests/field_length, #60), PAL's 313 (htmlsaturn's, not measured), four cycles a dot of a line of 427 dots
	// (320 family) or 455 (352).
	constexpr int64_t NTSC_320_HZ = 26874100, NTSC_352_HZ = 28636400, PAL_320_HZ = 26687500, PAL_352_HZ = 28437500;
	constexpr int64_t NTSC_LINES = 263, PAL_LINES = 313;
	constexpr int64_t LINE_320 = 4 * 427, LINE_352 = 4 * 455;
	constexpr int64_t MS_PER_SECOND = 1000;
	// TVMD's HRESO bit 0, which picks the 352 family (ST-058-R2, TVMD, p. 20), in the register's low byte.
	constexpr uint8_t TVMD_HRESO_352 = 0x01;
	// TVMD's LSMD1-0, bits 7-6 (ST-058-R2, TVMD): 10B single-density interlace, 11B double-density.
	constexpr uint8_t TVMD_LSMD_SINGLE = 0x80, TVMD_LSMD_DOUBLE = 0xC0;
	// NTSC's interlaced frame: two fields, 525 lines, 262.5 each (the console's 704x480, #334).
	//? Which field is the short one is not measured: only the two's sum is checked.
	constexpr int64_t NTSC_FRAME_LINES = 525;

	// The fields run in each case: 10 s on NTSC, 12 s on PAL.
	constexpr int FIELDS = 600;

	int failures = 0;

	void check(bool ok, const std::string& what)
	{
		std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
		if(!ok) failures++;
	}

	struct Case
	{
		const char* name;
		bool pal, family352;
		int64_t hz, lines, line;
		uint8_t lsmd;   // 0 non-interlaced; `lines` is then a field's
	};

	std::vector<uint8_t> spinRom()
	{
		std::vector<uint8_t> rom(ROM_BYTES, 0);
		const uint32_t words[2] = { CODE_AT, RESET_SP };
		for(int w = 0; w < 2; w++)
			for(int b = 0; b < 4; b++) rom[4 * w + b] = static_cast<uint8_t>(words[w] >> (24 - 8 * b));
		const uint16_t code[2] = { BRA_SELF, NOP };
		for(int i = 0; i < 2; i++)
		{
			rom[CODE_AT + 2 * i] = static_cast<uint8_t>(code[i] >> 8);
			rom[CODE_AT + 2 * i + 1] = static_cast<uint8_t>(code[i]);
		}
		return rom;
	}

	void run(const Case& c)
	{
		build();
		const std::vector<uint8_t> rom = spinRom();
		applyBios("rtc_frame.bin", rom.data(), rom.size());
		bus.areaCode = c.pal ? saturn::SystemBus::SMPC_AREA_EU_PAL : saturn::SystemBus::SMPC_AREA_NA;
		bus._applyRegionTvstat();
		bus.smpcDotsel = c.family352;
		if(c.family352) bus.vdp2Regs[1] |= TVMD_HRESO_352;
		bus.vdp2Regs[1] |= c.lsmd;

		const std::string name = c.name;
		// The repeat: one field, or NTSC's interlaced two, whose sum alone is known
		const bool halfLine = c.lsmd != 0 && !c.pal;
		const int period = halfLine ? 2 : 1;
		const int64_t cyclesPerPeriod = (halfLine ? NTSC_FRAME_LINES : c.lines) * c.line;
		const int64_t cyclesPerField = cyclesPerPeriod / period;
		int64_t firstBad = -1, badRtc = 0, badWant = 0, firstBadField = -1;
		for(int f = 1; f <= FIELDS; f++)
		{
			const int64_t before = plan.cycle;
			runFrame();
			// An interlaced field is one of the whole lines either side of 262.5
			const int64_t ran = plan.cycle - before;
			const bool fieldOk = halfLine ? (ran == (c.lines - 1) * c.line || ran == c.lines * c.line)
				: ran == cyclesPerField;
			if(firstBadField < 0 && !fieldOk) firstBadField = f;
			// A state saved with the field just run in hand loads (the first interlaced one is 262 lines long)
			if(f == 1 && c.lsmd != 0)
			{
				bool loaded = true;
				try { loadState(saveState()); }
				catch(const std::exception& e) { loaded = false; std::printf("     %s\n", e.what()); }
				check(loaded, name + ": the state of an interlaced field loads");
			}
			if(f % period != 0) continue;
			const int64_t want = RTC_START_MS + f / period * cyclesPerPeriod * MS_PER_SECOND / c.hz;
			if(firstBad < 0 && bus.rtcMs != want) { firstBad = f; badRtc = bus.rtcMs; badWant = want; }
		}
		check(firstBadField < 0, name + ": each field is its lines long" +
			(firstBadField < 0 ? std::string() : ", not field " + std::to_string(firstBadField)));
		check(plan.cycle == static_cast<int64_t>(FIELDS) / period * cyclesPerPeriod,
			name + ": the field runs " + std::to_string(cyclesPerField) + " cycles (" + std::to_string(plan.cycle) +
			" over " + std::to_string(FIELDS) + " fields)");
		check(firstBad < 0, name + ": the RTC reads its fields' time after each of " + std::to_string(FIELDS) +
			(firstBad < 0 ? std::string() : ", first off at field " + std::to_string(firstBad) + ": " +
			std::to_string(badRtc - RTC_START_MS) + " ms, want " + std::to_string(badWant - RTC_START_MS)));
		const int64_t fixed = c.pal ? static_cast<int64_t>(FIELDS) * 20 : static_cast<int64_t>(FIELDS) * 1001 / 60;
		std::printf("     %s: %lld ms after %d fields; the fixed field of before gives %lld, %lld ms less\n",
			c.name, static_cast<long long>(bus.rtcMs - RTC_START_MS), FIELDS, static_cast<long long>(fixed),
			static_cast<long long>(bus.rtcMs - RTC_START_MS - fixed));
	}
}

int main()
{
	const Case cases[] = {
		{ "NTSC 320", false, false, NTSC_320_HZ, NTSC_LINES, LINE_320, 0 },
		{ "NTSC 352", false, true, NTSC_352_HZ, NTSC_LINES, LINE_352, 0 },
		{ "PAL 320", true, false, PAL_320_HZ, PAL_LINES, LINE_320, 0 },
		{ "PAL 352", true, true, PAL_352_HZ, PAL_LINES, LINE_352, 0 },
		// The console's own case: 477,750 cycles a field
		{ "NTSC 352 double density", false, true, NTSC_352_HZ, NTSC_LINES, LINE_352, TVMD_LSMD_DOUBLE },
		//? Not measured: the 320 family and single density, taken as the same TV sync; PAL interlace, left at 313
		{ "NTSC 320 double density", false, false, NTSC_320_HZ, NTSC_LINES, LINE_320, TVMD_LSMD_DOUBLE },
		{ "NTSC 352 single density", false, true, NTSC_352_HZ, NTSC_LINES, LINE_352, TVMD_LSMD_SINGLE },
		{ "PAL 352 double density", true, true, PAL_352_HZ, PAL_LINES, LINE_352, TVMD_LSMD_DOUBLE },
	};
	for(const Case& c : cases) run(c);
	powerOff();
	std::printf(failures ? "FAILED: %d\n" : "all passed\n", failures);
	return failures ? 1 : 0;
}
