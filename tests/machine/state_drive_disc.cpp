/**
 *    Name:         state_drive_disc.cpp
 *    Description:  The drive's second disc in the save state (#312): a state saved after the CDOFF that put it in
 *                  loads into a machine that hasn't made that CDOFF with the second disc in the drive; one saved
 *                  before it has the first disc there, and the second comes with the next CDOFF and CDON. A run with
 *                  another second disc, or with none, refuses the state. The control of each state is the TOC before
 *                  CDOFF: the first disc's. No Sega code or disc: the BIOS is a loop written here, the discs zeros.
 *    Usage:        test_machine_state_drive_disc DIR
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */
#include "machine/machine.h"
#include "machine/state_io.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace
{
	using namespace saturn;
	using namespace saturn::machine;

	// The boot ROM's size and a loop past its vectors (SH7604 manual, table 4.4; BRA to itself AFFEH, NOP 0009H).
	constexpr size_t ROM_BYTES = 0x80000;
	constexpr uint32_t CODE_AT = 0x100;
	constexpr uint32_t RESET_SP = 0x06100000;
	// SMPC's COMREG and SF, CDON and CDOFF (ST-169-R1 p.7, Tables 2.1-2.3).
	constexpr uint32_t COMREG = 0x2010001F;
	constexpr uint32_t SF = 0x20100063;
	constexpr uint8_t CMD_CDON = 0x08;
	constexpr uint8_t CMD_CDOFF = 0x09;
	// The CD block's data port and CR1, and Get TOC (02h): 204 words.
	constexpr uint32_t CD_DATA_AT = 0x25890000;
	constexpr uint32_t CD_CR1_AT = 0x25890018;
	constexpr uint32_t CD_CR_STEP = 4;
	constexpr uint16_t CMD_GET_TOC = 0x0200;
	constexpr uint32_t TOC_WORDS = 204;
	// cdTick's unit is a data sector at 2x, 150 a second; SMPC commands finish well within the cycles.
	constexpr double SECOND_OF_SECTORS = 150;
	constexpr int SPINUP_SECONDS = 5;
	constexpr uint32_t SETTLE_CYCLES = 3000000;
	// The console's block read its signature 24 to 28 fields after CDON (cd_onoff 0.1.0).
	constexpr int CD_BOOT_FIELDS = 28;
	// The first disc: 64 data sectors of 2048 bytes. The others: audio, 300 and 450 sectors of 2352 bytes. A lead-out
	// is at FAD 150 plus the sectors (Red Book).
	constexpr uint32_t FAD_A_LEADOUT = 150 + 64;
	constexpr uint32_t FAD_B_LEADOUT = 150 + 300;
	constexpr size_t B_SECTORS = 300;
	constexpr size_t C_SECTORS = 450;

	std::string dir;
	int failures = 0;

	void check(bool ok, const std::string& what)
	{
		std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
		if(!ok) failures++;
	}

	void writeFile(const std::string& name, const std::string& bytes)
	{
		std::ofstream f(dir + "/" + name, std::ios::binary);
		f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
	}

	void writeDiscs()
	{
		std::string a(64 * 2048, '\0');
		std::memcpy(a.data(), "SEGA SEGASATURN ", 16);
		writeFile("drive_a.iso", a);
		writeFile("drive_b.bin", std::string(B_SECTORS * 2352, '\0'));
		writeFile("drive_b.cue", "FILE \"drive_b.bin\" BINARY\n  TRACK 01 AUDIO\n    INDEX 01 00:00:00\n");
		writeFile("drive_c.bin", std::string(C_SECTORS * 2352, '\0'));
		writeFile("drive_c.cue", "FILE \"drive_c.bin\" BINARY\n  TRACK 01 AUDIO\n    INDEX 01 00:00:00\n");
	}

	// A console powered on with the first disc, and the second (by name, "" none) waiting for CDOFF.
	void powerOn(const std::string& second)
	{
		build();
		std::vector<uint8_t> rom(ROM_BYTES, 0);
		const uint8_t vectors[8] = { 0, 0, CODE_AT >> 8, CODE_AT & 0xFF, RESET_SP >> 24, (RESET_SP >> 16) & 0xFF, 0, 0 };
		std::memcpy(rom.data(), vectors, sizeof vectors);
		rom[CODE_AT] = 0xAF; rom[CODE_AT + 1] = 0xFE;
		rom[CODE_AT + 3] = 0x09;
		applyBios("state_drive_disc.bin", rom.data(), rom.size());
		reader = loadDiscFromCue(dir + "/drive_a.iso");
		if(!second.empty()) putDriveDisc(dir + "/" + second);
		for(int i = 0; i < SPINUP_SECONDS; i++) bus.cdTick(SECOND_OF_SECTORS);
	}

	void issue(uint8_t code)
	{
		bus.writeByte(SF, 1);
		bus.writeByte(COMREG, code);
		bus.smpcTick(SETTLE_CYCLES);
	}

	void offOn()
	{
		issue(CMD_CDOFF);
		issue(CMD_CDON);
		for(int f = 0; f < CD_BOOT_FIELDS; f++) bus.cdPeriodic();
		for(int i = 0; i < SPINUP_SECONDS; i++) bus.cdTick(SECOND_OF_SECTORS);
	}

	// The lead-out's FAD of the TOC Get TOC gives: entry 101 of 102, its last three bytes.
	uint32_t leadOut()
	{
		bus.writeWord(CD_CR1_AT, CMD_GET_TOC);
		for(uint32_t i = 1; i < 4; i++) bus.writeWord(CD_CR1_AT + CD_CR_STEP * i, 0);
		bus.cdTick(SECOND_OF_SECTORS);
		std::array<uint16_t, TOC_WORDS> toc = {};
		for(uint16_t& w : toc) w = bus.readWord(CD_DATA_AT);
		return (static_cast<uint32_t>(toc[202] & 0xFF) << 16) | toc[203];
	}

	bool secondInDrive() { return driveDisc && bus.cdReader == driveDisc.get() && !bus.cdDriveNext; }
	bool firstInDrive() { return bus.cdReader == reader.get() && driveDisc && bus.cdDriveNext == driveDisc.get(); }

	bool refused(const std::vector<uint8_t>& state)
	{
		try { loadState(state); }
		catch(const StateError& e) { std::printf("  refused: %s\n", e.what()); return true; }
		return false;
	}
}

int main(int argc, char** argv)
{
	if(argc < 2) { std::printf("usage: %s DIR\n", argv[0]); return 2; }
	dir = argv[1];
	writeDiscs();

	powerOn("drive_b.cue");
	const std::vector<uint8_t> before = saveState();
	check(leadOut() == FAD_A_LEADOUT, "the control: before CDOFF, the first disc's TOC");
	offOn();
	const std::vector<uint8_t> after = saveState();
	check(secondInDrive() && leadOut() == FAD_B_LEADOUT, "after CDOFF and CDON, the second disc");

	loadState(before);
	check(firstInDrive() && leadOut() == FAD_A_LEADOUT, "the state before CDOFF into the swapped machine: the first disc back");
	offOn();
	check(secondInDrive() && leadOut() == FAD_B_LEADOUT, "and the next CDOFF and CDON give the second");

	powerOn("drive_b.cue");
	loadState(after);
	check(secondInDrive(), "the state after CDOFF into a machine that hasn't made it: the second disc in the drive");
	check(leadOut() == FAD_B_LEADOUT, "and Get TOC gives its TOC");

	powerOn("drive_b.cue");
	loadState(before);
	check(firstInDrive() && leadOut() == FAD_A_LEADOUT, "the state before CDOFF into a new machine: the first disc");
	offOn();
	check(secondInDrive() && leadOut() == FAD_B_LEADOUT, "and CDOFF and CDON give the second");

	powerOn("drive_c.cue");
	check(refused(after), "another second disc refuses the state");
	check(firstInDrive() && leadOut() == FAD_A_LEADOUT, "and the machine stays as it was");
	powerOn("");
	check(refused(after), "no second disc refuses the state");
	const std::vector<uint8_t> none = saveState();
	powerOn("drive_b.cue");
	check(refused(none), "a second disc refuses a state saved without one");

	powerOff();
	std::printf("state_drive_disc: %d failures\n", failures);
	return failures ? 1 : 0;
}
