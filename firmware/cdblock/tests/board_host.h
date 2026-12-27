/**
 *    Name:         board_host.h
 *    Description:  The host's side of our CD block firmware on the SH-1 board in the native (#180), as its tests use
 *                  it: the registers, a command and its answer, the data port.
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once
#include "system_bus/system_bus.h"
#include "cd/cd.h"
#include "cd/cd_board.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

namespace
{
	constexpr uint32_t HIRQ = 0x25890008;
	constexpr uint32_t CR1 = 0x25890018, CR_STEP = 4;
	constexpr uint32_t DATA_PORT = 0x25818000;
	constexpr uint32_t IMAGE_SECTORS = 64;
	constexpr uint32_t SEGMENTS_A_SECOND = 60 * 263;
	// A command is answered within microseconds; the drive's startup takes its TOC reports and a seek.
	constexpr double COMMAND_WAIT = 0.01, BOOT_WAIT = 1.0, DRIVE_WAIT = 3.0;
	// E0 on a Saturn disc ends with the ring seek; the whole check takes the console's 4.59 s (#354).
	constexpr double CHECK_WAIT = 4.8;

	int failures = 0;
	void check(bool ok, const std::string& what)
	{
		std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
		if(!ok) failures++;
	}

	using Words = std::array<uint16_t, 4>;

	std::string show(const Words& w)
	{
		char text[32];
		std::snprintf(text, sizeof text, "%04X %04X %04X %04X", w[0], w[1], w[2], w[3]);
		return text;
	}

	struct Host
	{
		saturn::CdReader reader;
		std::unique_ptr<saturn::SystemBus> bus = std::make_unique<saturn::SystemBus>();

		// Without the board, the high-level CD block on its own time: 150 drive steps a second (2x), a report each field.
		bool high = false;
		double field = 0;

		void segment()
		{
			const int64_t cycles = bus->clockHz() / SEGMENTS_A_SECOND;
			bus->smpcTick(cycles);
			if(!high) { bus->cdBoardRun(cycles); return; }
			bus->cdTick(150.0 / SEGMENTS_A_SECOND);
			field += 60.0 / SEGMENTS_A_SECOND;
			while(field >= 1) { bus->cdPeriodic(); field -= 1; }
		}

		void run(double seconds)
		{
			for(double t = 0; t < seconds; t += 1.0 / SEGMENTS_A_SECOND) segment();
		}

		bool until(uint16_t flags, double seconds)
		{
			for(double t = 0; t < seconds && (bus->readWord(HIRQ) & flags) != flags; t += 1.0 / SEGMENTS_A_SECOND)
				segment();
			return (bus->readWord(HIRQ) & flags) == flags;
		}

		Words answer()
		{
			Words w;
			for(uint32_t i = 0; i < 4; i++) w[i] = bus->readWord(CR1 + CR_STEP * i);
			return w;
		}

		// HIRQ cleared, CR1-CR4 written, CMOK waited for and then `flags`.
		Words command(const Words& w, uint16_t flags = 0x0001)
		{
			bus->writeWord(HIRQ, 0);
			for(uint32_t i = 0; i < 4; i++) bus->writeWord(CR1 + CR_STEP * i, w[i]);
			check(until(0x0001, COMMAND_WAIT), "CMOK for " + show(w));
			const Words a = answer();
			check(until(flags, COMMAND_WAIT), "HIRQ for " + show(w));
			return a;
		}

		void expect(const std::string& what, const Words& got, const Words& want)
		{
			check(got == want, what + ": " + show(got) + (got == want ? "" : ", want " + show(want)));
		}

		std::vector<uint16_t> read(size_t count)
		{
			std::vector<uint16_t> words;
			while(words.size() < count) words.push_back(bus->readWord(DATA_PORT));
			return words;
		}
	};
}
