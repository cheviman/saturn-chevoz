/**
 *    Name:         event_cycle.cpp
 *    Description:  The scheduler's events are dispatched at their own cycle (#150), through the whole machine: an SH-2
 *                  program, written here from the SH7604 manual's code tables, stands for the BIOS and sets an SCU DMA
 *                  level to start on an event factor (SCU User's Manual: DxMD's start factor, p. 163; DxEN, p. 45),
 *                  then spins. The hardware starts the transfer at the event (the start factors, p. 21 step 7), so
 *                  the transfer's first write starts on the event's cycle: V-Blank-IN (the field's first cycle),
 *                  V-Blank-OUT (the blank's last line's, where its interrupt and this factor rise, #297) and timer 0 (the H-Blank-IN of the line its compare
 *                  value names, p. 55). The transfer is longer than a field, so at the field's end it is still the
 *                  engine's front one and its start is read back from where it stands.
 *                  The control: dispatched after the slice (the clock's progress inside the segment not started
 *                  again at the event, runFrame before #150), each start lands a segment late and every case fails.
 *    Version:      0.1.1
 *    Created:      03-12-2026
 *    Modified:     18-12-2026 (0.1.1: #297, V-Blank-OUT's line)
 *    Author:       Sebastian Toyos
 */
#include "machine/machine.h"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace
{
	using namespace saturn::machine;

	// The boot ROM's size (512 KB) and where the program starts, past the vectors.
	constexpr size_t ROM_BYTES = 0x80000;
	constexpr uint32_t CODE_AT = 0x100;
	// Power-on reset: the SH-2 takes its PC from vector 0 and its SP from vector 1 (SH7604 manual, table 4.4).
	constexpr uint32_t RESET_SP = 0x06100000;

	// The SCU's registers through the cache-through area (SCU User's Manual, Figure 1.3, p. 4: 05FE0000H): level 0's
	// read address, write address, byte count, add values, enable and mode (pp. 41-46), timer 0's compare (p. 55) and
	// timer 1's mode, whose bit 0 enables both timers (Figure 1.16, p. 11).
	constexpr uint32_t SCU_REGS = 0x25FE0000;
	constexpr uint32_t D0R = SCU_REGS + 0x00, D0W = SCU_REGS + 0x04, D0C = SCU_REGS + 0x08;
	constexpr uint32_t D0AD = SCU_REGS + 0x0C, D0EN = SCU_REGS + 0x10, D0MD = SCU_REGS + 0x14;
	constexpr uint32_t T0C = SCU_REGS + 0x90, T1MD = SCU_REGS + 0x98;
	constexpr uint32_t D0C_1MB = 0;            // D0C 0: 1 Mbyte, level 0's largest (p. 42)
	constexpr uint32_t DXAD_READ_4 = 0x100;    // DxRA 1: the read address adds 4; DxWA 000B: the write address stays (Tables 3.2, 3.3, p. 43)
	constexpr uint32_t DXEN_EN = 0x100;        // DxEN bit 8, the start bit left at 0 (p. 45)
	constexpr uint32_t T1MD_ENB = 0x1;
	// The start factors (DxFT, p. 163).
	constexpr uint32_t FT_VBLANK_IN = 0, FT_VBLANK_OUT = 1, FT_TIMER0 = 3;
	// From work RAM high to a word of the VDP2's VRAM: the B-bus takes a long word in two 16-bit writes (Figure 2.10,
	// p. 26), so 1 Mbyte is 512K writes, longer than a field (an NTSC field is 263 lines of 1708 or so cycles).
	constexpr uint32_t SOURCE = 0x06000000;
	constexpr uint32_t DEST = 0x25E00000;
	constexpr uint32_t BBUS_UNIT = 2;
	// The engine's write cost, #126's model (system_bus.cpp, SCU_DMA_WRITE_CYCLES): not what is under test here, only
	// how the transfer's start is read back from where it stands (its next write's cycle less the writes made).
	constexpr int64_t WRITE_CYCLES = 1;
	// Timer 0's compare value: it counts H-Blank-INs from V-Blank-OUT, where it is cleared (p. 55, "reset at V-Blank-OUT").
	constexpr uint32_t T0C_VALUE = 10;

	// The SH7604's instruction codes (hardware manual, tables 2.12-2.16).
	uint16_t movlPc(int n, int disp) { return static_cast<uint16_t>(0xD000 | (n << 8) | (disp & 0xFF)); }   // MOV.L @(disp,PC),Rn  1101nnnndddddddd
	uint16_t movlStore(int n, int m) { return static_cast<uint16_t>(0x2002 | (n << 8) | (m << 4)); }        // MOV.L Rm,@Rn          0010nnnnmmmm0010
	uint16_t bra(int disp) { return static_cast<uint16_t>(0xA000 | (disp & 0xFFF)); }                       // BRA disp              1010dddddddddddd
	const uint16_t NOP = 0x0009;

	void putLong(std::vector<uint8_t>& rom, uint32_t at, uint32_t v)
	{
		rom[at] = static_cast<uint8_t>(v >> 24); rom[at + 1] = static_cast<uint8_t>(v >> 16);
		rom[at + 2] = static_cast<uint8_t>(v >> 8); rom[at + 3] = static_cast<uint8_t>(v);
	}

	struct Store { uint32_t address, value; };

	// The program as a boot ROM: each store is MOV.L @(disp,PC),R1 / MOV.L @(disp,PC),R2 / MOV.L R2,@R1, then
	// BRA to itself with a NOP in its slot; the literals after the code. MOV.L @(disp,PC) reads (PC & ~3) + 4 +
	// disp * 4 (table 2.12's note).
	std::vector<uint8_t> romOf(const std::vector<Store>& stores)
	{
		std::vector<uint8_t> rom(ROM_BYTES, 0);
		putLong(rom, 0, CODE_AT);
		putLong(rom, 4, RESET_SP);
		std::vector<uint16_t> code;
		std::vector<uint32_t> loadAt, literal;
		for(const Store& s : stores)
		{
			loadAt.push_back(CODE_AT + 2 * static_cast<uint32_t>(code.size())); code.push_back(1); literal.push_back(s.address);
			loadAt.push_back(CODE_AT + 2 * static_cast<uint32_t>(code.size())); code.push_back(2); literal.push_back(s.value);
			code.push_back(movlStore(1, 2));
		}
		const uint32_t braAt = CODE_AT + 2 * static_cast<uint32_t>(code.size());
		code.push_back(bra((static_cast<int>(braAt) - static_cast<int>(braAt + 4)) / 2));   // BRA: PC + 4 + disp * 2 (table 2.16)
		code.push_back(NOP);
		const uint32_t poolAt = (CODE_AT + 2 * static_cast<uint32_t>(code.size()) + 3) & ~3u;
		for(size_t i = 0; i < literal.size(); i++)
		{
			const uint32_t at = poolAt + 4 * static_cast<uint32_t>(i);
			putLong(rom, at, literal[i]);
			const uint32_t base = (loadAt[i] & ~3u) + 4;
			const size_t k = (loadAt[i] - CODE_AT) / 2;
			code[k] = movlPc(code[k], static_cast<int>((at - base) / 4));   // the register was kept in the placeholder
		}
		for(size_t i = 0; i < code.size(); i++)
		{
			rom[CODE_AT + 2 * i] = static_cast<uint8_t>(code[i] >> 8);
			rom[CODE_AT + 2 * i + 1] = static_cast<uint8_t>(code[i]);
		}
		return rom;
	}

	int failures = 0;

	void check(bool ok, const std::string& what)
	{
		std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
		if(!ok) failures++;
	}

	struct Case
	{
		const char* name;
		uint32_t factor;
		int fields;   // the fields run: the transfer starts in the last one
		// The event's cycle in the last field, from the scheduler's own geometry (its field start and its lines).
		int64_t (*eventCycle)();
	};

	int64_t vblankInCycle() { return plan.frameStart; }
	int64_t vblankOutCycle() { return plan.cycleOfLine(plan.lines - plan.linesVisible - 1); }
	// Timer 0 counts H-Blank-INs and V-Blank-OUT clears it (p. 55). The first field starts at V-Blank-IN, before
	// any V-Blank-OUT, so it counts from its power-on 0: line 0's H-Blank-IN makes it 1, and the compare value N is
	// met at line N - 1's.
	int64_t timer0Cycle() { return plan.cycleOfLine(static_cast<int32_t>(T0C_VALUE) - 1); }

	void run(const Case& c)
	{
		build();
		const std::vector<Store> stores = {
			{ T0C, T0C_VALUE }, { T1MD, T1MD_ENB },
			{ D0R, SOURCE }, { D0W, DEST }, { D0C, D0C_1MB }, { D0AD, DXAD_READ_4 }, { D0MD, c.factor }, { D0EN, DXEN_EN },
		};
		const std::vector<uint8_t> rom = romOf(stores);
		applyBios("event_cycle.bin", rom.data(), rom.size());
		for(int f = 0; f < c.fields; f++) runFrame();
		const std::string name = c.name;
		check(!bus.scuDmaRuns.empty(), name + ": the transfer is still being made at the field's end");
		if(bus.scuDmaRuns.empty()) return;
		const auto& r = bus.scuDmaRuns.front();
		const int64_t writes = static_cast<int64_t>(r.done / BBUS_UNIT);
		const int64_t start = r.at - writes * WRITE_CYCLES;
		const int64_t expected = c.eventCycle();
		check(r.begun && r.done > 0, name + ": the transfer has begun and moved data (" + std::to_string(r.done) + " bytes)");
		check(start == expected, name + ": its first write starts at cycle " + std::to_string(start) + ", the event's is " +
			std::to_string(expected) + " (" + std::to_string(start - expected) + " off)");
	}
}

int main()
{
	// V-Blank-IN opens the field, before the program has run: its transfer starts in the second field.
	const Case cases[] = {
		{ "V-Blank-IN", FT_VBLANK_IN, 2, vblankInCycle },
		{ "V-Blank-OUT", FT_VBLANK_OUT, 1, vblankOutCycle },
		{ "timer 0", FT_TIMER0, 1, timer0Cycle },
	};
	for(const Case& c : cases) run(c);
	powerOff();
	std::printf(failures ? "FAILED: %d\n" : "all passed\n", failures);
	return failures ? 1 : 0;
}
