/**
 *    Name:         fetch_pages.cpp
 *    Description:  The SH-2's fetch page shortcut on the system bus (#231): SystemBus sets the base's
 *                  Bus::pages to its own page table each time it builds it, so with the cache off a
 *                  fetch of code in high work RAM reads the page's buffer and never calls the bus's
 *                  readWord. The control, Bus::pages put back to null as it was before #231, goes
 *                  through readWord on every fetch, which shows the counter sees them. The shortcut
 *                  charges the same bus waits as the path through readWord (#117): the same cycles.
 *                  The first draft was the local worker's, reviewed.
 *    Version:      0.1.0
 *    Created:      28-11-2026
 *    Modified:     28-11-2026
 *    Author:       Sebastian Toyos
 */
#include "bus.h"
#include "sh2/sh2.h"
#include "system_bus/system_bus.h"

#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>

namespace
{

int failures = 0;

void check(bool ok, const char* msg)
{
	if(!ok)
	{
		std::printf("FAIL: %s\n", msg);
		++failures;
	}
}

// High work RAM's address in the cacheable partition, and the 27 bits the bus decodes (SystemBus::readWord).
constexpr uint32_t WRAM_HIGH = 0x06000000;
constexpr uint32_t ADDRESS_MASK = 0x07FFFFFF;
// The cache-through partition, SH7604 hardware manual table 8.2 (p. 216): address bits 31-29 = 001.
constexpr uint32_t CACHE_THROUGH = 0x20000000;
// Where the code goes in high work RAM: any page of it would do.
constexpr uint32_t PROGRAM = 0x04000;
// The SH-2's NOP: the fetch is all it does.
constexpr uint16_t NOP = 0x0009;
// Instructions run: enough for the shortcut's page to be reused many times.
constexpr uint32_t STEPS = 64;

// Counts the word reads of high work RAM (0x06000000-0x060FFFFF) that go through the bus's readWord: a fetch
// the page shortcut takes never gets here.
class CountingBus : public saturn::SystemBus
{
public:
	uint32_t wramWordReads = 0;

	uint16_t readWord(uint32_t addr) override
	{
		if(((addr & ADDRESS_MASK) >> 20) == (WRAM_HIGH >> 20))
			++wramWordReads;
		return saturn::SystemBus::readWord(addr);
	}
};

struct Run
{
	uint32_t wordReads;
	int64_t cycles;
	uint32_t busWait;
	uint32_t pc;
};

Run runNops(bool pagesSet, uint32_t base)
{
	auto bus = std::make_unique<CountingBus>();
	if(!pagesSet)
		bus->Bus::pages = nullptr;   // the control: the bus as it was before #231

	// NOPs, big-endian, and two more past the last one run so no fetch reads past the program.
	for(uint32_t i = 0; i < STEPS + 2; ++i)
	{
		bus->wramHigh[PROGRAM + 2 * i] = static_cast<uint8_t>(NOP >> 8);
		bus->wramHigh[PROGRAM + 2 * i + 1] = static_cast<uint8_t>(NOP & 0xFF);
	}

	saturn::Sh2 cpu(*bus, "master");
	cpu.reset();   // CCR 0: the instruction cache off, so every fetch goes to the bus
	cpu.cycles = 0;
	cpu.pc = base + WRAM_HIGH + PROGRAM;

	bus->wramWordReads = 0;
	for(uint32_t i = 0; i < STEPS; ++i)
		cpu.step();

	return {bus->wramWordReads, cpu.cycles, cpu.busWait, cpu.pc};
}

}

int main()
{
	int totalChecks = 0;

	// a. A fresh SystemBus sets Bus::pages to its own page table.
	{
		auto bus = std::make_unique<CountingBus>();
		++totalChecks;
		check(bus->Bus::pages != nullptr, "fresh SystemBus: Bus::pages != nullptr");
		++totalChecks;
		check(bus->Bus::pages == bus->pages.data(), "fresh SystemBus: Bus::pages == pages.data()");
	}

	// b. After putCartridge(nullptr) the page table is rebuilt and Bus::pages points to it again.
	{
		auto bus = std::make_unique<CountingBus>();
		bus->putCartridge(nullptr);
		++totalChecks;
		check(bus->Bus::pages == bus->pages.data(), "after putCartridge: Bus::pages == pages.data()");
	}

	// c. For each base address, compare the page shortcut (on) with the control (off).
	constexpr uint32_t bases[] = {0, CACHE_THROUGH};
	const char* baseNames[] = {"base=0", "base=CACHE_THROUGH"};

	for(size_t i = 0; i < sizeof(bases) / sizeof(bases[0]); ++i)
	{
		uint32_t base = bases[i];
		const char* name = baseNames[i];

		Run on = runNops(true, base);
		Run off = runNops(false, base);

		++totalChecks;
		check(off.wordReads == STEPS,
			(std::string(name) + ": control wordReads == STEPS").c_str());
		++totalChecks;
		check(on.wordReads == 0,
			(std::string(name) + ": shortcut wordReads == 0").c_str());
		++totalChecks;
		check(on.cycles == off.cycles,
			(std::string(name) + ": shortcut cycles == control cycles").c_str());
		++totalChecks;
		check(on.busWait == off.busWait,
			(std::string(name) + ": shortcut busWait == control busWait").c_str());
		++totalChecks;
		check(on.pc == off.pc,
			(std::string(name) + ": shortcut pc == control pc").c_str());
		++totalChecks;
		check(on.pc == base + WRAM_HIGH + PROGRAM + 2 * STEPS,
			(std::string(name) + ": pc advanced by 2*STEPS").c_str());

		std::printf("%s: cycles=%lld\n", name, static_cast<long long>(on.cycles));
	}

	std::printf("sh2_fetch_pages: %d checks, %d failed\n", totalChecks, failures);
	return failures ? 1 : 0;
}
