/**
 *    Name:         sci_rx.cpp
 *    Description:  The SH-2's SCI receiver (#348): characters put on RxD at chosen cycles, as a sender would, and the
 *                  SCI's registers read as a program would. Every expected cycle and value is arithmetic on the SH7604
 *                  hardware manual, section 13: the bit time of BRR's formula (13.2.8), a bit read in its middle
 *                  (figure 13.21, p. 382), RDR and the flags at the first stop bit's sample (13.3.2), tables 13.12 and
 *                  13.14 for the errors, 13.3.3 for the multiprocessor bit, 13.3.4 for the clocked mode. Each error
 *                  case has its control, the same with nothing wrong. The DMAC started by RXI and TXI (#352): 9.2.6, 13.4.
 *    Version:      0.1.1
 *    Created:      26-12-2026
 *    Modified:     27-12-2026 (0.1.1: #352)
 *    Author:       Sebastian Toyos
 */
#include "bus.h"
#include "machine/state_io.h"
#include "sh2/sh2.h"

#include <array>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace
{

using saturn::SciChar;
using saturn::SciFormat;

// 1 MB of flat RAM, mirrored over the whole space, as sci.cpp's.
class FlatBus : public saturn::Bus
{
public:
	std::array<uint8_t, 0x100000> ram{};

	uint8_t readByte(uint32_t a) override { return ram[a & 0xFFFFF]; }
	uint16_t readWord(uint32_t a) override { return static_cast<uint16_t>((ram[a & 0xFFFFF] << 8) | ram[(a + 1) & 0xFFFFF]); }
	uint32_t readLong(uint32_t a) override
	{
		return (static_cast<uint32_t>(readWord(a)) << 16) | readWord(a + 2);
	}
	void writeByte(uint32_t a, uint8_t v) override { ram[a & 0xFFFFF] = v; }
	void writeWord(uint32_t a, uint16_t v) override { writeByte(a, static_cast<uint8_t>(v >> 8)); writeByte(a + 1, static_cast<uint8_t>(v)); }
	void writeLong(uint32_t a, uint32_t v) override { writeWord(a, static_cast<uint16_t>(v >> 16)); writeWord(a + 2, static_cast<uint16_t>(v)); }
};

// A line with the characters a case puts on it.
struct Wire : saturn::SciLineIn
{
	std::vector<SciChar> chars;
	bool next(int64_t after, const SciFormat&, SciChar& out) override
	{
		for(const SciChar& c : chars)
			if(c.end() > after) { out = c; return true; }
		return false;
	}
};

// Table 13.2 (p. 335), 13.2.6 and 13.2.7's bits.
constexpr uint32_t SMR = 0xFFFFFE00, BRR = 0xFFFFFE01, SCR = 0xFFFFFE02, TDR = 0xFFFFFE03, SSR = 0xFFFFFE04, RDR = 0xFFFFFE05;
constexpr uint8_t SCR_RIE = 0x40, SCR_TE = 0x20, SCR_RE = 0x10, SCR_MPIE = 0x08, SCR_CKE1 = 0x02;
constexpr uint8_t SSR_TDRE = 0x80, SSR_RDRF = 0x40, SSR_ORER = 0x20, SSR_FER = 0x10, SSR_PER = 0x08, SSR_TEND = 0x04, SSR_MPB = 0x02;
constexpr uint8_t SMR_CA = 0x80, SMR_CHR = 0x40, SMR_PE = 0x20, SMR_STOP = 0x08, SMR_MP = 0x04;
constexpr uint32_t IPRB = 0xFFFFFE60, VCRA = 0xFFFFFE62;
constexpr int32_t SCI_LEVEL = 12, ERI_VECTOR = 0x55, RXI_VECTOR = 0x56;
constexpr uint32_t PROGRAM = 0x1000, HANDLER = 0x2000, STACK_TOP = 0x8000;
constexpr uint16_t OP_NOP = 0x0009;

// 9600 bit/s at 28.7 MHz: n=0, N=22 (table 13.3, p. 348). 128 x 23 cycles a bit, asynchronous; 16 x 23 clocked.
constexpr uint8_t BRR_9600 = 22;
constexpr int64_t BIT = 128 * 23, CLOCKED_BIT = 16 * 23;
constexpr int64_t START = 1000;
// 8N1's stop bit is the tenth: its middle is 9 bit times and a half after the start bit's edge.
constexpr int64_t SAMPLE_8N1 = START + 9 * BIT + BIT / 2;

int g_fail = 0;
FlatBus g_bus;

void check(bool cond, const std::string& name, const std::string& why = "")
{
	if(cond) std::printf("ok %s\n", name.c_str());
	else { std::printf("FAIL %s: %s\n", name.c_str(), why.c_str()); g_fail++; }
}

std::string hex(unsigned v)
{
	char text[16];
	std::snprintf(text, sizeof(text), "%02X", v);
	return text;
}

SciFormat format(int data = 8, SciFormat::Parity parity = SciFormat::NONE, int stop = 1, int64_t bit = BIT)
{
	SciFormat f;
	f.data = static_cast<uint8_t>(data);
	f.parity = parity;
	f.stop = static_cast<uint8_t>(stop);
	f.bit = bit;
	return f;
}

struct Rig
{
	std::unique_ptr<saturn::Sh2> cpu;
	Wire wire;

	explicit Rig(uint8_t scr = SCR_RE, uint8_t smr = 0, bool connected = true)
	{
		cpu = std::make_unique<saturn::Sh2>(g_bus, "master");
		cpu->reset();
		cpu->cycles = 0;
		if(connected) cpu->sciIn = &wire;
		cpu->writeByte(SMR, smr);
		cpu->writeByte(BRR, BRR_9600);
		cpu->writeByte(SCR, scr);
	}
	void put(const SciChar& c) { wire.chars.push_back(c); cpu->sciRxRefresh(); }
	uint8_t at(int64_t cycle, uint32_t reg = SSR)
	{
		cpu->cycles = cycle;
		return static_cast<uint8_t>(cpu->readByte(reg));
	}
	// Reads SSR and writes 0 to the flags given (13.2.7: read as 1, then 0).
	void clear(uint8_t flags)
	{
		const uint8_t ssr = static_cast<uint8_t>(cpu->readByte(SSR));
		cpu->writeByte(SSR, static_cast<uint8_t>(ssr & ~flags));
	}
};

void polling()
{
	Rig r;
	r.put(format().make(0x41, false, START));
	const uint8_t before = r.at(SAMPLE_8N1 - 1), after = r.at(SAMPLE_8N1);
	check(!(before & SSR_RDRF) && (after & SSR_RDRF), "rdrf_at_stop_sample", hex(before) + " then " + hex(after));
	check(r.at(SAMPLE_8N1, RDR) == 0x41, "rdr_holds_the_byte", hex(r.at(SAMPLE_8N1, RDR)));
	r.cpu->writeByte(RDR, 0x99);
	check(r.at(SAMPLE_8N1, RDR) == 0x41, "rdr_is_read_only", "");
	r.cpu->writeByte(SSR, static_cast<uint8_t>(~SSR_RDRF));
	check(!(r.cpu->readByte(SSR) & SSR_RDRF), "rdrf_cleared_after_read", "");
}

void overrun()
{
	const SciFormat f = format();
	// The second character starts where the first ends; its stop sample is a character (10 bits) after the first's.
	{
		Rig r;
		r.put(f.make(0x41, false, START));
		r.put(f.make(0x42, false, START + 10 * BIT));
		r.put(f.make(0x43, false, START + 20 * BIT));
		const uint8_t ssr = r.at(SAMPLE_8N1 + 10 * BIT);
		check((ssr & (SSR_RDRF | SSR_ORER)) == (SSR_RDRF | SSR_ORER), "overrun_sets_orer", hex(ssr));
		check(r.at(SAMPLE_8N1 + 10 * BIT, RDR) == 0x41, "overrun_keeps_rdr", "");
		// ORER not read yet: writing 0 clears nothing.
		r.cpu->writeByte(SCR, SCR_RE);
		check((r.at(SAMPLE_8N1 + 20 * BIT) & SSR_ORER) && r.at(SAMPLE_8N1 + 20 * BIT, RDR) == 0x41, "orer_stops_reception", "");
		r.clear(SSR_RDRF | SSR_ORER);
		r.put(f.make(0x44, false, START + 40 * BIT));
		const uint8_t again = r.at(SAMPLE_8N1 + 40 * BIT);
		check((again & (SSR_RDRF | SSR_ORER)) == SSR_RDRF && r.at(SAMPLE_8N1 + 40 * BIT, RDR) == 0x44, "reception_after_orer_cleared", hex(again));
	}
	// Control: the first read and cleared before the second ends.
	{
		Rig r;
		r.put(f.make(0x41, false, START));
		r.put(f.make(0x42, false, START + 10 * BIT));
		r.at(SAMPLE_8N1);
		r.clear(SSR_RDRF);
		const uint8_t ssr = r.at(SAMPLE_8N1 + 10 * BIT);
		check(!(ssr & SSR_ORER) && (ssr & SSR_RDRF) && r.at(SAMPLE_8N1 + 10 * BIT, RDR) == 0x42, "control_read_in_time", hex(ssr));
	}
}

void errors()
{
	// A stop bit at 0 (table 13.12): FER, the data in RDR, RDRF not set.
	{
		Rig r;
		SciChar c = format().make(0x5A, false, START);
		c.bits &= static_cast<uint16_t>(~(1u << 9));
		r.put(c);
		const uint8_t ssr = r.at(SAMPLE_8N1);
		check((ssr & (SSR_RDRF | SSR_FER | SSR_PER | SSR_ORER)) == SSR_FER && r.at(SAMPLE_8N1, RDR) == 0x5A, "bad_stop_sets_fer", hex(ssr));
	}
	// A sender at half the rate: the receiver's sample k falls in the sender's bit (2k + 1) / 4, so of 0x41's ten bits
	// (0, 1,0,0,0,0,0,1,0, 1) it reads 0 in the start, 0,1,1,0,0,0,0,0 as data (0x06) and data bit 3, a 0, as the stop.
	{
		Rig r;
		r.put(format(8, SciFormat::NONE, 1, 2 * BIT).make(0x41, false, START));
		const uint8_t ssr = r.at(SAMPLE_8N1);
		check((ssr & (SSR_RDRF | SSR_FER)) == SSR_FER && r.at(SAMPLE_8N1, RDR) == 0x06, "wrong_rate_sets_fer", hex(ssr) + " rdr " + hex(r.at(SAMPLE_8N1, RDR)));
	}
	// Parity (13.2.7, PER): an 8E1 receiver with an odd sender, and the control with an even one.
	for(int bad = 1; bad >= 0; bad--)
	{
		Rig r(SCR_RE, SMR_PE);
		r.put(format(8, bad ? SciFormat::ODD : SciFormat::EVEN).make(0x43, false, START));
		const int64_t sample = SAMPLE_8N1 + BIT;
		const uint8_t ssr = r.at(sample);
		check((ssr & (SSR_RDRF | SSR_FER | SSR_PER)) == (bad ? SSR_PER : SSR_RDRF) && r.at(sample, RDR) == 0x43,
			bad ? "wrong_parity_sets_per" : "control_right_parity", hex(ssr));
	}
	// Seven bits and two stop bits: the first stop bit is the ninth, and the second isn't looked at.
	{
		Rig r(SCR_RE, SMR_CHR | SMR_STOP);
		SciChar c = format(7, SciFormat::NONE, 2).make(0xC1, false, START);
		c.bits &= static_cast<uint16_t>(~(1u << 9));
		r.put(c);
		const int64_t sample = START + 8 * BIT + BIT / 2;
		const uint8_t early = r.at(sample - 1), ssr = r.at(sample);
		check(!(early & SSR_RDRF) && (ssr & (SSR_RDRF | SSR_FER)) == SSR_RDRF && r.at(sample, RDR) == 0x41, "seven_bits_first_stop_only", hex(ssr));
	}
}

void interrupts()
{
	const SciFormat f = format();
	Rig r(SCR_RE | SCR_RIE);
	r.cpu->writeWord(IPRB, SCI_LEVEL << 12);
	r.cpu->writeWord(VCRA, (ERI_VECTOR << 8) | RXI_VECTOR);
	r.put(f.make(0x41, false, START));
	r.put(f.make(0x42, false, START + 10 * BIT));
	auto queue = [&r]() {
		std::string text;
		for(const auto& q : r.cpu->irqPending) text += std::to_string(q.level) + ":" + std::to_string(q.vector) + " ";
		return text;
	};
	r.at(SAMPLE_8N1);
	check(queue() == "12:86 ", "rxi_asked_for", queue());
	r.at(SAMPLE_8N1 + 10 * BIT);
	// Table 13.13: ERI before RXI.
	check(queue() == "12:85 12:86 ", "eri_before_rxi", queue());
	r.cpu->writeByte(SCR, SCR_RE);
	check(queue().empty(), "rie_off_withdraws_both", queue());
}

// A CPU asleep, and one that only runs NOPs: the sample is the cycle RXI is taken from.
void asleep()
{
	Rig r(SCR_RE | SCR_RIE);
	for(uint32_t a = 0; a < 0x100; a += 2) { g_bus.writeWord(PROGRAM + a, OP_NOP); g_bus.writeWord(HANDLER + a, OP_NOP); }
	g_bus.writeLong(static_cast<uint32_t>(RXI_VECTOR) * 4, HANDLER);
	r.cpu->vbr = 0;
	r.cpu->pc = PROGRAM;
	r.cpu->r[15] = static_cast<int32_t>(STACK_TOP);
	r.cpu->sr &= ~0xF0;
	r.cpu->writeWord(IPRB, SCI_LEVEL << 12);
	r.cpu->writeWord(VCRA, (ERI_VECTOR << 8) | RXI_VECTOR);
	r.put(format().make(0x41, false, START));
	r.cpu->cycles = 0;
	r.cpu->sleeping = true;
	const int32_t jump = r.cpu->runDry(1000000);
	check(jump == SAMPLE_8N1 - 1, "rundry_stops_before_the_sample", std::to_string(jump));
	for(int i = 0; i < 4 && r.cpu->pc < HANDLER; i++) r.cpu->step();
	check(r.cpu->pc >= HANDLER && r.cpu->pc < HANDLER + 0x100, "rxi_wakes_a_sleeping_cpu", std::to_string(r.cpu->pc));
}

void receiverOff()
{
	Rig r;
	r.put(format().make(0x41, false, START));
	r.at(START + 3 * BIT);
	r.cpu->writeByte(SCR, 0);
	check(!(r.at(SAMPLE_8N1 + 20 * BIT) & SSR_RDRF), "re_off_drops_the_character", "");
	Rig none(SCR_RE, 0, false);
	check(none.at(1000000) == (SSR_TDRE | SSR_TEND) && none.cpu->sciDue == INT64_MAX, "nothing_connected_nothing_received", hex(none.at(1000000)));
}

void multiprocessor()
{
	SciFormat f = format();
	f.multi = true;
	Rig r(SCR_RE | SCR_MPIE | SCR_TE, SMR_MP);
	// 8 data and the multiprocessor bit: eleven bits, the stop's sample ten and a half after the edge.
	r.put(f.make(0x11, false, START));
	r.put(f.make(0x02, true, START + 11 * BIT));
	r.put(f.make(0x22, false, START + 22 * BIT));
	const int64_t sample = SAMPLE_8N1 + BIT;
	check(!(r.at(sample) & SSR_RDRF), "mpie_passes_data_over", "");
	const uint8_t id = r.at(sample + 11 * BIT);
	check((id & (SSR_RDRF | SSR_MPB)) == (SSR_RDRF | SSR_MPB) && r.at(sample + 11 * BIT, RDR) == 0x02
		&& !(r.at(sample + 11 * BIT, SCR) & SCR_MPIE), "mpb_1_is_received_and_clears_mpie", hex(id));
	r.clear(SSR_RDRF);
	const uint8_t data = r.at(sample + 22 * BIT);
	check((data & (SSR_RDRF | SSR_MPB)) == SSR_RDRF && r.at(sample + 22 * BIT, RDR) == 0x22, "data_after_the_id", hex(data));
	// The transmitter's character has that bit too: TEND eleven bit times after the load.
	const int64_t load = sample + 40 * BIT;
	r.at(load);
	r.cpu->writeByte(TDR, 0x33);
	r.clear(SSR_TDRE);
	check(!(r.at(load + 11 * BIT - 1) & SSR_TEND) && (r.at(load + 11 * BIT) & SSR_TEND), "mp_character_is_eleven_bits", "");
}

void clocked()
{
	// External clock (CKE1): the sender's, whatever BRR says. Data valid at the rising edge, mid bit (figure 13.14):
	// the eighth is at 7 bit times and a half.
	for(int external = 1; external >= 0; external--)
	{
		Rig r(static_cast<uint8_t>(SCR_RE | (external ? SCR_CKE1 : 0)), SMR_CA);
		SciFormat f;
		f.clocked = true;
		f.bit = external ? 100 : CLOCKED_BIT;
		const int64_t sample = START + 7 * f.bit + f.bit / 2;
		r.put(f.make(0xA5, false, START));
		r.put(f.make(0x5A, false, START + 8 * f.bit));
		const std::string name = external ? "clocked_external_" : "clocked_internal_";
		check(!(r.at(sample - 1) & SSR_RDRF) && (r.at(sample) & SSR_RDRF) && r.at(sample, RDR) == 0xA5, name + "received", "");
		const uint8_t ssr = r.at(sample + 8 * f.bit);
		check(ssr & SSR_ORER, name + "overrun", hex(ssr));
		// With ORER the transmitter doesn't start (13.5, p. 381); cleared, it does.
		r.cpu->writeByte(SCR, static_cast<uint8_t>(SCR_RE | SCR_TE | (external ? SCR_CKE1 : 0)));
		r.cpu->writeByte(TDR, 0x33);
		r.clear(SSR_TDRE);
		check(!(r.cpu->readByte(SSR) & SSR_TDRE), name + "orer_holds_the_transmitter", "");
		r.clear(SSR_ORER);
		check(r.cpu->readByte(SSR) & SSR_TDRE, name + "transmits_once_cleared", "");
	}
}

void stateAndPeek()
{
	Rig r;
	r.put(format().make(0x41, false, START));
	r.at(START + 4 * BIT);
	saturn::StateIo out;
	r.cpu->serialize(out);
	Rig loaded;
	loaded.wire.chars = r.wire.chars;
	saturn::StateIo in(out.data);
	loaded.cpu->serialize(in);
	const uint8_t before = loaded.at(SAMPLE_8N1 - 1), after = loaded.at(SAMPLE_8N1);
	check(!(before & SSR_RDRF) && (after & SSR_RDRF) && loaded.at(SAMPLE_8N1, RDR) == 0x41, "a_state_taken_mid_character", hex(after));

	r.cpu->cycles = SAMPLE_8N1;
	saturn::StateIo was;
	r.cpu->serialize(was);
	uint8_t temp = 0;
	const uint8_t ssr = r.cpu->peekByte(SSR, temp), rdr = r.cpu->peekByte(RDR, temp);
	saturn::StateIo is;
	r.cpu->serialize(is);
	check((ssr & SSR_RDRF) && rdr == 0x41 && was.data == is.data, "peek_sees_it_and_changes_nothing", hex(ssr) + " " + hex(rdr));
}

// THE DMAC's REQUESTS (#352): channel 0 sends on TXI, channel 1 receives on RXI (9.2.6, p. 242; 13.4, p. 380).
constexpr uint32_t DRCR0 = 0xFFFFFE71, DRCR1 = 0xFFFFFE72, SAR0 = 0xFFFFFF80, DAR0 = 0xFFFFFF84, TCR0 = 0xFFFFFF88,
	CHCR0 = 0xFFFFFF8C, SAR1 = 0xFFFFFF90, DAR1 = 0xFFFFFF94, TCR1 = 0xFFFFFF98, CHCR1 = 0xFFFFFF9C, DMAOR = 0xFFFFFFB0;
constexpr uint8_t SCR_TIE = 0x80;
constexpr uint32_t TO = 0x4000, FROM = 0x5000;

void arm(Rig& r, uint8_t drcr, uint32_t chcr, uint32_t source = RDR)
{
	r.cpu->writeByte(DRCR1, drcr);
	r.cpu->writeLong(SAR1, source);
	r.cpu->writeLong(DAR1, TO);
	r.cpu->writeLong(TCR1, 2);
	r.cpu->writeLong(CHCR1, chcr);
	r.cpu->writeLong(DMAOR, 1);
}

void dmaReceive()
{
	const SciFormat f = format();
	Rig r(SCR_RE | SCR_RIE);
	g_bus.ram.fill(0);
	r.cpu->writeWord(IPRB, SCI_LEVEL << 12);
	arm(r, 1, 0x4001);
	for(int i = 0; i < 3; i++) r.put(f.make(static_cast<uint8_t>(0x41 + i), false, START + i * 10 * BIT));
	r.at(SAMPLE_8N1 - 1);
	check(g_bus.ram[TO] == 0, "dma_nothing_before_the_sample", hex(g_bus.ram[TO]));
	const uint8_t first = r.at(SAMPLE_8N1);
	r.cpu->sciRxRefresh();
	r.cpu->step();
	check(g_bus.ram[TO] == 0x41 && !(first & SSR_ORER) && r.cpu->readLong(TCR1) == 1 && r.cpu->readLong(DAR1) == TO + 1,
		"dma_takes_rdr_one_byte_a_request", hex(g_bus.ram[TO]));
	check(!(r.cpu->readByte(SSR) & SSR_RDRF) && r.cpu->irqLevelMax <= 0, "dma_clears_rdrf_and_the_cpu_is_not_asked", "");
	r.cpu->cycles = SAMPLE_8N1 + 10 * BIT;
	r.cpu->step();
	check(g_bus.ram[TO + 1] == 0x42 && (r.cpu->readLong(CHCR1) & 2) && r.cpu->readLong(TCR1) == 0, "dma_te_after_the_count", "");
	r.cpu->cycles = SAMPLE_8N1 + 20 * BIT;
	r.cpu->step();
	check((r.cpu->readByte(SSR) & SSR_RDRF) && r.cpu->readByte(RDR) == 0x43 && g_bus.ram[TO + 2] == 0,
		"dma_done_leaves_rxi_to_the_cpu", "");

	check(r.cpu->readByte(DRCR1) == 1, "dma_drcr_reads_back", "");

	// The controls: the request not selected, a word's size, a source that isn't RDR.
	const struct { const char* name; uint8_t drcr; uint32_t chcr, source; } none[] = {
		{ "control_dreq_selected_moves_nothing", 0, 0x4001, RDR }, { "dma_word_size_moves_nothing", 1, 0x4401, RDR },
		{ "dma_source_not_rdr_moves_nothing", 1, 0x4001, TDR } };
	for(const auto& c : none)
	{
		Rig n(SCR_RE | SCR_RIE);
		g_bus.ram.fill(0);
		arm(n, c.drcr, c.chcr, c.source);
		n.put(f.make(0x41, false, START));
		n.cpu->cycles = SAMPLE_8N1;
		n.cpu->step();
		check(g_bus.ram[TO] == 0 && (n.cpu->readByte(SSR) & SSR_RDRF) && n.cpu->readLong(TCR1) == 2, c.name, "");
	}

	// A byte already waiting when the channel is enabled is taken then.
	Rig late(SCR_RE | SCR_RIE);
	g_bus.ram.fill(0);
	late.put(f.make(0x45, false, START));
	late.at(SAMPLE_8N1);
	late.cpu->step();
	arm(late, 1, 0x4001);
	check(g_bus.ram[TO] == 0x45 && !(late.cpu->readByte(SSR) & SSR_RDRF), "dma_takes_a_standing_request", "");
}

void dmaSend()
{
	for(int selected = 1; selected >= 0; selected--)
	{
		Rig r(0);
		std::string out;
		r.cpu->sciOut = [&out](const saturn::Sh2&, int64_t, uint8_t byte) { out += static_cast<char>(byte); };
		g_bus.ram.fill(0);
		for(int i = 0; i < 3; i++) g_bus.ram[FROM + i] = static_cast<uint8_t>('A' + i);
		r.cpu->writeByte(DRCR0, selected ? 2 : 0);
		r.cpu->writeLong(SAR0, FROM);
		r.cpu->writeLong(DAR0, TDR);
		r.cpu->writeLong(TCR0, 3);
		r.cpu->writeLong(CHCR0, 0x1001);
		r.cpu->writeLong(DMAOR, 1);
		r.cpu->writeByte(SCR, SCR_TE | SCR_TIE);
		// A goes to TSR at once and B waits in TDR; C follows when A has gone, 10 bits later.
		const uint32_t atOnce = r.cpu->readLong(TCR0);
		for(int k = 1; k <= 4; k++) { r.cpu->cycles = k * 10 * BIT; r.cpu->step(); }
		if(selected)
			check(atOnce == 1 && out == "ABC" && (r.cpu->readLong(CHCR0) & 2), "dma_sends_by_txi", out);
		else
			check(atOnce == 3 && out.empty(), "control_txi_not_selected_sends_nothing", out);
	}
}

}

int main()
{
	polling();
	overrun();
	errors();
	interrupts();
	asleep();
	receiverOff();
	multiprocessor();
	clocked();
	stateAndPeek();
	dmaReceive();
	dmaSend();
	std::printf("%d failures\n", g_fail);
	return g_fail == 0 ? 0 : 1;
}
