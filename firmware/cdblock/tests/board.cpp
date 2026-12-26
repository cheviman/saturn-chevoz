/**
 *    Name:         board.cpp
 *    Description:  Our CD block firmware's image (#180) on the SH-1 board in the native (#179): the host reads the
 *                  signature, the drive's startup ends paused on track 1 and commands are answered. The expected words
 *                  are spec/cdblock's (interface.md, drive.md).
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */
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
	constexpr uint32_t IMAGE_SECTORS = 64;
	constexpr uint32_t SEGMENTS_A_SECOND = 60 * 263;
	// A command is answered within microseconds; the drive's startup takes its TOC reports and a seek.
	constexpr double COMMAND_WAIT = 0.01, BOOT_WAIT = 1.0, DRIVE_WAIT = 3.0;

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

		void run(double seconds)
		{
			const int64_t segment = bus->clockHz() / SEGMENTS_A_SECOND;
			for(double t = 0; t < seconds; t += 1.0 / SEGMENTS_A_SECOND) bus->cdBoardRun(segment);
		}

		bool until(uint16_t flags, double seconds)
		{
			const int64_t segment = bus->clockHz() / SEGMENTS_A_SECOND;
			for(double t = 0; t < seconds && (bus->readWord(HIRQ) & flags) != flags; t += 1.0 / SEGMENTS_A_SECOND)
				bus->cdBoardRun(segment);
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

	};
}

int main(int argc, char** argv)
{
	if(argc < 2) { std::printf("usage: test_cdfw_board <cdblock_fw.bin>\n"); return 2; }
	std::ifstream file(argv[1], std::ios::binary);
	const std::vector<uint8_t> firmware((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
	const std::vector<uint8_t> image(IMAGE_SECTORS * 2048, 0x5a);
	Host h;
	std::string error;
	if(firmware.empty() || !h.reader.loadImage(image.data(), image.size(), "board.iso")
	   || !h.bus->useCdBoard(firmware, error) || !h.bus->mountDisc(&h.reader))
	{
		std::printf("FAIL the board, the image or the firmware: %s\n", error.c_str());
		return 1;
	}

	// The signature, with its flags (interface.md section 5).
	check(h.until(0x0be1, BOOT_WAIT), "HIRQ 0BE1");
	h.run(0.0001);
	h.expect("the signature", h.answer(), { 0x0043, 0x4442, 0x4c4f, 0x434b });

	// Reading CR4 lets the periodic report replace it: paused on track 1 once the TOC is read and the start sought.
	const Words paused = { 0x2100, 0x4101, 0x0100, 0x0096 };
	Words w = {};
	for(double t = 0; t < DRIVE_WAIT && w != paused; t += 0.01) { h.run(0.01); w = h.answer(); }
	h.expect("the periodic report, paused", w, paused);
	h.bus->writeWord(HIRQ, static_cast<uint16_t>(~0x0400));
	check(h.until(0x0400, 0.05), "SCDQ at the next report");

	h.expect("00", h.command({ 0x0000, 0, 0, 0 }), { 0x0100, 0x4101, 0x0100, 0x0096 });
	// 01: no card, version 1; the drive information is the lead-in reports' byte 7, 0 with the board's drive.
	h.expect("01", h.command({ 0x0100, 0, 0, 0 }), { 0x0100, 0x0001, 0x0000, 0x0000 });
	h.expect("07 rejected", h.command({ 0x0700, 0, 0, 0 }), { 0xff00, 0x4101, 0x0100, 0x0096 });

	h.expect("ff", h.command({ 0xff00, 0, 0x1234, 0x5678 }), { 0x1234, 0x5678, 0x1234, 0x5678 });
	check(h.bus->cdBoard && h.bus->cdBoard->failure().empty(), "the board has not failed: "
	      + (h.bus->cdBoard ? h.bus->cdBoard->failure() : std::string("none")));

	std::printf("%s: %d failures\n", failures ? "FAIL" : "PASS", failures);
	return failures ? 1 : 0;
}
