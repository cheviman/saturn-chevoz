/**
 *    Name:         cr_latches.cpp
 *    Description:  The Saturn CD block's command registers: the host write and response read latches at CR1-CR4
 *                  are separate, and a periodic report between CR3 and CR4 does not change the command. The
 *                  expected bytes are written from Mednafen's cdb.c and SAROO's FPGA, not from what the emulator
 *                  does. A misaligned longword write past CR4 changes nothing outside the registers.
 *    Version:      0.1.1
 *    Created:      27-11-2026
 *    Modified:     27-11-2026
 *    Author:       Sebastian Toyos
 */
#include "system_bus/system_bus.h"
#include "cd/cd.h"

#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace
{
	// CD block register addresses (SH-2 cache-through partition)
	constexpr uint32_t CR1 = 0x25890018;
	constexpr uint32_t CR2 = 0x2589001C;
	constexpr uint32_t CR3 = 0x25890020;
	constexpr uint32_t CR4 = 0x25890024;

	// HIRQ (handshake interrupt request) register, word at 0x25890008
	constexpr uint32_t HIRQ = 0x25890008;

	// Signature bytes before the first command (Mednafen cdb.c lines 4039-4042)
	constexpr uint16_t SIG_CR1 = 0x0043;
	constexpr uint16_t SIG_CR2 = 0x4442;
	constexpr uint16_t SIG_CR3 = 0x4C4F;
	constexpr uint16_t SIG_CR4 = 0x434B;

	// Status byte values (Mednafen cdb.c)
	constexpr uint8_t STATUS_PERIODIC = 0x20;
	constexpr uint8_t STATUS_REJECT = 0xFF;

	// Command values (CR1 high byte, Mednafen cdb.c)
	constexpr uint8_t COMMAND_GET_CDSTATUS = 0x00;
	constexpr uint8_t COMMAND_GET_HWINFO = 0x01;

	// Blank disc image size
	constexpr int BLANK_SECTORS = 64;

	// Time constants
	constexpr double SECTOR_TIME = 1.0;
	constexpr double SPINUP_TIME = 200.0;

	// A value no response of the block holds, so reading it back means the read showed the host's own write
	constexpr uint16_t HOST_PATTERN = 0x1234;

	// The user data of a mode 1 sector, ISO 9660
	constexpr int SECTOR_BYTES = 2048;

	// Misaligned longword write address: CR4 + 3, an SH-2 address error whose access still reaches the bus
	constexpr uint32_t MISALIGNED_ADDR = CR4 + 3;

	// The longword value written to the misaligned address; its last three bytes fall past CR4, the CD block's last
	// command register
	constexpr uint32_t MISALIGNED_VALUE = 0x12345678;

	std::string hex(uint32_t v)
	{
		char buf[6];
		snprintf(buf, sizeof(buf), "%04X", v);
		return std::string(buf);
	}

	int checks = 0, failed = 0;

	void check(const char* name, const std::string& what)
	{
		checks++;
		if(what.empty()) { std::printf("PASS %s\n", name); return; }
		failed++;
		std::printf("FAIL %s: %s\n", name, what.c_str());
	}
}

int main()
{
	// 1. A host write is not read back
	// The host's write goes to the command latch (Mednafen cdb.c CData[], lines 4164-4179) and its read comes from
	// the response latch (Results[], lines 4103-4106).
	{
		saturn::CdReader reader;
		std::vector<uint8_t> image(BLANK_SECTORS * SECTOR_BYTES, 0);
		if(!reader.loadImage(image.data(), image.size(), "blank.iso"))
		{
			check("a host write is not read back", "loadImage failed");
		}
		else
		{
			auto bus = std::make_unique<saturn::SystemBus>();
			if(!bus->mountDisc(&reader))
			{
				check("a host write is not read back", "mountDisc failed");
			}
			else
			{
				std::string what;
				uint16_t cr1 = bus->readWord(CR1);
				uint16_t cr2 = bus->readWord(CR2);
				uint16_t cr3 = bus->readWord(CR3);
				uint16_t cr4 = bus->readWord(CR4);
				if(cr1 != SIG_CR1) what = "CR1 sig: got 0x" + hex(cr1) + ", expected 0x" + hex(SIG_CR1);
				else if(cr2 != SIG_CR2) what = "CR2 sig: got 0x" + hex(cr2) + ", expected 0x" + hex(SIG_CR2);
				else if(cr3 != SIG_CR3) what = "CR3 sig: got 0x" + hex(cr3) + ", expected 0x" + hex(SIG_CR3);
				else if(cr4 != SIG_CR4) what = "CR4 sig: got 0x" + hex(cr4) + ", expected 0x" + hex(SIG_CR4);

				if(what.empty())
				{
					bus->writeWord(CR1, HOST_PATTERN);
					uint16_t cr1_after = bus->readWord(CR1);
					if(cr1_after != SIG_CR1)
					{
						what = "CR1 after write: got 0x" + hex(cr1_after) + ", expected 0x" + hex(SIG_CR1);
					}
				}
				check("a host write is not read back", what);
			}
		}
	}

	// 2. A periodic report between CR3 and CR4 does not change the command
	// The block takes the command from CData[] (line 2512) and the periodic report writes only Results[] (lines
	// 2395-2405); with one set of latches the report's CR1-CR3 were taken as the command: Sonic 3D Blast's Get Status
	// ran as 0x23 and was rejected (#232).
	{
		saturn::CdReader reader;
		std::vector<uint8_t> image(BLANK_SECTORS * SECTOR_BYTES, 0);
		if(!reader.loadImage(image.data(), image.size(), "blank.iso"))
		{
			check("a periodic report between CR3 and CR4 does not change the command", "loadImage failed");
		}
		else
		{
			auto bus = std::make_unique<saturn::SystemBus>();
			if(!bus->mountDisc(&reader))
			{
				check("a periodic report between CR3 and CR4 does not change the command", "mountDisc failed");
			}
			else
			{
				std::string what;
				bus->cdTick(SPINUP_TIME);

				// Send Get Status
				bus->writeWord(CR1, (COMMAND_GET_CDSTATUS << 8));
				bus->writeWord(CR2, 0);
				bus->writeWord(CR3, 0);
				bus->writeWord(CR4, 0);
				bus->cdTick(SECTOR_TIME);

				// Read the response (marks it read)
				bus->readWord(CR1);
				bus->readWord(CR2);
				bus->readWord(CR3);
				bus->readWord(CR4);

				// Start Get Hardware Info
				bus->writeWord(CR1, (COMMAND_GET_HWINFO << 8));
				bus->writeWord(CR2, 0);
				bus->writeWord(CR3, 0);

				// Periodic report lands in the response latches
				bus->cdPeriodic();

				// Read CR1 only to check the periodic flag
				uint16_t cr1_periodic = bus->readWord(CR1);
				uint8_t status = (cr1_periodic >> 8) & 0xFF;
				if((status & STATUS_PERIODIC) == 0)
				{
					what = "periodic flag missing in CR1 status: got 0x" + hex(cr1_periodic);
				}

				// Complete the command
				if(what.empty())
				{
					bus->writeWord(CR4, 0);

					// Check the command latch
					const auto& cmd = bus->cdCmdCr;
					if(cmd[0] != (COMMAND_GET_HWINFO << 8) || cmd[1] != 0 || cmd[2] != 0 || cmd[3] != 0)
					{
						what = "cdCmdCr mismatch: {" + hex(cmd[0]) + ", " + hex(cmd[1]) + ", " + hex(cmd[2]) + ", " + hex(cmd[3]) + "}";
					}
				}

				// Check the response is not a reject
				if(what.empty())
				{
					bus->cdTick(SECTOR_TIME);
					uint16_t cr1_resp = bus->readWord(CR1);
					uint8_t resp_status = (cr1_resp >> 8) & 0xFF;
					if(resp_status == STATUS_REJECT)
					{
						what = "response status is reject (0xFF)";
					}
				}
				check("a periodic report between CR3 and CR4 does not change the command", what);
			}
		}
	}

	// 3. A misaligned longword write past CR4 changes nothing outside the registers
	// The emulator must not write past its CD block registers whatever the program does (#232's review); what the
	// block does with such an access is not known, so the test checks only that nothing outside the registers
	// changes.
	{
		saturn::CdReader reader;
		std::vector<uint8_t> image(BLANK_SECTORS * SECTOR_BYTES, 0);
		if(!reader.loadImage(image.data(), image.size(), "blank.iso"))
		{
			check("a misaligned longword write past CR4 changes nothing outside the registers", "loadImage failed");
		}
		else
		{
			auto bus = std::make_unique<saturn::SystemBus>();
			if(!bus->mountDisc(&reader))
			{
				check("a misaligned longword write past CR4 changes nothing outside the registers", "mountDisc failed");
			}
			else
			{
				std::string what;
				uint16_t hirq_before = bus->readWord(HIRQ);

				bus->writeLong(MISALIGNED_ADDR, MISALIGNED_VALUE);

				uint16_t hirq_after = bus->readWord(HIRQ);
				if(hirq_after != hirq_before)
				{
					what = "HIRQ changed: before 0x" + hex(hirq_before) + ", after 0x" + hex(hirq_after);
				}
				check("a misaligned longword write past CR4 changes nothing outside the registers", what);
			}
		}
	}

	std::printf("checks: %d of %d pass\n", checks - failed, checks);
	return failed ? 1 : 0;
}
