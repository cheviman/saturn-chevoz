/**
 *    Name:         ccr_flush.cpp
 *    Description:  CCR writes one after the other each land, none dropped for the next (#347). A boot ROM of ours runs
 *                  from the cache the three writes a flush ends with, CCR off, purge, CCR as it was (8.4.6, p. 224:
 *                  writing 1 to CP purges), over a line made stale through the cache-through area (8.5.2, p. 227: no
 *                  snoop), and reads the new value. Then the same three writes with the FRT's compare match A
 *                  interrupt brought on at each of a run of cycles, over a stack whose line holds older values: the
 *                  interrupt taken right after the restore stacks SR and PC while the cache is still off, and RTE must
 *                  return with them, not with what the line held. The expected values are the manual's: nothing here
 *                  is read from the emulator. The control: at least one interrupt of the run is taken right after
 *                  the restore.
 *                  Before the fix the line stayed (the restore took the purge's place): the read gave the old value,
 *                  and that interrupt's RTE went where the line said.
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */
#include "machine/machine.h"

#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace
{
	using namespace saturn;
	using namespace saturn::machine;

	// The boot ROM's size; power-on reset takes PC from vector 0 and SP from vector 1 (SH7604 manual, table 4.4).
	constexpr size_t ROM_BYTES = 0x80000;
	constexpr uint32_t PROGRAM_AT = 0x400;
	constexpr uint32_t STACK = 0x06004000;
	constexpr uint32_t THROUGH = 0x20000000;
	// CCR (8.2, p. 214) and its values: CE off, a purge with it off, on.
	constexpr uint32_t CCR = 0xFFFFFE92;
	constexpr int CCR_OFF_VALUE = 0x00, CCR_PURGE = 0x10, CCR_ON = 0x01;
	// The FRT (11.2, pp. 259-266) and its interrupt's level and vector (5.3, IPRB bits 11-8 and VCRC bits 6-0).
	constexpr uint32_t TIER = 0xFFFFFE10, FTCSR = 0xFFFFFE11, FRC = 0xFFFFFE12, OCRA = 0xFFFFFE14;
	constexpr uint32_t IPRB = 0xFFFFFE60, VCRC = 0xFFFFFE66;
	constexpr int OCIAE = 0x08, TIER_OFF = 0x00, CCLRA = 0x01;
	constexpr int FRT_LEVEL_IPRB = 0x0F00, VECTOR = 0x40, VCRC_VALUE = VECTOR;
	// The compare match comes OCRA counts of 8 cycles after FRC is cleared; a sled of NOPs before the writes, entered
	// STEPS - d instructions from its end, moves them one cycle at a time across it. The FRT's prescaler runs free,
	// so a second sled before FRC is cleared gives each of PASSES its own phase against it.
	constexpr int COMPARE = 12, STEPS = 120, PASSES = 16;
	constexpr uint32_t OLD = 0x11111111, NEW = 0x22222222;
	constexpr uint32_t X = 0x06002000;
	// What the program leaves, read through the bus: the first case's load, then the interrupts that returned by a
	// stale line, those taken right after the restore, and the passes done.
	constexpr uint32_t RESULT = 0x06001000;
	constexpr uint32_t LOADED = RESULT, STALE = RESULT + 4, AFTER = RESULT + 8, DONE = RESULT + 12;
	constexpr int FRAMES = 30;

	void putLong(std::vector<uint8_t>& rom, uint32_t at, uint32_t v)
	{
		rom[at] = static_cast<uint8_t>(v >> 24); rom[at + 1] = static_cast<uint8_t>(v >> 16);
		rom[at + 2] = static_cast<uint8_t>(v >> 8); rom[at + 3] = static_cast<uint8_t>(v);
	}

	// The SH7604's instruction codes (hardware manual, tables 2.12-2.17).
	struct Asm
	{
		std::vector<uint16_t> code;
		std::vector<std::pair<size_t, uint32_t>> literals;   // the MOV.L @(disp,PC) to fill, and its value
		size_t at() const { return code.size(); }
		uint32_t address(size_t i) const { return PROGRAM_AT + 2 * static_cast<uint32_t>(i); }
		void op(int w) { code.push_back(static_cast<uint16_t>(w)); }
		size_t movl(int n, uint32_t v) { literals.push_back({ code.size(), v }); op(0xD000 | (n << 8)); return literals.size() - 1; }
		void movi(int n, int imm) { op(0xE000 | (n << 8) | (imm & 0xFF)); }
		void mov(int n, int m) { op(0x6003 | (n << 8) | (m << 4)); }
		void storeB(int n, int m) { op(0x2000 | (n << 8) | (m << 4)); }
		void storeW(int n, int m) { op(0x2001 | (n << 8) | (m << 4)); }
		void storeL(int n, int m) { op(0x2002 | (n << 8) | (m << 4)); }
		void loadB(int n, int m) { op(0x6000 | (n << 8) | (m << 4)); }
		void loadL(int n, int m) { op(0x6002 | (n << 8) | (m << 4)); }
		void addi(int n, int imm) { op(0x7000 | (n << 8) | (imm & 0xFF)); }
		void add(int n, int m) { op(0x300C | (n << 8) | (m << 4)); }
		void or_(int n, int m) { op(0x200B | (n << 8) | (m << 4)); }
		void cmpEq(int n, int m) { op(0x3000 | (n << 8) | (m << 4)); }
		void tst(int n, int m) { op(0x2008 | (n << 8) | (m << 4)); }
		void ldcSr(int m) { op(0x400E | (m << 8)); }
		void ldcVbr(int m) { op(0x402E | (m << 8)); }
		void braf(int m) { op(0x0023 | (m << 8)); }
		void rte() { op(0x002B); }
		void nop() { op(0x0009); }
		void bt(size_t to) { op(0x8900 | ((static_cast<int>(to) - static_cast<int>(at()) - 2) & 0xFF)); }
		void bra(size_t to) { op(0xA000 | ((static_cast<int>(to) - static_cast<int>(at()) - 2) & 0xFFF)); }
		// A write to CCR (R1) and a read of it, which waits for it to land (7.11.2, pp. 210-211): the program's own
		// setting up, which must not rest on what is under test.
		void writeCcr(int m) { storeB(1, m); loadB(0, 1); }
		// The three writes of a flush, with what a compiler leaves between the first two: R1 CCR, R2-R4 the values.
		void flush()
		{
			while(at() & 1) nop();   // the first at 4n
			storeB(1, 2);
			nop(); nop(); nop();
			storeB(1, 3);
			storeB(1, 4);
		}
	};

	std::vector<uint8_t> programRom()
	{
		Asm a;
		a.movl(1, CCR);
		a.movi(2, CCR_OFF_VALUE);
		a.movi(3, CCR_PURGE);
		a.movi(4, CCR_ON);
		a.writeCcr(3);
		a.writeCcr(4);
		a.movi(0, 0);
		a.ldcVbr(0);
		a.movl(13, THROUGH);

		// The first case: X read into the cache, changed behind it, flushed, read again.
		a.movl(5, X | THROUGH);
		a.movl(6, OLD);
		a.storeL(5, 6);
		a.movl(7, X);
		a.loadL(0, 7);
		a.movl(6, NEW);
		a.storeL(5, 6);
		a.flush();
		for(int i = 0; i < 8; i++) a.nop();
		a.loadL(0, 7);
		a.movl(5, LOADED | THROUGH);
		a.storeL(5, 0);

		// The interrupt: its level and vector; R14 TIER, R11 the runs whose stacked PC is right after the restore,
		// R10 the returns by a stale line, R8 the step.
		a.movl(5, IPRB);
		a.movl(0, FRT_LEVEL_IPRB);
		a.storeW(5, 0);
		a.movl(5, VCRC);
		a.movl(0, VCRC_VALUE);
		a.storeW(5, 0);
		a.movl(14, TIER);
		a.movi(11, 0);
		a.movi(10, 0);
		a.movi(8, 0);
		a.movi(7, 0);                                 // the pass

		const size_t run = a.at();
		a.movi(0, 0x7F); a.addi(0, 0x71); a.ldcSr(0);   // I3-I0 = 15: masked while it is set up (0xF0)
		a.movi(0, TIER_OFF); a.storeB(14, 0);
		// The stack's line, with an older PC (stale) and SR in the places the exception will stack to, loaded.
		a.movl(15, STACK);
		a.movl(5, (STACK - 8) | THROUGH);
		const size_t staleLiteral = a.movl(6, 0);
		a.storeL(5, 6);
		a.addi(5, 4);
		a.movi(6, 0);
		a.storeL(5, 6);
		a.writeCcr(3); a.writeCcr(4);
		a.movl(5, STACK - 8);
		a.loadL(0, 5);
		a.movi(9, 0);                                 // set by the handler
		a.mov(0, 7);
		a.add(0, 0);
		a.braf(0);
		a.nop();
		for(int i = 0; i < PASSES; i++) a.nop();
		// FRC = 0, OCRA, the flag cleared (read, then written 0), the interrupt enabled and unmasked.
		a.movl(5, FTCSR); a.loadB(0, 5); a.movi(0, CCLRA); a.storeB(5, 0);
		a.movl(5, OCRA); a.movi(0, 0); a.storeB(5, 0); a.addi(5, 1); a.movi(0, COMPARE); a.storeB(5, 0);
		a.movl(5, FRC); a.movi(0, 0); a.storeB(5, 0); a.addi(5, 1); a.storeB(5, 0);
		a.movi(0, OCIAE); a.storeB(14, 0);
		a.movi(0, 0); a.ldcSr(0);
		// Into the sled, STEPS - R8 instructions from its end.
		a.mov(0, 8);
		a.add(0, 0);
		a.braf(0);
		a.nop();
		for(int i = 0; i < STEPS; i++) a.nop();
		a.flush();
		const size_t afterRestore = a.at();
		a.nop();                                      // so that only the boundary after the restore stacks it
		const size_t wait = a.at();
		a.tst(9, 9);
		a.bt(wait);
		const size_t next = a.at();
		a.addi(8, 1);
		a.movi(0, STEPS);
		a.cmpEq(8, 0);
		a.bt(a.at() + 3);                             // over the BRA and its slot: the pass is done
		a.bra(run);
		a.nop();
		a.movi(8, 0);
		a.addi(7, 1);
		a.movi(0, PASSES);
		a.cmpEq(7, 0);
		a.bt(a.at() + 3);
		a.bra(run);
		a.nop();
		a.movl(5, STALE | THROUGH); a.storeL(5, 10);
		a.movl(5, AFTER | THROUGH); a.storeL(5, 11);
		a.movl(5, DONE | THROUGH); a.storeL(5, 7);
		const size_t end = a.at();
		a.bra(end);
		a.nop();

		// Where an RTE by the stale line lands: counted, and on to the next run.
		a.literals[staleLiteral].second = a.address(a.at());
		a.addi(10, 1);
		a.movl(15, STACK);
		a.bra(next);
		a.nop();

		// The handler: whether the stacked PC is right after the restore, the FRT's interrupt off.
		const size_t handler = a.at();
		a.mov(12, 15);
		a.or_(12, 13);
		a.loadL(12, 12);
		const size_t afterLiteral = a.movl(6, 0);
		a.literals[afterLiteral].second = a.address(afterRestore);
		a.movi(9, 1);
		a.cmpEq(12, 6);
		a.op(0x8B00);                                 // BF, over the count
		a.addi(11, 1);
		a.movi(6, TIER_OFF);
		a.storeB(14, 6);
		a.rte();
		a.nop();

		std::vector<uint8_t> rom(ROM_BYTES, 0);
		putLong(rom, 0, PROGRAM_AT);
		putLong(rom, 4, STACK);
		putLong(rom, VECTOR * 4, a.address(handler));
		uint32_t pool = (a.address(a.code.size()) + 3) & ~3u;
		for(const auto& l : a.literals)
		{
			const uint32_t from = a.address(l.first);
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

	int failures = 0;

	void check(bool ok, const std::string& what)
	{
		std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
		if(!ok) failures++;
	}
}

int main()
{
	build();
	const std::vector<uint8_t> rom = programRom();
	applyBios("ccr_flush.bin", rom.data(), rom.size());
	for(int f = 0; f < FRAMES; f++) runFrame();
	const uint32_t loaded = bus.readLong(LOADED), stale = bus.readLong(STALE), after = bus.readLong(AFTER);
	const uint32_t done = bus.readLong(DONE);
	char line[160];
	std::snprintf(line, sizeof line, "a read after CCR off, purge, restore gives the new value (%08X)", loaded);
	check(loaded == NEW, line);
	std::snprintf(line, sizeof line, "the %d passes of %d runs ran (%u)", PASSES, STEPS, done);
	check(done == PASSES, line);
	std::snprintf(line, sizeof line, "control: an interrupt taken right after the restore (%u)", after);
	check(after > 0, line);
	std::snprintf(line, sizeof line, "every RTE returned by what was stacked, not by the line's older values (%u did not)", stale);
	check(stale == 0, line);
	powerOff();
	std::printf(failures ? "FAILED: %d\n" : "all passed\n", failures);
	return failures ? 1 : 0;
}
