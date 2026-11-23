/**
 *    Name:         differential.cpp
 *    Description:  Runs the SH-2 differential cases (exported by export-differential.mjs) against the native
 *                  SH-2: every 16-bit opcode, run for one step on N seeded random states, compared with
 *                  htmlsaturn's JS. Rebuilds the same states as the exporter: xorshift32 PRNG, 1 MB of flat
 *                  RAM per state, registers per (opcode, state), the instruction at 0x1000 and a NOP behind it.
 *                  Undefined code (PREF @Rn's, the only one in the cases) is counted and not compared (#163).
 *                  A delayed branch that runs its slot costs the native the slot's states more than htmlsaturn
 *                  (#172), and its expected cycles say so.
 *    Version:      0.1.2
 *    Created:      16-11-2026
 *    Modified:     23-11-2026
 *    Author:       Sebastian Toyos
 */
#include "bus.h"
#include "sh2/sh2.h"
#include "sh7604_codes.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace
{

// 1 MB of flat RAM, mirrored over the whole space, with a write log and undo stack.
class FlatBus : public saturn::Bus
{
public:
	std::array<uint8_t, 0x100000> ram{};
	std::vector<std::pair<uint32_t, uint8_t>> undo;
	std::vector<std::array<uint32_t, 3>> writes;   // [addr, size, value]

	uint8_t readByte(uint32_t a) override
	{
		return ram[a & 0xFFFFF];
	}
	uint16_t readWord(uint32_t a) override
	{
		return static_cast<uint16_t>((ram[a & 0xFFFFF] << 8) | ram[(a + 1) & 0xFFFFF]);
	}
	uint32_t readLong(uint32_t a) override
	{
		return (static_cast<uint32_t>(ram[a & 0xFFFFF]) << 24) | (ram[(a + 1) & 0xFFFFF] << 16) |
			(ram[(a + 2) & 0xFFFFF] << 8) | ram[(a + 3) & 0xFFFFF];
	}
	void writeByte(uint32_t a, uint8_t v) override
	{
		writes.push_back({a, 1, v});
		undo.push_back({a & 0xFFFFF, ram[a & 0xFFFFF]});
		ram[a & 0xFFFFF] = v;
	}
	void writeWord(uint32_t a, uint16_t v) override
	{
		writes.push_back({a, 2, v});
		undo.push_back({a & 0xFFFFF, ram[a & 0xFFFFF]});
		ram[a & 0xFFFFF] = static_cast<uint8_t>(v >> 8);
		undo.push_back({(a + 1) & 0xFFFFF, ram[(a + 1) & 0xFFFFF]});
		ram[(a + 1) & 0xFFFFF] = static_cast<uint8_t>(v);
	}
	void writeLong(uint32_t a, uint32_t v) override
	{
		writes.push_back({a, 4, v});
		undo.push_back({a & 0xFFFFF, ram[a & 0xFFFFF]});
		ram[a & 0xFFFFF] = static_cast<uint8_t>(v >> 24);
		undo.push_back({(a + 1) & 0xFFFFF, ram[(a + 1) & 0xFFFFF]});
		ram[(a + 1) & 0xFFFFF] = static_cast<uint8_t>(v >> 16);
		undo.push_back({(a + 2) & 0xFFFFF, ram[(a + 2) & 0xFFFFF]});
		ram[(a + 2) & 0xFFFFF] = static_cast<uint8_t>(v >> 8);
		undo.push_back({(a + 3) & 0xFFFFF, ram[(a + 3) & 0xFFFFF]});
		ram[(a + 3) & 0xFFFFF] = static_cast<uint8_t>(v);
	}
};

// xorshift32, as in export-differential.mjs.
struct Xorshift32
{
	uint32_t s;
	explicit Xorshift32(uint32_t seed) : s(seed ? seed : 1u) {}
	uint32_t next()
	{
		s ^= s << 13;
		s ^= s >> 17;
		s ^= s << 5;
		return s;
	}
};

struct Case
{
	uint32_t op;
	int n;
	uint32_t r[16];
	uint32_t sr, gbr, vbr, pr;
	int32_t macl, mach;
	uint32_t pc;
	int64_t cycles;
	int nwrites;
	std::vector<std::array<uint32_t, 3>> writes;
};

bool parse(const std::string& line, Case& c)
{
	std::istringstream in(line);
	std::string tok;
	if(!(in >> tok))
		return false;
	c.op = static_cast<uint32_t>(std::stoul(tok, nullptr, 16));
	if(!(in >> c.n))
		return false;
	for(int i = 0; i < 16; i++)
	{
		if(!(in >> tok))
			return false;
		c.r[i] = static_cast<uint32_t>(std::stoul(tok, nullptr, 16));
	}
	if(!(in >> tok))
		return false;
	c.sr = static_cast<uint32_t>(std::stoul(tok, nullptr, 16));
	if(!(in >> tok))
		return false;
	c.gbr = static_cast<uint32_t>(std::stoul(tok, nullptr, 16));
	if(!(in >> tok))
		return false;
	c.vbr = static_cast<uint32_t>(std::stoul(tok, nullptr, 16));
	if(!(in >> tok))
		return false;
	c.pr = static_cast<uint32_t>(std::stoul(tok, nullptr, 16));
	if(!(in >> tok))
		return false;
	c.macl = static_cast<int32_t>(std::stoul(tok, nullptr, 16));
	if(!(in >> tok))
		return false;
	c.mach = static_cast<int32_t>(std::stoul(tok, nullptr, 16));
	if(!(in >> tok))
		return false;
	c.pc = static_cast<uint32_t>(std::stoul(tok, nullptr, 16));
	if(!(in >> c.cycles))
		return false;
	if(!(in >> c.nwrites))
		return false;
	c.writes.resize(static_cast<size_t>(c.nwrites));
	for(int i = 0; i < c.nwrites; i++)
	{
		if(!(in >> tok))
			return false;
		c.writes[i][0] = static_cast<uint32_t>(std::stoul(tok, nullptr, 16));
		if(!(in >> c.writes[i][1]))
			return false;
		if(!(in >> tok))
			return false;
		c.writes[i][2] = static_cast<uint32_t>(std::stoul(tok, nullptr, 16));
	}
	return true;
}

// The slot the cases put behind every instruction: a NOP, 1 state (SH7604 manual, table 2.17, p.40).
const int64_t SLOT_NOP_CYCLES = 1;
// SR's T bit (2.1.3).
const uint32_t SR_T = 1;

// Whether `op` is a delayed branch that runs its slot from a state whose SR is `sr`: BRA, BSR, BRAF, BSRF, JMP, JSR,
// RTS and RTE always, BT/S when T is 1 and BF/S when T is 0 (table 2.16, p.39; table 2.17 for RTE). The native adds
// the slot's states to the branch's (#172); htmlsaturn, which exported the cases, charges the branch's alone, as
// the native did before. The manual gives each instruction its own states, the slot's included: the native follows
// it, and the cases' cycles are htmlsaturn's, so this is where the two are told apart.
bool slotRuns(uint16_t op, uint32_t sr)
{
	switch(op >> 12)
	{
		case 0xA: case 0xB: return true;                                   // BRA, BSR
		case 0x8:
			if((op & 0xFF00) == 0x8D00) return (sr & SR_T) != 0;          // BT/S
			if((op & 0xFF00) == 0x8F00) return (sr & SR_T) == 0;          // BF/S
			return false;
		case 0x0:
			if(op == 0x000B || op == 0x002B) return true;                  // RTS, RTE
			return (op & 0x00FF) == 0x0003 || (op & 0x00FF) == 0x0023;   // BSRF, BRAF
		case 0x4: return (op & 0x00FF) == 0x000B || (op & 0x00FF) == 0x002B;   // JSR, JMP
		default: return false;
	}
}

}

int main(int argc, char** argv)
{
	if(argc < 2)
	{
		std::fprintf(stderr, "Usage: test_sh2_differential <differential-cases.txt>\n");
		return 2;
	}
	std::ifstream file(argv[1]);
	if(!file)
	{
		std::fprintf(stderr, "Can't open %s\n", argv[1]);
		return 2;
	}

	static FlatBus bus;
	int ok = 0, bad = 0, shown = 0, undefinedSkipped = 0;
	std::map<uint32_t, int> failedByNibble;
	int curN = -1;
	uint32_t seed = 1;
	std::string line;
	while(std::getline(file, line))
	{
		if(line.empty() || line[0] == '#')
		{
			if(line[0] == '#')
			{
				// Parse seed from header: "states=N seed=S"
				size_t pos = line.find("seed=");
				if(pos != std::string::npos)
				{
					pos += 5;
					seed = static_cast<uint32_t>(std::stoul(line.substr(pos), nullptr, 10));
				}
			}
			continue;
		}
		Case c;
		if(!parse(line, c))
		{
			std::fprintf(stderr, "Bad line: %s\n", line.c_str());
			return 2;
		}

		// Undefined code is not compared: the native takes vector 4 there as the manual (4.5.3, p. 74) and the
		// console say, and htmlsaturn halts, so the exporter left out every such code but PREF @Rn's 16, which
		// sh2.js runs as a no-op and the console takes as undefined code (#161's disc, row 34; #163).
		if(sh7604::undefinedCode(static_cast<uint16_t>(c.op)))
		{
			undefinedSkipped++;
			continue;
		}

		// Rebuild RAM when n changes.
		if(c.n != curN)
		{
			curN = c.n;
			Xorshift32 fill((static_cast<uint32_t>(seed) + static_cast<uint32_t>(c.n)) * 0x9E3779B1u);   // Math.imul: a 32-bit wrap
			for(size_t i = 0; i < bus.ram.size(); i++)
				bus.ram[i] = static_cast<uint8_t>(fill.next() & 0xFF);
		}

		// Save the 4 bytes at 0x1000.
		uint8_t op0[4] = {bus.ram[0x1000], bus.ram[0x1001], bus.ram[0x1002], bus.ram[0x1003]};

		// Build registers from the PRNG.
		Xorshift32 next(((static_cast<uint32_t>(c.op) << 8) ^ static_cast<uint32_t>(c.n) ^ static_cast<uint32_t>(seed)) * 0x85EBCA6Bu);   // Math.imul: a 32-bit wrap
		saturn::Sh2 cpu(bus, "test");
		cpu.pc = 0x1000;
		for(int i = 0; i < 16; i++)
			cpu.r[i] = static_cast<int32_t>((next.next() & 0x000FFFFC) | 0x10000);
		cpu.sr = next.next() & 0x3F3;
		cpu.gbr = (next.next() & 0x000FFFFC) | 0x10000;
		cpu.vbr = (next.next() & 0x000FFFFC) | 0x10000;
		cpu.pr = (next.next() & 0x000FFFFC) | 0x10000;
		cpu.macl = static_cast<int32_t>(next.next());
		cpu.mach = static_cast<int32_t>(next.next());

		// Write the opcode and NOP.
		bus.ram[0x1000] = static_cast<uint8_t>(c.op >> 8);
		bus.ram[0x1001] = static_cast<uint8_t>(c.op & 0xFF);
		bus.ram[0x1002] = 0x00;
		bus.ram[0x1003] = 0x09;

		// Clear the write log and undo stack.
		bus.undo.clear();
		bus.writes.clear();

		const uint32_t srBefore = cpu.sr;
		int64_t c0 = cpu.cycles;
		cpu.step();
		int64_t c1 = cpu.cycles;

		// Compare.
		std::string why;
		char buf[160];
		for(int i = 0; i < 16 && why.empty(); i++)
			if(static_cast<uint32_t>(cpu.r[i]) != c.r[i])
			{
				std::snprintf(buf, sizeof buf, "r%d expected 0x%08x, got 0x%08x", i, c.r[i], static_cast<uint32_t>(cpu.r[i]));
				why = buf;
			}
		if(why.empty() && cpu.sr != c.sr)
		{
			std::snprintf(buf, sizeof buf, "sr expected 0x%08x, got 0x%08x", c.sr, cpu.sr);
			why = buf;
		}
		if(why.empty() && cpu.gbr != c.gbr)
		{
			std::snprintf(buf, sizeof buf, "gbr expected 0x%08x, got 0x%08x", c.gbr, cpu.gbr);
			why = buf;
		}
		if(why.empty() && cpu.vbr != c.vbr)
		{
			std::snprintf(buf, sizeof buf, "vbr expected 0x%08x, got 0x%08x", c.vbr, cpu.vbr);
			why = buf;
		}
		if(why.empty() && cpu.pr != c.pr)
		{
			std::snprintf(buf, sizeof buf, "pr expected 0x%08x, got 0x%08x", c.pr, cpu.pr);
			why = buf;
		}
		if(why.empty() && static_cast<uint32_t>(cpu.macl) != static_cast<uint32_t>(c.macl))
		{
			std::snprintf(buf, sizeof buf, "macl expected 0x%08x, got 0x%08x", static_cast<uint32_t>(c.macl), static_cast<uint32_t>(cpu.macl));
			why = buf;
		}
		if(why.empty() && static_cast<uint32_t>(cpu.mach) != static_cast<uint32_t>(c.mach))
		{
			std::snprintf(buf, sizeof buf, "mach expected 0x%08x, got 0x%08x", static_cast<uint32_t>(c.mach), static_cast<uint32_t>(cpu.mach));
			why = buf;
		}
		if(why.empty() && cpu.pc != c.pc)
		{
			std::snprintf(buf, sizeof buf, "pc expected 0x%08x, got 0x%08x", c.pc, cpu.pc);
			why = buf;
		}
		const int64_t cyclesExpected = c.cycles + (slotRuns(static_cast<uint16_t>(c.op), srBefore) ? SLOT_NOP_CYCLES : 0);
		if(why.empty() && (c1 - c0) != cyclesExpected)
		{
			std::snprintf(buf, sizeof buf, "cycles expected %lld, got %lld", static_cast<long long>(cyclesExpected), static_cast<long long>(c1 - c0));
			why = buf;
		}
		if(why.empty() && static_cast<int>(bus.writes.size()) != c.nwrites)
		{
			std::snprintf(buf, sizeof buf, "nwrites expected %d, got %zu", c.nwrites, bus.writes.size());
			why = buf;
		}
		if(why.empty())
			for(int i = 0; i < c.nwrites && why.empty(); i++)
			{
				if(i >= static_cast<int>(bus.writes.size()))
					break;
				if(bus.writes[i][0] != c.writes[i][0] || bus.writes[i][1] != c.writes[i][1] || bus.writes[i][2] != c.writes[i][2])
				{
					std::snprintf(buf, sizeof buf, "write[%d] expected 0x%08x/%u/0x%08x, got 0x%08x/%u/0x%08x",
						i, c.writes[i][0], c.writes[i][1], c.writes[i][2],
						bus.writes[i][0], bus.writes[i][1], bus.writes[i][2]);
					why = buf;
				}
			}

		if(why.empty())
			ok++;
		else
		{
			bad++;
			failedByNibble[c.op >> 12]++;
			if(shown++ < 25)
				std::printf("  op=0x%04x n=%d: %s\n", c.op, c.n, why.c_str());
		}

		// Restore RAM: undo changes newest first, then the opcode area.
		for(auto it = bus.undo.rbegin(); it != bus.undo.rend(); ++it)
			bus.ram[it->first] = it->second;
		bus.ram[0x1000] = op0[0];
		bus.ram[0x1001] = op0[1];
		bus.ram[0x1002] = op0[2];
		bus.ram[0x1003] = op0[3];
	}

	std::printf("\nSH-2 DIFFERENTIAL against htmlsaturn (native)\n  passed: %d   FAILED: %d   not compared (undefined code): %d\n",
		ok, bad, undefinedSkipped);
	if(bad)
	{
		std::printf("  failures by top nibble:");
		for(const auto& kv : failedByNibble)
			std::printf(" 0x%X(%d)", kv.first, kv.second);
		std::printf("\n");
	}
	return bad ? 1 : 0;
}
