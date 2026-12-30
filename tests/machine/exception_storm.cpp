/**
 *    Name:         exception_storm.cpp
 *    Description:  The time per frame of a crashed program (#122): both SH-2s take an exception whose handler is
 *                  itself an undefined code, from a stack pointer off a multiple of four, so each loop stacks 16
 *                  bytes lower (the general illegal instruction, then the stacking's address error: SH7604 manual,
 *                  4.5.4 and 4.8.3, pp. 75 and 77) and every address error names an address no one named before.
 *                  R15 walks down from work RAM through the chips' address space. The program is written here
 *                  from the manual's vector table; the ROM holds no Sega code.
 *                  Checks: the alerts written to stderr stay under LOG_BOUND bytes in all (what grew was the
 *                  log: every new address was a new warning written whole, 4.6 MB a frame), and no block of
 *                  frames takes more than FLAT_FACTOR times the first one. The controls: the storm happened
 *                  (both CPUs still running, R15 far below where it started, alerts counted without a head).
 *                  The walk also crosses the doorbell's addresses (01000000H-017FFFFFH), where each of the
 *                  master's writes ran the slave 400 instructions beside its own time: 3.4 s a frame until the
 *                  doorbell's bursts got a frame's worth of cycles at most.
 *                  With the log's bound taken out the log passes LOG_BOUND in the first block, and the run stops
 *                  there rather than write gigabytes; with the bursts' budget taken out a block past frame 890
 *                  takes hundreds of times the first one.
 *                  The time is the thread's own on the processor, not the clock's: beside other programs a block
 *                  of frames that waited its turn read 104 ms a frame against the first one's 6.7 and failed.
 *    Version:      0.1.1
 *    Created:      03-12-2026
 *    Modified:     30-12-2026 (0.1.1: the thread's processor time, not the clock's)
 *    Author:       Sebastian Toyos
 */
#include "machine/machine.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace
{
	using namespace saturn::machine;

	// The milliseconds this thread has had the processor. Windows counts them by its clock tick, 15.6 ms: a block of
	// frames is some 200 ms or more.
	double threadMs()
	{
#if defined(_WIN32)
		FILETIME created, ended, kernel, user;
		if(!GetThreadTimes(GetCurrentThread(), &created, &ended, &kernel, &user)) return 0.0;
		const auto units = [](const FILETIME& t) { return (static_cast<uint64_t>(t.dwHighDateTime) << 32) | t.dwLowDateTime; };
		return static_cast<double>(units(kernel) + units(user)) / 1e4;   // from units of 100 ns
#else
		timespec t{};
		if(clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t) != 0) return 0.0;
		return static_cast<double>(t.tv_sec) * 1e3 + static_cast<double>(t.tv_nsec) / 1e6;
#endif
	}

	// The boot ROM's size (512 KB, 00000000H-0007FFFFH) and the vector table's (SH7604 manual, table 4.3: 4 bytes a
	// vector, vectors 0-127 here). Power-on reset takes PC from vector 0 and SP from vector 1 (table 4.4).
	constexpr size_t ROM_BYTES = 0x80000;
	constexpr uint32_t VECTORS = 128;
	constexpr uint32_t HANDLER_AT = 0x400;
	// An undefined code, the one #122's crash met: the general illegal instruction, vector 4 (4.5.4, p. 75).
	constexpr uint16_t UNDEFINED_CODE = 0x4D3A;
	// In work RAM high, half a megabyte above its base so the walk leaves it within a few frames, and 2 off a
	// multiple of four: the stacking errs (table 4.6, p. 71).
	constexpr uint32_t RESET_SP = 0x06080002;
	// The slave is powered on after these frames, as a program's SSHON would.
	constexpr int SLAVE_ON_FRAME = 2;

	constexpr int DEFAULT_FRAMES = 1000;
	constexpr int BLOCK_FRAMES = 100;
	// The log's bound: with at most 16 heads of about 800 bytes for each kind of alert at each PC, a storm of
	// a few kinds writes tens of KB; 1 MiB leaves an order of magnitude. Before #122 a frame wrote 4.6 MB.
	constexpr uintmax_t LOG_BOUND = 1024 * 1024;
	// The slowest block against the first: where R15 is changes what each exception costs the CPU and so how many
	// a frame holds (1.5 to 2.3 ms a frame over the walk, measured on Windows), and ctest runs on a loaded machine.
	// With the log captured by whoever ran the program, the frame went from 106 ms to 588 ms in 400 frames.
	constexpr double FLAT_FACTOR = 4.0;
	// The walk's control: R15 more than this far below where it started (it wraps past 0), so it crossed work
	// RAM high and the B bus, where the chips are.
	constexpr uint32_t WALKED_BYTES = 0x01000000;

	void putLong(std::vector<uint8_t>& rom, uint32_t at, uint32_t v)
	{
		rom[at] = static_cast<uint8_t>(v >> 24); rom[at + 1] = static_cast<uint8_t>(v >> 16);
		rom[at + 2] = static_cast<uint8_t>(v >> 8); rom[at + 3] = static_cast<uint8_t>(v);
	}

	// Every vector, the reset's PC too, leads to the undefined code.
	std::vector<uint8_t> stormRom()
	{
		std::vector<uint8_t> rom(ROM_BYTES, 0);
		for(uint32_t v = 0; v < VECTORS; v++) putLong(rom, 4 * v, HANDLER_AT);
		putLong(rom, 4, RESET_SP);
		putLong(rom, 12, RESET_SP);   // vector 3: the manual reset's SP
		rom[HANDLER_AT] = static_cast<uint8_t>(UNDEFINED_CODE >> 8);
		rom[HANDLER_AT + 1] = static_cast<uint8_t>(UNDEFINED_CODE);
		return rom;
	}

	int failures = 0;

	void check(bool ok, const std::string& what)
	{
		std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
		if(!ok) failures++;
	}
}

int main(int argc, char** argv)
{
	using namespace saturn::machine;
	if(argc < 2) { std::fprintf(stderr, "usage: %s <log file> [frames]\n", argv[0]); return 2; }
	const std::string logPath = argv[1];
	const int frames = argc > 2 ? std::atoi(argv[2]) : DEFAULT_FRAMES;
	// The alerts go to stderr: into a file, so their bytes can be counted.
	if(!std::freopen(logPath.c_str(), "w", stderr)) { std::printf("FAIL can't write %s\n", logPath.c_str()); return 1; }

	build();
	const std::vector<uint8_t> rom = stormRom();
	applyBios("exception_storm.bin", rom.data(), rom.size());

	std::vector<double> blocks;
	bool bounded = true;
	double blockStart = threadMs();
	for(int f = 0; f < frames && bounded; f++)
	{
		if(f == SLAVE_ON_FRAME) { bus.smpcSlaveOn = true; cpuSlave->turnOn(); }
		runFrame();
		if((f + 1) % BLOCK_FRAMES == 0)
		{
			blocks.push_back((threadMs() - blockStart) / BLOCK_FRAMES);
			std::fflush(stderr);
			const uintmax_t written = std::filesystem::file_size(logPath);
			std::printf("frames %5d-%5d: %9.3f ms/frame, %llu bytes of alerts, master R15=%08X, slave R15=%08X\n",
				f + 1 - BLOCK_FRAMES, f, blocks.back(), static_cast<unsigned long long>(written),
				static_cast<unsigned>(cpu->r[15]), static_cast<unsigned>(cpuSlave->r[15]));
			std::fflush(stdout);
			bounded = written <= LOG_BOUND;
			blockStart = threadMs();
		}
	}
	check(!cpu->halted && !cpuSlave->halted, "control: both SH-2s still run their exception loops");
	if(bounded)
		check(RESET_SP - static_cast<uint32_t>(cpu->r[15]) > WALKED_BYTES && RESET_SP - static_cast<uint32_t>(cpuSlave->r[15]) > WALKED_BYTES,
			"control: both stacks walked down past the chips");
	cpu->warnFlush();
	cpuSlave->warnFlush();
	std::fflush(stderr);

	const uintmax_t written = std::filesystem::file_size(logPath);
	check(written <= LOG_BOUND, "the alerts take " + std::to_string(written) + " bytes, at most " + std::to_string(LOG_BOUND));
	if(bounded)
	{
		std::ifstream log(logPath, std::ios::binary);
		const std::string text((std::istreambuf_iterator<char>(log)), std::istreambuf_iterator<char>());
		check(text.find("with other values, not written") != std::string::npos && text.find("address error: longword write") != std::string::npos,
			"control: the storm's address errors were met, and some counted without their head");
		const double first = blocks.empty() ? 0.0 : blocks.front();
		const double slowest = blocks.empty() ? 0.0 : *std::max_element(blocks.begin(), blocks.end());
		check(first > 0.0, "control: the first block's time was read");
		check(!blocks.empty() && slowest <= first * FLAT_FACTOR, "the slowest block of " + std::to_string(BLOCK_FRAMES) +
			" frames takes " + std::to_string(slowest) + " ms a frame, at most " + std::to_string(FLAT_FACTOR) +
			" times the first one's " + std::to_string(first));
	}
	powerOff();
	std::printf(failures ? "FAILED: %d\n" : "all passed\n", failures);
	return failures ? 1 : 0;
}
