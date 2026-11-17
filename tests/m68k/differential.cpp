/**
 *    Name:         differential.cpp
 *    Description:  Runs the 68000 differential cases (exported by export-differential.mjs) against the native
 *                  68000 core: every 16-bit opcode, run for one step on N seeded random states, compared with
 *                  htmlsaturn's JS. Rebuilds the same states as the exporter: xorshift32 PRNG, deterministic
 *                  pseudo-random memory reads, registers per (opcode, state), the instruction at pc.
 *    Version:      0.1.0
 *    Created:      17-11-2026
 *    Modified:     17-11-2026
 *    Author:       Sebastian Toyos
 */
#include "m68k_core/m68k_core.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace
{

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

class TestMemory : public saturn::M68kCore::Memory
{
public:
	std::unordered_map<uint32_t, uint8_t> memMap;
	std::vector<std::string> writes;

	TestMemory()
	{
		readByte = [this](uint32_t a) -> uint32_t
		{
			a &= 0xFFFFFF;
			auto it = memMap.find(a);
			if(it != memMap.end()) return it->second;
			// Deterministic pseudo-random byte: ((a * 2654435761) >>> 24) & 0xFF
			uint32_t p = a * 2654435761u;
			return (p >> 24) & 0xFF;
		};
		readWord = [this](uint32_t a) -> uint32_t
		{
			a &= 0xFFFFFF;
			return (readByte(a) << 8) | readByte(a + 1);
		};
		readLong = [this](uint32_t a) -> uint32_t
		{
			a &= 0xFFFFFF;
			return (readByte(a) << 24) | (readByte(a + 1) << 16) | (readByte(a + 2) << 8) | readByte(a + 3);
		};
		writeByte = [this](uint32_t a, uint32_t v)
		{
			a &= 0xFFFFFF;
			v &= 0xFF;
			memMap[a] = static_cast<uint8_t>(v);
			char buf[32];
			std::snprintf(buf, sizeof buf, "W1:%06x=%02x", a, v);
			writes.push_back(buf);
		};
		writeWord = [this](uint32_t a, uint32_t v)
		{
			a &= 0xFFFFFF;
			v &= 0xFFFF;
			memMap[a] = static_cast<uint8_t>(v >> 8);
			memMap[(a + 1) & 0xFFFFFF] = static_cast<uint8_t>(v & 0xFF);
			char buf[32];
			std::snprintf(buf, sizeof buf, "W2:%06x=%04x", a, v);
			writes.push_back(buf);
		};
		writeLong = [this](uint32_t a, uint32_t v)
		{
			a &= 0xFFFFFF;
			memMap[a] = static_cast<uint8_t>(v >> 24);
			memMap[(a + 1) & 0xFFFFFF] = static_cast<uint8_t>((v >> 16) & 0xFF);
			memMap[(a + 2) & 0xFFFFFF] = static_cast<uint8_t>((v >> 8) & 0xFF);
			memMap[(a + 3) & 0xFFFFFF] = static_cast<uint8_t>(v & 0xFF);
			char buf[32];
			std::snprintf(buf, sizeof buf, "W4:%06x=%08x", a, v);
			writes.push_back(buf);
		};
	}

	void clear()
	{
		memMap.clear();
		writes.clear();
	}
};

struct Case
{
	uint32_t op;
	uint32_t pc;
	uint32_t sr;
	uint32_t othersp;
	int32_t d[8];
	int32_t a[8];
	// Expected output
	std::string outcome;
	uint32_t outPc;
	uint32_t outSr;
	uint32_t outUsp;
	uint32_t outIsp;
	int stopped;
	int32_t outD[8];
	int32_t outA[8];
	int64_t cycles;
	std::string writes;
};

bool parse(const std::string& line, Case& c)
{
	std::istringstream in(line);
	std::string tok;
	
	// Input part
	if(!(in >> tok)) return false;
	c.op = static_cast<uint32_t>(std::stoul(tok, nullptr, 16));
	if(!(in >> tok)) return false;
	c.pc = static_cast<uint32_t>(std::stoul(tok, nullptr, 16));
	if(!(in >> tok)) return false;
	c.sr = static_cast<uint32_t>(std::stoul(tok, nullptr, 16));
	if(!(in >> tok)) return false;
	c.othersp = static_cast<uint32_t>(std::stoul(tok, nullptr, 16));
	
	for(int i = 0; i < 8; i++)
	{
		if(!(in >> tok)) return false;
		c.d[i] = static_cast<int32_t>(std::stoul(tok, nullptr, 16));
	}
	for(int i = 0; i < 8; i++)
	{
		if(!(in >> tok)) return false;
		c.a[i] = static_cast<int32_t>(std::stoul(tok, nullptr, 16));
	}
	
	// "=>"
	if(!(in >> tok) || tok != "=>") return false;
	
	// Output part
	if(!(in >> c.outcome)) return false;
	if(!(in >> tok)) return false;
	c.outPc = static_cast<uint32_t>(std::stoul(tok, nullptr, 16));
	if(!(in >> tok)) return false;
	c.outSr = static_cast<uint32_t>(std::stoul(tok, nullptr, 16));
	if(!(in >> tok)) return false;
	c.outUsp = static_cast<uint32_t>(std::stoul(tok, nullptr, 16));
	if(!(in >> tok)) return false;
	c.outIsp = static_cast<uint32_t>(std::stoul(tok, nullptr, 16));
	if(!(in >> c.stopped)) return false;
	
	for(int i = 0; i < 8; i++)
	{
		if(!(in >> tok)) return false;
		c.outD[i] = static_cast<int32_t>(std::stoul(tok, nullptr, 16));
	}
	for(int i = 0; i < 8; i++)
	{
		if(!(in >> tok)) return false;
		c.outA[i] = static_cast<int32_t>(std::stoul(tok, nullptr, 16));
	}
	if(!(in >> c.cycles)) return false;
	
	// Writes: rest of line
	std::getline(in, c.writes);
	// Trim leading space
	if(!c.writes.empty() && c.writes[0] == ' ')
		c.writes.erase(0, 1);
		
	return true;
}

} // namespace

static int run(int argc, char** argv)
{
	if(argc < 2)
	{
		std::fprintf(stderr, "Usage: test_m68k_differential <cases file>\n");
		return 2;
	}
	std::ifstream file(argv[1]);
	if(!file)
	{
		std::fprintf(stderr, "Can't open %s\n", argv[1]);
		return 2;
	}

	TestMemory mem;
	
	saturn::M68kCore::Mfp mfp;
	mfp.doInterrupts = []() { return 0; };
	mfp.getInterrupt = []() { return 30; };
	mfp.timerCycles = []() {};
	
	saturn::M68kCore::Bug bug;
	bug.say = [](const std::string&) {};
	bug.colFn = [](int) {};
	bug.info = [](const std::string&) {};
	
	saturn::M68kCore core(&mem, mfp, bug);
	core.setup();
	
	int ok = 0, bad = 0;
	std::map<std::string, int> failedByMnemonic;
	std::map<std::string, std::vector<std::string>> failedLines;
	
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
		
		// Rebuild state
		mem.clear();
		
		// Place opcode
		mem.memMap[c.pc & 0xFFFFFF] = static_cast<uint8_t>(c.op >> 8);
		mem.memMap[(c.pc + 1) & 0xFFFFFF] = static_cast<uint8_t>(c.op & 0xFF);
		
		// Set snapshot
		saturn::M68kCore::SnapshotRegs snap;
		snap.pc = c.pc;
		snap.sr = c.sr;
		for(int i = 0; i < 8; i++)
		{
			snap.regs[i] = c.d[i];
			snap.regs[i + 8] = c.a[i];
		}
		snap.othersp = c.othersp;
		core.setSnapshotRegs(snap);
		
		// Ensure not stopped
		core.getRegs().stopped = false;
		
		// Run one instruction
		int64_t before = core.getRowCycleCount();
		core.setRowCycles(static_cast<int>(before + 1));
		
		std::string outcome = "OK";
		try
		{
			core.runCode();
		}
		catch(const saturn::M68kCore::FatalError& e)
		{
			outcome = "X:" + e.message;
		}
		catch(const saturn::M68kCore::Exception23& e)
		{
			outcome = "X:Exception23 " + std::to_string(e.num);
		}
		catch(const std::exception& e)
		{
			outcome = std::string("X:") + e.what();
		}
		
		for(auto& ch : outcome) if(ch == ' ' || ch == '	') ch = '_';   // one token, as the exporter
		int64_t after = core.getRowCycleCount();
		int64_t cycles = after + 1;
		
		// Read regs
		auto& regs = core.getRegs();
		
		uint32_t outSr = (regs.t ? 1 : 0) << 15 | (regs.s ? 1 : 0) << 13 | (regs.intmask << 8) |
			((regs.x ? 1 : 0) << 4) | ((regs.n ? 1 : 0) << 3) | ((regs.z ? 1 : 0) << 2) |
			((regs.v ? 1 : 0) << 1) | (regs.c ? 1 : 0);
			
		int stopped = regs.stopped ? 1 : 0;
		
		std::string writesStr = mem.writes.empty() ? "-" : "";
		if(!mem.writes.empty())
		{
			for(size_t i = 0; i < mem.writes.size(); i++)
			{
				if(i > 0) writesStr += ",";
				writesStr += mem.writes[i];
			}
		}
		
		// Compare
		std::string why;
		char buf[256];
		
		if(outcome != c.outcome)
		{
			std::snprintf(buf, sizeof buf, "outcome expected %s, got %s", c.outcome.c_str(), outcome.c_str());
			why = buf;
		}
		if(why.empty() && regs.pc != c.outPc)
		{
			std::snprintf(buf, sizeof buf, "pc expected 0x%08x, got 0x%08x", c.outPc, regs.pc);
			why = buf;
		}
		if(why.empty() && outSr != c.outSr)
		{
			std::snprintf(buf, sizeof buf, "sr expected 0x%08x, got 0x%08x", c.outSr, outSr);
			why = buf;
		}
		if(why.empty() && regs.usp != c.outUsp)
		{
			std::snprintf(buf, sizeof buf, "usp expected 0x%08x, got 0x%08x", c.outUsp, regs.usp);
			why = buf;
		}
		if(why.empty() && regs.isp != c.outIsp)
		{
			std::snprintf(buf, sizeof buf, "isp expected 0x%08x, got 0x%08x", c.outIsp, regs.isp);
			why = buf;
		}
		if(why.empty() && stopped != c.stopped)
		{
			std::snprintf(buf, sizeof buf, "stopped expected %d, got %d", c.stopped, stopped);
			why = buf;
		}
		for(int i = 0; i < 8 && why.empty(); i++)
		{
			if(regs.d[i] != c.outD[i])
			{
				std::snprintf(buf, sizeof buf, "d%d expected 0x%08x, got 0x%08x", i, static_cast<uint32_t>(c.outD[i]), static_cast<uint32_t>(regs.d[i]));
				why = buf;
			}
		}
		for(int i = 0; i < 8 && why.empty(); i++)
		{
			if(regs.a[i] != c.outA[i])
			{
				std::snprintf(buf, sizeof buf, "a%d expected 0x%08x, got 0x%08x", i, static_cast<uint32_t>(c.outA[i]), static_cast<uint32_t>(regs.a[i]));
				why = buf;
			}
		}
		if(why.empty() && cycles != c.cycles)
		{
			std::snprintf(buf, sizeof buf, "cycles expected %lld, got %lld", static_cast<long long>(c.cycles), static_cast<long long>(cycles));
			why = buf;
		}
		if(why.empty() && writesStr != c.writes)
		{
			std::snprintf(buf, sizeof buf, "writes expected %s, got %s", c.writes.c_str(), writesStr.c_str());
			why = buf;
		}
		
		if(why.empty())
		{
			ok++;
		}
		else
		{
			bad++;
			std::string mnem = "OP:" + std::to_string(c.op);
			if(!core.iTab.empty() && c.op < core.iTab.size())
			{
				if(!core.iTab[c.op].mn.empty())
					mnem = core.iTab[c.op].mn;
			}
			failedByMnemonic[mnem]++;
			if(failedLines[mnem].size() < 3)
				failedLines[mnem].push_back(line + " | " + why);
		}
	}
	
	std::printf("\n68000 DIFFERENTIAL against htmlsaturn (native)\n  passed: %d   FAILED: %d\n", ok, bad);
	if(bad)
	{
		std::printf("  failures by mnemonic:\n");
		// Sort by count desc, take top 40
		std::vector<std::pair<std::string, int>> sorted;
		for(const auto& kv : failedByMnemonic)
			sorted.push_back(kv);
		std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
		
		for(size_t i = 0; i < sorted.size() && i < 40; i++)
		{
			std::printf("  %s (%d)\n", sorted[i].first.c_str(), sorted[i].second);
			for(const auto& l : failedLines[sorted[i].first])
				std::printf("    %s\n", l.c_str());
		}
	}
	
	return bad ? 1 : 0;
}

int main(int argc, char** argv)
{
	// anything the core throws outside a case (setup, the snapshot) is reported, not a silent abort
	try { return run(argc, argv); }
	catch(const saturn::M68kCore::FatalError& e) { std::fprintf(stderr, "FatalError %d: %s\n", e.error, e.message.c_str()); }
	catch(const saturn::M68kCore::Exception23& e) { std::fprintf(stderr, "Exception23 %d\n", e.num); }
	catch(const std::exception& e) { std::fprintf(stderr, "exception: %s\n", e.what()); }
	return 2;
}
