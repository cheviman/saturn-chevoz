/**
 *    Name:         saroo_ram.cpp
 *    Description:  The SAROO's 4 MB RAM cartridge (#228, cart/saroo_ram.h): which reads are late, by arithmetic on the
 *                  figures its FPGA's sources give (the line of 8 bytes, 9 clocks and one more a word, the refresh of
 *                  10 clocks each 782) and the chosen point the SCU takes the data at (22 clocks); and through the bus,
 *                  the console's words (cheviman/saturn-fullset#29) with the SCU's external wait off and on, and the ID
 *                  in CS1, which the FPGA never holds; and what a saved state carries. Its control is the source with RAM_4M_SAROO's holdsWait left
 *                  empty: then no read is late and the rows with the external wait off give the right data.
 *    Version:      0.2.0
 *    Created:      01-01-2027
 *    Modified:     01-01-2027 (0.2.0: a saved state)
 *    Author:       Sebastian Toyos
 */
#include "system_bus/system_bus.h"
#include "cart/cart.h"
#include "machine/state_io.h"

#include <cstdint>
#include <cstdio>
#include <memory>

namespace
{
	constexpr uint32_t ASR0 = 0x25FE00B0;
	constexpr uint32_t ASR0_WAIT_OFF = 0x23301FF0;
	constexpr uint32_t ASR0_WAIT_ON = 0x33301FF0;
	constexpr uint32_t ID_LONG = 0x24FFFFFC;		// the cartridge's ID, cart.cpp's long read of it
	constexpr uint32_t ID_LONG_VALUE = 0xFF5CFF5C;

	constexpr uint32_t HEAP_WORD = 0x22400C74;
	constexpr uint32_t LAST_SIZE = 0x227FFFFC;
	constexpr uint32_t HEAP_VALUE = 0xB444802A;
	constexpr uint32_t LAST_VALUE = 0x00000002;
	constexpr uint32_t LAST_HELD = 0x802A0002;

	// 100 MHz: one SH-2 cycle is one FPGA clock, so the times below are the FPGA's.
	constexpr uint32_t HZ = 100000000;
	// A read asks the SDRAM 5 clocks after CS0 falls (3 to be seen, 2 to ask).
	constexpr int64_t ASK = 5;
	// A time at which a read asks `into` clocks after a refresh began.
	constexpr int64_t at(int64_t into) { return 10 * 782 + into - ASK; }
	constexpr int64_t AWAY = at(100);			// far from any refresh

	int failures = 0;
	int checks = 0;

	void check(const char* what, uint32_t got, uint32_t want)
	{
		checks++;
		if(got == want) return;
		failures++;
		std::printf("FAIL %s: %08X, want %08X\n", what, got, want);
	}

	// A fresh line, one read of the word `word` (0 to 3) of it.
	bool late(uint32_t word, int64_t cycles)
	{
		saturn::SarooRam r;
		return r.late(0x400000 + word * 2, cycles, HZ);
	}

	struct Rig
	{
		saturn::Cartridge cart{ saturn::Cartridge::RAM_4M_SAROO };
		std::unique_ptr<saturn::SystemBus> bus = std::make_unique<saturn::SystemBus>();
		int64_t now = AWAY;

		Rig()
		{
			bus->putCartridge(&cart);
			cart.clock = [this]() { return saturn::At29c010aTime{ now, HZ }; };
			bus->writeLong(HEAP_WORD, HEAP_VALUE);
			bus->writeLong(LAST_SIZE, LAST_VALUE);
		}

		// The console's walk: a far word, then the last size word at `when`, then again.
		void walk(const char* name, uint32_t asr0, int64_t when, uint32_t first)
		{
			bus->writeLong(ASR0, asr0);
			now = AWAY;
			bus->readLong(HEAP_WORD);
			now = when;
			check(name, bus->readLong(LAST_SIZE), first);
			check(name, bus->readLong(LAST_SIZE), LAST_VALUE);
		}
	};
}

int main()
{
	// Word 2 arrives at 3 + 9 + 2 = 14, plus what is left of a refresh; late past 22: a hold of 9 or 10.
	check("word 2, refresh just begun", late(2, at(0)), true);
	check("word 2, one clock in", late(2, at(1)), true);
	check("word 2, two clocks in", late(2, at(2)), false);
	check("word 2, no refresh", late(2, AWAY), false);
	// The line's first word is never late: 3 + 9 + 0 + 10 = 22.
	check("word 0, refresh just begun", late(0, at(0)), false);
	check("word 1, refresh just begun", late(1, at(0)), true);
	check("word 1, one clock in", late(1, at(1)), false);
	check("word 3, two clocks in", late(3, at(2)), true);
	check("word 3, three clocks in", late(3, at(3)), false);
	// The next refresh is 782 clocks on.
	check("word 2, the next refresh", late(2, at(782)), true);

	// The line held answers at once, refresh or not; another line misses again.
	{
		saturn::SarooRam r;
		r.late(0x400000, AWAY, HZ);
		check("a hit during a refresh", r.late(0x400004, at(0), HZ), false);
		check("another line during a refresh", r.late(0x40000C, at(0), HZ), true);
		r.reset();
		check("after the reset the line misses", r.late(0x40000C, at(0), HZ), true);
	}
	// The clocks of 28,636,360 SH-2 cycles are a second's.
	check("cycles to clocks", static_cast<uint32_t>(saturn::SarooRam::fpgaClock(28636360, 28636360)), 100000000u);

	// Through the bus
	{
		Rig r;
		r.walk("late, without the external wait", ASR0_WAIT_OFF, at(0), LAST_HELD);
		r.walk("late, with the external wait", ASR0_WAIT_ON, at(0), LAST_VALUE);
		r.walk("in time, without the external wait", ASR0_WAIT_OFF, AWAY, LAST_VALUE);
	}
	// The ID in CS1 is never late, and reading it leaves the SAROO's output as it was.
	{
		Rig r;
		r.bus->writeLong(ASR0, ASR0_WAIT_OFF);
		r.bus->readLong(HEAP_WORD);
		r.now = at(0);
		check("the ID without the external wait", r.bus->readLong(ID_LONG), ID_LONG_VALUE);
		check("the word after the ID", r.bus->readLong(LAST_SIZE), LAST_HELD);
	}

	// A saved state carries the line held and the word given (cart_state.cpp): loaded into a cartridge just put in, a
	// read of that line during a refresh is still a hit, and a late read still takes that word. Its control is the
	// state without the line, which makes the first read a late miss.
	{
		Rig a;
		a.bus->writeLong(ASR0, ASR0_WAIT_OFF);
		a.bus->readLong(HEAP_WORD);
		saturn::StateIo saved;
		a.cart.serialize(saved);
		Rig b;
		saturn::StateIo loaded(saved.data);
		b.cart.serialize(loaded);
		b.bus->writeLong(ASR0, ASR0_WAIT_OFF);
		b.now = at(0);
		check("after a load, the line held", b.bus->readLong(HEAP_WORD), HEAP_VALUE);
		Rig c;
		saturn::StateIo again(saved.data);
		c.cart.serialize(again);
		c.bus->writeLong(ASR0, ASR0_WAIT_OFF);
		c.now = at(0);
		check("after a load, the word given", c.bus->readLong(LAST_SIZE), LAST_HELD);
	}

	std::printf("%d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}
