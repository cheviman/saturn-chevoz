/**
 *    Name:         dma_write_add_wramh.cpp
 *    Description:  The SCU DMA's write address add into work RAM-H (#272): with a 2-byte add (DxWA 001B) each
 *                  long word lands at its destination rounded down to 4 and the destination moves 2 bytes per long
 *                  word, so copies of 1 to 4 bytes arrive whole and from 5 to 8 the bytes past the fourth land over
 *                  the first four while the next long word keeps its guard. That rule is the console's
 *                  (spec/sgl/system.md, slTransferEntry, cheviman/saturn-fullset#772/#773: level 2, indirect, D2AD 0101H, VDP2 VRAM to a
 *                  long-word boundary in work RAM-H, counts 1 to 8), and the cases run that configuration. Its
 *                  controls copy exactly: the 4-byte add into work RAM-H (Table 3.3, p. 43) and the same 2-byte
 *                  add into VDP2 VRAM (the console's, same section). Registers from the SCU User's Manual (third
 *                  version, 1994), the indirect table from Sega's SCU bulletin (item 25). Against the native before
 *                  #272 the four 2-byte cases of 5 to 8 bytes fail and the other 20 pass (15-12-2026).
 *                  0.2.0 (#281): a destination 2 bytes past a long word. On the console a 2-byte copy, with the source
 *                  and the destination both 2 bytes past a long word and the same add, left the source's two bytes at
 *                  the asked address (cheviman/saturn-fullset#773's probe, its last row). The case checks only those two bytes: what the
 *                  console writes around them is not known. Against ff01222c's native it fails (the bytes land 2
 *                  below) and the 24 cases of 0.1.0 pass.
 *                  0.3.0 (#281): the 13 rows of the console disc sdk/tests/scu_dma_off 0.1.0 (16-12-2026): source and
 *                  destination 0 to 3 bytes past a long word, 1 to 8 bytes, indirect and direct, each with the 12 bytes
 *                  from the destination's long word and the guard around them. Against the native before (#281's
 *                  first rule, the source read in long words from the start) o26 and o08 fail and the other 11 pass.
 *    Version:      0.3.0
 *    Created:      15-12-2026
 *    Modified:     16-12-2026
 *    Author:       Sebastian Toyos
 */
#include "system_bus/system_bus.h"

#include <cstdint>
#include <cstdio>
#include <memory>
#include <vector>

namespace
{
	// SCU register base and per-level stride (Table 3.1, p. 40)
	constexpr uint32_t SCU_BASE = 0x25FE0000;
	constexpr uint32_t LEVEL_STRIDE = 0x20;

	// Per-level register offsets (Figures 3.1 to 3.10, pp. 41-46)
	constexpr uint32_t OFF_R = 0x00;   // DxR read address
	constexpr uint32_t OFF_W = 0x04;   // DxW write address
	constexpr uint32_t OFF_C = 0x08;   // DxC transfer byte number
	constexpr uint32_t OFF_AD = 0x0C;  // DxAD address add value
	constexpr uint32_t OFF_EN = 0x10;  // DxEN enable and start
	constexpr uint32_t OFF_MD = 0x14;  // DxMD mode

	// The level slTransferEntry's list is copied on (spec/sgl/system.md)
	constexpr int LEVEL = 2;

	// DxEN: bit 8 enable and bit 0 start (Figure 3.9, p. 45)
	constexpr uint16_t EN_GO = 0x0101;

	// DxMD: bit 24 indirect mode and start factor 111B (p. 163)
	constexpr uint32_t MD_INDIRECT_GO = 0x01000007;

	// DxAD: bit 8 adds 4 bytes to the read address (Table 3.2, p. 43); the write add is bits 2-0
	// (Table 3.3, p. 43): 001B is 2 bytes, 010B is 4 bytes, the value for any destination off the A-bus and the B-bus
	constexpr uint16_t AD_RA = 0x0100;
	constexpr uint16_t AD_WA_2 = 0x0001;
	constexpr uint16_t AD_WA_4 = 0x0002;

	// The write add in bytes (Table 3.3, p. 43)
	constexpr uint32_t WRITE_ADD_2 = 2;
	constexpr uint32_t WRITE_ADD_4 = 4;

	// The indirect table (the SCU bulletin, item 25): byte number, write address, read address, and bit 31 of the
	// last read address set
	constexpr uint32_t IND_COUNT = 0;
	constexpr uint32_t IND_WRITE = 4;
	constexpr uint32_t IND_READ = 8;
	constexpr uint32_t IND_END = 0x80000000;

	// Addresses: test choices, work RAM-H from 06000000H and VDP2 VRAM from 05E00000H (the SCU's map,
	// Figure 1.3, p. 4)
	constexpr uint32_t TABLE_ADDR = 0x06004000;   // the indirect table, in work RAM-H
	constexpr uint32_t WRAMH_DST = 0x06010000;    // on a long-word boundary, as the console's destination was
	constexpr uint32_t WRAMH_SRC = 0x06020000;    // the source of the B-bus control case
	constexpr uint32_t VDP2_SRC = 0x05E00100;     // in VDP2 VRAM, as the console's source was
	constexpr uint32_t VDP2_DST = 0x05E01000;     // the destination of the B-bus control case

	// The window around a destination that is read back: WINDOW_BEFORE bytes before it, WINDOW_BYTES in all
	constexpr uint32_t WINDOW_BEFORE = 8;
	constexpr uint32_t WINDOW_BYTES = 32;

	// The guard byte: no source byte is A5H, so a byte left at it was never written
	constexpr uint8_t GUARD = 0xA5;

	// The source pattern: byte i is SRC_FIRST + i, so 10H to 17H for the 8 bytes the cases copy
	constexpr uint8_t SRC_FIRST = 0x10;

	// A long word is 4 bytes and the console measured the counts 1 to 8; three rows of cases, one count each
	constexpr uint32_t LONG_BYTES = 4;
	constexpr uint32_t MAX_COUNT = 8;
	constexpr uint32_t CASE_ROWS = 3;

	// #281's row: the source and the destination both 2 bytes past a long word, 2 bytes copied (cheviman/saturn-fullset#773's probe copied
	// VDP2's vertical counter, a 16-bit register 2 bytes past a long word, to work RAM-H 2 bytes past a long word)
	constexpr uint32_t OFF_LONG = 2;
	constexpr uint32_t OFF_COUNT = 2;

	int failures = 0;

	// The rule read literally: the window starting at dst - WINDOW_BEFORE, all GUARD at first, then long word by
	// long word the destination a = dst + moved * k, rounded down to a multiple of 4 when roundDown, taking the
	// source bytes 4k + b of the copy. With moved 2 and roundDown it is the console's #272 copy; with moved 4 it is
	// an exact copy.
	std::vector<uint8_t> expectedWindow(uint32_t dst, uint32_t count, uint32_t moved, bool roundDown)
	{
		std::vector<uint8_t> want(WINDOW_BYTES, GUARD);
		const uint32_t winStart = dst - WINDOW_BEFORE;
		for (uint32_t k = 0; LONG_BYTES * k < count; ++k)
		{
			uint32_t a = dst + moved * k;
			if (roundDown)
				a &= ~(LONG_BYTES - 1);
			for (uint32_t b = 0; b < LONG_BYTES && LONG_BYTES * k + b < count; ++b)
			{
				// A partial last long word keeps its bytes' places in it
				want[a + b - winStart] = static_cast<uint8_t>(SRC_FIRST + LONG_BYTES * k + b);
			}
		}
		return want;
	}

	struct Rig
	{
		// Its RAMs start zeroed and it has no system clock, so a started transfer is made whole at once, as in
		// dma_levels.cpp
		std::unique_ptr<saturn::SystemBus> bus = std::make_unique<saturn::SystemBus>();

		uint32_t regAddr(int level, uint32_t off) const
		{
			return SCU_BASE + static_cast<uint32_t>(level) * LEVEL_STRIDE + off;
		}

		void setRegs(int level, uint32_t r, uint32_t w, uint32_t c, uint16_t ad, uint32_t md)
		{
			bus->writeLong(regAddr(level, OFF_R), r);
			bus->writeLong(regAddr(level, OFF_W), w);
			bus->writeLong(regAddr(level, OFF_C), c);
			bus->writeLong(regAddr(level, OFF_AD), ad);
			bus->writeLong(regAddr(level, OFF_MD), md);
		}

		void go(int level)
		{
			bus->writeLong(regAddr(level, OFF_EN), EN_GO);
		}

		void fill(uint32_t addr, int n, uint8_t byte)
		{
			for (int i = 0; i < n; ++i)
				bus->writeByte(addr + i, byte);
		}

		void pattern(uint32_t addr, int n)
		{
			for (int i = 0; i < n; ++i)
				bus->writeByte(addr + i, static_cast<uint8_t>(SRC_FIRST + i));
		}
	};

	// One case: fill the window at dst - WINDOW_BEFORE with GUARD, put the pattern at src, run the transfer, read
	// the window back and print every differing byte in hex
	bool run(const char* name, uint32_t src, uint32_t dst, uint32_t count, uint16_t ad,
		const std::vector<uint8_t>& want)
	{
		Rig rig;
		rig.fill(dst - WINDOW_BEFORE, static_cast<int>(WINDOW_BYTES), GUARD);
		rig.pattern(src, static_cast<int>(MAX_COUNT));

		// The table: the byte number, the write address, the read address with bit 31 set to end the transfer
		rig.bus->writeLong(TABLE_ADDR + IND_COUNT, count);
		rig.bus->writeLong(TABLE_ADDR + IND_WRITE, dst);
		rig.bus->writeLong(TABLE_ADDR + IND_READ, src | IND_END);

		rig.setRegs(LEVEL, 0, TABLE_ADDR, 0, ad, MD_INDIRECT_GO);
		rig.go(LEVEL);

		bool ok = true;
		for (uint32_t i = 0; i < WINDOW_BYTES; ++i)
		{
			const uint8_t got = rig.bus->readByte(dst - WINDOW_BEFORE + i);
			if (got != want[i])
			{
				ok = false;
				std::printf("  offset %02X: expected %02X, got %02X\n", i, want[i], got);
			}
		}

		if (ok)
		{
			std::printf("ok %s\n", name);
		}
		else
		{
			std::printf("FAIL %s\n", name);
			++failures;
		}
		return ok;
	}

	// #281's case: the same transfer, checking only the `count` bytes at dst, which must be the source's first bytes
	// (the pattern's SRC_FIRST + i). The bytes around them are left out: the console's row read only the asked address.
	bool runAsked(const char* name, uint32_t src, uint32_t dst, uint32_t count, uint16_t ad)
	{
		Rig rig;
		rig.fill(dst - WINDOW_BEFORE, static_cast<int>(WINDOW_BYTES), GUARD);
		rig.pattern(src, static_cast<int>(MAX_COUNT));

		rig.bus->writeLong(TABLE_ADDR + IND_COUNT, count);
		rig.bus->writeLong(TABLE_ADDR + IND_WRITE, dst);
		rig.bus->writeLong(TABLE_ADDR + IND_READ, src | IND_END);

		rig.setRegs(LEVEL, 0, TABLE_ADDR, 0, ad, MD_INDIRECT_GO);
		rig.go(LEVEL);

		bool ok = true;
		for (uint32_t i = 0; i < count; ++i)
		{
			const uint8_t want = static_cast<uint8_t>(SRC_FIRST + i);
			const uint8_t got = rig.bus->readByte(dst + i);
			if (got != want)
			{
				ok = false;
				std::printf("  dst + %u: expected %02X, got %02X\n", i, want, got);
			}
		}

		std::printf("%s %s\n", ok ? "ok" : "FAIL", name);
		if (!ok)
			++failures;
		return ok;
	}
}

int main()
{
	char name[64];

	// The measured configuration: level 2, indirect, D2AD 0101H, source in VDP2 VRAM, destination on a long-word
	// boundary in work RAM-H (#272)
	for (uint32_t n = 1; n <= MAX_COUNT; ++n)
	{
		std::snprintf(name, sizeof(name), "wramh_add2_count%u", n);
		run(name, VDP2_SRC, WRAMH_DST, n, AD_RA | AD_WA_2,
			expectedWindow(WRAMH_DST, n, WRITE_ADD_2, true));
	}

	// The control from the manual: the 4-byte add is the value for any destination off the A-bus and the B-bus
	// (Table 3.3, p. 43), so the copy is exact
	for (uint32_t n = 1; n <= MAX_COUNT; ++n)
	{
		std::snprintf(name, sizeof(name), "wramh_add4_count%u", n);
		run(name, VDP2_SRC, WRAMH_DST, n, AD_RA | AD_WA_4,
			expectedWindow(WRAMH_DST, n, WRITE_ADD_4, false));
	}

	// The control with the same 2-byte add on the B-bus: the console copied every count to VDP2 VRAM exactly
	// (spec/sgl/system.md)
	for (uint32_t n = 1; n <= MAX_COUNT; ++n)
	{
		std::snprintf(name, sizeof(name), "vdp2_add2_count%u", n);
		run(name, WRAMH_SRC, VDP2_DST, n, AD_RA | AD_WA_2,
			expectedWindow(VDP2_DST, n, WRITE_ADD_4, false));
	}

	// #281: the source and the destination 2 bytes past a long word, 2 bytes, the measured configuration otherwise
	runAsked("wramh_add2_dst2_count2", VDP2_SRC + OFF_LONG, WRAMH_DST + OFF_LONG, OFF_COUNT, AD_RA | AD_WA_2);

	// The 13 rows of the console disc scu_dma_off 0.1.0 (Sebas's photo, 16-12-2026, #281): level 2, D2AD 0101H,
	// VDP2 VRAM to work RAM-H, the 12 bytes from the destination's long word, A5H the guard
	constexpr uint32_t MD_DIRECT_GO = 0x00000007;	// DxMD: bit 24 clear, direct mode, start factor 111B (p. 163)
	constexpr uint32_t ROW_BYTES = 12;	// the console read 12 bytes from the destination's long word
	constexpr uint32_t PATTERN_BYTES = 16;	// the source block, byte i reading SRC_FIRST + i

	struct OffRow
	{
		const char* name;
		uint32_t srcOff;
		uint32_t dstOff;
		uint32_t count;
		bool direct;
		uint32_t want[ROW_BYTES / LONG_BYTES];
	};

	const OffRow offRows[] = {
		{"dmaoff_a2", 0, 0, 2, false, 0x1011a5a5, 0xa5a5a5a5, 0xa5a5a5a5},
		{"dmaoff_a8", 0, 0, 8, false, 0x14151617, 0xa5a5a5a5, 0xa5a5a5a5},
		{"dmaoff_o22", 2, 2, 2, false, 0xa5a51213, 0xa5a5a5a5, 0xa5a5a5a5},
		{"dmaoff_o02", 0, 2, 2, false, 0xa5a51011, 0xa5a5a5a5, 0xa5a5a5a5},
		{"dmaoff_o20", 2, 0, 2, false, 0x1213a5a5, 0xa5a5a5a5, 0xa5a5a5a5},
		{"dmaoff_o01", 0, 1, 1, false, 0xa510a5a5, 0xa5a5a5a5, 0xa5a5a5a5},
		{"dmaoff_o03", 0, 3, 1, false, 0xa5a5a510, 0xa5a5a5a5, 0xa5a5a5a5},
		{"dmaoff_o24", 2, 2, 4, false, 0xa5a51213, 0x1415a5a5, 0xa5a5a5a5},
		{"dmaoff_o04", 0, 2, 4, false, 0xa5a51011, 0x1213a5a5, 0xa5a5a5a5},
		// The two rows the native before this change got wrong: it wrote a5a51213 1617a5a5 and a5a51011 14151617
		{"dmaoff_o26", 2, 2, 6, false, 0xa5a51213, 0x14151617, 0xa5a5a5a5},
		{"dmaoff_o08", 0, 2, 8, false, 0xa5a51011, 0x16171415, 0xa5a5a5a5},
		{"dmaoff_d8", 0, 0, 8, true, 0x14151617, 0xa5a5a5a5, 0xa5a5a5a5},
		{"dmaoff_d22", 2, 2, 2, true, 0xa5a51213, 0xa5a5a5a5, 0xa5a5a5a5},
	};

	for (const OffRow& row : offRows)
	{
		Rig rig;
		rig.fill(WRAMH_DST - WINDOW_BEFORE, static_cast<int>(WINDOW_BYTES), GUARD);
		rig.pattern(VDP2_SRC, static_cast<int>(PATTERN_BYTES));

		const uint32_t src = VDP2_SRC + row.srcOff;
		const uint32_t dst = WRAMH_DST + row.dstOff;

		if (!row.direct)
		{
			rig.bus->writeLong(TABLE_ADDR + IND_COUNT, row.count);
			rig.bus->writeLong(TABLE_ADDR + IND_WRITE, dst);
			rig.bus->writeLong(TABLE_ADDR + IND_READ, src | IND_END);
			rig.setRegs(LEVEL, 0, TABLE_ADDR, 0, AD_RA | AD_WA_2, MD_INDIRECT_GO);
		}
		else
		{
			rig.setRegs(LEVEL, src, dst, row.count, AD_RA | AD_WA_2, MD_DIRECT_GO);
		}
		rig.go(LEVEL);

		std::vector<uint8_t> want(WINDOW_BYTES, GUARD);
		for (uint32_t w = 0; w < ROW_BYTES / LONG_BYTES; ++w)
		{
			for (uint32_t b = 0; b < LONG_BYTES; ++b)
			{
				want[WINDOW_BEFORE + w * LONG_BYTES + b] = static_cast<uint8_t>(row.want[w] >> (24 - b * 8));
			}
		}

		bool ok = true;
		for (uint32_t i = 0; i < WINDOW_BYTES; ++i)
		{
			const uint8_t got = rig.bus->readByte(WRAMH_DST - WINDOW_BEFORE + i);
			if (got != want[i])
			{
				ok = false;
				std::printf("  offset %02X: expected %02X, got %02X\n", i, want[i], got);
			}
		}

		if (ok)
		{
			std::printf("ok %s\n", row.name);
		}
		else
		{
			std::printf("FAIL %s\n", row.name);
			++failures;
		}
	}

	std::printf("SCU DMA write add into work RAM-H (#272, #281): %u cases, %d failed\n",
		static_cast<unsigned>(CASE_ROWS * MAX_COUNT + 1 + sizeof(offRows) / sizeof(offRows[0])), failures);
	return failures == 0 ? 0 : 1;
}