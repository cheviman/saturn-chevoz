/**
 *    Name:         counted_wait.cpp
 *    Description:  Sh2::runCounted (#372): a wait that polls FTCSR and counts its looks with DT has its whole passes taken in
 *                  one go, and leaves the CPU as running them does. The same program runs twice in segments of the
 *                  same lengths, as stepsBlock runs it, with and without the jump, the other CPU's input capture
 *                  landing between segments; registers, PC, cycles, FRT, the trail of PCs and the idle proof's snapshot
 *                  are compared after every segment. The control: the jump has to save most of the steps of the wait
 *                  Janus's slave runs, and none of the loops that aren't one (a count that polls FRC, one that polls memory,
 *                  one that reads its count, one that counts by 2).
 *    Version:      0.1.0
 *    Created:      27-12-2026
 *    Modified:     27-12-2026
 *    Author:       Sebastian Toyos
 */
#include "bus.h"
#include "sh2/sh2.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <random>
#include <string>

namespace
{

// 64 KB of flat RAM, mirrored over the whole space.
class FlatBus : public saturn::Bus
{
public:
	std::array<uint8_t, 0x10000> ram{};

	uint8_t readByte(uint32_t a) override { return ram[a & 0xFFFF]; }
	uint16_t readWord(uint32_t a) override { return static_cast<uint16_t>((readByte(a) << 8) | readByte(a + 1)); }
	uint32_t readLong(uint32_t a) override { return (static_cast<uint32_t>(readWord(a)) << 16) | readWord(a + 2); }
	void writeByte(uint32_t a, uint8_t v) override { ram[a & 0xFFFF] = v; }
	void writeWord(uint32_t a, uint16_t v) override { writeByte(a, static_cast<uint8_t>(v >> 8)); writeByte(a + 1, static_cast<uint8_t>(v)); }
	void writeLong(uint32_t a, uint32_t v) override { writeWord(a, static_cast<uint16_t>(v >> 16)); writeWord(a + 2, static_cast<uint16_t>(v)); }
};

constexpr uint32_t PROGRAM = 0x100;
constexpr uint32_t FTCSR = 0xFFFFFE11;		// SH7604 hardware manual 11.2.5
constexpr uint32_t FRC_H = 0xFFFFFE12;		// 11.2.1
constexpr uint32_t FRC_L = 0xFFFFFE13;
constexpr int32_t FRT_BASE = static_cast<int32_t>(0xFFFFFE10);
constexpr int32_t MEMORY = 0x1000;
constexpr int32_t SEGMENTS = 5000;
constexpr int32_t SEGMENT_MAX = 700;		// about what stepsBlock's are
constexpr int32_t CAPTURE_ONE_IN = 9;

// The wait of Janus's slave (cpu_dual_entries.sx), with a count in place of each of its two calls
constexpr std::array<uint16_t, 19> WAIT =
{
	0xE17F,		// 100: MOV #127,R1
	0x8481,		// 102: MOV.B @(1,R8),R0
	0x4011,		// 104: CMP/PZ R0
	0x8F08,		// 106: BF/S 11A
	0x4110,		// 108: DT R1
	0x8BFA,		// 10A: BF 102
	0x7201,		// 10C: ADD #1,R2: the look every 127
	0xAFF7,		// 10E: BRA 100
	0x0009,		// 110: NOP
	0x0009, 0x0009, 0x0009, 0x0009,
	0x8481,		// 11A: MOV.B @(1,R8),R0
	0xC97F,		// 11C: AND #127,R0
	0x8081,		// 11E: MOV.B R0,@(1,R8): ICF taken down
	0x7301,		// 120: ADD #1,R3: a piece of work
	0xAFED,		// 122: BRA 100
	0x0009		// 124: NOP
};

struct Case
{
	const char* name;
	size_t at;			// the word of WAIT changed
	uint16_t op;
	int32_t r8;
	bool jumps;
};

constexpr std::array<Case, 6> CASES =
{{
	{ "Janus's slave wait", 1, 0x8481, FRT_BASE, true },
	{ "its count from R1's 0 (2^32 looks)", 0, 0xE100, FRT_BASE, true },
	{ "a count that polls FRC", 1, 0x8482, FRT_BASE, false },
	{ "a count that polls memory", 1, 0x8481, MEMORY, false },
	{ "a count its loop reads", 2, 0x2118, FRT_BASE, false },		// TST R1,R1
	{ "a count by 2", 2, 0x4110, FRT_BASE, false }					// a second DT
}};

struct Run
{
	FlatBus bus;
	std::unique_ptr<saturn::Sh2> cpu;
	int64_t ahead = 0;
	uint64_t steps = 0;

	explicit Run(const Case& c)
	{
		for(size_t i = 0; i < WAIT.size(); i++)
			bus.writeWord(PROGRAM + static_cast<uint32_t>(i) * 2, i == c.at ? c.op : WAIT[i]);
		cpu = std::make_unique<saturn::Sh2>(bus, "slave");
		cpu->reset();
		cpu->tracing = true;
		cpu->pc = PROGRAM;
		cpu->r[8] = c.r8;
	}

	// A segment, as stepsBlock runs the slave's
	void segment(int32_t cycles, bool jump)
	{
		cpu->idle = false;
		cpu->idleBackPC = -1;
		cpu->counted = cpu->countedWatch = false;
		int64_t spent = 0;
		const int64_t target = cycles - ahead;
		while(spent < target)
		{
			int32_t dry = 0;
			if(cpu->idle || cpu->sleeping) dry = cpu->runDry(static_cast<int32_t>(target - spent));
			else if(jump && cpu->counted) dry = cpu->runCounted(static_cast<int32_t>(target - spent));
			if(dry > 0) { spent += dry; continue; }
			const int64_t before = cpu->cycles;
			cpu->step();
			steps++;
			spent += cpu->cycles > before ? cpu->cycles - before : 1;
		}
		ahead = spent > target ? spent - target : 0;
	}
};

bool same(Run& a, Run& b)
{
	saturn::Sh2 &x = *a.cpu, &y = *b.cpu;
	return x.r == y.r && x.pc == y.pc && x.sr == y.sr && x.cycles == y.cycles && a.ahead == b.ahead && x.histPc == y.histPc &&
		x.histIdx == y.histIdx && x.idleSnap == y.idleSnap && x.idleBackPC == y.idleBackPC && x.idle == y.idle &&
		x.readByte(FTCSR) == y.readByte(FTCSR) && x.readByte(FRC_H) == y.readByte(FRC_H) && x.readByte(FRC_L) == y.readByte(FRC_L);
}

} // namespace

int main()
{
	int failures = 0;

	for(const Case& c : CASES)
	{
		auto with = std::make_unique<Run>(c), without = std::make_unique<Run>(c);
		std::mt19937 random(372);
		int32_t segment = 0;

		for(; segment < SEGMENTS; segment++)
		{
			const int32_t cycles = 1 + static_cast<int32_t>(random() % SEGMENT_MAX);
			if(random() % CAPTURE_ONE_IN == 0) { with->cpu->inputCapture(); without->cpu->inputCapture(); }
			with->segment(cycles, true);
			without->segment(cycles, false);
			if(!same(*with, *without)) break;
		}
		const bool equal = segment == SEGMENTS;
		// The wait's steps, less three passes a segment to prove it: under half in segments of 350 cycles
		const bool counts = c.jumps ? with->steps * 2 < without->steps : with->steps == without->steps;
		std::printf("%s %s: %s%s, %llu steps against %llu, %d looks, %d pieces of work\n", (equal && counts) ? "ok  " : "FAIL", c.name,
			equal ? "the same after every segment" : "differs at segment ", equal ? "" : std::to_string(segment).c_str(),
			static_cast<unsigned long long>(with->steps), static_cast<unsigned long long>(without->steps), with->cpu->r[2], with->cpu->r[3]);
		if(!equal || !counts) failures++;
	}
	return failures ? 1 : 0;
}
