/**
 *    Name:         refresh.cpp
 *    Description:  The SH-2 bus state controller's refresh timer (#229): RTCNT counts at the clock RTCSR's
 *                  CKS2-CKS0 pick, CMF is set when it matches RTCOR and RTCNT goes back to 0, CMI is requested
 *                  while CMF and CMIE are 1, and a 32-bit write is performed only with H'A55A in its upper half.
 *                  The expected values are worked out here from the SH7604 hardware manual (7.1.4 p. 133, table
 *                  7.2 p. 134, 7.2.5-7.2.7 pp. 146-148, 7.5.7 p. 174), not read from the emulator. The first
 *                  draft was the local worker's, reviewed.
 *    Version:      0.1.0
 *    Created:      28-11-2026
 *    Modified:     28-11-2026
 *    Author:       Sebastian Toyos
 */
#include "bus.h"
#include "sh2/sh2.h"

#include <array>
#include <cstdio>
#include <cstdint>
#include <string>

namespace
{

// 1 MB of flat RAM, mirrored over the whole space, as the oracle's fakeBus.
class FlatBus : public saturn::Bus
{
public:
	std::array<uint8_t, 0x100000> ram{};

	uint8_t readByte(uint32_t a) override
	{
		return ram[a & 0xFFFFF];
	}
	uint16_t readWord(uint32_t a) override
	{
		return static_cast<uint16_t>((ram[a & 0xFFFFF] << 8) | ram[(a + 1) & 0xFFFFF]);
	}
	uint32_t readLong(uint32_t a) override
	{
		return (static_cast<uint32_t>(ram[a & 0xFFFFF]) << 24) | (ram[(a + 1) & 0xFFFFF] << 16) |
			(ram[(a + 2) & 0xFFFFF] << 8) | ram[(a + 3) & 0xFFFFF];
	}
	void writeByte(uint32_t a, uint8_t v) override
	{
		ram[a & 0xFFFFF] = v;
	}
	void writeWord(uint32_t a, uint16_t v) override
	{
		ram[a & 0xFFFFF] = static_cast<uint8_t>(v >> 8);
		ram[(a + 1) & 0xFFFFF] = static_cast<uint8_t>(v);
	}
	void writeLong(uint32_t a, uint32_t v) override
	{
		ram[a & 0xFFFFF] = static_cast<uint8_t>(v >> 24);
		ram[(a + 1) & 0xFFFFF] = static_cast<uint8_t>(v >> 16);
		ram[(a + 2) & 0xFFFFF] = static_cast<uint8_t>(v >> 8);
		ram[(a + 3) & 0xFFFFF] = static_cast<uint8_t>(v);
	}
};

// RTCSR, RTCNT and RTCOR addresses (table 7.2, p. 134; longword addresses, a word read adds 2).
constexpr uint32_t RTCSR = 0xFFFFFFF0;
constexpr uint32_t RTCNT = 0xFFFFFFF4;
constexpr uint32_t RTCOR = 0xFFFFFFF8;

// The key for BSC writes (7.1.4, p. 133).
constexpr uint32_t BSC_KEY = 0xA55A0000u;

// RTCSR bits (7.2.5).
constexpr uint32_t RTCSR_CMF = 0x80;
constexpr uint32_t RTCSR_CMIE = 0x40;
constexpr uint32_t RTCSR_CKS_SHIFT = 3;

// CKS value for CLK/4 (CKS2-CKS0 = 001).
constexpr uint32_t CKS_CLK4 = 1;

// Clock dividers for CKS 0-7 (7.2.5, p. 147): 000 count-up disabled, then CLK/4, /16, /64, /256, /1024,
// /2048 and /4096.
constexpr uint32_t CLOCK_DIVIDER[8] = { 0, 4, 16, 64, 256, 1024, 2048, 4096 };

// TCR and CKS for external clock (the FRT stopped, so its events don't cap runDry; the FRT's section 11.2).
constexpr uint32_t TCR = 0xFFFFFE16;
constexpr uint8_t TCR_CKS_EXT = 0x03;

// Interrupt controller (5.3.1 and 5.3.3): IPRA bits 7-4 are the WDT's and the BSC's level, VCRWDT bits 14-8
// the WDT's vector WITV, bits 6-0 the BSC's BCMV. The level is below the IMASK of 15 reset leaves: not served.
constexpr uint32_t IPRA = 0xFFFFFEE2;
constexpr uint32_t VCRWDT = 0xFFFFFEE4;
constexpr int32_t IRQ_LEVEL = 12;
constexpr int32_t WDT_VECTOR = 0x56;
constexpr int32_t CMI_VECTOR = 0x57;

// SH-2 NOP (0x0009) and a dry run far longer than any cap.
constexpr uint16_t OP_NOP = 0x0009;
constexpr int32_t DRY_MAX = 1000000;

void bscWrite(saturn::Sh2& cpu, uint32_t reg, uint32_t v)
{
	cpu.writeLong(reg, BSC_KEY | (v & 0xFFFF));
}

uint32_t bscRead(saturn::Sh2& cpu, uint32_t reg)
{
	return cpu.readLong(reg);
}

uint32_t rtcsr(uint32_t cks, bool cmie)
{
	return (cks << RTCSR_CKS_SHIFT) | (cmie ? RTCSR_CMIE : 0);
}

void setup(saturn::Sh2& cpu)
{
	cpu.reset();
	cpu.cycles = 0;
	cpu.writeByte(TCR, TCR_CKS_EXT);
	cpu.writeWord(IPRA, IRQ_LEVEL << 4);
	cpu.writeWord(VCRWDT, (WDT_VECTOR << 8) | CMI_VECTOR);
}

uint32_t untilTick(uint32_t period, uint32_t ticks)
{
	return period + (ticks - 1) * period - 1;
}

// Has the CPU an interrupt pending with that level and vector?
bool pending(const saturn::Sh2& cpu, int32_t level, int32_t vector)
{
	for(const auto& q : cpu.irqPending)
		if(q.level == level && q.vector == vector)
			return true;
	return false;
}

// NOPs where reset leaves the PC (the vector at 0 of a zeroed bus): step() runs one. Filled after setup()'s
// reset, which reads that vector.
void fillNops(FlatBus& bus)
{
	for(uint32_t a = 0; a < 0x100; a += 2)
	{
		bus.ram[a] = static_cast<uint8_t>(OP_NOP >> 8);
		bus.ram[a + 1] = static_cast<uint8_t>(OP_NOP);
	}
}

// One bus for every case, static as sci.cpp's (1 MB does not fit on the stack), zeroed for each.
FlatBus& freshBus()
{
	static FlatBus bus;
	bus.ram.fill(0);
	return bus;
}

int g_fail = 0;

void ok(const char* name)
{
	std::printf("ok %s\n", name);
}

void fail(const char* name, const std::string& why)
{
	std::printf("FAIL %s: %s\n", name, why.c_str());
	g_fail++;
}

void check(bool cond, const char* name, const std::string& why)
{
	if(cond)
		ok(name);
	else
		fail(name, why);
}

}

int main()
{
	// 1. reset values
	{
		FlatBus& bus = freshBus();
		saturn::Sh2 cpu(bus, "master");
		setup(cpu);
		fillNops(bus);

		check(bscRead(cpu, RTCSR) == 0, "reset values: RTCSR", "rtcsr=" + std::to_string(bscRead(cpu, RTCSR)));
		check(bscRead(cpu, RTCNT) == 0, "reset values: RTCNT", "rtcnt=" + std::to_string(bscRead(cpu, RTCNT)));
		check(bscRead(cpu, RTCOR) == 0, "reset values: RTCOR", "rtcor=" + std::to_string(bscRead(cpu, RTCOR)));
	}

	// 2. write key
	{
		FlatBus& bus = freshBus();
		saturn::Sh2 cpu(bus, "master");
		setup(cpu);
		fillNops(bus);

		cpu.writeLong(RTCOR, 0x00000036);
		check(bscRead(cpu, RTCOR) == 0, "write key: long without key", "rtcor=" + std::to_string(bscRead(cpu, RTCOR)));

		cpu.writeWord(RTCOR + 2, 0x0036);
		check(bscRead(cpu, RTCOR) == 0, "write key: word access", "rtcor=" + std::to_string(bscRead(cpu, RTCOR)));

		bscWrite(cpu, RTCOR, 0x1236);
		check(bscRead(cpu, RTCOR) == 0x36, "write key: bscWrite high bits", "rtcor=" + std::to_string(bscRead(cpu, RTCOR)));
		check(cpu.readWord(RTCOR + 2) == 0x36, "write key: word read", "word=" + std::to_string(cpu.readWord(RTCOR + 2)));
	}

	// 3. count-up disabled
	{
		FlatBus& bus = freshBus();
		saturn::Sh2 cpu(bus, "master");
		setup(cpu);
		fillNops(bus);

		bscWrite(cpu, RTCOR, 4);
		bscWrite(cpu, RTCNT, 0);
		bscWrite(cpu, RTCSR, rtcsr(0, false));

		int32_t k = cpu.runDry(DRY_MAX);
		check(k == DRY_MAX, "count-up disabled: cycles", "k=" + std::to_string(k));
		check(bscRead(cpu, RTCNT) == 0, "count-up disabled: RTCNT", "rtcnt=" + std::to_string(bscRead(cpu, RTCNT)));
		check(bscRead(cpu, RTCSR) == 0, "count-up disabled: RTCSR", "rtcsr=" + std::to_string(bscRead(cpu, RTCSR)));
	}

	// 4. CLK/4 to the match
	{
		FlatBus& bus = freshBus();
		saturn::Sh2 cpu(bus, "master");
		setup(cpu);
		fillNops(bus);

		bscWrite(cpu, RTCOR, 0x36);
		bscWrite(cpu, RTCNT, 0);
		bscWrite(cpu, RTCSR, rtcsr(CKS_CLK4, false));

		int32_t k = cpu.runDry(DRY_MAX);
		uint32_t expected = untilTick(4, 0x36);
		check(k == static_cast<int32_t>(expected), "CLK/4 to the match: cycles",
			"k=" + std::to_string(k) + " expected " + std::to_string(expected));
		check(bscRead(cpu, RTCNT) == 0x35, "CLK/4 to the match: RTCNT",
			"rtcnt=" + std::to_string(bscRead(cpu, RTCNT)) + " expected 53");
		check(bscRead(cpu, RTCSR) == 0x08, "CLK/4 to the match: RTCSR",
			"rtcsr=" + std::to_string(bscRead(cpu, RTCSR)) + " expected 8");

		int64_t c0 = cpu.cycles;
		cpu.step();
		check(bscRead(cpu, RTCSR) == 0x88, "CLK/4 to the match: CMF set",
			"rtcsr=" + std::to_string(bscRead(cpu, RTCSR)) + " expected 136");
		uint32_t expectedRtcnt = ((cpu.cycles - c0 - 1) / 4) % 0x36;
		check(bscRead(cpu, RTCNT) == expectedRtcnt, "CLK/4 to the match: RTCNT after step",
			"rtcnt=" + std::to_string(bscRead(cpu, RTCNT)) + " expected " + std::to_string(expectedRtcnt));
		check(cpu.irqPending.empty(), "CLK/4 to the match: no pending",
			"pending=" + std::to_string(cpu.irqPending.size()));

		// 5. CMF set, CMIE off: no cap
		int32_t k2 = cpu.runDry(DRY_MAX);
		check(k2 == DRY_MAX, "CMF set, CMIE off: no cap (cycles)",
			"k=" + std::to_string(k2) + " expected " + std::to_string(DRY_MAX));

		uint64_t T = cpu.cycles;
		uint32_t ticks = static_cast<uint32_t>(T / 4);
		uint32_t expectedRtcnt2 = (ticks - 0x36) % 0x36;
		check(bscRead(cpu, RTCNT) == expectedRtcnt2, "CMF set, CMIE off: no cap (RTCNT)",
			"rtcnt=" + std::to_string(bscRead(cpu, RTCNT)) + " expected " + std::to_string(expectedRtcnt2));
		check(bscRead(cpu, RTCSR) == 0x88, "CMF set, CMIE off: no cap (RTCSR)",
			"rtcsr=" + std::to_string(bscRead(cpu, RTCSR)) + " expected 136");
	}

	// 6. CMF clear needs a read
	{
		FlatBus& bus = freshBus();
		saturn::Sh2 cpu(bus, "master");
		setup(cpu);
		fillNops(bus);

		bscWrite(cpu, RTCOR, 1);
		bscWrite(cpu, RTCNT, 0);
		bscWrite(cpu, RTCSR, rtcsr(CKS_CLK4, false));

		cpu.runDry(DRY_MAX);
		cpu.step();

		// (a) a 0 without a read leaves CMF
		bscWrite(cpu, RTCSR, rtcsr(CKS_CLK4, false));
		check((bscRead(cpu, RTCSR) & RTCSR_CMF) != 0, "CMF clear needs a read: a 0 without a read leaves CMF",
			"rtcsr=" + std::to_string(bscRead(cpu, RTCSR)));

		// (b) a 0 after a read clears CMF
		bscWrite(cpu, RTCSR, rtcsr(CKS_CLK4, false));
		check(bscRead(cpu, RTCSR) == 0x08, "CMF clear needs a read: a 0 after a read clears CMF",
			"rtcsr=" + std::to_string(bscRead(cpu, RTCSR)) + " expected 8");

		// (c) a 1 doesn't set CMF
		bscWrite(cpu, RTCSR, rtcsr(CKS_CLK4, false) | RTCSR_CMF);
		check(bscRead(cpu, RTCSR) == 0x08, "CMF clear needs a read: a 1 doesn't set CMF",
			"rtcsr=" + std::to_string(bscRead(cpu, RTCSR)) + " expected 8");
	}

	// 7. CMI requested and withdrawn
	{
		FlatBus& bus = freshBus();
		saturn::Sh2 cpu(bus, "master");
		setup(cpu);
		fillNops(bus);

		bscWrite(cpu, RTCOR, 4);
		bscWrite(cpu, RTCNT, 0);
		bscWrite(cpu, RTCSR, rtcsr(CKS_CLK4, true));

		int32_t k = cpu.runDry(DRY_MAX);
		uint32_t expected = untilTick(4, 4);
		check(k == static_cast<int32_t>(expected), "CMI requested and withdrawn: cycles",
			"k=" + std::to_string(k) + " expected " + std::to_string(expected));
		check(!pending(cpu, IRQ_LEVEL, CMI_VECTOR), "CMI requested and withdrawn: no pending before step",
			"pending=" + std::to_string(cpu.irqPending.size()));

		cpu.step();
		check(pending(cpu, IRQ_LEVEL, CMI_VECTOR), "CMI requested and withdrawn: pending after step",
			"pending=" + std::to_string(cpu.irqPending.size()));

		bscRead(cpu, RTCSR);
		bscWrite(cpu, RTCSR, rtcsr(CKS_CLK4, true));
		check(bscRead(cpu, RTCSR) == 0x48, "CMI requested and withdrawn: RTCSR after clear",
			"rtcsr=" + std::to_string(bscRead(cpu, RTCSR)) + " expected 72");
		check(!pending(cpu, IRQ_LEVEL, CMI_VECTOR), "CMI requested and withdrawn: clear withdraws request",
			"pending=" + std::to_string(cpu.irqPending.size()));
	}

	// 8. CMIE set while CMF is 1
	{
		FlatBus& bus = freshBus();
		saturn::Sh2 cpu(bus, "master");
		setup(cpu);
		fillNops(bus);

		bscWrite(cpu, RTCOR, 4);
		bscWrite(cpu, RTCNT, 0);
		bscWrite(cpu, RTCSR, rtcsr(CKS_CLK4, false));

		cpu.runDry(DRY_MAX);
		cpu.step();

		check((bscRead(cpu, RTCSR) & RTCSR_CMF) != 0, "CMIE set while CMF is 1: CMF set",
			"rtcsr=" + std::to_string(bscRead(cpu, RTCSR)));
		check(!pending(cpu, IRQ_LEVEL, CMI_VECTOR), "CMIE set while CMF is 1: no pending before CMIE",
			"pending=" + std::to_string(cpu.irqPending.size()));

		bscWrite(cpu, RTCSR, rtcsr(CKS_CLK4, true) | RTCSR_CMF);
		check(pending(cpu, IRQ_LEVEL, CMI_VECTOR), "CMIE set while CMF is 1: pending after CMIE",
			"pending=" + std::to_string(cpu.irqPending.size()));
		check(bscRead(cpu, RTCSR) == 0xC8, "CMIE set while CMF is 1: RTCSR",
			"rtcsr=" + std::to_string(bscRead(cpu, RTCSR)) + " expected 200");
	}

	// 9. RTCOR 0: a whole turn
	{
		FlatBus& bus = freshBus();
		saturn::Sh2 cpu(bus, "master");
		setup(cpu);
		fillNops(bus);

		bscWrite(cpu, RTCOR, 0);
		bscWrite(cpu, RTCNT, 0);
		bscWrite(cpu, RTCSR, rtcsr(CKS_CLK4, false));

		int32_t k = cpu.runDry(DRY_MAX);
		uint32_t expected = untilTick(4, 0x100);
		check(k == static_cast<int32_t>(expected), "RTCOR 0: a whole turn (cycles)",
			"k=" + std::to_string(k) + " expected " + std::to_string(expected));
		check(bscRead(cpu, RTCNT) == 0xFF, "RTCOR 0: a whole turn (RTCNT)",
			"rtcnt=" + std::to_string(bscRead(cpu, RTCNT)) + " expected 255");
	}

	// 10. RTCNT above RTCOR wraps first
	{
		FlatBus& bus = freshBus();
		saturn::Sh2 cpu(bus, "master");
		setup(cpu);
		fillNops(bus);

		bscWrite(cpu, RTCOR, 0x36);
		bscWrite(cpu, RTCNT, 0x80);
		bscWrite(cpu, RTCSR, rtcsr(CKS_CLK4, false));

		int32_t k = cpu.runDry(DRY_MAX);
		uint32_t ticks = 0x100 - 0x80 + 0x36;
		uint32_t expected = untilTick(4, ticks);
		check(k == static_cast<int32_t>(expected), "RTCNT above RTCOR wraps first: cycles",
			"k=" + std::to_string(k) + " expected " + std::to_string(expected));
		check(bscRead(cpu, RTCNT) == 0x35, "RTCNT above RTCOR wraps first: RTCNT",
			"rtcnt=" + std::to_string(bscRead(cpu, RTCNT)) + " expected 53");
	}

	// 11. each clock
	for(uint32_t cks = 1; cks < 8; cks++)
	{
		FlatBus& bus = freshBus();
		saturn::Sh2 cpu(bus, "master");
		setup(cpu);
		fillNops(bus);

		bscWrite(cpu, RTCOR, 2);
		bscWrite(cpu, RTCNT, 0);
		bscWrite(cpu, RTCSR, rtcsr(cks, false));

		int32_t k = cpu.runDry(DRY_MAX);
		uint32_t expected = untilTick(CLOCK_DIVIDER[cks], 2);
		std::string name = "each clock: CKS " + std::to_string(cks);
		check(k == static_cast<int32_t>(expected), name.c_str(),
			"k=" + std::to_string(k) + " expected " + std::to_string(expected));
	}

	// 12. reset clears the timer
	{
		FlatBus& bus = freshBus();
		saturn::Sh2 cpu(bus, "master");
		setup(cpu);
		fillNops(bus);

		bscWrite(cpu, RTCOR, 0x36);
		bscWrite(cpu, RTCNT, 0);
		bscWrite(cpu, RTCSR, rtcsr(CKS_CLK4, false));

		cpu.runDry(DRY_MAX);
		cpu.step();

		cpu.reset();
		check(bscRead(cpu, RTCSR) == 0, "reset clears the timer: RTCSR",
			"rtcsr=" + std::to_string(bscRead(cpu, RTCSR)));
		check(bscRead(cpu, RTCNT) == 0, "reset clears the timer: RTCNT",
			"rtcnt=" + std::to_string(bscRead(cpu, RTCNT)));
		check(bscRead(cpu, RTCOR) == 0, "reset clears the timer: RTCOR",
			"rtcor=" + std::to_string(bscRead(cpu, RTCOR)));
	}

	if(g_fail)
		std::printf("%d failed\n", g_fail);
	else
		std::printf("all passed\n");

	return g_fail ? 1 : 0;
}