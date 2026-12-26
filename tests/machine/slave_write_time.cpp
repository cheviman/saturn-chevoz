/**
 *    Name:         slave_write_time.cpp
 *    Description:  An SMPC command and an SCU DMA are timed from the write of the CPU that made them (#305). The slave
 *                  SH-2 runs its share of a scheduler segment after the master's; what it started was timed from where
 *                  the master stood, the segment's end. One program, written here from the SH7604 manual's instruction
 *                  codes (the ROM holds no Sega code), run by the master alone and then by the slave with the master
 *                  asleep in a loop: START_COUNT times, at a delay that grows each time so the writes fall all over the
 *                  segments, it starts a command or a transfer, polls until it has ended and writes a marker. The span
 *                  from the start's write to the marker's, both on the writer's own clock (Sh2::cycles + busClock):
 *                    - RESENAB (the slave may issue it, ST-169-R1 Table 2.5, p. 20), 30 us (p. 25, at least), polled
 *                      on SF: between the command's time and that plus one pass of the poll loop (SPAN_SLACK);
 *                    - an SCU DMA of 1 KB, work RAM to VDP2 VRAM, polled on DSTA's D0MV (SCU User's Manual, pp.
 *                      48-49): the same span as the master's, which was right already, within SPAN_SLACK. The two
 *                      SH-2s are the same chip (SH7604) running the same code alone on the bus.
 *                  Control: before #305 the slave's ran from 829 to 1427 cycles for the command and from 278 to 875
 *                  for the transfer, the master's 522 to 528.
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */
#include "machine/machine.h"

#include <algorithm>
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
	// Through the cache-through partition: the SMPC's COMREG and SF (ST-169-R1), the SCU's level 0 registers and DSTA
	// (SCU User's Manual, Figure 1.3), and the marker in work RAM high.
	constexpr uint32_t COMREG = 0x2010001F, SF = 0x20100063;
	constexpr uint32_t D0R = 0x25FE0000, D0W = 0x25FE0004, D0C = 0x25FE0008, D0AD = 0x25FE000C, D0EN = 0x25FE0010;
	constexpr uint32_t D0MD = 0x25FE0014, DSTA = 0x25FE007C;
	constexpr uint32_t MARK = 0x26000100, FLAG = 0x26000000;
	// Read from work RAM high, written to VDP2 VRAM: read add 4, write add 2 (D0AD 101H, pp. 43-44), the immediate
	// start factor (7, p. 163) and DxEN's enable and go bits (p. 45).
	constexpr uint32_t SOURCE = 0x06000000, DEST = 0x25E00000, DMA_BYTES = 0x400, DMA_ADD = 0x101, DMA_GO = 0x101;
	constexpr int START_COUNT = 40;
	// The command's time (ST-169-R1 p. 25).
	constexpr double RESENAB_US = 30.0;
	// What a span may be over: one pass of the poll loop (a read of the SMPC or the SCU with its waits, TST, BF) and the
	// marker's write, far under this; the segment left after a write averages over 250 cycles.
	constexpr int64_t SPAN_SLACK = 64;

	enum class Kind { SMPC, DMA };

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
		void addi(int n, int imm) { op(static_cast<uint16_t>(0x7000 | (n << 8) | (imm & 0xFF))); }
		void mov(int n, int m) { op(static_cast<uint16_t>(0x6003 | (n << 8) | (m << 4))); }
		void storeB(int n, int m) { op(static_cast<uint16_t>(0x2000 | (n << 8) | (m << 4))); }
		void storeL(int n, int m) { op(static_cast<uint16_t>(0x2002 | (n << 8) | (m << 4))); }
		void loadB(int n, int m) { op(static_cast<uint16_t>(0x6000 | (n << 8) | (m << 4))); }
		void loadL(int n, int m) { op(static_cast<uint16_t>(0x6002 | (n << 8) | (m << 4))); }
		void tst(int imm) { op(static_cast<uint16_t>(0xC800 | (imm & 0xFF))); }
		void dt(int n) { op(static_cast<uint16_t>(0x4010 | (n << 8))); }
		void cmpEq(int n, int m) { op(static_cast<uint16_t>(0x3000 | (n << 8) | (m << 4))); }
		void bra(size_t to) { op(static_cast<uint16_t>(0xA000 | ((static_cast<int>(to) - static_cast<int>(at()) - 2) & 0xFFF))); }
		void bf(size_t to) { op(static_cast<uint16_t>(0x8B00 | ((static_cast<int>(to) - static_cast<int>(at()) - 2) & 0xFF))); }
	};

	// forSlave: both CPUs boot the same ROM, so the first to arrive, the master, writes `magic` to a flag and loops,
	// and the slave, which finds it there, runs the test.
	std::vector<uint8_t> programRom(Kind kind, bool forSlave, uint32_t magic)
	{
		Asm a;
		if(forSlave)
		{
			a.movl(1, FLAG);
			a.movl(2, magic);
			a.loadL(0, 1);
			a.cmpEq(0, 2);
			const size_t bt = a.at();
			a.op(0x8900);                        // BT to the test
			a.storeL(1, 2);
			const size_t self = a.at();
			a.bra(self);
			a.op(0x0009);
			a.code[bt] |= static_cast<uint16_t>((a.at() - bt - 2) & 0xFF);
		}
		a.movl(3, MARK);
		a.movi(6, START_COUNT);
		a.movi(7, 0);
		if(kind == Kind::SMPC) { a.movl(1, COMREG); a.movl(2, SF); }
		else
		{
			const uint32_t regs[][2] = { { D0R, SOURCE }, { D0W, DEST }, { D0C, DMA_BYTES }, { D0AD, DMA_ADD }, { D0MD, 7 } };
			for(const auto& r : regs) { a.movl(1, r[0]); a.movl(0, r[1]); a.storeL(1, 0); }
			a.movl(1, D0EN); a.movl(2, DSTA); a.movl(8, DMA_GO);
		}
		const size_t loop = a.at();
		if(kind == Kind::SMPC)
		{
			a.movi(0, 1); a.storeB(2, 0);          // SF = 1
			a.movi(0, 0x19); a.storeB(1, 0);       // RESENAB
			const size_t poll = a.at();
			a.loadB(0, 2); a.tst(1); a.bf(poll);
		}
		else
		{
			a.storeL(1, 8);
			const size_t poll = a.at();
			a.loadL(0, 2); a.tst(0x10); a.bf(poll);   // D0MV, bit 4
		}
		a.storeL(3, 6);
		a.addi(7, 13);
		a.mov(4, 7);
		const size_t wait = a.at();
		a.dt(4); a.bf(wait);
		a.dt(6); a.bf(loop);
		const size_t self = a.at();
		a.bra(self);
		a.op(0x0009);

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

	// A magic of its own each run: work RAM may keep the last one's flag.
	uint32_t magicOfRun = 0x4D415354;
	bool bySlave = false;
	Kind running = Kind::SMPC;
	int64_t startedAt = -1;
	std::vector<int64_t> spans;

	void onAccess(Sh2& c, uint32_t addr, uint32_t, bool write, uint32_t)
	{
		if(!write || c.slave != bySlave) return;
		const uint32_t a = addr & 0x07FFFFFF;
		const uint32_t start = running == Kind::SMPC ? COMREG : D0EN;
		if(a == (start & 0x07FFFFFF)) startedAt = c.cycles + c.busClock;
		else if(a == (MARK & 0x07FFFFFF) && startedAt >= 0)
		{
			spans.push_back(c.cycles + c.busClock - startedAt);
			startedAt = -1;
		}
	}

	// The program run by one of the CPUs: the spans of its starts.
	std::vector<int64_t> run(Kind kind, bool slave)
	{
		build();
		const std::vector<uint8_t> rom = programRom(kind, slave, ++magicOfRun);
		applyBios("slave_write_time.bin", rom.data(), rom.size());
		bySlave = slave; running = kind; startedAt = -1; spans.clear();
		Sh2::accessHook = onAccess;
		for(int f = 0; f < 6; f++)
		{
			if(f == 1 && slave)
			{
				bus.smpcSlaveOn = true;
				cpuSlave->turnOn();
			}
			runFrame();
		}
		Sh2::accessHook = nullptr;
		return spans;
	}

	int failures = 0;

	void check(bool ok, const std::string& what)
	{
		std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
		if(!ok) failures++;
	}

	struct Range { int64_t min, max; };

	Range rangeOf(const std::vector<int64_t>& v)
	{
		if(v.empty()) return { -1, -1 };
		return { *std::min_element(v.begin(), v.end()), *std::max_element(v.begin(), v.end()) };
	}
}

int main()
{
	std::vector<int64_t> smpc[2], dma[2];
	for(int s = 0; s < 2; s++) smpc[s] = run(Kind::SMPC, s == 1);
	const int64_t command = static_cast<int64_t>(std::ceil(RESENAB_US * static_cast<double>(bus.clockHz()) / 1e6));
	for(int s = 0; s < 2; s++) dma[s] = run(Kind::DMA, s == 1);
	powerOff();

	for(int s = 0; s < 2; s++)
	{
		const std::string who = s ? "slave" : "master";
		const Range c = rangeOf(smpc[s]), d = rangeOf(dma[s]), m = rangeOf(dma[0]);
		check(static_cast<int>(smpc[s].size()) == START_COUNT && static_cast<int>(dma[s].size()) == START_COUNT,
			"control: the " + who + " made its " + std::to_string(START_COUNT) + " commands and transfers (" +
			std::to_string(smpc[s].size()) + ", " + std::to_string(dma[s].size()) + ")");
		check(c.min >= command && c.max <= command + SPAN_SLACK, "the " + who + "'s RESENAB is seen ended " +
			std::to_string(c.min) + " to " + std::to_string(c.max) + " cycles after its write, the command's " +
			std::to_string(command) + " to " + std::to_string(command + SPAN_SLACK));
		check(d.min >= m.min - SPAN_SLACK && d.max <= m.max + SPAN_SLACK, "the " + who + "'s SCU DMA is seen ended " +
			std::to_string(d.min) + " to " + std::to_string(d.max) + " cycles after its write, the master's " +
			std::to_string(m.min) + " to " + std::to_string(m.max));
	}
	std::printf(failures ? "FAILED: %d\n" : "all passed\n", failures);
	return failures ? 1 : 0;
}
