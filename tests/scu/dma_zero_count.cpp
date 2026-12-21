/**
 *    Name:         dma_zero_count.cpp
 *    Description:  SCU DSP: the immediate count of a DMA command (D0 bus <-> data RAM), per direction, held or not
 *                  (#240). Source of truth: Sega Saturn Technical Bulletin #39 (6 May 1996), Figure 1, the DSP row:
 *                  a setting of 01H to FFH moves that many long words, and 00H moves 100H long words (the maximum),
 *                  in both directions. Its example: source 6001000H, destination 00H of RAM0, count 00H: 256 long
 *                  words are read from 6001000H, 6001004H, ... 60013FCH; the 65th word goes to 00H of RAM0 again
 *                  ("access does not move to another address during a DSP DMA"; each data RAM page holds 40H words),
 *                  so the page ends holding the last 64 words read, and CT0 ends at 0.
 *                  The settings 01H and FFH are the figure's other rows. The write side goes to work RAM-H at add 2,
 *                  one long word a write (scu.cpp, _dmaToBus), so the count is read in the writes alone.
 *                  The control: the same test against scu.cpp with dspDmaImmCount returning the setting as it is
 *                  (the native before #240) must fail the 00H cases: the command moves nothing.
 *    Version:      0.1.0
 *    Created:      21-12-2026
 *    Modified:     21-12-2026
 *    Author:       Sebastian Toyos
 */
#include "scu/scu.h"

#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace
{
	// the Program Control Port offset (scu.h)
	constexpr std::uint32_t PCP_OFFSET = 0x80u;
	// EX + LE with the P field 0: starts the program at PC 0 (scu.h, _writeControl)
	constexpr std::uint32_t PCP_EX_LE = (1u << saturn::PCP_EX) | (1u << saturn::PCP_LE);
	// one command and END
	constexpr int MAX_STEPS = 16;

	// The DMA command (Figures 4.8 and 4.9, p. 131): 1100 in bits 31-28, the add number in 17-15, hold in 14, the
	// count's format in 13 (0 an immediate in 7-0), the direction in 12 (0: D0 to data RAM, 1: data RAM to D0), the
	// data RAM bank in 9-8.
	constexpr std::uint32_t DMA = 0xCu << 28;
	constexpr int ADD_SHIFT = 15;
	constexpr std::uint32_t HOLD = 1u << 14;
	constexpr std::uint32_t TO_BUS = 1u << 12;
	constexpr int BANK_SHIFT = 8;
	// the add field's values (pp. 132, 134): 001 add 1, 010 add 2
	constexpr std::uint32_t ADD_1 = 0x1, ADD_2 = 0x2;
	// END (p. 157)
	constexpr std::uint32_t END = 0xF0000000u;

	// a long word is 4 bytes (p. 87: the DSP's DMA moves long words, RA0 counts them)
	constexpr std::uint32_t LONG_BYTES = 4;
	// each data RAM page holds 40H words (Bulletin #39: the 65th word lands on 00H again)
	constexpr std::uint32_t PAGE = 64;
	// what the bus gives back: the address with this mixed in, so a word says where it was read
	constexpr std::uint32_t READ_TAG = 0xA5A50000u;

	// the areas (SCU User's Manual, Figure 1.3, p. 4): work RAM-H, read from 0x06001000 and written to 0x06002000,
	// as in Bulletin #39's example (source 6001000H)
	constexpr std::uint32_t WRAMH = 0x06000000u;
	constexpr std::uint32_t SRC = WRAMH + 0x1000u;
	constexpr std::uint32_t DST = WRAMH + 0x2000u;
	// the count 00H is the maximum, 100H long words (Bulletin #39, Figure 1)
	constexpr std::uint32_t MAX_COUNT = 0x100u;

	struct Case
	{
		std::string name;
		std::uint32_t command;
		std::uint32_t base;
		bool hold;
		// the setting in bits 7-0: 00H is the maximum, otherwise the setting itself
		std::uint32_t setting;
		std::uint32_t count;
		bool read;
	};

	// one command, run for both holds; the count is the setting, 00H the maximum (Bulletin #39, Figure 1)
	void addCases(std::vector<Case>& cases, std::uint32_t base, std::uint32_t addField, std::uint32_t bank, bool read)
	{
		for(std::uint32_t setting : {0x00u, 0x01u, 0xFFu})
			for(bool hold : {false, true})
			{
				Case c;
				const char* const hex = setting == 0x00u ? "00" : setting == 0x01u ? "01" : "FF";
				c.name = std::string(read ? "read_" : "write_") + hex + (hold ? "_hold" : "");
				c.command = DMA | (addField << ADD_SHIFT) | (hold ? HOLD : 0) | (read ? 0 : TO_BUS)
					| (bank << BANK_SHIFT) | setting;
				c.base = base;
				c.hold = hold;
				c.setting = setting;
				c.count = setting == 0 ? MAX_COUNT : setting;
				c.read = read;
				cases.push_back(c);
			}
	}

	// the last of count reads that lands on data RAM word j (j < count)
	std::uint32_t lastOn(std::uint32_t j, std::uint32_t count)
	{
		return j + (count - 1 - j) / PAGE * PAGE;
	}

	bool runCase(const Case& cs)
	{
		auto eng = std::make_unique<saturn::ScuDspEngine>();
		std::vector<std::uint32_t> reads;
		std::vector<std::pair<std::uint32_t, std::uint32_t>> writes;
		int wordWrites = 0;
		eng->connectBus(
			[&reads](std::uint32_t a) -> std::uint32_t { reads.push_back(a); return a ^ READ_TAG; },
			[&writes](std::uint32_t a, std::uint32_t v) { writes.push_back({a, v}); },
			[&wordWrites](std::uint32_t, std::uint16_t) { wordWrites++; });
		// the source page of a write, filled so that every word tells where it came from
		for(std::uint32_t k = 0; k < PAGE; k++)
			eng->md[1][k] = 0x11110000u + k;
		eng->ra0 = cs.base / LONG_BYTES;
		eng->wa0 = cs.base / LONG_BYTES;
		eng->ct[cs.read ? 0u : 1u] = 0;
		eng->programRam[0] = cs.command;
		eng->programRam[1] = END;
		eng->writeRegister(PCP_OFFSET, PCP_EX_LE);
		eng->execute(MAX_STEPS);

		// the transfer (Bulletin #39, Figure 1): count long words at base, add 1 or 2 long words each, the data RAM
		// page wrapping at 40H words; RA0 / WA0 end at the start plus count, or at the start when held
		std::vector<std::uint32_t> expAddr;
		for(std::uint32_t i = 0; i < cs.count; i++)
			expAddr.push_back(cs.base + i * LONG_BYTES);
		// the side that doesn't move keeps its start
		const std::uint32_t moved = cs.hold ? cs.base / LONG_BYTES : cs.base / LONG_BYTES + cs.count;
		const std::uint32_t expRa = cs.read ? moved : cs.base / LONG_BYTES;
		const std::uint32_t expWa = cs.read ? cs.base / LONG_BYTES : moved;
		const std::uint32_t bank = cs.read ? 0u : 1u;
		const std::uint32_t expCt = cs.count % PAGE;

		bool ok = eng->ra0 == expRa && eng->wa0 == expWa && eng->ct[bank] == expCt;
		if(cs.read)
		{
			ok = ok && writes.empty() && wordWrites == 0 && reads == expAddr;
			// read i lands on word i % 64, so each word holds the last read that landed on it (Bulletin #39)
			for(std::uint32_t j = 0; ok && j < PAGE && j < cs.count; j++)
				ok = eng->md[0][j] == (expAddr[lastOn(j, cs.count)] ^ READ_TAG);
		}
		else
		{
			ok = ok && reads.empty() && wordWrites == 0 && writes.size() == cs.count;
			for(std::uint32_t i = 0; ok && i < cs.count; i++)
				ok = writes[i].first == expAddr[i] && writes[i].second == eng->md[1][i % PAGE];
		}
		if(ok)
		{
			std::cout << "ok " << cs.name << std::endl;
			return true;
		}
		std::cout << "FAIL " << cs.name << ": setting " << std::hex << cs.setting << ", count " << std::dec << cs.count
			<< std::endl;
		std::cout << "  RA0 expected 0x" << std::hex << expRa << " got 0x" << eng->ra0
			<< ", WA0 expected 0x" << expWa << " got 0x" << eng->wa0
			<< ", CT" << std::dec << bank << " expected " << expCt << " got " << eng->ct[bank];
		if(!cs.read)
			std::cout << ", 16-bit writes expected 0 got " << wordWrites;
		std::vector<std::uint32_t> got = reads;
		if(!cs.read)
		{
			got.clear();
			for(const auto& w : writes)
				got.push_back(w.first);
		}
		for(size_t i = 0; i < got.size() || i < expAddr.size(); i++)
		{
			std::cout << "\n  " << (cs.read ? "read " : "write ") << std::dec << i << std::hex << ": expected ";
			if(i < expAddr.size())
				std::cout << expAddr[i];
			else
				std::cout << "none";
			std::cout << ", got ";
			if(i < got.size())
				std::cout << got[i];
			else
				std::cout << "none";
			if(!cs.read && i < writes.size())
				std::cout << " value 0x" << writes[i].second;
		}
		if(cs.read)
			for(std::uint32_t j = 0; j < PAGE && j < cs.count; j++)
				if(eng->md[0][j] != (expAddr[lastOn(j, cs.count)] ^ READ_TAG))
				{
					std::cout << "\n  md0[" << std::dec << j << "] expected 0x" << std::hex
						<< (expAddr[lastOn(j, cs.count)] ^ READ_TAG) << " got 0x" << eng->md[0][j];
					break;
				}
		std::cout << std::dec << std::endl;
		return false;
	}
}

int main()
{
	std::vector<Case> cases;
	// read: work RAM-H 0x06001000 to RAM0, add 1 (Bulletin #39's example)
	addCases(cases, SRC, ADD_1, 0, true);
	// write: RAM1 to work RAM-H 0x06002000, add 2: one long word per write (scu.cpp, _dmaToBus)
	addCases(cases, DST, ADD_2, 1, false);

	int failed = 0;
	for(const Case& c : cases)
		if(!runCase(c))
			failed++;
	std::cout << "SCU DSP DMA immediate count, both directions: " << cases.size() << " cases, " << failed << " failed"
		<< std::endl;
	return failed == 0 ? 0 : 1;
}
