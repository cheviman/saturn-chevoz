/**
 *    Name:         slots.cpp
 *    Description:  The SCSP's slots against ST-077-R2, the SCSP manual (#100): each case names the page and table it
 *                  checks. The envelope's EGHOLD, LPSLNK and key rate scaling beyond tests/scsp/envelope.cpp; the LFO;
 *                  FM; the data sources; TL and the mixer's send levels and pans; the interpolator (#54). The #100
 *                  cases' first drafts came from the local worker against an exact spec and a check that built and ran
 *                  them; each was read and fixed here. The interpolator's were written without it.
 *    Version:      0.2.0
 *    Created:      28-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */
#include "scsp_harness.h"

using namespace scsp_test;

// ===== the envelope: EGHOLD, LPSLNK and the key rate scale on every rate (p. 41-46) =====
namespace eg_cases {

// --- eg group ---

// The number of samples the loop fills for the cases that need them (the test's own choice: 0x40 = 64, the default
// LEA; the LPSLNK cases override with their own LEA).
static constexpr int EG_LEA_DEFAULT = 0x40;
// The EGHOLD cases run 500 samples into the attack (the test's own choice: AR 10H's attack ends near 700, so 500 is
// safely inside it).
static constexpr int EG_EGHOLD_SAMPLES = 500;
// The cap for counting samples until the phase leaves PHASE_ATTACK (the test's own choice: AR 10H ends near 700, so
// 5000 is safe).
static constexpr int EG_ATTACK_CAP = 5000;
// The LPSLNK cases: the expected address at which decay 1 starts (LSA, in samples, at one sample of the wave a
// sample) and the tolerance in samples (the test's own choice: the address moves one sample per advance, so 2
// covers the phase update's timing).
static constexpr int EG_LPSLNK_LSA_HOLD = 2000;
static constexpr int EG_LPSLNK_LSA_EARLY = 100;
static constexpr int EG_LPSLNK_TOL = 2;
// The LPSLNK cases' LEA in samples (the test's own choice: 4000, enough for the attack and decay to run).
static constexpr int EG_LPSLNK_LEA = 4000;
// The cap for the early-LPSLNK case: the attack is slow (AR 08H, ~22,000 samples), so 400,000 covers the decay 1
// and decay 2 transitions.
static constexpr int EG_LPSLNK_EARLY_CAP = 400000;
// The cap for the past-DL case: decay 1 runs to 3FFH, which at D1R 0x1C is fast, but 100,000 is safe.
static constexpr int EG_LPSLNK_PAST_DL_CAP = 100000;
// The KRS cases: the expected samples per level for the release at RR 08H with KRS 8, OCT 7, FNS 200H, as the
// console measured it (docs/decisions.md, 26-11-2026, cheviman/saturn-fullset#202: 73 samples a level).
static constexpr double EG_KRS_EXPECTED = 73.0;
// The number of level changes to record for the KRS period measurement (the test's own choice: 9 changes give 8
// intervals, enough to average out the odd-rate step pattern).
static constexpr int EG_KRS_CHANGES = 9;
// The cap for the KRS period measurement (the test's own choice: 200,000 samples, enough for 9 level changes at
// ~73 samples each).
static constexpr int EG_KRS_CAP = 200000;
// The KRS attack case: the console's AR 0CH attack ends at sample 8428 (envelope.cpp's ATTACK_END_CONSOLE, 26-11-2026),
// 8426 once the 2 samples the console's key on takes to show are taken off.
static constexpr int EG_KRS_ATTACK_EXPECTED = 8426;
// One step period of AR 0CH (2^(13 - 0x0C / 2) = 128 samples, the first tick's phase) plus those 2 samples.
static constexpr int EG_KRS_ATTACK_TOL = 130;
// The cap for the KRS attack case (the test's own choice: 400,000, enough for the slow AR 08H attack with KRS).
static constexpr int EG_KRS_ATTACK_CAP = 400000;

static void eg_eghold_level_p41()
{
	// ST-077-R2 p. 41-42, EGHOLD, Figure 4.14: with EGHOLD = 1 the attack's level is held at 000H (the loudest).
	// AR 10H, EGHOLD 1, D1R 0, DL 0. For samples 1 to 500 (still in the attack), envOf must equal
	// TABLE_EG_GAIN[0] (TL 0 is unity: TL_TABLE[0] is 1024, so env = TABLE_EG_GAIN[att] * TL_TABLE[tl] >> 10 =
	// TABLE_EG_GAIN[0] * 1024 >> 10 = TABLE_EG_GAIN[0]) and phase must be PHASE_ATTACK.
	Rig r;
	ScspEngine* e = r.e;
	ram16Fill(e, WAVE_BASE, EG_LEA_DEFAULT, 0x4000);
	SlotSetup c;
	c.ar = 0x10;
	c.eghold = 1;
	c.d1r = 0;
	c.dl = 0;
	c.lpctl = 1;
	c.lea = EG_LEA_DEFAULT;
	c.oct = 0;
	c.fns = 0;
	c.krs = 0xF;
	c.tl = 0;
	c.sdir = 0;
	c.disdl = 7;
	setupSlot(e, 0, c);
	keyOn(e, 0);

	const int expectedEnv = TABLE_EG_GAIN[0];
	int failSample = -1;
	for(int i = 1; i <= EG_EGHOLD_SAMPLES; i++)
	{
		e->advance(1);
		const int env = envOf(e, 0);
		const int ph = phase(e, 0);
		if(env != expectedEnv || ph != PHASE_ATTACK)
		{
			failSample = i;
			break;
		}
	}
	if(failSample < 0)
		report("eg_eghold_level_p41", true, "", "");
	else
	{
		char got[64], exp[64];
		std::snprintf(got, sizeof(got), "sample %d: env %d, phase %d", failSample, envOf(e, 0), phase(e, 0));
		std::snprintf(exp, sizeof(exp), "env %d, phase %d", expectedEnv, PHASE_ATTACK);
		report("eg_eghold_level_p41", false, got, exp);
	}
}

static void eg_eghold_length_p41()
{
	// ST-077-R2 p. 41: AR controls how long EG stays at 000H before moving to segment 2. Two rigs,
	// AR 10H, D1R 0, DL 0, one with EGHOLD 1 and one with EGHOLD 0. Count the samples until phase leaves
	// PHASE_ATTACK (cap 5000). PASS when both counts are equal and under the cap (the console's AR 10H attack ends
	// at about 700 samples).
	Rig r1;
	ScspEngine* e1 = r1.e;
	ram16Fill(e1, WAVE_BASE, EG_LEA_DEFAULT, 0x4000);
	SlotSetup c1;
	c1.ar = 0x10;
	c1.eghold = 1;
	c1.d1r = 0;
	c1.dl = 0;
	c1.lpctl = 1;
	c1.lea = EG_LEA_DEFAULT;
	c1.oct = 0;
	c1.fns = 0;
	c1.krs = 0xF;
	c1.tl = 0;
	c1.sdir = 0;
	c1.disdl = 7;
	setupSlot(e1, 0, c1);
	keyOn(e1, 0);

	int count1 = -1;
	for(int i = 1; i <= EG_ATTACK_CAP; i++)
	{
		e1->advance(1);
		if(phase(e1, 0) != PHASE_ATTACK)
		{
			count1 = i;
			break;
		}
	}

	Rig r2;
	ScspEngine* e2 = r2.e;
	ram16Fill(e2, WAVE_BASE, EG_LEA_DEFAULT, 0x4000);
	SlotSetup c2;
	c2.ar = 0x10;
	c2.eghold = 0;
	c2.d1r = 0;
	c2.dl = 0;
	c2.lpctl = 1;
	c2.lea = EG_LEA_DEFAULT;
	c2.oct = 0;
	c2.fns = 0;
	c2.krs = 0xF;
	c2.tl = 0;
	c2.sdir = 0;
	c2.disdl = 7;
	setupSlot(e2, 0, c2);
	keyOn(e2, 0);

	int count2 = -1;
	for(int i = 1; i <= EG_ATTACK_CAP; i++)
	{
		e2->advance(1);
		if(phase(e2, 0) != PHASE_ATTACK)
		{
			count2 = i;
			break;
		}
	}

	if(count1 < 0 || count2 < 0 || count1 != count2)
	{
		char got[64], exp[64];
		std::snprintf(got, sizeof(got), "eghold1 %d, eghold0 %d", count1, count2);
		std::snprintf(exp, sizeof(exp), "equal and under %d", EG_ATTACK_CAP);
		report("eg_eghold_length_p41", false, got, exp);
	}
	else
		report("eg_eghold_length_p41", true, "", "");
}

static void eg_lpslnk_hold_p43()
{
	// ST-077-R2 p. 43, LPSLNK, Figure 4.15: the EG reaches 000H before the read address reaches the loop start; it
	// stays at 000H in the attack until the address reaches SA+LSA, then decay 1 starts. AR 0x1F (fast attack),
	// LPSLNK 1, LSA 2000, LEA 4000, D1R 0, DL 0x1F. Expect at sample 1000: attenuation == 0 and phase
	// PHASE_ATTACK; the first sample whose phase is not PHASE_ATTACK is within 2 of 2000 (LSA, at one sample of the
	// wave a sample).
	Rig r;
	ScspEngine* e = r.e;
	ram16Fill(e, WAVE_BASE, EG_LPSLNK_LEA, 0x4000);
	SlotSetup c;
	c.ar = 0x1F;
	c.lpslnk = 1;
	c.lsa = EG_LPSLNK_LSA_HOLD;
	c.lea = EG_LPSLNK_LEA;
	c.d1r = 0;
	c.dl = 0x1F;
	c.lpctl = 1;
	c.oct = 0;
	c.fns = 0;
	c.krs = 0xF;
	c.tl = 0;
	c.sdir = 0;
	c.disdl = 7;
	setupSlot(e, 0, c);
	keyOn(e, 0);

	// Run to sample 1000.
	for(int i = 0; i < 1000; i++)
		e->advance(1);

	bool ok = true;
	char got[64] = "", exp[64] = "";
	const int att1000 = attenuation(e, 0);
	const int ph1000 = phase(e, 0);
	if(att1000 != 0 || ph1000 != PHASE_ATTACK)
	{
		ok = false;
		std::snprintf(got, sizeof(got), "sample 1000: att %d, phase %d", att1000, ph1000);
		std::snprintf(exp, sizeof(exp), "att 0, phase %d", PHASE_ATTACK);
	}

	// Find the first sample after 1000 whose phase is not PHASE_ATTACK.
	int leaveSample = -1;
	for(int i = 1001; i <= EG_LPSLNK_LSA_HOLD + EG_LPSLNK_TOL + 100; i++)
	{
		e->advance(1);
		if(phase(e, 0) != PHASE_ATTACK)
		{
			leaveSample = i;
			break;
		}
	}
	if(ok && (leaveSample < 0 || std::abs(leaveSample - EG_LPSLNK_LSA_HOLD) > EG_LPSLNK_TOL))
	{
		ok = false;
		std::snprintf(got, sizeof(got), "leave at %d", leaveSample);
		std::snprintf(exp, sizeof(exp), "within %d of %d", EG_LPSLNK_TOL, EG_LPSLNK_LSA_HOLD);
	}

	if(ok)
		report("eg_lpslnk_hold_p43", true, "", "");
	else
		report("eg_lpslnk_hold_p43", false, got, exp);
}

static void eg_lpslnk_early_p44()
{
	// ST-077-R2 p. 44-45, Figure 4.16: the address reaches the loop start before the attack reaches 000H; decay 1
	// starts there from the level the attack had, SCL, and when SCL is louder than DL decay 1 runs to DL and decay
	// 2 starts. AR 0x08 (slow: its attack takes ~22,000 samples), LPSLNK 1, LSA 100, LEA 4000, D1R 0x10, DL 0x1F.
	// Expect: the first sample whose phase is not PHASE_ATTACK is within 2 of 100, its phase is PHASE_DECAY and its
	// attenuation is above 0 and its top 5 bits (att >> 5) below 0x1F; then, within 400,000 more samples, the phase
	// becomes PHASE_SUSTAIN (decay 2) and at that sample (att >> 5) == 0x1F.
	Rig r;
	ScspEngine* e = r.e;
	ram16Fill(e, WAVE_BASE, EG_LPSLNK_LEA, 0x4000);
	SlotSetup c;
	c.ar = 0x08;
	c.lpslnk = 1;
	c.lsa = EG_LPSLNK_LSA_EARLY;
	c.lea = EG_LPSLNK_LEA;
	c.d1r = 0x10;
	c.dl = 0x1F;
	c.lpctl = 1;
	c.oct = 0;
	c.fns = 0;
	c.krs = 0xF;
	c.tl = 0;
	c.sdir = 0;
	c.disdl = 7;
	setupSlot(e, 0, c);
	keyOn(e, 0);

	// Find the first sample whose phase is not PHASE_ATTACK.
	int leaveSample = -1;
	for(int i = 1; i <= EG_LPSLNK_LSA_EARLY + EG_LPSLNK_TOL + 100; i++)
	{
		e->advance(1);
		if(phase(e, 0) != PHASE_ATTACK)
		{
			leaveSample = i;
			break;
		}
	}

	bool ok = true;
	char got[64] = "", exp[64] = "";
	if(leaveSample < 0 || std::abs(leaveSample - EG_LPSLNK_LSA_EARLY) > EG_LPSLNK_TOL)
	{
		ok = false;
		std::snprintf(got, sizeof(got), "leave at %d", leaveSample);
		std::snprintf(exp, sizeof(exp), "within %d of %d", EG_LPSLNK_TOL, EG_LPSLNK_LSA_EARLY);
	}
	else
	{
		const int ph = phase(e, 0);
		const int att = attenuation(e, 0);
		const int attTop = att >> 5;
		if(ph != PHASE_DECAY || att <= 0 || attTop >= 0x1F)
		{
			ok = false;
			std::snprintf(got, sizeof(got), "sample %d: phase %d, att %d (top %d)", leaveSample, ph, att, attTop);
			std::snprintf(exp, sizeof(exp), "phase %d, att > 0, top < 0x1F", PHASE_DECAY);
		}
		else
		{
			// Run until phase becomes PHASE_SUSTAIN.
			int sustainSample = -1;
			for(int i = 0; i < EG_LPSLNK_EARLY_CAP; i++)
			{
				e->advance(1);
				if(phase(e, 0) == PHASE_SUSTAIN)
				{
					sustainSample = i + leaveSample + 1;
					break;
				}
			}
			if(sustainSample < 0)
			{
				ok = false;
				std::snprintf(got, sizeof(got), "no sustain within %d", EG_LPSLNK_EARLY_CAP);
				std::snprintf(exp, sizeof(exp), "phase %d", PHASE_SUSTAIN);
			}
			else
			{
				const int sustainTop = attenuation(e, 0) >> 5;
				if(sustainTop != 0x1F)
				{
					ok = false;
					std::snprintf(got, sizeof(got), "sustain at %d: att top %d", sustainSample, sustainTop);
					std::snprintf(exp, sizeof(exp), "att top 0x1F");
				}
			}
		}
	}

	if(ok)
		report("eg_lpslnk_early_p44", true, "", "");
	else
		report("eg_lpslnk_early_p44", false, got, exp);
}

static void eg_lpslnk_past_dl_p45()
{
	// ST-077-R2 p. 45, Figure 4.17: SCL is already past DL, quieter; decay 1 never reaches DL, so it goes on to
	// 3FFH and stays in decay 1, never moving to decay 2. AR 0x08, LPSLNK 1, LSA 100, LEA 4000, D1R 0x1C, DL 0x02.
	// Expect: the phase leaves PHASE_ATTACK within 2 of sample 100 (to PHASE_DECAY); for the next 100,000 samples
	// the phase is never PHASE_SUSTAIN; at the end attenuation == SCSP_ENV_MASK (3FFH) and phase == PHASE_DECAY.
	Rig r;
	ScspEngine* e = r.e;
	ram16Fill(e, WAVE_BASE, EG_LPSLNK_LEA, 0x4000);
	SlotSetup c;
	c.ar = 0x08;
	c.lpslnk = 1;
	c.lsa = EG_LPSLNK_LSA_EARLY;
	c.lea = EG_LPSLNK_LEA;
	c.d1r = 0x1C;
	c.dl = 0x02;
	c.lpctl = 1;
	c.oct = 0;
	c.fns = 0;
	c.krs = 0xF;
	c.tl = 0;
	c.sdir = 0;
	c.disdl = 7;
	setupSlot(e, 0, c);
	keyOn(e, 0);

	// Find the first sample whose phase is not PHASE_ATTACK.
	int leaveSample = -1;
	for(int i = 1; i <= EG_LPSLNK_LSA_EARLY + EG_LPSLNK_TOL + 100; i++)
	{
		e->advance(1);
		if(phase(e, 0) != PHASE_ATTACK)
		{
			leaveSample = i;
			break;
		}
	}

	bool ok = true;
	char got[64] = "", exp[64] = "";
	if(leaveSample < 0 || std::abs(leaveSample - EG_LPSLNK_LSA_EARLY) > EG_LPSLNK_TOL)
	{
		ok = false;
		std::snprintf(got, sizeof(got), "leave at %d", leaveSample);
		std::snprintf(exp, sizeof(exp), "within %d of %d", EG_LPSLNK_TOL, EG_LPSLNK_LSA_EARLY);
	}
	else
	{
		const int ph = phase(e, 0);
		if(ph != PHASE_DECAY)
		{
			ok = false;
			std::snprintf(got, sizeof(got), "sample %d: phase %d", leaveSample, ph);
			std::snprintf(exp, sizeof(exp), "phase %d", PHASE_DECAY);
		}
		else
		{
			// Run for EG_LPSLNK_PAST_DL_CAP more samples, checking that phase is never PHASE_SUSTAIN.
			bool sawSustain = false;
			for(int i = 0; i < EG_LPSLNK_PAST_DL_CAP; i++)
			{
				e->advance(1);
				if(phase(e, 0) == PHASE_SUSTAIN)
				{
					sawSustain = true;
					break;
				}
			}
			if(sawSustain)
			{
				ok = false;
				std::snprintf(got, sizeof(got), "sustain seen");
				std::snprintf(exp, sizeof(exp), "no sustain");
			}
			else
			{
				const int att = attenuation(e, 0);
				const int phEnd = phase(e, 0);
				if(att != SCSP_ENV_MASK || phEnd != PHASE_DECAY)
				{
					ok = false;
					std::snprintf(got, sizeof(got), "end: att %d, phase %d", att, phEnd);
					std::snprintf(exp, sizeof(exp), "att 0x%03X, phase %d", SCSP_ENV_MASK, PHASE_DECAY);
				}
			}
		}
	}

	if(ok)
		report("eg_lpslnk_past_dl_p45", true, "", "");
	else
		report("eg_lpslnk_past_dl_p45", false, got, exp);
}

static void eg_krs_decay1_p43()
{
	// ST-077-R2 p. 43, KRS: the key rate scaling is the EG's, all of its rates. The console measured, for the
	// release at RR 08H with KRS 8, OCT 7, FNS 200H, 73 samples a level (a level is 32 steps of the attenuation,
	// i.e. a change of att >> 5); the same scale must apply to decay 1. Decay 1: AR 0x1F, D1R 0x08, DL 0x1F, KRS 8,
	// OCT 7, FNS 0x200. Measure the samples a level takes: run sample by sample (cap 200,000) and record the
	// samples at which (phase << 5 | att >> 5) changes while it is inside the segment's range (decay 1: 0x21 to
	// 0x3F, i.e. phase PHASE_DECAY); take the first 9 such changes; the period is (change[8] - change[0]) / 8.
	// Expected 73.0, within 1 %.
	Rig r;
	ScspEngine* e = r.e;
	ram16Fill(e, WAVE_BASE, EG_LEA_DEFAULT, 0x4000);
	SlotSetup c;
	c.ar = 0x1F;
	c.d1r = 0x08;
	c.dl = 0x1F;
	c.krs = 8;
	c.oct = 7;
	c.fns = 0x200;
	c.lpctl = 1;
	c.lea = EG_LEA_DEFAULT;
	c.tl = 0;
	c.sdir = 0;
	c.disdl = 7;
	setupSlot(e, 0, c);
	keyOn(e, 0);

	std::vector<int> changes;
	int prev = (phase(e, 0) << 5) | (attenuation(e, 0) >> 5);
	for(int i = 1; i <= EG_KRS_CAP && static_cast<int>(changes.size()) < EG_KRS_CHANGES; i++)
	{
		e->advance(1);
		const int cur = (phase(e, 0) << 5) | (attenuation(e, 0) >> 5);
		if(cur != prev)
		{
			// Decay 1: phase PHASE_DECAY, att >> 5 from 0x21 to 0x3F.
			if(cur >= 0x21 && cur <= 0x3F)
				changes.push_back(i);
			prev = cur;
		}
	}

	if(static_cast<int>(changes.size()) < EG_KRS_CHANGES)
	{
		char got[64], exp[64];
		std::snprintf(got, sizeof(got), "only %d changes", static_cast<int>(changes.size()));
		std::snprintf(exp, sizeof(exp), "%d changes", EG_KRS_CHANGES);
		report("eg_krs_decay1_p43", false, got, exp);
	}
	else
	{
		const double period = static_cast<double>(changes[EG_KRS_CHANGES - 1] - changes[0]) / (EG_KRS_CHANGES - 1);
		reportValue("eg_krs_decay1_p43", near(period, EG_KRS_EXPECTED, 0.01), period, EG_KRS_EXPECTED);
	}
}

static void eg_krs_decay2_p43()
{
	// ST-077-R2 p. 43, KRS: the same scale must apply to decay 2. Decay 2: AR 0x1F, D1R 0x1F, D2R 0x08, DL 0, KRS 8,
	// OCT 7, FNS 0x200. Measure the samples a level takes: run sample by sample (cap 200,000) and record the
	// samples at which (phase << 5 | att >> 5) changes while it is inside the segment's range (decay 2: 0x41 to
	// 0x5F, phase PHASE_SUSTAIN); take the first 9 such changes; the period is (change[8] - change[0]) / 8.
	// Expected 73.0, within 1 %.
	Rig r;
	ScspEngine* e = r.e;
	ram16Fill(e, WAVE_BASE, EG_LEA_DEFAULT, 0x4000);
	SlotSetup c;
	c.ar = 0x1F;
	c.d1r = 0x1F;
	c.d2r = 0x08;
	c.dl = 0;
	c.krs = 8;
	c.oct = 7;
	c.fns = 0x200;
	c.lpctl = 1;
	c.lea = EG_LEA_DEFAULT;
	c.tl = 0;
	c.sdir = 0;
	c.disdl = 7;
	setupSlot(e, 0, c);
	keyOn(e, 0);

	std::vector<int> changes;
	int prev = (phase(e, 0) << 5) | (attenuation(e, 0) >> 5);
	for(int i = 1; i <= EG_KRS_CAP && static_cast<int>(changes.size()) < EG_KRS_CHANGES; i++)
	{
		e->advance(1);
		const int cur = (phase(e, 0) << 5) | (attenuation(e, 0) >> 5);
		if(cur != prev)
		{
			// Decay 2: phase PHASE_SUSTAIN, att >> 5 from 0x41 to 0x5F.
			if(cur >= 0x41 && cur <= 0x5F)
				changes.push_back(i);
			prev = cur;
		}
	}

	if(static_cast<int>(changes.size()) < EG_KRS_CHANGES)
	{
		char got[64], exp[64];
		std::snprintf(got, sizeof(got), "only %d changes", static_cast<int>(changes.size()));
		std::snprintf(exp, sizeof(exp), "%d changes", EG_KRS_CHANGES);
		report("eg_krs_decay2_p43", false, got, exp);
	}
	else
	{
		const double period = static_cast<double>(changes[EG_KRS_CHANGES - 1] - changes[0]) / (EG_KRS_CHANGES - 1);
		reportValue("eg_krs_decay2_p43", near(period, EG_KRS_EXPECTED, 0.01), period, EG_KRS_EXPECTED);
	}
}

static void eg_krs_attack_p43()
{
	// ST-077-R2 p. 43, KRS: the attack at AR 08H with KRS 4, OCT 0, FNS 0 has the effective rate of AR 0CH with KRS
	// off (2*8 + 2*4 = 2*0x0C), and the console's AR 0CH attack ends at sample 8428 - 2 = 8426 (the envelope test's
	// ATTACK_END_CONSOLE, with the 2 samples the console's key on takes to show). Setup: AR 0x08, KRS 4, D1R 0, DL
	// 0. Count the samples until phase leaves PHASE_ATTACK (cap 400,000); PASS within 130 of 8426 (one step period
	// of AR 0CH, 128 samples, plus the 2).
	Rig r;
	ScspEngine* e = r.e;
	ram16Fill(e, WAVE_BASE, EG_LEA_DEFAULT, 0x4000);
	SlotSetup c;
	c.ar = 0x08;
	c.krs = 4;
	c.d1r = 0;
	c.dl = 0;
	c.lpctl = 1;
	c.lea = EG_LEA_DEFAULT;
	c.oct = 0;
	c.fns = 0;
	c.tl = 0;
	c.sdir = 0;
	c.disdl = 7;
	setupSlot(e, 0, c);
	keyOn(e, 0);

	int endSample = -1;
	for(int i = 1; i <= EG_KRS_ATTACK_CAP; i++)
	{
		e->advance(1);
		if(phase(e, 0) != PHASE_ATTACK)
		{
			endSample = i;
			break;
		}
	}

	if(endSample < 0 || std::abs(endSample - EG_KRS_ATTACK_EXPECTED) > EG_KRS_ATTACK_TOL)
	{
		char got[64], exp[64];
		std::snprintf(got, sizeof(got), "%d", endSample);
		std::snprintf(exp, sizeof(exp), "%d (tol %d)", EG_KRS_ATTACK_EXPECTED, EG_KRS_ATTACK_TOL);
		report("eg_krs_attack_p43", false, got, exp);
	}
	else
		report("eg_krs_attack_p43", true, "", "");
}

static void run_eg()
{
	eg_eghold_level_p41();
	eg_eghold_length_p41();
	eg_lpslnk_hold_p43();
	eg_lpslnk_early_p44();
	eg_lpslnk_past_dl_p45();
	eg_krs_decay1_p43();
	eg_krs_decay2_p43();
	eg_krs_attack_p43();
}

} // namespace eg_cases

// ===== the LFO: waves, depths, rates, reset and noise (p. 37, p. 76-79) =====
namespace lfo_cases {

// --- LFO test helpers ---

// The ALFO's depth in the EG table: the index of TABLE_EG_GAIN whose value equals the slot's env, minus 1 (the
// ALFO added to the EG's 000H). -1 when no table entry matches.
static int alfoOf(ScspEngine* e)
{
	const int env = envOf(e, 0);
	for(int k = SCSP_ENV_MASK; k >= 0; k--)
	{
		if(TABLE_EG_GAIN[k] == env)
			return k - 1;
	}
	return -1;
}

// The PLFO's signed value from one sample's phase step: (step - 1024) / 2, with PLFOS 7 the mod is PLFO * 4 * 2^7
// >> 8 = PLFO * 4, so the step is 1024 + PLFO * 4 and the signed value is (step - 1024) / 4 * 4 / 2 = PLFO.
static int plfoOf(ScspEngine* e)
{
	const int before = e->slots[0].fcnt;
	e->advance(1);
	const int after = e->slots[0].fcnt;
	return (after - before - 1024) / 2;
}

// A slot's $12 word: LFORE, LFOF, PLFOWS, PLFOS, ALFOWS, ALFOS (ST-077-R2 p. 77, Table 4.20).
static void writeLfoWord(ScspEngine* e, int lfore, int lfof, int plfows, int plfos, int alfows, int alfos)
{
	slotWord(e, 0, 0x12, static_cast<uint16_t>((lfore << 15) | (lfof << 10) | (plfows << 8) | (plfos << 5) |
		(alfows << 3) | alfos));
}

// The ALFO's setup: AR 0 and EGHOLD 1 hold the EG at 000H so only the ALFO moves the level (p. 78).
static SlotSetup alfoSetup(int alflows, int alfos)
{
	SlotSetup c;
	c.ar = 0;
	c.eghold = 1;
	c.tl = 0;
	c.sdir = 0;
	c.lpctl = 1;
	c.lea = 0x40;
	c.alfows = alflows;
	c.alfos = alfos;
	return c;
}

// The PLFO's setup: AR 1FH, SDIR 1, LEA 0xFFFF so the loop never wraps in the test.
static SlotSetup plfoSetup(int plfows, int plfos)
{
	SlotSetup c;
	c.ar = 0x1F;
	c.sdir = 1;
	c.lpctl = 1;
	c.lea = 0xFFFF;
	c.plfows = plfows;
	c.plfos = plfos;
	return c;
}

// The LFOF 1FH's period: 256 samples (Table 4.21, p. 77).
static constexpr int LFO_PERIOD_1F = 256;

// --- Cases ---

static void case_lfo_alfo_saw()
{
	Rig r;
	ScspEngine* e = r.e;
	ram16Fill(e, WAVE_BASE, 0x40, 0x4000);
	setupSlot(e, 0, alfoSetup(0, 7));
	writeLfoWord(e, 1, 0x1F, 0, 7, 0, 7);
	keyOn(e, 0);
	for(int i = 0; i < 10; i++)
		e->advance(1);
	writeLfoWord(e, 0, 0x1F, 0, 7, 0, 7);

	bool ok = true;
	for(int j = 0; j <= LFO_PERIOD_1F; j++)
	{
		e->advance(1);
		const int a = alfoOf(e);
		const int want = (j < LFO_PERIOD_1F) ? j : 0;
		if(std::abs(a - want) > 1)
		{
			ok = false;
			break;
		}
	}
	report("lfo_alfo_saw_p78", ok, ok ? "" : "saw shape off", "0..255, 0");
}

static void case_lfo_alfo_square()
{
	Rig r;
	ScspEngine* e = r.e;
	ram16Fill(e, WAVE_BASE, 0x40, 0x4000);
	setupSlot(e, 0, alfoSetup(1, 7));
	writeLfoWord(e, 1, 0x1F, 0, 7, 1, 7);
	keyOn(e, 0);
	for(int i = 0; i < 10; i++)
		e->advance(1);
	writeLfoWord(e, 0, 0x1F, 0, 7, 1, 7);

	bool ok = true;
	for(int j = 0; j < LFO_PERIOD_1F; j++)
	{
		e->advance(1);
		const int a = alfoOf(e);
		const int want = (j < 128) ? 0 : 255;
		if(std::abs(a - want) > 1)
		{
			ok = false;
			break;
		}
	}
	report("lfo_alfo_square_p78", ok, ok ? "" : "square shape off", "0 first half, 255 second");
}

static void case_lfo_alfo_triangle()
{
	Rig r;
	ScspEngine* e = r.e;
	ram16Fill(e, WAVE_BASE, 0x40, 0x4000);
	setupSlot(e, 0, alfoSetup(2, 7));
	writeLfoWord(e, 1, 0x1F, 0, 7, 2, 7);
	keyOn(e, 0);
	for(int i = 0; i < 10; i++)
		e->advance(1);
	writeLfoWord(e, 0, 0x1F, 0, 7, 2, 7);

	std::vector<int> vals;
	for(int j = 0; j < LFO_PERIOD_1F; j++)
	{
		e->advance(1);
		vals.push_back(alfoOf(e));
	}

	bool ok = vals[0] <= 1 && vals[128] >= 254 && vals[255] <= 2;
	for(int j = 1; j <= 128 && ok; j++)
		if(vals[j] < vals[j - 1])
			ok = false;
	for(int j = 129; j < LFO_PERIOD_1F && ok; j++)
		if(vals[j] > vals[j - 1])
			ok = false;
	report("lfo_alfo_triangle_p78", ok, ok ? "" : "triangle shape off", "0 start, 255 half, 0 end, monotonic");
}

// Table 4.24 (p. 79): ALFOS 1..7 displacements in dB.
static constexpr double ALFOS_DB[7] = {0.4, 0.8, 1.5, 3.0, 6.0, 12.0, 24.0};

static void case_lfo_alfos_depth()
{
	Rig r;
	ScspEngine* e = r.e;
	ram16Fill(e, WAVE_BASE, 0x40, 0x4000);
	setupSlot(e, 0, alfoSetup(1, 7));
	writeLfoWord(e, 1, 0x1F, 0, 7, 1, 7);
	keyOn(e, 0);
	for(int i = 0; i < 10; i++)
		e->advance(1);

	bool ok = true;
	int badAlfos = -1;
	for(int p = 1; p <= 7; p++)
	{
		// From the square's start: sample 64 is in its first half (ALFO 0), sample 192 in its second (FFH).
		writeLfoWord(e, 1, 0x1F, 0, 7, 1, p);
		e->advance(1);
		writeLfoWord(e, 0, 0x1F, 0, 7, 1, p);
		for(int j = 0; j <= 64; j++)
			e->advance(1);
		const int envLo = envOf(e, 0);
		for(int j = 65; j <= 192; j++)
			e->advance(1);
		const int envHi = envOf(e, 0);
		const double db = 20.0 * std::log10(static_cast<double>(envLo) / static_cast<double>(envHi));
		if(std::abs(db - ALFOS_DB[p - 1]) > 0.2)
		{
			ok = false;
			if(badAlfos < 0)
				badAlfos = p;
		}
	}
	char got[64] = "";
	if(!ok)
		std::snprintf(got, sizeof(got), "ALFOS %d off", badAlfos);
	report("lfo_alfos_depth_p79", ok, got, "0.4 0.8 1.5 3 6 12 24 dB");
}

static void case_lfo_plfo_saw()
{
	Rig r;
	ScspEngine* e = r.e;
	ram16Fill(e, WAVE_BASE, 0x40, 0x4000);
	setupSlot(e, 0, plfoSetup(0, 7));
	writeLfoWord(e, 1, 0x1F, 0, 7, 0, 7);
	keyOn(e, 0);
	for(int i = 0; i < 10; i++)
		e->advance(1);
	writeLfoWord(e, 0, 0x1F, 0, 7, 0, 7);

	bool ok = true;
	std::vector<int> vals;
	for(int j = 0; j < LFO_PERIOD_1F; j++)
	{
		vals.push_back(plfoOf(e));
	}
	const int want0 = 0, want127 = 127, want128 = -128, want255 = -1;
	if(std::abs(vals[0] - want0) > 1 || std::abs(vals[127] - want127) > 1 || std::abs(vals[128] - want128) > 1 ||
		std::abs(vals[255] - want255) > 1)
		ok = false;
	report("lfo_plfo_saw_p78", ok, ok ? "" : "saw shape off", "0, 127, -128, -1");
}

static void case_lfo_plfo_square()
{
	Rig r;
	ScspEngine* e = r.e;
	ram16Fill(e, WAVE_BASE, 0x40, 0x4000);
	setupSlot(e, 0, plfoSetup(1, 7));
	writeLfoWord(e, 1, 0x1F, 1, 7, 0, 0);
	keyOn(e, 0);
	for(int i = 0; i < 10; i++)
		e->advance(1);
	writeLfoWord(e, 0, 0x1F, 1, 7, 0, 0);

	bool ok = true;
	for(int j = 0; j < LFO_PERIOD_1F; j++)
	{
		const int v = plfoOf(e);
		const int want = (j < 128) ? 127 : -128;
		if(std::abs(v - want) > 1)
		{
			ok = false;
			break;
		}
	}
	report("lfo_plfo_square_p78", ok, ok ? "" : "square shape off", "127 first half, -128 second");
}

static void case_lfo_plfo_triangle()
{
	Rig r;
	ScspEngine* e = r.e;
	ram16Fill(e, WAVE_BASE, 0x40, 0x4000);
	setupSlot(e, 0, plfoSetup(2, 7));
	writeLfoWord(e, 1, 0x1F, 2, 7, 0, 0);
	keyOn(e, 0);
	for(int i = 0; i < 10; i++)
		e->advance(1);
	writeLfoWord(e, 0, 0x1F, 2, 7, 0, 0);

	std::vector<int> vals;
	for(int j = 0; j < LFO_PERIOD_1F; j++)
		vals.push_back(plfoOf(e));

	bool ok = std::abs(vals[0]) <= 1 && std::abs(vals[64] - 127) <= 1 && std::abs(vals[192] - (-128)) <= 1;
	for(int j = 0; j < LFO_PERIOD_1F && ok; j++)
		if(vals[j] < -128 || vals[j] > 127)
			ok = false;
	report("lfo_plfo_triangle_p78", ok, ok ? "" : "triangle shape off", "0 start, 127 quarter, -128 three-quarter");
}

// Table 4.24 (p. 79): PLFOS 1..7 in cents (downward deviation at FNS 0).
static constexpr double PLFOS_CENTS[7] = {7.0, 13.5, 27.0, 55.0, 112.0, 230.0, 494.0};

static void case_lfo_plfos_depth()
{
	Rig r;
	ScspEngine* e = r.e;
	ram16Fill(e, WAVE_BASE, 0x40, 0x4000);
	setupSlot(e, 0, plfoSetup(1, 7));
	writeLfoWord(e, 1, 0x1F, 0, 7, 1, 7);
	keyOn(e, 0);
	for(int i = 0; i < 10; i++)
		e->advance(1);

	bool ok = true;
	for(int p = 1; p <= 7; p++)
	{
		// From the square's start, sample 192 is in its second half (PLFO 80H).
		writeLfoWord(e, 1, 0x1F, 1, p, 0, 0);
		e->advance(1);
		writeLfoWord(e, 0, 0x1F, 1, p, 0, 0);
		for(int j = 0; j < 192; j++)
			e->advance(1);
		const int before = e->slots[0].fcnt;
		e->advance(1);
		const int after = e->slots[0].fcnt;
		const double d = static_cast<double>(after - before);
		const double cents = -1200.0 * std::log2(d / 1024.0);
		const double tol = std::max(PLFOS_CENTS[p - 1] * 0.01, 0.5);
		if(std::abs(cents - PLFOS_CENTS[p - 1]) > tol)
			ok = false;
	}
	report("lfo_plfos_depth_p79", ok, ok ? "" : "PLFOS depth off", "7 13.5 27 55 112 230 494 cents");
}

// Table 4.21 (p. 77): the LFO's frequency in Hz for LFOF 00H to 1FH.
static const char* const LFOF_HZ[32] = {
	"0.17", "0.19", "0.23", "0.27", "0.34", "0.39", "0.45", "0.55", "0.68", "0.78", "0.92", "1.10", "1.39", "1.60",
	"1.87", "2.27", "2.87", "3.31", "3.92", "4.79", "6.15", "7.18", "8.6",  "10.8", "14.4", "17.2", "21.5", "28.7",
	"43.1", "57.4", "86.1", "172.3"};

// The tolerance of a frequency string: half a unit of its last printed digit (0.17 -> 0.005, 8.6 -> 0.05).
static double hzTol(const char* s)
{
	const char* dot = std::strchr(s, '.');
	int digits = 0;
	if(dot)
	{
		digits = static_cast<int>(std::strlen(dot + 1));
	}
	return 0.5 * std::pow(10.0, -static_cast<double>(digits));
}

static void case_lfo_lfof()
{
	Rig r;
	ScspEngine* e = r.e;
	ram16Fill(e, WAVE_BASE, 0x40, 0x4000);
	setupSlot(e, 0, alfoSetup(0, 7));
	writeLfoWord(e, 1, 0x1F, 0, 7, 0, 7);
	keyOn(e, 0);
	for(int i = 0; i < 10; i++)
		e->advance(1);

	bool ok = true;
	int badLfof = -1;
	for(int lfof = 0; lfof < 32; lfof++)
	{
		// Held at its start, then let go: the count is a whole period from the saw's 0.
		writeLfoWord(e, 1, lfof, 0, 7, 0, 7);
		e->advance(1);
		writeLfoWord(e, 0, lfof, 0, 7, 0, 7);
		int prev = alfoOf(e);
		int samples = 0;
		bool dropped = false;
		for(int i = 0; i < 600000; i++)
		{
			e->advance(1);
			const int a = alfoOf(e);
			if(prev > 200 && a < 50)
			{
				dropped = true;
				samples = i + 1;
				break;
			}
			prev = a;
		}
		if(!dropped)
		{
			ok = false;
			if(badLfof < 0)
				badLfof = lfof;
			continue;
		}
		const double measured = 44100.0 / static_cast<double>(samples);
		const double want = std::atof(LFOF_HZ[lfof]);
		const double tol = hzTol(LFOF_HZ[lfof]) + 44100.0 / (samples - 1) - 44100.0 / samples;
		if(std::abs(measured - want) > tol)
		{
			ok = false;
			if(badLfof < 0)
				badLfof = lfof;
		}
	}
	char got[64] = "";
	if(!ok)
		std::snprintf(got, sizeof(got), "LFOF %02X off", badLfof);
	report("lfo_lfof_p77", ok, got, "Table 4.21 frequencies");
}

static void case_lfo_lfore()
{
	Rig r;
	ScspEngine* e = r.e;
	ram16Fill(e, WAVE_BASE, 0x40, 0x4000);
	setupSlot(e, 0, alfoSetup(0, 7));
	writeLfoWord(e, 1, 0x1F, 0, 7, 0, 7);
	keyOn(e, 0);
	for(int i = 0; i < 10; i++)
		e->advance(1);
	writeLfoWord(e, 0, 0x1F, 0, 7, 0, 7);

	for(int i = 0; i < 100; i++)
		e->advance(1);
	const int after100 = alfoOf(e);

	bool ok = std::abs(after100 - 100) <= 1;

	writeLfoWord(e, 1, 0x1F, 0, 7, 0, 7);
	for(int i = 0; i < 1000 && ok; i++)
	{
		e->advance(1);
		if(alfoOf(e) != 0)
			ok = false;
	}

	writeLfoWord(e, 0, 0x1F, 0, 7, 0, 7);
	e->advance(1);
	const int a0 = alfoOf(e);
	for(int i = 0; i < 49; i++)
		e->advance(1);
	const int a50 = alfoOf(e);
	if(std::abs(a0) > 1 || std::abs(a50 - 50) > 1)
		ok = false;

	report("lfo_lfore_p77", ok, ok ? "" : "LFORE reset/run off", "100 at 100, 0 held, 0 then 50");
}

static void case_lfo_noise()
{
	// p. 37: with the noise wave (ALFOWS 3), LFORE and LFOF don't act; the noise runs free. Three rigs with the same
	// noise seed must record the same sequence.
	auto runNoise = [](int lfof, bool rehold) -> std::vector<int>
	{
		Rig r;
		ScspEngine* e = r.e;
		ram16Fill(e, WAVE_BASE, 0x40, 0x4000);
		setupSlot(e, 0, alfoSetup(3, 7));
		writeLfoWord(e, 1, lfof, 0, 7, 3, 7);
		keyOn(e, 0);
		for(int i = 0; i < 10; i++)
			e->advance(1);
		writeLfoWord(e, 0, lfof, 0, 7, 3, 7);
		if(rehold)
			writeLfoWord(e, 1, lfof, 0, 7, 3, 7);
		std::vector<int> vals;
		for(int i = 0; i < 1000; i++)
		{
			e->advance(1);
			vals.push_back(alfoOf(e));
		}
		return vals;
	};

	const std::vector<int> a = runNoise(0, false);
	const std::vector<int> b = runNoise(0x1F, false);
	const std::vector<int> c = runNoise(0x1F, true);

	bool ok = (a == b) && (a == c);
	std::vector<int> uniq = a;
	std::sort(uniq.begin(), uniq.end());
	uniq.erase(std::unique(uniq.begin(), uniq.end()), uniq.end());
	if(static_cast<int>(uniq.size()) < 100)
		ok = false;

	report("lfo_noise_p37", ok, ok ? "" : "noise not free or too few values", "same sequence, >= 100 distinct");
}

static void run_lfo()
{
	case_lfo_alfo_saw();
	case_lfo_alfo_square();
	case_lfo_alfo_triangle();
	case_lfo_alfos_depth();
	case_lfo_plfo_saw();
	case_lfo_plfo_square();
	case_lfo_plfo_triangle();
	case_lfo_plfos_depth();
	case_lfo_lfof();
	case_lfo_lfore();
	case_lfo_noise();
}

} // namespace lfo_cases

// ===== FM: the stack generation MDXSL/MDYSL read, MDL's shift and its wrap (p. 46, p. 63-68) =====
namespace fm_cases {

// --- FM test part: FM between slots (ST-077-R2 p. 46, p. 58-68) ---

static constexpr int RAMP_LEN = 8192;
static constexpr int RAMP_BASE = WAVE_BASE;
static constexpr int RAMP_START = 2048;
static constexpr int RAMP_OFFSET = 2 * RAMP_START;
static constexpr int MOD_CONST_NEG32768 = -32768;
static constexpr int MOD_CONST_NEG1500 = -1500;
static constexpr int MOD_CONST_ADDR = WAVE_BASE + 0x8000;
static constexpr int MOD_CONST_LEA = 0x40;
static constexpr int MOD_CONST_COUNT = 64;
static constexpr int CHECK_FROM = 4;
static constexpr int CHECK_TO = 300;
static constexpr int CHECK_TO_GEN = 400;
static constexpr int MDL_MIN = 5;
static constexpr int MDL_MAX = 9;
static constexpr int MDL_SHIFT_BASE = 32;
// The shift's 10 valid address bits (p. 68): -1500 goes back to -476.
static constexpr int FM_SHIFT_WRAP = 1024;

static void fillRamp(ScspEngine* e)
{
	std::vector<int> ramp(RAMP_LEN);
	for(int k = 0; k < RAMP_LEN; k++)
		ramp[k] = k;
	ram16(e, RAMP_BASE, ramp);
}

static void fillConstant(ScspEngine* e, int addr, int count, int value)
{
	ram16Fill(e, addr, count, value);
}

static void makeModSlot(SlotSetup& s, int sa, int lea, int lpctl)
{
	s.sa = sa;
	s.lea = lea;
	s.lpctl = lpctl;
	s.sdir = 1;
	s.oct = 0;
	s.fns = 0;
	s.ar = 0x1F;
	s.disdl = 0;
	s.tl = 0;
}

static void makeCarSlot(SlotSetup& s, int sa, int mdl, int mdxsl, int mdysl)
{
	s.sa = sa;
	s.lea = 0xFFFF;
	s.lpctl = 1;
	s.sdir = 1;
	s.oct = 0;
	s.fns = 0;
	s.ar = 0x1F;
	s.disdl = 0;
	s.tl = 0;
	s.mdl = mdl;
	s.mdxsl = mdxsl;
	s.mdysl = mdysl;
}

static void checkGeneration(const char* name, int c, int m, int slLatest, int slPast)
{
	const int pairs[2][2] = { { slLatest, 1 }, { slPast, 0 } };
	bool ok = true;
	char detail[128] = "";

	for(int p = 0; p < 2; p++)
	{
		const int sl = pairs[p][0];
		const int isLatest = pairs[p][1];

		Rig r;
		ScspEngine* e = r.e;
		fillRamp(e);

		SlotSetup sm, sc;
		makeModSlot(sm, RAMP_BASE, 0xFFFF, 1);
		makeCarSlot(sc, RAMP_BASE, 0xF, sl, sl);

		setupSlot(e, m, sm);
		setupSlot(e, c, sc);
		keyMask(e, (1u << m) | (1u << c));
		for(int n = 0; n < CHECK_FROM; n++)
			e->advance(1);

		for(int n = CHECK_FROM; n <= CHECK_TO_GEN; n++)
		{
			e->advance(1);
			const int got = stackOut(e, c);
			int expected;
			if(isLatest)
				expected = 2 * n - 1;
			else
				expected = 2 * n - 2;

			if(got != expected)
			{
				ok = false;
				if(detail[0] == '\0')
					std::snprintf(detail, sizeof(detail), "SL %02X sample %d: %d against %d", sl, n, got, expected);
			}
		}
	}

	report(name, ok, ok ? "" : detail, ok ? "" : "2n-1 (latest) / 2n-2 (past)");
}

// Whether the carrier reads the ramp shifted by expectedShift at samples CHECK_FROM..CHECK_TO; the first sample off
// goes to detail.
static bool checkMdlShift(int mdl, int modValue, int expectedShift, char* detail, size_t detailSize)
{
	Rig r;
	ScspEngine* e = r.e;
	fillRamp(e);
	fillConstant(e, MOD_CONST_ADDR, MOD_CONST_COUNT, modValue);

	SlotSetup sm, sc;
	makeModSlot(sm, MOD_CONST_ADDR, MOD_CONST_LEA, 1);
	makeCarSlot(sc, RAMP_BASE + RAMP_OFFSET, mdl, 0x1F, 0x1F);

	setupSlot(e, 1, sm);
	setupSlot(e, 2, sc);
	keyMask(e, (1u << 1) | (1u << 2));
	for(int n = 0; n < CHECK_FROM; n++)
		e->advance(1);

	bool ok = true;

	for(int n = CHECK_FROM; n <= CHECK_TO; n++)
	{
		e->advance(1);
		const int got = stackOut(e, 2);
		const int expected = RAMP_START + n - expectedShift;

		if(got != expected)
		{
			ok = false;
			if(detail[0] == '\0')
				std::snprintf(detail, detailSize, "MDL %X sample %d: %d against %d", mdl, n, got, expected);
		}
	}
	return ok;
}

static void run_fm()
{
	// 1. Generation (Table 4.16): the carrier adds the modulator's output to its read address;
	//    SL 1CH-3BH reads the latest (previous sample's) output, the rest one sample older.
	checkGeneration("fm_generation_c2_m1_p65", 2, 1, 0x1F, 0x3F);
	checkGeneration("fm_generation_c2_m0_p65", 2, 0, 0x1E, 0x3E);
	checkGeneration("fm_generation_c4_m0_p65", 4, 0, 0x1C, 0x3C);
	checkGeneration("fm_generation_c4_m31_p65", 4, 31, 0x3B, 0x1B);
	checkGeneration("fm_generation_c31_m3_p65", 31, 3, 0x24, 0x04);

	// 2. fm_mdl_p67 (Table 4.17): the address shift at MDL 5..9 is 32, 64, 128, 256, 512 for ZD at its most;
	//    the modulator outputs -32768, so the shift is the full amount.
	{
		bool ok = true;
		char detail[128] = "";
		for(int mdl = MDL_MIN; mdl <= MDL_MAX; mdl++)
			ok = checkMdlShift(mdl, MOD_CONST_NEG32768, MDL_SHIFT_BASE << (mdl - MDL_MIN), detail, sizeof(detail)) && ok;
		report("fm_mdl_p67", ok, ok ? "" : detail, ok ? "" : "shifted ramp");
	}

	// 3. fm_mdl_0_4_p46 (Table 4.15): MDL 0 to 4 add nothing to the address; the output is the ramp as is.
	{
		bool ok = true;
		char detail[128] = "";
		for(int mdl = 0; mdl < MDL_MIN; mdl++)
			ok = checkMdlShift(mdl, MOD_CONST_NEG32768, 0, detail, sizeof(detail)) && ok;
		report("fm_mdl_0_4_p46", ok, ok ? "" : detail, ok ? "" : "the ramp unshifted");
	}

	// 4. fm_clip_p68 (p. 68): the shift keeps 10 valid address bits; past 1K words it wraps back toward 0.
	//    -1500 wraps to -476 (remainder by 1024, sign kept); -32768 is a whole number of 1K words, so shift 0.
	{
		Rig r;
		ScspEngine* e = r.e;
		fillRamp(e);
		fillConstant(e, MOD_CONST_ADDR, MOD_CONST_COUNT, MOD_CONST_NEG1500);

		SlotSetup sm, sc;
		makeModSlot(sm, MOD_CONST_ADDR, MOD_CONST_LEA, 1);
		makeCarSlot(sc, RAMP_BASE + RAMP_OFFSET, 0xF, 0x1F, 0x1F);

		setupSlot(e, 1, sm);
		setupSlot(e, 2, sc);
		keyMask(e, (1u << 1) | (1u << 2));
		for(int n = 0; n < CHECK_FROM; n++)
			e->advance(1);

		bool ok = true;
		char detail[128] = "";

		for(int n = CHECK_FROM; n <= CHECK_TO; n++)
		{
			e->advance(1);
			const int got = stackOut(e, 2);
			const int expected = RAMP_START + n + (MOD_CONST_NEG1500 % FM_SHIFT_WRAP);
			if(got != expected)
			{
				ok = false;
				if(detail[0] == '\0')
					std::snprintf(detail, sizeof(detail), "sample %d: %d against %d", n, got, expected);
			}
		}

		// Also check -32768 with MDL 0xF: shift is 0.
		Rig r2;
		ScspEngine* e2 = r2.e;
		fillRamp(e2);
		fillConstant(e2, MOD_CONST_ADDR, MOD_CONST_COUNT, MOD_CONST_NEG32768);

		SlotSetup sm2, sc2;
		makeModSlot(sm2, MOD_CONST_ADDR, MOD_CONST_LEA, 1);
		makeCarSlot(sc2, RAMP_BASE + RAMP_OFFSET, 0xF, 0x1F, 0x1F);

		setupSlot(e2, 1, sm2);
		setupSlot(e2, 2, sc2);
		keyMask(e2, (1u << 1) | (1u << 2));
		for(int n = 0; n < CHECK_FROM; n++)
			e2->advance(1);

		for(int n = CHECK_FROM; n <= CHECK_TO; n++)
		{
			e2->advance(1);
			const int got = stackOut(e2, 2);
			const int expected = RAMP_START + n;
			if(got != expected)
			{
				ok = false;
				if(detail[0] == '\0')
					std::snprintf(detail, sizeof(detail), "neg32768 sample %d: %d against %d", n, got, expected);
			}
		}

		report("fm_clip_p68", ok, ok ? "" : detail, ok ? "" : "wrapped shift");
	}
}

} // namespace fm_cases

// ===== the data sources: SSCTL, SBCTL, PCM8B (p. 36-37) =====
namespace source_cases {

// --- source: the slot's data source (ST-077-R2 p. 36-37) ---

// The sample the tests put in RAM for the source cases (the test's own choice).
static constexpr int SRC_SAMPLE = 0x1234;
// The 8-bit byte the tests put in RAM for the 8-bit cases (the test's own choice).
static constexpr int SRC_BYTE = 0x12;
// The window a case runs the engine over to observe the output (the test's own choice).
static constexpr int SRC_WINDOW = 200;
// The samples a noise case runs to count distinct values (the test's own choice).
static constexpr int SRC_NOISE_SAMPLES = 1000;
// The minimum distinct values a noise output must take over SRC_NOISE_SAMPLES (the test's own choice).
static constexpr int SRC_NOISE_MIN_DISTINCT = 500;
// The samples a zero-data case runs to confirm the output stays 0 (the test's own choice).
static constexpr int SRC_ZERO_SAMPLES = 1000;
// The cap for the EG-phase comparison in case 4 (the test's own choice).
static constexpr int SRC_EG_CAP = 5000;
// The sample at which a single-sample case is read (the test's own choice).
static constexpr int SRC_READ_SAMPLE = 4;

static void case_src_ssctl0_memory_p37()
{
	// Table 4.12 (p. 37): SSCTL 0 reads the data in sound RAM at the slot's address. With SDIR 1 the output is
	// the 16-bit value read, signed, so 0x1234 is 4660.
	Rig r;
	ScspEngine* e = r.e;
	ram16Fill(e, WAVE_BASE, 0x40, SRC_SAMPLE);
	SlotSetup c;
	c.ssctl = 0;
	c.sdir = 1;
	c.oct = 0;
	c.fns = 0;
	c.ar = 0x1F;
	c.lpctl = 1;
	c.lea = 0x40;
	setupSlot(e, 0, c);
	keyOn(e, 0);

	bool ok = true;
	int firstBad = -1;
	int firstGot = 0;
	for(int i = 0; i < SRC_WINDOW; i++)
	{
		e->advance(1);
		const int s = i + 1;
		if(s >= 2 && stackOut(e, 0) != SRC_SAMPLE)
		{
			ok = false;
			if(firstBad < 0)
			{
				firstBad = s;
				firstGot = stackOut(e, 0);
			}
		}
	}
	char got[64], exp[64];
	if(ok)
	{
		std::snprintf(got, sizeof(got), "0x%04X", SRC_SAMPLE);
		std::snprintf(exp, sizeof(exp), "0x%04X", SRC_SAMPLE);
		report("src_ssctl0_memory_p37", true, got, exp);
	}
	else
	{
		std::snprintf(got, sizeof(got), "0x%04X at sample %d", firstGot, firstBad);
		std::snprintf(exp, sizeof(exp), "0x%04X", SRC_SAMPLE);
		report("src_ssctl0_memory_p37", false, got, exp);
	}
}

static void case_src_ssctl1_noise_p37()
{
	// Table 4.12 (p. 37): SSCTL 1 is internally generated noise, independent of the RAM contents. The output must
	// take many distinct values and not be constant 0.
	Rig r;
	ScspEngine* e = r.e;
	ram16Fill(e, WAVE_BASE, 0x40, 0);
	SlotSetup c;
	c.ssctl = 1;
	c.sdir = 1;
	c.oct = 0;
	c.fns = 0;
	c.ar = 0x1F;
	c.lpctl = 1;
	c.lea = 0x40;
	setupSlot(e, 0, c);
	keyOn(e, 0);

	std::vector<int> seen;
	bool allZero = true;
	for(int i = 0; i < SRC_NOISE_SAMPLES; i++)
	{
		e->advance(1);
		const int v = stackOut(e, 0);
		if(v != 0)
			allZero = false;
		bool found = false;
		for(int j = 0; j < static_cast<int>(seen.size()); j++)
		{
			if(seen[j] == v)
			{
				found = true;
				break;
			}
		}
		if(!found)
			seen.push_back(v);
	}

	char got[64], exp[64];
	std::snprintf(got, sizeof(got), "%d distinct, allZero %d", static_cast<int>(seen.size()), allZero ? 1 : 0);
	std::snprintf(exp, sizeof(exp), ">= %d distinct, allZero 0", SRC_NOISE_MIN_DISTINCT);
	report("src_ssctl1_noise_p37", static_cast<int>(seen.size()) >= SRC_NOISE_MIN_DISTINCT && !allZero, got, exp);
}

static void case_src_ssctl2_zero_p37()
{
	// Table 4.12 (p. 37): SSCTL 2 is internally generated data, all 0, regardless of the RAM contents.
	Rig r;
	ScspEngine* e = r.e;
	ram16Fill(e, WAVE_BASE, 0x40, SRC_SAMPLE);
	SlotSetup c;
	c.ssctl = 2;
	c.sdir = 1;
	c.oct = 0;
	c.fns = 0;
	c.ar = 0x1F;
	c.lpctl = 1;
	c.lea = 0x40;
	setupSlot(e, 0, c);
	keyOn(e, 0);

	bool ok = true;
	int firstBad = -1;
	int firstGot = 0;
	for(int i = 0; i < SRC_ZERO_SAMPLES; i++)
	{
		e->advance(1);
		if(stackOut(e, 0) != 0)
		{
			ok = false;
			if(firstBad < 0)
			{
				firstBad = i;
				firstGot = stackOut(e, 0);
			}
		}
	}
	char got[64], exp[64];
	if(ok)
	{
		std::snprintf(got, sizeof(got), "0");
		std::snprintf(exp, sizeof(exp), "0");
		report("src_ssctl2_zero_p37", true, got, exp);
	}
	else
	{
		std::snprintf(got, sizeof(got), "%d at sample %d", firstGot, firstBad);
		std::snprintf(exp, sizeof(exp), "0");
		report("src_ssctl2_zero_p37", false, got, exp);
	}
}

static void case_src_ssctl2_eg_runs_p37()
{
	// SSCTL 2 changes only the data source, not the envelope: with the same AR the attack must end at the same
	// sample whether the data is RAM (SSCTL 0) or internal zero (SSCTL 2).
	Rig r0;
	ScspEngine* e0 = r0.e;
	ram16Fill(e0, WAVE_BASE, 0x40, SRC_SAMPLE);
	SlotSetup c0;
	c0.ssctl = 0;
	c0.sdir = 0;
	c0.oct = 0;
	c0.fns = 0;
	c0.ar = 0x10;
	c0.d1r = 0;
	c0.dl = 0;
	c0.lpctl = 1;
	c0.lea = 0x40;
	setupSlot(e0, 0, c0);
	keyOn(e0, 0);

	Rig r2;
	ScspEngine* e2 = r2.e;
	ram16Fill(e2, WAVE_BASE, 0x40, SRC_SAMPLE);
	SlotSetup c2 = c0;
	c2.ssctl = 2;
	setupSlot(e2, 0, c2);
	keyOn(e2, 0);

	int end0 = -1;
	for(int i = 0; i < SRC_EG_CAP; i++)
	{
		e0->advance(1);
		if(phase(e0, 0) != PHASE_ATTACK)
		{
			end0 = i + 1;
			break;
		}
	}
	int end2 = -1;
	for(int i = 0; i < SRC_EG_CAP; i++)
	{
		e2->advance(1);
		if(phase(e2, 0) != PHASE_ATTACK)
		{
			end2 = i + 1;
			break;
		}
	}

	char got[64], exp[64];
	std::snprintf(got, sizeof(got), "%d vs %d", end0, end2);
	std::snprintf(exp, sizeof(exp), "equal, < %d", SRC_EG_CAP);
	report("src_ssctl2_eg_runs_p37", end0 >= 0 && end2 >= 0 && end0 == end2, got, exp);
}

static void case_src_sbctl_16bit_p36()
{
	// Table 4.11 (p. 36): SBCTL bit 0 inverts every bit but the sign, bit 1 inverts the sign bit. For 0x1234 the
	// four outputs are 0x1234, 0x6DCB, (int16)0x9234, (int16)0xEDCB; for 0xC000 they are (int16)0xC000,
	// (int16)0xBFFF, 0x4000, 0x3FFF.
	const int16_t samples[2] = { static_cast<int16_t>(0x1234), static_cast<int16_t>(0xC000) };
	const int16_t expected[2][4] = {
		{ 0x1234, 0x6DCB, static_cast<int16_t>(0x9234), static_cast<int16_t>(0xEDCB) },
		{ static_cast<int16_t>(0xC000), static_cast<int16_t>(0xBFFF), 0x4000, 0x3FFF }
	};

	bool ok = true;
	char got[64] = "";
	char exp[64] = "";
	for(int si = 0; si < 2; si++)
	{
		for(int sb = 0; sb < 4; sb++)
		{
			Rig r;
			ScspEngine* e = r.e;
			ram16Fill(e, WAVE_BASE, 0x40, samples[si]);
			SlotSetup c;
			c.sbctl = sb;
			c.sdir = 1;
			c.oct = 0;
			c.fns = 0;
			c.ar = 0x1F;
			c.lpctl = 1;
			c.lea = 0x40;
			setupSlot(e, 0, c);
			keyOn(e, 0);
			for(int i = 0; i < SRC_READ_SAMPLE; i++)
				e->advance(1);
			const int16_t want = expected[si][sb];
			const int16_t g = static_cast<int16_t>(stackOut(e, 0));
			if(g != want)
			{
				ok = false;
				if(got[0] == '\0')
				{
					std::snprintf(got, sizeof(got), "0x%04X for sample 0x%04X sbctl %d",
						static_cast<unsigned>(static_cast<uint16_t>(g)), static_cast<unsigned>(static_cast<uint16_t>(samples[si])), sb);
					std::snprintf(exp, sizeof(exp), "0x%04X", static_cast<unsigned>(static_cast<uint16_t>(want)));
				}
			}
		}
	}
	if(ok)
	{
		std::snprintf(got, sizeof(got), "all match");
		std::snprintf(exp, sizeof(exp), "all match");
	}
	report("src_sbctl_16bit_p36", ok, got, exp);
}

static void case_src_sbctl_8bit_p36()
{
	// Table 4.11 (p. 36), 8-bit data: SBCTL 0..3 give the bytes 0x12, 0x6D, 0x92, 0xED, i.e. the signed byte times
	// 256.
	const int8_t expected[4] = { 0x12, 0x6D, static_cast<int8_t>(0x92), static_cast<int8_t>(0xED) };

	bool ok = true;
	char got[64] = "";
	char exp[64] = "";
	for(int sb = 0; sb < 4; sb++)
	{
		Rig r;
		ScspEngine* e = r.e;
		for(int i = 0; i < 0x40; i++)
			e->ram[WAVE_BASE + i] = static_cast<uint8_t>(SRC_BYTE);
		SlotSetup c;
		c.pcm8b = 1;
		c.sbctl = sb;
		c.sdir = 1;
		c.oct = 0;
		c.fns = 0;
		c.ar = 0x1F;
		c.lpctl = 1;
		c.lea = 0x40;
		setupSlot(e, 0, c);
		keyOn(e, 0);
		for(int i = 0; i < SRC_READ_SAMPLE; i++)
			e->advance(1);
		const int want = static_cast<int>(expected[sb]) * 256;
		const int g = stackOut(e, 0);
		if(g != want)
		{
			ok = false;
			if(got[0] == '\0')
			{
				std::snprintf(got, sizeof(got), "%d for sbctl %d", g, sb);
				std::snprintf(exp, sizeof(exp), "%d", want);
			}
		}
	}
	if(ok)
	{
		std::snprintf(got, sizeof(got), "all match");
		std::snprintf(exp, sizeof(exp), "all match");
	}
	report("src_sbctl_8bit_p36", ok, got, exp);
}

static void case_src_pcm8b_p37()
{
	// Table 4.13 (p. 37): PCM8B 1 reads 8-bit two's complement, one byte a sample, times 256. Bytes 0x01, 0x7F,
	// 0x80, 0xFF, 0x00, 0x40 give 256, 32512, -32768, -256, 0, 16384.
	const uint8_t bytes[6] = { 0x01, 0x7F, 0x80, 0xFF, 0x00, 0x40 };
	const int expected[6] = { 256 * 1, 256 * 127, 256 * (-128), 256 * (-1), 256 * 0, 256 * 64 };

	Rig r;
	ScspEngine* e = r.e;
	for(int i = 0; i < 6; i++)
		e->ram[WAVE_BASE + i] = bytes[i];
	SlotSetup c;
	c.pcm8b = 1;
	c.sdir = 1;
	c.oct = 0;
	c.fns = 0;
	c.ar = 0x1F;
	c.lpctl = 1;
	c.lea = 6;
	setupSlot(e, 0, c);
	keyOn(e, 0);

	bool ok = true;
	char got[64] = "";
	char exp[64] = "";
	for(int i = 0; i < 6; i++)
	{
		e->advance(1);
		const int g = stackOut(e, 0);
		if(g != expected[i])
		{
			ok = false;
			if(got[0] == '\0')
			{
				std::snprintf(got, sizeof(got), "%d at sample %d", g, i);
				std::snprintf(exp, sizeof(exp), "%d", expected[i]);
			}
		}
	}
	if(ok)
	{
		std::snprintf(got, sizeof(got), "all match");
		std::snprintf(exp, sizeof(exp), "all match");
	}
	report("src_pcm8b_p37", ok, got, exp);
}

static void run_source()
{
	case_src_ssctl0_memory_p37();
	case_src_ssctl1_noise_p37();
	case_src_ssctl2_zero_p37();
	case_src_ssctl2_eg_runs_p37();
	case_src_sbctl_16bit_p36();
	case_src_sbctl_8bit_p36();
	case_src_pcm8b_p37();
}

} // namespace source_cases

// ===== TL and the mixer: DISDL/DIPAN, EFSDL/EFPAN (p. 72, p. 80-88) =====
namespace level_cases {

// The SCSP's total level and the mixer's send levels and pans (ST-077-R2 p. 72, p. 80-88).

// Table 4.18 (p. 72): the amplitude each TL bit scales by alone, in SCSP_ENV_LEN units.
static constexpr double TL_BIT_RATIO[8] = {
	0.95760, 0.91700, 0.84090, 0.70711,
	0.5, 0.25, 0.0625, 0.00391
};
// The envelope's 10-bit resolution: the ratio's absolute tolerance is 1.5 / 1023 (the table's step).
static constexpr double TL_RATIO_ABS_TOL = 1.5 / 1023.0;
// TL FFH is -95.7 dB (p. 72): the envelope at or below 1 (the 10-bit scale's floor).
static constexpr int TL_FF_MAX_ENV = 1;
// Table 4.27 (p. 86): DISDL 7 is 0 dB, each step down 6 dB more, 1 is -36 dB, 0 sends nothing.
static constexpr int DISDL_DB_PER_STEP = 6;
static constexpr int DISDL_MAX = 7;
// Tables 4.28 and 4.30 (p. 85-87): DIPAN 00H and 10H are the centre; 01H..0EH attenuate the LEFT 3 dB a step,
// 0FH silences it; 11H..1EH attenuate the RIGHT 3 dB a step, 1FH silences it.
static constexpr int DIPAN_DB_PER_STEP = 3;
static constexpr int DIPAN_COUNT = 0x20;
// The level measurement's tolerance, in dB.
static constexpr double DB_TOL = 0.05;
// The test's own choice: the sample value for the level tests, 0x4000 (half scale).
static constexpr int LVL_SAMPLE = 0x4000;
// The test's own choice: the sample count for the slot tests.
static constexpr int LVL_SAMPLES = 64;
// The test's own choice: the samples to advance before reading the level.
static constexpr int LVL_ADVANCE = 4;
// The test's own choice: the advance for the CDDA tests (the input waits 16 before it reads).
static constexpr int CDDA_ADVANCE = 40;
// The CDDA sector: 588 stereo frames, little-endian 16-bit.
static constexpr int CDDA_FRAMES = 588;
static constexpr int CDDA_SECTOR_SIZE = 2352;
// The test's own choice: the CDDA left channel value.
static constexpr int CDDA_LEFT = 0x4000;
static constexpr int CDDA_RIGHT = 0;

// The level of a float sample in dB relative to a reference, or -infinity (as -9999) if either is 0.
static double dbLevel(float v, float ref)
{
	if(ref == 0.0f || v == 0.0f)
		return -9999.0;
	return 20.0 * std::log10(std::fabs(v) / std::fabs(ref));
}

// Case 1: lvl_tl_bits_p72.
// Table 4.18 (p. 72): each TL bit alone scales the amplitude by the table's value. The slot's EG is held at its
// loudest (AR 00H never ends the attack, EGHOLD outputs 000H), so envOf is the EG (SCSP_ENV_LEN) times the TL
// factor. The ratio env(TL = 1 << b) / env(TL = 0) is the bit's factor; the 10-bit envelope quantizes each value
// to a step of 1/1023, so the ratio's absolute error is bounded by 1.5/1023.
static void case_tl_bits_p72()
{
	Rig r;
	ScspEngine* e = r.e;

	// The reference: TL 0, the EG at its loudest.
	SlotSetup c;
	c.ar = 0;
	c.eghold = 1;
	c.sdir = 0;
	c.lpctl = 1;
	c.lea = 0x40;
	c.tl = 0;
	setupSlot(e, 0, c);
	ram16Fill(e, WAVE_BASE, LVL_SAMPLES, LVL_SAMPLE);
	keyOn(e, 0);
	for(int i = 0; i < LVL_ADVANCE; i++)
		e->advance(1);
	const int env0 = envOf(e, 0);
	keyOffAll(e);

	// Each bit alone.
	bool ok = true;
	int badBit = -1;
	double badGot = 0.0;
	double badExp = 0.0;
	for(int b = 0; b < 8; b++)
	{
		SlotSetup c2 = c;
		c2.tl = 1 << b;
		setupSlot(e, 0, c2);
		keyOn(e, 0);
		for(int i = 0; i < LVL_ADVANCE; i++)
			e->advance(1);
		const int envB = envOf(e, 0);
		keyOffAll(e);

		if(env0 == 0)
		{
			ok = false;
			badBit = b;
			break;
		}
		const double ratio = static_cast<double>(envB) / static_cast<double>(env0);
		if(!near(ratio, TL_BIT_RATIO[b], 0.0, TL_RATIO_ABS_TOL))
		{
			ok = false;
			badBit = b;
			badGot = ratio;
			badExp = TL_BIT_RATIO[b];
			break;
		}
	}

	if(ok)
		report("lvl_tl_bits_p72", true, "", "");
	else
	{
		char g[64], x[64];
		std::snprintf(g, sizeof(g), "bit %d: ratio %.6f", badBit, badGot);
		std::snprintf(x, sizeof(x), "bit %d: ratio %.6f", badBit, badExp);
		report("lvl_tl_bits_p72", false, g, x);
	}
}

// Case 2: lvl_tl_ff_p72.
// TL FFH is -95.7 dB (p. 72): the envelope at or below 1 (the 10-bit scale's floor, 0.001 of SCSP_ENV_LEN).
static void case_tl_ff_p72()
{
	Rig r;
	ScspEngine* e = r.e;

	SlotSetup c;
	c.ar = 0;
	c.eghold = 1;
	c.sdir = 0;
	c.lpctl = 1;
	c.lea = 0x40;
	c.tl = 0xFF;
	setupSlot(e, 0, c);
	ram16Fill(e, WAVE_BASE, LVL_SAMPLES, LVL_SAMPLE);
	keyOn(e, 0);
	for(int i = 0; i < LVL_ADVANCE; i++)
		e->advance(1);
	const int env = envOf(e, 0);
	keyOffAll(e);

	reportValue("lvl_tl_ff_p72", env <= TL_FF_MAX_ENV, static_cast<double>(env), static_cast<double>(TL_FF_MAX_ENV));
}

// Case 3: lvl_disdl_p86.
// Table 4.27 (p. 86): DISDL 7 is 0 dB, each step down 6 dB more, 1 is -36 dB, 0 sends nothing. The slot's direct
// output (SDIR 1) goes to the DAC; the level in dB is 20*log10(l / l at DISDL 7), expected -6 * (7 - DISDL).
static void case_disdl_p86()
{
	Rig r;
	ScspEngine* e = r.e;

	// Reference: DISDL 7, the loudest direct output.
	SlotSetup c;
	c.sdir = 1;
	c.dipan = 0;
	c.efsdl = 0;
	c.disdl = DISDL_MAX;
	c.lpctl = 1;
	c.lea = 0x40;
	setupSlot(e, 0, c);
	ram16Fill(e, WAVE_BASE, LVL_SAMPLES, LVL_SAMPLE);
	keyOn(e, 0);
	for(int i = 0; i < LVL_ADVANCE; i++)
		e->advance(1);
	float l7, r7;
	dacSample(e, l7, r7);
	keyOffAll(e);

	// Each DISDL 1..7 and 0.
	bool ok = true;
	int badDisdl = -1;
	float badL = 0.0f, badR = 0.0f;
	double badExpL = 0.0, badExpR = 0.0;
	for(int d = 0; d <= DISDL_MAX; d++)
	{
		SlotSetup c2 = c;
		c2.disdl = d;
		setupSlot(e, 0, c2);
		keyOn(e, 0);
		for(int i = 0; i < LVL_ADVANCE; i++)
			e->advance(1);
		float l, rr;
		dacSample(e, l, rr);
		keyOffAll(e);

		if(d == 0)
		{
			if(l != 0.0f || rr != 0.0f)
			{
				ok = false;
				badDisdl = 0;
				badL = l;
				badR = rr;
				badExpL = 0.0;
				badExpR = 0.0;
				break;
			}
		}
		else
		{
			const double expDb = -static_cast<double>(DISDL_DB_PER_STEP) * static_cast<double>(DISDL_MAX - d);
			const double gotL = dbLevel(l, l7);
			const double gotR = dbLevel(rr, r7);
			if(std::fabs(gotL - expDb) > DB_TOL || std::fabs(gotR - expDb) > DB_TOL)
			{
				ok = false;
				badDisdl = d;
				badL = l;
				badR = rr;
				badExpL = expDb;
				badExpR = expDb;
				break;
			}
		}
	}

	if(ok)
		report("lvl_disdl_p86", true, "", "");
	else
	{
		char g[128], x[128];
		std::snprintf(g, sizeof(g), "DISDL %d: l %.4f r %.4f", badDisdl, badL, badR);
		std::snprintf(x, sizeof(x), "DISDL %d: l %.2f dB r %.2f dB", badDisdl, badExpL, badExpR);
		report("lvl_disdl_p86", false, g, x);
	}
}

// Case 4: lvl_dipan_p86.
// Tables 4.28 and 4.30 (p. 85-87): DIPAN 00H and 10H are the centre; 01H..0EH attenuate the LEFT 3 dB a step,
// 0FH silences it; 11H..1EH attenuate the RIGHT 3 dB a step, 1FH silences it; the other channel stays at 0 dB.
static void case_dipan_p86()
{
	Rig r;
	ScspEngine* e = r.e;

	// Reference: DIPAN 0, the centre.
	SlotSetup c;
	c.sdir = 1;
	c.disdl = DISDL_MAX;
	c.efsdl = 0;
	c.dipan = 0;
	c.lpctl = 1;
	c.lea = 0x40;
	setupSlot(e, 0, c);
	ram16Fill(e, WAVE_BASE, LVL_SAMPLES, LVL_SAMPLE);
	keyOn(e, 0);
	for(int i = 0; i < LVL_ADVANCE; i++)
		e->advance(1);
	float l0, r0;
	dacSample(e, l0, r0);
	keyOffAll(e);

	// Each DIPAN 0..1F.
	bool ok = true;
	int badDipan = -1;
	float badL = 0.0f, badR = 0.0f;
	double badExpL = 0.0, badExpR = 0.0;
	for(int p = 0; p < DIPAN_COUNT; p++)
	{
		SlotSetup c2 = c;
		c2.dipan = p;
		setupSlot(e, 0, c2);
		keyOn(e, 0);
		for(int i = 0; i < LVL_ADVANCE; i++)
			e->advance(1);
		float l, rr;
		dacSample(e, l, rr);
		keyOffAll(e);

		// The attenuated side: 01H..0EH left, 11H..1EH right; 0FH and 1FH silence it.
		const int attSide = p & 0xF;
		const bool leftAtt = (p & 0x10) == 0;
		const double expAtt = (attSide == 0xF) ? -9999.0 : -static_cast<double>(DIPAN_DB_PER_STEP) * static_cast<double>(attSide);
		const double expOther = 0.0;

		const double gotL = dbLevel(l, l0);
		const double gotR = dbLevel(rr, r0);

		bool okL, okR;
		if(leftAtt)
		{
			okL = (attSide == 0xF) ? (l == 0.0f) : (std::fabs(gotL - expAtt) <= DB_TOL);
			okR = std::fabs(gotR - expOther) <= DB_TOL;
		}
		else
		{
			okL = std::fabs(gotL - expOther) <= DB_TOL;
			okR = (attSide == 0xF) ? (rr == 0.0f) : (std::fabs(gotR - expAtt) <= DB_TOL);
		}

		if(!okL || !okR)
		{
			ok = false;
			badDipan = p;
			badL = l;
			badR = rr;
			badExpL = leftAtt ? expAtt : expOther;
			badExpR = leftAtt ? expOther : expAtt;
			break;
		}
	}

	if(ok)
		report("lvl_dipan_p86", true, "", "");
	else
	{
		char g[128], x[128];
		std::snprintf(g, sizeof(g), "DIPAN %02X: l %.4f r %.4f", badDipan, badL, badR);
		std::snprintf(x, sizeof(x), "DIPAN %02X: l %.2f dB r %.2f dB", badDipan, badExpL, badExpR);
		report("lvl_dipan_p86", false, g, x);
	}
}

// Case 5: lvl_efsdl_p87.
// Tables 4.29 to 4.31 (p. 87-88): EFSDL sets the level of the external inputs; EXTS0 uses slot 16's EFSDL/EFPAN.
// The external input is the CD audio: one sector of 588 stereo frames, left 0x4000, right 0. The level in dB is
// 20*log10(l / l at EFSDL 7), expected -6 * (7 - EFSDL).
static void case_efsdl_p87()
{
	Rig r;
	ScspEngine* e = r.e;

	// Build the CDDA sector: 588 stereo frames, little-endian 16-bit, left 0x4000, right 0.
	std::vector<uint8_t> sector(CDDA_SECTOR_SIZE, 0);
	for(int f = 0; f < CDDA_FRAMES; f++)
	{
		const int off = f * 4;
		sector[off]     = static_cast<uint8_t>(CDDA_LEFT & 0xFF);
		sector[off + 1] = static_cast<uint8_t>((CDDA_LEFT >> 8) & 0xFF);
		sector[off + 2] = static_cast<uint8_t>(CDDA_RIGHT & 0xFF);
		sector[off + 3] = static_cast<uint8_t>((CDDA_RIGHT >> 8) & 0xFF);
	}

	// All slots' DISDL 0 (no direct output), slot 16's $16 word with EFSDL, slot 17's 0.
	for(int s = 0; s < 32; s++)
		slotWord(e, s, 0x16, 0);

	// Reference: EFSDL 7.
	slotWord(e, 16, 0x16, static_cast<uint16_t>((DISDL_MAX << 5)));
	e->receiveCdda(sector.data());
	e->receiveCdda(sector.data());
	for(int i = 0; i < CDDA_ADVANCE; i++)
		e->advance(1);
	float l7, r7;
	dacSample(e, l7, r7);

	// Each EFSDL 1..7 and 0.
	bool ok = true;
	int badEfsdl = -1;
	float badL = 0.0f, badR = 0.0f;
	double badExp = 0.0;
	for(int d = 0; d <= DISDL_MAX; d++)
	{
		for(int s = 0; s < 32; s++)
			slotWord(e, s, 0x16, 0);
		slotWord(e, 16, 0x16, static_cast<uint16_t>((d << 5)));
		e->receiveCdda(sector.data());
		e->receiveCdda(sector.data());
		for(int i = 0; i < CDDA_ADVANCE; i++)
			e->advance(1);
		float l, rr;
		dacSample(e, l, rr);

		if(d == 0)
		{
			if(l != 0.0f || rr != 0.0f)
			{
				ok = false;
				badEfsdl = 0;
				badL = l;
				badR = rr;
				badExp = 0.0;
				break;
			}
		}
		else
		{
			const double expDb = -static_cast<double>(DISDL_DB_PER_STEP) * static_cast<double>(DISDL_MAX - d);
			const double gotL = dbLevel(l, l7);
			if(std::fabs(gotL - expDb) > DB_TOL)
			{
				ok = false;
				badEfsdl = d;
				badL = l;
				badR = rr;
				badExp = expDb;
				break;
			}
		}
	}

	if(ok)
		report("lvl_efsdl_p87", true, "", "");
	else
	{
		char g[128], x[128];
		std::snprintf(g, sizeof(g), "EFSDL %d: l %.4f r %.4f", badEfsdl, badL, badR);
		std::snprintf(x, sizeof(x), "EFSDL %d: l %.2f dB", badEfsdl, badExp);
		report("lvl_efsdl_p87", false, g, x);
	}
}

// Case 6: lvl_efpan_p87.
// Tables 4.29 to 4.31 (p. 87-88): EFPAN sets the place of the external inputs, the same steps as DIPAN. EXTS0
// uses slot 16's EFPAN. At EFSDL 7, each EFPAN 0..1F: the attenuated side -3 * (EFPAN & 0xF) dB within 0.05 dB
// (0 exactly for 0FH and 1FH), the other within 0.05 dB of 0 dB.
static void case_efpan_p87()
{
	Rig r;
	ScspEngine* e = r.e;

	// Build the CDDA sector.
	std::vector<uint8_t> sector(CDDA_SECTOR_SIZE, 0);
	for(int f = 0; f < CDDA_FRAMES; f++)
	{
		const int off = f * 4;
		sector[off]     = static_cast<uint8_t>(CDDA_LEFT & 0xFF);
		sector[off + 1] = static_cast<uint8_t>((CDDA_LEFT >> 8) & 0xFF);
		sector[off + 2] = static_cast<uint8_t>(CDDA_RIGHT & 0xFF);
		sector[off + 3] = static_cast<uint8_t>((CDDA_RIGHT >> 8) & 0xFF);
	}

	// All slots' DISDL 0, slot 16's $16 word with EFSDL 7 and EFPAN, slot 17's 0.
	for(int s = 0; s < 32; s++)
		slotWord(e, s, 0x16, 0);

	// Reference: EFPAN 0.
	slotWord(e, 16, 0x16, static_cast<uint16_t>((DISDL_MAX << 5)));
	e->receiveCdda(sector.data());
	e->receiveCdda(sector.data());
	for(int i = 0; i < CDDA_ADVANCE; i++)
		e->advance(1);
	float l0, r0;
	dacSample(e, l0, r0);

	// Each EFPAN 0..1F.
	bool ok = true;
	int badEfpan = -1;
	float badL = 0.0f, badR = 0.0f;
	double badExpL = 0.0, badExpR = 0.0;
	for(int p = 0; p < DIPAN_COUNT; p++)
	{
		for(int s = 0; s < 32; s++)
			slotWord(e, s, 0x16, 0);
		slotWord(e, 16, 0x16, static_cast<uint16_t>((DISDL_MAX << 5) | p));
		e->receiveCdda(sector.data());
		e->receiveCdda(sector.data());
		for(int i = 0; i < CDDA_ADVANCE; i++)
			e->advance(1);
		float l, rr;
		dacSample(e, l, rr);

		const int attSide = p & 0xF;
		const bool leftAtt = (p & 0x10) == 0;
		const double expAtt = (attSide == 0xF) ? -9999.0 : -static_cast<double>(DIPAN_DB_PER_STEP) * static_cast<double>(attSide);
		const double expOther = 0.0;

		const double gotL = dbLevel(l, l0);
		const double gotR = dbLevel(rr, r0);

		bool okL, okR;
		if(leftAtt)
		{
			okL = (attSide == 0xF) ? (l == 0.0f) : (std::fabs(gotL - expAtt) <= DB_TOL);
			okR = std::fabs(gotR - expOther) <= DB_TOL;
		}
		else
		{
			okL = std::fabs(gotL - expOther) <= DB_TOL;
			okR = (attSide == 0xF) ? (rr == 0.0f) : (std::fabs(gotR - expAtt) <= DB_TOL);
		}

		if(!okL || !okR)
		{
			ok = false;
			badEfpan = p;
			badL = l;
			badR = rr;
			badExpL = leftAtt ? expAtt : expOther;
			badExpR = leftAtt ? expOther : expAtt;
			break;
		}
	}

	if(ok)
		report("lvl_efpan_p87", true, "", "");
	else
	{
		char g[128], x[128];
		std::snprintf(g, sizeof(g), "EFPAN %02X: l %.4f r %.4f", badEfpan, badL, badR);
		std::snprintf(x, sizeof(x), "EFPAN %02X: l %.2f dB r %.2f dB", badEfpan, badExpL, badExpR);
		report("lvl_efpan_p87", false, g, x);
	}
}

static void run_level()
{
	case_tl_bits_p72();
	case_tl_ff_p72();
	case_disdl_p86();
	case_dipan_p86();
	case_efsdl_p87();
	case_efpan_p87();
}

} // namespace level_cases

// ===== the interpolator: "primary interpolation" (p. 11, #54) =====
namespace interp_cases {

// A slot's output is the line between the two samples around its phase, weighted by the phase's fraction (ST-077-R2
// p. 11, "44.1KHz fixed, primary interpolation"; p. 56, OP4). Each case plays a known sample at a known rate with
// SDIR 1 (the output is the data with no level, p. 72) and checks every output against the manual's linear rule,
// computed here in floating point from the sample's own values: within one LSB, since the interpolator's rounding
// is not published. The floor rule (the sample at the phase's integer part, the native before #54) is the control:
// the same outputs checked against it must miss by more than that, or the case could not tell the two apart.

// The sample's length in samples, and LEA (the test's own choice: 64, the harness's default loop).
static constexpr int IP_LEN = 0x40;
// The sample: an integer formula with uneven steps between neighbours, so the line between two samples is never one
// of them (the test's own choice: 7919 is prime, so k * 7919 mod 20001 walks without a short period).
static constexpr int IP_MUL = 7919;
static constexpr int IP_MOD = 20001;
static constexpr int IP_BIAS = 10000;
// The 8-bit sample: the 16-bit one's high byte.
static constexpr int IP_8BIT_SHIFT = 8;
// The rates (p. 73: 2^OCT x (1024 + FNS) / 1024): OCT -1 (FH) with FNS 512 is 0.75, with FNS 256 0.625: cheviman/saturn-fullset#106's
// two plays (sdk/tests/sound_analysis.py's STEP16 and STEP8). Their fractions are multiples of 1/4 and 1/8, which
// the phase counter's 10-bit fraction holds exactly.
static constexpr int IP_OCT_DOWN = 0xF;
static constexpr int IP_FNS_075 = 512;
static constexpr int IP_FNS_0625 = 256;
static constexpr int IP_FNS_ONE = 1024;
// The outputs a case checks: several laps of the loop at either rate (the test's own choice).
static constexpr int IP_OUTPUTS = 400;
// The phase counter's fraction (scsp.h's SCSP_FREQ_LB): the reverse and alternating cases read the slot's phase.
static constexpr double IP_PHASE_ONE = static_cast<double>(1 << SCSP_FREQ_LB);
// The linear rule's tolerance: one LSB, for the interpolator's unpublished rounding.
static constexpr double IP_TOL_LSB = 1.0;

// The 16-bit sample, with the loop's seam as the manual asks the program to leave it: "set the data corresponding to
// SA+LSA and SA+LEA to the same value" (p. 38), so the value at LEA (index IP_LEN) is a copy of LSA's (index 0).
static std::vector<int> sample16()
{
	std::vector<int> v(IP_LEN + 1);
	for(int k = 0; k < IP_LEN; k++)
		v[k] = (k * IP_MUL) % IP_MOD - IP_BIAS;
	v[IP_LEN] = v[0];
	return v;
}

// The two rules at a position in samples: the line (linear) and the sample at the integer part (floor).
static double linearAt(const std::vector<int>& data, double pos)
{
	const int i = static_cast<int>(std::floor(pos));
	const double f = pos - i;
	// At a whole position the next sample weighs nothing (and at LEA there is none in the table).
	if(f == 0.0)
		return data[i];
	return data[i] + (data[i + 1] - data[i]) * f;
}

static double floorAt(const std::vector<int>& data, double pos)
{
	return data[static_cast<int>(std::floor(pos))];
}

// What a case measured: the largest distance from each rule over its outputs, and where the linear rule missed most.
struct Fit {
	double linear = 0.0, floor = 0.0;
	int worst = -1, worstGot = 0;
	double worstExpected = 0.0;
};

static void add(Fit& fit, int n, int got, double lin, double flo)
{
	const double dl = std::fabs(got - lin);
	if(dl > fit.linear)
	{
		fit.linear = dl;
		fit.worst = n;
		fit.worstGot = got;
		fit.worstExpected = lin;
	}
	fit.floor = std::max(fit.floor, std::fabs(got - flo));
}

// The case passes when its outputs are the linear rule's within IP_TOL_LSB, and its control when the floor rule
// misses them by more.
static void reportFit(const char* name, const Fit& fit)
{
	char g[96], x[96];
	std::snprintf(g, sizeof(g), "%d at output %d (largest miss %.3g LSB)", fit.worstGot, fit.worst, fit.linear);
	std::snprintf(x, sizeof(x), "%.3f (the line, within %.0f LSB)", fit.worstExpected, IP_TOL_LSB);
	report(name, fit.linear <= IP_TOL_LSB, g, x);
	char cname[96], cg[64], cx[64];
	std::snprintf(cname, sizeof(cname), "%s_floor_control", name);
	std::snprintf(cg, sizeof(cg), "floor rule misses by %.3g LSB", fit.floor);
	std::snprintf(cx, sizeof(cx), "more than %.0f LSB", IP_TOL_LSB);
	report(cname, fit.floor > IP_TOL_LSB, cg, cx);
}

// A normal loop over the whole sample at OCT -1 and `fns`: output n is at phase n x step, folded into the loop
// (p. 38: LSA 0, LEA IP_LEN, a lap of IP_LEN samples). `pcm8b` plays the 8-bit sample (each 16-bit value's high
// byte), whose outputs are at 16-bit scale like the 16-bit ones.
static void forwardCase(const char* name, int pcm8b, int fns)
{
	Rig r;
	ScspEngine* e = r.e;
	std::vector<int> data = sample16();
	if(pcm8b)
	{
		// The byte (an arithmetic shift keeps the sign), and the value the slot plays from it: the byte times 256.
		for(int k = 0; k <= IP_LEN; k++)
		{
			const int byte = data[k] >> IP_8BIT_SHIFT;
			e->ram[WAVE_BASE + k] = static_cast<uint8_t>(byte & 0xFF);
			data[k] = byte * (1 << IP_8BIT_SHIFT);
		}
	}
	else
		ram16(e, WAVE_BASE, data);
	SlotSetup c;
	c.pcm8b = pcm8b;
	c.sdir = 1;
	c.oct = IP_OCT_DOWN;
	c.fns = fns;
	c.lpctl = 1;
	c.lsa = 0;
	c.lea = IP_LEN;
	setupSlot(e, 0, c);
	keyOn(e, 0);

	// p. 73: 2^OCT x (1024 + FNS) / 1024, with OCT -1.
	const double step = 0.5 * (IP_FNS_ONE + fns) / IP_FNS_ONE;
	Fit fit;
	for(int n = 0; n < IP_OUTPUTS; n++)
	{
		e->advance(1);
		const double pos = std::fmod(n * step, static_cast<double>(IP_LEN));
		add(fit, n, stackOut(e, 0), linearAt(data, pos), floorAt(data, pos));
	}
	reportFit(name, fit);
}

// The reverse and alternating loops (p. 38, Figure 4.10): which way the phase walks and where it turns is the loop
// logic's (_limitPhase), not the interpolator's, so these cases take the phase from the slot before each output and
// check the line between the two samples around it, whichever way it is walked.
static void loopCase(const char* name, int lpctl)
{
	Rig r;
	ScspEngine* e = r.e;
	const std::vector<int> data = sample16();
	ram16(e, WAVE_BASE, data);
	SlotSetup c;
	c.sdir = 1;
	c.oct = IP_OCT_DOWN;
	c.fns = IP_FNS_075;
	c.lpctl = lpctl;
	c.lsa = 0;
	c.lea = IP_LEN;
	setupSlot(e, 0, c);
	keyOn(e, 0);

	Fit fit;
	for(int n = 0; n < IP_OUTPUTS; n++)
	{
		const double pos = static_cast<uint32_t>(e->slots[0].fcnt) / IP_PHASE_ONE;
		e->advance(1);
		add(fit, n, stackOut(e, 0), linearAt(data, pos), floorAt(data, pos));
	}
	reportFit(name, fit);
}

static void run_interp()
{
	forwardCase("interp_16bit_075_p11", 0, IP_FNS_075);
	forwardCase("interp_8bit_0625_p11", 1, IP_FNS_0625);
	loopCase("interp_reverse_p38", 2);
	loopCase("interp_alternating_p38", 3);
}

} // namespace interp_cases

int main()
{
	eg_cases::run_eg();
	lfo_cases::run_lfo();
	fm_cases::run_fm();
	source_cases::run_source();
	level_cases::run_level();
	interp_cases::run_interp();
	return finish();
}
