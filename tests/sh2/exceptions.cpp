/**
 *    Name:         exceptions.cpp
 *    Description:  The native SH-2's exceptions of a program's error (#72): address errors of the CPU
 *                  (vector 9) and of the DMAC (vector 10), general (4) and slot (6) illegal instructions,
 *                  each checked for the vector taken, the SR and PC stacked, R15 after and SR after, with
 *                  controls where table 4.6 says "None (normal)"; then every one of the 65,536 codes, alone
 *                  and in a delay slot, against the manual's instruction codes (sh7604_codes.h). The expected
 *                  values are written from the SH7604 hardware manual, section 4, not read from the emulator.
 *                  It builds against the core before #72 too, and fails there: that is the control. Since #162 and
 *                  #164 the address errors expect what the console measured (#161's disc, docs/decisions.md).
 *    Version:      0.2.0
 *    Created:      22-11-2026
 *    Modified:     23-11-2026
 *    Author:       Sebastian Toyos
 */
#include "bus.h"
#include "sh2/sh2.h"
#include "sh7604_codes.h"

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

// The core before #72 has no alerts; this sets them off where they exist, so the same file builds against both.
template<typename T> auto quietImpl(T& c, int) -> decltype(c.alertIllegal = T::Alert::Off, void())
{
	c.alertIllegal = T::Alert::Off;
	c.alertAddressError = T::Alert::Off;
}
template<typename T> void quietImpl(T&, long) {}
template<typename T> void quiet(T& c) { quietImpl(c, 0); }

constexpr uint32_t CODE = 0x1000;     // where each case's code starts
constexpr uint32_t TARGET = 0x1100;   // a branch target
constexpr uint32_t DATA = 0x3000;     // aligned data
constexpr uint32_t STACK = 0x8000;    // R15 before each case, a multiple of four (4.8.1, p. 76)
constexpr uint32_t VBR_BASE = 0x400;  // VBR, a multiple of four (4.8.2, p. 76)
// IMASK 5 and T = 1. An address error or illegal instruction exception leaves I3-I0 as they are (4.1.2 item 2,
// p. 66), so SR after must still be this.
constexpr uint32_t SR0 = 0x00000051;
constexpr uint32_t SR_T = 0x1;

// Vector numbers, table 4.3 (p. 67).
constexpr uint32_t VEC_GENERAL_ILLEGAL = 4;
constexpr uint32_t VEC_SLOT_ILLEGAL = 6;
constexpr uint32_t VEC_CPU_ADDRESS_ERROR = 9;
constexpr uint32_t VEC_DMA_ADDRESS_ERROR = 10;
constexpr uint32_t VECTORS[] = {VEC_GENERAL_ILLEGAL, VEC_SLOT_ILLEGAL, VEC_CPU_ADDRESS_ERROR, VEC_DMA_ADDRESS_ERROR};

// Each vector's handler: three NOPs, 16 bytes apart.
constexpr uint32_t HANDLER_BASE = 0x2000;
constexpr uint32_t HANDLER_STRIDE = 0x10;
constexpr uint32_t handler(uint32_t v) { return HANDLER_BASE + v * HANDLER_STRIDE; }

constexpr uint16_t OP_NOP = 0x0009;
constexpr uint16_t OP_UNDEFINED = 0xFFFF;    // row 1111 of table 2.18 (p. 44) holds no instruction
constexpr uint16_t OP_MOVW_LOAD = 0x6011;    // MOV.W @R1,R0
constexpr uint16_t OP_MOVW_STORE = 0x2101;   // MOV.W R0,@R1
constexpr uint16_t OP_MOVL_LOAD = 0x6012;    // MOV.L @R1,R0
constexpr uint16_t OP_MOVL_STORE = 0x2102;   // MOV.L R0,@R1
constexpr uint16_t OP_MOVB_LOAD = 0x6010;    // MOV.B @R1,R0
constexpr uint16_t OP_MOVB_STORE = 0x2100;   // MOV.B R0,@R1
constexpr uint16_t OP_TAS = 0x411B;          // TAS.B @R1
constexpr uint16_t OP_JMP = 0x412B;          // JMP @R1
constexpr uint16_t OP_JSR = 0x410B;          // JSR @R1
constexpr uint16_t OP_RTS = 0x000B;          // RTS
constexpr uint16_t OP_BRAF = 0x0123;         // BRAF R1
constexpr uint16_t OP_BSRF = 0x0103;         // BSRF R1
constexpr uint16_t OP_ADD1 = 0x7001;         // ADD #1,R0
constexpr uint16_t OP_MOVL_PC = 0xD040;      // MOV.L @(0x40 x 4,PC),R0
// BRA, BSR, BT/S and BF/S from CODE to TARGET: CODE + 4 + 0x7E x 2 = TARGET.
constexpr uint16_t OP_BRA_TARGET = 0xA07E;
constexpr uint16_t OP_BSR_TARGET = 0xB07E;
constexpr uint16_t OP_BTS_TARGET = 0x8D7E;
constexpr uint16_t OP_BFS_TARGET = 0x8F7E;
constexpr uint32_t BRANCH_PC_OFFSET = 4;     // a branch's displacement counts from its address + 4
constexpr uint32_t LATE_NOPS = 3;            // NOPs after CODE and from TARGET: room for the latest error (#162)

// Cache partitions by A31-A29 (table 8.2, p. 216): purge 010, address array 011, data array 110, I/O 111,
// cache-through 001.
constexpr uint32_t IN_PURGE = 0x40003000;
constexpr uint32_t IN_ADDRESS_ARRAY = 0x60003000;
constexpr uint32_t IN_DATA_ARRAY = 0xC0000100;
constexpr uint32_t IN_IO = 0xE0003000;
constexpr uint32_t IN_CACHE_THROUGH = 0x20003000;
// Code just below the purge and address array partitions, so a PC-relative read crosses into them:
// (0x3FFFFF00 & ~3) + 4 + 0x40 x 4 = 0x40000004.
constexpr uint32_t CODE_BELOW_PURGE = 0x3FFFFF00;
constexpr uint32_t CODE_BELOW_ADDRESS_ARRAY = 0x5FFFFF00;
// The on-chip peripheral modules (table 7.3, p. 135): bytes err in their upper half, longwords in their lower half.
constexpr uint32_t ONCHIP_LOW = 0xFFFFFE00;
constexpr uint32_t ONCHIP_LOW_LONG = 0xFFFFFE10;
constexpr uint32_t ONCHIP_HIGH = 0xFFFFFF00;
constexpr uint32_t ONCHIP_HIGH_BYTE = 0xFFFFFFF0;
constexpr uint32_t ONCHIP_HIGH_LONG = 0xFFFFFF80;
// The synchronous DRAM mode space, H'FFFF8000-H'FFFFBFFF (table 7.3): note 1 of table 4.6.
constexpr uint32_t SDRAM_MODE_ODD = 0xFFFF8001;
constexpr uint32_t SDRAM_MODE_HALF = 0xFFFF8002;

// DMAC registers (table 9.2, p. 235).
constexpr uint32_t SAR0 = 0xFFFFFF80;
constexpr uint32_t DAR0 = 0xFFFFFF84;
constexpr uint32_t TCR0 = 0xFFFFFF88;
constexpr uint32_t CHCR0 = 0xFFFFFF8C;
constexpr uint32_t SAR1 = 0xFFFFFF90;
constexpr uint32_t DAR1 = 0xFFFFFF94;
constexpr uint32_t TCR1 = 0xFFFFFF98;
constexpr uint32_t CHCR1 = 0xFFFFFF9C;
constexpr uint32_t DMAOR = 0xFFFFFFB0;
// DM = 01 and SM = 01 (increment), TS = 01 (word), AR = 1 (auto-request), DE = 1 (9.2.4, pp. 237-240).
constexpr uint32_t CHCR_WORD_AUTO = 0x5601;
constexpr uint32_t CHCR_TE = 0x2;            // bit 1, transfer end
constexpr uint32_t DMAOR_DME = 0x1;          // 9.2.7, p. 243
constexpr uint32_t DMAOR_AE = 0x4;           // bit 2, address error
constexpr uint32_t DMA_DST0 = 0x4000;
constexpr uint32_t DMA_DST1 = 0x5000;
constexpr uint32_t DMA_COUNT = 4;
constexpr uint32_t WORD = 2;

// Where an instruction with these registers can write, for the light reset of the 65,536-code loops:
// @(disp,GBR) reaches DATA + 255 x 4, @-Rn DATA - 4, the stacking STACK - 8.
constexpr uint32_t DATA_REACH = 0x400;
constexpr uint32_t STACK_REACH = 0x100;
constexpr uint32_t ALL_CODES = 0x10000;
constexpr int SHOWN_MAX = 20;

void put16(FlatBus& bus, uint32_t addr, uint16_t v)
{
	bus.ram[addr & 0xFFFFF] = static_cast<uint8_t>(v >> 8);
	bus.ram[(addr + 1) & 0xFFFFF] = static_cast<uint8_t>(v);
}

void put32(FlatBus& bus, uint32_t addr, uint32_t v)
{
	put16(bus, addr, static_cast<uint16_t>(v >> 16));
	put16(bus, addr + 2, static_cast<uint16_t>(v));
}

uint32_t get32(FlatBus& bus, uint32_t addr)
{
	return bus.readLong(addr);
}

// The registers, the vector table, the handlers and the NOPs around the code; memory as it was zeroed.
void prepare(FlatBus& bus, saturn::Sh2& cpu)
{
	quiet(cpu);
	cpu.pc = CODE;
	cpu.r[0] = 0;
	for(int i = 1; i < 15; i++)
		cpu.r[i] = static_cast<int32_t>(DATA);
	cpu.r[15] = static_cast<int32_t>(STACK);
	cpu.vbr = VBR_BASE;
	cpu.sr = SR0;
	cpu.gbr = DATA;
	cpu.pr = TARGET;
	for(uint32_t v : VECTORS)
	{
		put32(bus, VBR_BASE + v * 4, handler(v));
		put16(bus, handler(v), OP_NOP);
		put16(bus, handler(v) + 2, OP_NOP);
		put16(bus, handler(v) + 4, OP_NOP);
	}
	// The instructions a late address error lets complete (#162: up to two after the faulting one, or after
	// a delay slot) are NOPs.
	for(uint32_t i = 1; i <= LATE_NOPS; i++)
		put16(bus, CODE + 2 * i, OP_NOP);
	for(uint32_t i = 0; i < LATE_NOPS; i++)
		put16(bus, TARGET + 2 * i, OP_NOP);
}

void setup(FlatBus& bus, saturn::Sh2& cpu)
{
	bus.ram.fill(0);
	prepare(bus, cpu);
}

// Zeroes only where one instruction can have written, then prepares: for the 2 x 65,536 runs.
void lightSetup(FlatBus& bus, saturn::Sh2& cpu)
{
	for(uint32_t a = DATA - DATA_REACH; a < DATA + DATA_REACH; a++)
		bus.ram[a] = 0;
	for(uint32_t a = STACK - STACK_REACH; a < STACK + STACK_REACH; a++)
		bus.ram[a] = 0;
	prepare(bus, cpu);
}

void steps(saturn::Sh2& cpu, int n)
{
	for(int i = 0; i < n; i++)
		cpu.step();
}

FlatBus& theBus()
{
	static FlatBus bus;   // 1 MB does not fit on the stack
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

// The exception was taken: the handler started (the step that takes an address error goes on to run the
// handler's first instruction, a NOP), SR was stacked first, at the higher address, and the PC below it (table
// 4.11, p. 76: SP points at the PC, the SR above it), and SR is as it was.
void expectException(const char* name, saturn::Sh2& cpu, FlatBus& bus, uint32_t vector, uint32_t savedPc,
	uint32_t r15Before = STACK, uint32_t srBefore = SR0)
{
	const uint32_t r15 = static_cast<uint32_t>(cpu.r[15]);
	const bool good = cpu.pc - handler(vector) <= 2 && r15 == r15Before - 8 && get32(bus, r15Before - 4) == srBefore &&
		get32(bus, r15Before - 8) == savedPc && cpu.sr == srBefore && !cpu.halted;
	char buf[200];
	std::snprintf(buf, sizeof buf, "vector %u, PC 0x%08X expected; pc=0x%08X r15=0x%08X stacked SR=0x%08X PC=0x%08X sr=0x%08X halted=%d",
		vector, savedPc, cpu.pc, r15, get32(bus, r15Before - 4), get32(bus, r15Before - 8), cpu.sr, cpu.halted ? 1 : 0);
	check(good, name, buf);
}

// No exception: the program went on, nothing was stacked.
void expectNone(const char* name, saturn::Sh2& cpu, uint32_t pcAfter)
{
	char buf[160];
	std::snprintf(buf, sizeof buf, "pc 0x%08X expected; pc=0x%08X r15=0x%08X halted=%d", pcAfter, cpu.pc,
		static_cast<uint32_t>(cpu.r[15]), cpu.halted ? 1 : 0);
	check(cpu.pc == pcAfter && static_cast<uint32_t>(cpu.r[15]) == STACK && !cpu.halted, name, buf);
}

// One instruction at CODE with R1 = r1, run for `n` steps.
void runOne(FlatBus& bus, saturn::Sh2& cpu, uint16_t op, uint32_t r1, int n)
{
	setup(bus, cpu);
	put16(bus, CODE, op);
	cpu.r[1] = static_cast<int32_t>(r1);
	steps(cpu, n);
}

// A delayed branch at CODE with `slot` in its delay slot, run for `n` steps.
void runBranch(FlatBus& bus, saturn::Sh2& cpu, uint16_t branch, uint16_t slot, int n)
{
	setup(bus, cpu);
	put16(bus, CODE, branch);
	put16(bus, CODE + 2, slot);
	steps(cpu, n);
}

}

int main()
{
	// Unbuffered: on the core before #72 the old illegal() dump can abort the process, and the lines already
	// printed must not be lost with it.
	std::setvbuf(stdout, nullptr, _IONBF, 0);
	FlatBus& bus = theBus();

	// ---- CPU address errors, vector 9, table 4.6 (p. 71) ----
	// The PC stacked is the instruction after the last one executed (table 4.11, p. 76), but the console
	// completes one more instruction after a faulting MOV, two after a write to the on-chip modules and after
	// a read in a delay slot, and none after TAS.B (#162, docs/decisions.md "The console answers the SH-2
	// exceptions disc"); this test's former expectation of table 4.11 alone was the native's mistake.
	{
		saturn::Sh2 cpu(bus, "master");
		runOne(bus, cpu, OP_MOVW_LOAD, DATA + 1, 3);
		expectException("AE: word read at an odd address", cpu, bus, VEC_CPU_ADDRESS_ERROR, CODE + 4);
	}
	{
		saturn::Sh2 cpu(bus, "master");
		runOne(bus, cpu, OP_MOVW_STORE, DATA + 1, 3);
		expectException("AE: word write at an odd address", cpu, bus, VEC_CPU_ADDRESS_ERROR, CODE + 4);
	}
	{
		const char* names[] = {"", "AE: longword read off a 4-byte boundary (+1)", "AE: longword read off a 4-byte boundary (+2)",
			"AE: longword read off a 4-byte boundary (+3)"};
		for(uint32_t off = 1; off <= 3; off++)
		{
			saturn::Sh2 cpu(bus, "master");
			runOne(bus, cpu, OP_MOVL_LOAD, DATA + off, 3);
			expectException(names[off], cpu, bus, VEC_CPU_ADDRESS_ERROR, CODE + 4);
		}
	}
	{
		saturn::Sh2 cpu(bus, "master");
		runOne(bus, cpu, OP_MOVL_STORE, DATA + 2, 3);
		expectException("AE: longword write off a 4-byte boundary", cpu, bus, VEC_CPU_ADDRESS_ERROR, CODE + 4);
	}
	{
		saturn::Sh2 cpu(bus, "master");
		runOne(bus, cpu, OP_MOVB_LOAD, ONCHIP_HIGH, 3);
		expectException("AE: byte read in H'FFFFFF00-H'FFFFFFFF", cpu, bus, VEC_CPU_ADDRESS_ERROR, CODE + 4);
	}
	{
		saturn::Sh2 cpu(bus, "master");
		runOne(bus, cpu, OP_MOVB_STORE, ONCHIP_HIGH_BYTE, 4);
		expectException("AE: byte write in H'FFFFFF00-H'FFFFFFFF, two instructions late", cpu, bus, VEC_CPU_ADDRESS_ERROR, CODE + 6);
	}
	{
		saturn::Sh2 cpu(bus, "master");
		runOne(bus, cpu, OP_MOVL_LOAD, ONCHIP_LOW_LONG, 3);
		expectException("AE: longword read in H'FFFFFE00-H'FFFFFEFF", cpu, bus, VEC_CPU_ADDRESS_ERROR, CODE + 4);
	}
	{
		constexpr uint32_t ONCHIP_SCI_TDR = 0xFFFFFE03;   // the SCI's TDR, a byte of the on-chip modules (table 7.3, p. 135)
		// TAS.B still sets T from the byte it read (the error waits for the instruction, 4.3.2): the partitions
		// read 0 here, so T stays 1; TDR is H'FF after a reset (13.2.4), so T ends at 0 and is stacked so.
		const struct { uint32_t addr; uint32_t sr; const char* name; } tas[] = {
			{IN_PURGE, SR0, "AE: TAS.B to the purge partition"},
			{IN_ADDRESS_ARRAY, SR0, "AE: TAS.B to the address array partition"},
			{IN_DATA_ARRAY, SR0, "AE: TAS.B to the data array partition"},
			{ONCHIP_SCI_TDR, SR0 & ~SR_T, "AE: TAS.B to an on-chip module register (H'FFFFFE03)"},
		};
		for(const auto& t : tas)
		{
			saturn::Sh2 cpu(bus, "master");
			runOne(bus, cpu, OP_TAS, t.addr, 2);
			expectException(t.name, cpu, bus, VEC_CPU_ADDRESS_ERROR, CODE + 2, STACK, t.sr);
		}
	}
	{
		saturn::Sh2 cpu(bus, "master");
		runOne(bus, cpu, OP_TAS, IN_IO, 2);
		char buf[120];
		std::snprintf(buf, sizeof buf, "pc=0x%08X r15=0x%08X halted=%d", cpu.pc, static_cast<uint32_t>(cpu.r[15]), cpu.halted ? 1 : 0);
		check(cpu.halted && cpu.pc == CODE && static_cast<uint32_t>(cpu.r[15]) == STACK,
			"TAS.B to the I/O partition outside the on-chip modules halts the CPU (#164)", buf);
	}
	{
		const struct { uint32_t code; const char* name; } pcrel[] = {
			{CODE_BELOW_PURGE, "AE: PC-relative read in the purge partition"},
			{CODE_BELOW_ADDRESS_ARRAY, "AE: PC-relative read in the address array partition"},
		};
		for(const auto& p : pcrel)
		{
			saturn::Sh2 cpu(bus, "master");
			setup(bus, cpu);
			cpu.pc = p.code;
			put16(bus, p.code, OP_MOVL_PC);
			put16(bus, p.code + 2, OP_NOP);
			put16(bus, p.code + 4, OP_NOP);
			steps(cpu, 3);
			expectException(p.name, cpu, bus, VEC_CPU_ADDRESS_ERROR, p.code + 4);
		}
	}
	{
		//? 4.3.2 says no more for a fetch: the address that could not be fetched is the instruction "to be
		//? executed" next. To be confirmed on the console (#72).
		saturn::Sh2 cpu(bus, "master");
		runOne(bus, cpu, OP_JMP, DATA + 1, 2);   // its delay slot is the NOP at CODE + 2
		expectException("AE: instruction fetch from an odd address", cpu, bus, VEC_CPU_ADDRESS_ERROR, DATA + 1);
	}
	{
		saturn::Sh2 cpu(bus, "master");
		runOne(bus, cpu, OP_JMP, ONCHIP_LOW, 2);
		expectException("AE: instruction fetch from the on-chip peripheral modules", cpu, bus, VEC_CPU_ADDRESS_ERROR, ONCHIP_LOW);
	}
	{
		// No address error is accepted right after a delayed branch (table 4.10 and 4.6.1, p. 75), so the
		// boundary that takes it is at the target; the console completes two more instructions there.
		saturn::Sh2 cpu(bus, "master");
		setup(bus, cpu);
		put16(bus, CODE, OP_BRA_TARGET);
		put16(bus, CODE + 2, OP_MOVW_LOAD);
		cpu.r[1] = static_cast<int32_t>(DATA + 1);
		steps(cpu, 4);
		expectException("AE: in a delay slot, held until the branch is done", cpu, bus, VEC_CPU_ADDRESS_ERROR, TARGET + 4);
	}
	{
		// The second error is not taken while the first is pending; one exception is stacked.
		saturn::Sh2 cpu(bus, "master");
		setup(bus, cpu);
		put16(bus, CODE, OP_MOVW_LOAD);
		put16(bus, CODE + 2, OP_MOVW_LOAD);
		cpu.r[1] = static_cast<int32_t>(DATA + 1);
		steps(cpu, 3);
		expectException("AE: a second error while one waits: one exception", cpu, bus, VEC_CPU_ADDRESS_ERROR, CODE + 4);
	}
	{
		// 4.8.3 (p. 77): the general illegal instruction stacks with SP off a multiple of four, which errs; the
		// address error is taken once that exception has ended, and the errors of its own stacking are not
		// accepted. The stacked data is undefined by the manual, so it is not checked.
		saturn::Sh2 cpu(bus, "master");
		setup(bus, cpu);
		put16(bus, CODE, OP_UNDEFINED);
		cpu.r[15] = static_cast<int32_t>(STACK + 2);
		steps(cpu, 2);
		char buf[120];
		std::snprintf(buf, sizeof buf, "pc=0x%08X r15=0x%08X", cpu.pc, static_cast<uint32_t>(cpu.r[15]));
		check(cpu.pc - handler(VEC_CPU_ADDRESS_ERROR) <= 2 && static_cast<uint32_t>(cpu.r[15]) == STACK + 2 - 16,
			"AE: SP off a multiple of four, one address error", buf);
		steps(cpu, 2);
		std::snprintf(buf, sizeof buf, "pc=0x%08X", cpu.pc);
		check(cpu.pc == handler(VEC_CPU_ADDRESS_ERROR) + 6, "AE: SP off a multiple of four, and no loop", buf);
	}

	// ---- Controls: the same kinds of access where table 4.6 says "None (normal)" ----
	{
		const struct { uint16_t op; uint32_t r1; const char* name; } normal[] = {
			{OP_MOVW_LOAD, DATA, "normal: word read at an even address"},
			{OP_MOVL_LOAD, DATA + 4, "normal: longword read on a 4-byte boundary"},
			{OP_MOVB_LOAD, ONCHIP_LOW, "normal: byte read in H'FFFFFE00-H'FFFFFEFF"},
			{OP_MOVL_LOAD, ONCHIP_HIGH_LONG, "normal: longword read in H'FFFFFF00-H'FFFFFFFF"},
			{OP_TAS, IN_CACHE_THROUGH, "normal: TAS.B to the cache-through area"},
		};
		// Three steps: the instruction and the two after it, so an error would have been taken even two late
		// (#162).
		for(const auto& c : normal)
		{
			saturn::Sh2 cpu(bus, "master");
			runOne(bus, cpu, c.op, c.r1, 3);
			expectNone(c.name, cpu, CODE + 6);
		}
		// No address error in the synchronous DRAM mode register write cycle (note 1 of table 4.6), i.e. a
		// write to H'FFFF8000-H'FFFFBFFF (table 7.3, p. 135). Three steps, as above.
		const struct { uint16_t op; uint32_t r1; const char* name; } sdram[] = {
			{OP_MOVW_STORE, SDRAM_MODE_ODD, "normal: word write at an odd address of the SDRAM mode space"},
			{OP_MOVL_STORE, SDRAM_MODE_HALF, "normal: longword write off a boundary in the SDRAM mode space"},
		};
		for(const auto& c : sdram)
		{
			saturn::Sh2 cpu(bus, "master");
			runOne(bus, cpu, c.op, c.r1, 3);
			expectNone(c.name, cpu, CODE + 6);
		}
	}

	// ---- Illegal instructions ----
	{
		// The PC stacked is the undefined code's own first address (4.5.4, p. 75; table 4.11).
		saturn::Sh2 cpu(bus, "master");
		runOne(bus, cpu, OP_UNDEFINED, DATA, 1);
		expectException("general illegal instruction", cpu, bus, VEC_GENERAL_ILLEGAL, CODE);
	}
	{
		// The jump destination of the delayed branch (4.5.3, p. 74; table 4.11).
		saturn::Sh2 cpu(bus, "master");
		runBranch(bus, cpu, OP_BRA_TARGET, OP_UNDEFINED, 1);
		expectException("slot illegal instruction: undefined code", cpu, bus, VEC_SLOT_ILLEGAL, TARGET);
	}
	{
		// An instruction that rewrites the PC in a delay slot is a slot illegal instruction too (4.5.3, p. 74;
		// note 2 of table 4.1, p. 65).
		const struct { uint16_t op; const char* name; } inSlot[] = {
			{0xA010, "slot illegal instruction: BRA in the slot"},
			{OP_RTS, "slot illegal instruction: RTS in the slot"},
			{0x8901, "slot illegal instruction: BT in the slot"},
			{0xC320, "slot illegal instruction: TRAPA in the slot"},
			{OP_JMP, "slot illegal instruction: JMP in the slot"},
			{OP_BRAF, "slot illegal instruction: BRAF in the slot"},
		};
		for(const auto& s : inSlot)
		{
			saturn::Sh2 cpu(bus, "master");
			runBranch(bus, cpu, OP_BRA_TARGET, s.op, 1);
			expectException(s.name, cpu, bus, VEC_SLOT_ILLEGAL, TARGET);
		}
	}
	{
		// Every delayed branch with undefined code in its slot takes vector 6 with its own target.
		const uint32_t rel = TARGET - (CODE + BRANCH_PC_OFFSET);
		const struct { uint16_t op; uint32_t r1; uint32_t sr; const char* name; } branches[] = {
			{OP_BSR_TARGET, DATA, SR0, "slot illegal instruction after BSR"},
			{OP_JMP, TARGET, SR0, "slot illegal instruction after JMP"},
			{OP_JSR, TARGET, SR0, "slot illegal instruction after JSR"},
			{OP_RTS, DATA, SR0, "slot illegal instruction after RTS"},
			{OP_BRAF, rel, SR0, "slot illegal instruction after BRAF"},
			{OP_BSRF, rel, SR0, "slot illegal instruction after BSRF"},
			{OP_BTS_TARGET, DATA, SR0, "slot illegal instruction after BT/S (T = 1, taken)"},
			{OP_BFS_TARGET, DATA, SR0 & ~SR_T, "slot illegal instruction after BF/S (T = 0, taken)"},
		};
		for(const auto& b : branches)
		{
			saturn::Sh2 cpu(bus, "master");
			setup(bus, cpu);
			put16(bus, CODE, b.op);
			put16(bus, CODE + 2, OP_UNDEFINED);
			cpu.r[1] = static_cast<int32_t>(b.r1);
			cpu.sr = b.sr;
			steps(cpu, 1);
			expectException(b.name, cpu, bus, VEC_SLOT_ILLEGAL, TARGET, STACK, b.sr);
		}
	}
	{
		saturn::Sh2 cpu(bus, "master");
		runBranch(bus, cpu, OP_BRA_TARGET, OP_ADD1, 1);
		expectNone("normal: a defined instruction in a delay slot", cpu, TARGET);
		check(cpu.r[0] == 1, "normal: a defined instruction in a delay slot runs", "r0=" + std::to_string(cpu.r[0]));
	}

	// ---- DMA address error, vector 10 (table 4.3; table 4.6's rows hold for the DMAC as bus master) ----
	{
		// The transfer with the error is still made and SAR, DAR and TCR count it; then AE is set and all
		// channels stop (9.2.7, p. 243; p. 283). TE is not set when an address error ends the transfer (9.2.4,
		// p. 240). The transfer starts outside an instruction here, so the next instruction is the one at CODE.
		saturn::Sh2 cpu(bus, "master");
		setup(bus, cpu);
		put16(bus, CODE, OP_NOP);
		cpu.writeLong(SAR0, DATA + 1);
		cpu.writeLong(DAR0, DMA_DST0);
		cpu.writeLong(TCR0, DMA_COUNT);
		cpu.writeLong(SAR1, DATA);
		cpu.writeLong(DAR1, DMA_DST1);
		cpu.writeLong(TCR1, DMA_COUNT);
		cpu.writeLong(CHCR1, CHCR_WORD_AUTO);
		cpu.writeLong(CHCR0, CHCR_WORD_AUTO);
		cpu.writeLong(DMAOR, DMAOR_DME);   // starts the transfer
		char buf[160];
		check((cpu.dmac.dmaor & DMAOR_AE) != 0, "DMA AE: AE set", "dmaor=" + std::to_string(cpu.dmac.dmaor));
		std::snprintf(buf, sizeof buf, "tcr0=%u sar0=0x%08X dar0=0x%08X", cpu.dmac.tcr[0], cpu.dmac.sar[0], cpu.dmac.dar[0]);
		check(cpu.dmac.tcr[0] == DMA_COUNT - 1 && cpu.dmac.sar[0] == DATA + 1 + WORD && cpu.dmac.dar[0] == DMA_DST0 + WORD,
			"DMA AE: the transfer with the error is counted", buf);
		check((cpu.dmac.chcr[0] & CHCR_TE) == 0, "DMA AE: TE not set", "chcr0=" + std::to_string(cpu.dmac.chcr[0]));
		std::snprintf(buf, sizeof buf, "tcr1=%u chcr1=0x%04X", cpu.dmac.tcr[1], cpu.dmac.chcr[1]);
		check(cpu.dmac.tcr[1] == DMA_COUNT && (cpu.dmac.chcr[1] & CHCR_TE) == 0, "DMA AE: channel 1 stopped too", buf);
		steps(cpu, 1);
		expectException("DMA AE: vector 10 at the next instruction", cpu, bus, VEC_DMA_ADDRESS_ERROR, CODE);
	}
	{
		saturn::Sh2 cpu(bus, "master");
		setup(bus, cpu);
		put16(bus, CODE, OP_NOP);
		cpu.writeLong(SAR0, DATA);
		cpu.writeLong(DAR0, DMA_DST0);
		cpu.writeLong(TCR0, DMA_COUNT);
		cpu.writeLong(CHCR0, CHCR_WORD_AUTO);
		cpu.writeLong(DMAOR, DMAOR_DME);
		char buf[160];
		std::snprintf(buf, sizeof buf, "tcr0=%u chcr0=0x%04X dmaor=0x%X", cpu.dmac.tcr[0], cpu.dmac.chcr[0], cpu.dmac.dmaor);
		check(cpu.dmac.tcr[0] == 0 && (cpu.dmac.chcr[0] & CHCR_TE) != 0 && (cpu.dmac.dmaor & DMAOR_AE) == 0,
			"normal: an aligned DMA transfer ends with TE", buf);
		steps(cpu, 1);
		expectNone("normal: an aligned DMA transfer takes no exception", cpu, CODE + 2);
	}

	// ---- Every code against the manual's instruction codes (sh7604_codes.h) ----
	{
		// Alone: undefined code takes vector 4 with its own address stacked (that tells TRAPA #4 apart, which
		// stacks CODE + 2); a defined code runs.
		int bad = 0;
		bus.ram.fill(0);
		for(uint32_t op = 0; op < ALL_CODES; op++)
		{
			saturn::Sh2 cpu(bus, "master");
			lightSetup(bus, cpu);
			put16(bus, CODE, static_cast<uint16_t>(op));
			cpu.step();
			const bool took = cpu.pc == handler(VEC_GENERAL_ILLEGAL) && static_cast<uint32_t>(cpu.r[15]) == STACK - 8 &&
				get32(bus, STACK - 8) == CODE;
			const bool undefinedCode = sh7604::undefinedCode(static_cast<uint16_t>(op));
			if(took != undefinedCode && bad++ < SHOWN_MAX)
				std::printf("  op=0x%04X undefined=%d took vector 4=%d\n", op, undefinedCode ? 1 : 0, took ? 1 : 0);
		}
		check(bad == 0, "every code: undefined code takes vector 4, a defined one runs (65536 codes)",
			std::to_string(bad) + " codes differ");
	}
	{
		// In a delay slot: undefined code and the codes that rewrite the PC take vector 6 with the branch's target.
		int bad = 0;
		bus.ram.fill(0);
		for(uint32_t op = 0; op < ALL_CODES; op++)
		{
			saturn::Sh2 cpu(bus, "master");
			lightSetup(bus, cpu);
			put16(bus, CODE, OP_BRA_TARGET);
			put16(bus, CODE + 2, static_cast<uint16_t>(op));
			cpu.step();
			const bool took = cpu.pc == handler(VEC_SLOT_ILLEGAL) && static_cast<uint32_t>(cpu.r[15]) == STACK - 8 &&
				get32(bus, STACK - 8) == TARGET;
			const bool expected = sh7604::undefinedCode(static_cast<uint16_t>(op)) || sh7604::rewritesPc(static_cast<uint16_t>(op));
			if(took != expected && bad++ < SHOWN_MAX)
				std::printf("  slot op=0x%04X expected vector 6=%d took it=%d\n", op, expected ? 1 : 0, took ? 1 : 0);
		}
		check(bad == 0, "every code in a delay slot: undefined code and PC-rewriting codes take vector 6 (65536 codes)",
			std::to_string(bad) + " codes differ");
	}

	if(g_fail)
		std::printf("%d failed\n", g_fail);
	else
		std::printf("all passed\n");

	return g_fail ? 1 : 0;
}
