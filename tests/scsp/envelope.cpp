/**
 *    Name:         envelope.cpp
 *    Description:  The SCSP's envelope against a real console (docs/decisions.md, the console's scsp_envelope 0.3.0 and
 *                  scsp_envelope_krs 0.4.1 runs, 26-11-2026, cheviman/saturn-fullset#202): the attack's step times, the release, decay 1 and
 *                  decay 2 periods, the attack's end and the key rate scale.
 *    Version:      0.1.0
 *    Created:      26-11-2026
 *    Modified:     26-11-2026
 *    Author:       Sebastian Toyos
 */
#include "scsp/scsp.h"
#include "system_bus/system_bus.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <vector>

using namespace saturn;

// The console's measured values (docs/decisions.md, 26-11-2026, cheviman/saturn-fullset#202).
static const int ATTACK_10_DELTAS[] = {
	32, 32, 32, 32, 32, 32, 32, 64, 32, 64, 32, 64, 96, 64, 128, 128, 192, 288, 705
};
static const int ATTACK_08_DELTAS[] = {
	512, 512, 512, 512, 512, 512, 512, 1024, 512, 1024, 512, 1024, 1536, 1024, 2048, 2048, 3072, 4608, 11265
};
static const int ATTACK_END_CONSOLE[] = {
	359468, 267052, 178476, 133676, 89900, 67372, 44076, 33324, 22316, 16812,
	11180, 8428, 5612, 4172, 2796, 2108, 1404, 1044, 700, 528,
	352, 266, 178, 134, 96, 76, 52, 40, 26, 20, 20
};
static const double KRS_CONSOLE[] = {
	16384, 13141, 10923, 9387, 1365, 1163, 16384, 13141, 683, 587,
	10923, 293, 13056, 86, 73, 2048, 128, 86, 73, 16384
};
static const int KRS_KRS[] = {
	0, 0, 0, 0, 0, 0, 0, 1, 2, 2,
	4, 4, 8, 8, 8, 0xE, 0xE, 0xE, 0xE, 0xF
};
static const int KRS_OCT[] = {
	0, 0, 1, 1, 7, 7, -1, -1, 7, 7,
	-3, 7, -8, 7, 7, -8, 0, 3, 7, 7
};
static const int KRS_FNS[] = {
	0, 0x200, 0, 0x200, 0, 0x200, 0x200, 0x200, 0, 0x200,
	0, 0x200, 0x200, 0, 0x200, 0, 0, 0, 0x200, 0x200
};

static int failures = 0;

static void report(const char* name, bool ok, const char* got, const char* expected)
{
	if(ok)
	{
		std::printf("PASS %s\n", name);
	}
	else
	{
		std::printf("FAIL %s: %s against %s\n", name, got, expected);
		failures++;
	}
}

static void word(ScspEngine* e, int off, uint16_t v)
{
	e->reg[off]     = static_cast<uint8_t>(v >> 8);
	e->reg[off + 1] = static_cast<uint8_t>(v & 0xFF);
	e->notifyWrite(off, 2);
}

static void setup(ScspEngine* e, int ar, int d1r, int d2r, int dl, int rr, int krs, int oct, int fns)
{
	// 64 samples at 0x10000: 32 of 0x2000 then 32 of 0xE000, big-endian.
	for(int i = 0; i < 32; i++)
	{
		e->ram[0x10000 + i * 2]     = 0x20;
		e->ram[0x10000 + i * 2 + 1] = 0x00;
	}
	for(int i = 0; i < 32; i++)
	{
		e->ram[0x10000 + (32 + i) * 2]     = 0xE0;
		e->ram[0x10000 + (32 + i) * 2 + 1] = 0x00;
	}

	word(e, 0x00, 0x0000);
	word(e, 0x02, 0x0000); // SA low; SA = 0x10000
	word(e, 0x04, 0x0000); // LSA = 0
	word(e, 0x06, 0x0040); // LEA = 64
	word(e, 0x08, (d2r << 11) | (d1r << 6) | ar);
	word(e, 0x0A, (krs << 10) | (dl << 5) | rr);
	word(e, 0x0C, 0x0000);
	word(e, 0x0E, 0x0000);
	word(e, 0x10, ((oct & 0xF) << 11) | (fns & 0x7FF));
	word(e, 0x12, 0x0000);
	word(e, 0x14, 0x0000);
	word(e, 0x16, 0xE000);
}

static int level(ScspEngine* e)
{
	return (e->slots[0].ecurp << 5) | (e->slots[0].att >> 5);
}

// The step period in samples for a rate R (0x01..0x1F) with KRS off, as the console ticks it: 2^(13 - R/2) for even
// R, 2/3 of the even rate below for odd R, 1FH as fast as 1EH.
static double stepPeriod(int r)
{
	if(r > 0x1E)
		r = 0x1E;
	if(r & 1)
		return (2.0 / 3.0) * std::ldexp(1.0, 13 - (r - 1) / 2);
	return std::ldexp(1.0, 13 - r / 2);
}

// The attack's end may differ from the console's by the first tick's phase, a step period, and the two samples the
// console's key on takes to show; from AR 19H up the attack isn't the steps' rule (its lengths are the console's),
// so a sample is allowed instead.
static int attackTolerance(int ar)
{
	return static_cast<int>(std::lround(ar >= 0x19 ? 1.0 : stepPeriod(ar))) + 2;
}

// The levels a period is measured over: 8 levels are 256 steps, so the 4, 5, 6 or 7 steps of every four ticks
// (the odd rates and the key scale's) average out within 1 %.
static const int PERIOD_LEVELS = 8;

// Runs the engine until PERIOD_LEVELS + 1 changes of level(e) within [lo, hi] (a segment's own level steps) and
// returns the samples a level took between the first and the last, or -1 if they didn't come within `cap` samples.
static double periodOf(ScspEngine* e, int lo, int hi, int cap)
{
	int prev = (e->slots[0].ecurp << 5) | (e->slots[0].att >> 5);
	std::vector<int> changes;
	for(int i = 1; i <= cap && static_cast<int>(changes.size()) <= PERIOD_LEVELS; i++)
	{
		e->advance(1);
		const int cur = (e->slots[0].ecurp << 5) | (e->slots[0].att >> 5);
		if(cur != prev)
		{
			if(cur >= lo && cur <= hi)
				changes.push_back(i);
			prev = cur;
		}
	}
	if(static_cast<int>(changes.size()) <= PERIOD_LEVELS)
		return -1.0;
	return static_cast<double>(changes[PERIOD_LEVELS] - changes[0]) / PERIOD_LEVELS;
}

// A period against the expected one, within `tolerance` (a fraction) or a sample.
static void checkPeriod(const char* name, double got, double expected, double tolerance)
{
	char g[64], x[64];
	std::snprintf(g, sizeof(g), "%.1f", got);
	std::snprintf(x, sizeof(x), "%.1f", expected);
	const double d = std::fabs(got - expected);
	report(name, got >= 0.0 && (d <= expected * tolerance || d <= 1.0), g, x);
}

// The samples a run may take to show PERIOD_LEVELS + 1 levels of a period, with room for the first one's phase.
static int capFor(double levelSamples)
{
	return static_cast<int>((PERIOD_LEVELS + 2) * levelSamples) + 100;
}

// Key on slot 0 (KYONB then KYONEX).
static void keyOn(ScspEngine* e)
{
	word(e, 0x00, 0x0021 | 0x0800);
	word(e, 0x00, 0x0021 | 0x0800 | 0x1000);
}

// Key off slot 0 (KYONB off then KYONEX).
static void keyOff(ScspEngine* e)
{
	word(e, 0x00, 0x0021);
	word(e, 0x00, 0x0021 | 0x1000);
}

static void checkAttackCurve(const char* name, int ar, const int* expected, int nexp, int nsamples)
{
	auto bus = std::make_unique<SystemBus>();
	ScspEngine* e = bus->scspEngine;
	setup(e, ar, 0, 0, 0, 0x1F, 0xF, 0, 0);
	keyOn(e);

	std::vector<int> samples;
	std::vector<int> levels;
	int prev = level(e);
	samples.push_back(0);
	levels.push_back(prev);
	for(int i = 1; i <= nsamples; i++)
	{
		e->advance(1);
		int cur = level(e);
		if(cur != prev)
		{
			samples.push_back(i);
			levels.push_back(cur);
			prev = cur;
		}
	}

	int idxStart = -1, idxEnd = -1;
	for(int i = 0; i < (int)samples.size(); i++)
	{
		if(idxStart < 0 && levels[i] == 0x12)
			idxStart = i;
		if(idxStart >= 0 && levels[i] == 0x20)
		{
			idxEnd = i;
			break;
		}
	}

	if(idxStart < 0 || idxEnd < 0 || idxEnd - idxStart != nexp)
	{
		char got[256] = "window not found or wrong size";
		char exp[256];
		std::snprintf(exp, sizeof(exp), "%d deltas", nexp);
		report(name, false, got, exp);
		return;
	}

	bool ok = true;
	char got[256] = "";
	char exp[256] = "";
	for(int i = 0; i < nexp; i++)
	{
		int d = samples[idxStart + 1 + i] - samples[idxStart + i];
		if(d != expected[i])
		{
			ok = false;
			if(got[0] == '\0')
				std::snprintf(got, sizeof(got), "%d at delta %d", d, i);
		}
	}
	if(ok)
		report(name, true, "", "");
	else
	{
		std::snprintf(exp, sizeof(exp), "expected deltas from console");
		report(name, false, got, exp);
	}
}

int main()
{
	// 1. attack_curve_10
	checkAttackCurve("attack_curve_10", 0x10, ATTACK_10_DELTAS, 19, 3000);

	// 2. attack_curve_08
	checkAttackCurve("attack_curve_08", 0x08, ATTACK_08_DELTAS, 19, 40000);

	// 3. attack_end
	for(int ar = 0x01; ar <= 0x1F; ar++)
	{
		auto bus = std::make_unique<SystemBus>();
		ScspEngine* e = bus->scspEngine;
		setup(e, ar, 0, 0, 0, 0x1F, 0xF, 0, 0);
		keyOn(e);

		int endSample = -1;
		for(int i = 1; i <= 400000; i++)
		{
			e->advance(1);
			if(level(e) == 0x20)
			{
				endSample = i;
				break;
			}
		}

		const int console = ATTACK_END_CONSOLE[ar - 1];
		const int tol = attackTolerance(ar);
		char name[64], got[64], exp[64];
		std::snprintf(name, sizeof(name), "attack_end_%02X", ar);
		std::snprintf(got, sizeof(got), "%d", endSample);
		std::snprintf(exp, sizeof(exp), "%d (tol %d)", console - 2, tol);
		report(name, endSample >= 0 && std::abs(endSample - (console - 2)) <= tol, got, exp);
	}

	// 4. release_period: from the key off, the release's level steps (61H and up).
	for(int rr = 0x01; rr <= 0x1E; rr++)
	{
		auto bus = std::make_unique<SystemBus>();
		ScspEngine* e = bus->scspEngine;
		setup(e, 0x1F, 0, 0, 0, rr, 0xF, 0, 0);
		keyOn(e);
		for(int i = 0; i < 200; i++)
			e->advance(1);
		keyOff(e);
		char name[64];
		std::snprintf(name, sizeof(name), "release_period_%02X", rr);
		const double want = 32.0 * stepPeriod(rr);
		checkPeriod(name, periodOf(e, 0x61, 0x7F, capFor(want)), want, 0.005);
	}

	// 5. decay_period: decay 1's level steps (21H and up) with DL 1FH, decay 2's (41H and up) with DL 0.
	for(int r = 0x01; r <= 0x1E; r++)
	{
		const double want = 32.0 * stepPeriod(r);
		char name[64];
		{
			auto bus = std::make_unique<SystemBus>();
			ScspEngine* e = bus->scspEngine;
			setup(e, 0x1F, r, 0, 0x1F, 0x1F, 0xF, 0, 0);
			keyOn(e);
			std::snprintf(name, sizeof(name), "decay1_period_%02X", r);
			checkPeriod(name, periodOf(e, 0x21, 0x3F, capFor(want)), want, 0.005);
		}
		{
			auto bus = std::make_unique<SystemBus>();
			ScspEngine* e = bus->scspEngine;
			setup(e, 0x1F, 0x1F, r, 0, 0x1F, 0xF, 0, 0);
			keyOn(e);
			std::snprintf(name, sizeof(name), "decay2_period_%02X", r);
			checkPeriod(name, periodOf(e, 0x41, 0x5F, capFor(want)), want, 0.005);
		}
	}

	// 6. krs: a release at RR 08H, against the console's samples a level (its 3 levels round to the sample, so 1 %).
	for(int i = 0; i < static_cast<int>(sizeof(KRS_CONSOLE) / sizeof(KRS_CONSOLE[0])); i++)
	{
		auto bus = std::make_unique<SystemBus>();
		ScspEngine* e = bus->scspEngine;
		setup(e, 0x1F, 0, 0, 0, 0x08, KRS_KRS[i], KRS_OCT[i], KRS_FNS[i]);
		keyOn(e);
		for(int s = 0; s < 200; s++)
			e->advance(1);
		keyOff(e);
		char name[64];
		std::snprintf(name, sizeof(name), "krs_%X_oct%+d_fns%03X", KRS_KRS[i], KRS_OCT[i], KRS_FNS[i]);
		checkPeriod(name, periodOf(e, 0x61, 0x7F, capFor(32.0 * stepPeriod(0x08))), KRS_CONSOLE[i], 0.01);
	}

	std::printf("%d failed\n", failures);
	return failures ? 1 : 0;
}
