/**
 *    Name:         scsp_harness.h
 *    Description:  What the SCSP's tests share (#100): a bus with its engine, register writes as the CPUs make them,
 *                  sound RAM fills, a slot set up and keyed, and the PASS/FAIL report.
 *    Version:      0.1.0
 *    Created:      28-11-2026
 *    Modified:     28-11-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "scsp/scsp.h"
#include "system_bus/system_bus.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace scsp_test {

using namespace saturn;

// A slot's registers are 20H bytes apart (ST-077-R2 p. 27, Table 4.3).
static constexpr int SLOT_STRIDE = 0x20;
// Where the tests put their samples in sound RAM.
static constexpr int WAVE_BASE = 0x10000;

inline int failures = 0;

// One line per case: "PASS name" or "FAIL name: got against expected".
inline void report(const char* name, bool ok, const char* got, const char* expected)
{
	if(ok)
		std::printf("PASS %s\n", name);
	else
	{
		std::printf("FAIL %s: %s against %s\n", name, got, expected);
		failures++;
	}
}

// The same, with numbers.
inline void reportValue(const char* name, bool ok, double got, double expected)
{
	char g[64], x[64];
	std::snprintf(g, sizeof(g), "%.6g", got);
	std::snprintf(x, sizeof(x), "%.6g", expected);
	report(name, ok, g, x);
}

// Whether got is within tol (a fraction of expected) or abs of expected.
inline bool near(double got, double expected, double tol, double abs = 0.0)
{
	const double d = std::fabs(got - expected);
	return d <= std::fabs(expected) * tol || d <= abs;
}

// A word written to the SCSP's registers as the engine sees it (big-endian), for the slot registers ($000-$3FF).
inline void word(ScspEngine* e, int off, uint16_t v)
{
	e->reg[off]     = static_cast<uint8_t>(v >> 8);
	e->reg[off + 1] = static_cast<uint8_t>(v & 0xFF);
	e->notifyWrite(off, 2);
}

// A slot register: `reg` is the offset within the slot (00H-16H).
inline void slotWord(ScspEngine* e, int slot, int reg, uint16_t v)
{
	word(e, slot * SLOT_STRIDE + reg, v);
}

// 16-bit samples, big-endian, at byte address `addr` of sound RAM.
inline void ram16(ScspEngine* e, int addr, const std::vector<int>& samples)
{
	for(size_t i = 0; i < samples.size(); i++)
	{
		e->ram[addr + i * 2]     = static_cast<uint8_t>((samples[i] >> 8) & 0xFF);
		e->ram[addr + i * 2 + 1] = static_cast<uint8_t>(samples[i] & 0xFF);
	}
}

// `count` copies of one 16-bit sample at `addr`.
inline void ram16Fill(ScspEngine* e, int addr, int count, int value)
{
	ram16(e, addr, std::vector<int>(static_cast<size_t>(count), value));
}

// A slot's registers (ST-077-R2 p. 25-26, Tables 4.1 and 4.2), all in one place. The fields are the registers'
// own values; KYONB is left 0 (keyOn sets it).
struct SlotSetup {
	int sa = WAVE_BASE;       // byte address
	int lsa = 0, lea = 0x40;  // in samples from SA
	int lpctl = 1;            // 0 none, 1 normal, 2 reverse, 3 alternating
	int pcm8b = 0, sbctl = 0, ssctl = 0;
	int ar = 0x1F, d1r = 0, d2r = 0, rr = 0x1F, dl = 0, krs = 0xF;
	int eghold = 0, lpslnk = 0;
	int mdl = 0, mdxsl = 0, mdysl = 0;
	int stwinh = 0, sdir = 0, tl = 0;
	int oct = 0, fns = 0;
	int lfore = 0, lfof = 0, plfows = 0, plfos = 0, alfows = 0, alfos = 0;
	int isel = 0, imxl = 0;
	int disdl = 7, dipan = 0, efsdl = 0, efpan = 0;
};

// Writes a slot's twelve words from a SlotSetup.
inline void setupSlot(ScspEngine* e, int slot, const SlotSetup& c)
{
	slotWord(e, slot, 0x00, static_cast<uint16_t>((c.sbctl << 9) | (c.ssctl << 7) | (c.lpctl << 5) | (c.pcm8b << 4) |
		((c.sa >> 16) & 0xF)));
	slotWord(e, slot, 0x02, static_cast<uint16_t>(c.sa & 0xFFFF));
	slotWord(e, slot, 0x04, static_cast<uint16_t>(c.lsa));
	slotWord(e, slot, 0x06, static_cast<uint16_t>(c.lea));
	slotWord(e, slot, 0x08, static_cast<uint16_t>((c.d2r << 11) | (c.d1r << 6) | (c.eghold << 5) | c.ar));
	slotWord(e, slot, 0x0A, static_cast<uint16_t>((c.lpslnk << 14) | (c.krs << 10) | (c.dl << 5) | c.rr));
	slotWord(e, slot, 0x0C, static_cast<uint16_t>((c.stwinh << 9) | (c.sdir << 8) | c.tl));
	slotWord(e, slot, 0x0E, static_cast<uint16_t>((c.mdl << 12) | (c.mdxsl << 6) | c.mdysl));
	slotWord(e, slot, 0x10, static_cast<uint16_t>(((c.oct & 0xF) << 11) | (c.fns & 0x3FF)));
	slotWord(e, slot, 0x12, static_cast<uint16_t>((c.lfore << 15) | (c.lfof << 10) | (c.plfows << 8) | (c.plfos << 5) |
		(c.alfows << 3) | c.alfos));
	slotWord(e, slot, 0x14, static_cast<uint16_t>((c.isel << 3) | c.imxl));
	slotWord(e, slot, 0x16, static_cast<uint16_t>((c.disdl << 13) | (c.dipan << 8) | (c.efsdl << 5) | c.efpan));
}

// Sets KYONB on the slots in `mask` (bit n = slot n) and clears it on the rest, then KYONEX: the slots in the mask
// key on and the others off, at once (p. 35).
inline void keyMask(ScspEngine* e, uint32_t mask)
{
	for(int s = 0; s < 32; s++)
	{
		const int off = s * SLOT_STRIDE;
		const int w = ((e->reg[off] << 8) | e->reg[off + 1]) & ~0x1800;
		word(e, off, static_cast<uint16_t>(w | ((mask >> s) & 1 ? 0x0800 : 0)));
	}
	const int w0 = ((e->reg[0] << 8) | e->reg[1]);
	word(e, 0x00, static_cast<uint16_t>(w0 | 0x1000));
}

// Keys one slot on (and every other off).
inline void keyOn(ScspEngine* e, int slot)
{
	keyMask(e, 1u << slot);
}

// Keys every slot off.
inline void keyOffAll(ScspEngine* e)
{
	keyMask(e, 0);
}

// The EG phase of a slot as $408 shows it (PHASE_ATTACK..PHASE_RELEASE) and its 10-bit attenuation.
inline int phase(ScspEngine* e, int slot)
{
	return e->slots[slot].ecurp;
}

inline int attenuation(ScspEngine* e, int slot)
{
	return e->slots[slot].att;
}

// The slot's output this sample, as it went into the sound stack (SOUS): after EG, TL and ALFO, before the mixer.
inline int stackOut(ScspEngine* e, int slot)
{
	return e->soundStack[32 + slot];
}

// The slot's envelope multiplier this sample (0 to SCSP_ENV_LEN), EG x TL x ALFO.
inline int envOf(ScspEngine* e, int slot)
{
	return e->slots[slot].env;
}

// One stereo sample of the DAC's output (-1 to 1): the engine's ring is drained so the last sample is this one.
inline void dacSample(ScspEngine* e, float& left, float& right)
{
	static float l[ScspEngine::CAP], r[ScspEngine::CAP];
	const int n = e->samplesAvailable();
	e->readAudio(l, r, n);
	left = n > 0 ? l[n - 1] : 0.0f;
	right = n > 0 ? r[n - 1] : 0.0f;
}

// A bus with its SCSP engine; the master volume at 0 dB (MVOL FH, p. 88) and the effect bus quiet.
struct Rig {
	std::unique_ptr<SystemBus> bus;
	ScspEngine* e;
	Rig() : bus(std::make_unique<SystemBus>()), e(bus->scspEngine)
	{
		e->reg[0x400] = 0x00;
		e->reg[0x401] = 0x0F;
	}
};

// Ends a test program: the count of failures, and the exit code ctest reads.
inline int finish()
{
	std::printf("%d failed\n", failures);
	return failures ? 1 : 0;
}

} // namespace scsp_test
