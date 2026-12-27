/**
 *    Name:         dma_read.cpp
 *    Description:  SCU DSP: the read step of a DMA from the bus to data RAM, per area, the same for a count that is an
 *                  immediate and for one in data RAM, held or not (#213). The expected addresses are worked out from
 *                  the SCU User's Manual (ST-097-R5, third version) and Sega's SCU bulletin (Technical Bulletin No.
 *                  26), never from the native's output:
 *                  - A-bus: item 16 (also covers the DSP's DMA instruction): add 0 or 1 in the I/O area, only
 *                    1 elsewhere; p. 134: add 0 / 1, "Address add is 32bit units". So 1 moves one long word, 0 none.
 *                  - Work RAM-H: item 16, only 1: one long word (the add the assembler takes when it is omitted,
 *                    pp. 132, 134). 2 moves one long word too, measured on the console (cheviman/saturn-fullset#49, transform.dsp), with an
 *                    immediate count: the other form isn't measured and has no add 2 on p. 134, so no case.
 *                  - Work RAM-H at 011B (4): the SCU's read add is effective only for the A-bus's CS2 space
 *                    (p. 43) and pp. 134 and 136 give the read bit 15 alone, so one long word; X-Men vs. Street
 *                    Fighter's palette blocks, 400H bytes read for 400H written, are read with it (#353).
 *                  - B-bus: item 27, the add must be 010B (2): one long word.
 *                  The other add numbers aren't known (scu.cpp, _dmaReadStep): no case.
 *                  The control: the same test against scu.cpp stepping add / 2 off the A-bus again (the native
 *                  before #213) must fail: work RAM-H at add 1 reads one address three times.
 *    Version:      0.2.0
 *    Created:      09-12-2026
 *    Modified:     27-12-2026 (0.2.0: work RAM-H at add 4, #353)
 *    Author:       Sebastian Toyos
 */
#include "scu/scu.h"

#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace
{
	// the Program Control Port offset (scu.h)
	constexpr std::uint32_t PCP_OFFSET = 0x80u;
	// EX + LE with the P field 0: starts the program at PC 0 (scu.h, _writeControl)
	constexpr std::uint32_t PCP_EX_LE = (1u << saturn::PCP_EX) | (1u << saturn::PCP_LE);
	// two commands and END
	constexpr int MAX_STEPS = 16;

	// The DMA command (Figures 4.8 and 4.9, p. 131): 1100 in bits 31-28, the add number in 17-15, hold in 14, the
	// count's format in 13 (0 an immediate in 7-0, 1 a data RAM bank in 2-0), the direction in 12 (0: D0 to data
	// RAM, pp. 132, 134), the data RAM bank in 9-8.
	constexpr std::uint32_t DMA = 0xCu << 28;
	constexpr int ADD_SHIFT = 15;
	constexpr std::uint32_t HOLD = 1u << 14;
	constexpr std::uint32_t COUNT_FROM_RAM = 1u << 13;
	constexpr int BANK_SHIFT = 8;
	// the add field's values (pp. 132, 134): 000 add 0, 001 add 1, 010 add 2, 011 add 4
	constexpr std::uint32_t ADD_0 = 0x0, ADD_1 = 0x1, ADD_2 = 0x2, ADD_4 = 0x3;
	// END (p. 157)
	constexpr std::uint32_t END = 0xF0000000u;

	// the data goes to bank 0; the count from data RAM is bank 3 word 0 ([s] = 011, M3)
	constexpr std::uint32_t DST_BANK = 0;
	constexpr std::uint32_t COUNT_BANK = 3;
	constexpr std::uint32_t COUNT_SRC_M3 = 0x3;
	constexpr std::uint32_t COUNT = 3;

	// the areas (SCU User's Manual, Figure 1.3, p. 4): A-bus CS0, the A-bus I/O area (external area 4), VDP1's VRAM on
	// the B-bus and work RAM-H
	constexpr std::uint32_t ABUS_CS0 = 0x02000000u;
	constexpr std::uint32_t ABUS_IO = 0x05800000u;
	constexpr std::uint32_t VDP1_VRAM = 0x05C00000u;
	constexpr std::uint32_t WRAMH = 0x06000000u;
	// a long word is 4 bytes (p. 87: the DSP's DMA moves long words, RA0 counts them)
	constexpr std::uint32_t LONG_BYTES = 4;
	// what the bus gives back: the address with this mixed in, so a word says where it was read
	constexpr std::uint32_t READ_TAG = 0xA5A50000u;

	struct Case
	{
		std::string name;
		std::uint32_t command;
		std::uint32_t base;
		bool hold;
		// long words each read moves
		std::uint32_t step;
	};

	void addCases(std::vector<Case>& cases, const std::string& area, std::uint32_t base, std::uint32_t addField,
		std::uint32_t step, bool countFromRamToo)
	{
		for(bool fromRam : {false, true})
		{
			if(fromRam && !countFromRamToo)
				continue;
			for(bool hold : {false, true})
			{
				Case c;
				c.name = std::string(fromRam ? "count_from_ram" : "count_imm") + (hold ? "_hold_" : "_") + area + "_add"
					+ std::to_string(addField == ADD_0 ? 0 : (1u << (addField - 1)));
				c.command = DMA | (addField << ADD_SHIFT) | (hold ? HOLD : 0) | (fromRam ? COUNT_FROM_RAM : 0)
					| (DST_BANK << BANK_SHIFT) | (fromRam ? COUNT_SRC_M3 : COUNT);
				c.base = base;
				c.hold = hold;
				c.step = step;
				cases.push_back(c);
			}
		}
	}

	bool runCase(const Case& cs)
	{
		auto eng = std::make_unique<saturn::ScuDspEngine>();
		std::vector<std::uint32_t> reads;
		eng->connectBus(
			[&reads](std::uint32_t a) -> std::uint32_t { reads.push_back(a); return a ^ READ_TAG; },
			[](std::uint32_t, std::uint32_t) {},
			[](std::uint32_t, std::uint16_t) {});
		eng->md[COUNT_BANK][0] = COUNT;
		eng->ra0 = cs.base / LONG_BYTES;
		eng->programRam[0] = cs.command;
		eng->programRam[1] = END;
		eng->writeRegister(PCP_OFFSET, PCP_EX_LE);
		eng->execute(MAX_STEPS);

		std::vector<std::uint32_t> expReads;
		for(std::uint32_t i = 0; i < COUNT; i++)
			expReads.push_back(cs.base + i * cs.step * LONG_BYTES);
		const std::uint32_t expRa0 = cs.hold ? cs.base / LONG_BYTES : cs.base / LONG_BYTES + COUNT * cs.step;

		bool ok = reads == expReads && eng->ra0 == expRa0 && eng->ct[DST_BANK] == COUNT;
		for(std::uint32_t i = 0; ok && i < COUNT; i++)
			ok = eng->md[DST_BANK][i] == (expReads[i] ^ READ_TAG);
		if(ok)
		{
			std::cout << "ok " << cs.name << std::endl;
			return true;
		}
		std::cout << "FAIL " << cs.name << ": RA0 expected 0x" << std::hex << expRa0 << " got 0x" << eng->ra0
			<< ", CT" << std::dec << DST_BANK << " " << static_cast<int>(eng->ct[DST_BANK]);
		for(size_t i = 0; i < reads.size() || i < expReads.size(); i++)
		{
			std::cout << "\n  read " << std::dec << i << std::hex << ": expected ";
			if(i < expReads.size())
				std::cout << expReads[i];
			else
				std::cout << "none";
			std::cout << ", got ";
			if(i < reads.size())
				std::cout << reads[i];
			else
				std::cout << "none";
		}
		std::cout << std::dec << std::endl;
		return false;
	}
}

int main()
{
	std::vector<Case> cases;
	// work RAM-H: add 1, the omitted add (item 16, p. 134), and add 2, measured on the console with an immediate count
	addCases(cases, "wramh", WRAMH, ADD_1, 1, true);
	addCases(cases, "wramh", WRAMH, ADD_2, 1, false);
	// add 4: bit 15 set, and the read add has no effect off CS2 (p. 43) (#353)
	addCases(cases, "wramh", WRAMH, ADD_4, 1, true);
	// the A-bus: add 1 one long word (item 16, p. 134); add 0 none (item 16 allows it in the I/O area only)
	addCases(cases, "abus", ABUS_CS0, ADD_1, 1, true);
	addCases(cases, "abus_io", ABUS_IO, ADD_1, 1, true);
	addCases(cases, "abus_io", ABUS_IO, ADD_0, 0, true);
	// the B-bus: 010B (item 27)
	addCases(cases, "bbus", VDP1_VRAM, ADD_2, 1, true);

	int failed = 0;
	for(const Case& c : cases)
		if(!runCase(c))
			failed++;
	std::cout << "SCU DSP DMA read step, both counts: " << cases.size() << " cases, " << failed << " failed" << std::endl;
	return failed == 0 ? 0 : 1;
}
