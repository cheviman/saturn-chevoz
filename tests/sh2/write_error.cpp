/**
 *    Name:         write_error.cpp
 *    Description:  A longword write that takes a CPU address error, on the native's system bus (#364): where it
 *                  lands in high work RAM and in sound RAM, behind the SCU on the B-bus, and how many instructions
 *                  complete after it, alone, in a delay slot and followed by a second write that errs too. The
 *                  cases are sdk/tests/sh2_write_error's (cases.sx), the expected values the console's photo of that
 *                  disc, and the native's rule before #364 beside them as the control, which must fail every row
 *                  where the console differs from it.
 *    Version:      0.1.0
 *    Created:      08-12-2026
 *    Modified:     08-12-2026
 *    Author:       Sebastian Toyos
 *
 *    The console: sdk/tests/sh2_write_error 0.1.0 (from 83546f08) on a US console with a SAROO, folder
 *    "C-364 wrerr 83546f0", 08-12-2026, back screen green, EXPECTED OK 03 BAD 00 OPEN 10, SUM ACE229A8; the rows
 *    read from the photo of the screen (docs/decisions.md, #364). Each row fills three longwords with
 *    80818283 84858687 88898A8B, writes C1C2C3C4 at the middle one + the row's offset (and D1D2D3D4 4 bytes on, for
 *    the second write) and its vector 9 handler reads the three longwords back first thing; R6 counts the ADD #1,R6
 *    that ran after the writes.
 *    Row 13 is s9's own address, 0xA5A5A5A9, in the 101 partition (table 7.3, p. 135: reserved): on the console
 *    neither write reached sound RAM, where the native put them before #364; where they go, if anywhere, is the next
 *    disc's question.
 */
#include "sh2/sh2.h"
#include "system_bus/system_bus.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>

namespace
{

int g_fail = 0;

void check(bool cond, const std::string& name, const std::string& why)
{
	if(cond)
		std::printf("ok %s\n", name.c_str());
	else
	{
		std::printf("FAIL %s: %s\n", name.c_str(), why.c_str());
		g_fail++;
	}
}

// The core before #72 has no alerts; this sets them off.
void quiet(saturn::Sh2& c)
{
	c.alertIllegal = saturn::Sh2::Alert::Off;
	c.alertAddressError = saturn::Sh2::Alert::Off;
}

// The system bus by A26-A0, through the cache-through partition (A31-A29 = 001, table 8.2, p. 216).
constexpr uint32_t CACHE_THROUGH = 0x20000000;
constexpr uint32_t WRAM_HIGH = 0x06000000;
// The disc's readbacks: high work RAM, a line of the program's own (here a fixed one), and sound RAM at
// 0x25A5A5A4, the longword before s9's (main.c's WR_SOUND - WR_LONG_BYTES; SCU User's Manual, figure 1.5, p. 6).
constexpr uint32_t READBACK_WRAM = CACHE_THROUGH | (WRAM_HIGH + 0x10000);
constexpr uint32_t READBACK_SOUND = 0x25A5A5A4;
constexpr uint32_t S9_ADDRESS = 0xA5A5A5A9;     // spec/sgl/event.md's s9; main.c's WR_S9_ADDRESS
constexpr uint32_t LONG_BYTES = 4;
constexpr uint32_t LONGS = 3;

// Where the program sits: the disc's cases start on a multiple of four (cases.sx after a .align 2), as here.
constexpr uint32_t CODE = WRAM_HIGH + 0x4000;
constexpr uint32_t VBR = WRAM_HIGH + 0x8000;
constexpr uint32_t HANDLER = WRAM_HIGH + 0x8400;
constexpr uint32_t HANDLER_NOPS = 4;
constexpr uint32_t STACK = WRAM_HIGH + 0xF000;
constexpr uint32_t SR_CASE = 0x000003F3;        // cases.sx's SR_CASE: IMASK 15
constexpr uint32_t VEC_CPU_ADDRESS_ERROR = 9;   // table 4.3 (p. 67)
constexpr uint32_t VEC_NONE = 0xFFFFFFFF;       // the disc's '--'
constexpr int STEPS_MAX = 16;

// The disc's values (main.c).
constexpr uint32_t PATTERN[LONGS] = {0x80818283, 0x84858687, 0x88898A8B};
constexpr uint32_t VALUE = 0xC1C2C3C4;
constexpr uint32_t SECOND = 0xD1D2D3D4;
constexpr uint32_t SECOND_OFFSET = 4;           // cases.sx's MOV.L R3,@(4,R1)
constexpr uint32_t NONE_ADDS = 3;

// The instructions (SH7604 manual, table 2.12, p. 33, and table 2.16, p. 39).
constexpr uint16_t OP_MOVL_R2_AT_R1 = 0x2122;   // MOV.L R2,@R1
constexpr uint16_t OP_MOVL_R3_AT_4R1 = 0x1131;  // MOV.L R3,@(4,R1)
constexpr uint16_t OP_ADD1_R6 = 0x7601;         // ADD #1,R6
constexpr uint16_t OP_NOP = 0x0009;
constexpr uint16_t OP_BRA_PLUS_2 = 0xA002;      // BRA to its address + 4 + 2 x 2: past the two NOPs

enum class Case { Lw, Slot, Second, SlotSecond };
enum class Where { Wram, Sound, S9 };

struct Row
{
	uint32_t id;
	const char* label;
	Case kind;
	Where where;
	uint32_t offset;   // the first write's, from the middle longword
	// The console's answer.
	uint32_t vector;
	uint32_t r6;
	uint32_t mem[LONGS];
};

// Rows 02-13 of the console's photo.
constexpr Row ROWS[] = {
	{2, "W+1 LW", Case::Lw, Where::Wram, 1, VEC_CPU_ADDRESS_ERROR, 1, {0x80818283, 0xC1C2C3C4, 0x88898A8B}},
	{3, "S+0 LW", Case::Lw, Where::Sound, 0, VEC_NONE, 3, {0x80818283, 0xC1C2C3C4, 0x88898A8B}},
	{4, "S+1 LW", Case::Lw, Where::Sound, 1, VEC_CPU_ADDRESS_ERROR, 1, {0x80818283, 0xC1C2C3C4, 0x88898A8B}},
	{5, "S+2 LW", Case::Lw, Where::Sound, 2, VEC_CPU_ADDRESS_ERROR, 1, {0x80818283, 0x8485C1C2, 0xC3C48A8B}},
	{6, "S+3 LW", Case::Lw, Where::Sound, 3, VEC_CPU_ADDRESS_ERROR, 1, {0x80818283, 0x8485C1C2, 0xC3C48A8B}},
	{7, "W+1 SL", Case::Slot, Where::Wram, 1, VEC_CPU_ADDRESS_ERROR, 1, {0x80818283, 0xC1C2C3C4, 0x88898A8B}},
	{8, "S+1 SL", Case::Slot, Where::Sound, 1, VEC_CPU_ADDRESS_ERROR, 1, {0x80818283, 0xC1C2C3C4, 0x88898A8B}},
	{9, "W+1 2ND", Case::Second, Where::Wram, 1, VEC_CPU_ADDRESS_ERROR, 1, {0x80818283, 0xC1C2C3C4, 0xD1D2D3D4}},
	{10, "S+1 2ND", Case::Second, Where::Sound, 1, VEC_CPU_ADDRESS_ERROR, 1, {0x80818283, 0xC1C2C3C4, 0xD1D2D3D4}},
	{11, "W+1 SL2", Case::SlotSecond, Where::Wram, 1, VEC_CPU_ADDRESS_ERROR, 0, {0x80818283, 0xC1C2C3C4, 0xD1D2D3D4}},
	{12, "S+1 SL2", Case::SlotSecond, Where::Sound, 1, VEC_CPU_ADDRESS_ERROR, 0, {0x80818283, 0xC1C2C3C4, 0xD1D2D3D4}},
	{13, "S9 SL2", Case::SlotSecond, Where::S9, 1, VEC_CPU_ADDRESS_ERROR, 0, {0x80818283, 0x84858687, 0x88898A8B}},
};

struct Result
{
	uint32_t vector;
	uint32_t r6;
	uint32_t mem[LONGS];
};

bool isSlot(Case c) { return c == Case::Slot || c == Case::SlotSecond; }
bool hasSecond(Case c) { return c == Case::Second || c == Case::SlotSecond; }

// cases.sx's case, at CODE: the write(s), NONE_ADDS ADD #1,R6, then NOPs to run into.
void putCase(saturn::SystemBus& bus, Case c)
{
	uint32_t at = CODE;
	auto put = [&](uint16_t op) { bus.writeWord(at, op); at += 2; };
	if(isSlot(c))
	{
		put(OP_BRA_PLUS_2);
		put(OP_MOVL_R2_AT_R1);
		put(OP_NOP);
		put(OP_NOP);
	}
	else
		put(OP_MOVL_R2_AT_R1);
	if(hasSecond(c))
		put(OP_MOVL_R3_AT_4R1);
	for(uint32_t i = 0; i < NONE_ADDS; i++)
		put(OP_ADD1_R6);
	for(int i = 0; i < STEPS_MAX; i++)
		put(OP_NOP);
}

uint32_t readback(Where w) { return w == Where::Wram ? READBACK_WRAM : READBACK_SOUND; }

// One row on the core, as the disc runs it.
Result runCore(const Row& row)
{
	auto bus = std::make_unique<saturn::SystemBus>();
	saturn::Sh2 cpu(*bus, "master");
	cpu.reset();
	quiet(cpu);

	const uint32_t rb = readback(row.where);
	for(uint32_t i = 0; i < LONGS; i++)
		bus->writeLong(rb + LONG_BYTES * i, PATTERN[i]);
	bus->writeLong(VBR + VEC_CPU_ADDRESS_ERROR * 4, HANDLER);
	for(uint32_t i = 0; i < HANDLER_NOPS; i++)
		bus->writeWord(HANDLER + 2 * i, OP_NOP);
	putCase(*bus, row.kind);

	cpu.pc = CODE;
	cpu.vbr = VBR;
	cpu.sr = SR_CASE;
	cpu.r[15] = static_cast<int32_t>(STACK);
	cpu.r[1] = static_cast<int32_t>(row.where == Where::S9 ? S9_ADDRESS : rb + LONG_BYTES + row.offset);
	cpu.r[2] = static_cast<int32_t>(VALUE);
	cpu.r[3] = static_cast<int32_t>(SECOND);
	cpu.r[6] = 0;

	Result r{VEC_NONE, 0, {}};
	for(int i = 0; i < STEPS_MAX && r.vector == VEC_NONE; i++)
	{
		cpu.step();
		if(cpu.pc - HANDLER <= 2 * HANDLER_NOPS)
			r.vector = VEC_CPU_ADDRESS_ERROR;
	}
	r.r6 = static_cast<uint32_t>(cpu.r[6]);
	for(uint32_t i = 0; i < LONGS; i++)
		r.mem[i] = bus->readLong(rb + LONG_BYTES * i);
	return r;
}

// The native's rule before #364, from its definition: a misaligned longword lands at the address with A1-A0
// dropped in both memories (#233's high work RAM rule), the second write likewise, and the 101 partition reaches
// what its A26-A0 does (s9's, sound RAM at 0x5A5A8, row 13's readback); a write in a delay slot lets one more
// complete (AE_LATE_SLOT, read from #162's row 17); a second error while one waits is not accepted, so the second
// write is one of the instructions the first error lets complete.
Result ruleBefore(const Row& row)
{
	Result r{VEC_NONE, NONE_ADDS, {PATTERN[0], PATTERN[1], PATTERN[2]}};
	const uint32_t first = (LONG_BYTES + row.offset) & ~(LONG_BYTES - 1);
	r.mem[first / LONG_BYTES] = VALUE;
	if(hasSecond(row.kind))
		r.mem[((LONG_BYTES + row.offset + SECOND_OFFSET) & ~(LONG_BYTES - 1)) / LONG_BYTES] = SECOND;
	if(row.offset % LONG_BYTES == 0)
		return r;
	r.vector = VEC_CPU_ADDRESS_ERROR;
	const uint32_t late = 1 + (isSlot(row.kind) ? 1 : 0);
	r.r6 = late - (hasSecond(row.kind) ? 1 : 0);
	return r;
}

bool same(const Result& a, uint32_t vector, uint32_t r6, const uint32_t* mem)
{
	return a.vector == vector && a.r6 == r6 && a.mem[0] == mem[0] && a.mem[1] == mem[1] && a.mem[2] == mem[2];
}

std::string show(uint32_t vector, uint32_t r6, const uint32_t* mem)
{
	char buf[64];
	if(vector == VEC_NONE)
		std::snprintf(buf, sizeof buf, "-- %02X %08X %08X %08X", r6, mem[0], mem[1], mem[2]);
	else
		std::snprintf(buf, sizeof buf, "%02X %02X %08X %08X %08X", vector, r6, mem[0], mem[1], mem[2]);
	return buf;
}

}

int main()
{
	std::setvbuf(stdout, nullptr, _IONBF, 0);
	int differs = 0;
	for(const Row& row : ROWS)
	{
		const Result core = runCore(row);
		const Result rule = ruleBefore(row);
		char name[64];
		std::snprintf(name, sizeof name, "write error %02u %s", row.id, row.label);
		std::printf("  %02u %-7s core %s\n", row.id, row.label, show(core.vector, core.r6, core.mem).c_str());
		check(same(core, row.vector, row.r6, row.mem), std::string(name) + ": the console's",
			"core " + show(core.vector, core.r6, core.mem) + ", console " + show(row.vector, row.r6, row.mem));
		if(same(rule, row.vector, row.r6, row.mem))
			continue;
		differs++;
		check(!same(core, rule.vector, rule.r6, rule.mem), std::string(name) + ": the rule before #364 fails where the console differs",
			"core still " + show(core.vector, core.r6, core.mem) + ", the rule's");
	}
	std::printf("write error: %u rows, %d where the console differs from the rule before #364\n",
		static_cast<unsigned>(sizeof(ROWS) / sizeof(ROWS[0])), differs);

	if(g_fail)
		std::printf("%d failed\n", g_fail);
	else
		std::printf("all passed\n");
	return g_fail ? 1 : 0;
}
