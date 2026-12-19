/**
 *    Name:         dma_step.cpp
 *    Description:  SCU DSP: a DMA from data RAM to the bus steps its address by one rule whether its count is an
 *                  immediate or comes from data RAM, held or not (#197). The expected writes are worked out from the
 *                  SCU User's Manual (ST-097-R5, third version): the two forms' pages give one text (p. 133, DMA
 *                  [RAM],D0,SImm; p. 135, DMA [RAM],D0,[s]): the B-bus is written 16 bits at a time, 32bit data is
 *                  split in two halves written at intervals of 16X (0-64); the add field's bits are the SCU DMA's
 *                  write add value (Table 3.3, p. 43: 001B 2 bytes, 010B 4 bytes, 011B 8 bytes), whose 010B is the
 *                  value for work RAM-H (p. 43; the bulletin's item 18, which also covers the DSP's DMA
 *                  instruction), one long word a write. Jo Engine's benchmark writes its results to work RAM-H with add
 *                  2 and the count from data RAM (cheviman/saturn-fullset#81). Work RAM-H's other add values aren't given: not tested.
 *                  The control: the same test against scu.cpp with the count from data RAM stepping WA0 by add
 *                  again (the native before #197) must fail.
 *    Version:      0.1.0
 *    Created:      08-12-2026
 *    Modified:     08-12-2026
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

	// The DMA command (Figures 4.8 and 4.9, p. 131): 1100 in bits 31-28, the add number in 17-15, hold in 14,
	// the count's format in 13 (0 an immediate in 7-0, 1 a data RAM bank in 2-0), the direction in 12 (1: data RAM
	// to D0, pp. 133, 135), the data RAM bank in 9-8.
	constexpr std::uint32_t DMA = 0xCu << 28;
	constexpr int ADD_SHIFT = 15;
	constexpr std::uint32_t HOLD = 1u << 14;
	constexpr std::uint32_t COUNT_FROM_RAM = 1u << 13;
	constexpr std::uint32_t TO_D0 = 1u << 12;
	constexpr int BANK_SHIFT = 8;
	// the add field's values (pp. 132-135): 001 add 1, 010 add 2, 011 add 4
	constexpr std::uint32_t ADD_1 = 0x1, ADD_2 = 0x2, ADD_4 = 0x3;
	// END (p. 157)
	constexpr std::uint32_t END = 0xF0000000u;

	// The data written: bank 2, word i is SRC_TAG | i; the count from data RAM is bank 3 word 0 ([s] = 011, M3)
	constexpr std::uint32_t SRC_BANK = 2;
	constexpr std::uint32_t SRC_TAG = 0xC0DE0000u;
	constexpr std::uint32_t COUNT_BANK = 3;
	constexpr std::uint32_t COUNT_SRC_M3 = 0x3;
	constexpr std::uint32_t COUNT = 3;

	// Work RAM-H (Figure 1.3, p. 4) and VDP1's VRAM on the B-bus (same figure)
	constexpr std::uint32_t WRAMH = 0x06000000u;
	constexpr std::uint32_t VDP1_VRAM = 0x05C00000u;
	// a long word is 4 bytes; a B-bus write 2, its step 2 bytes x the add number (p. 133)
	constexpr std::uint32_t LONG_BYTES = 4;
	constexpr std::uint32_t HALF_BYTES = 2;
	constexpr int HALF_SHIFT = 16;
	constexpr std::uint32_t HALF_MASK = 0xFFFF;

	struct Write
	{
		char kind;   // 'L' a 32-bit write, 'H' a 16-bit one
		std::uint32_t addr;
		std::uint32_t value;
		bool operator==(const Write& o) const { return kind == o.kind && addr == o.addr && value == o.value; }
	};

	struct Case
	{
		std::string name;
		std::uint32_t command;
		std::uint32_t base;
		std::vector<Write> expWrites;
		std::uint32_t expWa0;
	};

	std::uint32_t addNumber(std::uint32_t field)
	{
		return field == 0 ? 0 : (1u << (field - 1));
	}

	// One case: the DMA of COUNT long words from bank 2 to base, in one of its four forms.
	Case makeCase(const std::string& region, std::uint32_t base, std::uint32_t addField, bool fromRam, bool hold)
	{
		Case c;
		const std::uint32_t add = addNumber(addField);
		c.name = std::string(fromRam ? "count_from_ram" : "count_imm") + (hold ? "_hold_" : "_") + region + "_add"
			+ std::to_string(add);
		c.command = DMA | (addField << ADD_SHIFT) | (hold ? HOLD : 0) | (fromRam ? COUNT_FROM_RAM : 0) | TO_D0
			| (SRC_BANK << BANK_SHIFT) | (fromRam ? COUNT_SRC_M3 : COUNT);
		c.base = base;
		const bool bBus = base == VDP1_VRAM;
		for(std::uint32_t i = 0; i < COUNT; i++)
		{
			const std::uint32_t v = SRC_TAG | i;
			if(bBus)
			{
				// two halves, each 2 x add bytes after the one before
				const std::uint32_t a = base + 2 * i * add * HALF_BYTES;
				c.expWrites.push_back({'H', a, v >> HALF_SHIFT});
				c.expWrites.push_back({'H', a + add * HALF_BYTES, v & HALF_MASK});
			}
			else
			{
				// work RAM-H at 010B: one long word after the other
				c.expWrites.push_back({'L', base + i * LONG_BYTES, v});
			}
		}
		const std::uint32_t moved = bBus ? COUNT * add * 2 * HALF_BYTES : COUNT * LONG_BYTES;
		c.expWa0 = hold ? base / LONG_BYTES : (base + moved) / LONG_BYTES;
		return c;
	}

	bool runCase(const Case& cs)
	{
		auto eng = std::make_unique<saturn::ScuDspEngine>();
		std::vector<Write> log;
		eng->connectBus(
			[](std::uint32_t) -> std::uint32_t { return 0; },
			[&log](std::uint32_t a, std::uint32_t v) { log.push_back({'L', a, v}); },
			[&log](std::uint32_t a, std::uint16_t v) { log.push_back({'H', a, v}); });
		for(std::uint32_t i = 0; i < 64; i++)
			eng->md[SRC_BANK][i] = SRC_TAG | i;
		eng->md[COUNT_BANK][0] = COUNT;
		eng->wa0 = cs.base / LONG_BYTES;
		eng->programRam[0] = cs.command;
		eng->programRam[1] = END;
		eng->writeRegister(PCP_OFFSET, PCP_EX_LE);
		eng->execute(MAX_STEPS);

		bool ok = log == cs.expWrites && eng->wa0 == cs.expWa0;
		if(!ok)
		{
			std::cout << "FAIL " << cs.name << ": WA0 expected 0x" << std::hex << cs.expWa0 << " got 0x" << eng->wa0;
			for(size_t i = 0; i < log.size() || i < cs.expWrites.size(); i++)
			{
				std::cout << "\n  write " << std::dec << i << std::hex << ": expected ";
				if(i < cs.expWrites.size())
					std::cout << cs.expWrites[i].kind << " " << cs.expWrites[i].addr << " " << cs.expWrites[i].value;
				else
					std::cout << "none";
				std::cout << ", got ";
				if(i < log.size())
					std::cout << log[i].kind << " " << log[i].addr << " " << log[i].value;
				else
					std::cout << "none";
			}
			std::cout << std::dec << std::endl;
			return false;
		}
		std::cout << "ok " << cs.name << std::endl;
		return true;
	}
}

int main()
{
	std::vector<Case> cases;
	for(bool fromRam : {false, true})
	{
		for(bool hold : {false, true})
		{
			// work RAM-H at 010B, the add Jo's benchmark uses: the row the count from data RAM got wrong
			cases.push_back(makeCase("wramh", WRAMH, ADD_2, fromRam, hold));
			// the B-bus at add 1, 2 and 4: halves 2, 4 and 8 bytes apart
			cases.push_back(makeCase("bbus", VDP1_VRAM, ADD_1, fromRam, hold));
			cases.push_back(makeCase("bbus", VDP1_VRAM, ADD_2, fromRam, hold));
			cases.push_back(makeCase("bbus", VDP1_VRAM, ADD_4, fromRam, hold));
		}
	}

	int failed = 0;
	for(const Case& c : cases)
		if(!runCase(c))
			failed++;
	std::cout << "SCU DSP DMA step, both counts: " << cases.size() << " cases, " << failed << " failed" << std::endl;
	return failed == 0 ? 0 : 1;
}
