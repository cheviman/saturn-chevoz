/**
 *    Name:         drive_disc.cpp
 *    Description:  The drive's second disc (#299): saturn::SystemBus::cdDriveNext, a CdReader* the program's first
 *                  CDOFF puts in the drive; the CD block CDON releases then finds it. Each scenario on a fresh bus:
 *                  disc A mounted, a second disc B given as cdDriveNext, CDOFF and CDON, and the TOC the block
 *                  answers (Red Book: track 1 at FAD 150, the lead-out after the last sector).
 *    Version:      0.1.0
 *    Created:      21-12-2026
 *    Modified:     21-12-2026
 *    Author:       Sebastian Toyos
 */
#include "system_bus/system_bus.h"
#include "sh2/sh2.h"
#include "cd/cd.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace
{
	// SMPC register addresses (ST-169-R1 p.7)
	constexpr uint32_t COMREG = 0x2010001F;
	constexpr uint32_t SF = 0x20100063;

	// Command codes (ST-169-R1 Tables 2.1-2.3, p.12)
	constexpr uint8_t CMD_CDON = 0x08;
	constexpr uint8_t CMD_CDOFF = 0x09;

	// The CD block's registers on the A-bus: HIRQ and CR1-CR4, four bytes apart; the data port at 0x25890000.
	constexpr uint32_t CD_DATA_AT = 0x25890000;
	constexpr uint32_t CD_CR1_AT = 0x25890018;
	constexpr uint32_t CD_CR_STEP = 4;
	constexpr uint16_t CD_SIGNATURE[] = { 0x0043, 0x4442, 0x4C4F, 0x434B };
	// The console's block read the signature 24 fields after CDON, no later than 28 (cd_onoff 0.1.0).
	constexpr int CD_BOOT_FIELDS_MIN = 24;
	constexpr int CD_BOOT_FIELDS_MAX = 28;

	// Get TOC (02h): the block answers with 204 words, the TOC in 408 bytes.
	constexpr uint16_t CMD_GET_TOC = 0x0200;
	constexpr size_t TOC_WORDS = 204;
	constexpr size_t TOC_BYTES = TOC_WORDS * 2;
	constexpr size_t TOC_LEADOUT = 404;         // the lead-out's entry, after tracks 1-99's and the first and last track's, 4 bytes each

	// The drive's data sectors a second (2x), the unit in which cdTick receives the time; a command runs in a tick.
	constexpr double SECOND_OF_SECTORS = 150;
	constexpr uint32_t SETTLE_CYCLES = 3000000;

	// Disc A, a data disc: 64 sectors of 2048 bytes, CdReader takes 2048-byte sectors, so the first 16 bytes carry
	// the "SEGA SEGASATURN " signature and the rest is 0.
	constexpr size_t DATA_SECTORS = 64;
	constexpr size_t DATA_SECTOR_BYTES = 2048;
	constexpr size_t DATA_DISC_BYTES = DATA_SECTORS * DATA_SECTOR_BYTES;
	constexpr const char DATA_DISC_SIGNATURE[] = "SEGA SEGASATURN ";

	// Disc B, an audio CD: two tracks, the second at 00:02:00, 300 sectors of 2352 bytes of 0.
	constexpr const char CUE_TEXT[] =
		"FILE \"b.bin\" BINARY\n"
		"  TRACK 01 AUDIO\n"
		"    INDEX 01 00:00:00\n"
		"  TRACK 02 AUDIO\n"
		"    INDEX 01 00:02:00\n";
	constexpr size_t AUDIO_SECTORS = 300;
	constexpr size_t AUDIO_SECTOR_BYTES = 2352;
	constexpr size_t AUDIO_DISC_BYTES = AUDIO_SECTORS * AUDIO_SECTOR_BYTES;

	// Red Book: a disc's first sector is FAD 150, 00:02:00; the lead-out follows the last sector.
	constexpr uint32_t FAD_FIRST = 150;
	constexpr uint32_t FAD_A_LEADOUT = FAD_FIRST + DATA_SECTORS;      // 214
	constexpr int STARTUP_SECONDS = 4;
	constexpr uint32_t SECTORS_A_SECOND = 75;                         // a CD's frames a second, at 1x
	constexpr uint32_t FAD_B_TRACK2 = FAD_FIRST + 2 * SECTORS_A_SECOND; // 300, 00:02:00 into the file
	constexpr uint32_t FAD_B_LEADOUT = FAD_FIRST + AUDIO_SECTORS;     // 450

	// The TOC entry's control/ADR byte: control 4 (data) or 0 (audio) in the upper nibble, ADR 1 in the lower.
	constexpr uint8_t TOC_DATA = 0x41;
	constexpr uint8_t TOC_AUDIO = 0x01;
	constexpr uint8_t TOC_EMPTY = 0xFF;

	// Issue a command: set SF, write code to COMREG (ST-169-R1 Figure 2.2, p.14)
	void issue(saturn::SystemBus& bus, uint8_t code)
	{
		bus.writeByte(SF, 1);
		bus.writeByte(COMREG, code);
	}

	// The block's signature in CR1-CR4, or the first CR that is not its byte when it is not there yet.
	std::string signature(saturn::SystemBus& bus)
	{
		for(int i = 0; i < 4; i++)
		{
			const uint16_t v = bus.readWord(CD_CR1_AT + CD_CR_STEP * i);
			if(v != CD_SIGNATURE[i]) return "CR" + std::to_string(i + 1) + " " + std::to_string(v >> 8) + std::to_string(v & 0xFF);
		}
		return "";
	}

	// CDON and the wait for the block: CR1-CR4 read 0 while it comes up (the console, cd_onoff 0.1.0: 24 fields
	// after its first look, which follows CDON by a field or two), and the signature "CDBLOCK" when it is up. 0 is
	// not a failure, it is the block still in its reset: the wait ends when the signature reads, at most
	// CD_BOOT_FIELDS_MAX fields.
	bool bringUp(saturn::SystemBus& bus, std::string& why)
	{
		issue(bus, CMD_CDON);
		bus.smpcTick(SETTLE_CYCLES);
		int up = CD_BOOT_FIELDS_MIN;
		for(int f = 0; f < CD_BOOT_FIELDS_MIN; f++) bus.cdPeriodic();
		while(!signature(bus).empty() && up < CD_BOOT_FIELDS_MAX) { bus.cdPeriodic(); up++; }
		const std::string bad = signature(bus);
		if(!bad.empty()) { why = "no signature after CDON, " + bad + " at field " + std::to_string(up); return false; }
		return true;
	}

	// Get TOC: CR1 02h, CR2-CR4 0, CR4 last (its write makes the command), a tick for the block to answer, then
	// the 204 words of the data port, big-endian.
	std::array<uint8_t, TOC_BYTES> getToc(saturn::SystemBus& bus)
	{
		// The drive reads the disc first: until it holds the TOC, 02 answers WAIT (spec/cdblock/play.md section 5).
		// The console's took 3.12 s (#235).
		for(int i = 0; i < STARTUP_SECONDS; i++) bus.cdTick(SECOND_OF_SECTORS);
		bus.writeWord(CD_CR1_AT, CMD_GET_TOC);
		bus.writeWord(CD_CR1_AT + CD_CR_STEP, 0);
		bus.writeWord(CD_CR1_AT + CD_CR_STEP * 2, 0);
		bus.writeWord(CD_CR1_AT + CD_CR_STEP * 3, 0);
		bus.cdTick(SECOND_OF_SECTORS);
		// The data port is one register: each read takes out the next word (SystemBus::_cdReadDtr).
		std::array<uint8_t, TOC_BYTES> toc = {};
		for(uint32_t i = 0; i < TOC_WORDS; i++)
		{
			const uint16_t v = bus.readWord(CD_DATA_AT);
			toc[2 * i] = v >> 8;
			toc[2 * i + 1] = v & 0xFF;
		}
		return toc;
	}

	// The TOC's FAD in three bytes big-endian, from the byte after the entry's control/ADR.
	uint32_t fad(const std::array<uint8_t, TOC_BYTES>& toc, size_t entry)
	{
		return (static_cast<uint32_t>(toc[entry + 1]) << 16) | (static_cast<uint32_t>(toc[entry + 2]) << 8) | toc[entry + 3];
	}

	std::string hex(const std::array<uint8_t, TOC_BYTES>& toc, size_t from, size_t count)
	{
		std::string s;
		char buf[8];
		for(size_t i = from; i < from + count; i++)
		{
			snprintf(buf, sizeof(buf), "%02X ", toc[i]);
			s += buf;
		}
		return s;
	}

	// The bytes of one TOC entry: control/ADR and the FAD, as found.
	std::string entryHex(const std::array<uint8_t, TOC_BYTES>& toc, size_t entry)
	{
		return hex(toc, entry, 4);
	}

	// One track's entry: the control/ADR byte and the FAD, the FAD 150 sectors in from the start of the disc.
	bool trackOk(const std::array<uint8_t, TOC_BYTES>& toc, size_t track, uint8_t control, uint32_t fadWant, std::string& why)
	{
		const size_t entry = 4 * (track - 1);
		if(toc[entry] != control) { why = "track " + std::to_string(track) + " control/ADR " + entryHex(toc, entry) + ", want " + std::to_string(control) + " ..."; return false; }
		const uint32_t got = fad(toc, entry);
		if(got != fadWant) { why = "track " + std::to_string(track) + " " + entryHex(toc, entry) + ", want " + std::to_string(control) + " FAD " + std::to_string(fadWant); return false; }
		return true;
	}

	// Disc A's TOC: track 1 data at FAD 150, no track 2, the lead-out at 214.
	bool tocA(const std::array<uint8_t, TOC_BYTES>& toc, std::string& why)
	{
		if(!trackOk(toc, 1, TOC_DATA, FAD_FIRST, why)) return false;
		const size_t second = 4;
		if(toc[second] != TOC_EMPTY || toc[second + 1] != TOC_EMPTY || toc[second + 2] != TOC_EMPTY || toc[second + 3] != TOC_EMPTY)
		{
			why = "track 2 " + entryHex(toc, second) + ", want FF FF FF FF";
			return false;
		}
		const uint32_t lead = fad(toc, TOC_LEADOUT);
		if(lead != FAD_A_LEADOUT) { why = "lead-out " + entryHex(toc, TOC_LEADOUT) + ", want FAD " + std::to_string(FAD_A_LEADOUT); return false; }
		return true;
	}

	// Disc B's TOC: track 1 audio at FAD 150, track 2 audio at FAD 300, the lead-out at 450.
	bool tocB(const std::array<uint8_t, TOC_BYTES>& toc, std::string& why)
	{
		if(!trackOk(toc, 1, TOC_AUDIO, FAD_FIRST, why)) return false;
		if(!trackOk(toc, 2, TOC_AUDIO, FAD_B_TRACK2, why)) return false;
		const uint32_t lead = fad(toc, TOC_LEADOUT);
		if(lead != FAD_B_LEADOUT) { why = "lead-out " + entryHex(toc, TOC_LEADOUT) + ", want FAD " + std::to_string(FAD_B_LEADOUT); return false; }
		return true;
	}

	// A disc in the drive: the bus's own, as mountDisc finds it.
	bool mount(saturn::SystemBus& bus, saturn::CdReader& reader, std::string& why)
	{
		if(!bus.mountDisc(&reader)) { why = "the disc would not mount"; return false; }
		return true;
	}

	// CDOFF, the block held, and CDON's wait.
	bool offOn(saturn::SystemBus& bus, std::string& why)
	{
		issue(bus, CMD_CDOFF);
		bus.smpcTick(SETTLE_CYCLES);
		return bringUp(bus, why);
	}

	int failures = 0;

	void report(const char* name, bool ok, const std::string& why)
	{
		if(ok) { std::printf("PASS %s\n", name); return; }
		failures++;
		std::printf("FAIL %s: %s\n", name, why.c_str());
	}
}

int main()
{
	// Disc A: 64 sectors of 2048 bytes, the signature in the first 16 so CdReader takes 2048-byte sectors.
	saturn::CdReader a;
	{
		std::vector<uint8_t> bytes(DATA_DISC_BYTES, 0);
		for(size_t i = 0; i < sizeof(DATA_DISC_SIGNATURE) - 1; i++) bytes[i] = static_cast<uint8_t>(DATA_DISC_SIGNATURE[i]);
		if(!a.loadImage(bytes.data(), bytes.size(), "a.iso"))
		{
			std::printf("drive_disc: the data disc would not load\n");
			return 1;
		}
	}

	// Disc B: a cue of two audio tracks over 300 sectors of 2352 bytes of 0, the second at 00:02:00.
	saturn::CdReader b;
	{
		const std::vector<uint8_t> bin(AUDIO_DISC_BYTES, 0);
		saturn::CdBinMap map;
		map["b.bin"] = std::make_shared<const std::vector<uint8_t>>(bin);
		if(!b.loadCue(CUE_TEXT, map))
		{
			std::printf("drive_disc: the audio disc would not load\n");
			return 1;
		}
	}

	// 1. The control: no second disc, the drive keeps the disc it holds.
	{
		auto bus = std::make_unique<saturn::SystemBus>();
		saturn::Sh2 master(*bus, "master");
		bus->cpuMaster = &master;
		std::string why;
		if(!mount(*bus, a, why)) { report("the control: no second disc", false, why); }
		else if(!offOn(*bus, why)) { report("the control: no second disc", false, why); }
		else
		{
			const std::array<uint8_t, TOC_BYTES> toc = getToc(*bus);
			const bool ok = tocA(toc, why);
			report("the control: no second disc", ok, "the TOC is not disc A's: " + why);
		}
	}

	// 2. The second disc after CDOFF and CDON: the first CDOFF puts it in the drive, CDON's block finds it.
	{
		auto bus = std::make_unique<saturn::SystemBus>();
		saturn::Sh2 master(*bus, "master");
		bus->cpuMaster = &master;
		std::string why;
		if(!mount(*bus, a, why)) { report("the second disc after CDOFF and CDON", false, why); }
		else
		{
			bus->cdDriveNext = &b;
			if(!offOn(*bus, why)) { report("the second disc after CDOFF and CDON", false, why); }
			else
			{
				const std::array<uint8_t, TOC_BYTES> toc = getToc(*bus);
				bool ok = bus->cdDriveNext == nullptr;
				if(!ok) why = "cdDriveNext is not null after CDOFF";
				else if(!tocB(toc, why)) { ok = false; why = "the TOC is not disc B's: " + why; }
				report("the second disc after CDOFF and CDON", ok, why);
			}
		}
	}

	// 3. Before CDOFF the first disc: the disc changes only at CDOFF, the drive keeps spinning up.
	{
		auto bus = std::make_unique<saturn::SystemBus>();
		saturn::Sh2 master(*bus, "master");
		bus->cpuMaster = &master;
		std::string why;
		if(!mount(*bus, a, why)) { report("before CDOFF the first disc", false, why); }
		else
		{
			bus->cdDriveNext = &b;
			// The drive is spinning up after mountDisc; four seconds of sectors let it settle.
			for(int i = 0; i < 4; i++) bus->cdTick(SECOND_OF_SECTORS);
			const std::array<uint8_t, TOC_BYTES> toc = getToc(*bus);
			bool ok = bus->cdDriveNext == &b;
			if(!ok) why = "cdDriveNext is not the second disc before CDOFF";
			else if(!tocA(toc, why)) { ok = false; why = "the TOC is not disc A's: " + why; }
			report("before CDOFF the first disc", ok, why);
		}
	}

	// 4. A second CDOFF keeps the second disc: the swap is once, a later CDOFF keeps what the drive holds.
	{
		auto bus = std::make_unique<saturn::SystemBus>();
		saturn::Sh2 master(*bus, "master");
		bus->cpuMaster = &master;
		std::string why;
		if(!mount(*bus, a, why)) { report("a second CDOFF keeps the second disc", false, why); }
		else
		{
			bus->cdDriveNext = &b;
			if(!offOn(*bus, why)) { report("a second CDOFF keeps the second disc", false, why); }
			else if(!offOn(*bus, why)) { report("a second CDOFF keeps the second disc", false, why); }
			else
			{
				const std::array<uint8_t, TOC_BYTES> toc = getToc(*bus);
				const bool ok = tocB(toc, why);
				report("a second CDOFF keeps the second disc", ok, "the TOC is not disc B's: " + why);
			}
		}
	}

	std::printf("drive_disc: %d failures\n", failures);
	return failures ? 1 : 0;
}
