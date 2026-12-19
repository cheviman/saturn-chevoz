/**
 *    Name:         dma_levels.cpp
 *    Description:  The SCU's DMA levels 0-2 started from the main CPU: direct and indirect modes, the
 *                  per-level transfer byte number, the B-bus write address add, the address update bits,
 *                  and the start factors. Every expected value comes from the SCU User's Manual (third
 *                  version, 1994) or Sega's SCU bulletin ("the bulletin", latest SCU specifications,
 *                  items 01-36) or Technical Bulletin cheviman/saturn-fullset#39 (06-05-1996), with its page or item (#98).
 *    Version:      0.1.5
 *    Created:      28-11-2026
 *    Modified:     15-12-2026 (#272: the cases into work RAM-H take Table 3.3's 102H, which the console copies
 *                  whole; with p. 21's 101H it doesn't copy more than 4 bytes whole there)
 *    Author:       Sebastian Toyos
 */
#include "system_bus/system_bus.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <vector>

namespace
{
	// SCU register base and per-level stride (Table 3.1, p. 40)
	constexpr uint32_t SCU_BASE = 0x25FE0000;
	constexpr uint32_t LEVEL_STRIDE = 0x20;

	// Per-level register offsets (Figure 3.1 p. 41, Figure 3.2 p. 41, Figures 3.3/3.4 p. 42, Figure 3.5 p. 42,
	// Figure 3.9 p. 45, DxMD p. 163)
	constexpr uint32_t OFF_R = 0x00;   // DxR read address
	constexpr uint32_t OFF_W = 0x04;   // DxW write address
	constexpr uint32_t OFF_C = 0x08;   // DxC transfer byte number
	constexpr uint32_t OFF_AD = 0x0C;  // DxAD address add value
	constexpr uint32_t OFF_EN = 0x10;  // DxEN enable and start
	constexpr uint32_t OFF_MD = 0x14;  // DxMD mode

	// IST register offset (Figure 3.22, p. 58) and its level end bits (Table 2.1, p. 27)
	constexpr uint32_t OFF_IST = 0xA4;
	constexpr uint16_t IST_L0 = 0x0800;   // bit 11, level 0 DMA end
	constexpr uint16_t IST_L1 = 0x0400;   // bit 10, level 1 DMA end
	constexpr uint16_t IST_L2 = 0x0200;   // bit 9, level 2 DMA end

	// Timer registers (Figure 3.18, p. 55; Figure 1.16, p. 11)
	constexpr uint32_t OFF_T0C = 0x90;
	constexpr uint32_t OFF_T1MD = 0x98;
	constexpr uint16_t T1MD_EN = 0x0001;   // bit 0, timer enable

	// DxEN bits (Figure 3.9, p. 45)
	constexpr uint16_t EN_ENABLE = 0x0100;   // bit 8
	constexpr uint16_t EN_START = 0x0001;    // bit 0

	// DxMD bits (p. 163)
	constexpr uint32_t MD_INDIRECT = 0x01000000;   // bit 24
	constexpr uint32_t MD_RUP = 0x00010000;        // bit 16, read address update
	constexpr uint32_t MD_WUP = 0x00000100;        // bit 8, write address update
	constexpr uint32_t MD_FACTOR_MASK = 0x00000007; // bits 2-0

	// Start factors (p. 163; the bulletin, item 21)
	constexpr uint32_t FACTOR_VBLANK_IN = 0x0;
	constexpr uint32_t FACTOR_VBLANK_OUT = 0x1;
	constexpr uint32_t FACTOR_HBLANK_IN = 0x2;
	constexpr uint32_t FACTOR_TIMER0 = 0x3;
	constexpr uint32_t FACTOR_START = 0x7;

	// DxAD bits (Table 3.2, p. 43; Table 3.3, p. 43)
	constexpr uint16_t AD_RA = 0x0100;   // bit 8, adds 4 bytes to read address
	constexpr uint16_t AD_WA_4 = 0x0002; // bits 2-0: 010, 4 bytes
	constexpr uint16_t AD_WA_32 = 0x0005; // bits 2-0: 101, 32 bytes
	constexpr uint16_t AD_WA_0 = 0x0000; // bits 2-0: 000, nothing

	// The values the cases write to DxAD (Table 3.2 and Table 3.3, p. 43)
	// 102H, Table 3.3's write add for any destination off the A-bus and the B-bus (p. 43): the cases into work RAM-H.
	// The manual's normal DMA example gives 101H (p. 21), but with it the console doesn't copy more than 4 bytes whole
	// into work RAM-H (#272, spec/sgl/system.md, slTransferEntry).
	constexpr uint32_t AD_WRAM_H = AD_RA | AD_WA_4;
	constexpr uint32_t AD_TABLE_32 = AD_RA | AD_WA_32;  // 105H, the manual's VDP1 example (Figure 2.10, p. 26)
	constexpr uint32_t AD_WRITE_NONE = AD_RA | AD_WA_0; // 100H, DxWA 000B
	// The values the cases write to DxMD (p. 163)
	constexpr uint32_t MD_DIRECT_START = FACTOR_START;                          // direct mode, factor 111B
	constexpr uint32_t MD_DIRECT_UPDATE = MD_RUP | MD_WUP | FACTOR_START;       // both update bits (p. 21 step 7)
	constexpr uint32_t MD_INDIRECT_START = MD_INDIRECT | FACTOR_START;          // indirect, save mode (p. 23)
	constexpr uint32_t MD_INDIRECT_UPDATE = MD_INDIRECT | MD_WUP | FACTOR_START;  // indirect, update mode (p. 23)

	// The indirect table (the bulletin, item 25): byte number, write address, read address, 12 bytes an entry, and
	// bit 31 of the last read address
	constexpr uint32_t IND_COUNT = 0;
	constexpr uint32_t IND_WRITE = 4;
	constexpr uint32_t IND_READ = 8;
	constexpr uint32_t IND_ENTRY = 12;
	constexpr uint32_t IND_END = 0x80000000;

	// The maxima of the transfer byte number (Technical Bulletin cheviman/saturn-fullset#39) and the D1C/D2C field (Figure 3.4, p. 42)
	constexpr uint32_t COUNT_MAX_LEVEL12 = 0x1000;
	constexpr uint32_t D12C_MASK = 0xFFF;

	// The manual's VDP1 example (Figure 2.10, p. 26): one word rewritten at offset 8 of each of 32 command tables
	// 20H apart, from 40H bytes
	constexpr uint32_t EXAMPLE_TABLES = 32;
	constexpr uint32_t EXAMPLE_TABLE_BYTES = 0x20;
	constexpr uint32_t EXAMPLE_OFFSET = 0x08;
	constexpr uint32_t EXAMPLE_BYTES = 0x40;
	constexpr uint32_t BBUS_UNIT = 2;   // the B-bus's 16-bit unit (p. 43)

	// Memory: work RAM-H and VDP1 VRAM as the CPU sees them (SCU User's Manual Figure 1.3, p. 4)
	constexpr uint32_t WRAM_H_BASE = 0x06000000;
	constexpr uint32_t VRAM_BASE = 0x05C00000;

	// Pattern: byte i is (i * 7 + 1) & 0xFF
	uint8_t patternByte(int i)
	{
		return static_cast<uint8_t>((i * 7 + 1) & 0xFF);
	}

	struct Rig
	{
		std::unique_ptr<saturn::SystemBus> bus = std::make_unique<saturn::SystemBus>();   // its RAMs start zeroed (#118)

		uint32_t regAddr(int level, uint32_t off) const
		{
			return SCU_BASE + static_cast<uint32_t>(level) * LEVEL_STRIDE + off;
		}

		void set(int level, uint32_t r, uint32_t w, uint32_t c, uint16_t ad, uint32_t md)
		{
			bus->writeLong(regAddr(level, OFF_R), r);
			bus->writeLong(regAddr(level, OFF_W), w);
			bus->writeLong(regAddr(level, OFF_C), c);
			bus->writeLong(regAddr(level, OFF_AD), ad);
			bus->writeLong(regAddr(level, OFF_MD), md);
		}

		void en(int level, uint16_t v)
		{
			bus->writeLong(regAddr(level, OFF_EN), v);
		}

		uint32_t readReg(int level, uint32_t off) const
		{
			return bus->readLong(regAddr(level, off));
		}

		uint16_t readIST() const
		{
			// The IST register is 16 bits (Figure 3.22, p. 58); the bus returns a long
			constexpr uint32_t IST_MASK = 0xFFFF;
			return static_cast<uint16_t>(bus->readLong(SCU_BASE + OFF_IST) & IST_MASK);
		}

		void fillPattern(uint32_t addr, int count)
		{
			for (int i = 0; i < count; ++i)
			{
				bus->writeByte(addr + i, patternByte(i));
			}
		}

		bool checkPattern(uint32_t addr, int count) const
		{
			// The pattern byte is in the top 8 bits of the long read (test choice: byte 0 of the 32-bit word)
			constexpr uint32_t BYTE_SHIFT = 24;
			constexpr uint32_t BYTE_MASK = 0xFF;
			for (int i = 0; i < count; ++i)
			{
				uint32_t v = bus->readLong(addr + i);
				uint8_t b = static_cast<uint8_t>((v >> BYTE_SHIFT) & BYTE_MASK);
				if (b != patternByte(i))
					return false;
			}
			return true;
		}

		uint8_t readByte(uint32_t addr) const
		{
			// The pattern byte is in the top 8 bits of the long read (test choice: byte 0 of the 32-bit word)
			constexpr uint32_t BYTE_SHIFT = 24;
			constexpr uint32_t BYTE_MASK = 0xFF;
			uint32_t v = bus->readLong(addr);
			return static_cast<uint8_t>((v >> BYTE_SHIFT) & BYTE_MASK);
		}

		void zeroRange(uint32_t addr, int count)
		{
			for (int i = 0; i < count; ++i)
				bus->writeByte(addr + i, 0);
		}

		void writeLong(uint32_t addr, uint32_t val)
		{
			bus->writeLong(addr, val);
		}
	};

	int failures = 0;

	void report(const char* name, bool ok, const char* detail = nullptr)
	{
		if (ok)
		{
			std::printf("ok %s\n", name);
		}
		else
		{
			std::printf("FAIL %s: %s\n", name, detail ? detail : "unknown error");
			failures++;
		}
	}
	// Case 1: direct_wram
	void case_direct_wram()
	{
		// test choice: a VDP1 VRAM source (the B-bus) and a work RAM-H destination (SCU User's Manual Figure 1.3,
		// p. 4); work RAM-H to work RAM-H is refused (case_direct_wram_to_wram_illegal)
		constexpr uint32_t SRC = 0x05C01000;
		constexpr uint32_t DST = 0x06002000;
		// test choice: 64 bytes (0x40)
		constexpr int COUNT = 0x40;
		// DxAD 102H: the write add Table 3.3 gives work RAM-H (p. 43); 101H doesn't copy whole there (#272)
		constexpr uint32_t AD_RA_WA4 = AD_WRAM_H;
		// test choice: factor 111B, direct start
		constexpr uint32_t FACTOR = 0x7;
		// test choice: 256-byte detail buffer
		constexpr int DETAIL_SIZE = 256;

		Rig rig;
		rig.fillPattern(SRC, COUNT);
		rig.set(0, SRC, DST, COUNT, AD_RA_WA4, FACTOR);
		rig.en(0, EN_ENABLE | EN_START);

		bool ok = true;
		char detail[DETAIL_SIZE] = "";
		if (!rig.checkPattern(DST, COUNT))
		{
			ok = false;
			snprintf(detail, sizeof(detail), "pattern mismatch at dst");
		}
		if (rig.readByte(DST + COUNT) != 0)
		{
			ok = false;
			snprintf(detail, sizeof(detail), "byte at 0x%08X is 0x%02X, expected 0", DST + COUNT, rig.readByte(DST + COUNT));
		}
		if ((rig.readIST() & IST_L0) == 0)
		{
			ok = false;
			snprintf(detail, sizeof(detail), "IST bit 11 not set, IST=0x%04X", rig.readIST());
		}
		report("direct_wram", ok, detail);
	}

	// Case 1b: what the engine refuses with the DMA-illegal interrupt (IST bit 12, p. 33) and what it makes, measured on
	// the console with #109's disc sdk/tests/scu_dma_illegal (0.1.0 on 04-12-2026, 0.2.0 on 06-12-2026): direct
	// transfers of 64 bytes on level 2. A refused one raised the illegal interrupt and no end interrupt, and its
	// destination kept all 16 long words; a made one ended and was copied. The addresses are the disc's.
	constexpr uint32_t CON_WRAMH_SRC = 0x06001000;   // work RAM-H (the disc's own buffers)
	constexpr uint32_t CON_WRAMH_DST = 0x06002000;
	constexpr uint32_t CON_WRAML = 0x00280000;       // work RAM-L, the second half of its MB
	constexpr uint32_t CON_VDP1 = 0x05C70000;        // VDP1 VRAM, its last 64 KB
	constexpr uint32_t CON_VDP2 = 0x05E10000;        // VDP2 VRAM, bank A0 at 10000H
	constexpr int CON_COUNT = 0x40;                  // the disc's 64 bytes
	constexpr uint16_t CON_RA4_WA2 = 0x101;          // DxRA 1, DxWA 001B: to the B-bus (Tables 3.2, 3.3, p. 43)
	constexpr uint16_t CON_RA4_WA4 = 0x102;          // DxRA 1, DxWA 010B: elsewhere
	constexpr uint16_t CON_RA0_WA2 = 0x001;          // DxRA 0: the same address read every time
	constexpr int CON_LEVEL = 2;                     // the disc's level
	constexpr uint16_t IST_ILLEGAL = 0x1000;         // bit 12 (Table 2.1, p. 27)
	constexpr int CON_DETAIL_SIZE = 256;

	void con_refused(const char* name, uint32_t src, uint32_t dst, uint16_t ad)
	{
		Rig rig;
		rig.fillPattern(src, CON_COUNT);
		rig.set(CON_LEVEL, src, dst, CON_COUNT, ad, MD_DIRECT_START);
		rig.en(CON_LEVEL, EN_ENABLE | EN_START);

		bool ok = true;
		char detail[CON_DETAIL_SIZE] = "";
		for (int i = 0; i < CON_COUNT; ++i)
		{
			if (rig.readByte(dst + i) != 0)
			{
				ok = false;
				snprintf(detail, sizeof(detail), "byte at 0x%08X written: 0x%02X", dst + i, rig.readByte(dst + i));
				break;
			}
		}
		const uint16_t ist = rig.readIST();
		if ((ist & IST_ILLEGAL) == 0)
		{
			ok = false;
			snprintf(detail, sizeof(detail), "IST bit 12 not set, IST=0x%04X", ist);
		}
		if ((ist & IST_L2) != 0)
		{
			ok = false;
			snprintf(detail, sizeof(detail), "level 2 end raised, IST=0x%04X", ist);
		}
		report(name, ok, detail);
	}

	// `repeat`: DxRA 0, the destination's every long word the source's first
	void con_made(const char* name, uint32_t src, uint32_t dst, uint16_t ad, bool repeat)
	{
		constexpr int LONG_BYTES = 4;

		Rig rig;
		rig.fillPattern(src, CON_COUNT);
		rig.set(CON_LEVEL, src, dst, CON_COUNT, ad, MD_DIRECT_START);
		rig.en(CON_LEVEL, EN_ENABLE | EN_START);

		bool ok = true;
		char detail[CON_DETAIL_SIZE] = "";
		for (int i = 0; i < CON_COUNT; ++i)
		{
			const uint8_t want = patternByte(repeat ? i % LONG_BYTES : i);
			if (rig.readByte(dst + i) != want)
			{
				ok = false;
				snprintf(detail, sizeof(detail), "byte at 0x%08X is 0x%02X, expected 0x%02X", dst + i, rig.readByte(dst + i), want);
				break;
			}
		}
		const uint16_t ist = rig.readIST();
		if ((ist & IST_L2) == 0)
		{
			ok = false;
			snprintf(detail, sizeof(detail), "level 2 end not raised, IST=0x%04X", ist);
		}
		if ((ist & IST_ILLEGAL) != 0)
		{
			ok = false;
			snprintf(detail, sizeof(detail), "IST bit 12 set, IST=0x%04X", ist);
		}
		report(name, ok, detail);
	}

	void case_console_refused_and_made()
	{
		con_refused("direct_wram_to_wram_illegal", CON_WRAMH_SRC, CON_WRAMH_DST, CON_RA4_WA4);   // i-hh
		con_refused("direct_vdp1_to_vdp2_illegal", CON_VDP1, CON_VDP2, CON_RA4_WA2);             // i-v1v2
		con_refused("direct_wraml_read_illegal", CON_WRAML, CON_VDP2, CON_RA4_WA2);              // lwr-v2
		con_refused("direct_wraml_write_illegal", CON_VDP1, CON_WRAML, CON_RA4_WA4);             // lww-v1
		con_made("direct_wramh_to_vdp2_made", CON_WRAMH_SRC, CON_VDP2, CON_RA4_WA2, false);      // c-hv2
		con_made("direct_vdp1_to_wramh_made", CON_VDP1, CON_WRAMH_DST, CON_RA4_WA4, false);      // c-v1h
		con_made("direct_vdp2_read_made", CON_VDP2, CON_WRAMH_DST, CON_RA4_WA4, false);          // v2r-h, item 02
		con_made("direct_read_add_0_made", CON_WRAMH_SRC, CON_VDP2, CON_RA0_WA2, true);          // ra0-hv, item 16
	}

	// Case 2: level1_count_zero_is_4k
	void case_level1_count_zero_is_4k()
	{
		// test choice: a VDP1 VRAM source and a work RAM-H destination (SCU User's Manual Figure 1.3, p. 4)
		constexpr uint32_t SRC = 0x05C10000;
		constexpr uint32_t DST = 0x06020000;
		// Technical Bulletin cheviman/saturn-fullset#39: D1C/D2C field zero means 4K bytes
		constexpr int COUNT = COUNT_MAX_LEVEL12;
		// test choice: fill one byte past the transfer to check the boundary
		constexpr int FILL_BYTES = COUNT + 1;
		// DxAD 102H: the write add Table 3.3 gives work RAM-H (p. 43); 101H doesn't copy whole there (#272)
		constexpr uint32_t AD_RA_WA4 = AD_WRAM_H;
		// test choice: factor 111B, direct start
		constexpr uint32_t FACTOR = 0x7;
		// test choice: 256-byte detail buffer
		constexpr int DETAIL_SIZE = 256;

		Rig rig;
		rig.fillPattern(SRC, FILL_BYTES);
		rig.set(1, SRC, DST, 0, AD_RA_WA4, FACTOR);
		rig.en(1, EN_ENABLE | EN_START);

		bool ok = true;
		char detail[DETAIL_SIZE] = "";
		if (!rig.checkPattern(DST, COUNT))
		{
			ok = false;
			snprintf(detail, sizeof(detail), "pattern mismatch in first 0x1000 bytes");
		}
		if (rig.readByte(DST + COUNT) != 0)
		{
			ok = false;
			snprintf(detail, sizeof(detail), "byte at 0x%08X is 0x%02X, expected 0", DST + COUNT, rig.readByte(DST + COUNT));
		}
		if ((rig.readIST() & IST_L1) == 0)
		{
			ok = false;
			snprintf(detail, sizeof(detail), "IST bit 10 not set, IST=0x%04X", rig.readIST());
		}
		report("level1_count_zero_is_4k", ok, detail);
	}
	// Case 3: level2_count_12_bits
	void case_level2_count_12_bits()
	{
		// Test choice: source and destination in work RAM-H, 0x10000 apart
		constexpr uint32_t SRC_ADDR = 0x05C10000;
		constexpr uint32_t DST_ADDR = 0x06020000;
		// Test choice: the DxC value written; the 12-bit field (Figure 3.4, p. 42) takes the low 12 bits
		constexpr uint32_t C_VAL = 0x1010;
		constexpr int expected_count = C_VAL & D12C_MASK;
		// Test choice: 0x20 bytes of source data, enough for the 0x10-byte transfer
		constexpr uint32_t SRC_SIZE = 0x20;
		// DxAD 102H: the write add Table 3.3 gives work RAM-H (p. 43); 101H doesn't copy whole there (#272)
		constexpr uint32_t AD_VAL = AD_WRAM_H;
		// Test choice: direct mode, start factor
		constexpr uint32_t MD_VAL = MD_DIRECT_START;
		// Test choice: detail buffer size
		constexpr int DETAIL_SIZE = 256;

		Rig rig;
		rig.fillPattern(SRC_ADDR, SRC_SIZE);
		rig.set(2, SRC_ADDR, DST_ADDR, C_VAL, AD_VAL, MD_VAL);
		rig.en(2, EN_ENABLE | EN_START);

		bool ok = true;
		char detail[DETAIL_SIZE] = "";
		if (!rig.checkPattern(DST_ADDR, expected_count))
		{
			ok = false;
			snprintf(detail, DETAIL_SIZE, "pattern mismatch in first 0x%X bytes", expected_count);
		}
		if (rig.readByte(DST_ADDR + expected_count) != 0)
		{
			ok = false;
			snprintf(detail, DETAIL_SIZE, "byte at 0x%08X is 0x%02X, expected 0", DST_ADDR + expected_count, rig.readByte(DST_ADDR + expected_count));
		}
		if ((rig.readIST() & IST_L2) == 0)
		{
			ok = false;
			snprintf(detail, DETAIL_SIZE, "IST bit 9 not set, IST=0x%04X", rig.readIST());
		}
		report("level2_count_12_bits", ok, detail);
	}

	// Case 4: level0_count_20_bits
	void case_level0_count_20_bits()
	{
		// Test choice: source and destination in work RAM-H, 0x10000 apart
		constexpr uint32_t SRC_ADDR = 0x05C10000;
		constexpr uint32_t DST_ADDR = 0x06020000;
		// Test choice: the DxC value written; level 0 uses the full 20-bit field (Figure 3.4, p. 42)
		constexpr uint32_t C_VAL = 0x1010;
		constexpr int expected_count = C_VAL;
		// Test choice: 0x1020 bytes of source data, enough for the 0x1010-byte transfer
		constexpr uint32_t SRC_SIZE = 0x1020;
		// DxAD 102H: the write add Table 3.3 gives work RAM-H (p. 43); 101H doesn't copy whole there (#272)
		constexpr uint32_t AD_VAL = AD_WRAM_H;
		// Test choice: direct mode, start factor
		constexpr uint32_t MD_VAL = MD_DIRECT_START;
		// Test choice: detail buffer size
		constexpr int DETAIL_SIZE = 256;

		Rig rig;
		rig.fillPattern(SRC_ADDR, SRC_SIZE);
		rig.set(0, SRC_ADDR, DST_ADDR, C_VAL, AD_VAL, MD_VAL);
		rig.en(0, EN_ENABLE | EN_START);

		bool ok = true;
		char detail[DETAIL_SIZE] = "";
		if (!rig.checkPattern(DST_ADDR, expected_count))
		{
			ok = false;
			snprintf(detail, DETAIL_SIZE, "pattern mismatch in first 0x%X bytes", expected_count);
		}
		if (rig.readByte(DST_ADDR + expected_count) != 0)
		{
			ok = false;
			snprintf(detail, DETAIL_SIZE, "byte at 0x%08X is 0x%02X, expected 0", DST_ADDR + expected_count, rig.readByte(DST_ADDR + expected_count));
		}
		report("level0_count_20_bits", ok, detail);
	}

	// Case 5: bbus_add_value_example
	void case_bbus_add_value_example()
	{
		// Test choice: source at work RAM-H base
		constexpr uint32_t SRC_ADDR = 0x06000000;
		// Test choice: destination at VRAM base + 0x08, the manual's VDP1 example offset (Figure 2.10, p. 26)
		constexpr uint32_t DST_ADDR = VRAM_BASE + EXAMPLE_OFFSET;
		// The manual's VDP1 example (Figure 2.10, p. 26): 0x40 bytes
		constexpr int count = EXAMPLE_BYTES;
		// DxAD: 0x105 = RA (0x100) | WA_5 (0x005). WA_5 is 32 bytes (Table 3.3, p. 43).
		constexpr uint32_t AD_VAL = AD_TABLE_32;
		// Test choice: direct mode, start factor
		constexpr uint32_t MD_VAL = MD_DIRECT_START;
		// Test choice: detail buffer size
		constexpr int DETAIL_SIZE = 256;

		Rig rig;
		rig.fillPattern(SRC_ADDR, count);
		rig.set(0, SRC_ADDR, DST_ADDR, count, AD_VAL, MD_VAL);
		rig.en(0, EN_ENABLE | EN_START);

		bool ok = true;
		char detail[DETAIL_SIZE] = "";
		for (int n = 0; n < EXAMPLE_TABLES; ++n)
		{
			uint32_t vram_addr = EXAMPLE_OFFSET + n * EXAMPLE_TABLE_BYTES;
			uint8_t b0 = rig.readByte(VRAM_BASE + vram_addr);
			uint8_t b1 = rig.readByte(VRAM_BASE + vram_addr + 1);
			uint8_t b2 = rig.readByte(VRAM_BASE + vram_addr + 2);
			uint8_t b3 = rig.readByte(VRAM_BASE + vram_addr + 3);

			if (b0 != patternByte(2 * n) || b1 != patternByte(2 * n + 1))
			{
				ok = false;
				snprintf(detail, DETAIL_SIZE, "VRAM 0x%04X: got 0x%02X 0x%02X, expected 0x%02X 0x%02X",
					vram_addr, b0, b1, patternByte(2 * n), patternByte(2 * n + 1));
				break;
			}
			if (b2 != 0 || b3 != 0)
			{
				ok = false;
				snprintf(detail, DETAIL_SIZE, "VRAM 0x%04X: bytes 2,3 not 0 (0x%02X 0x%02X)", vram_addr, b2, b3);
				break;
			}
		}
		report("bbus_add_value_example", ok, detail);
	}
	// Case 6: bbus_add_2_contiguous
	void case_bbus_add_2_contiguous()
	{
		Rig rig;
		constexpr uint32_t SRC_ADDR = 0x06000000;   // test choice
		constexpr uint32_t DST_ADDR = 0x05C00100;   // test choice
		constexpr int COUNT = 0x10;                 // test choice
		constexpr uint32_t DxAD_VALUE = 0x101;      // RA (0x100) | WA_1 (0x001), 2-byte write add (Table 3.2, p. 43)
		constexpr int DETAIL_SIZE = 256;            // test choice
		rig.fillPattern(SRC_ADDR, COUNT);
		rig.set(0, SRC_ADDR, DST_ADDR, COUNT, DxAD_VALUE, FACTOR_START);
		rig.en(0, EN_ENABLE | EN_START);

		bool ok = true;
		char detail[DETAIL_SIZE] = "";
		// The B-bus writes 16 bits at a time (p. 43), so with a 2-byte write add the destination is contiguous.
		if (!rig.checkPattern(DST_ADDR, COUNT))
		{
			ok = false;
			snprintf(detail, DETAIL_SIZE, "pattern mismatch at dst");
		}
		if (rig.readByte(DST_ADDR + COUNT) != 0)
		{
			ok = false;
			snprintf(detail, DETAIL_SIZE, "byte at 0x%08X is 0x%02X, expected 0", DST_ADDR + COUNT, rig.readByte(DST_ADDR + COUNT));
		}
		report("bbus_add_2_contiguous", ok, detail);
	}

	// Case 7: wram_write_add_not_effective
	void case_wram_write_add_not_effective()
	{
		Rig rig;
		constexpr uint32_t SRC_ADDR = 0x05C01000;   // test choice
		constexpr uint32_t DST_ADDR = 0x06002000;   // test choice
		constexpr int COUNT = 0x10;                 // test choice
		constexpr uint32_t DxAD_VALUE = 0x100;      // RA (0x100) | WA_0 (0x000), no write add (Table 3.2, p. 43)
		constexpr int DETAIL_SIZE = 256;            // test choice
		rig.fillPattern(SRC_ADDR, COUNT);
		rig.set(0, SRC_ADDR, DST_ADDR, COUNT, DxAD_VALUE, FACTOR_START);
		rig.en(0, EN_ENABLE | EN_START);

		bool ok = true;
		char detail[DETAIL_SIZE] = "";
		if (!rig.checkPattern(DST_ADDR, COUNT))
		{
			ok = false;
			snprintf(detail, DETAIL_SIZE, "pattern mismatch at dst");
		}
		report("wram_write_add_not_effective", ok, detail);
	}

	// Case 8: update_bits_direct
	void case_update_bits_direct()
	{
		Rig rig;
		constexpr uint32_t SRC_ADDR = 0x05C01000;   // test choice
		constexpr uint32_t DST_ADDR = 0x06002000;   // test choice
		constexpr int COUNT = 0x20;                 // test choice
		constexpr int PATTERN_SIZE = 0x40;          // test choice
		constexpr uint32_t DxAD_VALUE = AD_WRAM_H;  // 102H: the write add Table 3.3 gives work RAM-H (p. 43); 101H doesn't copy whole there (#272)
		constexpr uint32_t MD_VALUE = 0x00010107;   // RUP (0x00010000) | WUP (0x00000100) | Factor 7 (0x00000007) (p. 163)
		constexpr int DETAIL_SIZE = 256;            // test choice
		rig.fillPattern(SRC_ADDR, PATTERN_SIZE);
		rig.set(0, SRC_ADDR, DST_ADDR, COUNT, DxAD_VALUE, MD_VALUE);
		rig.en(0, EN_ENABLE | EN_START);

		bool ok = true;
		char detail[DETAIL_SIZE] = "";
		uint32_t r0 = rig.readReg(0, OFF_R);
		uint32_t w0 = rig.readReg(0, OFF_W);
		if (r0 != SRC_ADDR + COUNT || w0 != DST_ADDR + COUNT)
		{
			ok = false;
			snprintf(detail, DETAIL_SIZE, "after 1st start: D0R=0x%08X (exp 0x%08X), D0W=0x%08X (exp 0x%08X)",
				r0, SRC_ADDR + COUNT, w0, DST_ADDR + COUNT);
		}

		// Second start
		rig.en(0, EN_ENABLE | EN_START);
		// Now the destination should hold the full pattern
		if (!rig.checkPattern(DST_ADDR, PATTERN_SIZE))
		{
			ok = false;
			snprintf(detail, DETAIL_SIZE, "after 2nd start: pattern mismatch in dst 0x40 bytes");
		}
		report("update_bits_direct", ok, detail);
	}
	// Case 9: save_mode_direct
	void case_save_mode_direct()
	{
		Rig rig;
		// Test choice: 0x40 bytes of source pattern so the second start's 0x20-byte transfer fits
		constexpr uint32_t SRC_SIZE = 0x40;
		// Test choice: source and destination addresses
		constexpr uint32_t SRC_ADDR = 0x05C01000;
		constexpr uint32_t DST_ADDR = 0x06002000;
		// Test choice: transfer size
		constexpr int COUNT = 0x20;
		// DxAD 102H: the write add Table 3.3 gives work RAM-H (p. 43); 101H doesn't copy whole there (#272)
		constexpr uint32_t AD_VAL = AD_WRAM_H;
		// Test choice: DxMD value 7 (no update bits)
		constexpr uint32_t MD_VAL = 0x7;
		// Test choice: detail buffer size
		constexpr size_t DETAIL_SIZE = 256;
		rig.fillPattern(SRC_ADDR, SRC_SIZE);
		// DxMD: 0x7 (no update bits)
		rig.set(0, SRC_ADDR, DST_ADDR, COUNT, AD_VAL, MD_VAL);
		rig.en(0, EN_ENABLE | EN_START);

		bool ok = true;
		char detail[DETAIL_SIZE] = "";
		uint32_t r0 = rig.readReg(0, OFF_R);
		uint32_t w0 = rig.readReg(0, OFF_W);
		if (r0 != SRC_ADDR || w0 != DST_ADDR)
		{
			ok = false;
			snprintf(detail, sizeof(detail), "after 1st start: D0R=0x%08X (exp 0x%08X), D0W=0x%08X (exp 0x%08X)",
				r0, SRC_ADDR, w0, DST_ADDR);
		}

		// Second start
		rig.en(0, EN_ENABLE | EN_START);
		// The destination 0x06002020 should still be 0
		if (rig.readByte(DST_ADDR + COUNT) != 0)
		{
			ok = false;
			snprintf(detail, sizeof(detail), "after 2nd start: byte at 0x%08X is 0x%02X, expected 0", DST_ADDR + COUNT, rig.readByte(DST_ADDR + COUNT));
		}
		report("save_mode_direct", ok, detail);
	}

	// Case 10: indirect_table
	void case_indirect_table()
	{
		Rig rig;
		// Test choice: 0x300 bytes of source pattern to cover the three entries
		constexpr uint32_t SRC_SIZE = 0x300;
		// Test choice: entry sizes from the manual's indirect mode example (p. 23)
		constexpr uint32_t ENTRY1_COUNT = 0x10;
		constexpr uint32_t ENTRY2_COUNT = 0x08;
		constexpr uint32_t ENTRY3_COUNT = 0x04;
		// Test choice: 0x100-byte stride between entries
		constexpr uint32_t ENTRY_STRIDE = 0x100;
		// Test choice: table, source and destination base addresses; a VDP1 VRAM source, as an entry from work RAM-H to
		// work RAM-H holds the engine (#109, case_console_refused_and_made)
		constexpr uint32_t TABLE_ADDR = 0x06000000;
		constexpr uint32_t SRC_BASE = 0x05C01000;
		constexpr uint32_t DST_BASE = 0x06003000;
		// DxAD 102H: the write add Table 3.3 gives work RAM-H (p. 43); 101H doesn't copy whole there (#272)
		constexpr uint32_t AD_VAL = AD_WRAM_H;
		// Test choice: DxMD value 0x01000007 (indirect, factor 111B)
		constexpr uint32_t MD_VAL = 0x01000007;
		// Test choice: detail buffer size
		constexpr size_t DETAIL_SIZE = 256;

		// Fill source
		rig.fillPattern(SRC_BASE, SRC_SIZE);

		// Write table
		// Entry 1
		rig.writeLong(TABLE_ADDR + IND_COUNT, ENTRY1_COUNT);
		rig.writeLong(TABLE_ADDR + IND_WRITE, DST_BASE);
		rig.writeLong(TABLE_ADDR + IND_READ, SRC_BASE);
		// Entry 2
		rig.writeLong(TABLE_ADDR + IND_ENTRY + IND_COUNT, ENTRY2_COUNT);
		rig.writeLong(TABLE_ADDR + IND_ENTRY + IND_WRITE, DST_BASE + ENTRY_STRIDE);
		rig.writeLong(TABLE_ADDR + IND_ENTRY + IND_READ, SRC_BASE + ENTRY_STRIDE);
		// Entry 3
		rig.writeLong(TABLE_ADDR + (IND_ENTRY * 2) + IND_COUNT, ENTRY3_COUNT);
		rig.writeLong(TABLE_ADDR + (IND_ENTRY * 2) + IND_WRITE, DST_BASE + (ENTRY_STRIDE * 2));
		rig.writeLong(TABLE_ADDR + (IND_ENTRY * 2) + IND_READ, IND_END | (SRC_BASE + (ENTRY_STRIDE * 2)));

		// set(0, 0, table, 0, 0x102, 0x01000007)
		rig.set(0, 0, TABLE_ADDR, 0, AD_VAL, MD_VAL);
		rig.en(0, EN_ENABLE | EN_START);

		bool ok = true;
		char detail[DETAIL_SIZE] = "";
		// Check 1
		if (!rig.checkPattern(DST_BASE, ENTRY1_COUNT))
		{
			ok = false;
			snprintf(detail, sizeof(detail), "dst 0x%08X pattern mismatch", DST_BASE);
		}
		if (rig.readByte(DST_BASE + ENTRY1_COUNT) != 0)
		{
			ok = false;
			snprintf(detail, sizeof(detail), "byte at 0x%08X is 0x%02X, expected 0", DST_BASE + ENTRY1_COUNT, rig.readByte(DST_BASE + ENTRY1_COUNT));
		}
		// Check 2
		if (!rig.checkPattern(DST_BASE + ENTRY_STRIDE, ENTRY2_COUNT))
		{
			ok = false;
			snprintf(detail, sizeof(detail), "dst 0x%08X pattern mismatch", DST_BASE + ENTRY_STRIDE);
		}
		if (rig.readByte(DST_BASE + ENTRY_STRIDE + ENTRY2_COUNT) != 0)
		{
			ok = false;
			snprintf(detail, sizeof(detail), "byte at 0x%08X is 0x%02X, expected 0", DST_BASE + ENTRY_STRIDE + ENTRY2_COUNT, rig.readByte(DST_BASE + ENTRY_STRIDE + ENTRY2_COUNT));
		}
		// Check 3
		if (!rig.checkPattern(DST_BASE + (ENTRY_STRIDE * 2), ENTRY3_COUNT))
		{
			ok = false;
			snprintf(detail, sizeof(detail), "dst 0x%08X pattern mismatch", DST_BASE + (ENTRY_STRIDE * 2));
		}
		if (rig.readByte(DST_BASE + (ENTRY_STRIDE * 2) + ENTRY3_COUNT) != 0)
		{
			ok = false;
			snprintf(detail, sizeof(detail), "byte at 0x%08X is 0x%02X, expected 0", DST_BASE + (ENTRY_STRIDE * 2) + ENTRY3_COUNT, rig.readByte(DST_BASE + (ENTRY_STRIDE * 2) + ENTRY3_COUNT));
		}
		if ((rig.readIST() & IST_L0) == 0)
		{
			ok = false;
			snprintf(detail, sizeof(detail), "IST bit 11 not set, IST=0x%04X", rig.readIST());
		}
		// D0W still reads 0x06000000
		uint32_t w0 = rig.readReg(0, OFF_W);
		if (w0 != TABLE_ADDR)
		{
			ok = false;
			snprintf(detail, sizeof(detail), "D0W=0x%08X, expected 0x%08X", w0, TABLE_ADDR);
		}
		report("indirect_table", ok, detail);
	}
	// Test addresses and sizes shared by the indirect cases (test choice)
	constexpr uint32_t TABLE_ADDR = 0x06000000;
	constexpr uint32_t DETAIL_SIZE = 256;

	// Case 11: indirect_update_mode
	void case_indirect_update_mode()
	{
		Rig rig;
		constexpr uint32_t SRC_BASE = 0x05C01000;    // test choice: VDP1 VRAM (work RAM-H to work RAM-H holds, #109)
		constexpr uint32_t DST_BASE = 0x06003000;    // test choice
		constexpr uint32_t FILL_SIZE = 0x300;        // test choice
		constexpr uint32_t ENTRY0_COUNT = 0x10;      // test choice
		constexpr uint32_t ENTRY1_COUNT = 0x08;      // test choice
		constexpr uint32_t ENTRY2_COUNT = 0x04;      // test choice
		constexpr uint32_t ENTRY_ADDR_STEP = 0x100;  // test choice, per-entry address offset

		rig.fillPattern(SRC_BASE, FILL_SIZE);

		rig.writeLong(TABLE_ADDR + IND_COUNT, ENTRY0_COUNT);
		rig.writeLong(TABLE_ADDR + IND_WRITE, DST_BASE);
		rig.writeLong(TABLE_ADDR + IND_READ, SRC_BASE);
		rig.writeLong(TABLE_ADDR + IND_ENTRY, ENTRY1_COUNT);
		rig.writeLong(TABLE_ADDR + IND_ENTRY + IND_WRITE, DST_BASE + ENTRY_ADDR_STEP);
		rig.writeLong(TABLE_ADDR + IND_ENTRY + IND_READ, SRC_BASE + ENTRY_ADDR_STEP);
		rig.writeLong(TABLE_ADDR + 2 * IND_ENTRY, ENTRY2_COUNT);
		rig.writeLong(TABLE_ADDR + 2 * IND_ENTRY + IND_WRITE, DST_BASE + 2 * ENTRY_ADDR_STEP);
		rig.writeLong(TABLE_ADDR + 2 * IND_ENTRY + IND_READ, IND_END | (SRC_BASE + 2 * ENTRY_ADDR_STEP));

		// DxMD: indirect, write-update, factor 7 (p. 23); DxAD: work RAM-H's 102H (Table 3.3, p. 43; #272)
		rig.set(0, 0, TABLE_ADDR, 0, AD_WRAM_H, MD_INDIRECT_UPDATE);
		rig.en(0, EN_ENABLE | EN_START);

		bool ok = true;
		char detail[DETAIL_SIZE] = "";
		uint32_t w0 = rig.readReg(0, OFF_W);
		if (w0 != TABLE_ADDR + 3 * IND_ENTRY)
		{
			ok = false;
			snprintf(detail, sizeof(detail), "D0W=0x%08X, expected 0x%08X", w0, TABLE_ADDR + 3 * IND_ENTRY);
		}
		report("indirect_update_mode", ok, detail);
	}

	// Case 12: indirect_count_20_bits_level1
	void case_indirect_count_20_bits_level1()
	{
		Rig rig;
		constexpr uint32_t SRC_ADDR = 0x05C10000;    // test choice: VDP1 VRAM (work RAM-H to work RAM-H holds, #109)
		constexpr uint32_t DST_ADDR = 0x06030000;    // test choice
		constexpr uint32_t TRANSFER_COUNT = 0x1010;  // test choice, 20-bit count (Technical Bulletin cheviman/saturn-fullset#39)
		constexpr uint32_t FILL_SIZE = 0x1020;       // test choice, count + 0x10

		rig.fillPattern(SRC_ADDR, FILL_SIZE);

		// Single entry with the end bit set on the read address (the bulletin, item 25)
		rig.writeLong(TABLE_ADDR + IND_COUNT, TRANSFER_COUNT);
		rig.writeLong(TABLE_ADDR + IND_WRITE, DST_ADDR);
		rig.writeLong(TABLE_ADDR + IND_READ, IND_END | SRC_ADDR);

		// DxMD: indirect, save mode, factor 7 (p. 23); DxAD: work RAM-H's 102H (Table 3.3, p. 43; #272)
		rig.set(1, 0, TABLE_ADDR, 0, AD_WRAM_H, MD_INDIRECT_START);
		rig.en(1, EN_ENABLE | EN_START);

		bool ok = true;
		char detail[DETAIL_SIZE] = "";
		if (!rig.checkPattern(DST_ADDR, TRANSFER_COUNT))
		{
			ok = false;
			snprintf(detail, sizeof(detail), "pattern mismatch in first 0x%08X bytes", TRANSFER_COUNT);
		}
		if (rig.readByte(DST_ADDR + TRANSFER_COUNT) != 0)
		{
			ok = false;
			snprintf(detail, sizeof(detail), "byte at 0x%08X is 0x%02X, expected 0", DST_ADDR + TRANSFER_COUNT, rig.readByte(DST_ADDR + TRANSFER_COUNT));
		}
		report("indirect_count_20_bits_level1", ok, detail);
	}
	// Case 13: factor_vblank_in_repeats
	void case_factor_vblank_in_repeats()
	{
		Rig rig;
		// Test choice: source and destination in work RAM-H, 16-byte transfer
		constexpr uint32_t SRC_ADDR = 0x05C01000;
		constexpr uint32_t DST_ADDR = 0x06002000;
		constexpr int TRANSFER_BYTES = 0x10;
		constexpr int DETAIL_SIZE = 256;

		rig.fillPattern(SRC_ADDR, TRANSFER_BYTES);

		rig.set(0, SRC_ADDR, DST_ADDR, TRANSFER_BYTES, AD_WRAM_H, FACTOR_VBLANK_IN);
		rig.en(0, EN_ENABLE);

		bool ok = true;
		char detail[DETAIL_SIZE] = "";

		// Nothing copied yet
		if (rig.readByte(DST_ADDR) != 0)
		{
			ok = false;
			snprintf(detail, sizeof(detail), "copied before vblankIn");
		}

		rig.bus->vblankIn();
		if (!rig.checkPattern(DST_ADDR, TRANSFER_BYTES))
		{
			ok = false;
			snprintf(detail, sizeof(detail), "pattern mismatch after 1st vblankIn");
		}

		rig.zeroRange(DST_ADDR, TRANSFER_BYTES);
		rig.bus->vblankIn();
		if (!rig.checkPattern(DST_ADDR, TRANSFER_BYTES))
		{
			ok = false;
			snprintf(detail, sizeof(detail), "pattern mismatch after 2nd vblankIn");
		}

		rig.en(0, 0);
		rig.zeroRange(DST_ADDR, TRANSFER_BYTES);
		rig.bus->vblankIn();
		if (rig.readByte(DST_ADDR) != 0)
		{
			ok = false;
			snprintf(detail, sizeof(detail), "copied after disable");
		}

		report("factor_vblank_in_repeats", ok, detail);
	}

	// Case 14: factor_hblank_in
	void case_factor_hblank_in()
	{
		Rig rig;
		// Test choice: source and destination in work RAM-H, 16-byte transfer
		constexpr uint32_t SRC_ADDR = 0x05C01000;
		constexpr uint32_t DST_ADDR = 0x06002000;
		constexpr int TRANSFER_BYTES = 0x10;
		constexpr int DETAIL_SIZE = 256;

		rig.fillPattern(SRC_ADDR, TRANSFER_BYTES);

		rig.set(0, SRC_ADDR, DST_ADDR, TRANSFER_BYTES, AD_WRAM_H, FACTOR_HBLANK_IN);
		rig.en(0, EN_ENABLE);

		bool ok = true;
		char detail[DETAIL_SIZE] = "";

		rig.bus->vblankIn();
		if (rig.readByte(DST_ADDR) != 0)
		{
			ok = false;
			snprintf(detail, sizeof(detail), "copied on vblankIn");
		}

		rig.bus->hblankIn(0);
		if (!rig.checkPattern(DST_ADDR, TRANSFER_BYTES))
		{
			ok = false;
			snprintf(detail, sizeof(detail), "pattern mismatch after hblankIn");
		}

		report("factor_hblank_in", ok, detail);
	}
	// Case 15: start_bit_and_enable
	void case_start_bit_and_enable()
	{
		Rig rig;
		// test choice: 16 bytes of pattern, source and destination in WRAM-H
		constexpr uint32_t SRC_ADDR = 0x05C01000;
		constexpr uint32_t DST_ADDR = 0x06002000;
		constexpr uint32_t COUNT = 0x10;
		constexpr uint32_t AD = AD_WRAM_H; // DxAD 102H: the write add Table 3.3 gives work RAM-H (p. 43); 101H doesn't copy whole there (#272)
		constexpr int DETAIL_SIZE = 256;

		rig.fillPattern(SRC_ADDR, COUNT);

		rig.set(0, SRC_ADDR, DST_ADDR, COUNT, AD, FACTOR_START);

		bool ok = true;
		char detail[DETAIL_SIZE] = "";

		rig.en(0, EN_ENABLE); // Enable only
		if (rig.readByte(DST_ADDR) != 0)
		{
			ok = false;
			snprintf(detail, sizeof(detail), "copied with enable only");
		}

		rig.en(0, EN_START); // Start only
		if (rig.readByte(DST_ADDR) != 0)
		{
			ok = false;
			snprintf(detail, sizeof(detail), "copied with start only");
		}

		rig.en(0, EN_ENABLE | EN_START); // Enable and Start
		if (!rig.checkPattern(DST_ADDR, COUNT))
		{
			ok = false;
			snprintf(detail, sizeof(detail), "pattern mismatch with enable and start");
		}

		report("start_bit_and_enable", ok, detail);
	}

	// Case 16: start_bit_ignored_for_events
	void case_start_bit_ignored_for_events()
	{
		Rig rig;
		// test choice: 16 bytes of pattern, source and destination in WRAM-H
		constexpr uint32_t SRC_ADDR = 0x05C01000;
		constexpr uint32_t DST_ADDR = 0x06002000;
		constexpr uint32_t COUNT = 0x10;
		constexpr uint32_t AD = AD_WRAM_H; // DxAD 102H: the write add Table 3.3 gives work RAM-H (p. 43); 101H doesn't copy whole there (#272)
		constexpr int DETAIL_SIZE = 256;

		rig.fillPattern(SRC_ADDR, COUNT);

		rig.set(0, SRC_ADDR, DST_ADDR, COUNT, AD, FACTOR_VBLANK_IN);
		rig.en(0, EN_ENABLE | EN_START); // Enable and Start

		bool ok = true;
		char detail[DETAIL_SIZE] = "";

		if (rig.readByte(DST_ADDR) != 0)
		{
			ok = false;
			snprintf(detail, sizeof(detail), "copied at write");
		}

		rig.bus->vblankIn();
		if (!rig.checkPattern(DST_ADDR, COUNT))
		{
			ok = false;
			snprintf(detail, sizeof(detail), "pattern mismatch after vblankIn");
		}

		report("start_bit_ignored_for_events", ok, detail);
	}
	// Case 17: factor_timer0
	void case_factor_timer0()
	{
		Rig rig;
		// Test choice: source and destination addresses in WRAM-H, 0x1000 apart
		constexpr uint32_t SRC = 0x05C01000;
		constexpr uint32_t DST = 0x06002000;
		// Test choice: transfer size
		constexpr int COUNT = 0x10;
		// DxAD 102H: the write add Table 3.3 gives work RAM-H (p. 43); 101H doesn't copy whole there (#272)
		constexpr uint32_t AD = AD_WRAM_H;
		// Test choice: detail buffer size
		constexpr int DETAIL_SIZE = 256;

		rig.fillPattern(SRC, COUNT);

		rig.bus->writeLong(SCU_BASE + OFF_T1MD, T1MD_EN);
		rig.bus->writeLong(SCU_BASE + OFF_T0C, 0);

		rig.set(0, SRC, DST, COUNT, AD, FACTOR_TIMER0);
		rig.en(0, EN_ENABLE);

		bool ok = true;
		char detail[DETAIL_SIZE] = "";

		rig.bus->vblankOut();
		if (!rig.checkPattern(DST, COUNT))
		{
			ok = false;
			snprintf(detail, sizeof(detail), "pattern mismatch after vblankOut");
		}

		report("factor_timer0", ok, detail);
	}
}

int main()
{
	case_direct_wram();
	case_console_refused_and_made();
	case_level1_count_zero_is_4k();
	case_level2_count_12_bits();
	case_level0_count_20_bits();
	case_bbus_add_value_example();
	case_bbus_add_2_contiguous();
	case_wram_write_add_not_effective();
	case_update_bits_direct();
	case_save_mode_direct();
	case_indirect_table();
	case_indirect_update_mode();
	case_indirect_count_20_bits_level1();
	case_factor_vblank_in_repeats();
	case_factor_hblank_in();
	case_start_bit_and_enable();
	case_start_bit_ignored_for_events();
	case_factor_timer0();

	return failures == 0 ? 0 : 1;
}
