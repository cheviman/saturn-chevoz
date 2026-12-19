/**
 *    Name:         irq_hold.cpp
 *    Description:  No interrupt is accepted at the boundary right after LDC, STC, LDS or STS (SH7604 hardware manual
 *                  4.6.2 and table 4.10, p. 75; #149): a request put on that boundary is taken one instruction later,
 *                  with the PC stacked there. Each kind of interrupt (the NMI, an IRL request, an on-chip module's,
 *                  the user break) and each of the 24 instructions the table names, a delay slot among them. Every
 *                  case has its control: the same request after an ordinary instruction is taken at once. With the
 *                  rule taken out of the core the held cases fail and the controls pass. The expected values are the
 *                  manual's, not the emulator's.
 *    Version:      0.1.0
 *    Created:      02-12-2026
 *    Modified:     02-12-2026
 *    Author:       Sebastian Toyos
 */
#include "bus.h"
#include "sh2/sh2.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <memory>
#include <string>

namespace
{

// 1 MB of flat RAM, mirrored over the whole space, as ubc.cpp's.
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

constexpr uint32_t CODE = 0x1000;
constexpr uint32_t DATA = 0x3000;		// where R1 points for the @R1+ and @-R1 forms
constexpr uint32_t STACK = 0x8000;
constexpr uint32_t VBR_BASE = 0x600;
constexpr uint32_t HANDLER = 0x2000;		// every vector's handler: NOPs
constexpr uint32_t HANDLER_SIZE = 0x40;
constexpr uint32_t VECTORS = 0x80;
constexpr uint32_t SR0 = 0x00000050;		// IMASK 5: levels above 5 are accepted
constexpr uint32_t SR_MASKED = 0x000000F0;	// IMASK 15
constexpr int32_t LEVEL = 10;
constexpr int32_t VEC_EXTERNAL = 0x40;
constexpr int32_t VEC_FRT = 0x50;
constexpr uint32_t BRA_TARGET = CODE + 8;	// BRA's address + 4 + 2 x 2

// INTC and FRT: the FRT's input capture interrupt, enabled by TIER's ICIE (11.2.4), its level in IPRB bits 11-8
// and its vector in VCRC bits 14-8 (5.3, table 5.7).
constexpr uint32_t TIER = 0xFFFFFE10;
constexpr uint32_t IPRB = 0xFFFFFE60;
constexpr uint32_t VCRC = 0xFFFFFE66;
constexpr uint8_t TIER_ICIE = 0x81;		// ICIE and bit 0, which reads 1
// The UBC (table 6.1, p. 109): channel A on a CPU instruction fetch, read (BBRA H'0054), SH7604 mode (BRCR's
// UMD), before the instruction, or after it with PCBA (6.2.9, pp. 117-118).
constexpr uint32_t BARA = 0xFFFFFF40;
constexpr uint32_t BBRA = 0xFFFFFF48;
constexpr uint32_t BRCR = 0xFFFFFF78;
constexpr uint16_t BBR_FETCH = 0x0054;
constexpr uint16_t BRCR_UMD = 0x1000;
constexpr uint16_t BRCR_PCBA = 0x0400;

constexpr uint16_t OP_NOP = 0x0009;
constexpr uint16_t OP_ADD1_R0 = 0x7001;		// the marker: R0 counts the instructions after the boundary that ran
constexpr uint16_t OP_BRA_PLUS_8 = 0xA002;
constexpr uint16_t OP_SLEEP = 0x001B;
constexpr uint16_t OP_MOVL_LOAD = 0x6216;	// MOV.L @R1+,R2, an ordinary load beside LDC.L
constexpr uint16_t OP_LDC_R4_SR = 0x440E;	// LDC R4,SR
constexpr uint16_t OP_STC_SR_R2 = 0x0202;

// Table 4.10, note 2: LDC and LDC.L, STC and STC.L, LDS and LDS.L, STS and STS.L, in each of their forms (R1 or R2).
struct Op
{
	uint16_t code;
	const char* name;
};
constexpr Op HELD_OPS[] = {
	{0x0202, "STC SR,R2"}, {0x0212, "STC GBR,R2"}, {0x0222, "STC VBR,R2"},
	{0x020A, "STS MACH,R2"}, {0x021A, "STS MACL,R2"}, {0x022A, "STS PR,R2"},
	{0x410E, "LDC R1,SR"}, {0x411E, "LDC R1,GBR"}, {0x412E, "LDC R1,VBR"},
	{0x410A, "LDS R1,MACH"}, {0x411A, "LDS R1,MACL"}, {0x412A, "LDS R1,PR"},
	{0x4103, "STC.L SR,@-R1"}, {0x4113, "STC.L GBR,@-R1"}, {0x4123, "STC.L VBR,@-R1"},
	{0x4102, "STS.L MACH,@-R1"}, {0x4112, "STS.L MACL,@-R1"}, {0x4122, "STS.L PR,@-R1"},
	{0x4107, "LDC.L @R1+,SR"}, {0x4117, "LDC.L @R1+,GBR"}, {0x4127, "LDC.L @R1+,VBR"},
	{0x4106, "LDS.L @R1+,MACH"}, {0x4116, "LDS.L @R1+,MACL"}, {0x4126, "LDS.L @R1+,PR"},
};

int g_checks = 0;
int g_failures = 0;

void checkEq(const std::string& what, uint32_t got, uint32_t want)
{
	g_checks++;
	if(got == want) return;
	g_failures++;
	std::printf("FAIL %s: got %08X, want %08X\n", what.c_str(), got, want);
}

struct Machine
{
	std::unique_ptr<FlatBus> busHeap = std::make_unique<FlatBus>();	// 1 MB: not on the stack
	FlatBus& bus = *busHeap;
	saturn::Sh2 cpu{bus, "master"};

	explicit Machine(std::initializer_list<uint16_t> code)
	{
		cpu.reset();
		for(uint32_t a = 0; a < HANDLER_SIZE; a += 2) bus.writeWord(HANDLER + a, OP_NOP);
		for(uint32_t v = 0; v < VECTORS; v++) bus.writeLong(VBR_BASE + v * 4, HANDLER);
		uint32_t a = CODE;
		for(uint32_t k = 0; k < 0x20; k += 2) bus.writeWord(CODE + k, OP_NOP);
		for(uint16_t op : code) { bus.writeWord(a, op); a += 2; }
		cpu.vbr = VBR_BASE;
		cpu.r[1] = static_cast<int32_t>(DATA);
		cpu.r[4] = static_cast<int32_t>(SR0);
		cpu.r[15] = static_cast<int32_t>(STACK);
		cpu.sr = SR0;
		cpu.pc = CODE;
	}

	// What the first instruction may have changed that the interrupt's entry reads: the cases are about the boundary,
	// not about the value LDC loaded.
	void restore()
	{
		cpu.vbr = VBR_BASE;
		cpu.sr = SR0;
	}

	bool inHandler() const { return cpu.pc >= HANDLER && cpu.pc < HANDLER + HANDLER_SIZE; }

	// Steps until an interrupt is taken, four steps at the most, and returns the PC it stacked (0 if none was).
	uint32_t stackedPc()
	{
		for(int i = 0; i < 4 && !inHandler(); i++) cpu.step();
		if(!inHandler()) return 0;
		return bus.readLong(static_cast<uint32_t>(cpu.r[15]));
	}
};

enum class Kind { Nmi, Irl, Frt };

const char* kindName(Kind k) { return k == Kind::Nmi ? "NMI" : k == Kind::Irl ? "IRL" : "FRT input capture"; }

void request(Machine& m, Kind k)
{
	if(k == Kind::Nmi) m.cpu.requestNmi();
	else if(k == Kind::Irl) m.cpu.requestInterrupt(LEVEL, VEC_EXTERNAL);
	else
	{
		m.cpu.writeWord(IPRB, static_cast<uint16_t>(LEVEL << 8));
		m.cpu.writeWord(VCRC, static_cast<uint16_t>(VEC_FRT << 8));
		m.cpu.writeByte(TIER, TIER_ICIE);
		m.cpu.inputCapture();
	}
}

// FIRST runs, then the request is made, on the boundary between FIRST and the marker after it. Returns the PC stacked.
uint32_t afterOne(uint16_t first, Kind k)
{
	Machine m{first, OP_ADD1_R0};
	m.cpu.step();
	m.restore();
	request(m, k);
	return m.stackedPc();
}

void kinds()
{
	for(Kind k : {Kind::Nmi, Kind::Irl, Kind::Frt})
	{
		const std::string n = kindName(k);
		checkEq(n + " after STC: taken one instruction later", afterOne(OP_STC_SR_R2, k), CODE + 4);
		checkEq(n + " after NOP (control): taken at once", afterOne(OP_NOP, k), CODE + 2);
	}
}

void everyInstruction()
{
	for(const Op& op : HELD_OPS)
		checkEq(std::string("IRL after ") + op.name, afterOne(op.code, Kind::Irl), CODE + 4);
	checkEq("IRL after MOV.L @R1+ (control)", afterOne(OP_MOVL_LOAD, Kind::Irl), CODE + 2);
}

// Two in a row hold twice.
void twice()
{
	Machine m{OP_STC_SR_R2, OP_STC_SR_R2, OP_ADD1_R0};
	m.cpu.step();
	request(m, Kind::Irl);
	checkEq("IRL after STC, STC", m.stackedPc(), CODE + 6);
}

// The usual way to open the mask: a request already pending is taken after the instruction that follows LDC.
void unmask(bool ldc)
{
	Machine m{ldc ? OP_LDC_R4_SR : OP_NOP, OP_ADD1_R0};
	if(ldc) m.cpu.sr = SR_MASKED;
	request(m, Kind::Irl);
	if(ldc)
	{
		checkEq("a pending IRL, LDC lowering the mask", m.stackedPc(), CODE + 4);
		checkEq("a pending IRL, LDC: the instruction after ran", static_cast<uint32_t>(m.cpu.r[0]), 1);
	}
	else
		checkEq("a pending IRL, the mask already low (control)", m.stackedPc(), CODE);
}

// LDC that lowers the mask, then SLEEP: the request cannot come between them, SLEEP runs and the request wakes it.
void sleepAfterLdc()
{
	Machine m{OP_LDC_R4_SR, OP_SLEEP};
	m.cpu.sr = SR_MASKED;
	request(m, Kind::Irl);
	checkEq("a pending IRL, LDC then SLEEP: stacked past the SLEEP", m.stackedPc(), CODE + 4);
}

// A delay slot: the branch and its slot are one step, and a slot's LDC holds the boundary at the target.
void delaySlot()
{
	for(bool held : {true, false})
	{
		Machine m{OP_BRA_PLUS_8, held ? static_cast<uint16_t>(0x411E) : OP_NOP};	// LDC R1,GBR in the slot
		m.bus.writeWord(BRA_TARGET, OP_ADD1_R0);
		m.cpu.step();
		request(m, Kind::Irl);
		checkEq(held ? "IRL after LDC in a delay slot" : "IRL after NOP in a delay slot (control)",
			m.stackedPc(), held ? BRA_TARGET + 2 : BRA_TARGET);
	}
}

// The user break on the instruction after an LDC. Before it (6.3.2 item 3): taken before the first instruction
// where the interrupt is subsequently accepted, the one after. After the LDC itself (item 4): the same place.
// The controls break around an ADD.
void userBreak(uint16_t first, bool after, uint32_t want, const std::string& name)
{
	Machine m{first, OP_ADD1_R0};
	m.cpu.writeLong(BARA, after ? CODE : CODE + 2);
	m.cpu.writeWord(BBRA, BBR_FETCH);
	m.cpu.writeWord(BRCR, static_cast<uint16_t>(BRCR_UMD | (after ? BRCR_PCBA : 0)));
	checkEq(name, m.stackedPc(), want);
}

void userBreaks()
{
	userBreak(OP_STC_SR_R2, false, CODE + 4, "user break before the instruction after STC");
	userBreak(OP_ADD1_R0, false, CODE + 2, "user break before the instruction after ADD (control)");
	userBreak(OP_STC_SR_R2, true, CODE + 4, "user break after STC");
	userBreak(OP_ADD1_R0, true, CODE + 2, "user break after ADD (control)");
}

}

int main()
{
	kinds();
	everyInstruction();
	twice();
	unmask(true);
	unmask(false);
	sleepAfterLdc();
	delaySlot();
	userBreaks();
	std::printf("sh2_irq_hold: %d checks, %d failed\n", g_checks, g_failures);
	return g_failures ? 1 : 0;
}
