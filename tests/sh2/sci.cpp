/**
 *    Name:         sci.cpp
 *    Description:  The native SH-2's SCI transmitter (#149): drives the CPU's SCI registers (SMR,
 *                  BRR, SCR, TDR, SSR) at chosen cycles, as a program would, and checks each character
 *                  that leaves TxD and its cycle against the SH7604 hardware manual's bit-rate formula,
 *                  worked out here and not read from the emulator. The first draft was the local
 *                  worker's, reviewed. The transmitter's interrupts (#351): TXI and TEI asked for and
 *                  withdrawn as the manual says, each at its cycle, also with the CPU asleep. --sci-out's flush
 *                  between frames writes the same characters and changes nothing of the CPU, and TXI and TEI with
 *                  one vector each keep their own request (#367). A request is a level held while
 *                  its flag and enable bit are 1 (#268, 5.2.5): the one the CPU takes stays asked for.
 *    Version:      0.3.1
 *    Created:      22-11-2026
 *    Modified:     02-12-2026
 *    Author:       Sebastian Toyos
 */
#include "bus.h"
#include "machine/state_io.h"
#include "sh2/sh2.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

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

// SCI register addresses: SH7604 hardware manual, section 13.2, table 13.2 (p. 335).
constexpr uint32_t SMR = 0xFFFFFE00;
constexpr uint32_t BRR = 0xFFFFFE01;
constexpr uint32_t SCR = 0xFFFFFE02;
constexpr uint32_t TDR = 0xFFFFFE03;
constexpr uint32_t SSR = 0xFFFFFE04;

// SSR bits: 13.2.7 (p. 342).
constexpr uint8_t SSR_TDRE = 0x80;
constexpr uint8_t SSR_TEND = 0x04;

// SCR bits: 13.2.6 (pp. 339-341).
constexpr uint8_t SCR_TIE = 0x80;
constexpr uint8_t SCR_TE = 0x20;
constexpr uint8_t SCR_TEIE = 0x04;

// The interrupt controller (#351): IPRB's bits 15-12 are the SCI's level (5.3.2, p. 90), VCRB's bits 14-8
// TXI's vector and its bits 6-0 TEI's (5.3.5, pp. 92-93).
constexpr uint32_t IPRB = 0xFFFFFE60;
constexpr uint32_t VCRB = 0xFFFFFE64;
constexpr int SCI_LEVEL_SHIFT = 12;
constexpr int TXI_VECTOR_SHIFT = 8;
constexpr int32_t SCI_LEVEL = 12;
constexpr int32_t TXI_VECTOR = 0x55;
constexpr int32_t TEI_VECTOR = 0x56;
constexpr int SR_IMASK_SHIFT = 4;           // SR's I3-I0 are its bits 7-4
constexpr int32_t SR_IMASK = 0xF << SR_IMASK_SHIFT;
constexpr uint32_t PROGRAM = 0x1000;        // NOPs, with the interrupts' vectors at HANDLER, NOPs too
constexpr uint32_t HANDLER = 0x2000;
constexpr uint32_t NOPS_SIZE = 0x100;
constexpr uint32_t STACK_TOP = 0x8000;
constexpr uint16_t OP_NOP = 0x0009;
constexpr int32_t DRY_MAX = 1000000;        // far longer than a character, so its end stops the jump

// The FRT's overflow interrupt (#367): TIER's OVIE (11.2.4), TCR's CKS at phi/8 (11.2.6) and FRC (table 11.2,
// p. 297); its level is IPRB's bits 11-8 (5.3.2, p. 90) and its vector VCRD's bits 14-8.
constexpr uint32_t TIER = 0xFFFFFE10;
constexpr uint32_t FRC_H = 0xFFFFFE12;
constexpr uint32_t FRC_L = 0xFFFFFE13;
constexpr uint32_t TCR = 0xFFFFFE16;
constexpr uint32_t VCRD = 0xFFFFFE68;
constexpr uint8_t TIER_OVIE = 0x02;
constexpr uint8_t TIER_ONE = 0x01;          // bit 0 is always 1
constexpr uint8_t FRC_LAST = 0xFF;          // both halves: FRC at H'FFFF, whose next count overflows
constexpr int FRT_LEVEL_SHIFT = 8;
constexpr int OVI_VECTOR_SHIFT = 8;
constexpr int32_t OVI_VECTOR = 0x57;
constexpr uint32_t OVI_HANDLER = 0x3000;    // apart from HANDLER, so the PC says which interrupt was taken
constexpr int FLUSH_STEPS = 64;             // steps compared after the frame's end, under NOPS_SIZE bytes of NOPs

// SMR bits: 13.2.5 (p. 336); bits 1-0 are CKS, the clock source n.
constexpr uint8_t SMR_CA = 0x80;    // Clocked synchronous
constexpr uint8_t SMR_CHR = 0x40;   // 7-bit data
constexpr uint8_t SMR_PE = 0x20;    // Parity enable
constexpr uint8_t SMR_STOP = 0x08;  // Two stop bits
constexpr uint8_t SMR_N1 = 0x01;    // CKS = 1: n = 1

// BRR values from the manual's table 13.3, the 28.7 MHz column (p. 348), the SH-2's clock on the Saturn.
// 9600 bit/s: n=0, N=22. 600 bit/s: n=1, N=92.
constexpr uint8_t BRR_9600 = 22;
constexpr uint8_t BRR_600 = 92;

struct Sent
{
	std::string name;
	int64_t cycle;
	uint8_t byte;
};

// Cycles per character, from the manual's BRR formula (13.2.8, p. 349) solved for cycles per bit,
// f/B: N = f / (256 x 2^(2n-1) x B) x 10^6 - 1 asynchronous, N = f / (32 x 2^(2n-1) x B) x 10^6 - 1 synchronous.
// Asynchronous: cycles/bit = 128 * 4^n * (N+1).
// Synchronous:  cycles/bit = 16 * 4^n * (N+1).
// Bits per character from table 13.11 (p. 355) and 13.3.4 (p. 371):
//   Asynchronous: 1 start + (8 or 7 data) + (1 if PE) + (1 or 2 stop).
//   Synchronous: 8.
int64_t cyclesPerChar(uint8_t smr, uint8_t brr)
{
	int n = smr & 0x03;
	int64_t pow4 = 1;
	for(int i = 0; i < n; i++)
		pow4 *= 4;
	int64_t n1 = static_cast<int64_t>(brr) + 1;
	int64_t cyclesPerBit;
	int64_t bits;
	if(smr & SMR_CA)
	{
		cyclesPerBit = 16 * pow4 * n1;
		bits = 8;
	}
	else
	{
		cyclesPerBit = 128 * pow4 * n1;
		int data = (smr & SMR_CHR) ? 7 : 8;
		int parity = (smr & SMR_PE) ? 1 : 0;
		int stop = (smr & SMR_STOP) ? 2 : 1;
		bits = 1 + data + parity + stop;
	}
	return cyclesPerBit * bits;
}

// The formula worked out by hand for the two rates, 8N1 (10 bits): 128 x 1 x 23 x 10 = 29440 and
// 128 x 4 x 93 x 10 = 476160; main checks cyclesPerChar gives the same.
constexpr int64_t EXPECTED_9600 = 29440;
constexpr int64_t EXPECTED_600 = 476160;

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

// Is this interrupt waiting for the CPU to take it?
bool pending(const saturn::Sh2& cpu, int32_t vector)
{
	for(const auto& q : cpu.irqPending)
		if(q.level == SCI_LEVEL && q.vector == vector)
			return true;
	return false;
}

// A CPU about to run NOPs with every interrupt masked, the SCI's level and vectors set, and its SCI at 9600
// 8N1 with `scr`.
void interruptSetup(saturn::Sh2& cpu, FlatBus& bus, uint8_t scr)
{
	cpu.reset();
	for(uint32_t a = 0; a < NOPS_SIZE; a += 2)
	{
		bus.writeWord(PROGRAM + a, OP_NOP);
		bus.writeWord(HANDLER + a, OP_NOP);
	}
	bus.writeLong(static_cast<uint32_t>(TXI_VECTOR) * 4, HANDLER);
	bus.writeLong(static_cast<uint32_t>(TEI_VECTOR) * 4, HANDLER);
	cpu.vbr = 0;
	cpu.pc = PROGRAM;
	cpu.r[15] = static_cast<int32_t>(STACK_TOP);
	cpu.sr |= SR_IMASK;
	cpu.cycles = 0;
	cpu.writeWord(IPRB, SCI_LEVEL << SCI_LEVEL_SHIFT);
	cpu.writeWord(VCRB, (TXI_VECTOR << TXI_VECTOR_SHIFT) | TEI_VECTOR);
	cpu.writeByte(SMR, 0x00);
	cpu.writeByte(BRR, BRR_9600);
	cpu.writeByte(SCR, scr);
}

// The CPU's whole save state (#264).
std::vector<uint8_t> stateOf(saturn::Sh2& cpu)
{
	saturn::StateIo out;
	cpu.serialize(out);
	return out.data;
}

// The interrupts waiting, level:vector, in the queue's order.
std::string queueOf(const saturn::Sh2& cpu)
{
	std::string text = "[";
	for(const auto& q : cpu.irqPending)
		text += " " + std::to_string(q.level) + ":" + std::to_string(q.vector);
	return text + " ]";
}

// What sciOut was given: cycle=byte.
std::string linesOf(const std::vector<Sent>& sent)
{
	std::string text = "[";
	for(const Sent& c : sent)
		text += " " + std::to_string(c.cycle) + "=" + std::to_string(c.byte);
	return text + " ]";
}

void sendChar(saturn::Sh2& cpu, uint8_t byte)
{
	cpu.writeByte(TDR, byte);
	cpu.writeByte(SSR, cpu.readByte(SSR) & ~SSR_TDRE);   // clear TDRE: read SSR, write it back with TDRE at 0
}

// The end of a frame at cycle `end` (#367): a character that started at `start`, with TEIE set, and an FRT one
// cycle before it overflows with OVIE set, both at SCI_LEVEL and masked. `out` is --sci-out.
struct FrameEnd
{
	// On the heap: its 1 MB is all of a Windows program's stack.
	std::unique_ptr<FlatBus> bus = std::make_unique<FlatBus>();
	saturn::Sh2 cpu{ *bus, "master" };
	std::vector<Sent> sent;

	FrameEnd(int64_t start, int64_t end, bool out)
	{
		interruptSetup(cpu, *bus, SCR_TE);
		for(uint32_t a = 0; a < NOPS_SIZE; a += 2)
			bus->writeWord(OVI_HANDLER + a, OP_NOP);
		bus->writeLong(static_cast<uint32_t>(OVI_VECTOR) * 4, OVI_HANDLER);
		cpu.writeWord(IPRB, (SCI_LEVEL << SCI_LEVEL_SHIFT) | (SCI_LEVEL << FRT_LEVEL_SHIFT));
		cpu.writeWord(VCRD, OVI_VECTOR << OVI_VECTOR_SHIFT);
		if(out)
			cpu.sciOut = [this](const saturn::Sh2& c, int64_t cycle, uint8_t byte) { sent.push_back({c.name, cycle, byte}); };
		cpu.cycles = start;
		sendChar(cpu, 'a');
		cpu.writeByte(SCR, SCR_TE | SCR_TEIE);
		cpu.writeByte(TCR, 0x00);
		cpu.writeByte(FRC_H, FRC_LAST);
		cpu.writeByte(FRC_L, FRC_LAST);
		cpu.writeByte(TIER, TIER_OVIE | TIER_ONE);
		cpu.frt.remainder = cpu.frt.period - 1;   // the next cycle counts
		cpu.cycles = end;
	}
};

}

int main()
{
	static FlatBus bus;

	// Sanity: the formula must reproduce the manual's table 13.3 values.
	if(cyclesPerChar(0x00, BRR_9600) != EXPECTED_9600 || cyclesPerChar(SMR_N1, BRR_600) != EXPECTED_600)
	{
		std::printf("FAIL sanity: cyclesPerChar(9600)=%lld cyclesPerChar(600)=%lld\n",
			(long long)cyclesPerChar(0x00, BRR_9600), (long long)cyclesPerChar(SMR_N1, BRR_600));
		return 1;
	}

	// 1. back_to_back_9600
	{
		saturn::Sh2 cpu(bus, "master");
		cpu.reset();
		std::vector<Sent> sent;
		cpu.sciOut = [&](const saturn::Sh2& c, int64_t cycle, uint8_t byte) { sent.push_back({c.name, cycle, byte}); };

		cpu.cycles = 1000;
		cpu.writeByte(SMR, 0x00);
		cpu.writeByte(BRR, BRR_9600);
		cpu.writeByte(SCR, SCR_TE);

		int64_t C = cyclesPerChar(0x00, BRR_9600);
		int64_t T0 = 2000;

		cpu.cycles = T0;
		sendChar(cpu, 'H');

		uint8_t ssr = cpu.readByte(SSR);
		bool tdre = ssr & SSR_TDRE;
		bool tend = ssr & SSR_TEND;
		bool pass = tdre && !tend && sent.empty();
		if(!pass)
			fail("back_to_back_9600", "after send: TDRE=" + std::to_string(tdre) + " TEND=" + std::to_string(tend) + " sent=" + std::to_string(sent.size()));
		else
			ok("back_to_back_9600");

		cpu.cycles = 2100;
		sendChar(cpu, 'i');
		cpu.cycles = 2101;
		ssr = cpu.readByte(SSR);
		tdre = ssr & SSR_TDRE;
		if(tdre)
			fail("back_to_back_9600", "at 2101 TDRE should be 0 (TSR busy)");
		else
			ok("back_to_back_9600");

		cpu.cycles = T0 + C - 1;
		ssr = cpu.readByte(SSR);
		tdre = ssr & SSR_TDRE;
		if(tdre || !sent.empty())
			fail("back_to_back_9600", "at T0+C-1 TDRE=" + std::to_string(tdre) + " sent=" + std::to_string(sent.size()));
		else
			ok("back_to_back_9600");

		cpu.cycles = T0 + C + 500;
		ssr = cpu.readByte(SSR);
		tdre = ssr & SSR_TDRE;
		tend = ssr & SSR_TEND;
		bool pass2 = tdre && !tend && sent.size() == 1 && sent[0].name == "master" && sent[0].cycle == T0 + C && sent[0].byte == 'H';
		if(!pass2)
			fail("back_to_back_9600", "at T0+C+500: TDRE=" + std::to_string(tdre) + " TEND=" + std::to_string(tend) + " sent=" + std::to_string(sent.size()));
		else
			ok("back_to_back_9600");

		cpu.cycles = T0 + 2 * C + 7777;
		ssr = cpu.readByte(SSR);
		tend = ssr & SSR_TEND;
		bool pass3 = tend && sent.size() == 2 && sent[1].name == "master" && sent[1].cycle == T0 + 2 * C && sent[1].byte == 'i';
		if(!pass3)
			fail("back_to_back_9600", "at T0+2C+7777: TEND=" + std::to_string(tend) + " sent=" + std::to_string(sent.size()));
		else
			ok("back_to_back_9600");
	}

	// 2. rate_600
	{
		saturn::Sh2 cpu(bus, "master");
		cpu.reset();
		std::vector<Sent> sent;
		cpu.sciOut = [&](const saturn::Sh2& c, int64_t cycle, uint8_t byte) { sent.push_back({c.name, cycle, byte}); };

		cpu.cycles = 0;
		cpu.writeByte(SMR, SMR_N1);
		cpu.writeByte(BRR, BRR_600);
		cpu.writeByte(SCR, SCR_TE);

		int64_t C = cyclesPerChar(SMR_N1, BRR_600);
		int64_t T1 = 5000;

		cpu.cycles = T1;
		sendChar(cpu, 'S');

		cpu.cycles = T1 + C - 1;
		if(!sent.empty())
			fail("rate_600", "sent before T1+C-1");
		else
			ok("rate_600");

		cpu.cycles = T1 + C;
		cpu.readByte(SSR);
		bool pass = sent.size() == 1 && sent[0].name == "master" && sent[0].cycle == T1 + C && sent[0].byte == 'S';
		if(!pass)
			fail("rate_600", "at T1+C: sent=" + std::to_string(sent.size()));
		else
			ok("rate_600");
	}

	// 3. seven_bit_parity_two_stop
	{
		saturn::Sh2 cpu(bus, "master");
		cpu.reset();
		std::vector<Sent> sent;
		cpu.sciOut = [&](const saturn::Sh2& c, int64_t cycle, uint8_t byte) { sent.push_back({c.name, cycle, byte}); };

		uint8_t smr = SMR_CHR | SMR_PE | SMR_STOP;
		cpu.cycles = 0;
		cpu.writeByte(SMR, smr);
		cpu.writeByte(BRR, 0);
		cpu.writeByte(SCR, SCR_TE);

		int64_t C = cyclesPerChar(smr, 0);
		if(C != 1408)
		{
			fail("seven_bit_parity_two_stop", "C=" + std::to_string(C) + " expected 1408");
			return g_fail;
		}
		ok("seven_bit_parity_two_stop");

		int64_t T = 1000;
		cpu.cycles = T;
		sendChar(cpu, 0xC1);

		cpu.cycles = T + C;
		cpu.readByte(SSR);
		bool pass = sent.size() == 1 && sent[0].cycle == T + C && sent[0].byte == 0x41;
		if(!pass)
			fail("seven_bit_parity_two_stop", "byte=" + std::to_string(sent.empty() ? -1 : sent[0].byte) + " expected 0x41");
		else
			ok("seven_bit_parity_two_stop");
	}

	// 4. synchronous
	{
		saturn::Sh2 cpu(bus, "master");
		cpu.reset();
		std::vector<Sent> sent;
		cpu.sciOut = [&](const saturn::Sh2& c, int64_t cycle, uint8_t byte) { sent.push_back({c.name, cycle, byte}); };

		uint8_t smr = SMR_CA;
		cpu.cycles = 0;
		cpu.writeByte(SMR, smr);
		cpu.writeByte(BRR, 3);
		cpu.writeByte(SCR, SCR_TE);

		int64_t C = cyclesPerChar(smr, 3);
		if(C != 512)
		{
			fail("synchronous", "C=" + std::to_string(C) + " expected 512");
			return g_fail;
		}
		ok("synchronous");

		int64_t T = 1000;
		cpu.cycles = T;
		sendChar(cpu, 0xA5);

		cpu.cycles = T + C;
		cpu.readByte(SSR);
		bool pass = sent.size() == 1 && sent[0].cycle == T + C && sent[0].byte == 0xA5;
		if(!pass)
			fail("synchronous", "byte=" + std::to_string(sent.empty() ? -1 : sent[0].byte) + " expected 0xA5");
		else
			ok("synchronous");
	}

	// 5. te_off_sends_nothing
	{
		saturn::Sh2 cpu(bus, "master");
		cpu.reset();
		std::vector<Sent> sent;
		cpu.sciOut = [&](const saturn::Sh2& c, int64_t cycle, uint8_t byte) { sent.push_back({c.name, cycle, byte}); };

		cpu.cycles = 0;
		cpu.writeByte(SMR, 0x00);
		cpu.writeByte(BRR, BRR_9600);
		cpu.writeByte(SCR, 0x00);

		int64_t C = cyclesPerChar(0x00, BRR_9600);
		int64_t T = 1000;

		cpu.cycles = T;
		cpu.writeByte(TDR, 'X');
		cpu.writeByte(SSR, cpu.readByte(SSR) & ~SSR_TDRE);

		uint8_t ssr = cpu.readByte(SSR);
		bool tdre = ssr & SSR_TDRE;
		if(!tdre)
			fail("te_off_sends_nothing", "TDRE should be 1 (locked while TE is 0)");
		else
			ok("te_off_sends_nothing");

		cpu.cycles = T + 10 * C;
		cpu.readByte(SSR);
		cpu.sciFlush();
		if(!sent.empty())
			fail("te_off_sends_nothing", "sent=" + std::to_string(sent.size()) + " expected 0");
		else
			ok("te_off_sends_nothing");
	}

	// 6. te_off_mid_character
	{
		saturn::Sh2 cpu(bus, "master");
		cpu.reset();
		std::vector<Sent> sent;
		cpu.sciOut = [&](const saturn::Sh2& c, int64_t cycle, uint8_t byte) { sent.push_back({c.name, cycle, byte}); };

		cpu.cycles = 0;
		cpu.writeByte(SMR, 0x00);
		cpu.writeByte(BRR, BRR_9600);
		cpu.writeByte(SCR, SCR_TE);

		int64_t C = cyclesPerChar(0x00, BRR_9600);
		int64_t T = 1000;

		cpu.cycles = T;
		sendChar(cpu, 'A');

		cpu.cycles = T + C / 2;
		cpu.writeByte(SCR, 0x00);

		uint8_t ssr = cpu.readByte(SSR);
		bool tdre = ssr & SSR_TDRE;
		bool tend = ssr & SSR_TEND;
		if(!tdre || !tend)
			fail("te_off_mid_character", "after TE off: TDRE=" + std::to_string(tdre) + " TEND=" + std::to_string(tend));
		else
			ok("te_off_mid_character");

		cpu.cycles = T + 2 * C;
		cpu.readByte(SSR);
		cpu.sciFlush();
		if(!sent.empty())
			fail("te_off_mid_character", "sent=" + std::to_string(sent.size()) + " expected 0");
		else
			ok("te_off_mid_character");
	}

	// 7. te_off_after_end
	{
		saturn::Sh2 cpu(bus, "master");
		cpu.reset();
		std::vector<Sent> sent;
		cpu.sciOut = [&](const saturn::Sh2& c, int64_t cycle, uint8_t byte) { sent.push_back({c.name, cycle, byte}); };

		cpu.cycles = 0;
		cpu.writeByte(SMR, 0x00);
		cpu.writeByte(BRR, BRR_9600);
		cpu.writeByte(SCR, SCR_TE);

		int64_t C = cyclesPerChar(0x00, BRR_9600);
		int64_t T = 1000;

		cpu.cycles = T;
		sendChar(cpu, 'B');

		cpu.cycles = T + C + 100;
		cpu.writeByte(SCR, 0x00);

		cpu.sciFlush();
		bool pass = sent.size() == 1 && sent[0].cycle == T + C && sent[0].byte == 'B';
		if(!pass)
			fail("te_off_after_end", "sent=" + std::to_string(sent.size()));
		else
			ok("te_off_after_end");
	}

	// 8. flush_without_poll
	{
		saturn::Sh2 cpu(bus, "master");
		cpu.reset();
		std::vector<Sent> sent;
		cpu.sciOut = [&](const saturn::Sh2& c, int64_t cycle, uint8_t byte) { sent.push_back({c.name, cycle, byte}); };

		cpu.cycles = 0;
		cpu.writeByte(SMR, 0x00);
		cpu.writeByte(BRR, BRR_9600);
		cpu.writeByte(SCR, SCR_TE);

		int64_t C = cyclesPerChar(0x00, BRR_9600);
		int64_t T = 1000;

		cpu.cycles = T;
		sendChar(cpu, 'C');

		cpu.cycles = T + 10;
		sendChar(cpu, 'D');

		cpu.cycles = T + 2 * C + 50;
		cpu.sciFlush();

		bool pass = sent.size() == 2 && sent[0].cycle == T + C && sent[0].byte == 'C' && sent[1].cycle == T + 2 * C && sent[1].byte == 'D';
		if(!pass)
			fail("flush_without_poll", "sent=" + std::to_string(sent.size()));
		else
			ok("flush_without_poll");
	}

	// 9. run_dry_stops_before_end
	{
		saturn::Sh2 cpu(bus, "master");
		cpu.reset();
		std::vector<Sent> sent;
		cpu.sciOut = [&](const saturn::Sh2& c, int64_t cycle, uint8_t byte) { sent.push_back({c.name, cycle, byte}); };

		cpu.cycles = 0;
		cpu.writeByte(SMR, 0x00);
		cpu.writeByte(BRR, BRR_9600);
		cpu.writeByte(SCR, SCR_TE);

		int64_t C = cyclesPerChar(0x00, BRR_9600);
		int64_t T = 1000;

		cpu.cycles = T;
		sendChar(cpu, 'E');

		// No timer is running after reset, so the end of the character is the only thing that stops the jump.
		cpu.cycles = T + C - 1000;
		cpu.runDry(1000000);
		if(cpu.cycles != T + C - 1)
			fail("run_dry_stops_before_end", "cycles=" + std::to_string(cpu.cycles) + " expected T+C-1=" + std::to_string(T + C - 1));
		else if(!sent.empty())
			fail("run_dry_stops_before_end", "sent=" + std::to_string(sent.size()) + " expected 0");
		else
			ok("run_dry_stops_before_end");

		cpu.cycles = T + C - 1;
		int32_t ret = cpu.runDry(1000000);
		if(ret != 0)
			fail("run_dry_stops_before_end", "runDry at T+C-1 returned " + std::to_string(ret) + " expected 0");
		else
			ok("run_dry_stops_before_end");

		cpu.cycles = T + C + 5;
		cpu.runDry(1000000);
		bool pass = sent.size() == 1 && sent[0].cycle == T + C && sent[0].byte == 'E';
		if(!pass)
			fail("run_dry_stops_before_end", "sent=" + std::to_string(sent.size()));
		else
			ok("run_dry_stops_before_end");
	}

	// 10. slave_name
	{
		saturn::Sh2 cpu(bus, "slave");
		cpu.reset();
		std::vector<Sent> sent;
		cpu.sciOut = [&](const saturn::Sh2& c, int64_t cycle, uint8_t byte) { sent.push_back({c.name, cycle, byte}); };

		cpu.cycles = 0;
		cpu.writeByte(SMR, SMR_N1);
		cpu.writeByte(BRR, BRR_600);
		cpu.writeByte(SCR, SCR_TE);

		int64_t C = cyclesPerChar(SMR_N1, BRR_600);
		int64_t T1 = 5000;

		cpu.cycles = T1;
		sendChar(cpu, 'S');

		cpu.cycles = T1 + C;
		cpu.readByte(SSR);
		bool pass = sent.size() == 1 && sent[0].name == "slave" && sent[0].cycle == T1 + C && sent[0].byte == 'S';
		if(!pass)
			fail("slave_name", "name=" + (sent.empty() ? "none" : sent[0].name) + " expected slave");
		else
			ok("slave_name");
	}

	// 11. The transmitter's interrupts (#351).
	{
		constexpr int64_t T = 1000;
		const int64_t C = cyclesPerChar(0x00, BRR_9600);

		// TIE and TEIE at 0: the flags two characters raise ask for nothing.
		{
			saturn::Sh2 cpu(bus, "master");
			interruptSetup(cpu, bus, SCR_TE);
			cpu.cycles = T;
			sendChar(cpu, 'a');
			sendChar(cpu, 'b');
			cpu.cycles = T + 3 * C;
			cpu.step();
			const uint8_t ssr = cpu.readByte(SSR);
			check((ssr & SSR_TDRE) && (ssr & SSR_TEND) && cpu.irqPending.empty(), "irq_disabled",
				"pending=" + std::to_string(cpu.irqPending.size()) + " SSR=" + std::to_string(ssr));
		}

		// TXI: asked for with TDRE and TIE at 1, withdrawn when TDRE is cleared with TSR busy, asked for again
		// at the cycle TDR is loaded, with no access to the SCI, and withdrawn when TIE is cleared.
		{
			saturn::Sh2 cpu(bus, "master");
			interruptSetup(cpu, bus, SCR_TE);
			cpu.cycles = T;
			sendChar(cpu, 'a');
			cpu.writeByte(SCR, SCR_TE | SCR_TIE);
			check(pending(cpu, TXI_VECTOR) && !pending(cpu, TEI_VECTOR), "txi_tie_set", "not asked for with TDRE and TIE at 1");
			sendChar(cpu, 'b');
			check(!pending(cpu, TXI_VECTOR), "txi_tdre_cleared", "still asked for with TDRE at 0");
			cpu.cycles = T + C - 1;
			cpu.step();
			check(!pending(cpu, TXI_VECTOR), "txi_before_load", "asked for before the load");
			cpu.cycles = T + C;
			cpu.step();
			check(pending(cpu, TXI_VECTOR), "txi_at_load", "not asked for at the load");
			cpu.writeByte(SCR, SCR_TE);
			check(!pending(cpu, TXI_VECTOR), "txi_tie_cleared", "still asked for with TIE at 0");
		}

		// With TSR free, TDRE's clear loads TDR at once and sets TDRE again: another request, though TDRE is 1
		// both before and after the program's write. The first one, TIE's, is taken by the CPU, and stays asked for:
		// the request is a level held while TDRE and TIE are 1 (5.2.5, p. 86; #268).
		{
			saturn::Sh2 cpu(bus, "master");
			interruptSetup(cpu, bus, SCR_TE | SCR_TIE);
			cpu.cycles = T;
			cpu.sr &= ~SR_IMASK;
			cpu.step();
			check(cpu.pc >= HANDLER && cpu.pc < HANDLER + NOPS_SIZE && pending(cpu, TXI_VECTOR), "txi_taken",
				"PC=" + std::to_string(cpu.pc));
			check(((cpu.sr & SR_IMASK) >> SR_IMASK_SHIFT) == SCI_LEVEL, "txi_level", "SR=" + std::to_string(cpu.sr));
			sendChar(cpu, 'a');
			check(pending(cpu, TXI_VECTOR), "txi_load_at_once", "the load with TSR free asked for nothing");
		}

		// TEI: at the end of the last character, not of the one before it, and withdrawn when TEIE is cleared.
		{
			saturn::Sh2 cpu(bus, "master");
			interruptSetup(cpu, bus, SCR_TE);
			cpu.cycles = T;
			sendChar(cpu, 'a');
			sendChar(cpu, 'b');
			cpu.writeByte(SCR, SCR_TE | SCR_TEIE);
			cpu.cycles = T + C;
			cpu.step();
			check(!pending(cpu, TEI_VECTOR), "tei_next_waits", "asked for with a character still to send");
			cpu.cycles = T + 2 * C - 1;
			cpu.step();
			check(!pending(cpu, TEI_VECTOR), "tei_before_end", "asked for before the end");
			cpu.cycles = T + 2 * C;
			cpu.step();
			check(pending(cpu, TEI_VECTOR) && !pending(cpu, TXI_VECTOR), "tei_at_end", "not asked for at the end, or TXI is");
			cpu.writeByte(SCR, SCR_TE);
			check(!pending(cpu, TEI_VECTOR), "tei_teie_cleared", "still asked for with TEIE at 0");
		}

		// A sleeping CPU is woken by the step at the end's cycle: the dry jump stops one cycle before, and with
		// the end reached and the interrupt to be taken there is no jump.
		{
			saturn::Sh2 cpu(bus, "master");
			interruptSetup(cpu, bus, SCR_TE);
			cpu.cycles = T;
			sendChar(cpu, 'a');
			cpu.writeByte(SCR, SCR_TE | SCR_TEIE);
			cpu.sr &= ~SR_IMASK;
			cpu.sleeping = true;
			const int32_t jump = cpu.runDry(DRY_MAX);
			check(jump == C - 1 && cpu.cycles == T + C - 1, "sleep_jump", "jumped " + std::to_string(jump));
			cpu.step();
			check(cpu.sleeping && cpu.cycles == T + C, "sleep_before_end", "cycles=" + std::to_string(cpu.cycles));
			check(cpu.runDry(DRY_MAX) == 0 && cpu.cycles == T + C, "sleep_no_jump", "cycles=" + std::to_string(cpu.cycles));
			cpu.step();
			check(!cpu.sleeping && cpu.pc >= HANDLER && cpu.pc < HANDLER + NOPS_SIZE, "sleep_woken",
				"PC=" + std::to_string(cpu.pc));
		}
	}

	// 12. --sci-out's flush between frames (#367) gives the characters that ended and changes nothing of the CPU.
	// The frame ends at the cycle the character does, and the next step's FRT count overflows, so TEI and OVI are
	// asked for together at one level. A flush that asked for TEI itself put it first, and the CPU took it first.
	{
		constexpr int64_t T = 1000;
		const int64_t C = cyclesPerChar(0x00, BRR_9600);

		for(const bool taken : { false, true })
		{
			const std::string prefix = taken ? "flush_taken" : "flush_masked";
			FrameEnd without(T, T + C, false), with(T, T + C, true);
			with.cpu.sciFlush();
			check(with.sent.size() == 1 && with.sent[0].cycle == T + C && with.sent[0].byte == 'a',
				(prefix + "_line").c_str(), "wrote " + linesOf(with.sent));
			check(stateOf(with.cpu) == stateOf(without.cpu), (prefix + "_state").c_str(),
				"the flush changed the CPU: queue " + queueOf(with.cpu) + ", without it " + queueOf(without.cpu));
			if(taken)
			{
				without.cpu.sr &= ~SR_IMASK;
				with.cpu.sr &= ~SR_IMASK;
			}
			saturn::Sh2* cpus[2] = { &without.cpu, &with.cpu };
			std::string order[2];
			uint32_t last[2] = { PROGRAM, PROGRAM };
			bool same = true, bothAsked = false;
			std::string why;
			for(int i = 0; i < FLUSH_STEPS; i++)
			{
				for(int k = 0; k < 2; k++)
				{
					cpus[k]->step();
					const uint32_t where = static_cast<uint32_t>(cpus[k]->pc) & ~(NOPS_SIZE - 1);
					if(where != last[k])
						order[k] += where == HANDLER ? " TEI" : where == OVI_HANDLER ? " OVI" : " elsewhere";
					last[k] = where;
				}
				// Masked, both wait; taken, the first one's level keeps the other waiting, and the one taken stays
				// asked for while its flag and enable bit are 1 (#268).
				if(without.cpu.irqPending.size() == 2u) bothAsked = true;
				if(same && stateOf(with.cpu) != stateOf(without.cpu))
				{
					same = false;
					why = "step " + std::to_string(i + 1) + ": queue " + queueOf(with.cpu) + ", without the flush "
						+ queueOf(without.cpu) + "; taken" + order[1] + ", without it" + order[0];
				}
			}
			check(same, (prefix + "_steps").c_str(), why);
			check(order[0] == order[1], (prefix + "_order").c_str(), "taken" + order[1] + ", without the flush" + order[0]);
			check(bothAsked && (!taken || !order[0].empty()), (prefix + "_both_asked").c_str(),
				"the case isn't there: queue " + queueOf(without.cpu) + ", taken" + order[0]);
			check(with.sent.size() == 1, (prefix + "_once").c_str(), "wrote " + linesOf(with.sent));
		}

		// What the flush writes is what the steps would: TSR's character and the one that waited in TDR, with their
		// cycles and their 7 bits, each once, and then the next one.
		{
			constexpr uint8_t SECOND = 0xC2, SEVEN_BITS = 0x7F;
			const int64_t C7 = cyclesPerChar(SMR_CHR, BRR_9600);
			std::string none;
			for(int k = 0; k < 3; k++)   // no flush, one after both ended, one after each
			{
				saturn::Sh2 cpu(bus, "master");
				interruptSetup(cpu, bus, SCR_TE);
				std::vector<Sent> sent;
				cpu.sciOut = [&](const saturn::Sh2& c, int64_t cycle, uint8_t byte) { sent.push_back({c.name, cycle, byte}); };
				cpu.writeByte(SMR, SMR_CHR);
				cpu.cycles = T;
				sendChar(cpu, 'a');
				sendChar(cpu, SECOND);
				if(k == 2)
				{
					cpu.cycles = T + C7;
					cpu.sciFlush();
					check(sent.size() == 1, "flush_first_only", "wrote " + linesOf(sent));
				}
				cpu.cycles = T + 2 * C7;
				if(k != 0)
				{
					cpu.sciFlush();
					check(sent.size() == 2, "flush_both", "wrote " + linesOf(sent));
					cpu.sciFlush();
					check(sent.size() == 2, "flush_again", "wrote " + linesOf(sent));
				}
				cpu.step();
				const int64_t start = cpu.cycles;
				sendChar(cpu, 'c');
				cpu.cycles = start + C7;
				cpu.step();
				if(k == 0)
				{
					none = linesOf(sent);
					check(sent.size() == 3 && sent[0].cycle == T + C7 && sent[0].byte == 'a'
						&& sent[1].cycle == T + 2 * C7 && sent[1].byte == (SECOND & SEVEN_BITS)
						&& sent[2].cycle == start + C7 && sent[2].byte == 'c', "flush_none_lines", "wrote " + none);
				}
				else check(linesOf(sent) == none, k == 1 ? "flush_both_lines" : "flush_each_lines",
					"wrote " + linesOf(sent) + ", without it " + none);
			}
		}

		// A reset after the flush: the next character is another one, and is written.
		{
			FrameEnd end(T, T + C, true);
			end.cpu.sciFlush();
			end.cpu.reset();
			end.cpu.writeByte(BRR, BRR_9600);
			end.cpu.writeByte(SCR, SCR_TE);
			const int64_t start = end.cpu.cycles;
			sendChar(end.cpu, 'r');
			end.cpu.cycles = start + C;
			end.cpu.sciFlush();
			check(end.sent.size() == 2 && end.sent[1].cycle == start + C && end.sent[1].byte == 'r', "flush_reset",
				"wrote " + linesOf(end.sent));
		}

		// A state saved at the frame's end: the run that loads it doesn't write again the character the frame's
		// own run wrote, and writes the next one.
		{
			FrameEnd saved(T, T + C, true), loaded(T, T, true);
			saved.cpu.sciFlush();
			saturn::StateIo in(stateOf(saved.cpu));
			loaded.cpu.serialize(in);
			loaded.cpu.step();
			check(loaded.sent.empty(), "flush_loaded", "wrote " + linesOf(loaded.sent));
			const int64_t start = loaded.cpu.cycles;
			sendChar(loaded.cpu, 'n');
			loaded.cpu.cycles = start + C;
			loaded.cpu.sciFlush();
			check(loaded.sent.size() == 1 && loaded.sent[0].cycle == start + C && loaded.sent[0].byte == 'n',
				"flush_loaded_next", "wrote " + linesOf(loaded.sent));
		}
	}

	// 13. TXI and TEI with one vector, STXV equal to STEV in VCRB (#367): the interrupt controller receives each request
	// individually (13.4, p. 380), so clearing one's enable bit leaves the other's request, and the
	// queue holds two requests with one vector or two (#268). Two vectors are the control.
	for(const bool shared : { true, false })
	{
		const int32_t tei = shared ? TXI_VECTOR : TEI_VECTOR;
		const std::string prefix = shared ? "one_vector" : "two_vectors";
		// With nothing sent TDRE and TEND are 1 (13.2.7), so TIE and TEIE ask for both.
		const auto askBoth = [&](saturn::Sh2& cpu) {
			interruptSetup(cpu, bus, SCR_TE);
			cpu.writeWord(VCRB, (TXI_VECTOR << TXI_VECTOR_SHIFT) | tei);
			cpu.writeByte(SCR, SCR_TE | SCR_TIE | SCR_TEIE);
			check(pending(cpu, TXI_VECTOR) && pending(cpu, tei) && cpu.irqPending.size() == 2u,
				(prefix + "_both_asked").c_str(), "queue " + queueOf(cpu));
		};

		// TIE cleared: TEI waits still, and is taken, and stays asked for while TEND and TEIE are 1 (#268).
		{
			saturn::Sh2 cpu(bus, "master");
			askBoth(cpu);
			cpu.writeByte(SCR, SCR_TE | SCR_TEIE);
			check(pending(cpu, tei) && cpu.irqPending.size() == 1, (prefix + "_tie_cleared").c_str(), "queue " + queueOf(cpu));
			cpu.sr &= ~SR_IMASK;
			cpu.step();
			check(cpu.pc >= HANDLER && cpu.pc < HANDLER + NOPS_SIZE && pending(cpu, tei) && cpu.irqPending.size() == 1,
				(prefix + "_tei_taken").c_str(), "PC=" + std::to_string(cpu.pc) + " queue " + queueOf(cpu));
		}

		// TEIE cleared: TXI waits still, and goes when TIE is cleared.
		{
			saturn::Sh2 cpu(bus, "master");
			askBoth(cpu);
			cpu.writeByte(SCR, SCR_TE | SCR_TIE);
			check(pending(cpu, TXI_VECTOR) && cpu.irqPending.size() == 1, (prefix + "_teie_cleared").c_str(), "queue " + queueOf(cpu));
			cpu.writeByte(SCR, SCR_TE);
			check(cpu.irqPending.empty(), (prefix + "_teie_then_tie").c_str(), "queue " + queueOf(cpu));
		}

		// TIE and then TEIE cleared, and the two at once: nothing is asked for, nothing waits.
		{
			saturn::Sh2 cpu(bus, "master");
			askBoth(cpu);
			cpu.writeByte(SCR, SCR_TE | SCR_TEIE);
			cpu.writeByte(SCR, SCR_TE);
			check(cpu.irqPending.empty(), (prefix + "_tie_then_teie").c_str(), "queue " + queueOf(cpu));
			askBoth(cpu);
			cpu.writeByte(SCR, SCR_TE);
			check(cpu.irqPending.empty(), (prefix + "_both_cleared").c_str(), "queue " + queueOf(cpu));
		}

		// Both asked for at once: TXI goes first (table 5.4, p. 88, 1 against TEI's 0 in IPRB's bits 15-12; table
		// 13.13). With one vector the program can't tell which it got. TEI's handler is apart, so the PC says which
		// was taken: both stay asked for (#268).
		if(!shared)
		{
			saturn::Sh2 cpu(bus, "master");
			askBoth(cpu);
			for(uint32_t a = 0; a < NOPS_SIZE; a += 2)
				bus.writeWord(OVI_HANDLER + a, OP_NOP);
			bus.writeLong(static_cast<uint32_t>(TEI_VECTOR) * 4, OVI_HANDLER);
			cpu.sr &= ~SR_IMASK;
			cpu.step();
			check(cpu.pc >= HANDLER && cpu.pc < HANDLER + NOPS_SIZE && pending(cpu, TXI_VECTOR) && pending(cpu, TEI_VECTOR),
				"two_vectors_txi_first", "PC=" + std::to_string(cpu.pc) + " queue " + queueOf(cpu));
			bus.writeLong(static_cast<uint32_t>(TEI_VECTOR) * 4, HANDLER);
		}
	}

	return g_fail ? 1 : 0;
}
