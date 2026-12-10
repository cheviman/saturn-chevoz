/**
 *    Name:         timers.cpp
 *    Description:  The SCSP's timers, interrupts and MIDI flags against ST-077-R2 (#277), through the bus as the CPUs
 *                  reach them: the timers' rates and periods, the interrupt bits, SCIRE/MCIRE, the CPU bit, SCILV's
 *                  levels, the SCU's Sound Request, MIDI-IN empty and MIDI-OUT's FIFO. A first draft came from the
 *                  local worker against an exact spec and a check that built and ran it; it was read and fixed here.
 *                  #289: a TIMx write is taken by the timer's next count (the first request (255 - TIMx) counts
 *                  after that one, as the console measured it), and the sound CPU, run sample by sample with the
 *                  chip (scspRun), sees one SCIPD bit 10 edge per sample; the control runs the same CPU after the
 *                  whole segment, as the native did, and sees one.
 *                  #485: scspRun takes the 68000's clock alone and steps the chip where that clock ends a sample.
 *    Version:      0.3.1
 *    Created:      28-11-2026
 *    Modified:     09-12-2026
 *    Author:       Sebastian Toyos
 */
#include "scsp_harness.h"

using namespace scsp_test;

namespace timer_cases {

// --- SCSP timers, interrupts and MIDI flags (ST-077-R2 p. 89-100) ---

static constexpr int TM_OFFS[3] = { 0x418, 0x41A, 0x41C };
static constexpr int REG_SCIEB = 0x41E;
static constexpr int REG_SCIPD = 0x420;
static constexpr int REG_SCIRE = 0x422;
static constexpr int REG_SCILV0 = 0x424;
static constexpr int REG_SCILV1 = 0x426;
static constexpr int REG_SCILV2 = 0x428;
static constexpr int REG_MCIEB = 0x42A;
static constexpr int REG_MCIPD = 0x42C;
static constexpr int REG_MCIRE = 0x42E;
static constexpr int REG_MIDI  = 0x404;
static constexpr int REG_MOBUF = 0x406;

static constexpr int BIT_A = 6;
static constexpr int BIT_B = 7;
static constexpr int BIT_C = 8;
static constexpr int BIT_MIDI_OUT = 9;
static constexpr int BIT_EACH = 10;

static constexpr int TIM_START = 0x80;
static constexpr int TMR_TEST_TS[3] = { 0, 3, 7 };

static constexpr int IST_OFF = 0xA4;
static constexpr int IST_BIT6 = 6;

static constexpr int MIDI_MIEMP = 0x0100;
static constexpr int MIDI_MIFULL = 0x0200;
static constexpr int MIDI_MOEMP = 0x0800;
static constexpr int MIDI_MOFULL = 0x1000;
static constexpr int MIDI_MIOVF = 0x0400;
static constexpr int MIDI_MIBUF = 0x00FF;

static constexpr int TMR_TICK_CAP = 200000;
static constexpr int TMR_BYTE_CAP = 1000;
static constexpr int TMR_BYTE_WAIT = 100;
static constexpr int TMR_BYTE_MAX_AFTER = 30;

static constexpr int INT_PENDING_CAP = 3;

// #289: a segment of the scheduler's size (2-3 samples) and a sound CPU that polls SCIPD between samples
static constexpr uint32_t GRAIN_SAMPLES = 3;
static constexpr int32_t GRAIN_CYCLES_PER_SAMPLE = 256;   // 11.2896 MHz / 44.1 kHz

static constexpr int MIDI_SETTLE = 100;
static constexpr int MIDI_OUT_MOEMP_LO = 55;
static constexpr int MIDI_OUT_MOEMP_HI = 58;
static constexpr int MIDI_OUT_CAP = 200;
static constexpr int MIDI_IN_CAP = 10000;

static int tmrTimOff(int i)
{
	return TM_OFFS[i];
}

static int tmrBit(int i)
{
	return BIT_A + i;
}

static void tmrWriteWord(SystemBus* b, int off, uint16_t v)
{
	b->scspWrite(off, v, 2);
}

static uint16_t tmrReadWord(SystemBus* b, int off)
{
	return static_cast<uint16_t>(b->scspRead(off, 2));
}

static void tmrWriteByte(SystemBus* b, int off, uint8_t v)
{
	b->scspWrite(off, v, 1);
}

static bool tmrBitSet(uint16_t v, int bit)
{
	return (v & (1u << bit)) != 0;
}

static void tmrClearBit(SystemBus* b, int regOff, int bit)
{
	b->scspWrite(regOff, static_cast<uint16_t>(1u << bit), 2);
}

// Tables 4.33-4.37 (p. 92-94): TxCTL t counts once every 2^t samples; the request comes when the count reaches FFH,
// and again every 256 counts after it (Table 4.37's longest time at TIMx 00H). The window is the console's, not p. 94's
// "counting begins immediately": sdk/tests/scsp_timers 0.1.0 (06-12-2026) timed the first request (255 - TIMx) counts
// after the first count that follows the write (TACTL 0, TIMA 00H: 255.28-255.98 samples; TACTL 3, F0H: 120.47-127.44),
// the prescaler running on through the write. So the request is at (255 - TIMx) * 2^t + 1 to (256 - TIMx) * 2^t
// samples after it. The count set at the write (b6de3b72, as p. 94 reads) gave one count less: it fails (#289).
static void run_tmr_period_p93()
{
	bool ok = true;
	char failInfo[128] = "";
	for(int i = 0; i < 3; i++)
	{
		for(int ti = 0; ti < 3; ti++)
		{
			const int t = TMR_TEST_TS[ti];
			Rig r;
			SystemBus* b = r.bus.get();
			tmrWriteWord(b, REG_SCIRE, 0x7FF);
			tmrWriteWord(b, tmrTimOff(i), static_cast<uint16_t>((t << 8) | TIM_START));

			const int period = 256 * (1 << t);
			const int firstLo = (255 - TIM_START) * (1 << t) + 1;
			const int firstHi = (256 - TIM_START) * (1 << t);

			int reqs[3] = { -1, -1, -1 };
			int count = 0;
			for(int s = 1; s <= TMR_TICK_CAP && count < 3; s++)
			{
				b->scspTick(1);
				if(tmrBitSet(tmrReadWord(b, REG_SCIPD), tmrBit(i)))
				{
					reqs[count++] = s;
					tmrClearBit(b, REG_SCIRE, tmrBit(i));
				}
			}

			bool okThis = count == 3;
			if(okThis)
			{
				if(reqs[0] < firstLo || reqs[0] > firstHi)
					okThis = false;
				if(reqs[1] - reqs[0] != period)
					okThis = false;
				if(reqs[2] - reqs[1] != period)
					okThis = false;
			}
			if(!okThis)
			{
				ok = false;
				if(failInfo[0] == '\0')
					std::snprintf(failInfo, sizeof(failInfo), "i%d t%d: reqs %d %d %d", i, t, reqs[0], reqs[1], reqs[2]);
			}
		}
	}
	report("tmr_period_p93", ok, ok ? "" : failInfo, ok ? "" : "first in window, then 256*2^t apart");
}

static void run_tmr_tim_byte_p94()
{
	Rig r;
	SystemBus* b = r.bus.get();
	tmrWriteWord(b, TM_OFFS[0], 0x0080);
	for(int s = 0; s < TMR_BYTE_WAIT; s++)
		b->scspTick(1);
	tmrWriteByte(b, TM_OFFS[0], 0x00);
	tmrClearBit(b, REG_SCIRE, BIT_A);

	int reqSample = -1;
	for(int s = 1; s <= TMR_BYTE_CAP; s++)
	{
		b->scspTick(1);
		if(tmrBitSet(tmrReadWord(b, REG_SCIPD), BIT_A))
		{
			reqSample = s;
			break;
		}
	}

	const bool ok = reqSample >= 0 && reqSample <= TMR_BYTE_MAX_AFTER;
	char got[64], exp[64];
	std::snprintf(got, sizeof(got), "%d", reqSample);
	std::snprintf(exp, sizeof(exp), "<= %d", TMR_BYTE_MAX_AFTER);
	report("tmr_tim_byte_p94", ok, got, exp);
}

static void run_int_pending_bits_p97()
{
	Rig r;
	SystemBus* b = r.bus.get();
	tmrWriteWord(b, TM_OFFS[0], 0x00FE);
	tmrWriteWord(b, TM_OFFS[1], 0x00FE);
	tmrWriteWord(b, TM_OFFS[2], 0x00FE);
	for(int s = 0; s < INT_PENDING_CAP; s++)
		b->scspTick(1);

	const uint16_t scipd = tmrReadWord(b, REG_SCIPD);
	const uint16_t mcipd = tmrReadWord(b, REG_MCIPD);
	const bool okTimers = tmrBitSet(scipd, BIT_A) && tmrBitSet(scipd, BIT_B) && tmrBitSet(scipd, BIT_C) &&
		tmrBitSet(mcipd, BIT_A) && tmrBitSet(mcipd, BIT_B) && tmrBitSet(mcipd, BIT_C);

	b->scspTick(1);
	const uint16_t scipd2 = tmrReadWord(b, REG_SCIPD);
	const uint16_t mcipd2 = tmrReadWord(b, REG_MCIPD);
	const bool okEach = tmrBitSet(scipd2, BIT_EACH) && tmrBitSet(mcipd2, BIT_EACH);

	char got[128], exp[128];
	std::snprintf(got, sizeof(got), "SCIPD %04X MCIPD %04X each %04X %04X", scipd, mcipd, scipd2, mcipd2);
	std::snprintf(exp, sizeof(exp), "bits 6,7,8 set, bit 10 after one more tick");
	report("int_pending_bits_p97", okTimers && okEach, got, exp);
}

static void run_int_reset_p96()
{
	Rig r;
	SystemBus* b = r.bus.get();
	tmrWriteWord(b, TM_OFFS[0], 0x00FE);
	for(int s = 0; s < INT_PENDING_CAP; s++)
		b->scspTick(1);

	const bool aPending = tmrBitSet(tmrReadWord(b, REG_SCIPD), BIT_A);
	const bool eachPending = tmrBitSet(tmrReadWord(b, REG_SCIPD), BIT_EACH);
	const bool okPre = aPending && eachPending;

	tmrWriteWord(b, REG_SCIRE, 0x0040);
	const uint16_t scipd1 = tmrReadWord(b, REG_SCIPD);
	const uint16_t mcipd1 = tmrReadWord(b, REG_MCIPD);
	const bool okScire = !tmrBitSet(scipd1, BIT_A) && tmrBitSet(scipd1, BIT_EACH) && tmrBitSet(mcipd1, BIT_A);

	tmrWriteWord(b, REG_MCIRE, 0x0040);
	const uint16_t mcipd2 = tmrReadWord(b, REG_MCIPD);
	const bool okMcire = !tmrBitSet(mcipd2, BIT_A);

	char got[128], exp[128];
	std::snprintf(got, sizeof(got), "SCIRE %04X %04X MCIRE %04X", scipd1, mcipd1, mcipd2);
	std::snprintf(exp, sizeof(exp), "SCIRE clears SCIPD bit 6 only, MCIRE clears MCIPD bit 6");
	report("int_reset_p96", okPre && okScire && okMcire, got, exp);
}

static void run_int_cpu_bit5_p96()
{
	Rig r;
	SystemBus* b = r.bus.get();
	tmrWriteWord(b, TM_OFFS[0], 0x00FE);
	for(int s = 0; s < INT_PENDING_CAP; s++)
		b->scspTick(1);

	const uint16_t p = tmrReadWord(b, REG_SCIPD);
	tmrWriteWord(b, REG_SCIPD, 0xFFFF);
	const uint16_t scipd1 = tmrReadWord(b, REG_SCIPD);
	const bool okSet = scipd1 == (p | 0x0020);

	tmrWriteWord(b, REG_SCIPD, 0x0000);
	const uint16_t scipd2 = tmrReadWord(b, REG_SCIPD);
	const bool okClr = scipd2 == scipd1;

	const uint16_t pm = tmrReadWord(b, REG_MCIPD);
	tmrWriteWord(b, REG_MCIPD, 0xFFFF);
	const uint16_t mcipd1 = tmrReadWord(b, REG_MCIPD);
	const bool okSetM = mcipd1 == (pm | 0x0020);

	tmrWriteWord(b, REG_MCIPD, 0x0000);
	const uint16_t mcipd2 = tmrReadWord(b, REG_MCIPD);
	const bool okClrM = mcipd2 == mcipd1;

	char got[128], exp[128];
	std::snprintf(got, sizeof(got), "SCIPD %04X %04X MCIPD %04X %04X", scipd1, scipd2, mcipd1, mcipd2);
	std::snprintf(exp, sizeof(exp), "bit 5 set by 1, 0 leaves unchanged");
	report("int_cpu_bit5_p96", okSet && okClr && okSetM && okClrM, got, exp);
}

static void run_int_scilv_p98()
{
	Rig r;
	SystemBus* b = r.bus.get();

	// Level 6 for timer A (bit 6: SCILV2=1, SCILV1=1, SCILV0=0 → 110b).
	// Level 5 for bits 7-10 (bit 7: SCILV2=1, SCILV1=0, SCILV0=1 → 101b).
	tmrWriteWord(b, REG_SCILV0, 0x0080);
	tmrWriteWord(b, REG_SCILV1, 0x0040);
	tmrWriteWord(b, REG_SCILV2, 0x00C0);

	tmrWriteWord(b, TM_OFFS[0], 0x00FE);
	tmrWriteWord(b, TM_OFFS[1], 0x00FE);
	for(int s = 0; s < INT_PENDING_CAP; s++)
		b->scspTick(1);

	// SCIEB 0: nothing enabled, level 0.
	tmrWriteWord(b, REG_SCIEB, 0x0000);
	const int lv0 = b->scspLevel68k();

	// SCIEB 0x40: timer A enabled, level 6.
	tmrWriteWord(b, REG_SCIEB, 0x0040);
	const int lvA = b->scspLevel68k();

	// SCIEB 0x80 with only timer B pending: level 5.
	tmrWriteWord(b, REG_SCIRE, 0x0040);
	tmrWriteWord(b, REG_SCIEB, 0x0080);
	const int lvB = b->scspLevel68k();

	// SCIEB 0x400 with only bit 10 pending: level 5.
	tmrWriteWord(b, REG_SCIRE, 0x0080);
	tmrWriteWord(b, REG_MCIRE, 0x0080);
	tmrWriteWord(b, REG_SCIEB, 0x0400);
	const int lvE = b->scspLevel68k();

	// SCIEB 0xC0 with A and B pending again: level 6, the higher of the two.
	tmrWriteWord(b, TM_OFFS[0], 0x00FE);
	tmrWriteWord(b, TM_OFFS[1], 0x00FE);
	for(int s = 0; s < INT_PENDING_CAP; s++)
		b->scspTick(1);
	tmrWriteWord(b, REG_SCIEB, 0x00C0);
	const int lvAB = b->scspLevel68k();

	const bool ok = lv0 == 0 && lvA == 6 && lvB == 5 && lvE == 5 && lvAB == 6;
	char got[128], exp[128];
	std::snprintf(got, sizeof(got), "%d %d %d %d %d", lv0, lvA, lvB, lvE, lvAB);
	std::snprintf(exp, sizeof(exp), "0 6 5 5 6");
	report("int_scilv_p98", ok, got, exp);
}

static void run_int_scu_p95()
{
	Rig r;
	SystemBus* b = r.bus.get();

	for(int i = 0; i < 4; i++)
		b->scuRegs[IST_OFF + i] = 0;

	tmrWriteWord(b, TM_OFFS[0], 0x00FE);
	tmrWriteWord(b, REG_MCIEB, 0x0000);
	for(int s = 0; s < INT_PENDING_CAP; s++)
		b->scspTick(1);
	const bool okOff = (b->scuRegs[IST_OFF + 3] & (1u << IST_BIT6)) == 0;

	tmrWriteWord(b, REG_MCIEB, 0x0040);
	for(int s = 0; s < INT_PENDING_CAP; s++)
		b->scspTick(1);
	const bool okOn = (b->scuRegs[IST_OFF + 3] & (1u << IST_BIT6)) != 0;

	char got[64], exp[64];
	std::snprintf(got, sizeof(got), "off %d on %d",
		(b->scuRegs[IST_OFF + 3] >> IST_BIT6 & 1),
		(b->scuRegs[IST_OFF + 3] >> IST_BIT6 & 1));
	std::snprintf(exp, sizeof(exp), "IST bit 6 0 then 1");
	report("int_scu_p95", okOff && okOn, got, exp);
}

static void run_midi_rest_p90()
{
	Rig r;
	SystemBus* b = r.bus.get();
	// The engine's MIDI FIFO starts with phantom occupancy; a short run drains it to the true empty state.
	for(int s = 0; s < MIDI_SETTLE; s++)
		b->scspTick(1);

	const uint16_t v = tmrReadWord(b, REG_MIDI);
	const bool ok = (v & MIDI_MIEMP) != 0 && (v & MIDI_MOEMP) != 0 &&
		(v & MIDI_MIFULL) == 0 && (v & MIDI_MIOVF) == 0 && (v & MIDI_MOFULL) == 0 &&
		(v & MIDI_MIBUF) == 0;
	char got[64], exp[64];
	std::snprintf(got, sizeof(got), "%04X", v);
	std::snprintf(exp, sizeof(exp), "MIEMP MOEMP set, MIFULL MIOVF MOFULL MIBUF clear");
	report("midi_rest_p90", ok, got, exp);
}

static void run_midi_out_p91()
{
	Rig r;
	SystemBus* b = r.bus.get();
	// Drain the FIFO's initial phantom occupancy before the test writes its own bytes.
	for(int s = 0; s < MIDI_SETTLE; s++)
		b->scspTick(1);

	tmrWriteWord(b, REG_MOBUF, 0x0090);
	const uint16_t v0 = tmrReadWord(b, REG_MIDI);
	const bool okMoemp0 = (v0 & MIDI_MOEMP) == 0;

	tmrWriteWord(b, REG_MOBUF, 0x0091);
	tmrWriteWord(b, REG_MOBUF, 0x0092);
	tmrWriteWord(b, REG_MOBUF, 0x0093);
	const uint16_t v1 = tmrReadWord(b, REG_MIDI);
	const bool okMofull = (v1 & MIDI_MOFULL) != 0;

	tmrClearBit(b, REG_SCIRE, BIT_MIDI_OUT);

	int moempSample = -1;
	int bit9Sample = -1;
	for(int s = 1; s <= MIDI_OUT_CAP; s++)
	{
		b->scspTick(1);
		const uint16_t v = tmrReadWord(b, REG_MIDI);
		if(moempSample < 0 && (v & MIDI_MOEMP) != 0)
			moempSample = s;
		if(bit9Sample < 0 && tmrBitSet(tmrReadWord(b, REG_SCIPD), BIT_MIDI_OUT))
			bit9Sample = s;
		if(moempSample >= 0 && bit9Sample >= 0)
			break;
	}

	bool ok = okMoemp0 && okMofull;
	if(moempSample < MIDI_OUT_MOEMP_LO || moempSample > MIDI_OUT_MOEMP_HI)
		ok = false;
	if(bit9Sample != moempSample)
		ok = false;

	tmrWriteWord(b, REG_MOBUF, 0x0094);
	const bool okBit9Clear = !tmrBitSet(tmrReadWord(b, REG_SCIPD), BIT_MIDI_OUT);
	ok = ok && okBit9Clear;

	char got[128], exp[128];
	std::snprintf(got, sizeof(got), "moemp %d bit9 %d clear %d", moempSample, bit9Sample, (int)okBit9Clear);
	std::snprintf(exp, sizeof(exp), "moemp in [%d,%d], bit9 same, clear after write", MIDI_OUT_MOEMP_LO, MIDI_OUT_MOEMP_HI);
	report("midi_out_p91", ok, got, exp);
}

static void run_midi_in_p98()
{
	Rig r;
	SystemBus* b = r.bus.get();
	bool ok = true;
	for(int s = 0; s < MIDI_IN_CAP; s++)
	{
		b->scspTick(1);
		if(tmrBitSet(tmrReadWord(b, REG_SCIPD), 3))
		{
			ok = false;
			break;
		}
	}
	const uint16_t v = tmrReadWord(b, REG_MIDI);
	ok = ok && (v & MIDI_MIEMP) != 0;
	char got[64], exp[64];
	std::snprintf(got, sizeof(got), "%04X", v);
	std::snprintf(exp, sizeof(exp), "bit 3 never set, MIEMP 1");
	report("midi_in_p98", ok, got, exp);
}

// SCIPD bit 10, "one interrupt each sample" (p. 98, Table 4.38), as a sound CPU that polls SCIPD and clears the bit
// through SCIRE sees it (Sega Rally's driver does, with SCIEB 0): run with the chip sample by sample (scspRun, #289)
// it counts one edge per sample. The control hands it the whole segment after the chip's samples, the order the
// native ran them in before #289: it counts one edge for the segment. Since #485 the chip steps at each sample's end,
// after the 68000's cycles of that sample, so the CPU sees the last one as it runs on: one more poll.
static int edgesSeen(SystemBus* b, bool sampleGrain)
{
	tmrWriteWord(b, REG_SCIRE, 0x7FF);
	int edges = 0;
	const auto poll = [&](int32_t) {
		if(tmrBitSet(tmrReadWord(b, REG_SCIPD), BIT_EACH))
		{
			edges++;
			tmrClearBit(b, REG_SCIRE, BIT_EACH);
		}
	};
	const int32_t cycles = static_cast<int32_t>(GRAIN_SAMPLES) * GRAIN_CYCLES_PER_SAMPLE;
	if(sampleGrain) { b->scspRun(cycles, poll); poll(0); }
	else { b->scspTick(GRAIN_SAMPLES); poll(cycles); }
	return edges;
}

static void run_each_sample_edges_p98()
{
	Rig r;
	const int got = edgesSeen(r.bus.get(), true);
	char g[32], e[32];
	std::snprintf(g, sizeof(g), "%d", got);
	std::snprintf(e, sizeof(e), "%u", GRAIN_SAMPLES);
	report("each_sample_edges_p98", got == static_cast<int>(GRAIN_SAMPLES), g, e);
	Rig c;
	const int ctl = edgesSeen(c.bus.get(), false);
	std::snprintf(g, sizeof(g), "%d", ctl);
	report("control_segment_after_chip_one_edge", ctl == 1, g, "1");
}

// scspRun hands the sound CPU the segment's cycles, none lost or added: a call for each sample's cycles up to the
// sample's end, where the chip steps, and one for the rest, which the next call's sample goes on from (#485)
static void run_scsp_run_cycles()
{
	Rig r;
	const int32_t whole = 7;
	const int32_t rest = 5;
	const int32_t total = whole * GRAIN_CYCLES_PER_SAMPLE + rest;   // a segment's count that doesn't end on a sample
	int32_t given = 0, calls = 0;
	const uint32_t samples = r.bus->scspRun(total, [&](int32_t c) { given += c; calls++; });
	char g[96], e[96];
	std::snprintf(g, sizeof(g), "%d cycles in %d calls, %u samples, %d into the next", given, calls, samples, r.bus->scsp.phase68k);
	std::snprintf(e, sizeof(e), "%d cycles in %d calls, %d samples, %d into the next", total, whole + 1, whole, rest);
	report("scsp_run_cycles", given == total && calls == whole + 1 && samples == static_cast<uint32_t>(whole) &&
		r.bus->scsp.phase68k == rest, g, e);
}

static void run_timers()
{
	run_each_sample_edges_p98();
	run_scsp_run_cycles();
	run_tmr_period_p93();
	run_tmr_tim_byte_p94();
	run_int_pending_bits_p97();
	run_int_reset_p96();
	run_int_cpu_bit5_p96();
	run_int_scilv_p98();
	run_int_scu_p95();
	run_midi_rest_p90();
	run_midi_out_p91();
	run_midi_in_p98();
}

} // namespace timer_cases

int main()
{
	timer_cases::run_timers();
	return finish();
}
