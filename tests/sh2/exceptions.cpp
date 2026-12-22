/**
 *    Name:         exceptions.cpp
 *    Description:  The native SH-2's exceptions of a program's error (#16): address errors of the CPU
 *                  (vector 9) and of the DMAC (vector 10), general (4) and slot (6) illegal instructions,
 *                  each checked for the vector taken, the SR and PC stacked, R15 after and SR after, with
 *                  controls where table 4.6 says "None (normal)"; then every one of the 65,536 codes, alone
 *                  and in a delay slot, against the manual's instruction codes (sh7604_codes.h). The expected
 *                  values are written from the SH7604 hardware manual, section 4, not read from the emulator.
 *                  It builds against the core before #16 too, and fails there: that is the control. Since #44 and
 *                  #46 the address errors expect what the console measured (#43's disc, docs/decisions.md).
 *                  Since #81, what a misaligned access reads and writes on the system bus, disc 0.4.2's rows
 *                  53-82: each row's bytes from the console's photos (30-11-2026) and the native's rule before
 *                  #81 (the bytes at the address as given) beside them as the control, which fails every row.
 *                  Since cheviman/saturn-fullset#364 one more instruction completes after an access whose PC has A1 clear when it is a
 *                  delay slot's or the next instruction makes an access of its own (sh2.cpp's AE_LATE_NEXT_ON_BUS).
 *                  Since #323 a write to the on-chip modules is one, two or three late, as the console's rows 15
 *                  and 45-51 of disc 0.6.3 (sh2.cpp's AE_LATE_ONCHIP_WRITE).
 *    Version:      0.4.3
 *    Created:      22-11-2026
 *    Modified:     21-12-2026 (0.4.3: #323)
 *    Author:       Sebastian Toyos
 */
#include "bus.h"
#include "sh2/sh2.h"
#include "sh7604_codes.h"
#include "system_bus/system_bus.h"

#include <array>
#include <cstdio>
#include <cstdint>
#include <memory>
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

// The core before #16 has no alerts; this sets them off where they exist, so the same file builds against both.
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
constexpr uint32_t LATE_NOPS = 3;            // NOPs after CODE and from TARGET: room for the latest error (#44)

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
	// The instructions a late address error lets complete (#44: up to two after the faulting one, or after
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

// One instruction at CODE + 2, after a NOP at CODE: the second half of a fetch longword (#81's word write).
void runOneSecondHalf(FlatBus& bus, saturn::Sh2& cpu, uint16_t op, uint32_t r1, int n)
{
	setup(bus, cpu);
	put16(bus, CODE, OP_NOP);
	put16(bus, CODE + 2, op);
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

// ---- #81: what a misaligned access reads and writes on the system bus ----
// sdk/tests/sh2_exceptions 0.4.2's rows 53-82, on the native's SystemBus (high work RAM, low work RAM), each as
// the disc makes it: a cache line of MIS_PATTERN_FIRST, +1, ..., one access at MIS_TARGET + the row's offset
// followed by three ADD #1,R6, the bytes read back through the cache-through partition after the handler. The
// SH7604 manual leaves the bytes open ("the data accessed cannot be guaranteed", 2.2.2, p. 18); the console's
// photos of disc 0.4.2's pages 4 and 5 (30-11-2026, docs/decisions.md) answer, and their values are kMisConsole.
constexpr uint32_t MIS_SPAN = 16;                  // a cache line: the disc's CPU_CACHE_LINE_SIZE
constexpr uint32_t MIS_TARGET = 4;                 // the longword the accesses aim at, in the line's middle
constexpr uint32_t MIS_SHOWN = 8;                  // the bytes the disc shows, from MIS_TARGET
constexpr uint8_t MIS_PATTERN_FIRST = 0x80;
constexpr uint32_t MIS_LONG_VALUE = 0xC1C2C3C4;    // the disc's MIS_LONG_VALUE and MIS_WORD_VALUE
constexpr uint32_t MIS_WORD_VALUE = 0x0000D1D2;
constexpr uint32_t MIS_RD_UNSET = 0x5A5A5A5A;      // R3 before a read: cases.sx's MIS_RD_UNSET
constexpr uint32_t MIS_FIRST_ID = 53;
constexpr uint32_t MIS_ADDS = 3;                   // cases.sx's NONE_ADDS
constexpr int MIS_STEPS_MAX = 8;                   // the access, the ADDs, the exception: room to spare
constexpr uint32_t MIS_LATE = 1;                   // the console's late address error after a MOV (#44): one ADD
constexpr uint32_t MIS_LATE_WORD_WRITE = 2;        // and after the rows' word writes (#81, AE_LATE_WORD_WRITE)

// The system bus: high work RAM at H'06000000, low work RAM at H'00200000, through the cache-through partition
// by A31-A29 = 001 (table 8.2, p. 216). The disc's lines: its _mis_high is somewhere in high work RAM; here a
// fixed one. Low work RAM's is the disc's (LWRAM(MIS_LOW_OFFSET)).
constexpr uint32_t WRAM_HIGH = 0x06000000;
constexpr uint32_t WRAM_LOW = 0x00200000;
constexpr uint32_t WRAM_MASK = 0x000FFFFF;         // 1 MB each (SystemBus::wramHigh, wramLow)
constexpr uint32_t CACHE_THROUGH = 0x20000000;
constexpr uint32_t MIS_LINE_HIGH = WRAM_HIGH + 0x10000;
constexpr uint32_t MIS_LINE_LOW = WRAM_LOW + 0x80000;
constexpr uint32_t MIS_CODE = WRAM_HIGH + 0x4000;
constexpr uint32_t MIS_VBR = WRAM_HIGH + 0x8000;
constexpr uint32_t MIS_HANDLER = WRAM_HIGH + 0x8400;
constexpr uint32_t MIS_STACK = WRAM_HIGH + 0xF000;
constexpr uint32_t MIS_HANDLER_NOPS = 4;
// CCR, the on-chip register at H'FFFFFE92 (Sh2's internalRegs[0x92]); CE is its bit 0 (Janus's CPU_CACHE_CCR_CE,
// which cites 8.2, p. 215).
constexpr uint32_t CCR = 0xFFFFFE92;
constexpr uint32_t CCR_CE = 0x01;

constexpr uint16_t OP_MOVL_STORE_R2 = 0x2122;      // MOV.L R2,@R1
constexpr uint16_t OP_MOVW_STORE_R2 = 0x2121;      // MOV.W R2,@R1
constexpr uint16_t OP_MOVL_LOAD_R3 = 0x6312;       // MOV.L @R1,R3
constexpr uint16_t OP_MOVW_LOAD_R3 = 0x6311;       // MOV.W @R1,R3
constexpr uint16_t OP_ADD1_R6 = 0x7601;            // ADD #1,R6

enum class MisRegion { HighThrough, HighCached, LowThrough };
enum class MisKind { LongWrite, WordWrite, LongRead, WordRead };

struct MisOp
{
	MisKind kind;
	uint32_t offset;   // from the longword at MIS_TARGET
	const char* name;  // the disc's label
};

// The disc's _mis_ops, in its order.
constexpr MisOp MIS_OPS[] = {
	{MisKind::LongWrite, 1, "LW1"}, {MisKind::LongWrite, 2, "LW2"}, {MisKind::LongWrite, 3, "LW3"},
	{MisKind::WordWrite, 1, "WW1"}, {MisKind::WordWrite, 3, "WW3"},
	{MisKind::LongRead, 1, "LR1"}, {MisKind::LongRead, 2, "LR2"}, {MisKind::LongRead, 3, "LR3"},
	{MisKind::WordRead, 1, "WR1"}, {MisKind::WordRead, 3, "WR3"},
};
constexpr uint32_t MIS_OP_COUNT = sizeof(MIS_OPS) / sizeof(MIS_OPS[0]);
constexpr MisRegion MIS_REGIONS[] = {MisRegion::HighThrough, MisRegion::HighCached, MisRegion::LowThrough};
constexpr const char* MIS_REGION_NAMES[] = {"HT", "HC", "LT"};
constexpr uint32_t MIS_ROWS = (sizeof(MIS_REGIONS) / sizeof(MIS_REGIONS[0])) * MIS_OP_COUNT;

// What a row shows on the disc: the vector ('--' none), the 8 bytes from MIS_TARGET, the flag (' ', 'G' a guard
// byte changed, 'C' the cacheable read differs from memory, 'B' both), R3 for a read and R6.
constexpr uint32_t VEC_NONE_SHOWN = 0xFFFFFFFF;    // the disc's VEC_NONE, '--'

struct MisRow
{
	uint32_t vector;
	std::array<uint8_t, MIS_SHOWN> bytes;
	char flag;
	uint32_t rd;       // reads only; MIS_RD_UNSET for a write
	uint32_t r6;
};

struct MisExpect
{
	bool known;        // false until the console's photo is read
	MisRow row;
};


// The console's answer for each row, read from the photos of disc 0.4.2's pages 4 (53-72) and 5 (73-82) on a US
// Model 2 with SAROO 0.9, 30-11-2026 (docs/decisions.md, #81). Every row took vector 9 with the guard bytes and the
// cache's view unchanged (flag ' '). The bytes are the 8 from MIS_TARGET: the pattern 84-8B, with the write where
// the bus put it; R3 what a read loaded; R6 the ADDs that ran, one, and two after a word write.
constexpr std::array<uint8_t, MIS_SHOWN> MIS_PATTERN_KEPT = {0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8A, 0x8B};
constexpr std::array<uint8_t, MIS_SHOWN> MIS_LONG_AT_4 = {0xC1, 0xC2, 0xC3, 0xC4, 0x88, 0x89, 0x8A, 0x8B};
constexpr std::array<uint8_t, MIS_SHOWN> MIS_LONG_LOW_AT_6 = {0x84, 0x85, 0xC3, 0xC4, 0x88, 0x89, 0x8A, 0x8B};
constexpr std::array<uint8_t, MIS_SHOWN> MIS_WORD_AT_4 = {0xD1, 0xD2, 0x86, 0x87, 0x88, 0x89, 0x8A, 0x8B};
constexpr std::array<uint8_t, MIS_SHOWN> MIS_WORD_AT_6 = {0x84, 0x85, 0xD1, 0xD2, 0x88, 0x89, 0x8A, 0x8B};
constexpr uint32_t VEC_AE = VEC_CPU_ADDRESS_ERROR;
const MisExpect kMisConsole[MIS_ROWS] = {
	{true, {VEC_AE, MIS_LONG_AT_4, ' ', MIS_RD_UNSET, MIS_LATE}},              // 53 HT LW1
	{true, {VEC_AE, MIS_LONG_AT_4, ' ', MIS_RD_UNSET, MIS_LATE}},              // 54 HT LW2
	{true, {VEC_AE, MIS_LONG_AT_4, ' ', MIS_RD_UNSET, MIS_LATE}},              // 55 HT LW3
	{true, {VEC_AE, MIS_WORD_AT_4, ' ', MIS_RD_UNSET, MIS_LATE_WORD_WRITE}},   // 56 HT WW1
	{true, {VEC_AE, MIS_WORD_AT_6, ' ', MIS_RD_UNSET, MIS_LATE_WORD_WRITE}},   // 57 HT WW3
	{true, {VEC_AE, MIS_PATTERN_KEPT, ' ', 0x84858687, MIS_LATE}},             // 58 HT LR1
	{true, {VEC_AE, MIS_PATTERN_KEPT, ' ', 0x84858687, MIS_LATE}},             // 59 HT LR2
	{true, {VEC_AE, MIS_PATTERN_KEPT, ' ', 0x84858687, MIS_LATE}},             // 60 HT LR3
	{true, {VEC_AE, MIS_PATTERN_KEPT, ' ', 0xFFFF8485, MIS_LATE}},             // 61 HT WR1
	{true, {VEC_AE, MIS_PATTERN_KEPT, ' ', 0xFFFF8687, MIS_LATE}},             // 62 HT WR3
	{true, {VEC_AE, MIS_LONG_AT_4, ' ', MIS_RD_UNSET, MIS_LATE}},              // 63 HC LW1
	{true, {VEC_AE, MIS_LONG_AT_4, ' ', MIS_RD_UNSET, MIS_LATE}},              // 64 HC LW2
	{true, {VEC_AE, MIS_LONG_AT_4, ' ', MIS_RD_UNSET, MIS_LATE}},              // 65 HC LW3
	{true, {VEC_AE, MIS_WORD_AT_4, ' ', MIS_RD_UNSET, MIS_LATE_WORD_WRITE}},   // 66 HC WW1
	{true, {VEC_AE, MIS_WORD_AT_6, ' ', MIS_RD_UNSET, MIS_LATE_WORD_WRITE}},   // 67 HC WW3
	{true, {VEC_AE, MIS_PATTERN_KEPT, ' ', 0x84858687, MIS_LATE}},             // 68 HC LR1
	{true, {VEC_AE, MIS_PATTERN_KEPT, ' ', 0x84858687, MIS_LATE}},             // 69 HC LR2
	{true, {VEC_AE, MIS_PATTERN_KEPT, ' ', 0x84858687, MIS_LATE}},             // 70 HC LR3
	{true, {VEC_AE, MIS_PATTERN_KEPT, ' ', 0xFFFF8485, MIS_LATE}},             // 71 HC WR1
	{true, {VEC_AE, MIS_PATTERN_KEPT, ' ', 0xFFFF8687, MIS_LATE}},             // 72 HC WR3
	{true, {VEC_AE, MIS_LONG_AT_4, ' ', MIS_RD_UNSET, MIS_LATE}},              // 73 LT LW1
	{true, {VEC_AE, MIS_LONG_LOW_AT_6, ' ', MIS_RD_UNSET, MIS_LATE}},          // 74 LT LW2
	{true, {VEC_AE, MIS_LONG_LOW_AT_6, ' ', MIS_RD_UNSET, MIS_LATE}},          // 75 LT LW3
	{true, {VEC_AE, MIS_WORD_AT_4, ' ', MIS_RD_UNSET, MIS_LATE_WORD_WRITE}},   // 76 LT WW1
	{true, {VEC_AE, MIS_WORD_AT_6, ' ', MIS_RD_UNSET, MIS_LATE_WORD_WRITE}},   // 77 LT WW3
	{true, {VEC_AE, MIS_PATTERN_KEPT, ' ', 0x84858687, MIS_LATE}},             // 78 LT LR1
	{true, {VEC_AE, MIS_PATTERN_KEPT, ' ', 0x86878687, MIS_LATE}},             // 79 LT LR2
	{true, {VEC_AE, MIS_PATTERN_KEPT, ' ', 0x86878687, MIS_LATE}},             // 80 LT LR3
	{true, {VEC_AE, MIS_PATTERN_KEPT, ' ', 0xFFFF8485, MIS_LATE}},             // 81 LT WR1
	{true, {VEC_AE, MIS_PATTERN_KEPT, ' ', 0xFFFF8687, MIS_LATE}},             // 82 LT WR3
};

uint8_t misPattern(uint32_t i)
{
	return static_cast<uint8_t>(MIS_PATTERN_FIRST + i);
}

bool misIsRead(MisKind k)
{
	return k == MisKind::LongRead || k == MisKind::WordRead;
}

// The native's rule before #81, the control (Sh2::_addressError's //? from #16 to #81): the access is made with
// the bytes at the address as given, on every bus; the address error is taken one instruction late (#44), so one
// ADD runs. The console differs on every row, so the core must fail every row on it.
MisRow misRuleBefore(const MisOp& op)
{
	std::array<uint8_t, MIS_SPAN> line{};
	for(uint32_t i = 0; i < MIS_SPAN; i++)
		line[i] = misPattern(i);
	const uint32_t at = MIS_TARGET + op.offset;
	MisRow row{VEC_CPU_ADDRESS_ERROR, {}, ' ', MIS_RD_UNSET, MIS_LATE};
	switch(op.kind)
	{
	case MisKind::LongWrite:
		for(uint32_t i = 0; i < 4; i++)
			line[at + i] = static_cast<uint8_t>(MIS_LONG_VALUE >> (24 - 8 * i));
		break;
	case MisKind::WordWrite:
		line[at] = static_cast<uint8_t>(MIS_WORD_VALUE >> 8);
		line[at + 1] = static_cast<uint8_t>(MIS_WORD_VALUE);
		break;
	case MisKind::LongRead:
		row.rd = (static_cast<uint32_t>(line[at]) << 24) | (line[at + 1] << 16) | (line[at + 2] << 8) | line[at + 3];
		break;
	case MisKind::WordRead:   // MOV.W sign-extends
		row.rd = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>((line[at] << 8) | line[at + 1])));
		break;
	}
	for(uint32_t i = 0; i < MIS_SHOWN; i++)
		row.bytes[i] = line[MIS_TARGET + i];
	return row;
}

// One row on the core, as the disc runs it (main.c's _mis_run).
MisRow misRunCore(MisRegion region, const MisOp& op)
{
	auto bus = std::make_unique<saturn::SystemBus>();
	saturn::Sh2 cpu(*bus, "master");
	cpu.reset();
	quiet(cpu);

	const uint32_t line = (region == MisRegion::LowThrough) ? MIS_LINE_LOW : MIS_LINE_HIGH;
	const uint32_t through = line | CACHE_THROUGH;
	const uint32_t base = (region == MisRegion::HighCached) ? line : through;

	for(uint32_t i = 0; i < MIS_SPAN; i++)
		bus->writeByte(through + i, misPattern(i));

	// Vector 9's handler, NOPs; everything else never runs.
	bus->writeLong(MIS_VBR + VEC_CPU_ADDRESS_ERROR * 4, MIS_HANDLER);
	for(uint32_t i = 0; i < MIS_HANDLER_NOPS; i++)
		bus->writeWord(MIS_HANDLER + 2 * i, OP_NOP);

	uint16_t access = OP_MOVL_STORE_R2;
	switch(op.kind)
	{
	case MisKind::LongWrite: access = OP_MOVL_STORE_R2; break;
	case MisKind::WordWrite: access = OP_MOVW_STORE_R2; break;
	case MisKind::LongRead: access = OP_MOVL_LOAD_R3; break;
	case MisKind::WordRead: access = OP_MOVW_LOAD_R3; break;
	}
	bus->writeWord(MIS_CODE, access);
	for(uint32_t i = 1; i <= MIS_ADDS; i++)
		bus->writeWord(MIS_CODE + 2 * i, OP_ADD1_R6);
	for(uint32_t i = MIS_ADDS + 1; i <= MIS_ADDS + MIS_HANDLER_NOPS; i++)
		bus->writeWord(MIS_CODE + 2 * i, OP_NOP);

	if(region == MisRegion::HighCached)
	{
		// The cache on and the line loaded, so the access hits it (the disc's cpu_cache_enable and its reads).
		cpu.writeByte(CCR, CCR_CE);
		for(uint32_t i = 0; i < MIS_SPAN; i += 4)
			(void)cpu.readLong(base + i);
	}

	cpu.pc = MIS_CODE;
	cpu.vbr = MIS_VBR;
	cpu.sr = SR0;
	cpu.r[15] = static_cast<int32_t>(MIS_STACK);
	cpu.r[1] = static_cast<int32_t>(base + MIS_TARGET + op.offset);
	cpu.r[2] = static_cast<int32_t>(op.kind == MisKind::WordWrite ? MIS_WORD_VALUE : MIS_LONG_VALUE);
	cpu.r[3] = static_cast<int32_t>(MIS_RD_UNSET);
	cpu.r[6] = 0;

	MisRow row{VEC_NONE_SHOWN, {}, ' ', MIS_RD_UNSET, 0};
	for(int i = 0; i < MIS_STEPS_MAX && row.vector == VEC_NONE_SHOWN; i++)
	{
		cpu.step();
		if(cpu.pc - MIS_HANDLER <= 2 * MIS_HANDLER_NOPS)
			row.vector = VEC_CPU_ADDRESS_ERROR;
	}

	bool guard = false;
	bool cache = false;
	for(uint32_t i = 0; i < MIS_SPAN; i++)
	{
		const uint8_t mem = bus->readByte(through + i);
		if(i >= MIS_TARGET && i < MIS_TARGET + MIS_SHOWN)
			row.bytes[i - MIS_TARGET] = mem;
		else if(mem != misPattern(i))
			guard = true;
		if(region == MisRegion::HighCached && cpu.readByte(base + i) != mem)
			cache = true;
	}
	row.flag = guard ? (cache ? 'B' : 'G') : (cache ? 'C' : ' ');
	row.rd = misIsRead(op.kind) ? static_cast<uint32_t>(cpu.r[3]) : MIS_RD_UNSET;
	row.r6 = static_cast<uint32_t>(cpu.r[6]);
	return row;
}

bool misSame(const MisRow& a, const MisRow& b)
{
	return a.vector == b.vector && a.bytes == b.bytes && a.flag == b.flag && a.rd == b.rd && a.r6 == b.r6;
}

std::string misShow(const MisRow& r)
{
	char buf[80];
	int n = std::snprintf(buf, sizeof buf, "%02X ", r.vector & 0xFF);
	for(uint8_t b : r.bytes)
		n += std::snprintf(buf + n, sizeof buf - n, "%02X", b);
	std::snprintf(buf + n, sizeof buf - n, " %c %08X %02X", r.flag, r.rd, r.r6 & 0xFF);
	return buf;
}

// Every row: the core against the console where its photo is in, and the control, the native's rule before #81,
// which must pass where the console agrees (or hasn't answered) and fail where it differs, so the core can't
// pass a row on the old rule by accident.
void misaligned()
{
	int pending = 0;
	int differs = 0;
	for(uint32_t m = 0; m < MIS_ROWS; m++)
	{
		const MisRegion region = MIS_REGIONS[m / MIS_OP_COUNT];
		const MisOp& op = MIS_OPS[m % MIS_OP_COUNT];
		const MisRow core = misRunCore(region, op);
		const MisRow rule = misRuleBefore(op);
		const MisExpect& console = kMisConsole[m];
		char name[96];

		std::snprintf(name, sizeof name, "misaligned %u %s %s", MIS_FIRST_ID + m,
			MIS_REGION_NAMES[m / MIS_OP_COUNT], op.name);
		std::printf("  %u %s %s: core %s\n", MIS_FIRST_ID + m, MIS_REGION_NAMES[m / MIS_OP_COUNT], op.name,
			misShow(core).c_str());

		if(!console.known)
		{
			pending++;
			check(misSame(core, rule), (std::string(name) + ": the rule before #81 (control; the console pending)").c_str(),
				"core " + misShow(core) + ", rule " + misShow(rule));
			continue;
		}

		check(misSame(core, console.row), (std::string(name) + ": the console's bytes").c_str(),
			"core " + misShow(core) + ", console " + misShow(console.row));
		if(misSame(rule, console.row))
			continue;
		differs++;
		check(!misSame(core, rule), (std::string(name) + ": the rule before #81 fails where the console differs").c_str(),
			"core still " + misShow(core) + ", the rule's");
	}
	std::printf("misaligned: %u rows, %d pending the console's photo (#81), %d where the console differs from the rule\n",
		MIS_ROWS, pending, differs);
}

}

int main()
{
	// Unbuffered: on the core before #16 the old illegal() dump can abort the process, and the lines already
	// printed must not be lost with it.
	std::setvbuf(stdout, nullptr, _IONBF, 0);
	FlatBus& bus = theBus();

	// ---- CPU address errors, vector 9, table 4.6 (p. 71) ----
	// The PC stacked is the instruction after the last one executed (table 4.11, p. 76), but the console
	// completes one more instruction after a faulting MOV, two after a write to the on-chip modules and after
	// an access in a delay slot at A1 clear (cheviman/saturn-fullset#364), and none after TAS.B (#44, docs/decisions.md "The console answers the SH-2
	// exceptions disc"); this test's former expectation of table 4.11 alone was the native's mistake.
	{
		saturn::Sh2 cpu(bus, "master");
		runOne(bus, cpu, OP_MOVW_LOAD, DATA + 1, 3);
		expectException("AE: word read at an odd address", cpu, bus, VEC_CPU_ADDRESS_ERROR, CODE + 4);
	}
	// A word write at an odd address: one late with the MOV.W in the second half of its fetch longword (row 09 of
	// #43's disc, at H'060042D2), two late in the first half (#81's rows 56, 57, 66, 67, 76 and 77, at H'06004840):
	// the //? at sh2.cpp's AE_LATE_WORD_WRITE. CODE is a multiple of four.
	{
		saturn::Sh2 cpu(bus, "master");
		runOneSecondHalf(bus, cpu, OP_MOVW_STORE, DATA + 1, 4);
		expectException("AE: word write at an odd address, the MOV.W the second half of a fetch (row 09)", cpu, bus, VEC_CPU_ADDRESS_ERROR, CODE + 6);
	}
	{
		saturn::Sh2 cpu(bus, "master");
		runOne(bus, cpu, OP_MOVW_STORE, DATA + 1, 4);
		expectException("AE: word write at an odd address, the MOV.W the first half of a fetch, two late (#81)", cpu, bus, VEC_CPU_ADDRESS_ERROR, CODE + 6);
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
		// #43's disc 0.6.3 on the console, rows 15 (H'06004392) and 46 (H'06004762): R6 = 2.
		runOneSecondHalf(bus, cpu, OP_MOVB_STORE, ONCHIP_HIGH_BYTE, 5);
		expectException("AE: byte write in H'FFFFFF00-H'FFFFFFFF at A1 set, two late (rows 15, 46)", cpu, bus, VEC_CPU_ADDRESS_ERROR, CODE + 8);
	}
	{
		//? The rule of rows 47 and 51 on a byte outside a slot: not measured as such (#323).
		saturn::Sh2 cpu(bus, "master");
		runOne(bus, cpu, OP_MOVB_STORE, ONCHIP_HIGH_BYTE, 5);
		expectException("AE: byte write in H'FFFFFF00-H'FFFFFFFF at A1 clear, three late (#323)", cpu, bus, VEC_CPU_ADDRESS_ERROR, CODE + 8);
	}
	{
		// Row 47, the write at H'06004798: R6 = 3.
		saturn::Sh2 cpu(bus, "master");
		runOne(bus, cpu, OP_MOVL_STORE, ONCHIP_LOW_LONG, 5);
		expectException("AE: longword write in H'FFFFFE00-H'FFFFFEFF at A1 clear, three late (row 47)", cpu, bus, VEC_CPU_ADDRESS_ERROR, CODE + 8);
	}
	{
		// Row 45, SAR0 + 1 written at H'0600474A: R6 = 1, as a word at an odd address of RAM (row 09).
		constexpr uint32_t ONCHIP_SAR0_ODD = 0xFFFFFF81;
		saturn::Sh2 cpu(bus, "master");
		runOneSecondHalf(bus, cpu, OP_MOVW_STORE, ONCHIP_SAR0_ODD, 4);
		expectException("AE: word write at an odd address of the modules at A1 set, one late (row 45)", cpu, bus, VEC_CPU_ADDRESS_ERROR, CODE + 6);
	}
	{
		// Row 51, the write in BRA's slot at H'06004810: R6 = 3, the three at the target. OP_BRA_TARGET_AT_2 as below.
		constexpr uint16_t OP_BRA_TARGET_AT_2 = 0xA07D;
		saturn::Sh2 cpu(bus, "master");
		setup(bus, cpu);
		put16(bus, CODE, OP_NOP);
		put16(bus, CODE + 2, OP_BRA_TARGET_AT_2);
		put16(bus, CODE + 4, OP_MOVB_STORE);
		cpu.r[1] = static_cast<int32_t>(ONCHIP_HIGH_BYTE);
		steps(cpu, 6);
		expectException("AE: byte write to the modules in a slot at A1 clear, three late (row 51)", cpu, bus, VEC_CPU_ADDRESS_ERROR, TARGET + 6);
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
			"TAS.B to the I/O partition outside the on-chip modules halts the CPU (#46)", buf);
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
		//? executed" next. To be confirmed on the console (#16).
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
		// boundary that takes it is at the target. A slot at A1 set: one late, as outside a slot (cheviman/saturn-fullset#364's rows
		// 07-08, a write, and 20, a longword read, both R6 = 1).
		saturn::Sh2 cpu(bus, "master");
		setup(bus, cpu);
		put16(bus, CODE, OP_BRA_TARGET);
		put16(bus, CODE + 2, OP_MOVW_LOAD);
		cpu.r[1] = static_cast<int32_t>(DATA + 1);
		steps(cpu, 3);
		expectException("AE: in a delay slot at A1 set, held until the branch is done, one late (cheviman/saturn-fullset#364)", cpu, bus, VEC_CPU_ADDRESS_ERROR, TARGET + 2);
	}
	{
		// A slot at A1 clear: two late, #44's row 17 (MOV.W read in BRA's slot, the first half: R6 = 2) and
		// cheviman/saturn-fullset#364's row 19. OP_BRA_TARGET_AT_2 from CODE + 2: CODE + 6 + 0x7D x 2 = TARGET.
		constexpr uint16_t OP_BRA_TARGET_AT_2 = 0xA07D;
		saturn::Sh2 cpu(bus, "master");
		setup(bus, cpu);
		put16(bus, CODE, OP_NOP);
		put16(bus, CODE + 2, OP_BRA_TARGET_AT_2);
		put16(bus, CODE + 4, OP_MOVW_LOAD);
		cpu.r[1] = static_cast<int32_t>(DATA + 1);
		steps(cpu, 5);
		expectException("AE: in a delay slot at A1 clear, two late (#44 row 17, cheviman/saturn-fullset#364)", cpu, bus, VEC_CPU_ADDRESS_ERROR, TARGET + 4);
	}
	{
		// A second error while one waits is not accepted; the next instruction's access, at A1 clear, lets one
		// more complete (cheviman/saturn-fullset#364's rows 09 and 10, two longword writes, R6 = 1; a read taken as any access, the //?
		// at sh2.cpp's AE_LATE_NEXT_ON_BUS).
		saturn::Sh2 cpu(bus, "master");
		setup(bus, cpu);
		put16(bus, CODE, OP_MOVW_LOAD);
		put16(bus, CODE + 2, OP_MOVW_LOAD);
		cpu.r[1] = static_cast<int32_t>(DATA + 1);
		steps(cpu, 4);
		expectException("AE: the next instruction accesses at A1 clear and errs too: one exception, two late (cheviman/saturn-fullset#364)", cpu, bus, VEC_CPU_ADDRESS_ERROR, CODE + 6);
	}
	{
		// The same with the next access aligned, no error of its own (cheviman/saturn-fullset#364's row 21, R6 = 1).
		constexpr uint16_t OP_MOVW_LOAD_R2 = 0x6021;   // MOV.W @R2,R0
		saturn::Sh2 cpu(bus, "master");
		setup(bus, cpu);
		put16(bus, CODE, OP_MOVW_LOAD);
		put16(bus, CODE + 2, OP_MOVW_LOAD_R2);
		cpu.r[1] = static_cast<int32_t>(DATA + 1);
		cpu.r[2] = static_cast<int32_t>(DATA);
		steps(cpu, 4);
		expectException("AE: the next instruction accesses at A1 clear and doesn't err: two late (cheviman/saturn-fullset#364)", cpu, bus, VEC_CPU_ADDRESS_ERROR, CODE + 6);
	}
	{
		// At A1 set the next instruction's access adds nothing (cheviman/saturn-fullset#364's row 18, R6 = 0: the second write ran and
		// nothing after it).
		saturn::Sh2 cpu(bus, "master");
		setup(bus, cpu);
		put16(bus, CODE, OP_NOP);
		put16(bus, CODE + 2, OP_MOVW_LOAD);
		put16(bus, CODE + 4, OP_MOVW_LOAD);
		cpu.r[1] = static_cast<int32_t>(DATA + 1);
		steps(cpu, 4);
		expectException("AE: the next instruction accesses at A1 set: one late (cheviman/saturn-fullset#364 row 18)", cpu, bus, VEC_CPU_ADDRESS_ERROR, CODE + 6);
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
		// (#44).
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

	misaligned();

	if(g_fail)
		std::printf("%d failed\n", g_fail);
	else
		std::printf("all passed\n");

	return g_fail ? 1 : 0;
}
