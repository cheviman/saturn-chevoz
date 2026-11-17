/**
 *    Name:         oracle.cpp
 *    Description:  Runs the SH-2 oracle's cases (exported by export-oracle.mjs) against the native
 *                  SH-2: one instruction from a given state, compared with what the reference
 *                  pseudocode expects. Same harness as htmlsaturn's diag/sh2-oracle.mjs: 1 MB of
 *                  flat RAM, the instruction at 0x1000 and a NOP behind it for a delay slot.
 *    Version:      0.1.0
 *    Created:      16-11-2026
 *    Modified:     16-11-2026
 *    Author:       Sebastian Toyos
 */
#include "bus.h"
#include "sh2/sh2.h"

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

// 1 MB of flat RAM, mirrored over the whole space, as the oracle's fakeBus.
class FlatBus : public saturn::Bus
{
public:
	std::array<uint8_t, 0x100000> ram{};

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
		ram[a & 0xFFFFF] = v;
	}
	void writeWord(uint32_t a, uint16_t v) override
	{
		ram[a & 0xFFFFF] = static_cast<uint8_t>(v >> 8);
		ram[(a + 1) & 0xFFFFF] = static_cast<uint8_t>(v);
	}
	void writeLong(uint32_t a, uint32_t v) override
	{
		ram[a & 0xFFFFF] = static_cast<uint8_t>(v >> 24);
		ram[(a + 1) & 0xFFFFF] = static_cast<uint8_t>(v >> 16);
		ram[(a + 2) & 0xFFFFF] = static_cast<uint8_t>(v >> 8);
		ram[(a + 3) & 0xFFFFF] = static_cast<uint8_t>(v);
	}
};

// What each case checks (see export-oracle.mjs): bits 0-15 the registers, then T, MACL, MACH and
// MACH's low 16 bits only.
constexpr uint32_t CHECK_T = 1u << 16;
constexpr uint32_t CHECK_MACL = 1u << 17;
constexpr uint32_t CHECK_MACH = 1u << 18;
constexpr uint32_t CHECK_MACH16 = 1u << 19;

struct Case
{
	uint32_t op, sr, macl, mach;
	uint32_t r[16];
	uint32_t mask;
	uint32_t e[16];
	uint32_t et, emacl, emach;
	uint32_t m1a, m1v, m2a, m2v;
	std::string name;
};

bool parse(const std::string& line, Case& c)
{
	std::istringstream in(line);
	std::vector<uint32_t> v;
	std::string tok;
	for(int i = 0; i < 44 && in >> tok; i++)
		v.push_back(static_cast<uint32_t>(std::stoul(tok, nullptr, 16)));
	if(v.size() != 44 || !(in >> c.name))
		return false;
	size_t k = 0;
	c.op = v[k++]; c.sr = v[k++]; c.macl = v[k++]; c.mach = v[k++];
	for(int i = 0; i < 16; i++)
		c.r[i] = v[k++];
	c.mask = v[k++];
	for(int i = 0; i < 16; i++)
		c.e[i] = v[k++];
	c.et = v[k++]; c.emacl = v[k++]; c.emach = v[k++];
	c.m1a = v[k++]; c.m1v = v[k++]; c.m2a = v[k++]; c.m2v = v[k++];
	return true;
}

}

int main(int argc, char** argv)
{
	if(argc < 2)
	{
		std::fprintf(stderr, "Usage: test_sh2_oracle <oracle-cases.txt>\n");
		return 2;
	}
	std::ifstream file(argv[1]);
	if(!file)
	{
		std::fprintf(stderr, "Can't open %s\n", argv[1]);
		return 2;
	}

	// Static: 1 MB doesn't fit on the default stack of Windows.
	static FlatBus bus;
	int ok = 0, bad = 0, shown = 0;
	std::map<std::string, int> failedByInstr;
	std::string line;
	while(std::getline(file, line))
	{
		if(line.empty() || line[0] == '#')
			continue;
		Case c;
		if(!parse(line, c))
		{
			std::fprintf(stderr, "Bad line: %s\n", line.c_str());
			return 2;
		}

		if(c.m1a)
			bus.writeLong(c.m1a, c.m1v);
		if(c.m2a)
			bus.writeLong(c.m2a, c.m2v);
		saturn::Sh2 cpu(bus, "test");
		cpu.pc = 0x1000;
		for(int i = 0; i < 16; i++)
			cpu.r[i] = static_cast<int32_t>(c.r[i]);
		cpu.sr = c.sr;
		cpu.macl = static_cast<int32_t>(c.macl);
		cpu.mach = static_cast<int32_t>(c.mach);
		bus.writeWord(0x1000, static_cast<uint16_t>(c.op));
		bus.writeWord(0x1002, 0x0009);   // NOP in case there is a delay slot
		cpu.step();

		std::string why;
		char buf[160];
		for(int i = 0; i < 16 && why.empty(); i++)
			if((c.mask & (1u << i)) && static_cast<uint32_t>(cpu.r[i]) != c.e[i])
			{
				std::snprintf(buf, sizeof buf, "r%d expected 0x%08x, got 0x%08x", i, c.e[i], static_cast<uint32_t>(cpu.r[i]));
				why = buf;
			}
		if(why.empty() && (c.mask & CHECK_T) && (cpu.sr & 1u) != c.et)
		{
			std::snprintf(buf, sizeof buf, "T expected %u, got %u", c.et, cpu.sr & 1u);
			why = buf;
		}
		if(why.empty() && (c.mask & CHECK_MACL) && static_cast<uint32_t>(cpu.macl) != c.emacl)
		{
			std::snprintf(buf, sizeof buf, "macl expected 0x%08x, got 0x%08x", c.emacl, static_cast<uint32_t>(cpu.macl));
			why = buf;
		}
		if(why.empty() && (c.mask & CHECK_MACH) && static_cast<uint32_t>(cpu.mach) != c.emach)
		{
			std::snprintf(buf, sizeof buf, "mach expected 0x%08x, got 0x%08x", c.emach, static_cast<uint32_t>(cpu.mach));
			why = buf;
		}
		if(why.empty() && (c.mask & CHECK_MACH16) && (static_cast<uint32_t>(cpu.mach) & 0xFFFFu) != c.emach)
		{
			std::snprintf(buf, sizeof buf, "mach16 expected 0x%04x, got 0x%04x", c.emach, static_cast<uint32_t>(cpu.mach) & 0xFFFFu);
			why = buf;
		}

		if(why.empty())
			ok++;
		else
		{
			bad++;
			failedByInstr[c.name.substr(0, c.name.find('_'))]++;
			if(shown++ < 25)
				std::printf("  %s: %s\n", c.name.c_str(), why.c_str());
		}
	}

	std::printf("\nSH-2 ORACLE against the reference pseudocode (native)\n  passed: %d   FAILED: %d\n", ok, bad);
	if(bad)
	{
		std::printf("  instructions with at least one failure:");
		for(const auto& kv : failedByInstr)
			std::printf(" %s(%d)", kv.first.c_str(), kv.second);
		std::printf("\n");
	}
	return bad ? 1 : 0;
}
