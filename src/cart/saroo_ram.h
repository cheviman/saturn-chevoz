/**
 *    Name:         saroo_ram.h
 *    Description:  When the 4 MB RAM cartridge as a SAROO serves it is late for a read (#228): the FPGA's line of 8
 *                  bytes, its SDRAM and its refresh, in the FPGA's clocks. Read from the SAROO's own FPGA sources
 *                  (tpunix/SAROO, GPL-3.0, tag v0.9, c31bf619: the firmware of the console the figures were measured
 *                  on), described here in our own words; none of its code is copied. Line numbers are that tag's.
 *    Version:      0.1.0
 *    Created:      01-01-2027
 *    Modified:     01-01-2027
 *    Author:       Sebastian Toyos
 */

#pragma once

#include <cstdint>

namespace saturn {

// The FPGA's clock, the 50 MHz crystal doubled (mainpll.v:102-104): 10 ns a clock.
constexpr int64_t SAROO_FPGA_HZ = 100000000;

// The chip select passes three registers before a read is seen (SSMaster.v:449-453, 462): the cartridge decides on the
// third clock edge after CS0 falls. A read of the line it holds puts the word on the bus at that edge (cachebus.v:75-78).
//? The phase between the Saturn's bus and the FPGA's clock isn't in the sources: CS0 is taken to fall on an FPGA edge,
//? which gives the latest of the 2 to 3 clocks.
constexpr int64_t SAROO_SEEN = 3;

// A read of another line pulls WAIT low at that edge (cachebus.v:81) and asks the SDRAM for all 8 bytes from the
// line's start (memhub.v:140-141), whichever word was wanted. Every access opens its row and closes it when done (the
// column address sets auto-precharge, tsdram.v:111-115; ACTIVE from idle, tsdram.v:226-251), so there is no open row
// to hit. The words come back one a clock, first to last (cacheblk.v:67-70, 103-104), and WAIT is released when the
// wanted one has arrived (cachebus.v:108-111): 9 clocks after the decision for the line's first word, one more for
// each after it, with the SDRAM idle.
constexpr int64_t SAROO_MISS_FIRST_WORD = 9;

// A refresh takes the SDRAM first (tsdram.v:223-225, 253-259): a read asking while one runs waits for what is left of
// it, at most 10 clocks. A read asks 2 clocks after the decision (cachebus.v:82, memhub.v:143, tsdram.v:226).
constexpr int64_t SAROO_REFRESH_CLOCKS = 10;
constexpr int64_t SAROO_ASK_AFTER_SEEN = 2;
// The refresh timer: reloaded with 781 (reg_sdram's value at reset, SSMaster.v:235; tsdram.v:135-157).
//? One more clock for the request to be seen gives 782. The FPGA also refreshes on each fall of the A-bus's FC1
//? (SSMaster.v:455-460, tsdram.v:152), the Saturn's own refresh cycles, whose timing under AREF isn't known: not
//? modelled. Nor is the phase of the timer against the Saturn: taken to start at the machine's cycle 0. Nor whether
//? the microcontroller's firmware writes another period (SSMaster.v:238).
constexpr int64_t SAROO_REFRESH_PERIOD = 782;

// When the SCU takes the data with CS0's external wait off, in FPGA clocks from CS0's fall: 22, 220 ns.
//? Neither the sources nor the SCU manual give it (its chart, Figure 3.29, isn't readable in our copy). Chosen from
//? the console's two runs (cheviman/saturn-fullset#29): cart_reads 0.1, which read in address order and so missed only
//? on a line's first word, had no wrong read in 10 million, so the SCU waits for the latest such word, a refresh in
//? front: SAROO_SEEN + SAROO_MISS_FIRST_WORD + SAROO_REFRESH_CLOCKS. cart_reads 0.2, which jumps to words 2 bytes
//? pairs into a line, had some: they arrive 2 clocks later and can miss it. The choice is the latest value that keeps
//? the first of these; nothing here was set to reach a count.
constexpr int64_t SAROO_SCU_TAKES = SAROO_SEEN + SAROO_MISS_FIRST_WORD + SAROO_REFRESH_CLOCKS;

//? Not modelled: the microcontroller's own accesses to the same SDRAM (the CD's sectors go through it: memhub.v's
//? port B), which on the console raises the wrong reads from about 30 a repetition to about 1,650 with the disc being
//? read; and a write the FPGA is still doing when the next read comes, whose read pulse it then misses
//? (cachebus.v:75-98).
class SarooRam
{
public:
	// One 16-bit read cycle of CS0 at the offset `addr` inside the slot, `cycles` of the SH-2 at `hz`. True when the
	// word isn't on the lines when the SCU takes the data, which only a read without the external wait sees.
	bool late(uint32_t addr, int64_t cycles, uint32_t hz)
	{
		const uint32_t line = addr >> LINE_SHIFT;
		if(line == heldLine) return false;
		heldLine = line;
		if(hz == 0) return false;
		const int64_t asked = fpgaClock(cycles, hz) + SAROO_SEEN + SAROO_ASK_AFTER_SEEN;
		const int64_t into = asked % SAROO_REFRESH_PERIOD;
		const int64_t held = into < SAROO_REFRESH_CLOCKS ? SAROO_REFRESH_CLOCKS - into : 0;
		const int64_t word = (addr >> 1) & WORD_MASK;
		return SAROO_SEEN + SAROO_MISS_FIRST_WORD + word + held > SAROO_SCU_TAKES;
	}
	// The FPGA's reset: no line held (cacheblk.v:78).
	void reset() { heldLine = NO_LINE; }

	// The line held, by its offset in 8-byte units: the machine's state.
	uint32_t heldLine = NO_LINE;

	static constexpr uint32_t NO_LINE = 0xFFFFFFFF;

	// SH-2 cycles to FPGA clocks, whole, without overflowing.
	static int64_t fpgaClock(int64_t cycles, uint32_t hz)
	{
		return (cycles / hz) * SAROO_FPGA_HZ + (cycles % hz) * SAROO_FPGA_HZ / hz;
	}

private:
	static constexpr uint32_t LINE_SHIFT = 3;		// 8 bytes (cache_addr is bits 25-3, cacheblk.v:50)
	static constexpr uint32_t WORD_MASK = 3;		// 4 words of 16 bits
};

} // namespace saturn
