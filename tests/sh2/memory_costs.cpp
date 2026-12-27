/**
 *    Name:         memory_costs.cpp
 *    Description:  What an access costs the master SH-2 in each memory (#189), against the console: the page of a
 *                  measuring disc photographed on a US Model 2 with a SAROO in the slot as the 4 MB RAM cartridge
 *                  (21-12-2026), 60 figures: high and low work RAM, the cartridge and the two VRAMs, through the cache
 *                  and past it, reads and writes of 8, 16 and 32 bits. The page's own loops run here on the system bus:
 *                  sixteen accesses one after another and a DT and a BF, 128 turns, the cache cold, less what the DT
 *                  and the BF cost, taken from the same loop of NOPs. Each figure must come within 0.3 of a cycle.
 *                  Then the instruction fetch: NOPs run from each memory with the cache on and cold, whose lines must
 *                  cost what the page's loads give a line.
 *                  The control is the table as it was before #189, the line fills outside high work RAM and the
 *                  cartridge at nothing: the 21 figures they are in must miss the console and the other 39 must not,
 *                  so the loops tell one table from the other and nothing else changed.
 *                  Last, VDP2 VRAM with the display on and a bank whose cycle pattern gives the CPU every timing
 *                  (#306): a longword read and write cost what the console's cost past the display off's
 *                  (sdk/tests/bus_timing: 43.14 and 40.97, 7.15 and 5.57), within 1%, and nothing with it off.
 *    Version:      0.2.0
 *    Created:      22-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */
#include "bus.h"
#include "cart/cart.h"
#include "scheduler/scheduler.h"
#include "sh2/sh2.h"
#include "system_bus/system_bus.h"
#include "vdp2/vdp2.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace
{

int failures = 0;
int checks = 0;

void check(bool ok, const std::string& what)
{
	++checks;
	if(!ok)
	{
		std::printf("FAIL: %s\n", what.c_str());
		++failures;
	}
}

// The cache-through partition, address bits 31-29 = 001 (SH7604 hardware manual, table 8.2, p. 216).
constexpr uint32_t CACHE_THROUGH = 0x20000000;
// Where the loop runs, in high work RAM through the cache: two bytes past a longword's start, where a load that hits
// costs the 1.5 cycles it cost in the disc's page on the native (#75: half the loads meet a fetch).
constexpr uint32_t LOOP = 0x06004002;
// The NOPs the cache is turned on under: a CCR write lands some instructions later (Sh2::ccrPending, #154).
constexpr uint32_t PRELUDE = 0x06003000;
constexpr int PRELUDE_NOPS = 64;

// The registers a program sets before the loop (SH7604 hardware manual): CCR with CE, the cache on, four ways (8.2,
// pp. 214-215); and the refresh as the BIOS leaves it on the console (sdk/tests/bus_timing, 27-11-2026: MCR H'0078,
// RTCSR H'0088 whose flag a write doesn't set, RTCOR H'0036), which a high work RAM write in a row meets (#125). The
// bus state controller takes a longword with H'A55A in its upper half (7.1.4, p. 133).
constexpr uint32_t CCR = 0xFFFFFE92;
constexpr uint8_t CCR_CE = 0x01;
constexpr uint32_t MCR = 0xFFFFFFEC;
constexpr uint32_t RTCSR = 0xFFFFFFF0;
constexpr uint32_t RTCOR = 0xFFFFFFF8;
constexpr uint32_t BSC_KEY = 0xA55A0000;
constexpr uint32_t BIOS_MCR = 0x0078;
constexpr uint32_t BIOS_RTCSR = 0x0008;
constexpr uint32_t BIOS_RTCOR = 0x0036;

// The loop's instructions (tables 2.12-2.17, pp. 35-41). R4 is the address, R5 the turns, R6 what is written, R0 what
// is read.
constexpr uint16_t NOP = 0x0009;
constexpr uint16_t DT_R5 = 0x4510;
constexpr uint16_t LOADS[3] = { 0x6044, 0x6045, 0x6046 };	// MOV.B, MOV.W, MOV.L @R4+,R0
constexpr uint16_t STORES[3] = { 0x2464, 0x2465, 0x2466 };	// MOV.B, MOV.W, MOV.L R6,@-R4
constexpr uint32_t ACCESSES = 16;	// accesses a turn
constexpr uint32_t TURNS = 128;
// BF's target is its own address + 4 + 2 * disp: back over itself, the DT and the sixteen accesses.
constexpr uint16_t BF_LOOP = 0x8B00 | static_cast<uint8_t>(-static_cast<int>(ACCESSES + 3));
constexpr uint32_t LOOP_END = LOOP + 2 * (ACCESSES + 2);

constexpr double TOLERANCE = 0.3;	// cycles an access: #189's bound; the page shows tenths
constexpr uint32_t LINE = 16;		// bytes a cache line (8.1, p. 213)

// The console's page: cycles an access, R8 R16 R32 W8 W16 W32, through the cache and past it. The addresses are the
// disc's: 1 MB into the cartridge, 256 KB into the VDP1's VRAM, the VDP2's bank A0. The two work RAMs' were a heap's
// block: any place clear of the loop does.
struct Memory
{
	const char* name;
	uint32_t address;
	double cached[6];
	double through[6];
	// Which figures #189 moved: the loads through the cache, and all of the cartridge's.
	bool fillMoved;
	bool accessMoved;
};

const Memory MEMORIES[] = {
	{ "high work RAM", 0x06040000, { 2.0, 2.5, 3.4, 3.9, 3.9, 3.9 }, { 8.2, 8.2, 8.2, 3.9, 3.9, 3.9 }, false, false },
	{ "low work RAM", 0x00240000, { 5.1, 8.7, 15.7, 7.1, 7.1, 14.4 }, { 8.2, 8.3, 15.5, 7.1, 7.1, 14.4 }, true, false },
	{ "4 MB cartridge", 0x02500000, { 8.1, 14.7, 27.9, 8.0, 8.0, 16.2 }, { 27.5, 27.4, 27.5, 8.0, 8.0, 16.1 }, true, true },
	{ "VDP1 VRAM", 0x05C40000, { 12.7, 23.9, 46.2, 10.9, 10.9, 11.9 }, { 46.2, 46.3, 46.3, 10.9, 10.9, 11.9 }, true, false },
	{ "VDP2 VRAM", 0x05E00000, { 11.7, 21.7, 41.9, 5.3, 5.3, 5.9 }, { 40.9, 40.9, 40.9, 5.2, 5.2, 5.9 }, true, false },
};
const char* const FIGURES[6] = { "R8", "R16", "R32", "W8", "W16", "W32" };

// A master with the cache on and nothing in it, and the BIOS's refresh.
std::unique_ptr<saturn::Sh2> coldMaster(saturn::SystemBus& bus)
{
	auto cpu = std::make_unique<saturn::Sh2>(bus, "master");
	cpu->reset();
	cpu->cycles = 0;
	cpu->writeLong(MCR, BSC_KEY | BIOS_MCR);
	cpu->writeLong(RTCOR, BSC_KEY | BIOS_RTCOR);
	cpu->writeLong(RTCSR, BSC_KEY | BIOS_RTCSR);
	for(int i = 0; i < PRELUDE_NOPS; ++i)
		bus.writeWord(PRELUDE + 2u * i, NOP);
	cpu->writeByte(CCR, CCR_CE);
	cpu->pc = PRELUDE;
	for(int i = 0; i < PRELUDE_NOPS && !cpu->cacheOn; ++i)
		cpu->step();
	check(cpu->cacheOn, "the cache is on before the loop");
	return cpu;
}

// The cycles of the loop's turns with `op` in the sixteen accesses' place, from `address`.
double loopCycles(saturn::SystemBus& bus, uint16_t op, uint32_t address)
{
	for(uint32_t i = 0; i < ACCESSES; ++i)
		bus.writeWord(LOOP + 2 * i, op);
	bus.writeWord(LOOP + 2 * ACCESSES, DT_R5);
	bus.writeWord(LOOP + 2 * (ACCESSES + 1), BF_LOOP);
	bus.writeWord(LOOP_END, NOP);

	auto cpu = coldMaster(bus);
	cpu->pc = LOOP;
	cpu->r[4] = static_cast<int32_t>(address);
	cpu->r[5] = static_cast<int32_t>(TURNS);
	cpu->r[6] = 0;
	const int64_t start = cpu->cycles;
	const uint32_t steps = TURNS * (ACCESSES + 2);
	for(uint32_t i = 0; i < steps; ++i)
		cpu->step();
	check(cpu->pc == LOOP_END, "the loop ends after its turns");
	return static_cast<double>(cpu->cycles - start);
}

// The page's figure: the loop's cycles less what its DT and BF cost, an access. figure: 0-2 the loads of 1, 2 and 4
// bytes, going up from the address; 3-5 the stores, which end at it.
double figureOf(saturn::SystemBus& bus, uint32_t address, int figure)
{
	const bool store = figure >= 3;
	const int size = figure % 3;
	const uint32_t bytes = TURNS * ACCESSES * (1u << size);
	const double loopEnds = loopCycles(bus, NOP, 0) - TURNS * ACCESSES;
	const double cycles = loopCycles(bus, store ? STORES[size] : LOADS[size], store ? address + bytes : address);
	return (cycles - loopEnds) / (TURNS * ACCESSES);
}

// What a line costs when its instructions are fetched: NOPs in a row from the memory through the cache, none of their
// lines in it, less a cycle a NOP.
double lineOfFetches(saturn::SystemBus& bus, uint32_t address)
{
	constexpr uint32_t LINES = 64;
	constexpr uint32_t NOPS = LINES * LINE / 2;
	for(uint32_t i = 0; i < NOPS; ++i)
		bus.writeWord(address + 2 * i, NOP);
	auto cpu = coldMaster(bus);
	cpu->pc = address;
	const int64_t start = cpu->cycles;
	for(uint32_t i = 0; i < NOPS; ++i)
		cpu->step();
	return static_cast<double>(cpu->cycles - start - NOPS) / LINES;
}

// The bus's waits as they were before #189: no line fill outside high work RAM, and nothing for the cartridge.
std::vector<saturn::BusWaits> waitsBefore(const saturn::SystemBus& bus)
{
	constexpr uint32_t CARTRIDGE_FIRST = 0x0240, CARTRIDGE_LAST = 0x027F;	// its 64 KB pages
	std::vector<saturn::BusWaits> table(bus.waitTable);
	for(uint32_t p = 0; p < table.size(); ++p)
	{
		if(!table[p].sdram)
			table[p].fill = 0;
		if(p >= CARTRIDGE_FIRST && p <= CARTRIDGE_LAST)
			table[p] = saturn::BusWaits{ { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 }, 0, 0 };
	}
	return table;
}

std::string cycles(double v)
{
	char text[32];
	std::snprintf(text, sizeof text, "%.2f", v);
	return text;
}

// A row of the page: the six figures of a memory, through the cache or past it, printed beside the console's. With
// `before`, the control: the figures #189 moved must miss, the others hold.
void row(saturn::SystemBus& bus, const Memory& m, bool cached, bool before)
{
	const double* console = cached ? m.cached : m.through;
	std::string line;
	for(int f = 0; f < 6; ++f)
	{
		const double got = figureOf(bus, cached ? m.address : (m.address | CACHE_THROUGH), f);
		const bool within = std::fabs(got - console[f]) <= TOLERANCE;
		const bool moved = m.accessMoved || (m.fillMoved && cached && f < 3);
		const std::string what = std::string(m.name) + (cached ? ", cached, " : ", past the cache, ") + FIGURES[f] + ": "
			+ cycles(got) + " cycles, the console " + cycles(console[f]);
		if(!before)
			check(within, what);
		else
			check(within == !moved, "control, the table before #189: " + what + (moved ? ", which it can't give" : ""));
		line += "  " + cycles(got) + " (" + cycles(console[f]) + ")";
	}
	std::printf("%-14s %s%s\n", m.name, cached ? "C" : "T", line.c_str());
}

// The fetches' lines against the page's: four longword loads a line, less what each costs when it hits (1.5 here).
void fetches(saturn::SystemBus& bus, bool before)
{
	constexpr double HIT = 1.5;
	constexpr uint32_t LOADS_A_LINE = LINE / 4;
	for(const Memory& m : MEMORIES)
	{
		const double console = (m.cached[2] - HIT) * LOADS_A_LINE;
		const double got = lineOfFetches(bus, m.address);
		const bool within = std::fabs(got - console) <= TOLERANCE * LOADS_A_LINE;
		const std::string what = std::string("a line of instructions from ") + m.name + ": " + cycles(got)
			+ " cycles, the console's loads " + cycles(console);
		if(!before)
			check(within, what);
		else
			check(within == !m.fillMoved, "control, the table before #189: " + what);
		std::printf("%-14s a line of fetches %s (%s)\n", m.name, cycles(got).c_str(), cycles(console).c_str());
	}
}

// VDP2 VRAM's figures with the display on and every timing of its banks the CPU's (#306), against the display off's.
void vdp2AllCpu()
{
	// The VDP2's registers through the bus (ST-058-R2): TVMD, whose bit 15 is DISP (p. 14), and the cycle patterns
	// CYCA0L to CYCB1U (p. 40, Table 3.5: access command 1110 is the CPU's).
	constexpr uint32_t TVMD = 0x25F80000, CYCA0L = 0x25F80010, CYCLE_WORDS = 8;
	constexpr uint16_t TVMD_DISP = 0x8000, ALL_CPU = 0xEEEE;
	// An NTSC field's SH-2 cycles and lines (#197's console figures, 320 mode).
	constexpr int64_t FIELD_CYCLES = 449204;
	constexpr int32_t FIELD_LINES = 263, LINES_SHOWN = 224;
	constexpr uint32_t ADDRESS = 0x25E00000;
	// The console's cycles a longword: the display off and the pattern that gives the CPU every timing.
	const struct { int figure; double off, on; } CONSOLE[] = { { 2, 40.97, 43.14 }, { 5, 5.57, 7.15 } };

	// A bus of its own each run: the VDP2's write buffer keeps its times, and each run's CPU starts at cycle 0.
	const auto run = [&](uint16_t tvmd, int figure)
	{
		auto bus = std::make_unique<saturn::SystemBus>();
		saturn::Scheduler plan;
		bus->connectScheduler(&plan);
		saturn::Vdp2 vdp2(bus.get());
		bus->connectVdp2(&vdp2);
		plan.bootFrame(FIELD_CYCLES, FIELD_LINES, LINES_SHOWN);
		for(uint32_t i = 0; i < CYCLE_WORDS; ++i)
			bus->writeWord(CYCA0L + 2 * i, ALL_CPU);
		bus->writeWord(TVMD, tvmd);
		return figureOf(*bus, ADDRESS, figure);
	};
	for(const auto& c : CONSOLE)
	{
		const double off = run(0, c.figure);
		const double on = run(TVMD_DISP, c.figure);
		check(std::abs((on - off) - (c.on - c.off)) <= c.on / 100, std::string("VDP2 VRAM, every timing the CPU's: ") +
			FIGURES[c.figure] + " " + cycles(off) + " with the display off, " + cycles(on) + " with it on; the console's "
			+ cycles(c.off) + " and " + cycles(c.on));
	}
}

}

int main()
{
	saturn::Cartridge cart(saturn::Cartridge::RAM_4M);
	auto bus = std::make_unique<saturn::SystemBus>();
	bus->putCartridge(&cart);

	std::printf("cycles an access, the console's in brackets: R8 R16 R32 W8 W16 W32\n");
	for(const Memory& m : MEMORIES)
	{
		row(*bus, m, true, false);
		row(*bus, m, false, false);
	}
	fetches(*bus, false);

	std::printf("the control, the table before #189:\n");
	const std::vector<saturn::BusWaits> before = waitsBefore(*bus);
	bus->Bus::waits = before.data();
	for(const Memory& m : MEMORIES)
	{
		row(*bus, m, true, true);
		row(*bus, m, false, true);
	}
	fetches(*bus, true);

	// The cartridge's costs are the slot's: with it out, the same reads don't pay them.
	//? What a read of the empty slot costs is not measured: only that it isn't the cartridge's is held here.
	const Memory& cartridge = MEMORIES[2];
	bus->putCartridge(nullptr);
	const double empty = figureOf(*bus, cartridge.address | CACHE_THROUGH, 2);
	check(empty < cartridge.through[2] - TOLERANCE, "the slot empty: a read still costs " + cycles(empty) + " cycles");

	vdp2AllCpu();

	std::printf("sh2_memory_costs: %d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}
