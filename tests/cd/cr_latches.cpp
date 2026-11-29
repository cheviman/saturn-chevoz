/**
 *    Name:         cr_latches.cpp
 *    Description:  The Saturn CD block's command registers: the host write and response read latches at CR1-CR4
 *                  are separate, and a periodic report between CR3 and CR4 does not change the command. The
 *                  expected bytes are written from Mednafen's cdb.c and SAROO's FPGA, not from what the emulator
 *                  does. A misaligned longword write past CR4 changes nothing outside the registers. And the rows of
 *                  sdk/tests/cr_latches, the disc that asks the console's own CD block (#234), each against the
 *                  console's answer once it is known. Built with -DCR_LATCHES_CONTROL=1 against the core before
 *                  1fd8da5 (CMakeLists.txt, SATURN_EMU_CORE_BEFORE_1FD8DA5) it is the control: it must fail where
 *                  one set of latches differs from two, and give what that core gave the disc.
 *    Version:      0.2.1
 *    Created:      27-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */
#include "system_bus/system_bus.h"
#include "cd/cd.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#ifndef CR_LATCHES_CONTROL
#define CR_LATCHES_CONTROL 0
#endif

namespace
{
	// CD block register addresses (SH-2 cache-through partition)
	constexpr uint32_t CR1 = 0x25890018;
	constexpr uint32_t CR2 = 0x2589001C;
	constexpr uint32_t CR3 = 0x25890020;
	constexpr uint32_t CR4 = 0x25890024;

	// HIRQ (handshake interrupt request) register, word at 0x25890008
	constexpr uint32_t HIRQ = 0x25890008;

	// CR1-CR4 in the core's cdRegs: 16-bit registers 4 bytes apart from offset 0x18 to 0x25 (SystemBus::CD_CR_FIRST)
	constexpr uint32_t CR_REG_FIRST = 0x18;
	constexpr uint32_t CR_REG_LAST = 0x24;
	constexpr uint32_t CR_REG_STRIDE = 4;
	constexpr uint32_t CR_REG_BYTES = 2;

	// HIRQ's CMOK: the block takes a command (Janus's cd-block-internal.h; SAROO's Firm_Saturn/main.h:90). A write to
	// HIRQ clears the bits written 0 and keeps the rest (Janus's cd_block_cmd_execute).
	constexpr uint16_t HIRQ_CMOK = 0x0001;

	// Signature bytes before the first command (Mednafen cdb.c lines 4039-4042)
	constexpr uint16_t SIG_CR1 = 0x0043;
	constexpr uint16_t SIG_CR2 = 0x4442;
	constexpr uint16_t SIG_CR3 = 0x4C4F;
	constexpr uint16_t SIG_CR4 = 0x434B;

	// Status byte values (Mednafen cdb.c)
	constexpr uint8_t STATUS_PERIODIC = 0x20;
	constexpr uint8_t STATUS_REJECT = 0xFF;
	constexpr int STATUS_SHIFT = 8;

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

	// The disc's row 3 (sdk/tests/cr_latches/cr_latches_test.h, CR_ACC_*): the accesses and what the writes write.
	constexpr uint32_t ACC_W1A = 0x2589001A;
	constexpr uint32_t ACC_W1E = 0x2589001E;
	constexpr uint32_t ACC_W26 = 0x25890026;
	constexpr uint32_t ACC_L18 = 0x25890018;
	constexpr uint32_t ACC_L27 = 0x25890027;
	constexpr uint32_t ACC_W25 = 0x25890025;
	constexpr uint32_t ACC_L27_VALUE = 0x12345678;
	constexpr uint16_t ACC_W25_VALUE = 0xABCD;
	constexpr uint32_t WORD_MASK = 0xFFFF;
	constexpr int HALF_SHIFT = 16;

	std::string hex(uint32_t v)
	{
		char buf[6];
		snprintf(buf, sizeof(buf), "%04X", v);
		return std::string(buf);
	}

	struct Result
	{
		std::string name;
		bool failed;
	};
	std::vector<Result> results;

	void check(const char* name, const std::string& what)
	{
		results.push_back({name, !what.empty()});
		if(what.empty()) { std::printf("PASS %s\n", name); return; }
		std::printf("FAIL %s: %s\n", name, what.c_str());
	}

	bool failedCheck(const char* name)
	{
		for(const Result& r : results) if(r.name == name) return r.failed;
		return false;
	}

	// The three checks of #232, and which of them the core before 1fd8da5 (one set of latches) must fail.
	constexpr const char* CHECK_NOT_READ_BACK = "a host write is not read back";
	constexpr const char* CHECK_REPORT = "a periodic report between CR3 and CR4 does not change the command";
	constexpr const char* CHECK_MISALIGNED = "a misaligned longword write past CR4 changes nothing outside the registers";

	// A bus with a blank disc mounted, as each check builds it.
	struct Bench
	{
		saturn::CdReader reader;
		std::unique_ptr<saturn::SystemBus> bus;
	};

	bool makeBench(Bench& b)
	{
		std::vector<uint8_t> image(BLANK_SECTORS * SECTOR_BYTES, 0);
		if(!b.reader.loadImage(image.data(), image.size(), "blank.iso")) return false;
		b.bus = std::make_unique<saturn::SystemBus>();
#if CR_LATCHES_CONTROL
		// The core before 1fd8da5 leaves cdRegs uninitialized (as every core before #234's fix of system_bus.h), so its
		// holes between CR1-CR4 read what the heap held: on Linux 0x26 read other than 0. The control gets them as the
		// fixed core has them, zero, so it differs from the current core only by the latches. The four registers
		// themselves the constructor writes (the signature) and are kept.
		for(uint32_t off = 0; off < b.bus->cdRegs.size(); off++)
		{
			const bool reg = off >= CR_REG_FIRST && off <= CR_REG_LAST + 1 && ((off - CR_REG_FIRST) % CR_REG_STRIDE) < CR_REG_BYTES;
			if(!reg) b.bus->cdRegs[off] = 0;
		}
#endif
		return b.bus->mountDisc(&b.reader);
	}

	// The disc's rows (#234). Each is run here on the bus, as the disc runs it on the console, and its answer taken the
	// way the disc's screen marks it:
	//	row 1	"2 sets" (CR1 reads the response from before) or "1 set" (CR1 reads the host's 0x1234)
	//	row 2	"answer", "report" (a periodic report in CR1) or "reject" (0xFF)
	//	reads	"=" the register A5-A2 name, "0" zero, "?" other; the longword's two halves, upper first
	//	writes	"cmd" (CMOK came back: the write reached CR4 and the block took a command) or "none"
	// The bus takes a misaligned access with its address as given, as the native's SH-2 hands it on (Sh2::_addressError,
	// //? #233).
	struct Row
	{
		const char* name;
		// The console's answer, from the disc's photo (#234); nullptr while it is not known.
		const char* console;
		// What the native before 1fd8da5 (d4731ad) gave the disc, 29-11-2026 (cr_latches 0.1.0, US BIOS 1.01a): the
		// control. The native at 94cdeaa gave "2 sets" and "answer" and the rest the same.
		const char* control;
	};

	//? None of the console's answers is known yet: cr_latches 0.1.0 waits for the console with SAROO (#234). Each
	// row's console field is filled from the photo, with the disc's version; until then the row is open.
	const Row ROWS[] = {
		{"row 1: CR1 after the host writes 0x1234", nullptr, "1 set"},
		{"row 2: #232's race, Get Hardware Info with a report between CR3 and CR4", nullptr, "reject"},
		{"row 3: word read 0x2589001A", nullptr, "0"},
		{"row 3: word read 0x2589001E", nullptr, "0"},
		{"row 3: word read 0x25890026", nullptr, "0"},
		{"row 3: longword read 0x25890018", nullptr, "=0"},
		{"row 3: longword write 0x25890027", nullptr, "none"},
		{"row 3: word write 0x25890025", nullptr, "none"},
	};
	constexpr size_t ROW_HOST_WRITE = 0;
	constexpr size_t ROW_RACE = 1;
	constexpr size_t ROW_W1A = 2;
	constexpr size_t ROW_W1E = 3;
	constexpr size_t ROW_W26 = 4;
	constexpr size_t ROW_L18 = 5;
	constexpr size_t ROW_L27 = 6;
	constexpr size_t ROW_W25 = 7;
	constexpr size_t ROW_COUNT = sizeof(ROWS) / sizeof(ROWS[0]);

	std::string mark(uint32_t value, uint32_t ref)
	{
		if(value == ref) return "=";
		return value == 0 ? "0" : "?";
	}

	// The response's command, CR1-CR4 sent and the block given time to answer.
	void command(saturn::SystemBus& bus, uint16_t cr1)
	{
		bus.writeWord(CR1, cr1);
		bus.writeWord(CR2, 0);
		bus.writeWord(CR3, 0);
		bus.writeWord(CR4, 0);
		bus.cdTick(SECTOR_TIME);
	}

	void readAll(saturn::SystemBus& bus)
	{
		bus.readWord(CR1);
		bus.readWord(CR2);
		bus.readWord(CR3);
		bus.readWord(CR4);
	}

	// Each row's answer on this core, in ROWS' order; an empty string when the bench couldn't be built.
	std::vector<std::string> runRows()
	{
		std::vector<std::string> got(ROW_COUNT);

		// Row 1: the host's write to CR1 read back, CR1-CR4 read first as the disc does.
		{
			Bench b;
			if(makeBench(b))
			{
				const uint16_t before = static_cast<uint16_t>(b.bus->readWord(CR1));
				b.bus->readWord(CR2);
				b.bus->readWord(CR3);
				b.bus->readWord(CR4);
				b.bus->writeWord(CR1, HOST_PATTERN);
				const uint16_t after = static_cast<uint16_t>(b.bus->readWord(CR1));
				got[ROW_HOST_WRITE] = after == HOST_PATTERN ? "1 set" : (after == before ? "2 sets" : "?");
			}
		}

		// Row 2: a response read whole (the block reports again), Get Hardware Info's CR1-CR3, the report the disc
		// waits for with SCDQ, CR4, the answer.
		{
			Bench b;
			if(makeBench(b))
			{
				saturn::SystemBus& bus = *b.bus;
				bus.cdTick(SPINUP_TIME);
				command(bus, COMMAND_GET_CDSTATUS << STATUS_SHIFT);
				readAll(bus);
				bus.writeWord(CR1, COMMAND_GET_HWINFO << STATUS_SHIFT);
				bus.writeWord(CR2, 0);
				bus.writeWord(CR3, 0);
				bus.cdPeriodic();
				bus.writeWord(CR4, 0);
				bus.cdTick(SECTOR_TIME);
				const uint8_t status = static_cast<uint8_t>(bus.readWord(CR1) >> STATUS_SHIFT);
				got[ROW_RACE] = status == STATUS_REJECT ? "reject" : ((status & STATUS_PERIODIC) ? "report" : "answer");
			}
		}

		// Row 3: a fresh Get Hardware Info, then the accesses in the disc's order.
		{
			Bench b;
			if(makeBench(b))
			{
				saturn::SystemBus& bus = *b.bus;
				bus.cdTick(SPINUP_TIME);
				command(bus, COMMAND_GET_HWINFO << STATUS_SHIFT);

				auto read16 = [&](uint32_t addr, uint32_t ref) {
					const uint32_t before = bus.readWord(ref);
					const uint32_t value = bus.readWord(addr);
					return mark(value, before);
				};
				got[ROW_W1A] = read16(ACC_W1A, CR1);
				got[ROW_W1E] = read16(ACC_W1E, CR2);
				got[ROW_W26] = read16(ACC_W26, CR4);
				const uint32_t cr1 = bus.readWord(CR1);
				const uint32_t l18 = bus.readLong(ACC_L18);
				got[ROW_L18] = mark(l18 >> HALF_SHIFT, cr1) + mark(l18 & WORD_MASK, cr1);

				auto write = [&](uint32_t addr, uint32_t value, bool longword) {
					bus.writeWord(CR1, COMMAND_GET_CDSTATUS << STATUS_SHIFT);
					bus.writeWord(CR2, 0);
					bus.writeWord(CR3, 0);
					bus.writeWord(HIRQ, static_cast<uint16_t>(~HIRQ_CMOK));
					if(longword) bus.writeLong(addr, value);
					else bus.writeWord(addr, static_cast<uint16_t>(value));
					bus.cdTick(SECTOR_TIME);
					return std::string((bus.readWord(HIRQ) & HIRQ_CMOK) ? "cmd" : "none");
				};
				got[ROW_L27] = write(ACC_L27, ACC_L27_VALUE, true);
				got[ROW_W25] = write(ACC_W25, ACC_W25_VALUE, false);
			}
		}
		return got;
	}
}

int main()
{
	// 1. A host write is not read back
	// The host's write goes to the command latch (Mednafen cdb.c CData[], lines 4164-4179) and its read comes from
	// the response latch (Results[], lines 4103-4106).
	{
		Bench b;
		if(!makeBench(b))
		{
			check(CHECK_NOT_READ_BACK, "loadImage or mountDisc failed");
		}
		else
		{
			saturn::SystemBus* bus = b.bus.get();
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
			check(CHECK_NOT_READ_BACK, what);
		}
	}

	// 2. A periodic report between CR3 and CR4 does not change the command
	// The block takes the command from CData[] (line 2512) and the periodic report writes only Results[] (lines
	// 2395-2405); with one set of latches the report's CR1-CR3 were taken as the command: Sonic 3D Blast's Get Status
	// ran as 0x23 and was rejected (#232).
	{
		Bench b;
		if(!makeBench(b))
		{
			check(CHECK_REPORT, "loadImage or mountDisc failed");
		}
		else
		{
			saturn::SystemBus* bus = b.bus.get();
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
			check(CHECK_REPORT, what);
		}
	}

	// 3. A misaligned longword write past CR4 changes nothing outside the registers
	// The emulator must not write past its CD block registers whatever the program does (#232's review); what the
	// block does with such an access is not known, so the test checks only that nothing outside the registers
	// changes.
	{
		Bench b;
		if(!makeBench(b))
		{
			check(CHECK_MISALIGNED, "loadImage or mountDisc failed");
		}
		else
		{
			saturn::SystemBus* bus = b.bus.get();
			std::string what;
			uint16_t hirq_before = bus->readWord(HIRQ);

			bus->writeLong(MISALIGNED_ADDR, MISALIGNED_VALUE);

			uint16_t hirq_after = bus->readWord(HIRQ);
			if(hirq_after != hirq_before)
			{
				what = "HIRQ changed: before 0x" + hex(hirq_before) + ", after 0x" + hex(hirq_after);
			}
			check(CHECK_MISALIGNED, what);
		}
	}

	// 4. The disc's rows against the console's answers (#234). A row whose console answer is not known is open: it
	// prints what this core gives and judges nothing, since a check written from the emulator would fossilize it.
	const std::vector<std::string> got = runRows();
	int open = 0;
	int controlMismatches = 0;
	for(size_t i = 0; i < ROW_COUNT; i++)
	{
		const Row& row = ROWS[i];
		if(got[i].empty())
		{
			check(row.name, "loadImage or mountDisc failed");
			continue;
		}
		if(CR_LATCHES_CONTROL && got[i] != row.control)
		{
			// The control build must be the core the table's control column was measured on.
			controlMismatches++;
			std::printf("CONTROL MISMATCH %s: got \"%s\", the native before 1fd8da5 gave the disc \"%s\"\n", row.name,
				got[i].c_str(), row.control);
		}
		if(!row.console)
		{
			open++;
			std::printf("OPEN %s: this core gives \"%s\" (the control \"%s\"); the console's answer is #234's\n",
				row.name, got[i].c_str(), row.control);
			continue;
		}
		check(row.name, got[i] == row.console ? std::string()
			: "got \"" + got[i] + "\", the console gives \"" + row.console + "\"");
	}

	int failed = 0;
	for(const Result& r : results) if(r.failed) failed++;
	std::printf("checks: %d of %zu pass, %d rows open\n", static_cast<int>(results.size()) - failed, results.size(), open);

	if(!CR_LATCHES_CONTROL) return failed ? 1 : 0;

	// The control (the core before 1fd8da5, one set of latches): #232's first two checks must fail and its third pass,
	// and every judged row must fail exactly where the console's answer differs from what this core gave the disc.
	bool ok = controlMismatches == 0;
	ok = ok && failedCheck(CHECK_NOT_READ_BACK) && failedCheck(CHECK_REPORT) && !failedCheck(CHECK_MISALIGNED);
	for(size_t i = 0; i < ROW_COUNT; i++)
	{
		const Row& row = ROWS[i];
		if(row.console && failedCheck(row.name) != (std::strcmp(row.console, row.control) != 0)) ok = false;
	}
	std::printf("control: %s\n", ok ? "fails where one set of latches differs, as it must"
		: "does NOT fail where it must, or is not the core before 1fd8da5");
	return ok ? 0 : 1;
}
