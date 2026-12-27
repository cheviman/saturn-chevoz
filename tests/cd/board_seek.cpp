/**
 *    Name:         board_seek.cpp
 *    Description:  The SH-1 board's drive takes the console's times (#354): from a Play to the first sector by the
 *                  distance, forward and back and reading on, and from Auth Device to EFLS. Measured as the host sees
 *                  it, on the board with our firmware, and the ring check's seek at the drive link (--ring, no
 *                  firmware needed). What is expected is the console's (cd_drive_times.h), never the
 *                  board's own output. Its control is the ODE, whose seek is one step and whose check has no wait:
 *                  the times come out far under.
 *    Version:      0.1.0
 *    Created:      27-12-2026
 *    Modified:     27-12-2026
 *    Author:       Sebastian Toyos
 */
#include "system_bus/system_bus.h"
#include "sh2/sh2.h"
#include "cd/cd.h"
#include "cd/cd_drive_times.h"
#include "cd/cd_board.h"
#include "cdblock.h"

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

namespace
{
	constexpr uint32_t HIRQ = 0x25890008;            // a 0 written clears a bit
	constexpr uint32_t CR[4] = { 0x25890018, 0x2589001C, 0x25890020, 0x25890024 };
	constexpr uint16_t HIRQ_CMOK = 0x0001, HIRQ_CSCT = 0x0004, HIRQ_PEND = 0x0010, HIRQ_EFLS = 0x0200;
	constexpr uint16_t ST_PAUSE = 0x01;
	constexpr uint16_t AUTH_SATURN = 4;
	constexpr uint32_t SEGMENTS_A_SECOND = 60 * 263;
	constexpr double STEP_MS = 1000.0 / 150.0;       // a sector at 2x, the high-level block's drive step

	constexpr size_t DISC_SECTORS = 64;              // the image's bytes
	constexpr size_t SECTOR_BYTES = 2048;
	constexpr uint32_t TRACK_LAST_LBA = 299999;      // the track the far seeks need; past the bytes, zeros
	constexpr uint32_t BASE = 1000;                  // the FAD the distances are taken from
	constexpr char DISC_SIGNATURE[] = "SEGA SEGASATURN ";

	int failures = 0;

	void within(const std::string& name, const char* what, double got, double low, double high)
	{
		const bool ok = got >= low && got <= high;
		if(!ok) failures++;
		std::printf("%s %s: %s %.1f (want %.1f to %.1f)\n", ok ? "PASS" : "FAIL", name.c_str(), what, got, low, high);
		std::fflush(stdout);
	}

	struct Drive
	{
		std::unique_ptr<saturn::SystemBus> bus = std::make_unique<saturn::SystemBus>();

		// Runs the board until `done`, at most `ms`. The ms it took, or -1.
		template<class F> double until(F done, double ms)
		{
			const int64_t segment = this->bus->clockHz() / SEGMENTS_A_SECOND;
			const double step = 1000.0 / SEGMENTS_A_SECOND;
			for(double t = 0; t < ms; t += step)
			{
				if(done()) return t;
				this->bus->cdBoardRun(segment);
			}
			return -1;
		}
		bool flag(uint16_t bit) { return (this->bus->readWord(HIRQ) & bit) != 0; }
		void clear(uint16_t bits) { this->bus->writeWord(HIRQ, static_cast<uint16_t>(~bits)); }
		void send(uint16_t cr1, uint16_t cr2, uint16_t cr3, uint16_t cr4)
		{
			const uint16_t cr[4] = { cr1, cr2, cr3, cr4 };
			this->clear(HIRQ_CMOK);
			for(int i = 0; i < 4; i++) this->bus->writeWord(CR[i], cr[i]);
		}
		bool command(uint16_t cr1, uint16_t cr2, uint16_t cr3, uint16_t cr4, uint16_t (&out)[4])
		{
			this->send(cr1, cr2, cr3, cr4);
			const bool ok = this->until([this] { return this->flag(HIRQ_CMOK); }, 100) >= 0;
			for(int i = 0; i < 4; i++) out[i] = this->bus->readWord(CR[i]);
			return ok;
		}
		bool command(uint16_t cr1, uint16_t cr2, uint16_t cr3, uint16_t cr4)
		{
			uint16_t out[4];
			return this->command(cr1, cr2, cr3, cr4, out);
		}
		bool paused()
		{
			uint16_t out[4];
			return this->command(0, 0, 0, 0, out) && ((out[0] >> 8) & 0x0F) == ST_PAUSE;
		}
		bool settle(double ms) { return this->until([this] { return this->paused(); }, ms) >= 0; }
		// The pickup to `fad`, paused (Seek Disc, 11H).
		bool seek(uint32_t fad)
		{
			if(!this->command(static_cast<uint16_t>(0x1180 | (fad >> 16)), static_cast<uint16_t>(fad), 0, 0)) return false;
			this->until([] { return false; }, 100);   // the drive takes the command before the first status
			return this->settle(2000);
		}
		void play(uint32_t fad, uint32_t count)
		{
			this->send(static_cast<uint16_t>(0x1080 | (fad >> 16)), static_cast<uint16_t>(fad),
				static_cast<uint16_t>(0x0080 | (count >> 16)), static_cast<uint16_t>(count));
		}
		void empty() { this->command(0x4800, 0, 0, 0); this->until([] { return false; }, 5); }
		uint32_t held()
		{
			uint16_t out[4];
			return this->command(0x5100, 0, 0, 0, out) ? out[3] : 0;
		}
		// Filter 0 takes only the FADs from `fad` on (40H, and 44H's FAD range mode).
		void takeFrom(uint32_t fad)
		{
			this->command(static_cast<uint16_t>(0x4000 | (fad >> 16)), static_cast<uint16_t>(fad), 0, 0x1000);
			this->command(0x4440, 0, 0, 0);
		}

		// ms from a Play of one sector at `to` with the pickup at `from` to CSCT.
		double firstSector(uint32_t from, uint32_t to)
		{
			if(!this->seek(from)) return -2;
			this->empty();
			this->clear(HIRQ_CSCT | HIRQ_PEND);
			this->play(to, 1);
			const double ms = this->until([this] { return this->flag(HIRQ_CSCT); }, 3000);
			this->until([this] { return this->flag(HIRQ_PEND); }, 1000);
			this->settle(1000);
			return ms;
		}
	};

	bool boot(Drive& d, saturn::CdReader& reader, const std::vector<uint8_t>& firmware, bool ode)
	{
		std::string error;
		d.bus->cdDriveOde = ode;
		if(!d.bus->useCdBoard(firmware, error)) { std::printf("useCdBoard: %s\n", error.c_str()); return false; }
		if(!d.bus->mountDisc(&reader)) return false;
		d.until([] { return false; }, 1000);
		return d.settle(8000);
	}

	// Auth Device (E0H) to EFLS, ms; -1 when it did not come. The disc's result (E1H) in `result`.
	double authenticate(Drive& d, uint16_t& result)
	{
		d.clear(HIRQ_EFLS);
		d.send(0xE000, 0, 0, 0);
		const double ms = d.until([&d] { return d.flag(HIRQ_EFLS); }, 8000);
		uint16_t out[4];
		result = d.command(0xE100, 0, 0, 0, out) ? out[1] : 0xFFFF;
		return ms;
	}

	// The ring check's seek (drive command 02H), with the SH-1's side of the drive link done from here, as the
	// library's own tests do it (tests/emulator/drive.cpp's Peer), so it needs no firmware but a loop: SCI0 clocked and
	// synchronous, ITU3 capturing COMREQ, and each strobe answered with the packet's next byte. The ms from the link
	// frame that carries the command to the first ring report (status B6H); -1 past `limitMs`.
	double ringSeek(cdblock_board* board, double limitMs)
	{
		cdblock_bus_write(board, 0x05fffec0, 1, 0x80);
		cdblock_bus_write(board, 0x05fffec1, 1, 99);
		cdblock_bus_write(board, 0x05fffec2, 1, 0x70);
		cdblock_bus_write(board, 0x05ffff23, 1, 0x50);
		// 02H, a frame address past the lead-out, double speed, and the inverted sum of the eleven bytes.
		uint8_t packet[13] = { 0x02, 0x04, 0x93, 0xE0, 0, 0, 0, 0, 0, 0, 2, 0, 0 };
		for(int i = 0; i < 11; i++) packet[11] = static_cast<uint8_t>(packet[11] + packet[i]);
		packet[11] = static_cast<uint8_t>(~packet[11]);

		const double cyclesAMs = saturn::CD_BOARD_SH1_HZ / 1000.0;
		const uint64_t start = cdblock_clock_cycles(board);
		uint64_t sent = 0;
		int strobe = 0, frame = 0;
		while((cdblock_clock_cycles(board) - start) / cyclesAMs < limitMs)
		{
			const uint64_t next = cdblock_clock_next(board);
			if(!next || cdblock_clock_advance(board, next) != 0) return -1;
			uint8_t flags = 0, data = 0;
			uint32_t status = 0;
			cdblock_peek(board, 0x05ffff25, &flags, 1);
			if(!(flags & 2)) continue;
			cdblock_peek(board, 0x05fffec5, &data, 1);
			// The report's first byte arrives with the second strobe.
			if(strobe == 1 && data == 0xB6 && sent) return (cdblock_clock_cycles(board) - sent) / cyclesAMs;
			cdblock_bus_read(board, 0x05ffff25, 1, &status);
			cdblock_bus_write(board, 0x05ffff25, 1, 0xfd);
			cdblock_bus_write(board, 0x05fffec3, 1, frame == 0 ? packet[strobe] : (strobe == 11 ? 0xFF : 0));
			cdblock_bus_read(board, 0x05fffec4, 1, &status);
			cdblock_bus_write(board, 0x05fffec4, 1, 0);
			if(++strobe == 13)
			{
				strobe = 0;
				if(frame++ == 0) sent = cdblock_clock_cycles(board);
			}
		}
		return -1;
	}

	// The console's Auth Device to EFLS is 268 to 283 fields (cd_auth) at 59.94 Hz; the drive's ring seek takes the
	// block's wait of it (cd_drive_times.h) and the rest is the reads around it.
	void ringCheck(bool ode)
	{
		// The reset vector 400H, SP in the RAM, and BRA to itself there.
		std::vector<uint8_t> loop(0x10000, 0);
		loop[2] = 0x04;
		loop[4] = 0x0F; loop[6] = 0x10;
		loop[0x400] = 0xAF; loop[0x401] = 0xFE; loop[0x403] = 0x09;
		std::string error;
		const auto board = saturn::CdBoard::create(loop, error);
		if(!board) { std::printf("CdBoard: %s\n", error.c_str()); failures++; return; }
		board->driveOde = &ode;
		const double ms = ringSeek(board->board(), 8000);
		within("ring", "the ring seek, ms:", ms, saturn::CD_AUTH_WAIT_CONSOLE_MS - STEP_MS,
			saturn::CD_AUTH_WAIT_CONSOLE_MS + 2 * STEP_MS);
	}

	// The console's figure at `distance`, ms, and one drive step of the high-level block on each side of the step
	// that block counts it in (_cdSeekConsoleSteps: the first sector one step after the count).
	void atDistance(Drive& d, uint32_t distance, bool back)
	{
		const uint32_t from = back ? BASE + distance : BASE, to = back ? BASE : BASE + distance;
		const double console = saturn::cdSeekConsoleUs(distance) / 1000.0;
		within(std::string(back ? "back " : "forward ") + std::to_string(distance), "first sector, ms:",
			d.firstSector(from, to), console - STEP_MS, console + 2 * STEP_MS);
	}
}

int main(int argc, char** argv)
{
	if(argc < 2) { std::printf("usage: test_cd_board_seek <cdblock_fw.bin> [--ode] | --ring [--ode]\n"); return 2; }
	if(std::string(argv[1]) == "--ring")
	{
		ringCheck(argc > 2 && std::string(argv[2]) == "--ode");
		std::printf("board ring: %d failures\n", failures);
		return failures ? 1 : 0;
	}
	const bool ode = argc > 2 && std::string(argv[2]) == "--ode";
	std::ifstream file(argv[1], std::ios::binary);
	const std::vector<uint8_t> firmware{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};

	saturn::CdReader reader;
	std::vector<uint8_t> bytes(DISC_SECTORS * SECTOR_BYTES, 0);
	for(size_t i = 0; i + 1 < sizeof(DISC_SIGNATURE); i++) bytes[i] = static_cast<uint8_t>(DISC_SIGNATURE[i]);
	if(!reader.loadImage(bytes.data(), bytes.size(), "board_seek.iso")) { std::printf("the disc would not load\n"); return 1; }
	reader.tracks[0].lbaEnd = TRACK_LAST_LBA;

	Drive d;
	if(!boot(d, reader, firmware, ode)) { std::printf("FAIL the board did not come to a pause\n"); return 1; }

	// The disc is read only once it is authenticated. //? The time to EFLS is printed, not checked: our firmware reads
	// no ring (no drive command 02H), so the drive has nothing to take the console's time on (ringCheck does).
	uint16_t result = 0;
	std::printf("auth: Auth Device to EFLS, ms: %.1f\n", authenticate(d, result));
	within("auth", "the disc's result:", result, AUTH_SATURN, AUTH_SATURN);
	d.settle(2000);
	d.command(0x3000, 0, 0, 0);   // the drive into filter 0

	for(uint32_t i = 0; i < saturn::CD_SEEK_CONSOLE_POINTS; i++)
	{
		const uint32_t distance = saturn::CD_SEEK_CONSOLE_SECTORS[i];
		atDistance(d, distance, false);
		if(distance) atDistance(d, distance, true);
	}

	// While it reads, 16 sectors ahead of the pickup are reached by reading on: 114.1 ms on the console (cd_play),
	// under the 136 ms of a seek that short. The filter takes the sectors from the target on only.
	d.seek(BASE);
	d.empty();
	d.play(BASE, 600);
	d.until([&d] { return d.flag(HIRQ_CMOK); }, 100);
	d.until([&d] { return d.held() >= 30; }, 3000);
	uint32_t pickup = 0;
	d.bus->cdBoard->driveFrame(pickup);
	const uint32_t target = pickup + 32;
	d.takeFrom(target);
	d.empty();
	d.clear(HIRQ_CSCT);
	d.until([&d, &pickup, target] { d.bus->cdBoard->driveFrame(pickup); return pickup + 16 >= target; }, 1000);
	within("read on", "sectors ahead at the Play:", target - pickup, 16, 16);
	const uint64_t sent = cdblock_clock_cycles(d.bus->cdBoard->board());
	d.play(target, 100);
	d.until([&d] { return d.flag(HIRQ_CMOK); }, 100);
	const bool came = d.until([&d] { return d.held() >= 1; }, 2000) >= 0;
	const uint64_t took = cdblock_clock_cycles(d.bus->cdBoard->board()) - sent;
	const double on = came ? took * 1000.0 / saturn::CD_BOARD_SH1_HZ : -1;
	within("read on", "16 sectors ahead, ms:", on, 114.1 - 2 * STEP_MS, 114.1 + 2 * STEP_MS);

	std::printf("board seek: %d failures\n", failures);
	return failures ? 1 : 0;
}
