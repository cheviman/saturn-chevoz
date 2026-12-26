/**
 *    Name:         irq_cost.cpp
 *    Description:  What accepting an interrupt or the NMI costs (#310): the SH7604 hardware manual's table 5.8
 *                  (section 5.5, p. 100), the interrupt response's total with m1 = m2 = m3 = 1, the SR's save, the
 *                  PC's and the vector's read at a state each: 7 + 3 = 10 states for the NMI and an on-chip module,
 *                  10 + 3 = 13 for the IRL pins. What the bus holds those three accesses for is charged apart.
 *                  Each case steps a NOP of the handler with the acceptance in front of it; the NOP's own state
 *                  (table 2.12) is taken off. The bus waits are the test's own figures, to show they come on top:
 *                  5 cycles a longword write and 7 a longword read, so 5 + 5 + 7 = 17 more.
 *                  Control: before #310 each acceptance cost 0 states, and the counters' exceptions 0.
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */
#include "bus.h"
#include "sh2/sh2.h"
#include "sh2/sh2_counters.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace
{
	// 1 MB of flat RAM, mirrored over the whole space, as irq_level.cpp's.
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

	constexpr uint16_t OP_NOP = 0x0009;
	constexpr uint32_t PROGRAM = 0x1000, HANDLER = 0x2000, STACK_TOP = 0x8000;
	constexpr uint8_t VECTOR = 0x50;
	constexpr int LEVEL = 10, NMI_VECTOR = 11;
	// The FRT's input capture, an on-chip request: IPRB's FRT field, VCRC's ICI vector, TIER's ICIE (ch. 5 and 11).
	constexpr uint32_t IPRB = 0xFFFFFE60, VCRC = 0xFFFFFE66, TIER = 0xFFFFFE10;
	constexpr uint8_t TIER_ICIE = 0x80, TIER_ONE = 0x01;
	constexpr int WRITE_HUNDREDTHS = 500, READ_HUNDREDTHS = 700;
	constexpr int64_t BUS_EXTRA = 17;   // two longword writes and a longword read of those figures

	enum class Kind { NMI, MODULE, IRL };

	int failures = 0;

	void check(bool ok, const std::string& what)
	{
		std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
		if(!ok) failures++;
	}

	struct Cost { int64_t states, counted; uint32_t pc; };

	Cost accept(Kind kind, const saturn::BusWaits* waits)
	{
		static FlatBus bus;
		bus.ram.fill(0);
		bus.waits = waits;
		saturn::Sh2 cpu(bus, "master");
		cpu.reset();
		bus.writeWord(PROGRAM, OP_NOP);
		bus.writeWord(HANDLER, OP_NOP);
		bus.writeLong((kind == Kind::NMI ? NMI_VECTOR : VECTOR) * 4, HANDLER);
		cpu.vbr = 0;
		cpu.sr = 0;
		cpu.r[15] = STACK_TOP;
		cpu.pc = PROGRAM;
		if(kind == Kind::NMI) cpu.requestNmi();
		else if(kind == Kind::IRL) cpu.requestInterrupt(LEVEL, VECTOR);
		else
		{
			cpu.writeWord(IPRB, LEVEL << 8);
			cpu.writeWord(VCRC, VECTOR << 8);
			cpu.writeByte(TIER, TIER_ICIE | TIER_ONE);
			cpu.inputCapture();
		}
		saturn::Sh2Counters counters;
		saturn::Sh2::counters[0] = &counters;
		const int64_t before = cpu.cycles;
		cpu.step();
		saturn::Sh2::counters[0] = nullptr;
		return { cpu.cycles - before - 1, static_cast<int64_t>(counters.exceptions), static_cast<uint32_t>(cpu.pc) };
	}
}

int main()
{
	std::vector<saturn::BusWaits> table(0x800);
	for(auto& e : table)
	{
		e = saturn::BusWaits{};
		e.write[2] = WRITE_HUNDREDTHS;
		e.read[2] = READ_HUNDREDTHS;
	}

	const struct { Kind kind; const char* name; int64_t states; } CASES[] = {
		{ Kind::NMI, "the NMI", 10 }, { Kind::MODULE, "an on-chip module's interrupt", 10 }, { Kind::IRL, "an IRL interrupt", 13 },
	};
	for(const auto& c : CASES)
	{
		const std::string name = c.name;
		const Cost bare = accept(c.kind, nullptr);
		const Cost held = accept(c.kind, table.data());
		check(bare.pc == HANDLER + 2, "control: " + name + " was accepted and the handler's NOP ran");
		check(bare.states == c.states, name + " costs " + std::to_string(bare.states) + " states, table 5.8's " +
			std::to_string(c.states));
		check(bare.counted == c.states, name + ": the counters' exceptions " + std::to_string(bare.counted));
		check(held.states == c.states + BUS_EXTRA, name + " with the bus holding its accesses costs " +
			std::to_string(held.states) + ", " + std::to_string(c.states + BUS_EXTRA));
	}
	std::printf(failures ? "FAILED: %d\n" : "all passed\n", failures);
	return failures ? 1 : 0;
}
