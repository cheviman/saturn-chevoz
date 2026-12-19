/**
 *    Name:         divu.cpp
 *    Description:  The SH-2 division unit against the console (#205): the 30 divisions of sdk/tests/sh2_divu's two
 *                  discs, with DVCR, DVDNTH, DVDNTL and DVDNT as the console read them (US console + SAROO,
 *                  08-12-2026: sh2_divu, folder `B-519 divu 83546f0`, SUM 571865D6; sh2_divu_edges, folder
 *                  `C-519 divuedges 2794312`, SUM 95983909), and a few divisions that fit, against the arithmetic
 *                  (10.3.1 and 10.3.2, p. 292). The control is a91f8772's divider put back (sh2.cpp at 83546f08).
 *    Version:      0.2.1
 *    Created:      07-12-2026
 *    Modified:     08-12-2026
 *    Author:       Sebastian Toyos
 */
#include "bus.h"
#include "sh2/sh2.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <memory>

namespace
{
	// 1 MB of flat RAM, mirrored over the whole space, as ftcsr.cpp's.
	class FlatBus : public saturn::Bus
	{
	public:
		std::array<uint8_t, 0x100000> ram{};

		uint8_t readByte(uint32_t a) override { return ram[a & 0xFFFFF]; }
		uint16_t readWord(uint32_t a) override { return static_cast<uint16_t>((readByte(a) << 8) | readByte(a + 1)); }
		uint32_t readLong(uint32_t a) override { return (static_cast<uint32_t>(readWord(a)) << 16) | readWord(a + 2); }
		void writeByte(uint32_t a, uint8_t v) override { ram[a & 0xFFFFF] = v; }
		void writeWord(uint32_t a, uint16_t v) override
		{
			writeByte(a, static_cast<uint8_t>(v >> 8));
			writeByte(a + 1, static_cast<uint8_t>(v));
		}
		void writeLong(uint32_t a, uint32_t v) override
		{
			writeWord(a, static_cast<uint16_t>(v >> 16));
			writeWord(a + 2, static_cast<uint16_t>(v));
		}
	};

	// The DIVU's registers (table 10.1, p. 289) and DVCR's bits (10.2.3, p. 290).
	constexpr uint32_t DVSR = 0xFFFFFF00;
	constexpr uint32_t DVDNT = 0xFFFFFF04;
	constexpr uint32_t DVCR = 0xFFFFFF08;
	constexpr uint32_t DVDNTH = 0xFFFFFF10;
	constexpr uint32_t DVDNTL = 0xFFFFFF14;
	constexpr uint32_t OVF = 0x1, OVFIE = 0x2;

	bool g_fail = false;

	void check(const char* name, const char* what, uint32_t got, uint32_t expected)
	{
		if(got == expected) printf("PASS %s %s\n", name, what);
		else
		{
			printf("FAIL %s: %s expected %08X, got %08X\n", name, what, expected, got);
			g_fail = true;
		}
	}

	struct Rig
	{
		// On the heap: its 1 MB is all of a Windows program's stack.
		std::unique_ptr<FlatBus> bus = std::make_unique<FlatBus>();
		saturn::Sh2 cpu{ *bus, "master" };

		// The disc's order: DVCR, DVSR, then DVDNTH and DVDNTL (64/32) or DVDNT (32/32).
		void divide(bool wide, uint32_t high, uint32_t low, uint32_t divisor, uint32_t dvcr)
		{
			cpu.writeLong(DVCR, dvcr);
			cpu.writeLong(DVSR, divisor);
			if(wide)
			{
				cpu.writeLong(DVDNTH, high);
				cpu.writeLong(DVDNTL, low);
			}
			else cpu.writeLong(DVDNT, low);
		}
	};

	// One row of sdk/tests/sh2_divu: the operands as the disc writes them, and the four registers the console read.
	struct ConsoleRow
	{
		const char* name;
		bool wide;
		uint32_t high, low, divisor, dvcr;
		uint32_t readDvcr, readDvdnth, readDvdntl, readDvdnt;
	};

	constexpr ConsoleRow CONSOLE[] = {
		{ "01 2^31/-1", true, 0x00000000, 0x80000000, 0xFFFFFFFF, 0, 1, 0xFFFFFFFE, 0x80000000, 0x80000000 },
		{ "02 -1E9-7/7", true, 0xFFFFFFFF, 0xC46535F9, 0x00000007, 0, 0, 0xFFFFFFFA, 0xF77C2C49, 0xF77C2C49 },
		{ "03 NN MAX", true, 0xFFFFFFFF, 0x00000002, 0xFFFFFFFE, 0, 0, 0x00000000, 0x7FFFFFFF, 0x7FFFFFFF },
		{ "04 2^32/-1", true, 0x00000001, 0x00000000, 0xFFFFFFFF, 0, 1, 0xFFFFFFFE, 0x80000000, 0x80000000 },
		{ "05 -2^31-1", true, 0x00000000, 0x80000001, 0xFFFFFFFF, 0, 1, 0xFFFFFFFE, 0x80000000, 0x80000000 },
		{ "06 -2^31-3", true, 0x00000001, 0x00000006, 0xFFFFFFFE, 0, 1, 0xFFFFFFFC, 0x80000000, 0x80000000 },
		{ "07 -2^32", true, 0x00000002, 0x00000000, 0xFFFFFFFE, 0, 1, 0xFFFFFFFC, 0x80000000, 0x80000000 },
		{ "08 -2^32-1", true, 0x00000002, 0x00000002, 0xFFFFFFFE, 0, 1, 0xFFFFFFFC, 0x80000000, 0x80000000 },
		{ "09 2^31/1", true, 0x00000000, 0x80000000, 0x00000001, 0, 1, 0xFFFFFFFE, 0x7FFFFFFF, 0x7FFFFFFF },
		{ "10 NN MAX R", true, 0xFFFFFFFF, 0x00000001, 0xFFFFFFFE, 0, 0, 0xFFFFFFFF, 0x7FFFFFFF, 0x7FFFFFFF },
		{ "11 -2^63/-1", true, 0x80000000, 0x00000000, 0xFFFFFFFF, 0, 1, 0x0000000A, 0x7FFFFFFF, 0x7FFFFFFF },
		{ "12 32 MIN/-1", false, 0, 0x80000000, 0xFFFFFFFF, 0, 0, 0x00000000, 0x80000000, 0x80000000 },
		{ "13 32 MIN/1", false, 0, 0x80000000, 0x00000001, 0, 0, 0x00000000, 0x80000000, 0x80000000 },
		{ "14 2^32/-1 I", true, 0x00000001, 0x00000000, 0xFFFFFFFF, OVFIE, OVFIE | OVF, 0xFFFFFFFE, 0x00000003,
			0x00000003 },
		{ "15 NN MAX I", true, 0xFFFFFFFF, 0x00000001, 0xFFFFFFFE, OVFIE, OVFIE, 0xFFFFFFFF, 0x7FFFFFFF, 0x7FFFFFFF },
		// sh2_divu_edges, 08-12-2026, folder `C-519 divuedges 2794312`, SUM 95983909: rows 16-18 are where a
		// quotient-range test (Mednafen's) would overflow, 23-26 a divisor of 0.
		{ "16 -2^31/1", true, 0xFFFFFFFF, 0x80000000, 0x00000001, 0, 0, 0x00000000, 0x80000000, 0x80000000 },
		{ "17 -2^32/2", true, 0xFFFFFFFF, 0x00000000, 0x00000002, 0, 0, 0x00000000, 0x80000000, 0x80000000 },
		{ "18 -2^33/4 I", true, 0xFFFFFFFE, 0x00000000, 0x00000004, OVFIE, OVFIE, 0x00000000, 0x80000000,
			0x80000000 },
		{ "19 -2^31-1/1", true, 0xFFFFFFFF, 0x7FFFFFFF, 0x00000001, 0, OVF, 0x00000001, 0x80000000, 0x80000000 },
		{ "20 -2^31-1 I", true, 0xFFFFFFFF, 0x7FFFFFFF, 0x00000001, OVFIE, OVFIE | OVF, 0x00000001, 0xFFFFFFFD,
			0xFFFFFFFD },
		{ "21 -2^32/-2", true, 0xFFFFFFFF, 0x00000000, 0xFFFFFFFE, 0, 0, 0x00000000, 0x80000000, 0x80000000 },
		{ "22 NN 2^31 I", true, 0xFFFFFFFE, 0xFFFFFFFF, 0xFFFFFFFE, OVFIE, OVFIE | OVF, 0x00000003, 0xFFFFFFFA,
			0xFFFFFFFA },
		{ "23 X/0", true, 0x12345678, 0x9ABCDEF0, 0x00000000, 0, OVF, 0x91A2B3C4, 0x7FFFFFFF, 0x7FFFFFFF },
		{ "24 X/0 I", true, 0x12345678, 0x9ABCDEF0, 0x00000000, OVFIE, OVFIE | OVF, 0x91A2B3C4, 0xD5E6F787,
			0xD5E6F787 },
		{ "25 32 -X/0", false, 0, 0x9ABCDEF0, 0x00000000, 0, OVF, 0xFFFFFFFC, 0x80000000, 0x80000000 },
		{ "26 32 X/0 I", false, 0, 0x12345678, 0x00000000, OVFIE, OVFIE | OVF, 0x00000000, 0x91A2B3C7, 0x91A2B3C7 },
		{ "27 PP OV I", true, 0x00000003, 0xF0000000, 0x00000002, OVFIE, OVFIE | OVF, 0x00000003, 0x80000007,
			0x80000007 },
		{ "28 -2^63/7 I", true, 0x80000000, 0x00000001, 0x00000007, OVFIE, OVFIE | OVF, 0x00000046, 0x0000000B,
			0x0000000B },
		{ "29 X/MIN", true, 0x3FFFFFFF, 0x80000000, 0x80000000, 0, 0, 0x00000000, 0x80000001, 0x80000001 },
		{ "30 -2^62/MIN", true, 0xC0000000, 0x00000000, 0x80000000, 0, 0, 0x00000000, 0x80000000, 0x80000000 },
	};

	// A division that fits, against the arithmetic: OVF 0, the quotient truncated toward zero in DVDNTL (and DVDNT),
	// the remainder in DVDNTH (10.3.1 and 10.3.2, p. 292).
	void fits(const char* name, bool wide, int64_t dividend, int32_t divisor)
	{
		Rig r;
		r.divide(wide, static_cast<uint32_t>(static_cast<uint64_t>(dividend) >> 32), static_cast<uint32_t>(dividend),
			static_cast<uint32_t>(divisor), 0);
		check(name, "OVF", r.cpu.readLong(DVCR) & OVF, 0);
		check(name, "DVDNTL", r.cpu.readLong(DVDNTL), static_cast<uint32_t>(dividend / divisor));
		check(name, "DVDNT", r.cpu.readLong(DVDNT), static_cast<uint32_t>(dividend / divisor));
		check(name, "DVDNTH", r.cpu.readLong(DVDNTH), static_cast<uint32_t>(dividend % divisor));
	}
}

int main()
{
	for(const ConsoleRow& row : CONSOLE)
	{
		Rig r;
		r.divide(row.wide, row.high, row.low, row.divisor, row.dvcr);
		check(row.name, "DVCR", r.cpu.readLong(DVCR), row.readDvcr);
		check(row.name, "DVDNTH", r.cpu.readLong(DVDNTH), row.readDvdnth);
		check(row.name, "DVDNTL", r.cpu.readLong(DVDNTL), row.readDvdntl);
		check(row.name, "DVDNT", r.cpu.readLong(DVDNT), row.readDvdnt);
	}

	fits("64_plus_2_31_less_1", true, INT64_C(0x7FFFFFFF), 1);
	fits("64_minus_2_31_less_1_by_minus_1", true, -INT64_C(0x7FFFFFFF), -1);
	fits("64_ordinary_negative_divisor", true, INT64_C(1000000007), -7);
	fits("32_minus_7_by_2", false, -7, 2);
	fits("32_max_by_minus_1", false, INT32_MAX, -1);
	return g_fail ? 1 : 0;
}
