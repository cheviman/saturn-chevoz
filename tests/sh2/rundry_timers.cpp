/**
 *    Name:         rundry_timers.cpp
 *    Description:  Sh2::runDry's caps at the FRT and WDT events (#37): a dry jump stops one cycle
 *                  before the FRC reaches OCRA, OCRB or 0, and before WTCNT overflows; when the counter
 *                  already sits on an event, that event is a whole turn away (65536 FRT ticks, 256 WDT
 *                  ticks), as htmlsaturn's sh2.js computes it, and the next step() makes the match and
 *                  requests its interrupt. The expected cycles are worked out here from the tick periods,
 *                  not read from the emulator. The first draft was the local worker's, reviewed.
 *                  #84: a CPU asleep, run as headless.cpp's stepsBlock runs it over three FRC turns, ends with
 *                  `cycles` equal to the time run and the FRC that time gives (before #84 one cycle short at
 *                  each step a dry jump stopped on); an idle CPU, which already charged its step, is the control.
 *                  #374: ticks owed by a shortened prescaler are made before a dry run goes by a match.
 *    Version:      0.4.0
 *    Created:      22-11-2026
 *    Modified:     01-01-2027 (0.4.0, #392; 0.3.0, #374), 28-11-2026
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

// FRT registers, SH7604 hardware manual section 11.2.
constexpr uint32_t TIER = 0xFFFFFE10;
constexpr uint32_t FTCSR = 0xFFFFFE11;
constexpr uint32_t FRC_H = 0xFFFFFE12;
constexpr uint32_t FRC_L = 0xFFFFFE13;
constexpr uint32_t OCR_H = 0xFFFFFE14;
constexpr uint32_t OCR_L = 0xFFFFFE15;
constexpr uint32_t TCR = 0xFFFFFE16;
constexpr uint32_t TOCR = 0xFFFFFE17;

// Interrupt controller (section 5.3): IPRB bits 11-8 are the FRT's level, VCRC bits 6-0 its output
// compare vector (FOCV); IPRA bits 7-4 are the WDT's level, VCRWDT bits 14-8 its interval vector (WITV).
constexpr uint32_t IPRB = 0xFFFFFE60;
constexpr uint32_t VCRC = 0xFFFFFE66;
constexpr uint32_t IPRA = 0xFFFFFEE2;
constexpr uint32_t VCRWDT = 0xFFFFFEE4;
constexpr int32_t IRQ_LEVEL = 12;     // below the IMASK of 15 that reset leaves, so step() does not serve it
constexpr int32_t FRT_VECTOR = 0x55;
constexpr int32_t WDT_VECTOR = 0x56;

// TIER bit 3 (OCIAE) enables output compare A's interrupt; bit 0 is reserved and reads 1.
constexpr uint8_t TIER_OCIAE = 0x08;
constexpr uint8_t TIER_RESERVED = 0x01;
// FTCSR bits 3-1: OCFA, OCFB, OVF.
constexpr uint8_t FTCSR_FLAGS = 0x0E;

// SH-2 NOP (0x0009): what step() executes once runDry has stopped.
constexpr uint16_t OP_NOP = 0x0009;

// WDT registers, SH7604 hardware manual section 12.2.
// WTCSR_W is the write address (word only): high byte 0xA5 writes WTCSR, 0x5A writes WTCNT.
constexpr uint32_t WTCSR_W = 0xFFFFFE80;
// WTCNT_R is the read address for WTCNT.
constexpr uint32_t WTCNT_R = 0xFFFFFE81;
// WTCSR_R is the read address for WTCSR.
constexpr uint32_t WTCSR_R = 0xFFFFFE80;

// TOCR_OCRS picks OCRB as the compare value.
constexpr uint8_t TOCR_OCRS = 0x10;

// TCR_CKS_EXT: external clock source. FTCI is not wired on the Saturn, so the FRT stops.
constexpr uint8_t TCR_CKS_EXT = 0x03;

// TCR_CKS_128: internal clock, f/128.
constexpr uint8_t TCR_CKS_128 = 0x02;
// FTCSR bit 3: OCFA.
constexpr uint8_t FTCSR_OCFA = 0x08;

// WTCSR_TME: timer enable, the WDT counts.
constexpr uint16_t WTCSR_TME = 0x20;
// WTCSR_OVF: WDT overflow flag.
constexpr uint16_t WTCSR_OVF = 0x80;

// FRT tick period: TCR CKS=0 (internal clock), f/8.
constexpr uint32_t FRT_PERIOD = 8;
// WTCSR_WT: watchdog mode (WT/IT at 1).
constexpr uint16_t WTCSR_WT = 0x40;
// WTCSR at reset: the reserved bits 4-3 read 1 (12.2.2).
constexpr uint8_t WTCSR_RESET = 0x18;
// RSTCSR_R is the read address for RSTCSR; its bit 7 is WOVF, the overflow in watchdog mode.
constexpr uint32_t RSTCSR_R = 0xFFFFFE83;
constexpr uint8_t RSTCSR_WOVF = 0x80;
// WDT tick period: WTCSR CKS=0, /2.
constexpr uint32_t WDT_PERIOD = 2;

// A dry run far longer than any cap, so the cap itself determines the stop.
constexpr int32_t DRY_MAX = 1000000;

// Three FRC turns and a few cycles, so the run stops on several OCRA, OCRB and overflow events.
constexpr int64_t SLEEP_RUN = 3 * 0x10000 * FRT_PERIOD + 5;

// From a tick boundary (remainder 0) the Nth tick lands at N*period cycles; runDry stops one cycle
// before it, so step() does the tick.
uint32_t untilTick(uint32_t period, uint32_t ticks)
{
	return period + (ticks - 1) * period - 1;
}

void setFrc(saturn::Sh2& cpu, uint16_t v)
{
	cpu.writeByte(FRC_H, static_cast<uint8_t>(v >> 8));
	cpu.writeByte(FRC_L, static_cast<uint8_t>(v));
}

void setOcr(saturn::Sh2& cpu, bool b, uint16_t v)
{
	cpu.writeByte(TOCR, b ? TOCR_OCRS : 0);
	cpu.writeByte(OCR_H, static_cast<uint8_t>(v >> 8));
	cpu.writeByte(OCR_L, static_cast<uint8_t>(v));
}

uint16_t frc(saturn::Sh2& cpu)
{
	return static_cast<uint16_t>((cpu.readByte(FRC_H) << 8) | cpu.readByte(FRC_L));
}

// Has the CPU an interrupt pending with that level and vector?
bool pending(const saturn::Sh2& cpu, int32_t level, int32_t vector)
{
	for(const auto& q : cpu.irqPending)
		if(q.level == level && q.vector == vector)
			return true;
	return false;
}

// NOPs where reset leaves the PC (the vector at 0 of a zeroed bus): step() runs one.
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

// headless.cpp's stepsBlock loop for one CPU: dry jumps while it is idle or asleep, a step() on each event they
// stop on, and the time a step took that left `cycles` where it was counted as 1. Returns the steps taken.
uint32_t runLikeStepsBlock(saturn::Sh2& cpu, int64_t target, int64_t& spent)
{
	spent = 0;
	uint32_t steps = 0;
	while(spent < target)
	{
		if(cpu.idle || cpu.sleeping)
		{
			int32_t jump = cpu.runDry(static_cast<int32_t>(target - spent));
			if(jump > 0)
			{
				spent += jump;
				continue;
			}
		}
		int64_t before = cpu.cycles;
		cpu.step();
		steps++;
		int64_t d = cpu.cycles - before;
		spent += d > 0 ? d : 1;
	}
	return steps;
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
	// 1. frt control: one tick to OCRA
	{
		FlatBus& bus = freshBus();
		saturn::Sh2 cpu(bus, "master");
		cpu.reset();
		cpu.cycles = 0;

		setOcr(cpu, false, 0x1000);
		setFrc(cpu, 0x0FFF);

		int32_t k = cpu.runDry(DRY_MAX);
		uint32_t expected = untilTick(FRT_PERIOD, 1);
		check(k == static_cast<int32_t>(expected), "frt control: one tick to OCRA (cycles)",
			"k=" + std::to_string(k) + " expected " + std::to_string(expected));
		check(frc(cpu) == 0x0FFF, "frt control: one tick to OCRA (FRC)",
			"frc=" + std::to_string(frc(cpu)) + " expected 4095");
	}

	// 2. frt FRC on OCRA: cap at OCRB
	{
		FlatBus& bus = freshBus();
		saturn::Sh2 cpu(bus, "master");
		cpu.reset();
		cpu.cycles = 0;

		setOcr(cpu, false, 0x1000);
		setOcr(cpu, true, 0xFFFF);
		setFrc(cpu, 0x1000);

		int32_t k = cpu.runDry(DRY_MAX);
		uint32_t expected = untilTick(FRT_PERIOD, 0xEFFF);
		check(k == static_cast<int32_t>(expected), "frt FRC on OCRA: cap at OCRB (cycles)",
			"k=" + std::to_string(k) + " expected " + std::to_string(expected));
		check(frc(cpu) == 0xFFFE, "frt FRC on OCRA: cap at OCRB (FRC)",
			"frc=" + std::to_string(frc(cpu)) + " expected 65534");
		check(cpu.cycles == k, "frt FRC on OCRA: cap at OCRB (cpu.cycles)",
			"cpu.cycles=" + std::to_string(cpu.cycles) + " expected " + std::to_string(k));
	}

	// 3. frt FRC on OCRA, OCRB and 0: a whole turn
	{
		FlatBus& bus = freshBus();
		saturn::Sh2 cpu(bus, "master");
		cpu.reset();
		cpu.cycles = 0;

		fillNops(bus);
		setOcr(cpu, false, 0);
		setOcr(cpu, true, 0);
		setFrc(cpu, 0);
		cpu.writeByte(TIER, TIER_OCIAE | TIER_RESERVED);
		cpu.writeWord(IPRB, IRQ_LEVEL << 8);
		cpu.writeWord(VCRC, FRT_VECTOR);

		int32_t k = cpu.runDry(DRY_MAX);
		uint32_t expected = untilTick(FRT_PERIOD, 0x10000);
		check(k == static_cast<int32_t>(expected), "frt FRC on OCRA, OCRB and 0: a whole turn (cycles)",
			"k=" + std::to_string(k) + " expected " + std::to_string(expected));
		check(frc(cpu) == 0xFFFF, "frt FRC on OCRA, OCRB and 0: a whole turn (FRC)",
			"frc=" + std::to_string(frc(cpu)) + " expected 65535");
		check((cpu.readByte(FTCSR) & FTCSR_FLAGS) == 0 && cpu.irqPending.empty(),
			"frt FRC on OCRA, OCRB and 0: nothing matched inside the jump",
			"ftcsr=" + std::to_string(cpu.readByte(FTCSR)) + " pending=" + std::to_string(cpu.irqPending.size()));

		// The 65536th tick is step()'s first cycle: FRC wraps to 0, where OCRA, OCRB and the overflow are.
		cpu.step();
		check(frc(cpu) == 0 && (cpu.readByte(FTCSR) & FTCSR_FLAGS) == FTCSR_FLAGS,
			"frt FRC on OCRA, OCRB and 0: the match one turn later (flags)",
			"frc=" + std::to_string(frc(cpu)) + " ftcsr=" + std::to_string(cpu.readByte(FTCSR)));
		check(pending(cpu, IRQ_LEVEL, FRT_VECTOR), "frt FRC on OCRA, OCRB and 0: the match one turn later (OCIA)",
			"pending=" + std::to_string(cpu.irqPending.size()));
	}

	// 4. wdt control: one tick to overflow
	{
		FlatBus& bus = freshBus();
		saturn::Sh2 cpu(bus, "master");
		cpu.reset();
		cpu.cycles = 0;
		cpu.writeByte(TCR, TCR_CKS_EXT);

		cpu.writeWord(WTCSR_W, 0x5A00 | 0xFF);
		cpu.writeWord(WTCSR_W, 0xA500 | WTCSR_TME);

		int32_t k = cpu.runDry(DRY_MAX);
		uint32_t expected = untilTick(WDT_PERIOD, 1);
		check(k == static_cast<int32_t>(expected), "wdt control: one tick to overflow (cycles)",
			"k=" + std::to_string(k) + " expected " + std::to_string(expected));
		check(cpu.readByte(WTCNT_R) == 0xFF, "wdt control: one tick to overflow (WTCNT)",
			"wtcnt=" + std::to_string(cpu.readByte(WTCNT_R)) + " expected 255");
	}

	// 5. wdt WTCNT at 0: a whole turn
	{
		FlatBus& bus = freshBus();
		saturn::Sh2 cpu(bus, "master");
		cpu.reset();
		cpu.cycles = 0;
		cpu.writeByte(TCR, TCR_CKS_EXT);

		fillNops(bus);
		cpu.writeWord(IPRA, IRQ_LEVEL << 4);
		cpu.writeWord(VCRWDT, WDT_VECTOR << 8);
		cpu.writeWord(WTCSR_W, 0x5A00 | 0x00);
		cpu.writeWord(WTCSR_W, 0xA500 | WTCSR_TME);

		int32_t k = cpu.runDry(DRY_MAX);
		uint32_t expected = untilTick(WDT_PERIOD, 0x100);
		check(k == static_cast<int32_t>(expected), "wdt WTCNT at 0: a whole turn (cycles)",
			"k=" + std::to_string(k) + " expected " + std::to_string(expected));
		check(cpu.readByte(WTCNT_R) == 0xFF, "wdt WTCNT at 0: a whole turn (WTCNT)",
			"wtcnt=" + std::to_string(cpu.readByte(WTCNT_R)) + " expected 255");
		check((cpu.readByte(WTCSR_R) & WTCSR_OVF) == 0, "wdt WTCNT at 0: a whole turn (OVF)",
			"ovf=" + std::to_string(cpu.readByte(WTCSR_R) & WTCSR_OVF) + " expected 0");

		// The 256th tick is step()'s first cycle: WTCNT overflows, OVF and the ITI (interval mode).
		cpu.step();
		check(cpu.readByte(WTCNT_R) == 0 && (cpu.readByte(WTCSR_R) & WTCSR_OVF) != 0,
			"wdt WTCNT at 0: the overflow one turn later (OVF)",
			"wtcnt=" + std::to_string(cpu.readByte(WTCNT_R)) + " wtcsr=" + std::to_string(cpu.readByte(WTCSR_R)));
		check(pending(cpu, IRQ_LEVEL, WDT_VECTOR), "wdt WTCNT at 0: the overflow one turn later (ITI)",
			"pending=" + std::to_string(cpu.irqPending.size()));
	}

	// 6. sleep: every cycle the FRT ran is on the counter (#84)
	{
		FlatBus& bus = freshBus();
		saturn::Sh2 cpu(bus, "master");
		cpu.reset();
		cpu.cycles = 0;

		setOcr(cpu, false, 0x8000);
		setOcr(cpu, true, 0x4000);
		setFrc(cpu, 0);
		cpu.sleeping = true;

		int64_t spent;
		uint32_t steps = runLikeStepsBlock(cpu, SLEEP_RUN, spent);
		check(steps >= 9, "sleep: the run stopped on the FRT events (steps)",
			"steps=" + std::to_string(steps) + " expected >= 9");
		check(cpu.cycles == spent, "sleep: the counter is the time run (cpu.cycles)",
			"cpu.cycles=" + std::to_string(cpu.cycles) + " expected " + std::to_string(spent) + " steps=" + std::to_string(steps));
		check(frc(cpu) == static_cast<uint16_t>(spent / FRT_PERIOD), "sleep: the FRT counted the same time (FRC)",
			"frc=" + std::to_string(frc(cpu)) + " expected " + std::to_string(spent / FRT_PERIOD));
		check(cpu.sleeping, "sleep: no interrupt woke it",
			"sleeping=" + std::to_string(cpu.sleeping));
	}

	// 7. idle control: the idle CPU already charged its step (#84)
	{
		FlatBus& bus = freshBus();
		saturn::Sh2 cpu(bus, "master");
		cpu.reset();
		cpu.cycles = 0;

		setOcr(cpu, false, 0x8000);
		setOcr(cpu, true, 0x4000);
		setFrc(cpu, 0);
		cpu.idle = true;

		int64_t spent;
		uint32_t steps = runLikeStepsBlock(cpu, SLEEP_RUN, spent);
		check(steps >= 9, "idle control: the run stopped on the FRT events (steps)",
			"steps=" + std::to_string(steps) + " expected >= 9");
		check(cpu.cycles == spent, "idle control: the counter is the time run (cpu.cycles)",
			"cpu.cycles=" + std::to_string(cpu.cycles) + " expected " + std::to_string(spent) + " steps=" + std::to_string(steps));
		check(frc(cpu) == static_cast<uint16_t>(spent / FRT_PERIOD), "idle control: the FRT counted the same time (FRC)",
			"frc=" + std::to_string(frc(cpu)) + " expected " + std::to_string(spent / FRT_PERIOD));
		check(cpu.idle, "idle control: no interrupt woke it",
			"idle=" + std::to_string(cpu.idle));
	}

	// 8. a shorter prescaler over a longer one's cycles (#374): 100 cycles of a /128 tick, then /8, are 12 ticks owed,
	// past OCRA's 10. The dry run after the write must not go by the match.
	{
		FlatBus& bus = freshBus();
		saturn::Sh2 cpu(bus, "master");
		cpu.reset();
		cpu.cycles = 0;

		fillNops(bus);
		cpu.writeByte(TCR, TCR_CKS_128);
		setOcr(cpu, false, 10);
		setFrc(cpu, 0);
		cpu.runDry(100);
		cpu.writeByte(TCR, 0);
		cpu.runDry(DRY_MAX / 1000);
		cpu.step();
		check((cpu.readByte(FTCSR) & FTCSR_OCFA) != 0, "prescaler shortened: the match of the ticks owed (OCFA)",
			"frc=" + std::to_string(frc(cpu)) + " ftcsr=" + std::to_string(cpu.readByte(FTCSR)));
	}

	// 9. watchdog mode with RSTE at 0, its value after reset (#392): the overflow resets WTCNT and WTCSR inside the WDT and
	// not the chip (12.4.5, p. 331). TME is 0 from there, so the count stays at 0.
	{
		FlatBus& bus = freshBus();
		saturn::Sh2 cpu(bus, "master");
		cpu.reset();
		cpu.cycles = 0;

		fillNops(bus);
		cpu.writeWord(WTCSR_W, 0x5A00 | 0xFF);
		cpu.writeWord(WTCSR_W, 0xA500 | WTCSR_WT | WTCSR_TME);
		for(uint32_t i = 0; i < 64 * WDT_PERIOD; i++) cpu.step();
		check((cpu.readByte(RSTCSR_R) & RSTCSR_WOVF) != 0, "watchdog, RSTE 0: the overflow (WOVF)",
			"rstcsr=" + std::to_string(cpu.readByte(RSTCSR_R)));
		check(cpu.readByte(WTCSR_R) == WTCSR_RESET, "watchdog, RSTE 0: WTCSR as after a reset",
			"wtcsr=" + std::to_string(cpu.readByte(WTCSR_R)) + " expected " + std::to_string(WTCSR_RESET));
		check(cpu.readByte(WTCNT_R) == 0, "watchdog, RSTE 0: the count stopped at 0 (WTCNT)",
			"wtcnt=" + std::to_string(cpu.readByte(WTCNT_R)) + " expected 0");
	}

	if(g_fail)
		std::printf("%d failed\n", g_fail);
	else
		std::printf("all passed\n");

	return g_fail ? 1 : 0;
}