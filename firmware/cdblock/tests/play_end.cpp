/*
 * Name:         play_end.cpp
 * Description:  A data play's end with the drive taking its time (#180, #354): a Play from a pause, with the console's
 *               seek or, with `sweep` (the slow tests), the seek's length swept over two sector periods; at every one the Pause reaches the drive and the block reports the
 *               pause at the frame after the range. The image runs on the SH-1 board alone, its drive's own disc.
 *               Also counted: strobes the SH-1 did not answer in time within a command's own bytes, which the drive
 *               drops the command for. And that the checksum and the answer leave their strobes as soon as a command
 *               byte does: late, the drive takes neither when anything else is in the way.
 * Version:      0.1.0
 * Created:      27-12-2026
 * Modified:     27-12-2026
 * Author:       Sebastian Toyos
 */
#include "cdblock.h"

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace
{
	constexpr uint32_t PERIOD = 133333;        // a sector at 2x, in the SH-1's 20 MHz cycles
	constexpr uint64_t SEEK = 2620000;         // the console's seek at distance 0, 131.1 ms (cd_drive_times.h)
	constexpr uint32_t STEP = 1333;
	constexpr uint32_t FROM = 2237, START = 2528, SECTORS = 68;
	constexpr unsigned ST_PAUSE = 1;
	constexpr uint32_t DRIVE_PAUSE = 0x08;
	constexpr uint32_t VECTOR_STROBE = 93;     // ITU3's IMIB3, COMREQ
	constexpr uint64_t FRAME_GAP = 20000;      // instructions; a frame's strobes are 4,000 cycles apart
	constexpr uint64_t CHECK_SPARE = 16;       // instructions the checksum byte and the answer may take past a command's
	constexpr unsigned COMMAND_STROBES = 12;   // the command's bytes and their checksum

	constexpr uint16_t HIRQ_CMOK = 0x0001;
	constexpr unsigned NOTHING = 0xff;       // no command awaiting its answer
	constexpr unsigned SENT = 0xfe;          // the test's own command, not yet answered

	uint64_t seekCycles = SEEK;

	uint64_t seekProvider(void*, const cdblock_seek* seek)
	{
		return seek->located ? seekCycles : 0;
	}

	struct Status
	{
		unsigned status;
		uint32_t fad;
	};

	struct Seen
	{
		bool pause = false;
		unsigned missed = 0;
		bool reading = false;
		unsigned asked = NOTHING;
		size_t words = 0;
		unsigned got = 0;
		Status last{};
	};

	// The instructions from each strobe's interrupt to the byte it starts, the longest at each of a frame's 13
	// transfers, over a second of idle frames. A strobe's interrupt another one cuts into is left out. The drive takes a
	// byte only if it is shifted by the next strobe: 160 us of byte in the 200 us between them.
	void sendDelays(cdblock_board* b, uint64_t (&longest)[14])
	{
		cdblock_log_kinds(b, (1u << CDBLOCK_LOG_INTERRUPT) | (1u << CDBLOCK_LOG_LINK_SENT));
		uint64_t strobe = 0, before = 0;
		unsigned transfer = 0;
		for(int ms = 0; ms < 1000; ms++)
		{
			uint32_t pc = 0;
			cdblock_run_cycles(b, 20000, &pc);
			const size_t n = cdblock_log_count(b);
			for(size_t i = 0; i < n; i++)
			{
				cdblock_log_entry e{};
				cdblock_log_get(b, i, &e);
				if(e.kind == CDBLOCK_LOG_LINK_SENT)
				{
					if(strobe && transfer < 14 && e.instruction - strobe > longest[transfer])
						longest[transfer] = e.instruction - strobe;
					strobe = 0;
					continue;
				}
				strobe = 0;
				if(e.value != VECTOR_STROBE) continue;
				// Frames are far apart beside the strobes of one.
				transfer = e.instruction - before > FRAME_GAP ? 1 : transfer + 1;
				before = strobe = e.instruction;
			}
			cdblock_clear_log(b);
		}
	}

	void send(cdblock_board* b, uint16_t cr1, uint16_t cr2, uint16_t cr3, uint16_t cr4)
	{
		const uint16_t cr[4] = { cr1, cr2, cr3, cr4 };
		cdblock_host_clear_flags(b, static_cast<uint16_t>(~HIRQ_CMOK));
		cdblock_host_command(b, cr);
	}

	// Runs a millisecond and takes what the drive was sent. The report in the response registers, read and so let be
	// written again.
	Status turn(cdblock_board* b, Seen& seen)
	{
		uint32_t pc = 0;
		Status& s = seen.last;
		// The host reads the sectors as they come, as a game does: get then delete one, its words, the end of the
		// transfer. The commands' handling and the transfer's interrupts move against the drive's strobes.
		for(int poll = 0; poll < 40; poll++)
		{
			cdblock_run_cycles(b, 500, &pc);
			if(seen.words)
			{
				uint16_t words[64];
				const size_t part = seen.words < 64 ? seen.words : 64;
				const long got = cdblock_host_transfer(b, part, nullptr, words);
				if(got > 0) seen.got += static_cast<unsigned>(got);
				if(got > 0) seen.words -= static_cast<size_t>(got);
				continue;
			}
			// The answer is there with CMOK.
			if(seen.asked != NOTHING && !(cdblock_host_flags(b) & HIRQ_CMOK)) continue;
			uint16_t cr[4] = {};
			cdblock_host_response(b, cr);
			const uint8_t status = static_cast<uint8_t>(cr[0] >> 8);
			// Periodic reports (0x20) and 00's answers give the status and the frame address.
			if(seen.asked == NOTHING || seen.asked == 0x00) s = { status & 0x0fu, static_cast<uint32_t>((cr[2] & 0xff) << 16 | cr[3]) };
			if(seen.asked == 0x51 && cr[3] != 0 && seen.reading)
			{
				send(b, 0x6300, 0, 0, 1);
				seen.asked = 0x63;
			}
			else if(seen.asked == 0x63)
			{
				seen.words = 1024;
				seen.asked = 0x64;
			}
			else if(seen.asked == 0x64)
			{
				send(b, 0x0600, 0, 0, 0);
				seen.asked = 0x06;
			}
			else if(seen.asked == 0x51 || !seen.reading)
			{
				send(b, 0, 0, 0, 0);
				seen.asked = 0x00;
			}
			else
			{
				send(b, 0x5100, 0, 0, 0);
				seen.asked = 0x51;
			}
		}
		const size_t n = cdblock_log_count(b);
		for(size_t i = 0; i < n; i++)
		{
			cdblock_log_entry e{};
			cdblock_log_get(b, i, &e);
			if(e.kind == CDBLOCK_LOG_DRIVE_COMMAND && e.value == DRIVE_PAUSE) seen.pause = true;
			if(e.kind == CDBLOCK_LOG_LINK_MISSED && e.value <= COMMAND_STROBES) seen.missed++;
		}
		cdblock_clear_log(b);
		return s;
	}

	// `sent`: a command was just written, and the loop waits its answer before it writes another.
	bool untilPause(cdblock_board* b, uint32_t fad, int ms, bool sent = true)
	{
		Seen seen;
		if(sent) seen.asked = SENT;
		for(int i = 0; i < ms; i++)
		{
			const Status s = turn(b, seen);
			if(s.status == ST_PAUSE && s.fad == fad) return true;
		}
		return false;
	}

}

int main(int argc, char** argv)
{
	const bool sweep = argc == 3 && std::string(argv[2]) == "sweep";
	if(argc != 2 && !sweep)
	{
		std::printf("usage: %s cdblock_fw.bin [sweep]\n", argv[0]);
		return 2;
	}
	std::ifstream in(argv[1], std::ios::binary);
	const std::vector<uint8_t> rom((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	cdblock_options options{};
	options.flags = CDBLOCK_CLOCK | CDBLOCK_DEVICE_TIMING;
	cdblock_board* boot = cdblock_create(rom.data(), rom.size(), &options);
	if(!boot || cdblock_drive_select_disc(boot, nullptr) != 0 || cdblock_drive_disc_seek_provider(boot, seekProvider, nullptr) != 0)
	{
		std::printf("FAIL the board: %s\n", cdblock_last_error(boot));
		return 1;
	}
	cdblock_log_kinds(boot, (1u << CDBLOCK_LOG_DRIVE_COMMAND) | (1u << CDBLOCK_LOG_LINK_MISSED));
	if(!untilPause(boot, 150, 8000, false))
	{
		std::printf("FAIL no pause after the boot\n");
		return 1;
	}
	// The disc's check opens the delivery gate (this disc has no header: result 2), then the drive feeds filter 0.
	send(boot, 0xe000, 0, 0, 0);
	untilPause(boot, 1, 500);
	if(!untilPause(boot, 150, 3000))
	{
		std::printf("FAIL no pause after the disc check\n");
		return 1;
	}
	send(boot, 0x3000, 0, 0, 0);
	untilPause(boot, 1, 50);
	send(boot, 0x1180, FROM, 0, 0);
	if(!untilPause(boot, FROM, 3000))
	{
		std::printf("FAIL no pause after the seek\n");
		return 1;
	}

	uint64_t longest[14] = {};
	cdblock_board* idle = cdblock_clone(boot);
	sendDelays(idle, longest);
	cdblock_destroy(idle);
	uint64_t command = 0;
	for(int i = 2; i <= 11; i++) command = longest[i] > command ? longest[i] : command;
	const uint64_t checks = longest[12] > longest[13] ? longest[12] : longest[13];
	const bool slow = !command || !longest[12] || checks > command + CHECK_SPARE;
	std::printf("instructions from the strobe to the byte: a command's %llu, the checksum's %llu, the answer's %llu%s\n",
		static_cast<unsigned long long>(command), static_cast<unsigned long long>(longest[12]),
		static_cast<unsigned long long>(longest[13]), slow ? " FAIL" : "");

	int runs = 0, failed = 0;
	unsigned missed = 0;
	// Without `sweep`, the console's seek alone.
	for(uint32_t more = 0; more < (sweep ? 2 * PERIOD : STEP); more += STEP, runs++)
	{
		cdblock_board* b = cdblock_clone(boot);
		seekCycles = SEEK + more;
		send(b, 0x1080, START, 0x0080, SECTORS);
		Seen seen;
		seen.reading = true;
		seen.asked = SENT;
		bool ended = false;
		Status s{};
		for(int ms = 0; ms < 1500 && !ended; ms++)
		{
			s = turn(b, seen);
			ended = seen.pause && s.status == ST_PAUSE && s.fad == START + SECTORS;
		}
		missed += seen.missed;
		if(!ended)
		{
			failed++;
			std::printf("FAIL seek %llu: Pause %s, status %u at %u\n", static_cast<unsigned long long>(seekCycles),
				seen.pause ? "sent" : "not sent", s.status, s.fad);
		}
		cdblock_destroy(b);
	}
	cdblock_destroy(boot);
	std::printf("%d seek lengths: %d ends missed, %u strobes missed in a command\n", runs, failed, missed);
	return failed || missed || slow ? 1 : 0;
}
