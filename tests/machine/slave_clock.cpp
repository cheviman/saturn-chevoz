/**
 *    Name:         slave_clock.cpp
 *    Description:  The slave SH-2's clock against the system clock across the doorbell's bursts (#267). Both SH-2s run
 *                  on the one system clock (SMPC manual ST-169-R1, p. 3, Table 1.1: both at 26.8741 or 28.6364 MHz),
 *                  so over any run each one's cycle counter grows as the clock does, and where it stands on the clock
 *                  (Sh2::cycles + Sh2::busClock) only goes forward. The program, written here from the SH7604
 *                  manual's instruction codes (the ROM holds no Sega code): the master rings the slave's doorbell
 *                  (a word write to 01000000H-017FFFFFH, which the bus turns into the slave's input capture) every
 *                  8,000 cycles or so; the slave counts in a loop that no idle detector takes for idle, writing the
 *                  count each pass, so every ring's burst runs it 400 steps inside the master's write.
 *                  Checks, from the frame after the slave's power-on: the slave's counter grew by the clock's growth
 *                  within DRIFT_BOUND either way, and so did the master's (at each end of the run a counter stands up
 *                  to DRIFT_BOUND past the clock, so the difference of the two is that much either way: with #307 the
 *                  slave stood 563 past it at the first frame's end and on it at the last); at every write of the slave its cycles + busClock is
 *                  at or past where the last one stood. The control: the bursts ran (the bus counted their cycles
 *                  every frame) and the slave counted.
 *                  Before #267 the slave's counter ran each burst's cycles past the clock (2,588,268 in frames
 *                  3-59 here, about 45,000 a frame) and its cycles + busClock went back at its next segment (3,190
 *                  times, by up to 807 cycles).
 *    Version:      0.1.1
 *    Created:      21-12-2026
 *    Modified:     26-12-2026 (0.1.1: #307, the drift either way), 21-12-2026
 *    Author:       Sebastian Toyos
 */
#include "machine/machine.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace
{
	using namespace saturn;
	using namespace saturn::machine;

	// The boot ROM's size (512 KB, 00000000H-0007FFFFH). Power-on reset takes PC from vector 0 and SP from vector 1
	// (SH7604 manual, table 4.4); the slave's turnOn reads the same vectors, so both CPUs start at PROGRAM_AT and tell
	// themselves apart by the magic the master writes first.
	constexpr size_t ROM_BYTES = 0x80000;
	constexpr uint32_t PROGRAM_AT = 0x400;
	constexpr uint32_t STACK = 0x06004000;
	// Work RAM high through the cache-through partition (20000000H up): the flag and the slave's count.
	constexpr uint32_t FLAG_ADDR = 0x26000000;
	constexpr uint32_t COUNT_ADDR = 0x26000100;
	constexpr uint32_t MAGIC = 0x4D415354;
	// The slave's doorbell: a word write in the low half of the input capture range (system_bus.cpp).
	constexpr uint32_t DOORBELL = 0x21000000;
	// The master's wait between rings: DT and a taken BF, 1 + 3 states a pass (SH7604 manual, section 6).
	constexpr uint32_t DELAY = 2000;

	// The program and its literal pool; each MOV.L @(disp,PC) reads (PC & ~3) + 4 + disp * 4, each branch goes to
	// PC + 4 + disp * 2 (SH7604 manual, section 6).
	const uint16_t PROGRAM[] = {
		0xD108,   // 400  mov.l  @(FLAG_ADDR),r1
		0xD209,   // 402  mov.l  @(MAGIC),r2
		0x6012,   // 404  mov.l  @r1,r0
		0x3020,   // 406  cmp/eq r2,r0
		0x8907,   // 408  bt     slave (41A)
		0x2122,   // 40A  mov.l  r2,@r1          the master marks itself
		0xD307,   // 40C  mov.l  @(DOORBELL),r3
		0x2301,   // 40E  ring: mov.w r0,@r3     the slave's doorbell
		0xD407,   // 410  mov.l  @(DELAY),r4
		0x4410,   // 412  wait: dt r4
		0x8BFD,   // 414  bf     wait (412)
		0xAFFA,   // 416  bra    ring (40E)
		0x0009,   // 418  nop
		0xD506,   // 41A  slave: mov.l @(COUNT_ADDR),r5
		0x7401,   // 41C  count: add #1,r4
		0x2542,   // 41E  mov.l  r4,@r5
		0xAFFC,   // 420  bra    count (41C)
		0x0009,   // 422  nop
	};
	constexpr uint32_t POOL_AT = 0x424;
	const uint32_t POOL[] = { FLAG_ADDR, MAGIC, DOORBELL, DELAY, COUNT_ADDR };

	// The slave is powered on after these frames, as a program's SSHON would; the checks start a frame later.
	constexpr int SLAVE_ON_FRAME = 2;
	constexpr int DEFAULT_FRAMES = 60;
	// What a counter may stand past the clock at a frame's end: its last instruction's overshoot, or a burst run
	// ahead of its part of the segment, 400 steps of at most 10 cycles here (the slave's loop: ADD, MOV.L to work
	// RAM with its wait, BRA and its slot). Before #267 the slave's ran past it by about 45,000 cycles a frame.
	constexpr int64_t DRIFT_BOUND = 4000;

	void putLong(std::vector<uint8_t>& rom, uint32_t at, uint32_t v)
	{
		rom[at] = static_cast<uint8_t>(v >> 24); rom[at + 1] = static_cast<uint8_t>(v >> 16);
		rom[at + 2] = static_cast<uint8_t>(v >> 8); rom[at + 3] = static_cast<uint8_t>(v);
	}

	std::vector<uint8_t> programRom()
	{
		std::vector<uint8_t> rom(ROM_BYTES, 0);
		putLong(rom, 0, PROGRAM_AT);
		putLong(rom, 4, STACK);
		uint32_t at = PROGRAM_AT;
		for(uint16_t op : PROGRAM) { rom[at] = static_cast<uint8_t>(op >> 8); rom[at + 1] = static_cast<uint8_t>(op); at += 2; }
		at = POOL_AT;
		for(uint32_t v : POOL) { putLong(rom, at, v); at += 4; }
		return rom;
	}

	// The slave's writes of its count: where it stood on the clock at each, and how often that was behind the last.
	int64_t lastPlace = INT64_MIN;
	uint64_t slaveWrites = 0;
	uint64_t wentBack = 0;
	int64_t mostBack = 0;

	void onAccess(Sh2& c, uint32_t addr, uint32_t, bool write, uint32_t)
	{
		if(!c.slave || !write || (addr & 0x07FFFFFF) != (COUNT_ADDR & 0x07FFFFFF)) return;
		const int64_t place = c.cycles + c.busClock;
		slaveWrites++;
		if(place < lastPlace) { wentBack++; if(lastPlace - place > mostBack) mostBack = lastPlace - place; }
		lastPlace = place;
	}

	int failures = 0;

	void check(bool ok, const std::string& what)
	{
		std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
		if(!ok) failures++;
	}
}

int main(int argc, char** argv)
{
	const int frames = argc > 1 ? std::atoi(argv[1]) : DEFAULT_FRAMES;
	build();
	const std::vector<uint8_t> rom = programRom();
	applyBios("slave_clock.bin", rom.data(), rom.size());
	Sh2::accessHook = onAccess;

	int64_t clockFrom = 0, masterFrom = 0, slaveFrom = 0;
	int framesWithBurst = 0, framesChecked = 0;
	for(int f = 0; f < frames; f++)
	{
		if(f == SLAVE_ON_FRAME) { bus.smpcSlaveOn = true; cpuSlave->turnOn(); }
		runFrame();
		if(f == SLAVE_ON_FRAME)
		{
			clockFrom = plan.cycle; masterFrom = cpu->cycles; slaveFrom = cpuSlave->cycles;
			slaveWrites = 0; wentBack = 0; mostBack = 0;
		}
		else if(f > SLAVE_ON_FRAME)
		{
			framesChecked++;
			if(bus.doorbellBurstCycles > 0) framesWithBurst++;
		}
	}
	Sh2::accessHook = nullptr;
	const int64_t clock = plan.cycle - clockFrom;
	const int64_t slaveDrift = (cpuSlave->cycles - slaveFrom) - clock;
	const int64_t masterDrift = (cpu->cycles - masterFrom) - clock;
	std::printf("frames %d-%d: clock %lld cycles, master %+lld past it, slave %+lld past it; %llu slave writes\n",
		SLAVE_ON_FRAME + 1, frames - 1, static_cast<long long>(clock), static_cast<long long>(masterDrift),
		static_cast<long long>(slaveDrift), static_cast<unsigned long long>(slaveWrites));

	check(framesChecked > 0 && framesWithBurst == framesChecked, "control: the doorbell's bursts ran the slave in each of the " +
		std::to_string(framesChecked) + " frames (" + std::to_string(framesWithBurst) + ")");
	check(slaveWrites > 0 && !cpu->halted && !cpuSlave->halted, "control: the slave counted, " + std::to_string(slaveWrites) + " writes");
	check(masterDrift >= -DRIFT_BOUND && masterDrift <= DRIFT_BOUND, "the master's counter grew by the clock's growth, " +
		std::to_string(masterDrift) + " cycles past it, at most " + std::to_string(DRIFT_BOUND));
	check(slaveDrift >= -DRIFT_BOUND && slaveDrift <= DRIFT_BOUND, "the slave's counter grew by the clock's growth, " +
		std::to_string(slaveDrift) + " cycles past it, at most " + std::to_string(DRIFT_BOUND));
	check(wentBack == 0, "the slave's cycles + busClock never went back between its writes: " + std::to_string(wentBack) +
		" times, by " + std::to_string(mostBack) + " cycles at most");
	powerOff();
	std::printf(failures ? "FAILED: %d\n" : "all passed\n", failures);
	return failures ? 1 : 0;
}
