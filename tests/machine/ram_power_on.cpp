/**
 *    Name:         ram_power_on.cpp
 *    Description:  The bus's RAMs have a defined power-on content wherever the bus is built (#295): a SystemBus
 *                  constructed over memory full of a pattern reads zeros in work RAM-H and -L, the sound RAM and the
 *                  BIOS ROM (before a BIOS is loaded), through its arrays and through the SH-2's bus. Before #295 those
 *                  std::array members kept the pattern, which is how dma_levels.cpp passed on Windows and failed on
 *                  Linux (#275). The control is VDP1 VRAM, which createCompBuffer already zeroed: it passes before and
 *                  after. Zero is a fresh process's value, not the console's (//? in the bus's constructor).
 *    Version:      0.1.0
 *    Created:      02-12-2026
 *    Modified:     02-12-2026
 *    Author:       Sebastian Toyos
 */
#include "system_bus/system_bus.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <new>
#include <string>

namespace
{
	bool g_fail = false;

	// What the allocator could hand back: any byte that isn't the power-on content
	constexpr uint8_t DIRTY = 0xA5;
	// Work RAM-H and -L on the SH-2's bus, cached area (the bus's map)
	constexpr uint32_t WRAM_HIGH_ADDR = 0x06000000u;
	constexpr uint32_t WRAM_LOW_ADDR = 0x00200000u;

	void report(const std::string& name, bool ok, const std::string& msg)
	{
		std::printf("%s %s%s%s\n", ok ? "PASS" : "FAIL", name.c_str(), ok ? "" : ": ", ok ? "" : msg.c_str());
		if(!ok) g_fail = true;
	}

	// The first byte that isn't zero, or -1
	template<typename C> long firstNonZero(const C& c)
	{
		for(size_t i = 0; i < c.size(); i++) if(c[i] != 0) return static_cast<long>(i);
		return -1;
	}

	void checkZero(const std::string& name, long at)
	{
		report(name, at < 0, "byte " + std::to_string(at) + " is not 0");
	}
}

int main()
{
	// The bus built over memory full of DIRTY, as a heap that hands back used memory would give it
	void* raw = ::operator new(sizeof(saturn::SystemBus));
	std::memset(raw, DIRTY, sizeof(saturn::SystemBus));
	saturn::SystemBus* bus = new(raw) saturn::SystemBus();

	checkZero("wram_high_zero", firstNonZero(bus->wramHigh));
	checkZero("wram_low_zero", firstNonZero(bus->wramLow));
	checkZero("sound_ram_zero", firstNonZero(bus->soundRam));
	checkZero("bios_rom_zero_before_load", firstNonZero(bus->bootRom));
	const uint32_t high = bus->readLong(WRAM_HIGH_ADDR), low = bus->readLong(WRAM_LOW_ADDR);
	report("wram_read_through_bus_zero", high == 0 && low == 0,
		"work RAM-H and -L's first long words expected 0 and 0, got " + std::to_string(high) + " and " + std::to_string(low));
	// Control: VDP1 VRAM was created zeroed before #295 too
	checkZero("control_vdp1_vram_zero", firstNonZero(bus->vdp1Vram));

	bus->~SystemBus();
	::operator delete(raw);
	return g_fail ? 1 : 0;
}
