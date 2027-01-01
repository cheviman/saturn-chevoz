/**
 *    Name:         sound_ram_events.cpp
 *    Description:  --events-sound's lines (#353), through the whole machine: an SH-2 program, written here from the
 *                  SH7604 manual's code tables, stands for the BIOS, puts a 68000 program in sound RAM, starts a level
 *                  of the SCU's DMA and the 68000, and polls the long the 68000 writes. With the trace on there is one
 *                  line for the SH-2's writes and reads, the DMA's writes and the 68000's write, each with who, the
 *                  address and the value; with a range, only those bytes'; with it off, none. The state and sound RAM
 *                  end the same all three ways.
 *    Version:      0.1.0
 *    Created:      01-01-2027
 *    Modified:     01-01-2027
 *    Author:       Sebastian Toyos
 */
#include "machine/machine.h"

#include <cstdint>
#include <cstdio>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace
{
	using namespace saturn;
	using namespace saturn::machine;

	constexpr size_t ROM_BYTES = 0x80000;   // the boot ROM's 512 KB
	constexpr uint32_t CODE_AT = 0x100, TABLE_AT = 0x200;
	// Power-on reset: the SH-2 takes its PC from vector 0 and its SP from vector 1 (SH7604 manual, table 4.4).
	constexpr uint32_t RESET_SP = 0x06100000;

	// The 68000's mailbox, as the SH-2 reads it: cache-through (SCU User's Manual, Figure 1.3, p. 4).
	constexpr uint32_t SOUND_RAM = 0x25A00000, MAILBOX = 0x700;

	// The program (SH7604 manual, tables 2.12-2.16): the table's writes, then the mailbox's long until it isn't 0, its
	// word, its byte, and a loop. An entry is an address, a value and how many long words; with 0, one byte.
	const uint16_t CODE[] = {
		0xD10C,     // 100         MOV.L  @(12,PC),R1    ; the table: the long word at 134
		0x6216,     // 102  next:  MOV.L  @R1+,R2        ; the address, 0 at the table's end
		0x2228,     // 104         TST    R2,R2
		0x890C,     // 106         BT     end
		0x6316,     // 108         MOV.L  @R1+,R3
		0x6416,     // 10A         MOV.L  @R1+,R4
		0x2448,     // 10C         TST    R4,R4
		0x8905,     // 10E         BT     byte
		0x2232,     // 110  long:  MOV.L  R3,@R2
		0x4410,     // 112         DT     R4
		0x8FFC,     // 114         BF/S   long
		0x7204,     // 116         ADD    #4,R2
		0xAFF3,     // 118         BRA    next
		0x0009,     // 11A         NOP
		0x2230,     // 11C  byte:  MOV.B  R3,@R2
		0xAFF0,     // 11E         BRA    next
		0x0009,     // 120         NOP
		0xD505,     // 122  end:   MOV.L  @(5,PC),R5     ; the mailbox: the long word at 138
		0x6652,     // 124  poll:  MOV.L  @R5,R6
		0x2668,     // 126         TST    R6,R6
		0x89FC,     // 128         BT     poll
		0x6751,     // 12A         MOV.W  @R5,R7
		0x6850,     // 12C         MOV.B  @R5,R8
		0xAFFE,     // 12E  done:  BRA    done
		0x0009,     // 130         NOP
		0x0009,     // 132
		static_cast<uint16_t>(TABLE_AT >> 16), static_cast<uint16_t>(TABLE_AT),                                 // 134
		static_cast<uint16_t>((SOUND_RAM + MAILBOX) >> 16), static_cast<uint16_t>(SOUND_RAM + MAILBOX),         // 138
	};

	struct Entry { uint32_t address, value, longs; };

	// SMPC's SF and COMREG and SNDON (ST-169-R1, Tables 2.1-2.3). Level 1 of the SCU's DMA from work RAM-H, started by
	// its enable (SCU User's Manual, Tables 3.1 and 3.3, pp. 40 and 43; p. 163: start factor 111B). The 68000's
	// vectors, SSP 0x7F000 and PC 0x400, and its program (M68000PRM): MOVE.L #$11223344,$700.L; BRA.S to itself.
	constexpr uint32_t SMPC_SF = 0x20100063, SMPC_COMREG = 0x2010001F, SNDON = 0x06;
	constexpr uint32_t LEVEL_1 = 0x25FE0020, DMA_TO = 0x3F000, DMA_BYTES = 8, WRITTEN = 0x11223344;
	const Entry TABLE[] = {
		{ SOUND_RAM, 0x0007F000, 1 }, { SOUND_RAM + 4, 0x400, 1 },
		{ SOUND_RAM + 0x400, 0x23FC1122, 1 }, { SOUND_RAM + 0x404, 0x33440000, 1 }, { SOUND_RAM + 0x408, 0x070060FE, 1 },
		{ 0x26001000, 0xCAFEF00D, 2 },
		{ LEVEL_1 + 0x00, 0x06001000, 1 }, { LEVEL_1 + 0x04, 0x05A00000 + DMA_TO, 1 }, { LEVEL_1 + 0x08, DMA_BYTES, 1 },
		{ LEVEL_1 + 0x0C, 0x101, 1 }, { LEVEL_1 + 0x14, 0x7, 1 }, { LEVEL_1 + 0x10, 0x101, 1 },
		{ SMPC_SF, 1, 0 }, { SMPC_COMREG, SNDON, 0 },
	};
	constexpr int FRAMES = 20;

	int failures = 0;

	void check(bool ok, const std::string& what)
	{
		std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
		if(!ok) failures++;
	}

	void putLong(std::vector<uint8_t>& rom, size_t at, uint32_t v)
	{
		for(int i = 0; i < 4; i++) rom[at + i] = static_cast<uint8_t>(v >> (24 - 8 * i));
	}

	std::vector<uint8_t> rom()
	{
		std::vector<uint8_t> image(ROM_BYTES, 0);   // so the entry past the table's last has address 0
		putLong(image, 0, CODE_AT);
		putLong(image, 4, RESET_SP);
		size_t at = CODE_AT;
		for(const uint16_t op : CODE) { image[at++] = static_cast<uint8_t>(op >> 8); image[at++] = static_cast<uint8_t>(op); }
		at = TABLE_AT;
		for(const Entry& e : TABLE)
			for(const uint32_t v : { e.address, e.value, e.longs }) { putLong(image, at, v); at += 4; }
		return image;
	}

	struct Result
	{
		std::vector<std::string> lines;   // --events-sound's
		std::vector<uint8_t> state, sound;
	};

	Result run(bool traced, uint32_t first, uint32_t last)
	{
		Result out;
		build();
		const std::vector<uint8_t> image = rom();
		applyBios("sound_ram_events.bin", image.data(), image.size());
		cpu->tracing = true;        // as chevoz_headless has it: the access's PC
		std::ostringstream said;
		std::streambuf* const console = std::cout.rdbuf(said.rdbuf());
		bus.traceEvents = traced;
		bus.traceSoundFirst = first;
		bus.traceSoundLast = last;
		bus.traceSoundRam(traced);
		for(int f = 0; f < FRAMES; f++) runFrame();
		bus.traceSoundRam(false);
		bus.traceEvents = false;
		std::cout.rdbuf(console);
		std::istringstream all(said.str());
		for(std::string line; std::getline(all, line);) if(line.rfind("ev s", 0) == 0) out.lines.push_back(line);
		out.state = saveState();
		out.sound.assign(bus.soundRam.begin(), bus.soundRam.end());
		return out;
	}

	// A line's value after `key` ("a=", "by="), up to the next space.
	std::string field(const std::string& line, const std::string& key)
	{
		const size_t at = line.find(" " + key);
		if(at == std::string::npos) return "";
		const size_t from = at + 1 + key.size();
		return line.substr(from, line.find(' ', from) - from);
	}

	bool has(const Result& r, const std::string& kind, const std::string& address, const std::string& value, const std::string& who)
	{
		for(const std::string& l : r.lines)
			if(l.rfind("ev " + kind + " ", 0) == 0 && field(l, "a=") == address && field(l, "v=") == value && field(l, "by=") == who) return true;
		return false;
	}

	// The bytes the 68000's writes put at the mailbox, whatever sizes the core makes them in.
	uint32_t written68k(const Result& r)
	{
		uint32_t long_ = 0;
		for(const std::string& l : r.lines)
		{
			if(field(l, "by=") != "68k") continue;
			const uint32_t at = static_cast<uint32_t>(std::stoul(field(l, "a="), nullptr, 16)) - 0x05A00000;
			const int size = l[5] - '0';
			const uint32_t v = static_cast<uint32_t>(std::stoul(field(l, "v="), nullptr, 16));
			for(int i = 0; i < size; i++)
				if(at + i >= MAILBOX && at + i < MAILBOX + 4)
				{
					const int shift = 24 - 8 * static_cast<int>(at + i - MAILBOX);
					long_ = (long_ & ~(0xFFu << shift)) | (((v >> (8 * (size - 1 - i))) & 0xFF) << shift);
				}
		}
		return long_;
	}
}

int main()
{
	const Result off = run(false, 0, 0x7FFFF);
	const Result on = run(true, 0, 0x7FFFF);
	const Result narrow = run(true, MAILBOX, MAILBOX + 3);
	check(off.lines.empty(), "off: no line");
	check(has(on, "sw4", "25a00400", "23fc1122", "master") || has(on, "sw4", "05a00400", "23fc1122", "master"), "the SH-2's write, with its value");
	check(has(on, "sr4", "05a00700", "11223344", "master"), "the SH-2's long read of what the 68000 wrote");
	check(has(on, "sr2", "05a00700", "1122", "master") && has(on, "sr1", "05a00700", "11", "master"), "its word and byte reads, each at its size");
	check(written68k(on) == WRITTEN, "the 68000's write of the mailbox");
	bool dma = false;
	for(const std::string& l : on.lines) if(field(l, "by=") == "scu-dma") dma = true;
	check(dma, "the SCU DMA's write, named");
	check(!narrow.lines.empty() && narrow.lines.size() < on.lines.size(), "a range: fewer lines");
	bool inside = true;
	for(const std::string& l : narrow.lines)
	{
		const uint32_t at = static_cast<uint32_t>(std::stoul(field(l, "a="), nullptr, 16)) & 0x7FFFF;
		if(at > MAILBOX + 3 || at + (l[5] - '0') <= MAILBOX) inside = false;
	}
	check(inside, "a range: only its bytes");
	check(!off.state.empty() && off.state == on.state && off.state == narrow.state, "the state is the same");
	check(off.sound == on.sound && off.sound == narrow.sound, "sound RAM is the same");
	for(const std::string& l : narrow.lines) std::printf("     %s\n", l.c_str());
	powerOff();
	std::printf(failures ? "FAILED: %d\n" : "all passed\n", failures);
	return failures ? 1 : 0;
}
