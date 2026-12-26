/**
 *    Name:         dual_bus.cpp
 *    Description:  The bus the two SH-2s share (#307, #78): the console's figures for both at once. Each CPU runs, from
 *                  its cache, the loop of saturn-fullset's sdk/tests/bus_timing (8 accesses in a frame of DT, BF/S and
 *                  NOP, 4 states), written here from the SH7604 manual's instruction codes, both for ever, and each
 *                  one's cycles an access are taken as the disc's page takes them: (an iteration - 4) / 8. The
 *                  expected values are the console's (bus_timing 0.1.0, US Model 2 with SAROO, 27-11-2026 and again
 *                  21-12-2026), within the disc's 5% for a pair; the slave's alone, with the master off the bus, is
 *                  the control.
 *                  Controls: with the average shares before #307 the slave reading against a reading master gave 15.79
 *                  against 17.31, and both writing 5.58 against 8.89.
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */
#include "machine/machine.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace
{
	using namespace saturn;
	using namespace saturn::machine;

	// The boot ROM's size; power-on reset takes PC from vector 0 and SP from vector 1 (SH7604 manual, table 4.4), and
	// the slave's turnOn reads the same vectors: both CPUs start at PROGRAM_AT.
	constexpr size_t ROM_BYTES = 0x80000;
	constexpr uint32_t PROGRAM_AT = 0x400;
	constexpr uint32_t STACK = 0x06004000;
	// The cache control register (8.2.1), purge and enable; the flag and each CPU's own place, past the cache.
	constexpr uint32_t CCR = 0xFFFFFE92, CCR_ON = 0x11;
	constexpr uint32_t FLAG = 0x26000000, HIGH_M = 0x26001000, HIGH_S = 0x26002000, LOW_S = 0x20200000;
	constexpr int ACCESSES = 8, FRAME_STATES = 4;   // the loop's
	constexpr int TAKEN = 8000;                     // accesses a figure is taken over
	constexpr int SKIP_FRAMES = 3, FRAMES = 6;
	constexpr double TOLERANCE = 0.05;              // bus_timing.py's for a pair

	enum class Kernel { NONE, READ, WRITE };
	struct Side { Kernel kernel; uint32_t at; };

	void putLong(std::vector<uint8_t>& rom, uint32_t at, uint32_t v)
	{
		rom[at] = static_cast<uint8_t>(v >> 24); rom[at + 1] = static_cast<uint8_t>(v >> 16);
		rom[at + 2] = static_cast<uint8_t>(v >> 8); rom[at + 3] = static_cast<uint8_t>(v);
	}

	// The SH7604's instruction codes (hardware manual, section 6).
	struct Asm
	{
		std::vector<uint16_t> code;
		std::vector<std::pair<size_t, uint32_t>> literals;   // the MOV.L @(disp,PC) to fill, and its value
		size_t at() const { return code.size(); }
		void op(uint16_t w) { code.push_back(w); }
		void movl(int n, uint32_t v) { literals.push_back({ code.size(), v }); op(static_cast<uint16_t>(0xD000 | (n << 8))); }
		void movi(int n, int imm) { op(static_cast<uint16_t>(0xE000 | (n << 8) | (imm & 0xFF))); }
		void storeB(int n, int m) { op(static_cast<uint16_t>(0x2000 | (n << 8) | (m << 4))); }
		void storeL(int n, int m) { op(static_cast<uint16_t>(0x2002 | (n << 8) | (m << 4))); }
		void loadL(int n, int m) { op(static_cast<uint16_t>(0x6002 | (n << 8) | (m << 4))); }
		void cmpEq(int n, int m) { op(static_cast<uint16_t>(0x3000 | (n << 8) | (m << 4))); }
		void dt(int n) { op(static_cast<uint16_t>(0x4010 | (n << 8))); }
		void nop() { op(0x0009); }
		static uint16_t disp8(size_t from, size_t to) { return static_cast<uint16_t>((static_cast<int>(to) - static_cast<int>(from) - 2) & 0xFF); }
		void bfs(size_t to) { op(static_cast<uint16_t>(0x8F00 | disp8(at(), to))); }
		void kernel(const Side& s)
		{
			if(s.kernel == Kernel::NONE)
			{
				const size_t self = at();
				op(static_cast<uint16_t>(0xA000 | ((static_cast<int>(self) - static_cast<int>(at()) - 2) & 0xFFF)));
				nop();
				return;
			}
			movl(4, 0x7FFFFFFF);
			movl(5, s.at);
			while(at() & 7) nop();   // the loop on a cache line, as the disc's .align 4
			const size_t top = at();
			dt(4);
			for(int i = 0; i < ACCESSES; i++)
				if(s.kernel == Kernel::READ) loadL(i & 3, 5); else storeL(5, 0);
			bfs(top);
			nop();
		}
	};

	// Both CPUs boot the same ROM: the first to arrive, the master, writes `magic` to the flag and runs its side, and
	// the slave, which finds it there, runs its own.
	std::vector<uint8_t> programRom(const Side& master, const Side& slave, uint32_t magic)
	{
		Asm a;
		a.movl(1, CCR);
		a.movi(0, CCR_ON);
		a.storeB(1, 0);
		a.movl(1, FLAG);
		a.movl(2, magic);
		a.loadL(0, 1);
		a.cmpEq(0, 2);
		const size_t bt = a.at();
		a.op(0x8900);                        // BT to the slave's side
		a.storeL(1, 2);
		a.kernel(master);
		a.code[bt] |= Asm::disp8(bt, a.at());
		a.kernel(slave);

		std::vector<uint8_t> rom(ROM_BYTES, 0);
		putLong(rom, 0, PROGRAM_AT);
		putLong(rom, 4, STACK);
		uint32_t pool = (PROGRAM_AT + 2 * static_cast<uint32_t>(a.code.size()) + 3) & ~3u;
		for(const auto& l : a.literals)
		{
			const uint32_t from = PROGRAM_AT + 2 * static_cast<uint32_t>(l.first);
			a.code[l.first] |= static_cast<uint16_t>((pool - ((from & ~3u) + 4)) / 4);
			putLong(rom, pool, l.second);
			pool += 4;
		}
		for(size_t i = 0; i < a.code.size(); i++)
		{
			rom[PROGRAM_AT + 2 * i] = static_cast<uint8_t>(a.code[i] >> 8);
			rom[PROGRAM_AT + 2 * i + 1] = static_cast<uint8_t>(a.code[i]);
		}
		return rom;
	}

	struct Taken { int count = 0; int64_t first = 0, last = 0; };
	Taken taken[2];
	uint32_t places[2];
	bool taking = false;
	uint32_t magicOfRun = 0x42555300;

	void onAccess(Sh2& c, uint32_t addr, uint32_t, bool, uint32_t)
	{
		const int s = c.slave ? 1 : 0;
		if(!taking || addr != places[s] || taken[s].count > TAKEN) return;
		const int64_t now = c.cycles + c.busClock;
		if(taken[s].count == 0) taken[s].first = now;
		if(taken[s].count == TAKEN) taken[s].last = now;
		taken[s].count++;
	}

	int failures = 0;

	void check(bool ok, const std::string& what)
	{
		std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
		if(!ok) failures++;
	}

	// The pair run: each CPU's cycles an access, 0 for one off the bus.
	void run(const Side& master, const Side& slave, double figure[2])
	{
		build();
		const std::vector<uint8_t> rom = programRom(master, slave, ++magicOfRun);
		applyBios("dual_bus.bin", rom.data(), rom.size());
		places[0] = master.at; places[1] = slave.at;
		taken[0] = Taken(); taken[1] = Taken();
		Sh2::accessHook = onAccess;
		for(int f = 0; f < FRAMES; f++)
		{
			if(f == 1) { bus.smpcSlaveOn = true; cpuSlave->turnOn(); }
			taking = f >= SKIP_FRAMES;
			runFrame();
		}
		Sh2::accessHook = nullptr;
		for(int s = 0; s < 2; s++)
			figure[s] = taken[s].count > TAKEN
				? (static_cast<double>(taken[s].last - taken[s].first) * ACCESSES / TAKEN - FRAME_STATES) / ACCESSES : 0;
	}

	void pair(const std::string& name, double got, double console)
	{
		const bool ok = std::fabs(got - console) <= console * TOLERANCE;
		check(ok, name + ": " + std::to_string(got) + " cycles an access, the console's " + std::to_string(console));
	}
}

int main()
{
	double f[2];
	run({ Kernel::NONE, 0 }, { Kernel::READ, HIGH_S }, f);
	pair("control, the slave reading alone", f[1], 11.51);
	run({ Kernel::READ, HIGH_M }, { Kernel::READ, HIGH_S }, f);
	pair("the master reading against the slave reading", f[0], 16.61);
	pair("the slave reading against the master reading", f[1], 17.31);
	run({ Kernel::WRITE, HIGH_M }, { Kernel::WRITE, HIGH_S }, f);
	pair("the master writing against the slave writing", f[0], 8.89);
	run({ Kernel::READ, HIGH_M }, { Kernel::READ, LOW_S }, f);
	pair("the master reading against the slave reading low work RAM", f[0], 23.78);
	powerOff();
	std::printf(failures ? "FAILED: %d\n" : "all passed\n", failures);
	return failures ? 1 : 0;
}
