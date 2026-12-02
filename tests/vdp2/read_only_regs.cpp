/**
 *    Name:         read_only_regs.cpp
 *    Description:  The VDP2's read-only registers keep no write (#363): TVSTAT (180004H, p. 21), VRSIZE's version
 *                  number VER (180006H bits 3-0), HCNT (180008H, p. 23) and VCNT (18000AH, p. 24) are read-only in
 *                  ST-058-R2, so two programs that write different values there leave the same register bank, which
 *                  is what --dump writes (vdp2-regs.bin). The control writes different values to a writable
 *                  register (BGON, 180020H) and the banks differ. Reads of any size answer with the bus's status:
 *                  a byte or a long word read of TVSTAT gives the status, not the written bytes.
 *    Version:      0.1.0
 *    Created:      02-12-2026
 *    Modified:     02-12-2026
 *    Author:       Sebastian Toyos
 */
#include "system_bus/system_bus.h"

#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace
{
	bool g_fail = false;

	// VDP2 registers on the SH-2's bus (ST-058-R2)
	constexpr uint32_t VDP2_REG_BASE = 0x25F80000u;
	constexpr uint32_t TVMD = 0x00, TVSTAT = 0x04, VRSIZE = 0x06, HCNT = 0x08, VCNT = 0x0A, BGON = 0x20;
	constexpr uint16_t ALL_ONES = 0xFFFF;
	constexpr uint16_t PATTERN = 0x5A5A;
	// VRSIZE: VRAMSZ is bit 15 (read/write), VER bits 3-0 (read only)
	constexpr uint16_t VRAMSZ = 0x8000;
	constexpr uint16_t VER = 0x000F;
	// TVSTAT with the display off and nothing latched, on NTSC: VBLANK reads 1 with DISP 0 (p. 21) and ODD is 1
	// out of interlace (p. 23)
	constexpr uint16_t TVSTAT_VBLANK = 0x0008, TVSTAT_ODD = 0x0002;
	constexpr uint16_t TVSTAT_AT_REST = TVSTAT_VBLANK | TVSTAT_ODD;
	constexpr uint32_t BGON_A = 0x0001, BGON_B = 0x0002;

	void report(const std::string& name, bool ok, const std::string& msg)
	{
		if(ok) printf("PASS %s\n", name.c_str());
		else
		{
			printf("FAIL %s: %s\n", name.c_str(), msg.c_str());
			g_fail = true;
		}
	}

	std::string hex(uint32_t v)
	{
		char b[16];
		std::snprintf(b, sizeof b, "%08X", v);
		return b;
	}

	// A bus whose program wrote `v` to every read-only register, as words, and `bgon` to BGON
	std::unique_ptr<saturn::SystemBus> written(uint16_t v, uint16_t bgon)
	{
		auto bus = std::make_unique<saturn::SystemBus>();
		bus->writeWord(VDP2_REG_BASE + TVSTAT, v);
		bus->writeWord(VDP2_REG_BASE + VRSIZE, static_cast<uint16_t>(v & VER));
		bus->writeWord(VDP2_REG_BASE + HCNT, v);
		bus->writeWord(VDP2_REG_BASE + VCNT, v);
		bus->writeWord(VDP2_REG_BASE + BGON, bgon);
		return bus;
	}
}

int main()
{
	// Different writes to the read-only registers leave the same bank: the dump can't tell the two programs apart
	{
		auto a = written(0, BGON_A);
		auto b = written(ALL_ONES, BGON_A);
		report("read_only_writes_leave_same_bank", a->vdp2Regs == b->vdp2Regs, "the banks differ");
	}
	// The same with a long word over TVSTAT and VRSIZE, and with bytes
	{
		auto a = written(0, BGON_A);
		auto b = std::make_unique<saturn::SystemBus>();
		b->writeLong(VDP2_REG_BASE + TVSTAT, 0xFFFF000Fu);
		b->writeByte(VDP2_REG_BASE + HCNT + 1, 0xFF);
		b->writeByte(VDP2_REG_BASE + VCNT, 0xFF);
		b->writeWord(VDP2_REG_BASE + BGON, BGON_A);
		report("read_only_long_and_byte_writes_leave_same_bank", a->vdp2Regs == b->vdp2Regs, "the banks differ");
	}
	// Control: a writable register written differently changes the bank
	{
		auto a = written(0, BGON_A);
		auto b = written(0, BGON_B);
		report("control_writable_register_changes_bank", a->vdp2Regs != b->vdp2Regs, "the banks are the same");
	}
	// VRAMSZ, VRSIZE's writable bit, keeps its write; VER reads 0
	{
		auto bus = std::make_unique<saturn::SystemBus>();
		bus->writeWord(VDP2_REG_BASE + VRSIZE, static_cast<uint16_t>(VRAMSZ | VER));
		const uint32_t v = bus->readWord(VDP2_REG_BASE + VRSIZE);
		report("vrsize_vramsz_kept_ver_read_only", v == VRAMSZ, "read " + hex(v) + ", expected " + hex(VRAMSZ));
	}
	// Reads of any size answer with the status: a word, the byte with VBLANK and ODD, and a long word over TVSTAT and
	// VRSIZE
	{
		auto bus = std::make_unique<saturn::SystemBus>();
		bus->writeWord(VDP2_REG_BASE + TVMD, 0);   // the display off: VBLANK reads 1
		bus->writeWord(VDP2_REG_BASE + TVSTAT, PATTERN);
		bus->writeWord(VDP2_REG_BASE + VRSIZE, VRAMSZ);
		const uint32_t w = bus->readWord(VDP2_REG_BASE + TVSTAT);
		report("tvstat_word_read_is_status", w == TVSTAT_AT_REST, "read " + hex(w) + ", expected " + hex(TVSTAT_AT_REST));
		const uint32_t lo = bus->readByte(VDP2_REG_BASE + TVSTAT + 1);
		report("tvstat_byte_read_is_status", lo == (TVSTAT_AT_REST & 0xFF), "read " + hex(lo) + ", expected " + hex(TVSTAT_AT_REST & 0xFF));
		const uint32_t hi = bus->readByte(VDP2_REG_BASE + TVSTAT);
		report("tvstat_high_byte_read_is_status", hi == (TVSTAT_AT_REST >> 8), "read " + hex(hi) + ", expected " + hex(TVSTAT_AT_REST >> 8));
		const uint32_t l = bus->readLong(VDP2_REG_BASE + TVSTAT);
		const uint32_t want = (static_cast<uint32_t>(TVSTAT_AT_REST) << 16) | VRAMSZ;
		report("tvstat_vrsize_long_read_is_status", l == want, "read " + hex(l) + ", expected " + hex(want));
	}
	// HCNT and VCNT give the latched counters (0 at rest, nothing latched), not a write, at any size
	{
		auto bus = std::make_unique<saturn::SystemBus>();
		bus->writeWord(VDP2_REG_BASE + HCNT, PATTERN);
		bus->writeWord(VDP2_REG_BASE + VCNT, PATTERN);
		const uint32_t l = bus->readLong(VDP2_REG_BASE + HCNT);
		report("hcnt_vcnt_long_read_is_latch", l == 0, "read " + hex(l) + ", expected 0");
		const uint32_t b = bus->readByte(VDP2_REG_BASE + VCNT + 1);
		report("vcnt_byte_read_is_latch", b == 0, "read " + hex(b) + ", expected 0");
	}

	printf(g_fail ? "vdp2_read_only_regs: FAIL\n" : "vdp2_read_only_regs: all passed\n");
	return g_fail ? 1 : 0;
}
