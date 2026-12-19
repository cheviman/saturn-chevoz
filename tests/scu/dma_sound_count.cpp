/**
 *    Name:         dma_sound_count.cpp
 *    Description:  The console's count of a level-2 SCU DMA into sound RAM (#206), run on the native: the master,
 *                  running adds from its cache, counts from the D2EN write to the end interrupt, whose handler on
 *                  vector 49H stores the count. The settings are the console disc's (spec/sgl/records/
 *                  pcm_console.txt, Saturn with SAROO, 06-12-2026): source in work RAM-H aligned or at 2 mod 16, D2W
 *                  05A7F000H, D2AD 101H, D2MD 7, IMS with only bit 9 open, SR I=5, 512 adds and then a loop that
 *                  adds 1 a round until the handler has run. Each size runs three times from each source, and every
 *                  count must fall in the console's range for its size. The two controls are the console's: with
 *                  the end masked no interrupt comes and IST bit 9 is set, and with D2EN written 0 none comes. The
 *                  program is written here from the SH7604 manual's codes and the SCU manual's registers; the ROM
 *                  holds no Sega code: the loop and the order before D2EN are the console disc's own, as its author
 *                  gave them (#206), and the loop sits 4 bytes into its cache line as it did there. With the best
 *                  case put back for this transfer (system_bus.cpp, SCU_DMA_SOUND_START_CYCLES 0 and
 *                  SCU_DMA_SOUND_WRITE_HUNDREDTHS 100) every size fails (0, 0, 1, 2, 3, 6, 30 and 510 adds), as the
 *                  native of 1129befd did on the console's disc (0, 0, 1, 1, 2, 5, 29, 509).
 *    Version:      0.1.1
 *    Created:      07-12-2026
 *    Modified:     07-12-2026
 *    Author:       Sebastian Toyos
 */
#include "machine/machine.h"

#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

namespace
{
	using namespace saturn::machine;

	// The boot ROM (512 KB from 00000000H) and its vector table: 4 bytes a vector, power-on reset's PC and SP in
	// vectors 0 and 1 (SH7604 manual, tables 4.3 and 4.4).
	constexpr size_t ROM_BYTES = 0x80000;
	constexpr uint32_t VECTORS = 128;
	constexpr uint32_t CODE_AT = 0x400;
	constexpr uint32_t STACK_AT = 0x06080000;   // work RAM-H

	// The SCU (SCU User's Manual: Table 3.1 p. 40; level 2's set registers from 25FE0040H, 20H a level; IMS and IST,
	// Figures 3.21 and 3.22, pp. 57-58; Table 2.1, p. 27: level 2's end is IST bit 9, vector 49H)
	constexpr uint32_t SCU_LEVEL2 = 0x25FE0040;
	constexpr uint32_t OFF_R = 0x00, OFF_W = 0x04, OFF_C = 0x08, OFF_AD = 0x0C, OFF_EN = 0x10, OFF_MD = 0x14;
	constexpr uint32_t SCU_IMS = 0x25FE00A0;
	constexpr uint32_t OFF_IMS = 0x00, OFF_IST = 0x04;
	constexpr uint32_t VEC_LEVEL2_END = 0x49;
	constexpr uint32_t IST_BIT_LEVEL2_END = 9;
	// The console disc's settings (pcm_console.txt)
	constexpr uint32_t IMS_LEVEL2_ONLY = ~(1u << IST_BIT_LEVEL2_END);
	constexpr uint32_t IMS_ALL_MASKED = 0xFFFFFFFF;
	constexpr uint32_t D2W_SOUND = 0x05A7F000;
	constexpr uint32_t D2AD = 0x101;
	constexpr uint32_t D2MD = 0x7;
	constexpr uint32_t D2EN_GO = 0x101;
	constexpr uint32_t D2EN_NONE = 0x0;
	constexpr uint32_t SR_LEVEL5 = 0x50;        // I=5: level 6, the DMA end's (Table 2.1), is taken
	constexpr uint32_t SR_MASKED = 0xF0;        // I=15
	// The cache on (CCR H'FFFFFE92, CE bit 0) after a purge (CP bit 4): SH7604 manual 8.2, pp. 214-215
	constexpr uint32_t CCR_ADDR = 0xFFFFFE92;
	constexpr uint32_t CCR_PURGE = 0x10;
	constexpr uint32_t CCR_ON = 0x01;
	constexpr int ADDS = 512;
	// The loop's rounds before a case is given up: far past the console's longest (L720)
	constexpr uint32_t LIMIT = 0x8000;

	// Work RAM-H, through the cache-through partition (2xxxxxxxH) for what the test reads and writes
	constexpr uint32_t SOURCE = 0x06020000;
	constexpr uint32_t FLAG = 0x06003000;       // through the cache, as the console disc's t_flag
	// Where the console disc's loop sat: 06004484H-0600448FH, 4 bytes into a 16-byte cache line (SH7604 manual 8.1,
	// p. 213). Where it sits moves its round by a state on the native, as note 2 under the instruction tables
	// (p. 32) allows: an instruction fetch contends with the flag's read or not, by the fetch's place.
	constexpr uint32_t CACHE_LINE = 16;
	constexpr uint32_t LOOP_LINE_OFFSET = 4;
	constexpr uint32_t CASES = 0x26004000;      // bytes, source, IMS, D2EN; bytes 0 ends the table
	constexpr uint32_t RESULTS = 0x26005000;    // the count (NONE if no interrupt) and IST, a case
	constexpr uint32_t CASE_BYTES = 16, RESULT_BYTES = 8;
	constexpr uint32_t NONE = 0xFFFFFFFF;
	constexpr uint32_t DONE = 0x5A;
	constexpr uint32_t UNSET = 0xDEADBEEF;
	constexpr uint32_t SOURCE_SKEW = 2;         // the console's second source: 2 mod 16
	constexpr int RUNS = 3;
	constexpr int MAX_FRAMES = 120;

	// The console's counts, both sources together (pcm_console.txt)
	struct Range { uint32_t bytes, low, high; };
	constexpr Range CONSOLE[] = {
		{ 1, 45, 47 }, { 2, 45, 47 }, { 4, 53, 62 }, { 6, 70, 74 }, { 8, 77, 85 }, { 16, 134, 142 }, { 64, 455, 471 },
	};
	// 1024 bytes: 512 adds and then L711-L720, rounds of the disc's 6-instruction loop, which this program runs as
	// it is, where it was in its cache line. A round is 8 states at the manual's minimum (MOV.L, TST, BF not taken,
	// ADD, CMP/HS 1 each, BF taken 3: SH7604 tables 2.12-2.16, pp. 33-39), and the native runs it in 8 there, so the
	// console at the minimum took 6200-6272 cycles from D2EN and the native's rounds compare with its rounds as they
	// are. What is checked is the side the manual bounds: the console took no less than 512 + 8 x 711 cycles, so the
	// native may not count fewer than 711 rounds.
	//? Note 2 under the tables (p. 32) adds states for TST using the register MOV.L just loaded and for the flag's read
	//? contending with a fetch, without a number; the native has neither there. The console's round is not measured: at
	//? 9 states its 1024 bytes took 6911-6992 cycles. How far the native falls from the 8-state range is printed, not
	//? checked, and the transfer's figures are not moved for it (fitted on 1-64 bytes alone).
	constexpr uint32_t BYTES_LONG = 1024;
	constexpr uint32_t LONG_ROUNDS_LOW = 711, LONG_ROUNDS_HIGH = 720;
	constexpr uint32_t ROUND_MIN_STATES = 8;

	// ---------- An assembler of the few codes the program uses (SH7604 manual, tables 2.12-2.17) ----------
	struct Asm
	{
		std::vector<uint8_t>& rom;
		uint32_t at;
		std::map<std::string, uint32_t> labels;
		struct Fix { uint32_t at; std::string label; bool longBranch; };
		std::vector<Fix> fixes;
		struct Lit { uint32_t at; uint32_t value; };
		std::vector<Lit> literals;
		bool poolFar = false;
		static constexpr uint32_t POOL_REACH = 0xFF;   // MOV.L @(disp,PC): 8 bits of long words

		void put16(uint32_t a, uint16_t v) { rom[a] = static_cast<uint8_t>(v >> 8); rom[a + 1] = static_cast<uint8_t>(v); }
		void put32(uint32_t a, uint32_t v) { put16(a, static_cast<uint16_t>(v >> 16)); put16(a + 2, static_cast<uint16_t>(v)); }
		void op(uint16_t v) { put16(at, v); at += 2; }
		void label(const std::string& name) { labels[name] = at; }

		static uint16_t nm(uint16_t base, int n, int m) { return static_cast<uint16_t>(base | (n << 8) | (m << 4)); }
		void movImm(int n, int8_t i) { op(static_cast<uint16_t>(0xE000 | (n << 8) | static_cast<uint8_t>(i))); }
		void addImm(int n, int8_t i) { op(static_cast<uint16_t>(0x7000 | (n << 8) | static_cast<uint8_t>(i))); }
		void movL_store(int m, int n) { op(nm(0x2002, n, m)); }                 // MOV.L Rm,@Rn
		void movB_store(int m, int n) { op(nm(0x2000, n, m)); }                 // MOV.B Rm,@Rn
		void movL_storeDisp(int m, uint32_t d, int n) { op(static_cast<uint16_t>(nm(0x1000, n, m) | (d / 4))); }   // MOV.L Rm,@(d,Rn)
		void movL_loadDisp(uint32_t d, int m, int n) { op(static_cast<uint16_t>(nm(0x5000, n, m) | (d / 4))); }    // MOV.L @(d,Rm),Rn
		void movL_loadInc(int m, int n) { op(nm(0x6006, n, m)); }               // MOV.L @Rm+,Rn
		void movL_load(int m, int n) { op(nm(0x6002, n, m)); }                  // MOV.L @Rm,Rn
		void tst(int m, int n) { op(nm(0x2008, n, m)); }                        // TST Rm,Rn
		void cmpHs(int m, int n) { op(nm(0x3002, n, m)); }                      // CMP/HS Rm,Rn
		void ldcSr(int m) { op(static_cast<uint16_t>(0x400E | (m << 8))); }     // LDC Rm,SR
		void nop() { op(0x0009); }
		void rte() { op(0x002B); }
		void bt(const std::string& l) { fixes.push_back({ at, l, false }); op(0x8900); }
		void bf(const std::string& l) { fixes.push_back({ at, l, false }); op(0x8B00); }
		void bra(const std::string& l) { fixes.push_back({ at, l, true }); op(0xA000); }
		// MOV.L @(disp,PC),Rn from a pool the next pool() places
		void lit(int n, uint32_t value) { literals.push_back({ at, value }); op(static_cast<uint16_t>(0xD000 | (n << 8))); }

		// The pool: the literals since the last one, long-word aligned (the program jumps over it)
		void pool()
		{
			if(at & 2) nop();
			for(const Lit& l : literals)
			{
				const uint32_t disp = (at - ((l.at & ~3u) + 4)) / 4;
				if(disp > POOL_REACH) poolFar = true;
				put16(l.at, static_cast<uint16_t>(0xD000 | (rom[l.at] & 0x0F) << 8 | disp));
				put32(at, l.value);
				at += 4;
			}
			literals.clear();
		}

		bool resolve()
		{
			if(poolFar) return false;
			for(const Fix& f : fixes)
			{
				const int32_t disp = (static_cast<int32_t>(labels.at(f.label)) - static_cast<int32_t>(f.at + 4)) / 2;
				if(f.longBranch ? (disp < -2048 || disp > 2047) : (disp < -128 || disp > 127)) return false;
				const uint16_t code = static_cast<uint16_t>((rom[f.at] << 8) | rom[f.at + 1]);
				put16(f.at, static_cast<uint16_t>(code | (disp & (f.longBranch ? 0xFFF : 0xFF))));
			}
			return true;
		}
	};

	// Registers: r1 the count, r3 the handler's flag's address, r4-r5 a case's bytes and source, r6 D2AD, r7 D2MD, r8 level 2's
	// registers, r9 the cases, r10 the results, r11 SR masked, r12 D2W, r13 IMS, r14 the limit.
	// `pad` NOPs before the cases' code move the loop to where the console disc had it (LOOP_LINE_OFFSET).
	bool countRom(std::vector<uint8_t>& rom, uint32_t pad, uint32_t& loopAt)
	{
		rom.assign(ROM_BYTES, 0);
		Asm a{ rom, CODE_AT };
		a.put32(0, CODE_AT);
		a.put32(4, STACK_AT);

		a.lit(0, CCR_ADDR);
		a.movImm(1, CCR_PURGE);
		a.movB_store(1, 0);
		a.movImm(1, CCR_ON);
		a.movB_store(1, 0);
		a.lit(6, D2AD);
		a.lit(7, D2MD);
		a.lit(8, SCU_LEVEL2);
		a.lit(9, CASES);
		a.lit(10, RESULTS);
		a.lit(11, SR_MASKED);
		a.lit(12, D2W_SOUND);
		a.lit(13, SCU_IMS);
		a.lit(14, ADDS + LIMIT);
		a.lit(3, FLAG);
		a.bra("case");
		a.nop();
		a.pool();

		for(uint32_t i = 0; i < pad; i++) a.nop();
		a.label("case");
		a.movL_loadInc(9, 4);
		a.tst(4, 4);
		a.bf("start");
		a.bra("finished");   // past the adds: out of BT's reach
		a.nop();
		a.label("start");
		a.movL_loadInc(9, 5);
		// IST cleared before IMS opens: an end a masked case left is not taken by the next one.
		a.movImm(0, 0);
		a.movL_storeDisp(0, OFF_IST, 13);
		a.movL_store(0, 3);
		a.movL_loadInc(9, 0);
		a.movL_storeDisp(0, OFF_IMS, 13);
		a.movL_loadInc(9, 2);
		a.movL_storeDisp(5, OFF_R, 8);
		a.movL_storeDisp(12, OFF_W, 8);
		a.movL_storeDisp(4, OFF_C, 8);
		a.movL_storeDisp(6, OFF_AD, 8);
		a.movL_storeDisp(7, OFF_MD, 8);
		a.movImm(0, static_cast<int8_t>(SR_LEVEL5));
		a.ldcSr(0);
		// As the console disc: the count cleared, then the D2EN write.
		a.movImm(1, 0);
		a.movL_storeDisp(2, OFF_EN, 8);
		for(int i = 0; i < ADDS; i++) a.addImm(1, 1);
		// The console disc's loop, its six instructions as the spec side gave them (c399.c, #206): the flag read
		// through the cache, 1 added a round until the handler has set it or the limit is passed.
		a.label("loop");
		a.movL_load(3, 0);
		a.tst(0, 0);
		a.bf("out");
		a.addImm(1, 1);
		a.cmpHs(14, 1);
		a.bf("loop");
		a.label("out");
		a.ldcSr(11);
		a.movL_load(3, 0);
		a.tst(0, 0);
		a.bf("took");
		a.movImm(0, -1);
		a.movL_store(0, 10);
		a.label("took");
		a.movL_loadDisp(OFF_IST, 13, 0);
		a.movL_storeDisp(0, 4, 10);
		a.addImm(10, RESULT_BYTES);
		a.bra("case");
		a.nop();

		a.label("finished");
		a.movImm(0, DONE);
		a.movL_store(0, 10);
		a.label("idle");
		a.bra("idle");
		a.nop();

		// The handler stores the count as it is entered, and sets the flag the loop reads.
		a.label("handler");
		a.movL_store(1, 10);
		a.movImm(0, 1);
		a.movL_store(0, 3);
		a.rte();
		a.nop();
		a.pool();
		a.put32(4 * VEC_LEVEL2_END, a.labels.at("handler"));
		loopAt = a.labels.at("loop");
		return a.resolve();
	}

	struct Case { uint32_t bytes, src, ims, en; std::string name; };

	int failures = 0;

	void check(bool ok, const std::string& what)
	{
		std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
		if(!ok) failures++;
	}
}

int main()
{
	std::vector<uint8_t> rom;
	uint32_t loopAt = 0;
	uint32_t pad = 0;
	for(; pad < CACHE_LINE / 2; pad++)
	{
		if(!countRom(rom, pad, loopAt)) { std::printf("FAIL a branch or a literal out of reach in the program\n"); return 1; }
		if(loopAt % CACHE_LINE == LOOP_LINE_OFFSET) break;
	}
	check(loopAt % CACHE_LINE == LOOP_LINE_OFFSET, "the loop at " + std::to_string(loopAt) + ", 4 bytes into its cache line as on the console");
	build();
	applyBios("dma_sound_count.bin", rom.data(), rom.size());

	std::vector<Case> cases;
	// A first run fills the cache with the adds and the handler; its count is not read.
	cases.push_back({ 64, SOURCE, IMS_LEVEL2_ONLY, D2EN_GO, "warm" });
	for(const Range& r : CONSOLE)
		for(uint32_t skew : { 0u, SOURCE_SKEW })
			for(int k = 0; k < RUNS; k++)
				cases.push_back({ r.bytes, SOURCE + skew, IMS_LEVEL2_ONLY, D2EN_GO, "" });
	for(uint32_t skew : { 0u, SOURCE_SKEW })
		for(int k = 0; k < RUNS; k++)
			cases.push_back({ BYTES_LONG, SOURCE + skew, IMS_LEVEL2_ONLY, D2EN_GO, "" });
	cases.push_back({ 8, SOURCE, IMS_ALL_MASKED, D2EN_GO, "masked" });
	cases.push_back({ 8, SOURCE, IMS_LEVEL2_ONLY, D2EN_NONE, "no start" });

	for(size_t i = 0; i < cases.size(); i++)
	{
		const uint32_t at = CASES + static_cast<uint32_t>(i) * CASE_BYTES;
		bus.writeLong(at, cases[i].bytes);
		bus.writeLong(at + 4, cases[i].src);
		bus.writeLong(at + 8, cases[i].ims);
		bus.writeLong(at + 12, cases[i].en);
	}
	bus.writeLong(CASES + static_cast<uint32_t>(cases.size()) * CASE_BYTES, 0);
	for(size_t i = 0; i <= cases.size(); i++) bus.writeLong(RESULTS + static_cast<uint32_t>(i) * RESULT_BYTES, UNSET);
	for(uint32_t i = 0; i < BYTES_LONG + SOURCE_SKEW; i += 4) bus.writeLong(SOURCE + i, 0xA5000000u | i);

	const uint32_t doneAt = RESULTS + static_cast<uint32_t>(cases.size()) * RESULT_BYTES;
	int frames = 0;
	for(; frames < MAX_FRAMES && bus.readLong(doneAt) != DONE; frames++) runFrame();
	check(bus.readLong(doneAt) == DONE, "the program ran every case (" + std::to_string(frames) + " frames)");

	for(size_t i = 1; i < cases.size(); i++)
	{
		const Case& c = cases[i];
		const uint32_t count = bus.readLong(RESULTS + static_cast<uint32_t>(i) * RESULT_BYTES);
		const uint32_t ist = bus.readLong(RESULTS + static_cast<uint32_t>(i) * RESULT_BYTES + 4);
		const std::string src = (c.src == SOURCE) ? "aligned" : "src+2";
		if(c.name == "masked")
		{
			check(count == NONE && ((ist >> IST_BIT_LEVEL2_END) & 1),
				"masked: no interrupt and IST bit 9 set, as the console (count " + std::to_string(static_cast<int32_t>(count)) + ", IST " + std::to_string(ist) + ")");
			continue;
		}
		if(c.name == "no start")
		{
			check(count == NONE, "no start: no interrupt, as the console (count " + std::to_string(static_cast<int32_t>(count)) + ")");
			continue;
		}
		if(c.bytes == BYTES_LONG)
		{
			const bool past = count != NONE && count > static_cast<uint32_t>(ADDS);
			const uint32_t rounds = past ? count - ADDS : 0;
			check(past && rounds >= LONG_ROUNDS_LOW,
				std::to_string(c.bytes) + " bytes " + src + ": " + (past ? std::to_string(ADDS) + " adds and L" + std::to_string(rounds)
				: std::to_string(static_cast<int32_t>(count)) + " adds") + ", no fewer than the console's L711");
			if(past && rounds > LONG_ROUNDS_HIGH)
				std::printf("//?  %u bytes %s: %u-%u cycles past the console's L711-L720 at %u states a round (note 2, p. 32)\n",
					c.bytes, src.c_str(), (rounds - LONG_ROUNDS_HIGH) * ROUND_MIN_STATES, (rounds - LONG_ROUNDS_LOW) * ROUND_MIN_STATES,
					ROUND_MIN_STATES);
			continue;
		}
		for(const Range& r : CONSOLE)
			if(r.bytes == c.bytes)
				check(count >= r.low && count <= r.high, std::to_string(c.bytes) + " bytes " + src + ": " + std::to_string(static_cast<int32_t>(count))
					+ " adds, the console " + std::to_string(r.low) + "-" + std::to_string(r.high));
	}
	// The masked case moved its 8 bytes: the transfer was made.
	check(bus.readLong(D2W_SOUND) == bus.readLong(SOURCE) && bus.readLong(D2W_SOUND + 4) == bus.readLong(SOURCE + 4), "the masked case's 8 bytes are in sound RAM");
	std::printf("%s\n", failures ? "FAILED" : "PASSED");
	return failures ? 1 : 0;
}
