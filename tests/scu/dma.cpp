/**
 *    Name:         dma.cpp
 *    Description:  SCU DSP DMA against htmlsaturn (the cases come from export-dma.mjs): the hold DMAs
 *                  DMA05-DMA08, which were empty stubs before #10, and as the control DMA01-04 and a
 *                  program with no DMA; the bus log, Data RAM and registers htmlsaturn left are the
 *                  reference, compared access by access, word by word and register by register. Eight cases are
 *                  left out on purpose: data RAM to the bus with the count from data RAM at add 2, which htmlsaturn
 *                  steps twice as far (#197; tests/scu/dma_step.cpp judges them against the manual), and work RAM-H
 *                  to data RAM at add 1, which htmlsaturn reads again and again from one address (#213;
 *                  tests/scu/dma_read.cpp).
 *    Version:      0.2.1
 *    Created:      20-11-2026
 *    Modified:     09-12-2026
 *    Author:       Sebastian Toyos
 */
#include "scu/scu.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace
{
	// the bus both sides give the DSP: a read of address a returns a ^ BUS_PATTERN (format.md)
	constexpr std::uint32_t BUS_PATTERN = 0x5A5A5A5Au;
	// the Program Control Port and its EX bit 16, which starts the program at PC 0 (format.md)
	constexpr std::uint32_t PCP_PORT = 0x80u;
	constexpr std::uint32_t PCP_EX_START = 0x10000u;
	// the longest program is 3 instructions, so 16 steps is enough (format.md)
	constexpr int MAX_STEPS = 16;
	// 48-bit registers (ac, p, alu, mul) are compared on their low 48 bits (format.md, scu.h)
	constexpr std::uint64_t MASK48 = 0xFFFFFFFFFFFFULL;
	// Data RAM: 4 banks of 64 32-bit words (format.md, scu.h)
	constexpr int BANKS = 4;
	constexpr int BANK_WORDS = 64;
	// Program RAM: 256 32-bit words (format.md, scu.h)
	constexpr int PROGRAM_WORDS = 256;
	// a 32-bit value is 8 hex digits (format.md)
	constexpr size_t WORD_HEX_LEN = 8u;
	// a 48-bit value is 12 hex digits (format.md)
	constexpr size_t REG48_HEX_LEN = 12u;
	// a 32-bit register value: a word's digits
	constexpr size_t REG32_HEX_LEN = WORD_HEX_LEN;
	// the 24 final registers, in the order format.md's G lines carry them
	constexpr int G_COUNT = 24;
	// the maximum value for a 32-bit field (format.md)
	constexpr std::uint64_t MAX32 = 0xFFFFFFFFULL;
	// the last Program RAM address (format.md, scu.h)
	constexpr std::uint64_t MAX_PROG_ADDR = static_cast<std::uint64_t>(PROGRAM_WORDS - 1);
	// hex digits of a Data RAM bank line: 64 words of 8 digits (format.md)
	constexpr size_t BANK_HEX_LEN = static_cast<size_t>(BANK_WORDS) * WORD_HEX_LEN;

	// The cases where the native leaves htmlsaturn on purpose.
	// #197: DMA04 and DMA08, data RAM to the bus with the count from data RAM, at add 2. scu.js steps WA0 by add there
	// and by add / 2 with the immediate count; the SCU manual gives both forms one text (pp. 133, 135), and the native
	// steps both one way (scu.cpp, _dmaToBus).
	// #213: DMA01, 03, 05 and 07, work RAM-H to data RAM at add 1. scu.js steps RA0 by add / 2, so it reads one address
	// again and again; the bulletin's item 16 gives add 1, one long word (scu.cpp, _dmaReadStep).
	const char* const DEPARTS[] = {"DMA04_abus_add2", "DMA04_wramh_add2", "DMA08_abus_add2", "DMA08_wramh_add2",
		"DMA01_wramh_add1", "DMA03_wramh_add1", "DMA05_wramh_add1", "DMA07_wramh_add1"};
	constexpr int DEPARTS_COUNT = static_cast<int>(sizeof(DEPARTS) / sizeof(DEPARTS[0]));

	bool departs(const std::string& name)
	{
		for(const char* d : DEPARTS)
			if(name == d)
				return true;
		return false;
	}

	struct Access
	{
		char kind;
		std::uint32_t addr;
		std::uint32_t value;
	};

	struct CaseData
	{
		std::string name;
		std::uint32_t ra0 = 0;
		std::uint32_t wa0 = 0;
		std::uint32_t ct[BANKS] = {0, 0, 0, 0};
		std::array<std::array<std::uint32_t, BANK_WORDS>, BANKS> md{};
		std::array<std::uint32_t, PROGRAM_WORDS> programRam{};
		std::vector<Access> bus;
		std::array<std::array<std::uint32_t, BANK_WORDS>, BANKS> finalMd{};
		bool haveBank[BANKS] = {false, false, false, false};
		std::vector<std::string> gRegs;
		std::vector<std::uint64_t> gVals;
		bool haveG[G_COUNT] = {};
	};

	// parses a hex string into a uint64_t; returns false on non-hex characters
	bool parseHex(const std::string& s, std::uint64_t& out)
	{
		if(s.empty())
			return false;
		std::uint64_t v = 0;
		for(char c : s)
		{
			int d;
			if(c >= '0' && c <= '9') d = c - '0';
			else if(c >= 'a' && c <= 'f') d = c - 'a' + 10;
			else if(c >= 'A' && c <= 'F') d = c - 'A' + 10;
			else return false;
			v = (v << 4) | static_cast<std::uint64_t>(d);
		}
		out = v;
		return true;
	}

	// parses a bank line (64 words of 8 hex digits) into the words; false on wrong length or non-hex
	bool parseBank(const std::string& hex, std::array<std::uint32_t, BANK_WORDS>& out)
	{
		if(hex.size() != BANK_HEX_LEN)
			return false;
		for(int i = 0; i < BANK_WORDS; i++)
		{
			std::uint64_t v;
			std::string word = hex.substr(i * WORD_HEX_LEN, WORD_HEX_LEN);
			if(!parseHex(word, v) || v > MAX32)
				return false;
			out[i] = static_cast<std::uint32_t>(v);
		}
		return true;
	}

	bool isRegName(const std::string& s)
	{
		return s == "ra0" || s == "wa0" || s == "ct0" || s == "ct1" || s == "ct2" || s == "ct3";
	}

	int gRegIndex(const std::string& s)
	{
		if(s == "pcp") return 0;
		if(s == "pc") return 1;
		if(s == "top") return 2;
		if(s == "lop") return 3;
		if(s == "jmpaddr") return 4;
		if(s == "delayed") return 5;
		if(s == "dataRamPage") return 6;
		if(s == "dataRamReadAddress") return 7;
		if(s == "ct0") return 8;
		if(s == "ct1") return 9;
		if(s == "ct2") return 10;
		if(s == "ct3") return 11;
		if(s == "rx") return 12;
		if(s == "ry") return 13;
		if(s == "ac") return 14;
		if(s == "p") return 15;
		if(s == "alu") return 16;
		if(s == "mul") return 17;
		if(s == "incflg0") return 18;
		if(s == "incflg1") return 19;
		if(s == "incflg2") return 20;
		if(s == "incflg3") return 21;
		if(s == "ra0") return 22;
		if(s == "wa0") return 23;
		return -1;
	}

	// the 48-bit registers, whose values are up to 12 hex digits (format.md)
	bool isReg48(const std::string& s)
	{
		return s == "ac" || s == "p" || s == "alu" || s == "mul";
	}

	std::uint64_t nativeRegValue(const saturn::ScuDspEngine& d, const std::string& name)
	{
		if(name == "pcp") return static_cast<std::uint64_t>(d.pcp);
		if(name == "pc") return static_cast<std::uint64_t>(d.pc);
		if(name == "top") return static_cast<std::uint64_t>(d.top);
		if(name == "lop") return static_cast<std::uint64_t>(d.lop);
		if(name == "jmpaddr") return static_cast<std::uint64_t>(static_cast<std::uint32_t>(d.jmpaddr));
		if(name == "delayed") return d.delayed ? 1u : 0u;
		if(name == "dataRamPage") return static_cast<std::uint64_t>(d.dataRamPage);
		if(name == "dataRamReadAddress") return static_cast<std::uint64_t>(d.dataRamReadAddress);
		if(name == "ct0") return static_cast<std::uint64_t>(d.ct[0]);
		if(name == "ct1") return static_cast<std::uint64_t>(d.ct[1]);
		if(name == "ct2") return static_cast<std::uint64_t>(d.ct[2]);
		if(name == "ct3") return static_cast<std::uint64_t>(d.ct[3]);
		if(name == "rx") return static_cast<std::uint32_t>(d.rx);
		if(name == "ry") return static_cast<std::uint32_t>(d.ry);
		if(name == "ac") return d.ac & MASK48;
		if(name == "p") return d.p & MASK48;
		if(name == "alu") return d.alu & MASK48;
		if(name == "mul") return d.mul & MASK48;
		if(name == "incflg0") return d.incFlg[0] ? 1u : 0u;
		if(name == "incflg1") return d.incFlg[1] ? 1u : 0u;
		if(name == "incflg2") return d.incFlg[2] ? 1u : 0u;
		if(name == "incflg3") return d.incFlg[3] ? 1u : 0u;
		if(name == "ra0") return static_cast<std::uint64_t>(d.ra0);
		if(name == "wa0") return static_cast<std::uint64_t>(d.wa0);
		return 0;
	}

	// runs one case on the native engine and compares it with the htmlsaturn reference;
	// prints the case's line and returns true when it differs
	bool runCase(const CaseData& c)
	{
		auto d = std::make_unique<saturn::ScuDspEngine>();
		std::vector<Access> log;
		d->connectBus(
			[&log](std::uint32_t a) {
				const std::uint32_t v = a ^ BUS_PATTERN;
				log.push_back({'R', a, v});
				return v;
			},
			[&log](std::uint32_t a, std::uint32_t v) {
				log.push_back({'W', a, v});
			},
			// a 16-bit B-bus write: no case writes to the B-bus, so one here is a difference
			[&log](std::uint32_t a, std::uint16_t v) {
				log.push_back({'H', a, v});
			});
		d->ra0 = c.ra0;
		d->wa0 = c.wa0;
		for(int k = 0; k < BANKS; k++)
			d->ct[k] = c.ct[k];
		for(int b = 0; b < BANKS; b++)
			for(int i = 0; i < BANK_WORDS; i++)
				d->md[b][i] = c.md[b][i];
		for(int i = 0; i < PROGRAM_WORDS; i++)
			d->programRam[i] = c.programRam[i];
		d->writeRegister(PCP_PORT, PCP_EX_START);
		d->execute(MAX_STEPS);

		int diff = 0;
		std::string first;

		// 1. the bus log against the B lines, index by index up to the longer of the two
		size_t nBus = c.bus.size() > log.size() ? c.bus.size() : log.size();
		for(size_t i = 0; i < nBus; i++)
		{
			bool same;
			if(i < c.bus.size() && i < log.size())
			{
				const Access& e = c.bus[i];
				const Access& n = log[i];
				same = (e.kind == n.kind) && (e.addr == n.addr) && (e.value == n.value);
			}
			else
			{
				same = false;
			}
			if(!same)
			{
				if(diff == 0)
				{
					std::ostringstream o;
					o << "bus " << i << ": ";
					if(i < c.bus.size())
						o << "htmlsaturn " << c.bus[i].kind << " " << std::hex << c.bus[i].addr << " " << c.bus[i].value;
					else
						o << "htmlsaturn none";
					o << ", ";
					if(i < log.size())
						o << "native " << log[i].kind << " " << std::hex << log[i].addr << " " << log[i].value;
					else
						o << "native none";
					first = o.str();
				}
				diff++;
			}
		}

		// 2. the Data RAM: bank 0..3, word 0..63, each word that differs is one
		for(int b = 0; b < BANKS; b++)
		{
			for(int i = 0; i < BANK_WORDS; i++)
			{
				if(c.finalMd[b][i] != d->md[b][i])
				{
					if(diff == 0)
					{
						std::ostringstream o;
						o << "md[" << b << "][" << i << "]: htmlsaturn " << std::hex << c.finalMd[b][i]
							<< ", native " << d->md[b][i];
						first = o.str();
					}
					diff++;
				}
			}
		}

		// 3. the registers, in the G lines' order
		for(size_t i = 0; i < c.gRegs.size(); i++)
		{
			std::uint64_t nv = nativeRegValue(*d, c.gRegs[i]);
			if(c.gVals[i] != nv)
			{
				if(diff == 0)
				{
					std::ostringstream o;
					o << c.gRegs[i] << ": htmlsaturn " << std::hex << c.gVals[i] << ", native " << nv;
					first = o.str();
				}
				diff++;
			}
		}

		if(diff == 0)
		{
			std::printf("%s: same\n", c.name.c_str());
			return false;
		}
		else
		{
			std::printf("%s: %d differ, first: %s\n", c.name.c_str(), diff, first.c_str());
			return true;
		}
	}

} // anonymous namespace

int main(int argc, char** argv)
{
	if(argc < 2)
	{
		std::cerr << "Usage: " << argv[0] << " <case file from export-dma.mjs>" << std::endl;
		return 2;
	}
	std::ifstream in(argv[1]);
	if(!in)
	{
		std::cerr << "can't read " << argv[1] << std::endl;
		return 2;
	}

	std::vector<CaseData> cases;
	bool inCase = false;
	CaseData cur;
	int lineNum = 0;

	auto failLine = [&](int n, const std::string& what) {
		std::cerr << "line " << n << ": " << what << std::endl;
		return 2;
	};

	std::string line;
	while(std::getline(in, line))
	{
		lineNum++;
		if(line.empty() || line[0] == '#') continue;
		std::istringstream s(line);
		char kind;
		s >> kind;

		if(kind == 'C')
		{
			if(inCase)
				return failLine(lineNum, "C inside a case");
			std::string name;
			s >> name;
			if(name.empty() || s.peek() != EOF)
				return failLine(lineNum, "bad C line");
			inCase = true;
			cur = CaseData();
			cur.name = name;
		}
		else if(kind == 'I')
		{
			if(!inCase)
				return failLine(lineNum, "I outside a case");
			std::string reg, hex;
			s >> reg >> hex;
			if(s.fail() || s.peek() != EOF)
				return failLine(lineNum, "bad I line");
			if(!isRegName(reg))
				return failLine(lineNum, "I unknown register");
			std::uint64_t v;
			if(!parseHex(hex, v) || v > MAX32)
				return failLine(lineNum, "I bad value");
			std::uint32_t val = static_cast<std::uint32_t>(v);
			if(reg == "ra0") cur.ra0 = val;
			else if(reg == "wa0") cur.wa0 = val;
			else if(reg == "ct0") cur.ct[0] = val;
			else if(reg == "ct1") cur.ct[1] = val;
			else if(reg == "ct2") cur.ct[2] = val;
			else if(reg == "ct3") cur.ct[3] = val;
		}
		else if(kind == 'M')
		{
			if(!inCase)
				return failLine(lineNum, "M outside a case");
			int bank;
			std::string hex;
			s >> bank >> hex;
			if(s.fail() || s.peek() != EOF)
				return failLine(lineNum, "bad M line");
			if(bank < 0 || bank >= BANKS)
				return failLine(lineNum, "M bank out of range");
			if(!parseBank(hex, cur.md[bank]))
				return failLine(lineNum, "M bad bank data");
		}
		else if(kind == 'P')
		{
			if(!inCase)
				return failLine(lineNum, "P outside a case");
			std::string addrHex, wordHex;
			s >> addrHex >> wordHex;
			if(s.fail() || s.peek() != EOF)
				return failLine(lineNum, "bad P line");
			std::uint64_t a;
			if(!parseHex(addrHex, a) || a > MAX_PROG_ADDR)
				return failLine(lineNum, "P address out of range");
			int addr = static_cast<int>(a);
			if(wordHex.size() != WORD_HEX_LEN)
				return failLine(lineNum, "P wrong length");
			std::uint64_t v;
			if(!parseHex(wordHex, v) || v > MAX32)
				return failLine(lineNum, "P bad value");
			cur.programRam[addr] = static_cast<std::uint32_t>(v);
		}
		else if(kind == 'B')
		{
			if(!inCase)
				return failLine(lineNum, "B outside a case");
			char rw;
			std::string addrHex, valHex;
			s >> rw >> addrHex >> valHex;
			if(s.fail() || s.peek() != EOF)
				return failLine(lineNum, "bad B line");
			if(rw != 'R' && rw != 'W')
				return failLine(lineNum, "B not R or W");
			std::uint64_t a, v;
			if(!parseHex(addrHex, a) || a > MAX32)
				return failLine(lineNum, "B bad address");
			if(!parseHex(valHex, v) || v > MAX32)
				return failLine(lineNum, "B bad value");
			cur.bus.push_back({rw, static_cast<std::uint32_t>(a), static_cast<std::uint32_t>(v)});
		}
		else if(kind == 'D')
		{
			if(!inCase)
				return failLine(lineNum, "D outside a case");
			int bank;
			std::string hex;
			s >> bank >> hex;
			if(s.fail() || s.peek() != EOF)
				return failLine(lineNum, "bad D line");
			if(bank < 0 || bank >= BANKS)
				return failLine(lineNum, "D bank out of range");
			if(!parseBank(hex, cur.finalMd[bank]))
				return failLine(lineNum, "D bad bank data");
			cur.haveBank[bank] = true;
		}
		else if(kind == 'G')
		{
			if(!inCase)
				return failLine(lineNum, "G outside a case");
			std::string reg, hex;
			s >> reg >> hex;
			if(s.fail() || s.peek() != EOF)
				return failLine(lineNum, "bad G line");
			int idx = gRegIndex(reg);
			if(idx < 0)
				return failLine(lineNum, "G unknown register");
			if(cur.haveG[idx])
				return failLine(lineNum, "G " + reg + " given twice");
			cur.haveG[idx] = true;
			size_t maxLen = isReg48(reg) ? REG48_HEX_LEN : REG32_HEX_LEN;
			if(hex.size() > maxLen)
				return failLine(lineNum, "G value too long");
			std::uint64_t v;
			if(!parseHex(hex, v))
				return failLine(lineNum, "G bad value");
			cur.gRegs.push_back(reg);
			cur.gVals.push_back(v);
		}
		else if(kind == 'E')
		{
			if(!inCase)
				return failLine(lineNum, "E outside a case");
			if(s.peek() != EOF)
				return failLine(lineNum, "bad E line");
			for(int b = 0; b < BANKS; b++)
				if(!cur.haveBank[b])
					return failLine(lineNum, "E without all four D banks");
			if(static_cast<int>(cur.gRegs.size()) != G_COUNT)
				return failLine(lineNum, "E without all 24 G registers");
			cases.push_back(std::move(cur));
			inCase = false;
		}
		else
		{
			return failLine(lineNum, "unknown record");
		}
	}

	if(inCase)
	{
		std::cerr << "line " << (lineNum + 1) << ": the file ends inside a case" << std::endl;
		return 2;
	}

	int totalCases = static_cast<int>(cases.size());
	int differCases = 0;
	int departCases = 0;
	for(const auto& c : cases)
	{
		if(departs(c.name))
		{
			std::printf("%s: left out, the native departs from htmlsaturn here (#197, #213)\n", c.name.c_str());
			departCases++;
			continue;
		}
		if(runCase(c))
			differCases++;
	}

	std::printf("SCU DSP DMA against htmlsaturn: %d cases, %d differ, %d left out (#197, #213)\n", totalCases,
		differCases, departCases);
	// a file with nothing to compare is not a pass, nor one without every case the list leaves out (a stale list)
	return (differCases == 0 && totalCases > departCases && departCases == DEPARTS_COUNT) ? 0 : 1;
}
