/**
 *    Name:         ubc.cpp
 *    Description:  The native SH-2's user break controller (#67): the examples of the SH7604 hardware manual's
 *                  6.3.6 (pp. 123-125), with their register values as printed, each checked for the break
 *                  taken or not, the PC and SR stacked (6.3.5, p. 122), R15 and SR after, and BRCR's flags;
 *                  then what section 6 says besides them: table 6.3's address bits by operand size, the
 *                  break held pending at mask 15 (6.3.1 item 3), the stacking of exception handling as a data
 *                  access (6.3.3 item 1), a delay slot's fetch (6.3.2 item 3), the reserved bits (6.2.3,
 *                  6.2.9), the reset (table 6.1) and the mode compatible with the SH7000 series (6.3.8). The
 *                  expected values are written from the manual, not read from the emulator. It builds
 *                  against the core before #67 too, where no break is ever taken: that is the control.
 *                  Last, the paths cheviman/saturn-recomp#4's split opened (#74): a fetch, a delay slot and a data access made
 *                  inside a translated block (sh2-block.h, the handlers of sh2-ops.h called directly), each
 *                  beside the same break through step(), the interpreter, as its control.
 *    Version:      0.2.1
 *    Created:      26-11-2026
 *    Modified:     02-12-2026
 *    Author:       Sebastian Toyos
 */
#include "bus.h"
#include "sh2/sh2.h"
#include "sh2/sh2-block.h"

#include <array>
#include <cstddef>
#include <cstdio>
#include <cstdint>
#include <initializer_list>

namespace
{

// 1 MB of flat RAM, mirrored over the whole space, as exceptions.cpp's.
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

// The memory of every case. The manual's examples give addresses of their own (H'00000404, H'00037226...);
// they all fall in this megabyte, so they are used as printed.
constexpr uint32_t CODE = 0x1000;       // where a case's code starts when the example gives no address
constexpr uint32_t DATA = 0x3000;       // aligned data
constexpr uint32_t STACK = 0x8000;      // R15 before each case
constexpr uint32_t VBR_BASE = 0x600;    // VBR
constexpr uint32_t HANDLER = 0x2000;    // the user break's handler: NOPs
constexpr uint32_t HANDLER_SIZE = 0x40;
constexpr uint32_t TRAP_HANDLER = 0x2100;   // TRAPA #32's handler: NOPs
constexpr uint32_t VEC_USER_BREAK = 12;     // table 5.4 (p. 87)
constexpr uint32_t VEC_TRAP = 32;
constexpr uint32_t UBC_LEVEL = 15;          // 5.2.2 (p. 82)
// SR before each case: IMASK 5 and T = 1. The user break is level 15, so it is accepted, and what is stacked
// must be this.
constexpr uint32_t SR0 = 0x00000051;
constexpr uint32_t SR_IMASK = 0xF0;
constexpr uint32_t SR_MASKED = 0x000000F1;  // IMASK 15: the break waits (6.3.1 item 3, p. 120)

// The UBC's registers (table 6.1, p. 109).
constexpr uint32_t BARA = 0xFFFFFF40;    // BARAH and BARAL, read and written as one longword
constexpr uint32_t BAMRA = 0xFFFFFF44;
constexpr uint32_t BBRA = 0xFFFFFF48;    // 16 bits
constexpr uint32_t BARB = 0xFFFFFF60;
constexpr uint32_t BAMRB = 0xFFFFFF64;
constexpr uint32_t BBRB = 0xFFFFFF68;    // 16 bits
constexpr uint32_t BDRB = 0xFFFFFF70;
constexpr uint32_t BDMRB = 0xFFFFFF74;
constexpr uint32_t BRCR = 0xFFFFFF78;    // 16 bits
// BRCR's flags (6.2.9, pp. 117-118).
constexpr uint32_t CMFCA = 0x8000;
constexpr uint32_t CMFPA = 0x4000;
constexpr uint32_t CMFCB = 0x0080;
constexpr uint32_t CMFPB = 0x0040;
constexpr uint32_t FLAGS = CMFCA | CMFPA | CMFCB | CMFPB;

// The on-chip DMAC's channel 0 (9.1.4, p. 229).
constexpr uint32_t SAR0 = 0xFFFFFF80;
constexpr uint32_t DAR0 = 0xFFFFFF84;
constexpr uint32_t TCR0 = 0xFFFFFF88;
constexpr uint32_t CHCR0 = 0xFFFFFF8C;
constexpr uint32_t DMAOR = 0xFFFFFFB0;
constexpr uint32_t CHCR_BYTE_AUTO = 0x00000201;   // byte transfers, both addresses fixed, auto request, DE = 1
constexpr uint32_t DMAOR_DME = 0x00000001;

constexpr uint16_t OP_NOP = 0x0009;
constexpr uint16_t OP_ADD1 = 0x7001;         // ADD #1,R0: R0 counts the instructions that ran
constexpr uint16_t OP_MOVL_LOAD = 0x6212;    // MOV.L @R1,R2
constexpr uint16_t OP_MOVW_LOAD = 0x6211;    // MOV.W @R1,R2
constexpr uint16_t OP_MOVB_LOAD = 0x6210;    // MOV.B @R1,R2
constexpr uint16_t OP_MOVL_STORE = 0x2132;   // MOV.L R3,@R1
constexpr uint16_t OP_MOVW_STORE = 0x2131;   // MOV.W R3,@R1
constexpr uint16_t OP_MOVB_STORE = 0x2130;   // MOV.B R3,@R1
constexpr uint16_t OP_LDC_R4_SR = 0x440E;    // LDC R4,SR
constexpr uint16_t OP_TRAPA_32 = 0xC320;     // TRAPA #32
constexpr uint16_t OP_BRA_PLUS_8 = 0xA002;   // BRA to its address + 8: + 4 + 2 x 2

int g_checks = 0;
int g_failures = 0;

void check(const char* name, const char* what, bool ok, uint32_t got, uint32_t expected)
{
	g_checks++;
	if(ok) return;
	g_failures++;
	std::printf("FAIL %s: %s is 0x%08X, expected 0x%08X\n", name, what, got, expected);
}

FlatBus& theBus()
{
	static FlatBus bus;
	return bus;
}

// A CPU and its memory as every case starts: RAM at zero (NOPs are written where code goes), the two
// handlers, VBR, R15, SR and the UBC as a reset leaves it.
void fresh(FlatBus& bus, saturn::Sh2& cpu)
{
	bus.ram.fill(0);
	cpu.reset();
	cpu.alertIllegal = saturn::Sh2::Alert::Off;
	cpu.alertAddressError = saturn::Sh2::Alert::Off;
	for(uint32_t a = 0; a < HANDLER_SIZE; a += 2)
	{
		bus.writeWord(HANDLER + a, OP_NOP);
		bus.writeWord(TRAP_HANDLER + a, OP_NOP);
	}
	bus.writeLong(VBR_BASE + VEC_USER_BREAK * 4, HANDLER);
	bus.writeLong(VBR_BASE + VEC_TRAP * 4, TRAP_HANDLER);
	cpu.vbr = VBR_BASE;
	cpu.r[15] = static_cast<int32_t>(STACK);
	cpu.sr = SR0;
	cpu.pc = CODE;
}

// `count` instructions of `op` from `addr`.
void fill(FlatBus& bus, uint32_t addr, uint16_t op, uint32_t count)
{
	for(uint32_t i = 0; i < count; i++) bus.writeWord(addr + i * 2, op);
}

// The instructions given, one after the other from `addr`.
void code(FlatBus& bus, uint32_t addr, std::initializer_list<uint16_t> ops)
{
	for(uint16_t op : ops)
	{
		bus.writeWord(addr, op);
		addr += 2;
	}
}

// The registers as the manual's examples print them: both channels and BRCR, which is written last so that
// no cycle is compared with half the conditions.
void ubcSet(saturn::Sh2& cpu, uint32_t bara, uint32_t bamra, uint32_t bbra,
	uint32_t barb, uint32_t bamrb, uint32_t bbrb, uint32_t bdrb, uint32_t bdmrb, uint32_t brcr)
{
	cpu.writeLong(BARA, bara);
	cpu.writeLong(BAMRA, bamra);
	cpu.writeWord(BBRA, bbra);
	cpu.writeLong(BARB, barb);
	cpu.writeLong(BAMRB, bamrb);
	cpu.writeWord(BBRB, bbrb);
	cpu.writeLong(BDRB, bdrb);
	cpu.writeLong(BDMRB, bdmrb);
	cpu.writeWord(BRCR, brcr);
}

bool inHandler(const saturn::Sh2& cpu)
{
	return cpu.pc >= HANDLER && cpu.pc < HANDLER + HANDLER_SIZE;
}

// Steps until the PC is in the user break's handler, `stepsMax` at the most. Returns whether it got there.
bool runToBreak(saturn::Sh2& cpu, int stepsMax)
{
	for(int i = 0; i < stepsMax && !inHandler(cpu); i++) cpu.step();
	return inHandler(cpu);
}

// The break was taken: the PC is in the handler, SR and then the PC were stacked (R15 is 8 lower), the
// stacked PC is `stackedPc` (6.3.5, p. 122) and the stacked SR is the one before, `srBefore`; the mask is now
// 15 with the other bits kept (5.2.2, p. 82), and BRCR's four flags read `flags`.
void expectBreak(const char* name, saturn::Sh2& cpu, FlatBus& bus, uint32_t stackedPc, uint32_t srBefore, uint32_t flags)
{
	const int failuresBefore = g_failures;
	const uint32_t r15 = static_cast<uint32_t>(cpu.r[15]);
	check(name, "the PC in the user break's handler", inHandler(cpu), cpu.pc, HANDLER);
	check(name, "R15", r15 == STACK - 8, r15, STACK - 8);
	check(name, "the PC stacked", bus.readLong(r15) == stackedPc, bus.readLong(r15), stackedPc);
	check(name, "the SR stacked", bus.readLong(r15 + 4) == srBefore, bus.readLong(r15 + 4), srBefore);
	const uint32_t srAfter = (srBefore & ~SR_IMASK) | (UBC_LEVEL << 4);
	check(name, "SR", cpu.sr == srAfter, cpu.sr, srAfter);
	const uint32_t brcr = cpu.readWord(BRCR) & FLAGS;
	check(name, "BRCR's flags", brcr == flags, brcr, flags);
	if(g_failures == failuresBefore) std::printf("PASS %s\n", name);
}

// No break was taken: the PC is not in the handler and nothing was stacked. BRCR's flags are not looked at
// (for what the manual leaves open about them).
void expectNotTaken(const char* name, saturn::Sh2& cpu)
{
	const int failuresBefore = g_failures;
	const uint32_t r15 = static_cast<uint32_t>(cpu.r[15]);
	check(name, "the PC out of the user break's handler", !inHandler(cpu), cpu.pc, 0);
	check(name, "R15", r15 == STACK, r15, STACK);
	if(g_failures == failuresBefore) std::printf("PASS %s\n", name);
}

// No break was taken, and BRCR's four flags read `flags`.
void expectNoBreak(const char* name, saturn::Sh2& cpu, uint32_t flags)
{
	const int failuresBefore = g_failures;
	const uint32_t r15 = static_cast<uint32_t>(cpu.r[15]);
	check(name, "the PC out of the user break's handler", !inHandler(cpu), cpu.pc, 0);
	check(name, "R15", r15 == STACK, r15, STACK);
	const uint32_t brcr = cpu.readWord(BRCR) & FLAGS;
	check(name, "BRCR's flags", brcr == flags, brcr, flags);
	if(g_failures == failuresBefore) std::printf("PASS %s\n", name);
}

// One more value of a case, after its expectBreak or expectNoBreak: R0's count of the instructions that ran,
// a byte the DMAC moved, a register read back.
void expectValue(const char* name, const char* what, uint32_t got, uint32_t expected)
{
	check(name, what, got == expected, got, expected);
}

// ---- Break on a CPU instruction fetch: 6.3.6's examples A to D (pp. 123-124), a delay slot ----
void casesFetch(FlatBus& bus)
{
	// 6.3.6, example A (p. 123), channel A: break after the instruction at H'00000404
	{
		saturn::Sh2 cpu(bus, "master");
		fresh(bus, cpu);
		fill(bus, 0x00000400, OP_ADD1, 8);
		cpu.pc = 0x00000400;
		ubcSet(cpu, 0x00000404, 0x00000000, 0x0054, 0x00008010, 0x00000006, 0x0054, 0x00000000, 0x00000000, 0x1400);
		runToBreak(cpu, 8);
		expectBreak("A, channel A: break after the instruction at H'00000404", cpu, bus, 0x00000406, SR0, CMFCA);
		expectValue("A, channel A: break after the instruction at H'00000404", "R0, the instructions that ran", static_cast<uint32_t>(cpu.r[0]), 3);
	}

	// 6.3.6, example A (p. 123), channel B: break before H'00008010
	{
		saturn::Sh2 cpu(bus, "master");
		fresh(bus, cpu);
		fill(bus, 0x00008000, OP_ADD1, 0x20);
		cpu.pc = 0x0000800C;
		ubcSet(cpu, 0x00000404, 0x00000000, 0x0054, 0x00008010, 0x00000006, 0x0054, 0x00000000, 0x00000000, 0x1400);
		runToBreak(cpu, 8);
		expectBreak("A, channel B: break before H'00008010", cpu, bus, 0x00008010, SR0, CMFCB);
		expectValue("A, channel B: break before H'00008010", "R0, the instructions that ran", static_cast<uint32_t>(cpu.r[0]), 2);
	}

	// 6.3.6, example A (p. 123), channel B: break before H'00008014, in the masked range
	{
		saturn::Sh2 cpu(bus, "master");
		fresh(bus, cpu);
		fill(bus, 0x00008000, OP_ADD1, 0x20);
		cpu.pc = 0x00008014;
		ubcSet(cpu, 0x00000404, 0x00000000, 0x0054, 0x00008010, 0x00000006, 0x0054, 0x00000000, 0x00000000, 0x1400);
		runToBreak(cpu, 2);
		expectBreak("A, channel B: break before H'00008014, in the masked range", cpu, bus, 0x00008014, SR0, CMFCB);
		expectValue("A, channel B: break before H'00008014, in the masked range", "R0, the instructions that ran", static_cast<uint32_t>(cpu.r[0]), 0);
	}

	// 6.3.6, example A (p. 123), channel B: break before H'00008016, the range's last
	{
		saturn::Sh2 cpu(bus, "master");
		fresh(bus, cpu);
		fill(bus, 0x00008000, OP_ADD1, 0x20);
		cpu.pc = 0x00008016;
		ubcSet(cpu, 0x00000404, 0x00000000, 0x0054, 0x00008010, 0x00000006, 0x0054, 0x00000000, 0x00000000, 0x1400);
		runToBreak(cpu, 2);
		expectBreak("A, channel B: break before H'00008016, the range's last", cpu, bus, 0x00008016, SR0, CMFCB);
		expectValue("A, channel B: break before H'00008016, the range's last", "R0, the instructions that ran", static_cast<uint32_t>(cpu.r[0]), 0);
	}

	// 6.3.6, example A (p. 123), channel B: no break from H'00008018, past the range
	{
		saturn::Sh2 cpu(bus, "master");
		fresh(bus, cpu);
		fill(bus, 0x00008000, OP_ADD1, 0x20);
		cpu.pc = 0x00008018;
		ubcSet(cpu, 0x00000404, 0x00000000, 0x0054, 0x00008010, 0x00000006, 0x0054, 0x00000000, 0x00000000, 0x1400);
		for(int i = 0; i < 4; i++) cpu.step();
		expectNoBreak("A, channel B: no break from H'00008018, past the range", cpu, 0);
		expectValue("A, channel B: no break from H'00008018, past the range", "R0, the instructions that ran", static_cast<uint32_t>(cpu.r[0]), 4);
	}

	// 6.3.6, example B (p. 123), sequential: channel A at H'00037226, then the break before H'0003722E
	{
		saturn::Sh2 cpu(bus, "master");
		fresh(bus, cpu);
		fill(bus, 0x00037220, OP_ADD1, 16);
		cpu.pc = 0x00037220;
		ubcSet(cpu, 0x00037226, 0, 0x0056, 0x0003722E, 0, 0x0056, 0, 0, 0x1010);
		runToBreak(cpu, 12);
		expectBreak("B: channel A at H'00037226, then the break before H'0003722E", cpu, bus, 0x0003722E, SR0, CMFCA | CMFCB);
		expectValue("B: channel A at H'00037226, then the break before H'0003722E", "R0, the instructions that ran", static_cast<uint32_t>(cpu.r[0]), 7);
	}

	// 6.3.6, example B (p. 123), sequential: channel B alone, without channel A before, does not break
	{
		saturn::Sh2 cpu(bus, "master");
		fresh(bus, cpu);
		fill(bus, 0x00037220, OP_ADD1, 16);
		cpu.pc = 0x00037228;
		ubcSet(cpu, 0x00037226, 0, 0x0056, 0x0003722E, 0, 0x0056, 0, 0, 0x1010);
		for(int i = 0; i < 8; i++) cpu.step();
		expectNotTaken("B: channel B alone, without channel A before, does not break", cpu);
		expectValue("B: channel B alone, without channel A before, does not break", "R0, the instructions that ran", static_cast<uint32_t>(cpu.r[0]), 8);
	}

	// 6.3.6, example C (p. 124), channel A: set for write, a fetch does not break
	{
		saturn::Sh2 cpu(bus, "master");
		fresh(bus, cpu);
		fill(bus, 0x00027120, OP_ADD1, 16);
		cpu.pc = 0x00027120;
		ubcSet(cpu, 0x00027128, 0, 0x005A, 0x00031415, 0, 0x0054, 0, 0, 0x1000);
		for(int i = 0; i < 12; i++) cpu.step();
		expectNoBreak("C, channel A: set for write, a fetch does not break", cpu, 0);
		expectValue("C, channel A: set for write, a fetch does not break", "R0, the instructions that ran", static_cast<uint32_t>(cpu.r[0]), 12);
	}

	// 6.3.6, example C (p. 124), channel B: an odd address never matches a fetch
	{
		saturn::Sh2 cpu(bus, "master");
		fresh(bus, cpu);
		fill(bus, 0x00031410, OP_ADD1, 16);
		cpu.pc = 0x00031410;
		ubcSet(cpu, 0x00027128, 0, 0x005A, 0x00031415, 0, 0x0054, 0, 0, 0x1000);
		for(int i = 0; i < 8; i++) cpu.step();
		expectNoBreak("C, channel B: an odd address never matches a fetch", cpu, 0);
		expectValue("C, channel B: an odd address never matches a fetch", "R0, the instructions that ran", static_cast<uint32_t>(cpu.r[0]), 8);
	}

	// 6.3.6, example D (p. 124), sequential: channel A set for write: the sequence is never met
	{
		saturn::Sh2 cpu(bus, "master");
		fresh(bus, cpu);
		fill(bus, 0x00037220, OP_ADD1, 16);
		cpu.pc = 0x00037220;
		ubcSet(cpu, 0x00037226, 0, 0x005A, 0x0003722E, 0, 0x0056, 0, 0, 0x1010);
		for(int i = 0; i < 12; i++) cpu.step();
		expectNotTaken("D: the sequence is not met, no break", cpu);
		expectValue("D: the sequence is not met, no break", "R0, the instructions that ran", static_cast<uint32_t>(cpu.r[0]), 12);
	}

	// 6.3.2, item 3 (p. 121), a delay slot's fetch: the break comes before the branch's target
	{
		saturn::Sh2 cpu(bus, "master");
		fresh(bus, cpu);
		code(bus, CODE, {OP_ADD1, OP_BRA_PLUS_8, OP_ADD1, OP_ADD1, OP_ADD1, OP_ADD1, OP_ADD1, OP_ADD1});
		ubcSet(cpu, CODE + 4, 0, 0x0054, 0, 0, 0, 0, 0, 0x1000);
		runToBreak(cpu, 6);
		expectBreak("a delay slot's fetch: the break comes before the branch's target", cpu, bus, CODE + 10, SR0, CMFCA);
		expectValue("a delay slot's fetch: the break comes before the branch's target", "R0, the instructions that ran", static_cast<uint32_t>(cpu.r[0]), 2);
	}

	// 6.3.1, item 3 (p. 120), the break before execution with the mask at 15 waits
	{
		saturn::Sh2 cpu(bus, "master");
		fresh(bus, cpu);
		code(bus, CODE, {OP_ADD1, OP_ADD1, OP_ADD1, OP_LDC_R4_SR, OP_ADD1, OP_ADD1, OP_ADD1, OP_ADD1});
		cpu.sr = SR_MASKED;
		cpu.r[4] = static_cast<int32_t>(SR0);
		ubcSet(cpu, CODE + 4, 0, 0x0054, 0, 0, 0, 0, 0, 0x1000);
		for(int i = 0; i < 3; i++) cpu.step();
		expectNoBreak("mask 15: the fetch matches, the flag is set and the break waits", cpu, CMFCA);
		expectValue("mask 15: the fetch matches, the flag is set and the break waits", "R0, the instructions that ran", static_cast<uint32_t>(cpu.r[0]), 3);
		runToBreak(cpu, 4);
		// Not right after LDC: the instruction that follows it runs first (4.6.2 and table 4.10, p. 75; #149).
		expectBreak("mask 15: the break is taken once LDC lowers the mask", cpu, bus, CODE + 10, SR0, CMFCA);
		expectValue("mask 15: the break is taken once LDC lowers the mask", "R0, the instructions that ran", static_cast<uint32_t>(cpu.r[0]), 4);
	}
}

// ---- Break on a CPU data access: 6.3.6's example (p. 125), table 6.3, the mask at 15, the stacking ----
void casesData(FlatBus& bus)
{
	// 6.3.6, "Break on CPU Data Access Cycle" (p. 125).
	// Channel A: CPU, data access, read, any size, at H'00123456.
	// Channel B: CPU, data access, write, word, address H'000ABCDE with mask H'000000FF, data H'0000A512.
	// The manual: channel A trips a break on a longword read at H'00123454, a word read at
	// H'00123456 or a byte read at H'00123456; channel B trips when a word write of H'A512 lands anywhere in
	// H'000ABC00-H'000ABCFE.
	// Table 6.3 (p. 121): a longword access compares address bits 31-2, a word access bits 31-1, a byte
	// access bits 31-0.
	// The PC stacked for a data access break is the instruction after the one that made the access
	// (6.3.5 item 3, p. 122).

	// The example's registers, as printed.
	constexpr uint32_t EXAMPLE_BARA = 0x00123456;
	constexpr uint32_t EXAMPLE_BAMRA = 0x00000000;
	constexpr uint32_t EXAMPLE_BBRA = 0x0064;
	constexpr uint32_t EXAMPLE_BARB = 0x000ABCDE;
	constexpr uint32_t EXAMPLE_BAMRB = 0x000000FF;
	constexpr uint32_t EXAMPLE_BBRB = 0x006A;
	constexpr uint32_t EXAMPLE_BDRB = 0x0000A512;
	constexpr uint32_t EXAMPLE_BDMRB = 0x00000000;
	constexpr uint32_t EXAMPLE_BRCR = 0x1008;

	// A case that breaks: the access instruction, then ADD #1,R0 three times. The break is taken on the
	// access, so R0 is 0. The stacked PC is CODE + 2, the instruction after the access.
	auto caseBreak = [&](const char* name, uint16_t op, uint32_t addr, uint32_t storeValue, uint32_t flag)
	{
		saturn::Sh2 cpu(bus, "master");
		fresh(bus, cpu);
		code(bus, CODE, {op, OP_ADD1, OP_ADD1, OP_ADD1});
		cpu.r[1] = static_cast<int32_t>(addr);
		if(storeValue != 0xFFFFFFFFu) cpu.r[3] = static_cast<int32_t>(storeValue);
		ubcSet(cpu, EXAMPLE_BARA, EXAMPLE_BAMRA, EXAMPLE_BBRA,
			EXAMPLE_BARB, EXAMPLE_BAMRB, EXAMPLE_BBRB, EXAMPLE_BDRB, EXAMPLE_BDMRB, EXAMPLE_BRCR);
		runToBreak(cpu, 3);
		expectBreak(name, cpu, bus, CODE + 2, SR0, flag);
		expectValue(name, "R0, the instructions that ran", static_cast<uint32_t>(cpu.r[0]), 0);
	};

	// A case that does not break: the access instruction, then ADD #1,R0 twice. 3 steps run all three
	// instructions: R0 is 2.
	auto caseNoBreak = [&](const char* name, uint16_t op, uint32_t addr, uint32_t storeValue)
	{
		saturn::Sh2 cpu(bus, "master");
		fresh(bus, cpu);
		code(bus, CODE, {op, OP_ADD1, OP_ADD1});
		cpu.r[1] = static_cast<int32_t>(addr);
		if(storeValue != 0xFFFFFFFFu) cpu.r[3] = static_cast<int32_t>(storeValue);
		ubcSet(cpu, EXAMPLE_BARA, EXAMPLE_BAMRA, EXAMPLE_BBRA,
			EXAMPLE_BARB, EXAMPLE_BAMRB, EXAMPLE_BBRB, EXAMPLE_BDRB, EXAMPLE_BDMRB, EXAMPLE_BRCR);
		for(int i = 0; i < 3; i++) cpu.step();
		expectNoBreak(name, cpu, 0);
		expectValue(name, "R0, the instructions that ran", static_cast<uint32_t>(cpu.r[0]), 2);
	};

	// 1. channel A: longword read at H'00123454
	caseBreak("channel A: longword read at H'00123454", OP_MOVL_LOAD, 0x00123454, 0xFFFFFFFFu, CMFCA);

	// 2. channel A: word read at H'00123456
	caseBreak("channel A: word read at H'00123456", OP_MOVW_LOAD, 0x00123456, 0xFFFFFFFFu, CMFCA);

	// 3. channel A: byte read at H'00123456
	caseBreak("channel A: byte read at H'00123456", OP_MOVB_LOAD, 0x00123456, 0xFFFFFFFFu, CMFCA);

	// 4. channel A: byte read at H'00123457 does not match
	caseNoBreak("channel A: byte read at H'00123457 does not match", OP_MOVB_LOAD, 0x00123457, 0xFFFFFFFFu);

	// 5. channel A: word read at H'00123454 does not match
	caseNoBreak("channel A: word read at H'00123454 does not match", OP_MOVW_LOAD, 0x00123454, 0xFFFFFFFFu);

	// 6. channel A: longword read at H'00123458 does not match
	caseNoBreak("channel A: longword read at H'00123458 does not match", OP_MOVL_LOAD, 0x00123458, 0xFFFFFFFFu);

	// 7. channel A: a write at H'00123454 is not a read
	caseNoBreak("channel A: a write at H'00123454 is not a read", OP_MOVL_STORE, 0x00123454, 0);

	// 8. channel B: H'A512 written as word at H'000ABC00
	caseBreak("channel B: H'A512 written as word at H'000ABC00", OP_MOVW_STORE, 0x000ABC00, 0xA512, CMFCB);

	// 9. channel B: H'A512 written as word at H'000ABCFE
	caseBreak("channel B: H'A512 written as word at H'000ABCFE", OP_MOVW_STORE, 0x000ABCFE, 0xA512, CMFCB);

	// 10. channel B: H'A513 written as word does not match the data
	caseNoBreak("channel B: H'A513 written as word does not match the data", OP_MOVW_STORE, 0x000ABC00, 0xA513);

	// 11. channel B: H'0000A512 written as longword is not a word
	caseNoBreak("channel B: H'0000A512 written as longword is not a word", OP_MOVL_STORE, 0x000ABC00, 0x0000A512);

	// 12. channel B: H'A512 written as word at H'000ABD00, out of the mask
	caseNoBreak("channel B: H'A512 written as word at H'000ABD00, out of the mask", OP_MOVW_STORE, 0x000ABD00, 0xA512);

	// 13. channel B: H'A512 read as word is not a write
	{
		saturn::Sh2 cpu(bus, "master");
		fresh(bus, cpu);
		bus.writeWord(0x000ABC00, 0xA512);
		code(bus, CODE, {OP_MOVW_LOAD, OP_ADD1, OP_ADD1});
		cpu.r[1] = static_cast<int32_t>(0x000ABC00);
		ubcSet(cpu, EXAMPLE_BARA, EXAMPLE_BAMRA, EXAMPLE_BBRA,
			EXAMPLE_BARB, EXAMPLE_BAMRB, EXAMPLE_BBRB, EXAMPLE_BDRB, EXAMPLE_BDMRB, EXAMPLE_BRCR);
		for(int i = 0; i < 3; i++) cpu.step();
		expectNoBreak("channel B: H'A512 read as word is not a write", cpu, 0);
		expectValue("channel B: H'A512 read as word is not a write", "R0, the instructions that ran", static_cast<uint32_t>(cpu.r[0]), 2);
	}

	// 14. Two stages in one block: a data access break with the mask at 15 waits (6.3.1 item 3, p. 120).
	{
		saturn::Sh2 cpu(bus, "master");
		fresh(bus, cpu);
		code(bus, CODE, {OP_MOVL_STORE, OP_ADD1, OP_ADD1, OP_LDC_R4_SR, OP_ADD1, OP_ADD1, OP_ADD1, OP_ADD1});
		cpu.sr = SR_MASKED;
		cpu.r[1] = static_cast<int32_t>(DATA);
		cpu.r[4] = static_cast<int32_t>(SR0);
		// Channel A: CPU, data access, write, any size, at DATA.
		ubcSet(cpu, DATA, 0, 0x0068, 0, 0, 0, 0, 0, 0x1000);
		// Stage "mask 15: the write matches, the flag is set and the break waits": 3 steps.
		for(int i = 0; i < 3; i++) cpu.step();
		expectNoBreak("mask 15: the write matches, the flag is set and the break waits", cpu, CMFCA);
		expectValue("mask 15: the write matches, the flag is set and the break waits", "R0, the instructions that ran", static_cast<uint32_t>(cpu.r[0]), 2);
		// Stage "mask 15: the break is taken once LDC lowers the mask": runToBreak.
		// The stacked PC is CODE + 10: OP_LDC_R4_SR is at CODE + 6, and no interrupt is accepted before the instruction
		// after it has run (4.6.2 and table 4.10, p. 75; #149).
		runToBreak(cpu, 4);
		expectBreak("mask 15: the break is taken once LDC lowers the mask", cpu, bus, CODE + 10, SR0, CMFCA);
		expectValue("mask 15: the break is taken once LDC lowers the mask", "R0, the instructions that ran", static_cast<uint32_t>(cpu.r[0]), 3);
	}

	// 15. "the stacking of exception handling is a data access" (6.3.3 item 1, p. 121).
	{
		saturn::Sh2 cpu(bus, "master");
		fresh(bus, cpu);
		code(bus, CODE, {OP_TRAPA_32, OP_NOP, OP_NOP, OP_NOP});
		// The break is on the longword where TRAPA stacks SR: STACK - 4.
		ubcSet(cpu, STACK - 4, 0, 0x0068, 0, 0, 0, 0, 0, 0x1000);
		runToBreak(cpu, 4);
		// TRAPA stacks SR at STACK - 4 and its return PC (CODE + 2) at STACK - 8 and goes to TRAP_HANDLER;
		// the user break is taken before the trap handler's first instruction, stacking SR at STACK - 12 and
		// the PC (TRAP_HANDLER) at STACK - 16.
		const char* name = "the stacking of exception handling is a data access";
		expectValue(name, "the PC in the user break's handler", inHandler(cpu) ? 1 : 0, 1);
		expectValue(name, "R15", static_cast<uint32_t>(cpu.r[15]), STACK - 16);
		expectValue(name, "the PC stacked: the trap handler's first instruction", bus.readLong(STACK - 16), TRAP_HANDLER);
		expectValue(name, "the SR stacked", bus.readLong(STACK - 12), SR0);
		expectValue(name, "TRAPA's own return PC", bus.readLong(STACK - 8), CODE + 2);
		expectValue(name, "BRCR's flags", cpu.readWord(BRCR) & FLAGS, CMFCA);
	}
}

// ---- Break on a DMAC cycle: 6.3.6's example (p. 125) ----
static void dmacByte(saturn::Sh2& cpu, uint32_t from, uint32_t to)
{
	cpu.writeLong(SAR0, from);
	cpu.writeLong(DAR0, to);
	cpu.writeLong(TCR0, 1);
	cpu.writeLong(DMAOR, DMAOR_DME);
	cpu.writeLong(CHCR0, CHCR_BYTE_AUTO);
}

void casesDmac(FlatBus& bus)
{
	// 6.3.6, example (p. 125): the registers of "Break on DMAC Data Access Cycle"
	constexpr uint32_t EXAMPLE_BARA = 0x00314156;
	constexpr uint32_t EXAMPLE_BAMRA = 0x00000000;
	constexpr uint32_t EXAMPLE_BBRA = 0x0094;
	constexpr uint32_t EXAMPLE_BARB = 0x00055555;
	constexpr uint32_t EXAMPLE_BAMRB = 0x00000000;
	constexpr uint32_t EXAMPLE_BBRB = 0x00A9;
	constexpr uint32_t EXAMPLE_BDRB = 0x00007878;
	constexpr uint32_t EXAMPLE_BDMRB = 0x00000F0F;
	constexpr uint32_t EXAMPLE_BRCR = 0x1008;
	constexpr uint32_t DEST = 0x00055555;

	{
		// 6.3.6, p. 125: channel B writes H'7A as byte at H'00055555; the data matches H'7*
		saturn::Sh2 cpu(bus, "master");
		fresh(bus, cpu);
		fill(bus, CODE, OP_ADD1, 8);
		bus.writeByte(DATA, 0x7A);
		ubcSet(cpu, EXAMPLE_BARA, EXAMPLE_BAMRA, EXAMPLE_BBRA, EXAMPLE_BARB, EXAMPLE_BAMRB, EXAMPLE_BBRB, EXAMPLE_BDRB, EXAMPLE_BDMRB, EXAMPLE_BRCR);
		dmacByte(cpu, DATA, DEST);
		runToBreak(cpu, 2);
		expectBreak("channel B: the DMAC writes H'7A as byte at H'00055555", cpu, bus, CODE, SR0, CMFPB);
		expectValue("channel B: the DMAC writes H'7A as byte at H'00055555", "the byte the DMAC moved", static_cast<uint32_t>(bus.readByte(DEST)), 0x7A);
		expectValue("channel B: the DMAC writes H'7A as byte at H'00055555", "R0, the instructions that ran", static_cast<uint32_t>(cpu.r[0]), 0);
	}
	{
		// 6.3.6, p. 125: channel B writes H'6A, which the data does not match
		saturn::Sh2 cpu(bus, "master");
		fresh(bus, cpu);
		fill(bus, CODE, OP_ADD1, 8);
		bus.writeByte(DATA, 0x6A);
		ubcSet(cpu, EXAMPLE_BARA, EXAMPLE_BAMRA, EXAMPLE_BBRA, EXAMPLE_BARB, EXAMPLE_BAMRB, EXAMPLE_BBRB, EXAMPLE_BDRB, EXAMPLE_BDMRB, EXAMPLE_BRCR);
		dmacByte(cpu, DATA, DEST);
		for(int i = 0; i < 4; i++) cpu.step();
		expectNoBreak("channel B: the DMAC writes H'6A, which the data does not match", cpu, 0);
		expectValue("channel B: the DMAC writes H'6A, which the data does not match", "the byte the DMAC moved", static_cast<uint32_t>(bus.readByte(DEST)), 0x6A);
		expectValue("channel B: the DMAC writes H'6A, which the data does not match", "R0, the instructions that ran", static_cast<uint32_t>(cpu.r[0]), 4);
	}
	{
		// 6.3.6, p. 125: channel B writes H'7A at H'00055554, another address
		saturn::Sh2 cpu(bus, "master");
		fresh(bus, cpu);
		fill(bus, CODE, OP_ADD1, 8);
		bus.writeByte(DATA, 0x7A);
		ubcSet(cpu, EXAMPLE_BARA, EXAMPLE_BAMRA, EXAMPLE_BBRA, EXAMPLE_BARB, EXAMPLE_BAMRB, EXAMPLE_BBRB, EXAMPLE_BDRB, EXAMPLE_BDMRB, EXAMPLE_BRCR);
		dmacByte(cpu, DATA, 0x00055554);
		for(int i = 0; i < 4; i++) cpu.step();
		expectNoBreak("channel B: the DMAC writes H'7A at H'00055554, another address", cpu, 0);
		expectValue("channel B: the DMAC writes H'7A at H'00055554, another address", "R0, the instructions that ran", static_cast<uint32_t>(cpu.r[0]), 4);
	}
	{
		// 6.3.6, p. 125: channel A reads H'00314156 and fetches no instruction
		saturn::Sh2 cpu(bus, "master");
		fresh(bus, cpu);
		fill(bus, CODE, OP_ADD1, 8);
		ubcSet(cpu, EXAMPLE_BARA, EXAMPLE_BAMRA, EXAMPLE_BBRA, EXAMPLE_BARB, EXAMPLE_BAMRB, EXAMPLE_BBRB, EXAMPLE_BDRB, EXAMPLE_BDMRB, EXAMPLE_BRCR);
		dmacByte(cpu, EXAMPLE_BARA, DATA);
		for(int i = 0; i < 4; i++) cpu.step();
		expectNoBreak("channel A: the DMAC reads H'00314156 and fetches no instruction", cpu, 0);
		expectValue("channel A: the DMAC reads H'00314156 and fetches no instruction", "R0, the instructions that ran", static_cast<uint32_t>(cpu.r[0]), 4);
	}
	{
		// 6.3.6, p. 125: the CPU writing H'7A at H'00055555 is not a peripheral cycle
		saturn::Sh2 cpu(bus, "master");
		fresh(bus, cpu);
		code(bus, CODE, {OP_MOVB_STORE, OP_ADD1, OP_ADD1, OP_ADD1});
		cpu.r[1] = static_cast<int32_t>(DEST);
		cpu.r[3] = 0x7A;
		ubcSet(cpu, EXAMPLE_BARA, EXAMPLE_BAMRA, EXAMPLE_BBRA, EXAMPLE_BARB, EXAMPLE_BAMRB, EXAMPLE_BBRB, EXAMPLE_BDRB, EXAMPLE_BDMRB, EXAMPLE_BRCR);
		for(int i = 0; i < 3; i++) cpu.step();
		expectNoBreak("channel B: the CPU writing H'7A at H'00055555 is not a peripheral cycle", cpu, 0);
		expectValue("channel B: the CPU writing H'7A at H'00055555 is not a peripheral cycle", "R0, the instructions that ran", static_cast<uint32_t>(cpu.r[0]), 2);
	}
}

// ---- The registers, the reset and the compatible mode ----
void casesRegisters(FlatBus& bus)
{
	// 6.2.3, p. 112: BBRA's bits 15-8 are reserved; 6.2.9, pp. 116-119: BRCR's bits 11, 9, 8, 5, 1 and 0 are reserved.
	{
		saturn::Sh2 cpu(bus, "master");
		fresh(bus, cpu);
		const char* name = "the reserved bits read 0";
		ubcSet(cpu, 0x00070000, 0, 0, 0x00070000, 0, 0, 0, 0, 0);
		cpu.writeWord(BBRA, 0xFFFF);
		cpu.writeWord(BBRB, 0xFFFF);
		cpu.writeWord(BRCR, 0xFFFF);
		expectValue(name, "BBRA", cpu.readWord(BBRA), 0x00FF);
		expectValue(name, "BBRB", cpu.readWord(BBRB), 0x00FF);
		expectValue(name, "BRCR", cpu.readWord(BRCR), 0xF4DC);
		expectNotTaken(name, cpu);
	}

	// table 6.1, p. 109: BARAH and BARAL have access size 16, and 32 together.
	{
		saturn::Sh2 cpu(bus, "master");
		fresh(bus, cpu);
		const char* name = "a pair of registers is one longword";
		struct RegVal
		{
			uint32_t reg;
			uint32_t value;
		};
		static constexpr RegVal regs[] =
		{
			{BARA, 0x12345678},
			{BAMRA, 0x9ABCDEF0},
			{BARB, 0x0FEDCBA9},
			{BAMRB, 0x87654321},
			{BDRB, 0x13579BDF},
			{BDMRB, 0x2468ACE0}
		};
		for(const RegVal& rv : regs)
		{
			cpu.writeLong(rv.reg, rv.value);
			expectValue(name, "readLong", cpu.readLong(rv.reg), rv.value);
			expectValue(name, "readWord high", cpu.readWord(rv.reg), rv.value >> 16);
			expectValue(name, "readWord low", cpu.readWord(rv.reg + 2), rv.value & 0xFFFF);
		}
		expectNotTaken(name, cpu);
	}

	// 6.3.1 item 5, p. 120: a flag stays until 0 is written to it.
	{
		saturn::Sh2 cpu(bus, "master");
		fresh(bus, cpu);
		const char* name = "a flag stays until 0 is written to it";
		code(bus, CODE, {OP_MOVL_STORE, OP_ADD1, OP_ADD1, OP_ADD1});
		cpu.r[1] = static_cast<int32_t>(DATA);
		ubcSet(cpu, DATA, 0, 0x0068, 0, 0, 0, 0, 0, 0x1000);
		runToBreak(cpu, 3);
		expectBreak(name, cpu, bus, CODE + 2, SR0, CMFCA);
		cpu.writeWord(BRCR, 0x1000);
		expectValue(name, "BRCR's flags after 0 is written", cpu.readWord(BRCR) & FLAGS, 0);
	}

	// 6.3.1 item 1, p. 120: no user break interrupt is generated if even one of the three groups is 00.
	{
		saturn::Sh2 cpu(bus, "master");
		fresh(bus, cpu);
		const char* name = "no break with the read/write group at 00";
		code(bus, CODE, {OP_MOVL_STORE, OP_ADD1, OP_ADD1, OP_ADD1});
		cpu.r[1] = static_cast<int32_t>(DATA);
		ubcSet(cpu, DATA, 0, 0x0060, 0, 0, 0, 0, 0, 0x1000);
		for(int i = 0; i < 3; i++) cpu.step();
		expectNoBreak(name, cpu, 0);
		expectValue(name, "R0, the instructions that ran", static_cast<uint32_t>(cpu.r[0]), 2);
	}
	{
		saturn::Sh2 cpu(bus, "master");
		fresh(bus, cpu);
		const char* name = "no break with the fetch/data group at 00";
		code(bus, CODE, {OP_MOVL_STORE, OP_ADD1, OP_ADD1, OP_ADD1});
		cpu.r[1] = static_cast<int32_t>(DATA);
		ubcSet(cpu, DATA, 0, 0x0048, 0, 0, 0, 0, 0, 0x1000);
		for(int i = 0; i < 3; i++) cpu.step();
		expectNoBreak(name, cpu, 0);
		expectValue(name, "R0, the instructions that ran", static_cast<uint32_t>(cpu.r[0]), 2);
	}
	{
		saturn::Sh2 cpu(bus, "master");
		fresh(bus, cpu);
		const char* name = "no break with the CPU/peripheral group at 00";
		code(bus, CODE, {OP_MOVL_STORE, OP_ADD1, OP_ADD1, OP_ADD1});
		cpu.r[1] = static_cast<int32_t>(DATA);
		ubcSet(cpu, DATA, 0, 0x0028, 0, 0, 0, 0, 0, 0x1000);
		for(int i = 0; i < 3; i++) cpu.step();
		expectNoBreak(name, cpu, 0);
		expectValue(name, "R0, the instructions that ran", static_cast<uint32_t>(cpu.r[0]), 2);
	}

	// table 6.1, p. 109: initial value H'0000.
	{
		saturn::Sh2 cpu(bus, "master");
		fresh(bus, cpu);
		const char* name = "a reset clears the registers";
		ubcSet(cpu, DATA, 0, 0x0068, DATA, 0, 0x0068, 0, 0, 0x1000);
		cpu.reset();
		expectValue(name, "BARA", cpu.readLong(BARA), 0);
		expectValue(name, "BBRA", cpu.readWord(BBRA), 0);
		expectValue(name, "BARB", cpu.readLong(BARB), 0);
		expectValue(name, "BBRB", cpu.readWord(BBRB), 0);
		expectValue(name, "BRCR", cpu.readWord(BRCR), 0);
		cpu.vbr = VBR_BASE;
		cpu.r[15] = static_cast<int32_t>(STACK);
		cpu.sr = SR0;
		cpu.pc = CODE;
		cpu.r[0] = 0;
		cpu.r[1] = static_cast<int32_t>(DATA);
		code(bus, CODE, {OP_MOVL_STORE, OP_ADD1, OP_ADD1, OP_ADD1});
		for(int i = 0; i < 3; i++) cpu.step();
		expectNoBreak(name, cpu, 0);
		expectValue(name, "R0, the instructions that ran", static_cast<uint32_t>(cpu.r[0]), 2);
	}

	// 6.3.8 item 1, p. 127: UMD = 0; the instruction fetch cycle comes before execution and flags are left unchanged.
	{
		saturn::Sh2 cpu(bus, "master");
		fresh(bus, cpu);
		const char* name = "compatible mode: the fetch break is before execution and sets no flag";
		fill(bus, CODE, OP_ADD1, 8);
		ubcSet(cpu, CODE + 4, 0, 0x0054, 0, 0, 0, 0, 0, 0x0400);
		runToBreak(cpu, 4);
		expectBreak(name, cpu, bus, CODE + 4, SR0, 0);
		expectValue(name, "R0, the instructions that ran", static_cast<uint32_t>(cpu.r[0]), 2);
	}

	// table 6.4, p. 127: the address is always compared using all 32 bits.
	{
		saturn::Sh2 cpu(bus, "master");
		fresh(bus, cpu);
		const char* name = "compatible mode: a longword read at H'00123454 does not match H'00123456";
		constexpr uint32_t EXAMPLE_ADDR = 0x00123454;
		constexpr uint32_t UBC_ADDR = 0x00123456;
		code(bus, CODE, {OP_MOVL_LOAD, OP_ADD1, OP_ADD1, OP_ADD1});
		cpu.r[1] = static_cast<int32_t>(EXAMPLE_ADDR);
		ubcSet(cpu, UBC_ADDR, 0, 0x0064, 0, 0, 0, 0, 0, 0x0000);
		for(int i = 0; i < 3; i++) cpu.step();
		expectNoBreak(name, cpu, 0);
		expectValue(name, "R0, the instructions that ran", static_cast<uint32_t>(cpu.r[0]), 2);
	}

	// 6.3.8 item 1, p. 127: a word read at the UBC's address breaks, with no flag.
	{
		saturn::Sh2 cpu(bus, "master");
		fresh(bus, cpu);
		const char* name = "compatible mode: a word read at H'00123456 breaks, with no flag";
		constexpr uint32_t EXAMPLE_ADDR = 0x00123456;
		code(bus, CODE, {OP_MOVW_LOAD, OP_ADD1, OP_ADD1, OP_ADD1});
		cpu.r[1] = static_cast<int32_t>(EXAMPLE_ADDR);
		ubcSet(cpu, EXAMPLE_ADDR, 0, 0x0064, 0, 0, 0, 0, 0, 0x0000);
		runToBreak(cpu, 3);
		expectBreak(name, cpu, bus, CODE + 2, SR0, 0);
		expectValue(name, "R0, the instructions that ran", static_cast<uint32_t>(cpu.r[0]), 0);
	}

	// 6.3.8 item 1: only table 6.2's registers, channel A's, are valid.
	{
		saturn::Sh2 cpu(bus, "master");
		fresh(bus, cpu);
		const char* name = "compatible mode: channel B's registers are not valid";
		fill(bus, CODE, OP_ADD1, 8);
		ubcSet(cpu, 0, 0, 0, CODE + 4, 0, 0x0054, 0, 0, 0x0000);
		for(int i = 0; i < 6; i++) cpu.step();
		expectNoBreak(name, cpu, 0);
		expectValue(name, "R0, the instructions that ran", static_cast<uint32_t>(cpu.r[0]), 6);
	}
}

// ---- The translated blocks (cheviman/saturn-recomp#4, #74): the same breaks inside a block, the interpreter as the control ----

// BBRA's conditions of these cases (6.2.3, pp. 112-113): CPA0 the CPU's cycles, IDA0 a fetch or IDA1 a data
// access, RWA0 read or RWA1 write, SZA 00 any size, 10 word.
constexpr uint32_t BBR_CPU_FETCH_READ = 0x0054;
constexpr uint32_t BBR_CPU_DATA_READ = 0x0064;
constexpr uint32_t BBR_CPU_DATA_WRITE_WORD = 0x006A;
// BRCR (6.2.9, pp. 117-118): UMD, the SH7604 mode, with channel A's fetch break before the instruction; with
// PCBA too, after it.
constexpr uint32_t BRCR_BEFORE = 0x1000;
constexpr uint32_t BRCR_AFTER = 0x1400;
constexpr uint32_t CODE_SLOT = CODE + 4;        // the delay slot of the BRA at CODE + 2
constexpr uint32_t CODE_TARGET = CODE + 10;     // that BRA's target: CODE + 2 + 4 + 2 x 2
constexpr uint32_t DATA_WORD = 0x000ABC00;      // a word of 6.3.6's channel B range (p. 125), here with no mask
constexpr uint32_t DATA_WORD_VALUE = 0xA512;    // that example's BDRB
constexpr int32_t STEPS_MAX = 16;               // more than any case below runs
constexpr size_t CASE_NAME_SIZE = 160;          // a case's name with its path's in front

// The blocks, written as sh2c writes them (recomp/sh2c/sh2c.cpp): one SH2_BLOCK_STEP per instruction with the
// handler sh2-ops.def gives its code, a BRA ending its block, its slot not one of the block's instructions.

// CODE: ADD #1,R0 eight times.
int32_t blockAdds(saturn::Sh2& cpu, int32_t steps)
{
	int32_t done = 0;
	SH2_BLOCK_STEP(CODE + 0x0, OP_ADD1, opAddImm)
	SH2_BLOCK_STEP(CODE + 0x2, OP_ADD1, opAddImm)
	SH2_BLOCK_STEP(CODE + 0x4, OP_ADD1, opAddImm)
	SH2_BLOCK_STEP(CODE + 0x6, OP_ADD1, opAddImm)
	SH2_BLOCK_STEP(CODE + 0x8, OP_ADD1, opAddImm)
	SH2_BLOCK_STEP(CODE + 0xA, OP_ADD1, opAddImm)
	SH2_BLOCK_STEP(CODE + 0xC, OP_ADD1, opAddImm)
	SH2_BLOCK_STEP(CODE + 0xE, OP_ADD1, opAddImm)
	return done;
}

// CODE: ADD #1,R0; BRA to CODE_TARGET, its slot at CODE_SLOT.
int32_t blockBra(saturn::Sh2& cpu, int32_t steps)
{
	int32_t done = 0;
	SH2_BLOCK_STEP(CODE + 0x0, OP_ADD1, opAddImm)
	SH2_BLOCK_STEP(CODE + 0x2, OP_BRA_PLUS_8, opBra)
	return done;
}

// CODE: MOV.L @R1,R2, then ADD #1,R0 three times.
int32_t blockLoad(saturn::Sh2& cpu, int32_t steps)
{
	int32_t done = 0;
	SH2_BLOCK_STEP(CODE + 0x0, OP_MOVL_LOAD, opMovLLoad)
	SH2_BLOCK_STEP(CODE + 0x2, OP_ADD1, opAddImm)
	SH2_BLOCK_STEP(CODE + 0x4, OP_ADD1, opAddImm)
	SH2_BLOCK_STEP(CODE + 0x6, OP_ADD1, opAddImm)
	return done;
}

// CODE: MOV.W R3,@R1, then ADD #1,R0 three times.
int32_t blockStore(saturn::Sh2& cpu, int32_t steps)
{
	int32_t done = 0;
	SH2_BLOCK_STEP(CODE + 0x0, OP_MOVW_STORE, opMovWStore)
	SH2_BLOCK_STEP(CODE + 0x2, OP_ADD1, opAddImm)
	SH2_BLOCK_STEP(CODE + 0x4, OP_ADD1, opAddImm)
	SH2_BLOCK_STEP(CODE + 0x6, OP_ADD1, opAddImm)
	return done;
}

// Runs as a caller of translated code does (sh2-block.h): the block where the PC is its first instruction, and
// step() where the block stopped; with no block, step() alone, the interpreter. Until the PC is in the user
// break's handler, `STEPS_MAX` steps at the most.
void runTo(saturn::Sh2& cpu, saturn::Sh2BlockFn block)
{
	int32_t left = STEPS_MAX;
	while(left > 0 && !inHandler(cpu))
	{
		const int32_t ran = (block && cpu.pc == CODE) ? block(cpu, left) : cpu.step();
		left -= ran > 0 ? ran : 1;
	}
}

void casesTranslated(FlatBus& bus)
{
	// Each case twice: through step() (the control: the same path casesFetch and casesData measure) and through
	// the block, with the same expected values, written from the manual.
	struct Path { const char* name; bool translated; };
	const Path paths[] = { { "interpreter", false }, { "translated", true } };
	char name[CASE_NAME_SIZE];

	for(const Path& p : paths)
	{
		// A fetch break before the instruction at CODE + 4 (6.3.5 item 1, p. 122): taken before it runs, with
		// CODE + 4 stacked; two ADDs ran.
		{
			saturn::Sh2 cpu(bus, "master");
			fresh(bus, cpu);
			fill(bus, CODE, OP_ADD1, 8);
			ubcSet(cpu, CODE + 4, 0, BBR_CPU_FETCH_READ, 0, 0, 0, 0, 0, BRCR_BEFORE);
			runTo(cpu, p.translated ? blockAdds : nullptr);
			std::snprintf(name, sizeof name, "%s: a fetch break before CODE + 4, inside the block", p.name);
			expectBreak(name, cpu, bus, CODE + 4, SR0, CMFCA);
			expectValue(name, "R0, the instructions that ran", static_cast<uint32_t>(cpu.r[0]), 2);
		}

		// A fetch break after the instruction at CODE + 4 (6.3.5 item 2, p. 122): taken at the next boundary,
		// with CODE + 6 stacked; three ADDs ran.
		{
			saturn::Sh2 cpu(bus, "master");
			fresh(bus, cpu);
			fill(bus, CODE, OP_ADD1, 8);
			ubcSet(cpu, CODE + 4, 0, BBR_CPU_FETCH_READ, 0, 0, 0, 0, 0, BRCR_AFTER);
			runTo(cpu, p.translated ? blockAdds : nullptr);
			std::snprintf(name, sizeof name, "%s: a fetch break after CODE + 4, inside the block", p.name);
			expectBreak(name, cpu, bus, CODE + 6, SR0, CMFCA);
			expectValue(name, "R0, the instructions that ran", static_cast<uint32_t>(cpu.r[0]), 3);
		}

		// The delay slot's fetch (6.3.2 item 3, p. 121), the slot run by the BRA's handler: the break comes before
		// the branch's target, which is stacked; the ADD before the BRA and the slot's ran.
		{
			saturn::Sh2 cpu(bus, "master");
			fresh(bus, cpu);
			code(bus, CODE, {OP_ADD1, OP_BRA_PLUS_8, OP_ADD1, OP_ADD1, OP_ADD1, OP_ADD1, OP_ADD1, OP_ADD1});
			ubcSet(cpu, CODE_SLOT, 0, BBR_CPU_FETCH_READ, 0, 0, 0, 0, 0, BRCR_BEFORE);
			runTo(cpu, p.translated ? blockBra : nullptr);
			std::snprintf(name, sizeof name, "%s: a delay slot's fetch, the slot run by the block's BRA", p.name);
			expectBreak(name, cpu, bus, CODE_TARGET, SR0, CMFCA);
			expectValue(name, "R0, the instructions that ran", static_cast<uint32_t>(cpu.r[0]), 2);
		}

		// A data read by the MOV.L handler (6.3.3, p. 121; the stacked PC is the next instruction's, 6.3.5 item 3,
		// p. 122): no ADD ran.
		{
			saturn::Sh2 cpu(bus, "master");
			fresh(bus, cpu);
			code(bus, CODE, {OP_MOVL_LOAD, OP_ADD1, OP_ADD1, OP_ADD1});
			cpu.r[1] = static_cast<int32_t>(DATA);
			ubcSet(cpu, DATA, 0, BBR_CPU_DATA_READ, 0, 0, 0, 0, 0, BRCR_BEFORE);
			runTo(cpu, p.translated ? blockLoad : nullptr);
			std::snprintf(name, sizeof name, "%s: a data read by the MOV.L handler", p.name);
			expectBreak(name, cpu, bus, CODE + 2, SR0, CMFCA);
			expectValue(name, "R0, the instructions that ran", static_cast<uint32_t>(cpu.r[0]), 0);
		}

		// A data write by the MOV.W handler on channel B, with its data condition (6.3.6's example, p. 125): the
		// value written is compared too.
		{
			saturn::Sh2 cpu(bus, "master");
			fresh(bus, cpu);
			code(bus, CODE, {OP_MOVW_STORE, OP_ADD1, OP_ADD1, OP_ADD1});
			cpu.r[1] = static_cast<int32_t>(DATA_WORD);
			cpu.r[3] = static_cast<int32_t>(DATA_WORD_VALUE);
			ubcSet(cpu, 0, 0, 0, DATA_WORD, 0, BBR_CPU_DATA_WRITE_WORD, DATA_WORD_VALUE, 0, BRCR_BEFORE);
			runTo(cpu, p.translated ? blockStore : nullptr);
			std::snprintf(name, sizeof name, "%s: a data write by the MOV.W handler, with channel B's data", p.name);
			expectBreak(name, cpu, bus, CODE + 2, SR0, CMFCB);
			expectValue(name, "R0, the instructions that ran", static_cast<uint32_t>(cpu.r[0]), 0);
		}
	}
}

}

int main()
{
	std::setvbuf(stdout, nullptr, _IONBF, 0);
	FlatBus& bus = theBus();
	casesFetch(bus);
	casesData(bus);
	casesDmac(bus);
	casesRegisters(bus);
	casesTranslated(bus);
	std::printf("%d checks, %d failed\n", g_checks, g_failures);
	return g_failures ? 1 : 0;
}
