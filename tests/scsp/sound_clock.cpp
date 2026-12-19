/**
 *    Name:         sound_clock.cpp
 *    Description:  The sound side on its own clock (#195): the SCSP steps its sample n at the 68000's cycle 256 n
 *                  (11.2896 MHz, ST-077-R2 p. 10, Table 2.1; 44.1 kHz, p. 9), however the SH-2's side cuts the time
 *                  it hands the sound side. Two checks, each with its control, the rule before #195 put back here
 *                  (the sample stepped at the start of its share of the caller's chunk, a chunk's cycles split evenly
 *                  between its samples, #112):
 *                  - the schedule, by the arithmetic: every call that runs the 68000 starts after exactly
 *                    floor(G / 256) samples, G being the 68000's cycles before it, and ends inside that sample;
 *                  - the 68000 itself, the symptom #195 was found by (other return addresses on its stack): a program,
 *                    written here from the M68000's code tables, takes timer A's interrupt every few samples, logs
 *                    the address each one interrupted in sound RAM and rewrites the timer in its handler; its
 *                    registers, sound RAM and the chip's registers are the same byte for byte whether the time comes
 *                    in one call, a call a sample, a sample cut once more inside (as an SH-2 event cuts it), or calls
 *                    of any length.
 *    Version:      0.1.0
 *    Created:      09-12-2026
 *    Modified:     09-12-2026
 *    Author:       Sebastian Toyos
 */
#include "scsp_harness.h"
#include "m68k/m68k.h"

#include <array>
#include <functional>

using namespace scsp_test;

namespace {

// The 68000's cycles a sample: 11,289,600 / 44,100 (ST-077-R2 p. 10, Table 2.1; p. 9).
constexpr int32_t CYCLES_PER_SAMPLE = SystemBus::SCSP_M68K_CYCLES_PER_SAMPLE;
// The time handed to the sound side in every case: whole samples and a part of one.
constexpr int32_t SAMPLES_RUN = 3000;
constexpr int32_t TOTAL_68K = SAMPLES_RUN * CYCLES_PER_SAMPLE + 77;

// The SCSP's common registers (ST-077-R2 Figure 4.3, pp. 89-98): TIMA, SCIEB, SCIRE, SCILV0-2.
constexpr int REG_TIMA = 0x418;
constexpr int REG_SCIEB = 0x41E;
constexpr int REG_SCIRE = 0x422;
constexpr int REG_SCILV0 = 0x424;
constexpr int REG_SCILV1 = 0x426;
constexpr int REG_SCILV2 = 0x428;
constexpr uint16_t BIT_TIMER_A = 0x40;     // SCIEB/SCIPD/SCIRE bit 6 (p. 97, Table 4.36)
constexpr uint16_t ALL_REQUESTS = 0x7FF;   // bits 10-0, every request SCIRE resets (p. 96)
// Timer A counting every sample (TACTL 0, p. 93) from F8H: a request 7 samples after the write (FFH reached).
constexpr uint16_t TIMA_EVERY_FEW = 0x00F8;

// The program in sound RAM. The 68000 reads its SSP and PC at 0 and 4 after a reset, and takes a level 1 interrupt
// through the autovector at 64H (M68000 UM, table 6-2); the SCSP's interrupts are autovectored (ST-077-R2 p. 10).
constexpr uint32_t STACK_TOP = 0x8000;
constexpr uint32_t MAIN_AT = 0x1000;
constexpr uint32_t HANDLER_AT = 0x2000;
constexpr uint32_t LOG_AT = 0x4000;   // the interrupted addresses, a long each
constexpr uint32_t AUTOVECTOR_1 = 0x64;
// The SCSP's registers as the 68000 addresses them (100000H, ST-077-R2 Figure 4.1).
constexpr uint32_t REGS_68K = 0x100000;

// main:    LEA    $00004000,A6       4DF9 0000 4000 the log
//          MOVE.W #$2000,SR          46FC 2000      supervisor, interrupt mask 0
// loop:    ADDQ.L cheviman/saturn-link#1,D0              5280
//          MULU.W D0,D1              C2C0           38 + 2n cycles: the loop's length changes as D0 counts
//          NOP                       4E71
//          ADDQ.L cheviman/saturn-link#3,D2              5682
//          BRA.S  loop               60F6           to loop: 100AH - (1012H + 2)
// handler: ADDQ.L cheviman/saturn-link#1,D7              5287
//          MOVE.L 2(A7),(A6)+        2CEF 0002      the interrupted address, past the stacked SR (M68000 UM 6.3.2)
//          MOVE.W #$0040,$00100422   33FC 0040 0010 0422   SCIRE: timer A's request reset
//          MOVE.W #$00F8,$00100418   33FC 00F8 0010 0418   TIMA from F8H again
//          RTE                       4E73
const std::vector<uint16_t> MAIN = { 0x4DF9, static_cast<uint16_t>(LOG_AT >> 16), static_cast<uint16_t>(LOG_AT & 0xFFFF),
	0x46FC, 0x2000, 0x5280, 0xC2C0, 0x4E71, 0x5682, 0x60F6 };
const std::vector<uint16_t> HANDLER = {
	0x5287,
	0x2CEF, 0x0002,
	0x33FC, BIT_TIMER_A, static_cast<uint16_t>((REGS_68K + REG_SCIRE) >> 16), static_cast<uint16_t>((REGS_68K + REG_SCIRE) & 0xFFFF),
	0x33FC, TIMA_EVERY_FEW, static_cast<uint16_t>((REGS_68K + REG_TIMA) >> 16), static_cast<uint16_t>((REGS_68K + REG_TIMA) & 0xFFFF),
	0x4E73,
};

void putLong(SystemBus* b, uint32_t at, uint32_t v)
{
	for(int i = 0; i < 4; i++) b->soundRam[at + i] = static_cast<uint8_t>(v >> (24 - 8 * i));
}

void putWords(SystemBus* b, uint32_t at, const std::vector<uint16_t>& code)
{
	for(size_t i = 0; i < code.size(); i++)
	{
		b->soundRam[at + 2 * i] = static_cast<uint8_t>(code[i] >> 8);
		b->soundRam[at + 2 * i + 1] = static_cast<uint8_t>(code[i]);
	}
}

// How the time is handed to the sound side: the lengths of the calls, in the 68000's cycles, summing to TOTAL_68K.
enum class Cuts { ONE_CALL, EACH_SAMPLE, EACH_SAMPLE_CUT_INSIDE, ANY_LENGTH };
const char* const CUT_NAMES[] = { "one call", "a call a sample", "a sample cut once more inside", "calls of any length" };

std::vector<int32_t> cuts(Cuts kind)
{
	std::vector<int32_t> out;
	int32_t left = TOTAL_68K;
	auto take = [&](int32_t n) { n = std::min(n, left); if(n > 0) { out.push_back(n); left -= n; } };
	switch(kind)
	{
		case Cuts::ONE_CALL: take(left); break;
		case Cuts::EACH_SAMPLE: while(left > 0) take(CYCLES_PER_SAMPLE); break;
		case Cuts::EACH_SAMPLE_CUT_INSIDE:
			// Where an event of the SH-2's side falls inside the sample: a place that walks over 1-255.
			for(int32_t n = 0; left > 0; n++)
			{
				const int32_t inside = 1 + (n * 37) % (CYCLES_PER_SAMPLE - 1);
				take(inside);
				take(CYCLES_PER_SAMPLE - inside);
			}
			break;
		case Cuts::ANY_LENGTH:
		{
			uint32_t lcg = 12345;   // a fixed sequence: the same cuts on every run
			while(left > 0) { lcg = lcg * 1103515245u + 12345u; take(1 + static_cast<int32_t>((lcg >> 16) % 700)); }
			break;
		}
	}
	return out;
}

// The rule before #195, put back for the controls: the caller's chunk holds the samples its end reaches, each one
// stepped before its share of the chunk's cycles, the cycles split evenly between them (#112's scspRun).
void runBefore485(SystemBus* b, int64_t& clock, int32_t chunk, const std::function<void(int32_t)>& run68k)
{
	const int64_t samples = (clock + chunk) / CYCLES_PER_SAMPLE - clock / CYCLES_PER_SAMPLE;
	clock += chunk;
	if(samples == 0) { run68k(chunk); return; }
	int64_t given = 0;
	for(int64_t n = 1; n <= samples; n++)
	{
		b->scspTick(1);
		const int64_t upTo = static_cast<int64_t>(chunk) * n / samples;
		run68k(static_cast<int32_t>(upTo - given));
		given = upTo;
	}
}

// What a run leaves: the 68000's registers, sound RAM and the chip's registers.
struct Outcome {
	std::array<int32_t, 8> d{}, a{};
	uint32_t pc = 0;
	int intmask = 0;
	uint32_t samples = 0;
	std::vector<uint8_t> soundRam, scspRegs;
	int64_t interrupts = 0;
	// The schedule: the calls that ran the 68000 off the sample the arithmetic puts them in.
	int offSchedule = 0;
	bool operator==(const Outcome& o) const
	{
		return d == o.d && a == o.a && pc == o.pc && intmask == o.intmask && samples == o.samples && soundRam == o.soundRam &&
			scspRegs == o.scspRegs;
	}
};

Outcome run(Cuts kind, bool before485)
{
	Rig r;
	SystemBus* b = r.bus.get();
	putLong(b, 0, STACK_TOP);
	putLong(b, 4, MAIN_AT);
	putLong(b, AUTOVECTOR_1, HANDLER_AT);
	putWords(b, MAIN_AT, MAIN);
	putWords(b, HANDLER_AT, HANDLER);
	// Timer A's request at level 1: SCILV0's bit 6 set, SCILV1 and SCILV2's clear (p. 98).
	b->scspWrite(REG_SCIRE, ALL_REQUESTS, 2);
	b->scspWrite(REG_SCILV0, BIT_TIMER_A, 2);
	b->scspWrite(REG_SCILV1, 0, 2);
	b->scspWrite(REG_SCILV2, 0, 2);
	b->scspWrite(REG_SCIEB, BIT_TIMER_A, 2);
	b->scspWrite(REG_TIMA, TIMA_EVERY_FEW, 2);
	M68k cpu(b);
	cpu.reset();

	Outcome out;
	const uint32_t sample0 = b->scsp.sample;
	int64_t given = 0;   // the 68000's clock: cycles handed to it so far (no internal DMA runs here)
	const auto run68k = [&](int32_t c) {
		const int64_t samplesNow = static_cast<int64_t>(b->scsp.sample - sample0);
		if(samplesNow != given / CYCLES_PER_SAMPLE || given % CYCLES_PER_SAMPLE + c > CYCLES_PER_SAMPLE) out.offSchedule++;
		given += c;
		cpu.run(c);
	};
	int64_t clock = 0;
	for(int32_t chunk : cuts(kind))
	{
		if(before485) runBefore485(b, clock, chunk, run68k);
		else b->scspRun(chunk, run68k);
	}
	const auto& regs = cpu.cpu->getRegs();
	out.d = regs.d;
	out.a = regs.a;
	out.pc = regs.pc;
	out.intmask = regs.intmask;
	out.samples = b->scsp.sample - sample0;
	out.interrupts = regs.d[7];
	out.soundRam.assign(b->soundRam.begin(), b->soundRam.end());
	out.scspRegs.assign(b->scspRam.begin(), b->scspRam.end());
	return out;
}

} // namespace

int main()
{
	const Cuts kinds[] = { Cuts::ONE_CALL, Cuts::EACH_SAMPLE, Cuts::EACH_SAMPLE_CUT_INSIDE, Cuts::ANY_LENGTH };
	std::vector<Outcome> now, before;
	for(Cuts k : kinds) { now.push_back(run(k, false)); before.push_back(run(k, true)); }
	char got[160], expected[160];

	// The schedule, by the arithmetic: no call off its sample, and the samples are the clock's whole ones.
	for(size_t i = 0; i < now.size(); i++)
	{
		std::snprintf(got, sizeof(got), "%d calls off their sample, %u samples", now[i].offSchedule, now[i].samples);
		std::snprintf(expected, sizeof(expected), "0 calls off their sample, %d samples", SAMPLES_RUN);
		const std::string name = std::string("schedule, ") + CUT_NAMES[i];
		report(name.c_str(), now[i].offSchedule == 0 && now[i].samples == static_cast<uint32_t>(SAMPLES_RUN), got, expected);
	}
	// The control: the rule before #195 runs the 68000 a sample early wherever the chunk starts on a sample's edge.
	std::snprintf(got, sizeof(got), "%d calls off their sample", before[1].offSchedule);
	report("control, the rule before #195, a call a sample: off its schedule", before[1].offSchedule > 0, got, "some");
	std::printf("     %s\n", got);

	// The 68000: the same state whatever the cuts; the program took timer A's interrupt all along.
	const bool interrupted = now[0].interrupts > SAMPLES_RUN / 16;
	std::snprintf(got, sizeof(got), "%lld interrupts", static_cast<long long>(now[0].interrupts));
	report("the 68000 took timer A's interrupt every few samples", interrupted, got, "more than a sixteenth of the samples");
	std::printf("     %s in %d samples\n", got, SAMPLES_RUN);
	for(size_t i = 1; i < now.size(); i++)
	{
		const std::string name = std::string("the 68000, sound RAM and the chip: ") + CUT_NAMES[i] + " as one call";
		std::snprintf(got, sizeof(got), "pc %06X d0 %d d7 %d", now[i].pc, now[i].d[0], now[i].d[7]);
		std::snprintf(expected, sizeof(expected), "pc %06X d0 %d d7 %d", now[0].pc, now[0].d[0], now[0].d[7]);
		report(name.c_str(), now[i] == now[0], got, expected);
	}
	// The control: with the rule before #195 an SH-2 event's cut inside a sample moves the interrupts (#195's symptom).
	int movedInterrupts = 0;
	for(int64_t i = 0; i < std::min(before[1].interrupts, before[2].interrupts); i++)
		if(std::memcmp(&before[1].soundRam[LOG_AT + 4 * i], &before[2].soundRam[LOG_AT + 4 * i], 4) != 0) movedInterrupts++;
	const bool moved = before[2].soundRam != before[1].soundRam && movedInterrupts > 0;
	std::snprintf(got, sizeof(got), "%d of %lld interrupts at another address", movedInterrupts,
		static_cast<long long>(before[1].interrupts));
	report("control, the rule before #195: a sample cut inside against a call a sample", moved, got, "some");
	std::printf("     %s\n", got);

	std::printf(failures ? "FAILED: %d\n" : "all passed\n", failures);
	return failures ? 1 : 0;
}
