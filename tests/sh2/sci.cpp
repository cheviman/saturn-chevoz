/**
 *    Name:         sci.cpp
 *    Description:  The native SH-2's SCI transmitter (#149): drives the CPU's SCI registers (SMR,
 *                  BRR, SCR, TDR, SSR) at chosen cycles, as a program would, and checks each character
 *                  that leaves TxD and its cycle against the SH7604 hardware manual's bit-rate formula,
 *                  worked out here and not read from the emulator. The first draft was the local
 *                  worker's, reviewed.
 *    Version:      0.1.0
 *    Created:      22-11-2026
 *    Modified:     22-11-2026
 *    Author:       Sebastian Toyos
 */
#include "bus.h"
#include "sh2/sh2.h"

#include <array>
#include <cstdio>
#include <cstring>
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

// SCR bits: 13.2.6 (p. 339).
constexpr uint8_t SCR_TE = 0x20;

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

void sendChar(saturn::Sh2& cpu, uint8_t byte)
{
	cpu.writeByte(TDR, byte);
	cpu.writeByte(SSR, cpu.readByte(SSR) & ~SSR_TDRE);   // clear TDRE: read SSR, write it back with TDRE at 0
}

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

	return g_fail ? 1 : 0;
}
