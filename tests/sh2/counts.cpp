/**
 *    Name:         counts.cpp
 *    Description:  The SH-2's counters (Sh2Counters, #292 and #229) attached through Sh2::counters: loop A's
 *                  cycles per PC read from the manual's states (tables 2.12-2.17), loop B one NOP longer as the
 *                  control, a loop of five blocks whose fetches miss the four ways of cache entry 0 (8.4.1,
 *                  8.4.5), a run counted equal to the same run not counted, and the slave's counters being the
 *                  slave's. The first draft was the local worker's, reviewed.
 *    Version:      0.1.0
 *    Created:      21-12-2026
 *    Modified:     21-12-2026
 *    Author:       Sebastian Toyos
 */
#include "bus.h"
#include "sh2/sh2.h"
#include "sh2/sh2_counters.h"
#include "system_bus/system_bus.h"

#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>

namespace
{

int failures = 0;

// One case: "ok   <name>" when it passed, "FAIL <name>: <what>" for each check that did not.
struct Case
{
	const char* name;
	bool ok = true;

	Case(const char* n) : name(n) {}

	void at(bool good, const char* what)
	{
		if(!good)
		{
			std::printf("FAIL %s: %s\n", name, what);
			++failures;
			ok = false;
		}
	}
	void end()
	{
		if(ok)
			std::printf("ok   %s\n", name);
	}
};

// High work RAM's address in the cacheable partition (SystemBus::readWord, table 8.2 of the SH7604 manual).
constexpr uint32_t WRAM_HIGH = 0x06000000;
// The NOP prelude that turns the cache on, and where it lives.
constexpr uint32_t PRELUDE = 0x3000;
// The NOPs of the prelude: enough to outlast whatever the cache takes to answer its first fetches.
constexpr int PRELUDE_NOPS = 64;
// The passes of each counted loop.
constexpr uint32_t N = 100;

// The codes (SH7604 hardware manual, tables 2.12-2.17, pp. 35-41): NOP, DT R4 and JMP @R5; BF/S, BT and BRA are
// written with their displacement where they are put.
constexpr uint16_t NOP = 0x0009;
constexpr uint16_t DT_R4 = 0x4410;
constexpr uint16_t JMP_R5 = 0x452B;

// Writes op big-endian at the high work RAM offset of a 0x060xxxxx address, as the program is written.
void put(saturn::SystemBus& bus, uint32_t address, uint16_t op)
{
	const uint32_t off = address & 0xFFFFF;
	bus.wramHigh[off] = static_cast<uint8_t>(op >> 8);
	bus.wramHigh[off + 1] = static_cast<uint8_t>(op & 0xFF);
}

// Steps the CPU while its pc is not stopPc, at most maxSteps times; returns the steps run.
uint64_t runUntil(saturn::Sh2& cpu, uint32_t stopPc, uint32_t maxSteps)
{
	uint64_t steps = 0;
	while(cpu.pc != stopPc && steps < maxSteps)
	{
		cpu.step();
		++steps;
	}
	return steps;
}

// A machine with the cache on: the NOPs of the prelude at 0x06003000, run from there until cacheOn lands.
// The cache is off after reset (CCR 0); a CCR write lands some instructions later (Sh2::ccrPending, #154), so NOPs run
// until it has.
struct Machine
{
	std::unique_ptr<saturn::SystemBus> bus;
	saturn::Sh2 cpu;
	uint64_t startCycles = 0;   // the CPU's cycles when the counted run begins

	explicit Machine(const char* name) :
		bus(std::make_unique<saturn::SystemBus>()),
		cpu(*bus, name)
	{
		for(int i = 0; i < PRELUDE_NOPS; ++i)
			put(*bus, WRAM_HIGH + PRELUDE + 2u * i, NOP);
		cpu.reset();
		cpu.cycles = 0;
		cpu.writeByte(0xFFFFFE92, 0x01);   // CCR (H'FFFFFE92, 8.2, p. 214): CE=1, four ways
		cpu.pc = WRAM_HIGH + PRELUDE;
		for(int i = 0; i < PRELUDE_NOPS && !cpu.cacheOn; ++i)
			cpu.step();
		startCycles = cpu.cycles;
	}
};

// Loop A at L: DT R4, four NOPs, BF/S L, the NOP of its slot. All of it is one 16-byte cache line.
void writeLoopA(saturn::SystemBus& bus, uint32_t L)
{
	put(bus, L + 0, DT_R4);
	for(uint32_t o = 2; o <= 8; o += 2)
		put(bus, L + o, NOP);
	// BF/S's target is its own address + 4 + 2*disp: disp = (L - (L + 10) - 4) / 2 = -7, 0xF9.
	put(bus, L + 10, static_cast<uint16_t>(0x8F00 | 0xF9));
	put(bus, L + 12, NOP);   // the slot
}

// The cycles of every entry of the table by PC, and the same for the fetch misses: what the totals must add up to.
uint64_t sumCycles(const saturn::Sh2Counters& c)
{
	uint64_t sum = 0;
	for(const auto& kv : c.pcs)
		sum += kv.second.cycles;
	return sum;
}
uint64_t sumMisses(const saturn::Sh2Counters& c)
{
	uint64_t sum = 0;
	for(const auto& kv : c.pcs)
		sum += kv.second.fetchMisses;
	return sum;
}

// Loop A run once with R4 = 1 to warm its line, then counted with R4 = passes.
saturn::Sh2Counters runLoopA(Machine& m, uint32_t L, uint32_t passes)
{
	m.cpu.r[4] = 1;
	m.cpu.pc = L;
	runUntil(m.cpu, L + 14, 4096);

	m.startCycles = m.cpu.cycles;   // past the warm-up, which isn't counted
	saturn::Sh2Counters c;
	c.profiling = true;
	saturn::Sh2::counters[0] = &c;
	m.cpu.r[4] = passes;
	m.cpu.pc = L;
	runUntil(m.cpu, L + 14, 4096);
	saturn::Sh2::counters[0] = nullptr;
	return c;
}

}

int main()
{
	// 1. Loop A by the manual's states: DT 1, each NOP 1, BF/S 2 taken and 1 not taken, the slot's own states
	// (SH7604 hardware manual, tables 2.12-2.17, pp. 35-41).
	{
		Case k("loop A by the manual's states");
		Machine m("master");
		const uint32_t L = 0x06004000;
		writeLoopA(*m.bus, L);
		saturn::Sh2Counters a = runLoopA(m, L, N);

		k.at(a.pcs[L].cycles == N, "pcs[L].cycles == N (DT's 1 state per pass)");
		for(uint32_t o = 2; o <= 8; o += 2)
			k.at(a.pcs[L + o].cycles == N, "pcs[NOP].cycles == N");
		k.at(a.pcs[L + 10].cycles == 2 * (N - 1) + 1, "pcs[BF/S].cycles == 2*(N-1)+1");
		// The slot runs N times: N-1 as the slot and once as the instruction after the branch not taken.
		k.at(a.pcs[L + 12].cycles == N, "pcs[slot].cycles == N");
		for(uint32_t o : {0u, 2u, 4u, 6u, 8u, 10u, 12u})
			k.at(a.pcs[L + o].instructions == N, "each PC ran N instructions");
		k.at(a.instructions == 7 * N, "a.instructions == 7*N");
		k.at(a.cycles == 8 * N - 1, "a.cycles == 8*N-1");
		k.at(a.cycles == m.cpu.cycles - m.startCycles, "a.cycles == the CPU's cycles across the run");
		k.at(a.fetchMisses == 0, "a.fetchMisses == 0 (the line was warm)");
		k.at(a.idle == 0, "a.idle == 0");
		k.at(a.exceptions == 0, "a.exceptions == 0");
		k.at(a.pcs.size() == 7, "a.pcs.size() == 7");
		k.at(sumCycles(a) == a.cycles, "the PCs' cycles add up to a.cycles");
		k.end();
	}

	// 2. Control: loop B, one NOP longer, reads that NOP's states more.
	{
		Case k("control: loop B, one NOP longer");
		Machine m("master");
		const uint32_t L = 0x06004000;
		writeLoopA(*m.bus, L);
		saturn::Sh2Counters a = runLoopA(m, L, N);

		const uint32_t M = 0x06004100;
		put(*m.bus, M + 0, DT_R4);
		for(uint32_t o = 2; o <= 10; o += 2)
			put(*m.bus, M + o, NOP);
		// BF/S's target is its own address + 4 + 2*disp: disp = (M - (M + 12) - 4) / 2 = -8, 0xF8.
		put(*m.bus, M + 12, static_cast<uint16_t>(0x8F00 | 0xF8));
		put(*m.bus, M + 14, NOP);   // the slot

		m.cpu.r[4] = 1;
		m.cpu.pc = M;
		runUntil(m.cpu, M + 16, 4096);

		saturn::Sh2Counters b;
		b.profiling = true;
		saturn::Sh2::counters[0] = &b;
		m.cpu.r[4] = N;
		m.cpu.pc = M;
		runUntil(m.cpu, M + 16, 4096);
		saturn::Sh2::counters[0] = nullptr;

		k.at(b.cycles - a.cycles == N, "b.cycles - a.cycles == N (the extra NOP's 1 state per pass)");
		k.at(b.pcs[M + 10].cycles == N, "b.pcs[M+10].cycles == N (the extra NOP)");
		for(uint32_t o : {0u, 2u, 4u, 6u, 8u})
			k.at(a.pcs[L + o].cycles == b.pcs[M + o].cycles, "the shared PCs' cycles are the same");
		k.at(a.pcs[L + 10].cycles == b.pcs[M + 12].cycles, "the two BF/S have the same cycles");
		k.at(a.pcs[L + 12].cycles == b.pcs[M + 14].cycles, "the two slots have the same cycles");
		k.at(b.instructions - a.instructions == N, "b.instructions - a.instructions == N");
		k.end();
	}

	// 3. A loop whose fetches miss the four ways: five blocks at 0x400 stride, every one's first address in
	// cache entry 0 (address bits A9-A4 are 0, 8.4.1, p. 217), so five lines compete for the four ways of one entry
	// and, with the LRU replacement (8.4.5, table 8.4, p. 223), every new block's fetch misses.
	{
		Case k("a loop whose fetches miss the four ways");
		Machine m("master");
		const uint32_t T = 0x06008000;

		// Block 0: DT R4, BT to the stop, BRA to block 1, the NOP of its slot, the stop.
		put(*m.bus, T + 0, DT_R4);
		// BT's target is its own address + 4 + 2*disp: disp = (T + 8 - (T + 2) - 4) / 2 = 1.
		put(*m.bus, T + 2, static_cast<uint16_t>(0x8900 | 0x01));
		// BRA's target is its own address + 4 + 2*disp: disp = (T + 0x400 - (T + 4) - 4) / 2 = 0x1FE.
		put(*m.bus, T + 4, static_cast<uint16_t>(0xA000 | 0x1FC));
		put(*m.bus, T + 6, NOP);
		put(*m.bus, T + 8, NOP);   // the stop: never run

		// Blocks 1, 2, 3: BRA to the next block, the NOP of its slot.
		for(uint32_t i = 1; i <= 3; ++i)
		{
			const uint32_t B = T + 0x400 * i;
			put(*m.bus, B, static_cast<uint16_t>(0xA000 | 0x1FE));
			put(*m.bus, B + 2, NOP);
		}

		// Block 4: JMP @R5 back to block 0, the NOP of its slot.
		put(*m.bus, T + 0x1000, JMP_R5);
		put(*m.bus, T + 0x1002, NOP);

		// No warm-up: the cache is on and these lines have never been fetched.
		saturn::Sh2Counters c;
		c.profiling = true;
		saturn::Sh2::counters[0] = &c;
		const uint32_t passes = 50;
		m.cpu.r[4] = passes;
		m.cpu.r[5] = T;
		m.cpu.pc = T;
		runUntil(m.cpu, T + 8, 4096);
		saturn::Sh2::counters[0] = nullptr;

		k.at(c.fetchMisses == 5 * (passes - 1) + 1, "c.fetchMisses == 5*(N-1)+1");
		k.at(c.pcs[T].fetchMisses == passes, "c.pcs[T].fetchMisses == N");
		for(uint32_t i = 1; i <= 4; ++i)
			k.at(c.pcs[T + 0x400 * i].fetchMisses == passes - 1, "c.pcs[block].fetchMisses == N-1");
		// The BT is in block 0's line, which the DT just fetched: its fetch never misses.
		k.at(c.pcs[T + 2].fetchMisses == 0, "c.pcs[T+2].fetchMisses == 0");
		k.at(c.instructions == 12 * (passes - 1) + 2, "c.instructions == 12*(N-1)+2");
		k.at(sumMisses(c) == c.fetchMisses, "the PCs' fetch misses add up to c.fetchMisses");
		k.at(sumCycles(c) == c.cycles, "the PCs' cycles add up to c.cycles");
		k.at(c.cycles == m.cpu.cycles - m.startCycles, "c.cycles == the CPU's cycles across the run");
		k.end();
	}

	// 4. A run counted is the run not counted: the counters observe, nothing of the CPU or the bus reads them,
	// so the machine ends the same whether they were attached or not.
	{
		Case k("a run counted is the run not counted");
		const uint32_t L = 0x06004000;

		Machine counted("master");
		writeLoopA(*counted.bus, L);
		saturn::Sh2Counters a;
		a.profiling = true;
		saturn::Sh2::counters[0] = &a;
		counted.cpu.r[4] = N;
		counted.cpu.pc = L;
		runUntil(counted.cpu, L + 14, 4096);
		saturn::Sh2::counters[0] = nullptr;

		Machine plain("master");
		writeLoopA(*plain.bus, L);
		plain.cpu.r[4] = N;
		plain.cpu.pc = L;
		runUntil(plain.cpu, L + 14, 4096);

		k.at(counted.cpu.cycles == plain.cpu.cycles, "the same cpu.cycles");
		k.at(counted.cpu.pc == plain.cpu.pc, "the same cpu.pc");
		for(int i = 0; i < 16; ++i)
			k.at(counted.cpu.r[i] == plain.cpu.r[i], "the same cpu.r[i]");
		k.at(counted.cpu.sr == plain.cpu.sr, "the same cpu.sr");
		// The cache's own state, the arrays whole.
		k.at(counted.cpu.cacheTags == plain.cpu.cacheTags, "the same cpu.cacheTags");
		k.at(counted.cpu.cacheLru == plain.cpu.cacheLru, "the same cpu.cacheLru");
		k.end();
	}

	// 5. The slave's counters are the slave's: Sh2::counters[1] is the one the CPU named "slave" feeds.
	{
		Case k("the slave's counters are the slave's");
		Machine m("slave");
		const uint32_t L = 0x06004000;
		writeLoopA(*m.bus, L);

		saturn::Sh2Counters master;
		master.profiling = true;
		saturn::Sh2Counters slave;
		slave.profiling = true;
		saturn::Sh2::counters[0] = &master;
		saturn::Sh2::counters[1] = &slave;

		m.cpu.r[4] = 1;
		m.cpu.pc = L;
		runUntil(m.cpu, L + 14, 4096);
		m.cpu.r[4] = N;
		m.cpu.pc = L;
		runUntil(m.cpu, L + 14, 4096);

		saturn::Sh2::counters[0] = nullptr;
		saturn::Sh2::counters[1] = nullptr;

		k.at(slave.instructions > 0, "the slave's counters counted");
		k.at(master.instructions == 0, "the master's counters stayed at 0 instructions");
		k.end();
	}

	return failures ? 1 : 0;
}
