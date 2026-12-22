/**
 *    Name:         scsp.h
 *    Description:  Sega Saturn SCSP (Sound Control and Synthesis Processor); a line-for-line port of htmlsaturn's scsp.js.
 *    Version:      0.4.5
 *    Created:      16-11-2026
 *    Modified:     22-12-2026 (#328: the DSP's pass with the ring's watch and without it),
 *                  21-12-2026 (#256: the samples not drained go over to the next engine)
 *    Author:       Sebastian Toyos
 */

#pragma once

#include <cstdint>
#include <array>
#include <vector>
#include <string>
#include <functional>
#include <memory>

namespace saturn {

class StateIo;   // machine/state_io.h: the save state's walk (#91)

// Forward declarations
class SystemBus;
class Sh2;
class Scheduler;
class ScuDspEngine;
class Vdp1;
class Vdp2;
class CdReader;
class Cartridge;
class M68k;
class M68kCore;

// --- Constants ---
static constexpr int SCSP_FREQ     = 44100;
static constexpr int SCSP_FREQ_LB  = 10;
static constexpr int SCSP_ENV_LB   = 10;
static constexpr int SCSP_ENV_HB   = 10;
static constexpr int SCSP_ENV_LEN  = 1 << SCSP_ENV_HB;         // 1024
static constexpr int SCSP_ENV_MASK = SCSP_ENV_LEN - 1;         // 0x3FF
// The envelope as the console runs it (docs/decisions.md, 26-11-2026, cheviman/saturn-fullset#202): the 10-bit attenuation moves a step at
// each of the rate's ticks; the attack starts at 280H and takes (att >> 4) + 1 a step.
static constexpr int SCSP_EG_ATTACK_START = 0x280;
static constexpr int SCSP_EG_ATTACK_SHIFT = 4;
static constexpr int SCSP_RAM_MASK = 0x7FFFF;

static constexpr int SCSP_LFO_HB   = 10;
static constexpr int SCSP_LFO_LEN  = 1 << SCSP_LFO_HB;         // 1024
static constexpr int SCSP_LFO_MASK = SCSP_LFO_LEN - 1;         // 0x3FF
// The LFO's output is 8 bits wide, ALFO[7:0] and PLFO[7:0] (ST-077-R2 p. 78): the 10-bit waves are cut to it.
static constexpr int SCSP_LFO_OUT_SHIFT = SCSP_LFO_HB - 8;
// The LFO steps through its 256 positions one every TABLE_LFO_DIV[LFOF] samples (Table 4.21, p. 77).
static constexpr int SCSP_LFO_STEPS = 256;
// ALFOWS and PLFOWS 0-2 are a sawtooth, a square and a triangle; 3 is noise (p. 78, Tables 4.22 and 4.23).
static constexpr int SCSP_LFO_TABLE_WAVES = 3;
static constexpr int SCSP_LFO_NOISE = 3;
// MDXSL and MDYSL from 1CH to 3BH read the modulator's latest output, the rest one sample before (p. 46 and p. 65,
// Table 4.16): adding 4 puts the latest ones at 20H-3FH, so bit 5 of the sum picks the stack's generation.
static constexpr int SCSP_MDSL_LATEST_BIAS = 0x20 - 0x1C;
static constexpr int SCSP_MDSL_GENERATION = 0x20;
// The FM shift has 10 valid address bits: past 1K words it goes back to 0 (p. 68, "Concerning Clipping Process").
static constexpr int SCSP_FM_SHIFT_WRAP = 1 << 10;
// The interpolator: the sound source block is "44.1KHz fixed, primary interpolation" (ST-077-R2 p. 11), the block
// diagram's Interpolator "interpolates the wave form data" (p. 15) and it runs in OP4, after the read (p. 56, Figure
// 4.30). A slot's sample is the line between the two samples around the phase, weighted by the phase's fraction.
//? Which bits of the fraction the chip's interpolator keeps is not in the manual: all of the phase counter's
//? SCSP_FREQ_LB, the resolution FNS has at OCT 0 (p. 73), so a step the registers can name lands on its own weight.
static constexpr int SCSP_INTERP_FRAC_BITS = SCSP_FREQ_LB;
static constexpr int SCSP_INTERP_FRAC_MASK = (1 << SCSP_INTERP_FRAC_BITS) - 1;
// An 8-bit sample goes into the interpolator as the high byte of a 16-bit one, so both formats are interpolated and
// leveled at the same scale. //? The manual gives only "8Bit PCM data 2'S complement" (p. 37, Table 4.13): the scale
// is the engine's since htmlsaturn (the shift by SCSP_ENV_HB - 8 it replaces gave the same level).
static constexpr int SCSP_PCM8_TO_16 = 8;

static constexpr int PHASE_ATTACK  = 0;
static constexpr int PHASE_DECAY   = 1;
static constexpr int PHASE_SUSTAIN = 2;
static constexpr int PHASE_RELEASE = 3;

static constexpr int MUTE_LEVEL = 31;

static constexpr int DSPF_NXADDR = 1 << 0;
static constexpr int DSPF_ADRGB  = 1 << 1;
static constexpr int DSPF_NOFL   = 1 << 2;
static constexpr int DSPF_BSEL   = 1 << 3;
static constexpr int DSPF_ZERO   = 1 << 4;
static constexpr int DSPF_NEGB   = 1 << 5;
static constexpr int DSPF_YRL    = 1 << 6;
static constexpr int DSPF_SHFT0  = 1 << 7;
static constexpr int DSPF_SHFT1  = 1 << 8;
static constexpr int DSPF_FRCL   = 1 << 9;
static constexpr int DSPF_ADRL   = 1 << 10;
static constexpr int DSPF_EWT    = 1 << 11;
static constexpr int DSPF_MRT    = 1 << 12;
static constexpr int DSPF_MWT    = 1 << 13;
static constexpr int DSPF_TABLE  = 1 << 14;
static constexpr int DSPF_IWT    = 1 << 15;
static constexpr int DSPF_XSEL   = 1 << 16;
static constexpr int DSPF_TWT    = 1 << 17;

static constexpr int DSPR_SFT   = 1 << 0;

static constexpr int DSPW_SFT   = 1 << 0;
static constexpr int DSPW_FRC   = 1 << 1;
static constexpr int DSPW_Y     = 1 << 2;
static constexpr int DSPW_ADRS  = 1 << 3;
static constexpr int DSPW_TEMP  = 1 << 4;
static constexpr int DSPW_MEMS  = 1 << 5;
static constexpr int DSPW_EFREG = 1 << 6;
static constexpr int DSPW_RAM   = 1 << 7;

static constexpr double EG_DB_LSB = 0.09375;

// Extern tables (defined in scsp.cpp)
extern int TABLE_EG_GAIN[SCSP_ENV_LEN];
extern int TL_TABLE[256];

extern int TABLE_LFO_SAWT_E[SCSP_LFO_LEN];
extern int TABLE_LFO_SQUA_E[SCSP_LFO_LEN];
extern int TABLE_LFO_TRI_E[SCSP_LFO_LEN];
extern int TABLE_LFO_SAWT_F[SCSP_LFO_LEN];
extern int TABLE_LFO_SQUA_F[SCSP_LFO_LEN];
extern int TABLE_LFO_TRI_F[SCSP_LFO_LEN];

extern int TABLE_LFO_DIV[32];

extern const int* LFO_WAVES_F[SCSP_LFO_TABLE_WAVES];
extern const int* LFO_WAVES_E[SCSP_LFO_TABLE_WAVES];

extern int DIRECT_GAIN[2];

// Helper functions
int _gainPan(int output, int sdl, int pan);
int dspFloatAInteger(int v);
int integerADspFloat(int v);

// Slot structure
// A slot, field for field as htmlsaturn's _newSlot (Yabause's slot_t): the fields derived from the
// registers plus the internal synthesis state. _newSlot gives the initial values.
struct ScspSlot {
	int32_t num;
	// --- derived from registers ---
	int32_t pcm8b, lpctl, ssctl, key;
	int32_t sbctl;                      // source bit inversion ($00 b10:9)
	int32_t eghold, lpslnk;             // attack hold ($08 b5) / loop start link ($0A b14)
	int32_t stwinh, sdir;               // inhibit SOUS ($0C b9) / direct output ($0C b8)
	int32_t sa, lsa, lea;               // addresses (lsa/lea in fixed point <<FREQ_LB)
	int32_t fsft, finc;                 // frequency shift and phase step
	int32_t ar, dr, sr, rr;             // attack/decay1/decay2(sustain)/release rates
	int32_t krs, dl, tl;                // KRS as written (0FH: off), DL (5 bits), total level
	int32_t oct, fns;                   // OCT (-8 to 7) and FNS, for the key rate scale
	// 16-bit linear gains (65535 = 0 dB, 0 = mute). See _gainPan().
	int32_t directGainLeft, directGainRight;   // DISDL/DIPAN: direct output of the slot to the DAC
	int32_t gainEfLeft, gainEfRight;           // EFSDL/EFPAN: level of EFREG/EXTS to the DAC
	int32_t isel, imxl;                 // destination and send level to the DSP (MIXS)
	int32_t mdl, mdx, mdy;              // FM modulation: level and source slots X/Y
	// --- LFO ---
	int32_t lfopos, lfodiv, lfotick;    // LFO position (0-255), samples a step (LFOF), samples into the step
	int32_t lfore;                      // LFORE ($12 b15): the LFO held at its start (p. 77)
	int32_t lfofmw, lfoemw;             // frequency / envelope waveform
	int32_t lfofms;                     // frequency modulation sensitivity
	int32_t lfoems;                     // envelope modulation sensitivity
	// --- internal synthesis state ---
	int32_t fcnt;                       // phase counter
	int32_t dirRev;                     // read direction: 0 = forward, 1 = in reverse
	int32_t noise;                      // noise oscillator state: the SSCTL=01B source and the LFO's noise (p. 36-37)
	int32_t att;                        // the EG's attenuation, 0 (the loudest) to 3FFH
	int32_t egOff;                      // 1: the slot is off (released to 3FFH)
	int32_t attackDone;                 // 1: the attack reached 0 at this sample; decay 1 starts at the next
	int32_t attackAcc;                  // the fast attacks' tick accumulator, 1/256 samples (_egAdvance)
	int32_t ecurp;                      // current EG phase (PHASE_*: $408's bits 6-5)
	int32_t env;                        // envelope multiplier (last sample)
};

class ScspEngine {
public:
	// The save state's walk (#91): every member that changes while the machine runs, saved and loaded in one order.
	void serialize(StateIo& s);
    SystemBus* bus;
    
    // Registers and RAM
    uint8_t* reg;      // SCSP registers (0x000-0xFFF)
    uint8_t* ram;      // sound RAM (512 KB)

    // Slots
    ScspSlot slots[32];

    // Stereo ring buffer. Silent from the start, as scsp.js's Float32Arrays were: the state saves it whole, entries
    // never written included (see cddaBuf).
    static constexpr int CAP = 16384;
    float bufLeft[CAP] = {};
    float bufRight[CAP] = {};
    int writePos;
    int posRead;
    int count;
    // Samples pushed since power-on (#61): drained every frame, the index in --audio's WAV of the next sample. Not
    // cleared by reset(), which the headless calls before its first frame. A SYSRES or a clock change builds a new
    // engine: the old one's samples not yet drained go over to it with its count (takeOutput, putOutput; #256), so
    // the WAV has them and the count goes on from them (#251).
    uint64_t pushed = 0;
    // What an engine that goes hands the next one (#256): the samples made and not yet drained, oldest first, and
    // the count of every sample made.
    struct Output
    {
        std::vector<float> left;
        std::vector<float> right;
        uint64_t pushed = 0;
    };
    // The three hooks are given the engine that calls them, and don't keep one of their own: a SYSRES builds the
    // engine anew and a clock change replaces it, and both carry the hooks over to the new one (#251). One that kept
    // the engine it was attached to went on reading the old one, freed, after a clock change.
    // Called when a slot keys on or off, past the guards that ignore a key on while the slot is on and a key off
    // while it is released (ST-077-R2 p. 35, Figure 4.8): only what the circuit does (--scsp-keys, #61).
    std::function<void(const ScspEngine& engine, int slot, bool on)> keyHook;
    // Called when a slot that sounds has its pitch ($10: OCT, FNS), its level ($0C: TL) or its place ($16: DISDL,
    // DIPAN) written, after the write (--scsp-keys's "set" lines, cheviman/saturn-fullset#203): what a song's pitch bends, fades and pans do
    // to a note while it plays. A slot sounds while it is keyed on, and released until its release ends (cheviman/saturn-fullset#208).
    std::function<void(const ScspEngine& engine, int slot)> setHook;
    // Called when a released slot stops sounding (--scsp-keys's "end" lines, cheviman/saturn-fullset#208): its release reaches 3FFH, its
    // one-pass sample passes LEA, or it is keyed off with its sample already past LEA.
    std::function<void(const ScspEngine& engine, int slot)> endHook;

    // Sound stack
    int16_t soundStack[64];
    int16_t outputSlot[32];

    // DSP state
    int32_t dspTemp[0x80];
    int32_t dspMems[0x20];
    int32_t dspCoef[64];
    int32_t dspMadrs[32];
    int32_t dspMixs[0x10];
    int32_t dspEfreg[0x10];
    int32_t dspExts[2];

    // Decoded microprogram. Zeroed until the first decode: a state saved before it carries these, and its load
    // checks the ones that index the DSP's register files (#131).
    uint8_t mpIra[128] = {};
    uint8_t mpIwa[128] = {};
    uint8_t mpEwa[128] = {};
    uint8_t mpMasa[128] = {};
    uint8_t mpCra[128] = {};
    uint8_t mpTwa[128] = {};
    uint8_t mpTra[128] = {};
    uint8_t mpYsel[128] = {};
    int32_t mpFlags[128] = {};
    uint8_t mpReads[128] = {};
    uint8_t mpWrites[128] = {};
    uint8_t mpAlive[128] = {};

    bool dspDirty;
    bool activeDsp;
    bool dspOptimize;

    // CDDA. Zeroed from the start, as scsp.js's Uint8Array was: the state saves it whole, sectors never written
    // included, and what the heap left there made two power-ons' states differ (debug_observe on Linux, #7).
    uint8_t cddaBuf[2 * 75 * 2352] = {};
    int cddaNextEnt;
    int cddaRemaining;
    // Samples the external input still waits before it reads a stream that starts with the ring empty (#57).
    int cddaPreroll;

    // Additional DSP state fields from contract
    int dspRbl;
    int dspRbp;
    int dspMdecCt;
    int dspInputs;
    int dspFrcReg;
    int dspYReg;
    int dspSftReg;
    uint8_t dspReadsPending;   // 0 = none, 1 = read pending, 2 = pending with NOFL: as a bool the 2 became 1 and a NOFL read was converted as a float (#29)
    int dspReadsValue;
    bool dspWritePending;
    int dspWriteValue;
    int dspRwAddr;
    int dspAdrsReg;

    // Methods
    explicit ScspEngine(SystemBus* bus);
    ScspSlot* _newSlot(int num);
    void reset();
    int _word(int off);
    void _decodeSlot(int num);
    void _decodeLfo(ScspSlot* s, int d);
    int _egKeyScale(const ScspSlot* s) const;
    int _egSteps(int eff) const;
    void _egAdvance(ScspSlot* s);
    // Samples run since the engine was built: the envelope's ticks are counted on it, so every slot ticks together
    // (the console's first step of an attack comes at a time of its own: 25 samples after the key on at AR 10H,
    // 41 at 08H, 26-11-2026).
    uint32_t egCounter = 0;
    void notifyWrite(int off, int size);
    void _keyOnOff();
    void _keyOn(ScspSlot* s);
    void _keyOff(ScspSlot* s);
    bool _limitPhase(ScspSlot* s); // false when the sample is over (LPCTL = 0), as the JS
    void _syncDsp();
    void _decodeDsp();
    void _analyzeStepsAlive();
    // WATCHED: each write is told to the bus's RingWatch (#328). A pass of its own, so the DSP, among the dearest parts
    // of a frame, runs as it did when nobody asked for it.
    template<bool WATCHED> void _executeDsp();
    void _mirrorEfreg();
    void receiveCdda(const uint8_t* sector);
    void _readCdda();
    int cddaPending();
    void advance(int n);
    void _mirrorSous();
    void _push(float l, float r);
    int samplesAvailable();
    int readAudio(float* outputLeft, float* outputRight, int n);
    Output takeOutput();
    void putOutput(const Output& from);
};

} // namespace saturn