/**
 *    Name:         divu.cpp
 *    Description:  The SH-2 division unit's overflow (#519): a quotient outside signed 32 bits overflows, and so does
 *                  a division between two negative numbers whose quotient is the maximum value with a remainder
 *                  (SH7604 hardware manual 10.3.3, p. 293). OVF is set, and with OVFIE at 0 DVDNTL takes the maximum
 *                  value to the plus side, the minimum to the minus side (10.3.3; table 10.2, p. 294). The rest of
 *                  the result registers on overflow isn't stated: it isn't checked here (sdk/tests/sh2_divu is the
 *                  console probe). The expected values are the manual's and the arithmetic's, not the emulator's.
 *    Version:      0.1.0
 *    Created:      07-12-2026
 *    Modified:     07-12-2026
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
	// DVDNTL on an overflow with OVFIE at 0 (10.3.3, p. 293; table 10.2, p. 294).
	constexpr uint32_t DVDNTL_PLUS = 0x7FFFFFFF, DVDNTL_MINUS = 0x80000000;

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

		// A 64/32 division of dividend by divisor, DVCR cleared first and its OVFIE given.
		void divide64(int64_t dividend, int32_t divisor, uint32_t dvcr = 0)
		{
			cpu.writeLong(DVCR, dvcr);
			cpu.writeLong(DVSR, static_cast<uint32_t>(divisor));
			cpu.writeLong(DVDNTH, static_cast<uint32_t>(static_cast<uint64_t>(dividend) >> 32));
			cpu.writeLong(DVDNTL, static_cast<uint32_t>(dividend));
		}
		void divide32(int32_t dividend, int32_t divisor)
		{
			cpu.writeLong(DVCR, 0);
			cpu.writeLong(DVSR, static_cast<uint32_t>(divisor));
			cpu.writeLong(DVDNT, static_cast<uint32_t>(dividend));
		}
		uint32_t ovf() { return cpu.readLong(DVCR) & OVF; }
	};

	// A 64/32 division that doesn't overflow: OVF 0, the quotient in DVDNTL, the remainder in DVDNTH (10.3.1, p. 292).
	void fits64(const char* name, int64_t dividend, int32_t divisor)
	{
		Rig r;
		r.divide64(dividend, divisor);
		check(name, "OVF", r.ovf(), 0);
		check(name, "DVDNTL", r.cpu.readLong(DVDNTL), static_cast<uint32_t>(dividend / divisor));
		check(name, "DVDNTH", r.cpu.readLong(DVDNTH), static_cast<uint32_t>(dividend % divisor));
	}

	// A 64/32 division that overflows: OVF 1, with OVFIE at 0 DVDNTL the side's value; with OVFIE at 1 OVF only.
	void overflows64(const char* name, int64_t dividend, int32_t divisor, uint32_t dvdntl)
	{
		Rig r;
		r.divide64(dividend, divisor);
		check(name, "OVF", r.ovf(), OVF);
		check(name, "DVDNTL", r.cpu.readLong(DVDNTL), dvdntl);
		Rig e;
		e.divide64(dividend, divisor, OVFIE);
		check(name, "OVF with OVFIE", e.ovf(), OVF);
	}
}

int main()
{
	// The boundaries just inside: -2^31 and 2^31-1 fit
	fits64("minus_2_31_fits", INT64_C(0x80000000), -1);
	fits64("minus_2_31_by_2_fits", INT64_C(0x100000000), -2);
	fits64("plus_2_31_less_1_fits", INT64_C(0x7FFFFFFF), 1);
	fits64("ordinary", INT64_C(-1000000007), 7);
	// Two negative numbers, the maximum quotient with no remainder: it fits
	fits64("two_negatives_max_exact", -INT64_C(0xFFFFFFFE), -2);

	// #519: the minus side from -2^31-1 down to -2^32 overflows (10.3.3, p. 293)
	overflows64("2_32_by_minus_1", INT64_C(0x100000000), -1, DVDNTL_MINUS);
	overflows64("minus_2_31_less_1", INT64_C(0x80000001), -1, DVDNTL_MINUS);
	overflows64("minus_2_31_less_3_by_2", INT64_C(0x100000006), -2, DVDNTL_MINUS);
	overflows64("minus_2_32_exact", INT64_C(0x200000000), -2, DVDNTL_MINUS);
	overflows64("minus_2_32_by_negative_dividend", -INT64_C(0x100000000), 1, DVDNTL_MINUS);
	// The quotients past it, which the native flagged before #519 as well
	overflows64("minus_2_32_less_1", INT64_C(0x200000002), -2, DVDNTL_MINUS);
	overflows64("plus_2_31", INT64_C(0x80000000), 1, DVDNTL_PLUS);
	// Two negative numbers, the maximum quotient and a negative remainder: an overflow to the plus side (10.3.3)
	overflows64("two_negatives_max_remainder", -INT64_C(0xFFFFFFFF), -2, DVDNTL_PLUS);
	// -2^63 / -1, whose quotient no 64-bit integer holds
	overflows64("minus_2_63_by_minus_1", INT64_MIN, -1, DVDNTL_PLUS);

	// 32/32: H'80000000 / -1 is the one quotient outside signed 32 bits, to the plus side
	{
		Rig r;
		r.divide32(INT32_MIN, -1);
		check("32_min_by_minus_1", "OVF", r.ovf(), OVF);
		check("32_min_by_minus_1", "DVDNT", r.cpu.readLong(DVDNT), DVDNTL_PLUS);
		r.divide32(INT32_MIN, 1);
		check("32_min_by_1", "OVF", r.ovf(), 0);
		check("32_min_by_1", "DVDNT", r.cpu.readLong(DVDNT), DVDNTL_MINUS);
		r.divide32(-7, 2);
		check("32_minus_7_by_2", "DVDNT", r.cpu.readLong(DVDNT), static_cast<uint32_t>(-3));
		check("32_minus_7_by_2", "DVDNTH", r.cpu.readLong(DVDNTH), static_cast<uint32_t>(-1));
	}
	return g_fail ? 1 : 0;
}
