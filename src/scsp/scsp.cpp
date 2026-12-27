/**
 *    Name:         scsp.cpp
 *    Description:  Ported from htmlsaturn (comments kept).
 *    Version:      0.4.4
 *    Created:      17-11-2026
 *    Modified:     22-12-2026 (#328: the DSP's writes in its ring, and its program and ring set, told to the bus's RingWatch),
 *                  21-12-2026 (#256: the samples not drained go over to the next engine)
 *    Author:       Sebastian Toyos
 */
#include "sh2/sh2.h"
#include "cart/cart.h"
#include "cd/cd.h"
#include "m68k/m68k.h"
#include "m68k_core/m68k_core.h"
#include "scheduler/scheduler.h"
#include "scsp/ring_watch.h"
#include "scsp/scsp.h"
#include "scu/scu.h"
#include "system_bus/system_bus.h"
#include "vdp1/vdp1.h"
#include "vdp1_worker/vdp1_worker.h"
#include "vdp2/vdp2.h"
#include "vdp2_worker/vdp2_worker.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <cctype>
#include <algorithm>
#include <string>
#include <vector>
#include <array>
#include <functional>
#include <sstream>
#include <stdexcept>
#include <memory>
#include <regex>
#include <map>

namespace saturn
{

// ==== chunk scsp_00 ====
// ---- Global tables (built only once; they do not depend on the instance) ----

// dB per LSB of the EG attenuation. The hardware EG is NOT an amplitude
// ramp: it is a 10-bit ATTENUATION in dB (000H = unattenuated, 3FFH = maximum).
// The EG represents the change in sound attenuation over time, and 3FFH is the
// maximum attenuation.
// The scale comes from three sources that agree with each other:
//   - TL is 8 bits, bit7 = -48 dB ... bit0 = -0.4 dB, that is
//     FFH = -95.7 dB. TL enters the SAME attenuation chain as the EG but
//     multiplied by 4 (tl_att = tl*4 + slot_att), so 1 LSB of the EG is 1/4
//     of a TL LSB = 0.375/4 = 0.09375 dB.
//   - ALFOS=7 mixes 24 dB into the EG, and the whole range of
//     ALFO[7:0] is 256 LSB -> 24/256 = 0.09375 dB per LSB.
//   - The volume chain is implemented as (128 - att[5:0])/128 >> (att>>6),
//     that is 6 dB every 64 LSB -> 6/64 = 0.09375 dB per LSB.

// EG attenuation (0..3FFH) -> linear gain (0..1023). It is the table that makes
// the envelope logarithmic.
int TABLE_EG_GAIN[SCSP_ENV_LEN];
// Attenuation per Total Level (256 steps of 0.3762 dB).
int TL_TABLE[256];

// LFO waves. The "_E" ones modulate the envelope (tremolo) and are always positive
// (they are subtracted from the envelope); the "_F" ones modulate the frequency (vibrato) and are
// centered on zero (they add and subtract phase).
int TABLE_LFO_SAWT_E[SCSP_LFO_LEN];
int TABLE_LFO_SQUA_E[SCSP_LFO_LEN];
int TABLE_LFO_TRI_E[SCSP_LFO_LEN];
int TABLE_LFO_SAWT_F[SCSP_LFO_LEN];
int TABLE_LFO_SQUA_F[SCSP_LFO_LEN];
int TABLE_LFO_TRI_F[SCSP_LFO_LEN];
// Samples each of the LFO's 256 steps takes, for each LFOF value (0-31).
int TABLE_LFO_DIV[32];
// Wave selection by PLFOWS/ALFOWS: 0=sawtooth 1=square 2=triangle (3, noise, has no table).
const int* LFO_WAVES_F[SCSP_LFO_TABLE_WAVES];
const int* LFO_WAVES_E[SCSP_LFO_TABLE_WAVES];

int DIRECT_GAIN[2];

static void buildTables()
{
	// Linear gain for each EG attenuation value. THIS is the table that
	// makes the envelope logarithmic (see the EG_DB_LSB note). With 3FFH the
	// gain is 0 = silence: the maximum attenuation state. When the EG
	// is at maximum attenuation (3FFH), the sound source does not access
	// memory.
	for(int i = 0; i < SCSP_ENV_LEN; i++)
		TABLE_EG_GAIN[i] = static_cast<int>(std::round(std::pow(10.0, (i * -EG_DB_LSB) / 20.0) * SCSP_ENV_MASK));

	for(int i = 0; i < 256; i++)
		TL_TABLE[i] = static_cast<int>(std::round(std::pow(10.0, (i * -0.3762) / 20.0) * 1024.0));

	// LFOF picks one of 32 frequencies (Table 4.21, p. 77). Every one of the table's is 44,100 / 256 / j Hz, a
	// whole number j of samples a step of the 256, with j going 1, 2, 3, 4, then by 2, by 4... by 128 every four
	// LFOFs, from 1FH (172.3 Hz, j 1) down to 00H (0.17 Hz, j 1020). //? That the chip counts j samples a step is
	// read from the table; the circuit isn't described. (Before #100 a rounded 10.10 step stood for j, and the
	// slowest rates drifted up to 7 % off the table: 0.210 Hz for LFOF 02H's 0.23.)
	for(int i = 0, j = 0; i < 32; i++)
	{
		j += 1 << (i >> 2);
		TABLE_LFO_DIV[31 - i] = j;
	}

	// The three periodic waves over one LFO period, as ST-077-R2 p. 78 draws them (#100). The noise (ALFOWS or
	// PLFOWS 3) is not a table: it is the slot's noise oscillator, which LFORE and LFOF don't reach (p. 37).
	const int HALF = SCSP_LFO_LEN / 2;
	for(int i = 0; i < SCSP_LFO_LEN; i++)
	{
		// --- ALFO, Table 4.22: an attenuation, 0 (-0 dB) to FFH, ADDED to the EG. Each wave starts at 0: the
		// sawtooth climbs to FFH and drops back, the square is 0 for the first half and FFH for the second, the
		// triangle reaches FFH at the half and comes back. (Before #100 the three started at FFH, upside down.)
		TABLE_LFO_SAWT_E[i] = i;
		TABLE_LFO_SQUA_E[i] = (i < HALF) ? 0 : SCSP_LFO_MASK;
		TABLE_LFO_TRI_E[i]  = (i < HALF) ? (i * 2) : (SCSP_LFO_MASK - ((i - HALF) * 2));

		// --- PLFO, Table 4.23: signed, 7FH to 80H. The sawtooth starts at 00H and climbs, the square is 7FH for
		// the first half and 80H for the second, the triangle starts at 00H climbing. The square spans the whole
		// range like the other two (before #100 it stopped a quarter short, at +-180H of +-200H, from Yabause).
		TABLE_LFO_SAWT_F[(i + HALF) & SCSP_LFO_MASK] = i - HALF;
		TABLE_LFO_SQUA_F[i] = (i < HALF) ? (HALF - 1) : -HALF;
		if(i < HALF)
			TABLE_LFO_TRI_F[(i + 768) & SCSP_LFO_MASK] = (i * 2) - HALF;
		else
			TABLE_LFO_TRI_F[(i + 768) & SCSP_LFO_MASK] = (SCSP_LFO_MASK - ((i - HALF) * 2)) - HALF;   // 1FFH down (its top was 200H, past 7FH, before #100)
	}

	LFO_WAVES_F[0] = TABLE_LFO_SAWT_F;
	LFO_WAVES_F[1] = TABLE_LFO_SQUA_F;
	LFO_WAVES_F[2] = TABLE_LFO_TRI_F;
	LFO_WAVES_E[0] = TABLE_LFO_SAWT_E;
	LFO_WAVES_E[1] = TABLE_LFO_SQUA_E;
	LFO_WAVES_E[2] = TABLE_LFO_TRI_E;
}

static const bool tablesBuilt = (buildTables(), true);
// ==== chunk scsp_01 ====
// Math.clz32 (the leading zero bits of a 32-bit value; 32 for 0)
static int _clz32(unsigned int x) {
    int n = 0;
    if (x == 0) return 32;
    if ((x & 0xFFFF0000) == 0) { n += 16; x <<= 16; }
    if ((x & 0xFF000000) == 0) { n += 8; x <<= 8; }
    if ((x & 0xF0000000) == 0) { n += 4; x <<= 4; }
    if ((x & 0xC0000000) == 0) { n += 2; x <<= 2; }
    if ((x & 0x80000000) == 0) { n += 1; }
    return n;
}

void _gainPan(int output[2], int sdl, int pan)
{
	if(!sdl){ output[0] = output[1] = 0; return; }      // "-inf (not sent)"

	const double dbSend = 6 * (7 - sdl);
	const int count = pan & 0x0F;
	const bool aLaLeft = (pan & 0x10) != 0;

	// dB of each channel: the one that is NOT attenuated keeps the bare send level.
	double dbLeft = dbSend, dbRight = dbSend;
	if(count == 0x0F)
	{
		if(aLaLeft) dbRight = INFINITY;
		else             dbLeft = INFINITY;
	}
	else if(aLaLeft) dbRight += 3 * count;
	else                  dbLeft += 3 * count;

	output[0] = dbLeft == INFINITY ? 0 : static_cast<int>(std::round(32768 * std::pow(10, -dbLeft / 20)));
	output[1] = dbRight == INFINITY ? 0 : static_cast<int>(std::round(32768 * std::pow(10, -dbRight / 20)));
}


// --------------------------------------------------------------------------
// DSP floating-point format: the sound RAM stores the samples of the effects ring buffer
// in a 16-bit format with a 4-bit exponent + an 11-bit mantissa plus sign
// (unless the instruction has NOFL, which treats them as raw integers).
// --------------------------------------------------------------------------

// Converts a DSP float (16 bits) to the internal signed 24-bit integer.
int dspFloatAInteger(int v)
{
	// the JS's << gives the signed 0x80000000 and its >> is arithmetic: 0xC0000000. Shifting the
	// uint32_t itself was a logical shift, 0x40000000, and negative floats came out wrong (#12)
	int signXor = static_cast<int32_t>(static_cast<uint32_t>(v & 0x8000) << 16) >> 1;
	int exp = (v >> 11) & 0xF;
	int r = v & 0x7FF;
	if(exp < 12) r |= 0x800;         // implicit bit, except in the high exponents
	r <<= (11 + 8);
	r ^= signXor;                   // negatives come in inverted complement
	r >>= (8 + (exp < 11 ? exp : 11));
	return r & 0xFFFFFF;
}

// Converts the internal 24-bit integer to the RAM's 16-bit float.
int integerADspFloat(int v)
{
	int v8 = static_cast<int32_t>(static_cast<uint32_t>(v) << 8);   // the JS << wraps at 32 bits
	int signXor = v8 >> 31;
	// Leading zero count -> exponent. The OR with (1<<19) caps exp at 12.
	int exp = _clz32(((static_cast<uint32_t>(v8 ^ signXor) << 1) | (1u << 19)));
	int offset = exp - (exp == 12 ? 1 : 0);
	int r = v8 >> (19 - offset);
	r &= 0x87FF;
	r |= exp << 11;
	return r & 0xFFFF;
}


saturn::ScspEngine::ScspEngine(SystemBus* bus) : bus(bus), writePos(0), posRead(0), count(0), dspDirty(true), activeDsp(false), dspOptimize(true), cddaNextEnt(0), cddaRemaining(0), cddaPreroll(0), dspRbl(0), dspRbp(0), dspMdecCt(0), dspInputs(0), dspFrcReg(0), dspYReg(0), dspSftReg(0), dspReadsPending(0), dspReadsValue(0), dspWritePending(false), dspWriteValue(0), dspRwAddr(0), dspAdrsReg(0)
{
	this->reg = this->bus->scspRam.data();      // SCSP registers (0x000-0xFFF)
	this->ram = this->bus->soundRam.data();     // sound RAM (512 KB) the samples are read from

	// 32 synthesis slots.
	for(int i = 0; i < 32; i++) this->slots[i] = *this->_newSlot(i);

	// Stereo ring buffer (Float32 in [-1,1]) for Web Audio to consume.
	this->writePos = 0;             // write position
	this->posRead = 0;             // read position
	this->count = 0;           // samples available

	// --- Sound stack (SCSP STACK): output of the slots from the last two
	// generations, which is where FM modulation (mdx/mdy) reads from. Indices
	// 0-31 are the previous generation and 32-63 the current one. It is an Int16Array because
	// the hardware stores the slot output as s16 (Yabause's sound_stack).
	// Output of each slot in the current sample, to dump it into the stack only
	// once all 32 are done (that way all of them read the same previous generation).

	// --- Effects DSP state ---

	// Decoded microprogram (128 steps), field by field so that the loop
	// does not have to take apart the 64-bit instruction on every sample.

	this->dspDirty = true;        // forces the first decode
	this->activeDsp = false;      // a microprogram is loaded
	this->dspOptimize = true;    // skip dead steps (see _analyzeStepsAlive)

	// CDDA buffer: 150 sectors of 2352 bytes, same as Yabause.
	this->cddaNextEnt = 0;        // next write offset
	this->cddaRemaining = 0;       // CDDA bytes pending playback
	this->cddaPreroll = 0;         // samples a starting stream still waits (#57)

	this->reset();
}

// Structure of a slot (equivalent to Yabause's slot_t). Fields derived from the
// registers + internal synthesis state.
saturn::ScspSlot* saturn::ScspEngine::_newSlot(int num)
{
	auto* s = new saturn::ScspSlot();
	s->num = num;
	// --- derived from registers ---
	s->pcm8b = 0; s->lpctl = 0; s->ssctl = 0; s->key = 0;
	s->sbctl = 0;                         // source bit inversion ($00 b10:9)
	s->eghold = 0; s->lpslnk = 0;             // attack hold ($08 b5) / loop start link ($0A b14)
	s->stwinh = 0; s->sdir = 0;               // inhibit SOUS ($0C b9) / direct output ($0C b8)
	s->sa = 0; s->lsa = 0; s->lea = 0;            // addresses (lsa/lea in fixed point <<FREQ_LB)
	s->fsft = 7; s->finc = 0;                 // frequency shift and phase step
	s->ar = 0; s->dr = 0; s->sr = 0; s->rr = 0;       // attack/decay1/decay2(sustain)/release rates
	s->krs = 0; s->dl = 0; s->tl = 1024;      // key rate scale, decay level, total level
	s->oct = 0; s->fns = 0;                   // the pitch, for the key rate scale
	// 16-bit linear gains (65535 = 0 dB, 0 = mute). See _gainPan().
	s->directGainLeft = 0; s->directGainRight = 0;       // DISDL/DIPAN: direct output of the slot to the DAC
	s->gainEfLeft = 0; s->gainEfRight = 0;         // EFSDL/EFPAN: level of EFREG/EXTS to the DAC
	s->isel = 0; s->imxl = MUTE_LEVEL;        // destination and send level to the DSP (MIXS)
	s->mdl = 0; s->mdx = 0; s->mdy = 0;           // FM modulation: level and source slots X/Y
	// --- LFO ---
	s->lfopos = 0; s->lfodiv = TABLE_LFO_DIV[0]; s->lfotick = 0;   // LFO position, samples a step, samples into it
	s->lfore = 0;                         // LFORE: running
	s->lfofmw = 0; s->lfoemw = 0;             // frequency / envelope waveform
	s->lfofms = MUTE_LEVEL;               // frequency modulation sensitivity
	s->lfoems = MUTE_LEVEL;               // envelope modulation sensitivity
	// --- internal synthesis state ---
	s->fcnt = 0;                          // phase counter
	s->dirRev = 0;                        // read direction: 0 = forward, 1 = in reverse
	s->noise = 0x2A5F | (num << 16);      // noise oscillator state (SSCTL=01B)
	s->att = SCSP_ENV_MASK;               // silence
	s->egOff = 1;                         // off
	s->attackDone = 0;
	s->attackAcc = 0;
	s->ecurp = PHASE_RELEASE;              // current EG phase: released (7FH in $408 at rest, 26-11-2026)
	s->env = 0;                            // envelope multiplier (last sample)
	return s;
}

// Resets all slots to "off" (envelope at DE, muted output) and all
// the DSP / CDDA state.
void saturn::ScspEngine::reset()
{
	for(auto& s : this->slots)
	{
		s.pcm8b = 0; s.lpctl = 0; s.ssctl = 0; s.key = 0;
		s.sbctl = 0; s.eghold = 0; s.lpslnk = 0; s.stwinh = 0; s.sdir = 0;
		s.noise = 0x2A5F | (s.num << 16);
		s.sa = 0; s.lsa = 0; s.lea = 0;
		s.fsft = 7; s.finc = 0;
		s.ar = 0; s.dr = 0; s.sr = 0; s.rr = 0;
		s.krs = 0; s.dl = 0; s.tl = 1024; s.oct = 0; s.fns = 0;
		s.directGainLeft = 0; s.directGainRight = 0;
		s.gainEfLeft = 0; s.gainEfRight = 0;
		s.isel = 0; s.imxl = MUTE_LEVEL;
		s.mdl = 0; s.mdx = 0; s.mdy = 0;
		s.lfopos = 0; s.lfodiv = TABLE_LFO_DIV[0]; s.lfotick = 0; s.lfore = 0; s.lfofmw = 0; s.lfoemw = 0;
		//? Yabause does memset(slot,0) and leaves lfofms/lfoems at 0, which makes
		//? the dispatcher pick the LFO path and then shift by
		//? (lfofms-7) = -7 (undefined behavior in C). We start at
		//? MUTE_LEVEL (LFO off), which is the sane state and also the one that lets
		//? $12 be decoded with value 0.
		s.lfofms = MUTE_LEVEL; s.lfoems = MUTE_LEVEL;
		s.fcnt = 0; s.dirRev = 0; s.att = SCSP_ENV_MASK; s.egOff = 1; s.attackDone = 0; s.attackAcc = 0;
		s.ecurp = PHASE_RELEASE;
		s.env = 0;
	}
	this->writePos = 0; this->posRead = 0; this->count = 0;
	this->egCounter = 0;

	std::fill(std::begin(this->soundStack), std::end(this->soundStack), 0);
	std::fill(std::begin(this->outputSlot), std::end(this->outputSlot), 0);

	std::fill(std::begin(this->dspTemp), std::end(this->dspTemp), 0); std::fill(std::begin(this->dspMems), std::end(this->dspMems), 0); std::fill(std::begin(this->dspCoef), std::end(this->dspCoef), 0);
	std::fill(std::begin(this->dspMadrs), std::end(this->dspMadrs), 0); std::fill(std::begin(this->dspMixs), std::end(this->dspMixs), 0); std::fill(std::begin(this->dspEfreg), std::end(this->dspEfreg), 0);
	std::fill(std::begin(this->dspExts), std::end(this->dspExts), 0);
	this->dspInputs = 0;          // last input read (24 bits)
	this->dspSftReg = 0;          // adder accumulator (26 bits)
	this->dspFrcReg = 0;          // latched fraction (13 bits)
	this->dspYReg = 0;            // latched Y multiplicand (24 bits)
	this->dspAdrsReg = 0;         // latched address offset (12 bits)
	this->dspMdecCt = 0;          // ring buffer down-counter
	this->dspRwAddr = 0;          // pending RAM address (in words)
	this->dspReadsPending = 0;         // 1 = read pending, 2 = pending with NOFL
	this->dspWritePending = false;     // write pending
	this->dspWriteValue = 0;
	this->dspReadsValue = 0;
	this->dspRbl = 0; this->dspRbp = 0;
	this->dspDirty = true;
	this->activeDsp = false;

	this->cddaNextEnt = 0; this->cddaRemaining = 0; this->cddaPreroll = 0;
}

// Reads a big-endian word from the SCSP registers.
int saturn::ScspEngine::_word(int off)
{
	return ((this->reg[off] << 8) | this->reg[off + 1]) & 0xFFFF;
}

// --------------------------------------------------------------------------
// Decoding of a slot's registers -> slot fields.
// Reproduces Yabause's scsp_slot_set_w but reading directly from the register
// bank (big-endian). It does NOT touch the live EG state (att/ecurp/fcnt): those only change on key-on/off and by
// advancing.
// --------------------------------------------------------------------------
void saturn::ScspEngine::_decodeSlot(int num)
{
	auto* s = &this->slots[num];
	const int base = num * 0x20;

	// $00: KYONEX/KYONB/SBCTL/SSCTL/LPCTL/PCM8B/SA(4 high bits)
	// Layout: -,-,-,KX(12),KB(11),SBCTL(10:9),SSCTL(8:7),LPCTL(6:5),
	// 8B(4),SA[19:16](3:0).
	const int w0 = this->_word(base + 0x00);
	s->key   = (w0 >> 11) & 1;
	s->sbctl = (w0 >> 9) & 3;
	s->ssctl = (w0 >> 7) & 3;
	s->lpctl = (w0 >> 5) & 3;
	s->pcm8b = (w0 >> 4) & 1;
	s->sa    = (((w0 & 0xF) << 16) | this->_word(base + 0x02)) & SCSP_RAM_MASK;

	// $04/$06: LSA/LEA (in fixed point, <<FREQ_LB)
	s->lsa = this->_word(base + 0x04) << SCSP_FREQ_LB;
	s->lea = this->_word(base + 0x06) << SCSP_FREQ_LB;

	// $08: D2R(sr)/D1R(dr)/EGHOLD/AR
	const int w4 = this->_word(base + 0x08);
	s->sr = (w4 >> 11) & 0x1F;
	s->dr = (w4 >> 6) & 0x1F;
	s->eghold = (w4 >> 5) & 1;
	s->ar = w4 & 0x1F;

	// $0A: LPSLNK/KRS/DL/RR
	const int w5 = this->_word(base + 0x0A);
	s->lpslnk = (w5 >> 14) & 1;
	s->krs = (w5 >> 10) & 0xF;
	// DL is "the upper 5 bits of the attenuation level" where decay 1 hands over to decay 2 (p. 43).
	s->dl = (w5 >> 5) & 0x1F;
	s->rr = w5 & 0x1F;

	// $0C: STWINH/SDIR/TL
	const int w6 = this->_word(base + 0x0C);
	s->stwinh = (w6 >> 9) & 1;
	s->sdir = (w6 >> 8) & 1;
	s->tl = TL_TABLE[w6 & 0xFF];

	// $0E: MDL/MDXSL/MDYSL -> FM modulation between slots.
	const int w7 = this->_word(base + 0x0E);
	s->mdl = (w7 >> 12) & 0xF;
	s->mdx = (w7 >> 6) & 0x3F;
	s->mdy = w7 & 0x3F;
	// Which stack generation each one reads is Table 4.16's (p. 65): see advance(). //? Which SAMPLE "latest" is on
	// the console for a modulator just before or after the carrier (the 1CH-3BH window comes from the chip's write
	// lag into a 64-word ring) isn't measured: #113.

	// $10: OCT/FNS -> frequency shift and phase step (finc).
	const int w8 = this->_word(base + 0x10);
	if(w8 & 0x4000)
		s->fsft = 23 - ((w8 >> 11) & 0xF);
	else
		s->fsft = ((w8 >> 11) & 7) ^ 7;
	//? Under OCT 0 the shift (fsft 8 and up) drops FNS's low bits, one at OCT -1, two at -2 and so on: OCT -2 with FNS
	//? 823 sounds at about 620.4 Hz, not the 621.43 Hz that all of FNS gives. ST-077-R2 p. 73 gives the pitch with all
	//? of FNS and doesn't say whether the chip's step keeps those bits, and the console hasn't been measured (#336).
	s->finc = ((0x400 + (w8 & 0x3FF)) << 7) >> s->fsft;
	s->oct = ((w8 >> 11) & 0x7) - ((w8 >> 11) & 0x8);   // a 4-bit two's complement (p. 73)
	s->fns = w8 & 0x3FF;

	// $12: LFORE/LFOF/PLFOWS/PLFOS/ALFOWS/ALFOS
	this->_decodeLfo(s, this->_word(base + 0x12));

	// $14: ISEL/OMXL -> which DSP MIXS the slot goes to and at what level.
	const int wA = this->_word(base + 0x14);
	s->isel = (wA >> 3) & 0xF;
	// The send level is a shift: 0 = mute, 7 = unattenuated.
	s->imxl = (wA & 7) ? ((wA & 7) ^ 7) : MUTE_LEVEL;

	// $16: DISDL/DIPAN/EFSDL/EFPAN -> the slot's send levels and pans as linear gains (_gainPan): 6 dB a DISDL or
	// EFSDL step, 0 not sent (p. 86-87, Tables 4.27 and 4.29); 3 dB a pan step on one side, 0FH/1FH silencing it
	// (Tables 4.28 and 4.30). (The note here said the pan went by 6 dB shifts; it hasn't since the gains moved to
	// _gainPan.)
	const int d = this->_word(base + 0x16);
	// Direct output: DISDL[2:0] in 15:13, DIPAN[4:0] in 12:8.
	_gainPan(DIRECT_GAIN, (d >> 13) & 7, (d >> 8) & 0x1F);
	s->directGainLeft = DIRECT_GAIN[0];
	s->directGainRight = DIRECT_GAIN[1];
	// Effects output: EFSDL[2:0] in 7:5, EFPAN[4:0] in 4:0. It is applied to EFREG/EXTS
	// (which already come at 16-bit scale), not to the slot: see the big note in advance().
	_gainPan(DIRECT_GAIN, (d >> 5) & 7, d & 0x1F);
	s->gainEfLeft = DIRECT_GAIN[0];
	s->gainEfRight = DIRECT_GAIN[1];
}
// ==== chunk scsp_02 ====
void ScspEngine::_decodeLfo(ScspSlot* s, int d)
{
	// LFORE: "1" resets the LFO, "0" starts it (p. 77). Held at its start while it is 1, so it runs from the start
	// of its waves when it is let go. The rest of $12 is taken either way: the depths and the waves apply to the
	// held output too. (Before #100 a reset left the counter where it was, stepped it back by 1/1024 a sample
	// through a -1 step, and skipped the rest of the word.)
	s->lfore = (d >> 15) & 1;
	if(s->lfore) { s->lfopos = 0; s->lfotick = 0; }

	s->lfodiv = TABLE_LFO_DIV[(d >> 10) & 0x1F];       // LFOF: frequency (p. 77, Table 4.21)

	// PLFOS: vibrato sensitivity. 0 = no frequency modulation.
	s->lfofms = ((d >> 5) & 7) ? (((d >> 5) & 7) + 7) : MUTE_LEVEL;
	// ALFOS: tremolo sensitivity. 0 = no envelope modulation ("No
	// effect"). For the rest the shift (7 - ALFOS) is stored, which scales
	// ALFO[7:0] before it is ADDED to the EG
	// attenuation; see the tremolo note in advance().
	s->lfoems = (d & 7) ? (7 - (d & 7)) : MUTE_LEVEL;

	s->lfofmw = (d >> 8) & 3;   // PLFOWS: vibrato waveform (p. 78, Table 4.23)
	s->lfoemw = (d >> 3) & 3;   // ALFOWS: tremolo waveform (p. 78, Table 4.22)
}

// The key rate scale added to a rate's effective value (2R + scale), as the console's KRS run showed it (26-11-2026,
// scsp_envelope_krs 0.4.1: a release at RR 08H for KRS 0, 1, 2, 4, 8, EH and FH at every OCT, FNS's top bit 0 and 1,
// docs/decisions.md): 2 * (KRS + OCT) plus FNS's top bit, KRS + OCT at most 15; nothing when KRS + OCT is under 0
// (FNS's bit included) or KRS is FH. E.g. KRS 0 at OCT 7 with FNS 200H: 31; KRS EH at OCT 1 and up: 30 or 31.
int ScspEngine::_egKeyScale(const ScspSlot* s) const
{
	static constexpr int KRS_OFF = 0xF;
	static constexpr int KEY_MAX = 15;
	static constexpr int FNS_TOP = 0x200;

	if(s->krs == KRS_OFF) return 0;
	int key = s->krs + s->oct;
	if(key < 0) return 0;
	if(key > KEY_MAX) key = KEY_MAX;
	return 2 * key + ((s->fns & FNS_TOP) ? 1 : 0);
}

// The steps the attenuation takes at this sample at effective rate `eff` (2R + the key scale), as the console
// runs them (docs/decisions.md, 26-11-2026, cheviman/saturn-fullset#202): a step every 2^(13 - eff / 4) samples for eff a multiple of 4
// (R 02H: 4,096; 10H: 32; 1EH: 4 steps a sample), and 1.25, 1.5 and 1.75 times as many for eff 1, 2 and 3 more (the
// odd rates give 2 more; the key scale 1 and 3 more, the KRS run's 13,141 and 9,387 samples a level against 16,384).
// Every slot ticks on the same counter. 1FH is as fast as 1EH (eff 62 as 60).
//
// The steps come one at a time, spread over quarters of the period: 4, 5, 6 or 7 of every 16 quarters. Two steps at
// once would end an odd rate's attack a period early, where the console's AR 01H, 05H, 0DH and 11H end within a
// period of 66 even steps (cheviman/saturn-fullset#202). //? Which quarters carry the extra steps is not measured, only how many.
int ScspEngine::_egSteps(int eff) const
{
	static const uint16_t QUARTERS[4] = {
		0x1111,		// 4 of 16: bits 0, 4, 8, 12
		0x2449,		// 5: 0, 3, 6, 10, 13
		0x2929,		// 6: 0, 3, 5, 8, 11, 13
		0x4AA5		// 7: 0, 2, 5, 7, 9, 11, 14
	};
	static constexpr int EFF_FASTEST = 60;
	static constexpr int SHIFT_SLOWEST = 13;
	static constexpr int QUARTER_SHIFT = 2;
	static constexpr uint32_t QUARTER_MASK = 15;

	if(eff < 2) return 0;
	if(eff > EFF_FASTEST) eff = EFF_FASTEST;
	const int quarter = SHIFT_SLOWEST - (eff >> 2) - QUARTER_SHIFT;   // a quarter is 2^quarter samples
	const uint16_t pattern = QUARTERS[eff & 3];
	if(quarter >= 0)
	{
		if((this->egCounter & ((1u << quarter) - 1)) != 0) return 0;
		return (pattern >> ((this->egCounter >> quarter) & QUARTER_MASK)) & 1;
	}
	// Faster: 2^-quarter quarters go by in one sample.
	const int n = 1 << (-quarter);
	const uint32_t first = (this->egCounter * static_cast<uint32_t>(n)) & QUARTER_MASK;
	int steps = 0;
	for(int i = 0; i < n; i++)
		steps += (pattern >> ((first + static_cast<uint32_t>(i)) & QUARTER_MASK)) & 1;
	return steps;
}

// One sample of a slot's envelope (cheviman/saturn-fullset#202). The phase changes are seen at the sample after the one that met them, as
// the console's $408 shows: an attack that reaches 0 goes to decay 1 one sample later, and decay 1 goes to decay 2
// one sample after its level reaches DL.
void ScspEngine::_egAdvance(ScspSlot* s)
{
	// The fast attacks (eff 50 and up, AR 19H-1FH with KRS off) take longer than 66 ticks on the console: their
	// measured lengths (96, 76, 52, 40, 26, 20 and 20 samples, 26-11-2026) over the attack's 66 steps give a step
	// every this many 1/256 samples. //? How the chip steps them is not measured, only how long they take.
	//? Their start isn't either: on the console AR 1FH was still at 14H (280H, no step) at the first read of $408
	//? some 470 cycles of the 68000's instruction times or more after KYONEX, about 1.8 samples or more
	//? (sdk/tests/sound_ca 0.1.0, 08-12-2026, first word 0014 in its three cases); these steps give 7 by then (000C). #220.
	static const int FAST_ATTACK_STEP[6] = { 365, 287, 194, 147, 93, 70 };
	static constexpr int FAST_ATTACK_EFF = 50;
	static constexpr int ACC_ONE = 256;

	const int scale = this->_egKeyScale(s);
	switch(s->ecurp)
	{
		case PHASE_ATTACK:
		{
			// LPSLNK: the attack goes to decay 1 when the read address reaches the loop start (SA + LSA) and not
			// before; reached earlier, the top is held (p. 43, Figure 4.15).
			if(s->lpslnk && s->fcnt >= s->lsa)
			{
				s->ecurp = PHASE_DECAY;
				return;
			}
			if(s->attackDone)
			{
				if(!s->lpslnk) s->ecurp = PHASE_DECAY;
				return;
			}
			if(s->ar == 0) return;   // AR 00H: the level stays where the key on put it (280H, 26-11-2026)
			const int eff = 2 * s->ar + scale;
			int steps;
			if(eff >= FAST_ATTACK_EFF)
			{
				int i = (eff - FAST_ATTACK_EFF) >> 1;
				if(i > 5) i = 5;
				s->attackAcc += ACC_ONE;
				steps = 0;
				while(s->attackAcc >= FAST_ATTACK_STEP[i])
				{
					s->attackAcc -= FAST_ATTACK_STEP[i];
					steps++;
				}
			}
			else
				steps = this->_egSteps(eff);
			for(int k = 0; k < steps; k++)
			{
				s->att -= (s->att >> SCSP_EG_ATTACK_SHIFT) + 1;
				if(s->att <= 0)
				{
					s->att = 0;
					s->attackDone = 1;
					break;
				}
			}
			return;
		}
		case PHASE_DECAY:
			// Decay 2 starts when the level's top 5 bits MATCH DL (p. 43). A decay 1 that starts already past DL, as
			// LPSLNK can leave it at the loop start, never matches: it goes on at D1R to 3FFH and stays in decay 1
			// (p. 45, Figure 4.17). (Before #100 it went to decay 2 at once.)
			//? Figure 4.17's title also names SCL = DL; at the match the text's rule moves to decay 2, as here.
			if((s->att >> 5) == s->dl)
			{
				s->ecurp = PHASE_SUSTAIN;
				return;
			}
			if(s->dr == 0) return;
			s->att += this->_egSteps(2 * s->dr + scale);
			break;
		case PHASE_SUSTAIN:
			if(s->sr == 0) return;
			s->att += this->_egSteps(2 * s->sr + scale);
			break;
		default:
			if(s->rr == 0) return;
			s->att += this->_egSteps(2 * s->rr + scale);
			break;
	}
	// Decay 2 stays at 3FFH in its segment (5FH in $408, 26-11-2026); the release ends the slot there.
	if(s->att >= SCSP_ENV_MASK)
	{
		s->att = SCSP_ENV_MASK;
		if(s->ecurp == PHASE_RELEASE && !s->egOff)
		{
			s->egOff = 1;
			if(this->endHook) this->endHook(*this, s->num);   // --scsp-keys (cheviman/saturn-fullset#208)
		}
	}
}

// The bus reports that a register was written. If it falls in the slot region
// (0x000-0x3FF) the affected slot is redecoded and the KEY-ON is serviced on the spot.
void ScspEngine::notifyWrite(int off, int size)
{
	// DSP registers ($700-$BFF: COEF, MADRS and the 128 microprogram steps). They are
	// marked dirty ON THE EDGE of the write and redecoded on the next block.
	// They used to be detected by comparing the 1,280 bytes against a copy once per block:
	// that is reading a LEVEL to discover an event, which is the pattern that already bit three
	// times in this repo (FBCR, PTMR, the VBE of TVMR). Here no pulses were lost because
	// the state stays written, but it cost 1,280 comparisons x ~260 blocks per frame
	// -333,000 per frame- to detect something the bus already knows.
	// The range is checked by OVERLAP: a long written at $6FE overwrites $700-$701.
	if(off + size > 0x700 && off < 0xC00)
	{
		this->dspDirty = true;
		// MPRO, the DSP's program, set: the ring's watch starts its record again (#328).
		if(off + size > 0x800 && this->bus->ringWatch) this->bus->ringWatch->restart();
		return;
	}
	if(off >= 0x400)                         // rest of the common registers: not slots
	{
		// $402, RBL and RBP: the ring set, the same (#328).
		if(off + size > 0x402 && off < 0x404 && this->bus->ringWatch) this->bus->ringWatch->restart();
		return;
	}

	int num = (off >> 5) & 0x1F;
	this->_decodeSlot(num);

	// A sounding slot's pitch, level or place written (--scsp-keys's "set", cheviman/saturn-fullset#203): the words $0C, $10 and $16 of
	// the slot (ST-077-R2 p. 25, Figure 4.2), by overlap, as a byte or a word may be written. Sounding: keyed on, or
	// released and its release not ended (cheviman/saturn-fullset#208: a song's changes reach a note in its release).
	if(this->setHook && (this->slots[num].ecurp != PHASE_RELEASE || !this->slots[num].egOff))
	{
		const int first = off & 0x1F, last = first + size - 1;
		for(int word : { 0x0C, 0x10, 0x16 })
		{
			if(first <= word + 1 && last >= word)
			{
				this->setHook(*this, num);
				break;
			}
		}
	}

	// KYONEX (bit 12 of word $00): fires key-on/off on ALL slots.
	int base = num * 0x20;
	if(this->_word(base) & 0x1000)
	{
		this->_keyOnOff();
		// KYONEX is not stored in the hardware (it reads back masked): it is cleared.
		this->reg[base] &= ~0x10;             // bit 12 of the word = bit 4 of the high byte
	}
}

// --------------------------------------------------------------------------
// Key ON / OFF (scsp_slot_keyon / keyoff / keyonoff).
// --------------------------------------------------------------------------
void ScspEngine::_keyOnOff()
{
	for(int i = 0; i < 32; i++)
	{
		ScspSlot* s = &this->slots[i];
		if(s->key) this->_keyOn(s);
		else      this->_keyOff(s);
	}
}

void ScspEngine::_keyOn(ScspSlot* s)
{
	// The key has to be released before it is pressed again.
	if(s->ecurp != PHASE_RELEASE) return;

	// Clamp the loop end address against the end of sound RAM.
	if(s->pcm8b)
	{
		if((s->sa + (static_cast<uint32_t>(s->lea) >> SCSP_FREQ_LB)) > SCSP_RAM_MASK)
			s->lea = (SCSP_RAM_MASK - s->sa) << SCSP_FREQ_LB;
	}
	else
	{
		if((s->sa + (static_cast<uint32_t>(s->lea) >> (SCSP_FREQ_LB - 1))) > SCSP_RAM_MASK)
			s->lea = (SCSP_RAM_MASK - s->sa) << (SCSP_FREQ_LB - 1);
	}

	s->fcnt = 0;                    // reset phase counter
	s->dirRev = 0;                  // all modes start reading forward
	s->att = SCSP_EG_ATTACK_START;  // the console's attack starts at 280H (level 14H), not at silence (26-11-2026)
	s->egOff = 0;
	s->attackDone = 0;
	s->attackAcc = 0;
	s->env = 0;
	s->ecurp = PHASE_ATTACK;         // current phase: attack
	if(this->keyHook) this->keyHook(*this, s->num, true);   // --scsp-keys (#61)
}

void ScspEngine::_keyOff(ScspSlot* s)
{
	// The key has to be pressed before it is released.
	if(s->ecurp == PHASE_RELEASE) return;

	// The release starts from the level the key off finds (p. 40, Figure 4.12; the console's release 10H: 40H at
	// the key off, then 60H, 26-11-2026).
	s->ecurp = PHASE_RELEASE;
	if(this->keyHook) this->keyHook(*this, s->num, false);   // --scsp-keys (#61)
	// A one-pass sample already past LEA: the slot was silent keyed on, and released it sounds no more (cheviman/saturn-fullset#208).
	if(s->egOff && this->endHook) this->endHook(*this, s->num);
}

// --------------------------------------------------------------------------
// Loop limits according to LPCTL, applied after moving the phase counter.
// Returns false if the slot turned off (only happens with LPCTL = 0).
//
// The hardware's 4 modes (bits 5-6 of the slot's $00 register):
//   0 = no loop       : SA -> LEA once and the slot DIES (its envelope off at 3FFH).
//   1 = normal loop   : SA -> LEA and then LSA -> LEA forward, always.
//   2 = reverse loop  : SA -> LSA forward and then LEA -> LSA in reverse.
//   3 = alternating loop (ping-pong): SA -> LEA, then bounces between LEA and LSA
//       changing direction at each end.
//
// Yabause's "classic" engine (scsp.c) only distinguishes "lpctl == 0" from "lpctl
// != 0" and treats modes 2 and 3 as a normal forward loop. That makes a
// ping-pong slot repeat the segment always in the same direction, with a hard
// LEA -> LSA jump on every lap (a discontinuity) and at twice the real repetition
// frequency. Here the 4 modes are emulated like the hardware. The direction lives in
// slot.dirRev, which key-on always resets to "forward".
//
// Note on the bounce of modes 2/3: in reverse the phase step is subtracted with
// normal JS arithmetic (not with >>> 0) so that crossing below LSA can
// be detected with a comparison; mode 1 keeps Yabause's >>> 0
// (it matters because the LFO vibrato can subtract phase and depends on that wrap).
bool ScspEngine::_limitPhase(ScspSlot* s)
{
	switch(s->lpctl)
	{
		case 0:                        // no loop: the slot dies when it passes LEA
			if(s->fcnt > s->lea)
			{
				// Released, it stops sounding here (--scsp-keys's "end", cheviman/saturn-fullset#208); keyed on, at its key off.
				if(!s->egOff && s->ecurp == PHASE_RELEASE && this->endHook) this->endHook(*this, s->num);
				s->egOff = 1; s->att = SCSP_ENV_MASK; return false;
			}
			break;

		case 1:                        // normal forward loop
			// LEA is the same point as LSA: the manual says that for normal or reverse loops,
			// the data at SA+LSA and SA+LEA must be the same value (ST-077-R2 p. 38), and the
			// address pointer goes back through an adder/subtractor driven by comparators with
			// LSA and LEA (p. 48, Figure 4.19), not by loading LSA. So when the phase reaches LEA
			// it goes back by LEA - LSA and keeps its fraction: a lap is LEA - LSA samples at
			// any step. Before (#58) it went to LSA once it passed LEA, from Yabause: the
			// sample at LEA played, the same data as LSA's twice in a row, and the fraction was
			// lost, so at a step of 0.75 a lap slipped and a looped wave's pitch moved.
			//? The console's lap is not measured (cheviman/saturn-link#1-cheviman/saturn-link#3). LEA at or before LSA, a loop of no
			//? length, isn't in the manual: the phase goes to LSA, as before.
			if(s->fcnt >= s->lea)
			{
				if(s->lea > s->lsa)
				{
					const int32_t lap = s->lea - s->lsa;
					s->fcnt = s->lsa + (s->fcnt - s->lsa) % lap;
				}
				else s->fcnt = s->lsa;
			}
			break;

		case 2:                        // reverse loop
			if(!s->dirRev)
			{
				// First forward pass: on passing LSA it jumps to the end of the
				// loop and from there on it always reads in reverse.
				if(s->fcnt > s->lsa) { s->dirRev = 1; s->fcnt = s->lea; }
			}
			else if(s->fcnt <= s->lsa) s->fcnt = s->lea;   // back to the end of the loop
			break;

		case 3:                        // alternating loop (ping-pong)
			if(!s->dirRev)
			{
				if(s->fcnt > s->lea)
				{
					s->dirRev = 1;
					s->fcnt = s->lea - (s->fcnt - s->lea);     // bounce at LEA
					if(s->fcnt < s->lsa) s->fcnt = s->lsa;     // loop shorter than the step
				}
			}
			else if(s->fcnt <= s->lsa)
			{
				s->dirRev = 0;
				s->fcnt = s->lsa + (s->lsa - s->fcnt);         // bounce at LSA
				if(s->fcnt > s->lea) s->fcnt = s->lea;
			}
			break;
	}
	return true;
}

// --------------------------------------------------------------------------
// Effects DSP: microprogram decoding.
// The flag is raised by notifyWrite() on the edge of the write (see there).
//? A delay of up to one block remains: if a game rewrites the microprogram in
//? the middle of a block of samples, the change is taken when the next one starts. The
//? hardware does not fix any timing for this; the only thing known is that while
//? it is being rewritten the DSP turns unstable and EFREG gives no proper sound,
//? so the hardware does not guarantee anything there either.
// --------------------------------------------------------------------------
void ScspEngine::_syncDsp()
{
	if(!this->dspDirty) return;
	this->dspDirty = false;
	this->_decodeDsp();
}

// Rereads COEF/MADRS and decodes the 128 microprogram steps.
void ScspEngine::_decodeDsp()
{
	// COEF ($700): 13 bits left-aligned within the word.
	for(int i = 0; i < 64; i++) this->dspCoef[i] = this->_word(0x700 + i * 2) >> 3;
	// MADRS ($780): 16-bit base addresses.
	for(int i = 0; i < 32; i++) this->dspMadrs[i] = this->_word(0x780 + i * 2);

	// MPRO ($800): 128 64-bit big-endian instructions (8 bytes each).
	// They are read as 4 words: w0 = bits 48-63, w1 = 32-47, w2 = 16-31, w3 = 0-15.
	bool hasProgram = false;
	for(int step = 0; step < 128; step++)
	{
		int b = 0x800 + step * 8;
		int w0 = this->_word(b + 0), w1 = this->_word(b + 2);
		int w2 = this->_word(b + 4), w3 = this->_word(b + 6);

		if(w0 | w1 | w2 | w3) hasProgram = true;

		// Fields (bit positions within the 64-bit instruction).
		this->mpMasa[step] = (w3 >> 2) & 0x1F;    // bits 2-6
		this->mpCra[step]  = (w3 >> 9) & 0x3F;    // bits 9-14
		this->mpEwa[step]  = (w2 >> 8) & 0x0F;    // bits 24-27
		this->mpIwa[step]  = w1 & 0x1F;           // bits 32-36
		this->mpIra[step]  = (w1 >> 6) & 0x3F;    // bits 38-43
		this->mpYsel[step] = (w1 >> 13) & 0x03;   // bits 45-46
		this->mpTwa[step]  = w0 & 0x7F;           // bits 48-54
		this->mpTra[step]  = (w0 >> 8) & 0x7F;    // bits 56-62

		int f = 0;
		if(w3 & (1 << 0))  f |= DSPF_NXADDR;     // bit 0
		if(w3 & (1 << 1))  f |= DSPF_ADRGB;      // bit 1
		if(w3 & (1 << 8))  f |= DSPF_NOFL;       // bit 8
		if(w2 & (1 << 0))  f |= DSPF_BSEL;       // bit 16
		if(w2 & (1 << 1))  f |= DSPF_ZERO;       // bit 17
		if(w2 & (1 << 2))  f |= DSPF_NEGB;       // bit 18
		if(w2 & (1 << 3))  f |= DSPF_YRL;        // bit 19
		if(w2 & (1 << 4))  f |= DSPF_SHFT0;      // bit 20
		if(w2 & (1 << 5))  f |= DSPF_SHFT1;      // bit 21
		if(w2 & (1 << 6))  f |= DSPF_FRCL;       // bit 22
		if(w2 & (1 << 7))  f |= DSPF_ADRL;       // bit 23
		if(w2 & (1 << 12)) f |= DSPF_EWT;        // bit 28
		if(w2 & (1 << 13)) f |= DSPF_MRT;        // bit 29
		if(w2 & (1 << 14)) f |= DSPF_MWT;        // bit 30
		if(w2 & (1 << 15)) f |= DSPF_TABLE;      // bit 31
		if(w1 & (1 << 5))  f |= DSPF_IWT;        // bit 37
		if(w1 & (1 << 15)) f |= DSPF_XSEL;       // bit 47
		if(w0 & (1 << 7))  f |= DSPF_TWT;        // bit 55
		this->mpFlags[step] = f;

		this->mpReads[step] = (f & (DSPF_EWT | DSPF_TWT | DSPF_FRCL | DSPF_ADRL |
		                         DSPF_MWT | DSPF_BSEL)) ? DSPR_SFT : 0;

		int esc = DSPW_SFT;
		if(f & DSPF_FRCL)              esc |= DSPW_FRC;
		if(f & DSPF_YRL)               esc |= DSPW_Y;
		if(f & DSPF_ADRL)              esc |= DSPW_ADRS;
		if(f & DSPF_TWT)               esc |= DSPW_TEMP;
		if(f & DSPF_IWT)               esc |= DSPW_MEMS;
		if(f & DSPF_EWT)               esc |= DSPW_EFREG;
		if(f & (DSPF_MRT | DSPF_MWT))  esc |= DSPW_RAM;
		this->mpWrites[step] = esc;
	}

	this->activeDsp = hasProgram;
	this->_analyzeStepsAlive();
}

// Marks which microprogram steps can be skipped. A step is "dead" if
// the only observable thing it writes is SFT_REG and/or INPUTS, and the next step does not
// look at either of them. Real microprograms leave most of the 128
// steps at zero, so this saves a lot of work per sample.
void ScspEngine::_analyzeStepsAlive()
{
	for(int step = 0; step < 128; step++)
	{
		int nextStep = (step + 1) & 0x7F;
		int nf = this->mpFlags[nextStep];

		bool otherWrites = (this->mpWrites[step] & ~DSPW_SFT) != 0;
		bool sftObserved    = (this->mpReads[nextStep] & DSPR_SFT) != 0;

		// INPUTS is preserved when IRA is in [0x32..0x3F]; otherwise, the step overwrites it.
		int iraCur = this->mpIra[step], iraNext = this->mpIra[nextStep];
		bool writesInputs   = !((iraCur & 0x30) == 0x30 && (iraCur & 0x0E) != 0);
		bool preservesInputs  =  ((iraNext & 0x30) == 0x30 && (iraNext & 0x0E) != 0);
		bool usesInputs       = (nf & DSPF_YRL) || (nf & DSPF_XSEL) ||
		                        ((nf & DSPF_ADRL) && !((nf & DSPF_SHFT0) && (nf & DSPF_SHFT1)));
		bool inputsObserved = writesInputs && preservesInputs && usesInputs;

		this->mpAlive[step] = (otherWrites || sftObserved || inputsObserved) ? 1 : 0;
	}

	// The RAM access a step fires (MRT/MWT) is not served in that step: it
	// latches at the end and the next step completes it. If that next one were
	// skipped, the read would resolve late and the IWT that consumes it would read an
	// old value. So the successor stays alive no matter what.
	for(int step = 0; step < 128; step++)
	{
		if(this->mpFlags[step] & (DSPF_MRT | DSPF_MWT))
			this->mpAlive[(step + 1) & 0x7F] = 1;
	}
}

// --------------------------------------------------------------------------
// Effects DSP: execution of one complete pass (128 steps = 1 sample).
// Port of Mednafen's SS_SCSP_RunDSP. It takes MIXS (what the slots sent it
// in the previous sample) + EXTS (CDDA) + the sound RAM, and leaves the result in
// EFREG, which is then mixed into the output with EFSDL/EFPAN.
// --------------------------------------------------------------------------
template<bool WATCHED> void ScspEngine::_executeDsp()
{
	uint8_t* ram = this->ram;
	int maskRing = (0x2000 << this->dspRbl) - 1;
	int baseRing = this->dspRbp << 12;      // in 16-bit words
	bool optimize = this->dspOptimize;

	for(int step = 0; step < 128; step++)
	{
		if(optimize && !this->mpAlive[step]) continue;

		int f = this->mpFlags[step];
		int ira = this->mpIra[step];
		int addrWriteTemp = (this->mpTwa[step] + this->dspMdecCt) & 0x7F;
		int addrReadTemp = (this->mpTra[step] + this->dspMdecCt) & 0x7F;

		// --- INPUTS: where this step's input comes from ---
		if(ira & 0x20)
		{
			if(ira & 0x10)
			{
				// IRA 0x30/0x31 = EXTS (CDDA). 0x32-0x3F preserve INPUTS.
				if(!(ira & 0xE)) this->dspInputs = (this->dspExts[ira & 1] << 8) & 0xFFFFFF;
			}
			else this->dspInputs = (this->dspMixs[ira & 0xF] << 4) & 0xFFFFFF;
		}
		else this->dspInputs = this->dspMems[ira & 0x1F];

		int inputs = (this->dspInputs << 8) >> 8;      // sign-extended to 24 bits

		// --- Y: multiplicand, chosen by YSEL ---
		int ysel = this->mpYsel[step];
		int yInput;
		if(ysel == 0)      yInput = this->dspFrcReg;
		else if(ysel == 1) yInput = this->dspCoef[this->mpCra[step]];
		else if(ysel == 2) yInput = (this->dspYReg >> 11) & 0x1FFF;
		else                yInput = (this->dspYReg >> 4) & 0x0FFF;

		if(f & DSPF_YRL) this->dspYReg = inputs & 0xFFFFFF;

		// --- Shifter: shifts and saturates the adder output ---
		int shft0 = (f >> 7) & 1;
		int shft1 = (f >> 8) & 1;
		int outShifter = ((this->dspSftReg << 6) >> 6) << (shft0 ^ shft1);
		if(!shft1)
		{
			if(outShifter > 0x7FFFFF) outShifter = 0x7FFFFF;
			else if(outShifter < -0x800000) outShifter = 0x800000;
		}
		outShifter &= 0xFFFFFF;

		if(f & DSPF_FRCL)
			this->dspFrcReg = (shft0 & shft1) ? (outShifter & 0xFFF) : (outShifter >> 11);

		// --- Multiplier + adder -> SFT_REG ---
		int temp = (this->dspTemp[addrReadTemp] << 8) >> 8;   // sign-extended to 24 bits
		int xInput = (f & DSPF_XSEL) ? inputs : temp;
		// y is 13 bits signed; the product can exceed 32 bits, so
		// the shift is done with division (>> would truncate to 32 bits in JS).
		int32_t ySigned = static_cast<int32_t>(static_cast<uint32_t>(yInput) << 19) >> 19;
		int64_t product64 = static_cast<int64_t>(ySigned) * static_cast<int64_t>(xInput);
		// The multiplier's output is the product's bits from 12 up, so a negative product rounds down (the JS
		// Math.floor): / alone rounds toward zero and gave one more on every negative product (#29).
		int product = static_cast<int>((product64 - ((product64 < 0) ? 4095 : 0)) / 4096);

		int outSum = (f & DSPF_BSEL) ? this->dspSftReg : temp;
		if(f & DSPF_NEGB) outSum = -outSum;
		if(f & DSPF_ZERO) outSum = 0;

		this->dspSftReg = static_cast<int32_t>((static_cast<uint32_t>(product) + static_cast<uint32_t>(outSum)) & 0x3FFFFFF);

		// --- Writes of the shifter output ---
		if(f & DSPF_EWT) this->dspEfreg[this->mpEwa[step]] = (outShifter >> 8) & 0xFFFF;
		if(f & DSPF_TWT) this->dspTemp[addrWriteTemp] = outShifter;
		if(f & DSPF_IWT) this->dspMems[this->mpIwa[step]] = this->dspReadsValue;

		// --- The RAM access latched by the previous step is resolved ---
		if(this->dspReadsPending)
		{
			int addr = this->dspRwAddr;
			int raw = 0;
			// Above 0x40000 words there is no real RAM (it is 512 KB): it reads zero.
			if(!(addr & 0x40000))
			{
				int a = (addr << 1) & SCSP_RAM_MASK;
				raw = ((ram[a] << 8) | ram[a + 1]) & 0xFFFF;
			}
			this->dspReadsValue = (this->dspReadsPending == 2) ? ((raw << 8) & 0xFFFFFF)
			                                          : dspFloatAInteger(raw);
			this->dspReadsPending = 0;
		}
		else if(this->dspWritePending)
		{
			if(!(this->dspRwAddr & 0x40000))
			{
				int a = (this->dspRwAddr << 1) & SCSP_RAM_MASK;
				ram[a] = (this->dspWriteValue >> 8) & 0xFF;
				ram[a + 1] = this->dspWriteValue & 0xFF;
				// In bytes: the ring's start and its length.
				if constexpr(WATCHED) this->bus->ringWatch->dspWrote(a, baseRing << 1, (maskRing + 1) << 1, this->reg + 0x800);
			}
			this->dspWritePending = false;
		}

		// --- Address for the next RAM access ---
		int addr = this->dspMadrs[this->mpMasa[step]];
		if(f & DSPF_NXADDR) addr = (addr + 1) & 0xFFFF;
		if(f & DSPF_ADRGB)  addr = (addr + ((this->dspAdrsReg << 20) >> 20)) & 0xFFFF;
		if(!(f & DSPF_TABLE))
		{
			// Without TABLE the address wraps inside the effects ring buffer.
			addr = (addr + this->dspMdecCt) & 0xFFFF;
			addr &= maskRing;
		}
		this->dspRwAddr = (addr + baseRing) & 0x7FFFF;
		if(SystemBus::alertHook && (f & (DSPF_MRT | DSPF_MWT)) && this->dspRwAddr >= 0x40000)
			SystemBus::alertHook("sound-ram-overrun", this->dspRwAddr * 2, 2, "the SCSP's DSP addresses past sound RAM's 512 KB");

		if(f & DSPF_MRT) this->dspReadsPending = (f & DSPF_NOFL) ? 2 : 1;
		if(f & DSPF_MWT)
		{
			this->dspWritePending = true;
			this->dspWriteValue = (f & DSPF_NOFL) ? ((outShifter >> 8) & 0xFFFF)
			                                   : integerADspFloat(outShifter);
		}

		if(f & DSPF_ADRL)
		{
			this->dspAdrsReg = ((shft0 & shft1) ? (outShifter >> 12) : ((inputs >> 16) & 0xFFF)) & 0xFFF;
		}
	}

	// MDEC_CT rotates the ring buffer: one position per sample.
	if(!this->dspMdecCt) this->dspMdecCt = (0x2000 << this->dspRbl);
	this->dspMdecCt--;
}

// Copies EFREG to the registers ($EC0) so the 68000 can read the DSP
// output. Done once per block, not per sample.
// ==== chunk scsp_04 ====
void ScspEngine::_mirrorEfreg()
{
	for(int i = 0; i < 16; i++)
	{
		const int32_t v = this->dspEfreg[i];
		this->reg[0xEC0 + i * 2] = (v >> 8) & 0xFF;
		this->reg[0xEC1 + i * 2] = v & 0xFF;
	}
}

	// --------------------------------------------------------------------------
	// CDDA: audio from the CD tracks. The CD delivers 2352-byte sectors of
	// 16-bit stereo little-endian PCM, which enter the SCSP through EXTS0/EXTS1.
	// bus.js wires it (_cdDriveStep -> scspEngine.receiveCdda) for each sector of an
	// audio track. The pace is set by the CD clock, not by backpressure: it is
	// 75 sectors/s * 2352 B = 176400 B/s, exactly what _readCdda() consumes
	// at 44100 Hz stereo. The hardware does not ask either: the CD block sends continuous
	// serial digital audio to the SCSP.
	// --------------------------------------------------------------------------
	// A stream that starts with the ring empty waits CDDA_PREROLL_SAMPLES before the external input reads it
	// (#57). The sectors arrive from cdTick, which the headless runs once per scheduler segment, and a segment
	// ends at the next event, a line's HBlank-IN at the latest while the CPU runs (263 lines to 735.7 samples a
	// frame: 2.8 samples), so each sector lands up to that much after its time. Read from its first sample, a
	// stream had no slack, and a sector later than the one before left the input empty: zeros in the middle of
	// the track (cheviman/saturn-fullset#108's repeat and its play after a pause: 2 samples). 16 samples is more than any segment's
	// lateness, and less than a sector (588), so a stream whose drive stops for a sector, as a repeat does when
	// it goes back to its start, is heard with that sector's silence before it and not in its middle.
	//? The console's delay from the drive to the DAC isn't known: this one is the emulator's.
	static constexpr int CDDA_PREROLL_SAMPLES = 16;

	void ScspEngine::receiveCdda(const uint8_t* sector)
	{
		uint8_t* buf = this->cddaBuf;
		if(this->cddaRemaining == 0) this->cddaPreroll = CDDA_PREROLL_SAMPLES;
		std::memcpy(buf + this->cddaNextEnt, sector, 2352);

		if(static_cast<int>(sizeof(this->cddaBuf)) - this->cddaNextEnt <= 2352) this->cddaNextEnt = 0;
		else this->cddaNextEnt += 2352;

		this->cddaRemaining += 2352;
		if(this->cddaRemaining > static_cast<int>(sizeof(this->cddaBuf))) this->cddaRemaining = static_cast<int>(sizeof(this->cddaBuf));   // overrun
	}

	// Takes one stereo sample from the CDDA buffer and leaves it in EXTS.
	void ScspEngine::_readCdda()
	{
		uint8_t* buf = this->cddaBuf;
		int pos = this->cddaNextEnt - this->cddaRemaining;
		if(pos < 0) pos += static_cast<int>(sizeof(this->cddaBuf));

		this->dspExts[0] = ((buf[pos + 1] << 8) | buf[pos]) & 0xFFFF;
		this->dspExts[1] = ((buf[pos + 3] << 8) | buf[pos + 2]) & 0xFFFF;

		this->cddaRemaining -= 4;
		if(this->cddaRemaining < 0) this->cddaRemaining = 0;
	}

	// CDDA bytes pending playback. An observation window for the tests:
	// the emulator does not use it and has no reason to (the CD does not regulate its pace against the SCSP,
	// the clock paces it). It is not an unconnected piece.
	int ScspEngine::cddaPending()
	{
		return this->cddaRemaining;
	}

	// --------------------------------------------------------------------------
	// Generates `n` stereo samples (44100 Hz) and pushes them into the ring buffer.
	// Order per sample (the same as Mednafen's SS_SCSP_RunSample):
	//   1. runs the DSP, which consumes the MIXS of the previous sample -> EFREG
	//   2. clears MIXS
	//   3. walks the 32 slots: PCM + envelope + LFO -> direct output and MIXS
	//   4. mixes the effects output (EFREG + EXTS) with EFSDL/EFPAN
	//   5. applies the master volume
	// --------------------------------------------------------------------------
	void ScspEngine::advance(int n)
	{
		uint8_t* ram = this->ram;
		ScspSlot* slots = this->slots;
		int16_t* stack = this->soundStack;
		int16_t* outputSlot = this->outputSlot;

		// Check once per block whether the DSP microprogram changed.
		this->_syncDsp();

		// $402: RBL (length of the effects ring buffer) / RBP (its base address).
		const int w402 = this->_word(0x402);
		this->dspRbl = (w402 >> 7) & 3;
		this->dspRbp = w402 & 0x7F;

		// Master volume (register $400: MEM4MB/DAC18B/VER/MVOL). MVOL in bits 0-3.
		// ONLY MVOL is used from that register. The other three fields, and why:
		//? MEM4MB (bit 9): picks the size of the sound DRAM. With 0 it is 1 Mbit and the
		//? memory sits at 000000H-01FFFFH (128 KB); with 1 it is
		//? 4 Mbit and you get the 512 KB we ALWAYS provide. It is not modeled: the BIOS sets it
		//? to 1 before downloading the driver because that is a requirement: MEM4MB must be 1
		//? and DAC18B must be 0 before anything is downloaded. So
		//? the MEM4MB=0 case does not happen; but if some disc left it at 0, the hardware
		//? would mirror every 128 KB and we would not.
		//? DAC18B (bit 8): width of the interface to the external DAC (18 bits vs 16). It is not
		//? observable from inside -it does not change the mix, only the wiring, and the Saturn
		//? carries a 16-bit DAC with this bit at 0-, so there is
		//? nothing to emulate.
		//? VER[3:0] (bits 4-7, R): chip version number. We return 0 because the value the
		//? Saturn's SCSP carries is not published, and it is not made up.
		const int mvol = this->reg[0x401] & 0xF;
		const int mvolShift = 0xF - mvol;

		const bool activeDsp = this->activeDsp;
		// It is only worth walking the effects bus if there is something that can sound through it.
		const bool hasEffects = activeDsp || this->cddaRemaining > 0;
		const bool ringWatched = this->bus->ringWatch != nullptr;   // #328

		for(int m = 0; m < n; m++)
		{
			int mixLeft = 0, mixRight = 0;

			// --- EXTS: external digital input (CDDA) ---
			// A starting stream waits its pre-roll first (receiveCdda, #57).
			if(this->cddaRemaining > 0 && this->cddaPreroll > 0) { this->cddaPreroll--; this->dspExts[0] = 0; this->dspExts[1] = 0; }
			else if(this->cddaRemaining > 0) this->_readCdda();
			else { this->dspExts[0] = 0; this->dspExts[1] = 0; }

			// --- Effects DSP ---
			// MIXS is fed only while a microprogram is loaded, and a CPU read of $E80 with none returns 0:
			// what the console reads (26-11-2026, US Model 2, sdk/tests/scsp_envelope 0.2.0: slot 0 sent
			// to MIXS 0 at IMXL 7H with the program cleared, MIXS 0 read 0 through a whole 0.5 s at full
			// level, cheviman/saturn-fullset#202). //? Whether the chip's MIXS reads the slots' sum while a program runs is not
			// measured.
			if(activeDsp)
			{
				if(ringWatched) this->_executeDsp<true>();
				else this->_executeDsp<false>();
				std::fill(this->dspMixs, this->dspMixs + 0x10, 0);
			}

			for(int i = 0; i < 32; i++)
			{
				ScspSlot* s = &slots[i];

				// --- the slot's LFO and noise oscillator: this sample's outputs, then a step ---
				// Each slot's LFO runs on its own: LFORE resets it and LFOF sets its rate (p. 76-77); nothing in the
				// manual stops it while the slot is off or while ALFOS and PLFOS are 0, so it runs then too (before
				// #100 it stood still with the depths at 0 and with the slot off). The noise oscillator steps every
				// sample: it is the SSCTL=01B source and the LFO's noise wave, which LFORE and LFOF don't reach
				// (p. 36-37, Figure 4.9).
				//? Whether a key on restarts the LFO isn't in the manual: here it doesn't.
				//? Neither the width nor the polynomial of the noise oscillator is published: the generator is our
				//? own (a 32-bit xorshift seeded per slot), white noise with no audible period, not the chip's
				//? sequence. ALFO's noise is its low byte, PLFO's the same byte signed.
				const int posLfo = s->lfopos << SCSP_LFO_OUT_SHIFT;
				const uint32_t noiseNow = static_cast<uint32_t>(s->noise);
				{
					uint32_t x = noiseNow;
					x ^= x << 13;
					x ^= x >> 17;
					x ^= x << 5;
					s->noise = static_cast<int32_t>(x);
				}
				if(!s->lfore && ++s->lfotick >= s->lfodiv)
				{
					s->lfotick = 0;
					s->lfopos = (s->lfopos + 1) & (SCSP_LFO_STEPS - 1);
				}

				if(s->egOff) continue;   // slot off (released to 3FFH)

				// LFO paths: vibrato (FMS) and/or tremolo (EMS). With both
				// sensitivities at 0 the LFO touches nothing and is not evaluated.
				const bool withFm = s->lfofms != MUTE_LEVEL;
				const bool withEm = s->lfoems != MUTE_LEVEL;

				// --- FM modulation between slots (MDL/MDXSL/MDYSL) ---
				// Averages the output of two slots from the previous generation and adds it to the
				// read index, that is, it warps the phase with another wave. The average is
				// exactly the hardware's: with XD the data input into X and YD the data input
				// into Y, the averaging block outputs
				// ZD = (XD + YD) / 2.
				//
				// MDL FROM 0 TO 4 DOES NOT MODULATE. The modulation rate according to the
				// register value is +-n(pi), per MDL value:
				//     MDL   0~4    5     6     7    8   9  A  B  C   D   E   F
				//     rate   0    1/16  1/8  1/4  1/2  1  2  4  8  16  32  64
				// so the first five values share the same entry and are worth
				// ZERO. The shift >> (0xF - mdl) reproduces the progression above exactly
				// -each step doubles-, but the cutoff was at `if(s.mdl)`, so
				// MDL = 1, 2, 3 and 4 modulated a tiny bit instead of nothing.
				//
				// The source is the slot MDXSL/MDYSL's low 5 bits name relative to this one, from the generation
				// Table 4.16 gives the value (p. 65): 1CH-3BH its latest output (stack[32 + m]), the rest the one
				// before (stack[m]). (Before #100 the generation bit was dropped and every read took the older
				// one.) The shift is cut to its 10 valid address bits: past 1K words it goes back to 0 (p. 68).
				//? "Latest" is the previous sample's output for every modulator here; on the chip it may be this
				//? sample's for one processed just before the carrier: #113.
				int offsetFm = 0;
				if(s->mdl > 4)
				{
					const int xd = stack[((s->mdx + SCSP_MDSL_LATEST_BIAS) & SCSP_MDSL_GENERATION) + ((s->mdx + i) & 0x1F)];
					const int yd = stack[((s->mdy + SCSP_MDSL_LATEST_BIAS) & SCSP_MDSL_GENERATION) + ((s->mdy + i) & 0x1F)];
					offsetFm = ((xd + yd) / 2) | 0;
					offsetFm >>= (0xF - s->mdl);
					offsetFm %= SCSP_FM_SHIFT_WRAP;
					//? The remainder keeps the shift's sign: a sign and 10 bits. The manual says only that past 1K
					//? words the shift goes back to 0 (p. 68); for 8-bit data "words" is taken as samples.
				}
				
				// --- sample read: PCM from sound RAM, interpolated, or internal data ---
				// Both formats come out at 16-bit scale (SCSP_PCM8_TO_16, scsp.h). The phase counter's integer part
				// (plus the FM shift) is the sample's address and its fraction the interpolator's weight
				// (SCSP_INTERP_FRAC_BITS, scsp.h): the slot reads the sample there and the next one, and its output
				// is the line between them at the fraction (p. 11, p. 56: OP3 reads, OP4 interpolates). Before #54
				// only the first was read and the fraction dropped, so a sample played off its rate stepped.
				//? The next sample is the one at the next address, read as memory holds it: past the last sample
				//? of a loop it is LEA's own data, not LSA's. The manual leaves that seam to the program: for normal
				//? and reverse loops, place the same value at SA+LSA and SA+LEA (p. 38), and for the alternating
				//? loop, which turns at both ends, that copy is not required (p. 52), which says to build the loop
				//? data by copying LSA data into LEA. Read across LEA that copy is what makes the line between the
				//? last loop sample and the first one; with no copy the chip would have no reason to ask for it.
				//? In reverse (LPCTL 2, 3) the pair is the same two samples around the phase: the line between
				//? them doesn't depend on the direction it is walked; the chip's order isn't published.
				const uint32_t phase = static_cast<uint32_t>(s->fcnt);
				const int idx = static_cast<int>(phase >> SCSP_FREQ_LB) + offsetFm;
				const int frac = static_cast<int>((phase & ((1u << SCSP_FREQ_LB) - 1)) >> (SCSP_FREQ_LB - SCSP_INTERP_FRAC_BITS));
				const int maskSign = s->pcm8b ? 0x80 : 0x8000;
				// One sample of the slot's memory data at `at` samples from SA, SBCTL applied, at 16-bit scale.
				const auto readMemory = [&](int at) -> int
				{
					int raw;
					if(s->pcm8b)
					{
						// 8 bits signed, byte addressing.
						raw = ram[(s->sa + at) & SCSP_RAM_MASK];
					}
					else
					{
						// 16 bits signed, big-endian (high byte first).
						const int a = ((s->sa & ~1) + at * 2) & SCSP_RAM_MASK;
						raw = (ram[a] << 8) | ram[a + 1];
					}
					// SBCTL: source bit inversion. SBCTL0 inverts all but the sign bit of the
					// source waveform data. SBCTL1 inverts the sign bit of the source
					// waveform data (p. 36, Table 4.11).
					//? The manual names the "source wave form data", the memory's: here only that is inverted, not the
					//? noise nor the zeros of SSCTL 01B and 10B (before #100 the noise was inverted too).
					if(s->sbctl & 1) raw ^= maskSign - 1;   // everything but the sign
					if(s->sbctl & 2) raw ^= maskSign;       // the sign bit
					// Sign extension according to the format.
					return s->pcm8b ? static_cast<int32_t>(static_cast<int8_t>(raw)) * (1 << SCSP_PCM8_TO_16)
						: static_cast<int32_t>(static_cast<int16_t>(raw));
				};
				int out;
				if(s->ssctl == 1)
				{
					// SSCTL = 01B: internally generated data (noise), the slot's LFO noise oscillator (p. 36-37):
					// the LFO's parameters have no effect on it, it runs free at one new value a sample.
					//? Whether the noise goes through the interpolator isn't in the manual: it is a new value every
					//? sample, with no second sample at the phase to weigh, so it is taken as it is.
					out = s->pcm8b ? static_cast<int32_t>(static_cast<int8_t>(noiseNow & 0xFF)) * (1 << SCSP_PCM8_TO_16)
						: static_cast<int32_t>(static_cast<int16_t>(noiseNow & 0xFFFF));
				}
				else if(s->ssctl >= 2)
				{
					// SSCTL = 10B: internally generated data, all 0 (p. 37, Table 4.12). The slot runs as any
					// other, its envelope included; only its data is 0. (Before #100 it skipped the slot, so its
					// envelope stood still and it never ended.) //? 11B "cannot be used": taken as 10B.
					out = 0;
				}
				else
				{
					// The line from this sample to the next at the fraction, rounded down as an arithmetic shift drops
					// the low bits. At a fraction of 0 the next sample weighs nothing and is not read.
					//? The interpolator's rounding isn't published: rounded down.
					const int here = readMemory(idx);
					out = frac ? here + (((readMemory(idx + 1) - here) * frac) >> SCSP_INTERP_FRAC_BITS) : here;
				}

				// --- envelope ---
				// The EG attenuation, the TL and the ALFO all live in the same
				// 10-bit logarithmic domain (see EG_DB_LSB). Here the EG and the
				// ALFO are added in dB and the TL is applied as an already converted gain
				// (multiplying gains == adding attenuations).
				int att = s->att;
				// EGHOLD: when this bit is 1B, the value during attack is held at
				// 000H. The counter still keeps running at the AR pace,
				// which is what sets how long the hold lasts (the time the EG holds
				// 000H is determined by the value of AR).
				if(s->eghold && s->ecurp == PHASE_ATTACK) att = 0;
				// Tremolo: it is a mix into the EG, that is, it is
				// ADDED to the attenuation (it never amplifies). ALFOS is the depth:
				// 7 -> 24 dB, which is the whole 256 LSB of ALFO[7:0]; each step
				// of ALFOS downward halves it (12/6/3/1.5/0.8/0.4 dB), that
				// is ALFO[7:0] >> (7 - ALFOS). The +1 makes the top of the wave
				// (FFH) reach the exact table value instead of falling 1 LSB
				// short. The LFO waves are 10 bits, so they are trimmed to the
				// 8 of ALFO.
				if(withEm)
				{
					const int alfo = (s->lfoemw == SCSP_LFO_NOISE) ? static_cast<int>(noiseNow & 0xFF)
						: (LFO_WAVES_E[s->lfoemw][posLfo] >> SCSP_LFO_OUT_SHIFT);
					att += (alfo + 1) >> s->lfoems;
				}
				// The EG alone already reaches 3FFH and the ALFO adds up to 256 more LSB, so
				// the sum is clamped to the hardware maximum (3FFH).
				//? Mutation testing does not catch it, and that is on purpose: today removing this
				//? clamp does not change a single sample, because the gain at 3FFH is already
				//? 0 and an index out of the table gives undefined -> (NaN >> 10) = 0, that
				//? is, the same silence by accident. It stays anyway because it is
				//? the hardware's limit and because the accident breaks on its own: if the volume
				//? chain moved to floating point, that NaN would go straight into the audio
				//? buffer and nothing would come out anymore.
				if(att > SCSP_ENV_MASK) att = SCSP_ENV_MASK;

				int env = (TABLE_EG_GAIN[att] * s->tl) >> 10;
				// SDIR: when this bit is 1B, the sound data is output without
				// having been scaled by EG, TL, ALFO, etc.
				if(s->sdir) env = SCSP_ENV_LEN;
				s->env = env;

				int output16 = 0;
				if(out != 0 && env > 0)
				{
					const int v = out * env;
					// Slot sample at 16-bit scale (post envelope, pre pan): `out` is at 16-bit scale for both formats.
					output16 = v >> SCSP_ENV_HB;

					// Send to the DSP (MIXS) according to ISEL/OMXL.
					if(activeDsp && s->imxl != MUTE_LEVEL)
					{
						this->dspMixs[s->isel] =
							(this->dspMixs[s->isel] + ((output16 << 4) >> s->imxl)) & 0xFFFFF;
					}

					// DIRECT OUTPUT, and ONLY through DISDL/DIPAN. A slot has exactly two
					// paths to the DAC and this is one; the other is ISEL/IMXL -> MIXS -> DSP ->
					// EFREG, which is mixed further down with the EFSDL/EFPAN of the corresponding
					// slot 0-15.
					//
					// THERE WAS A THIRD PATH HERE THAT THE HARDWARE DOES NOT HAVE (removed on
					// 27-07-2026): "if DISDL is muted, use EFSDL as if it were the slot's direct
					// level". It came from Yabause, which does not emulate the DSP. The hardware
					// says otherwise: the DSP's output stage sets how loud (EFSDL) and where
					// in the stereo field (EFPAN) the signals from the DSP's EFREG and from
					// EXTS come out.
					// So EFSDL/EFPAN are the level of the output OF THE DSP and of the
					// external input, never of the raw output of a
					// slot.
					//
					// And that a slot with DISDL = 0 and IMXL = 0 does not sound is not a side effect:
					// it is what the hardware defines, each value in its own register:
					// "DISDL 0 -> -inf (not sent)" and "IMXL 0 -> -MAX (does not
					// mix)". A slot like that is muted ON PURPOSE, and the typical use is the
					// FM MODULATOR: its output is consumed through the sound stack (SOUS) to
					// warp the carrier's phase, and it never goes to the DAC (that is how
					// the FM algorithm connections are wired).
					//
					// THE SHORTCUT WAS REMOVED (second attempt, 28-07-2026), and this time in isolation.
					//
					// The first attempt was on 27-07 and Sega Rally lost effects in the
					// menus, so it came back. But that attempt went together with the WHOLE SCSP
					// batch, and later the real culprit showed up: the GENERATION of the sound
					// stack for FM, which had been implemented as a fixed offset per
					// slot when it actually goes with a ring of 64 (see the MDXSL note in
					// _decodeSlot). With the FM reverted the effects came back.
					//
					// Two sources say this shortcut does not exist, not one:
					//  - The hardware's register definitions: EFSDL/EFPAN are the level of EFREG and EXTS,
					//    and DISDL 0 = "-inf (not sent)".
					//  - MAME (src/devices/sound/scsp.cpp): the slot goes to the direct mix ONLY through
					//    DISDL/DIPAN, and EFSDL/EFPAN is applied in a separate loop, only to
					//    EFREG[i]. A slot's raw PCM never comes out through its EFSDL.
					// And measured with diag/scsp-shortcut-why.mjs (with the fields already fixed):
					// **no Rally slot depends on this shortcut** in 3,000 frames with
					// input. The "5 of 32" that had been reported came from a probe that looked at
					// fields deleted by the gains refactor.
					// `v` is (sample x envelope), so it carries SCSP_ENV_HB extra fractional
					// bits (8-bit PCM comes in already at 16-bit scale, SCSP_PCM8_TO_16).
					// It is normalized to a signed 16-bit sample and then the
					// 15-bit gain is applied: Math.imul(+-32768, 32768) = +-2^30, comfortably within range.
					const int v16 = v >> SCSP_ENV_HB;
					if(s->directGainLeft) mixLeft += (static_cast<int32_t>(static_cast<uint32_t>(v16) * static_cast<uint32_t>(s->directGainLeft)) >> 15);
					if(s->directGainRight) mixRight += (static_cast<int32_t>(static_cast<uint32_t>(v16) * static_cast<uint32_t>(s->directGainRight)) >> 15);
				}
// ==== chunk scsp_05 ====
			// The slot output is recorded for the sound stack (SOUS). STWINH:
			// when this bit equals 1B, the write of the slot output to the
			// sound stack (SOUS) is prohibited, so in that case the slot leaves in
			// its place in the stack whatever was already there. The stack is rotated at the end of
			// the sample, once all 32 have gone by (see below).
			outputSlot[i] = s->stwinh ? stack[i + 32] : output16;

			// --- phase advance (with vibrato, loop and end of sample) ---
			if(withFm)
			{
				// The vibrato shifts the phase before the normal step is added. The
				// shift by fsft scales the modulation according to the octave.
				// PLFO is 8 bits (p. 78): the wave is cut to them and the scale kept (<< SCSP_LFO_OUT_SHIFT), so
				// its depth is Table 4.24's (p. 79). (Before #100 the 10-bit wave went in whole.)
				const int plfo = (s->lfofmw == SCSP_LFO_NOISE) ? static_cast<int>(static_cast<int8_t>(noiseNow & 0xFF))
					: (LFO_WAVES_F[s->lfofmw][posLfo] >> SCSP_LFO_OUT_SHIFT);
				const int mod = (plfo * (1 << SCSP_LFO_OUT_SHIFT) * (1 << (s->lfofms - 7))) >> (s->fsft + 1);
				s->fcnt = static_cast<int32_t>(static_cast<uint32_t>(s->fcnt) + static_cast<uint32_t>(mod));
			}
			// In reverse (LPCTL 2/3) the phase goes down; see _limitPhase.
			if(s->dirRev) s->fcnt = static_cast<int32_t>(static_cast<uint32_t>(s->fcnt) - static_cast<uint32_t>(s->finc));
			else         s->fcnt = static_cast<int32_t>(static_cast<uint32_t>(s->fcnt) + static_cast<uint32_t>(s->finc));
			if(!_limitPhase(s)) continue;   // LPCTL = 0: the sample is over

			// --- envelope advance ---
			this->_egAdvance(s);
		}

		// The envelope's ticks count samples (_egSteps).
		this->egCounter++;

		// --- sound stack (SOUS): the current generation becomes the previous one ---
		// It is done after walking the 32 slots so that all of them have read the
		// same previous generation (if it rotated inside the loop, slot i
		// would see slots < i already rotated). The slots that are off leave 0, which is
		// what is right: they are not sounding.
		for(int i = 0; i < 32; i++)
		{
			stack[i] = stack[i + 32];
			stack[i + 32] = outputSlot[i];
			outputSlot[i] = 0;
		}

		// --- effects bus: EFREG[0..15] + EXTS[0..1] ---
		// Each one uses the EFSDL/EFPAN of the slot with the same number (0-15 are the
		// 16 DSP outputs; 16 and 17 are the external inputs / CDDA).
		if(hasEffects)
		{
			for(int i = 0; i < 18; i++)
			{
				const ScspSlot& s = slots[i];
				if(!s.gainEfLeft && !s.gainEfRight) continue;

				const int raw = (i < 16) ? dspEfreg[i] : dspExts[i - 16];
				const int v = static_cast<int32_t>(static_cast<int16_t>(raw));      // sign-extended to 16 bits
				if(v == 0) continue;

				if(s.gainEfLeft) mixLeft += static_cast<int32_t>(static_cast<uint32_t>(v) * static_cast<uint32_t>(s.gainEfLeft)) >> 15;
				if(s.gainEfRight) mixRight += static_cast<int32_t>(static_cast<uint32_t>(v) * static_cast<uint32_t>(s.gainEfRight)) >> 15;
			}
		}

		// Apply the master volume and normalize to [-1, 1].
		mixLeft >>= mvolShift;
		mixRight >>= mvolShift;
		_push(mixLeft / 32768.0f, mixRight / 32768.0f);
	}

	if(activeDsp) _mirrorEfreg();
	_mirrorSous();
}

// Copies the sound stack to the SOUS registers ($600) so the 68000 can
// read the slots' output. $600-$63E is GENERATION A (the
// current generation) and $640-$67E GENERATION B (the previous one); together they
// form a 64-word ring buffer that holds two generations of sampling data.
// Like EFREG, it is mirrored once per block and not per sample.
void ScspEngine::_mirrorSous()
{
	for(int i = 0; i < 32; i++)
	{
		const int a = this->soundStack[i + 32] & 0xFFFF;    // current generation
		this->reg[0x600 + i * 2] = (a >> 8) & 0xFF;
		this->reg[0x601 + i * 2] = a & 0xFF;
		const int b = this->soundStack[i] & 0xFFFF;         // previous generation
		this->reg[0x640 + i * 2] = (b >> 8) & 0xFF;
		this->reg[0x641 + i * 2] = b & 0xFF;
	}
}

// Pushes a stereo sample into the ring buffer (drops the oldest if it fills up).
void ScspEngine::_push(float l, float r)
{
	this->bufLeft[this->writePos] = l;
	this->bufRight[this->writePos] = r;
	this->writePos = (this->writePos + 1) % this->CAP;
	this->pushed++;
	if(this->count < this->CAP) this->count++;
	else this->posRead = (this->posRead + 1) % this->CAP;   // buffer full: overwrite the oldest
}

// Stereo samples available to consume.
int ScspEngine::samplesAvailable()
{
	return this->count;
}

// Dumps up to `n` samples into the pair of output arrays (Float32, [-1,1]).
// Fills with silence on underrun. Returns how many real samples
// were delivered (the rest are zeros). Meant for the Web Audio callback.
int ScspEngine::readAudio(float* outputLeft, float* outputRight, int n)
{
	int delivered = 0;
	for(int i = 0; i < n; i++)
	{
		if(this->count > 0)
		{
			outputLeft[i] = this->bufLeft[this->posRead];
			outputRight[i] = this->bufRight[this->posRead];
			this->posRead = (this->posRead + 1) % this->CAP;
			this->count--;
			delivered++;
		}
		else
		{
			outputLeft[i] = 0.0f;
			outputRight[i] = 0.0f;
		}
	}
	return delivered;
}

// Empties the ring into an Output for the engine that replaces this one (#256): a SYSRES or a clock change deletes
// this engine, and the samples it made since the frame's drain are --audio's all the same.
//ok, 21-12-2026
ScspEngine::Output ScspEngine::takeOutput()
{
	Output out;
	out.left.resize(this->count);
	out.right.resize(this->count);
	this->readAudio(out.left.data(), out.right.data(), this->count);
	out.pushed = this->pushed;
	return out;
}

// Puts the samples of the engine this one replaces in its ring, and goes on from its count (#256). On an empty ring,
// so they come before any of its own: a new engine's, or one after reset(), which empties it.
//ok, 21-12-2026
void ScspEngine::putOutput(const Output& from)
{
	for(size_t i = 0; i < from.left.size(); i++) this->_push(from.left[i], from.right[i]);
	this->pushed = from.pushed;
}

}
