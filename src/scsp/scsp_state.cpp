/**
 *    Name:         scsp_state.cpp
 *    Description:  The SCSP's part of the save state (#91): the slots, the DSP's registers and the ring buffer,
 *                  walked in one order for saving and loading (machine/state_io.h).
 *    Version:      0.2.1
 *    Created:      29-11-2026
 *    Modified:     26-12-2026 (0.2.1: #319, the slot's loop mode and envelope segment checked)
 *    Author:       Sebastian Toyos
 */

#include "scsp/scsp.h"
#include "machine/state_io.h"

// The widths of the slot's register fields (ST-077-R2, SCSP User's Manual, the slot control registers): MDL and ISEL
// are 4 bits, a send level or a sensitivity is a shift of at most MUTE_LEVEL, PLFOWS and ALFOWS 2 bits (p. 78),
// LFO position 8 bits of the wave (#131).
#define STATE_SLOT_FIELD4	16
#define STATE_SLOT_SHIFTS	(MUTE_LEVEL + 1)
#define STATE_SLOT_LFO_WAVES	4
#define STATE_SLOT_LFO_POSITIONS	256
// LPCTL, 2 bits ($00 b6:5), and the envelope's segment, 2 bits ($408's SGC): what names them indexes by them (#319).
#define STATE_SLOT_LOOPS	4
#define STATE_SLOT_PHASES	4
// The least lfofms a sensitivity decodes to is 8, and the vibrato shifts by lfofms - 7 (_decodeLfo).
#define STATE_SLOT_LFOFMS_LEAST	7
// fsft: 0-7, or 23 less a 4-bit OCT (the $10 decode): the phase step and the vibrato shift by it.
#define STATE_SLOT_FSFTS	24
// The fast attacks' accumulator stays under the longest step of _egAdvance's FAST_ATTACK_STEP, which its loop takes
// off until it does.
#define STATE_SLOT_ATTACK_ACC	365
// A CDDA sector's bytes, what _pushCdda writes at cddaNextEnt, and the bytes of the stereo sample _readCdda takes.
#define STATE_CDDA_SECTOR	2352
#define STATE_CDDA_SAMPLE	4

namespace saturn
{
	namespace
	{
		// The slot's fields that index a table, a buffer or a shift (#131).
		void requireSlot(StateIo& s, const ScspSlot& v, int i)
		{
			s.require(v.num == i, "SCSP slot number");
			s.require(v.att >= 0 && v.att <= SCSP_ENV_MASK, "SCSP slot attenuation");
			s.require(v.attackAcc >= 0 && v.attackAcc < STATE_SLOT_ATTACK_ACC, "SCSP slot attack accumulator");
			s.require(v.lpctl >= 0 && v.lpctl < STATE_SLOT_LOOPS, "SCSP slot loop mode");
			s.require(v.ecurp >= 0 && v.ecurp < STATE_SLOT_PHASES, "SCSP slot envelope segment");
			s.require(v.mdl >= 0 && v.mdl < STATE_SLOT_FIELD4, "SCSP slot MDL");
			s.require(v.isel >= 0 && v.isel < STATE_SLOT_FIELD4, "SCSP slot ISEL");
			s.require(v.imxl >= 0 && v.imxl < STATE_SLOT_SHIFTS, "SCSP slot IMXL");
			s.require(v.fsft >= 0 && v.fsft < STATE_SLOT_FSFTS, "SCSP slot frequency shift");
			s.require(v.lfopos >= 0 && v.lfopos < STATE_SLOT_LFO_POSITIONS, "SCSP slot LFO position");
			s.require(v.lfofmw >= 0 && v.lfofmw < STATE_SLOT_LFO_WAVES, "SCSP slot vibrato waveform");
			s.require(v.lfoemw >= 0 && v.lfoemw < STATE_SLOT_LFO_WAVES, "SCSP slot tremolo waveform");
			s.require(v.lfofms >= STATE_SLOT_LFOFMS_LEAST && v.lfofms < STATE_SLOT_SHIFTS, "SCSP slot vibrato sensitivity");
			s.require(v.lfoems >= 0 && v.lfoems < STATE_SLOT_SHIFTS, "SCSP slot tremolo sensitivity");
		}

		// A decoded microprogram field of the 128 steps indexes a DSP register file of `size` (_decodeDsp's masks).
		void requireSteps(const StateIo& s, const uint8_t (&field)[128], size_t size, const char* name)
		{
			for(uint8_t v : field) s.require(v < size, name);
		}
	}

	void ScspEngine::serialize(StateIo& s)
	{
		s.tag("scsp");
		s.io(slots);
		for(int i = 0; i < static_cast<int>(sizeof(slots) / sizeof(slots[0])); i++) requireSlot(s, slots[i], i);
		s.io(bufLeft);
		s.io(bufRight);
		s.ioIndex(writePos, CAP, "SCSP ring write position");
		s.ioIndex(posRead, CAP, "SCSP ring read position");
		s.ioCount(count, CAP, "SCSP ring count");
		s.io(pushed);
		s.io(soundStack);
		s.io(outputSlot);
		s.io(dspTemp);
		s.io(dspMems);
		s.io(dspCoef);
		s.io(dspMadrs);
		s.io(dspMixs);
		s.io(dspEfreg);
		s.io(dspExts);
		s.io(mpIra);
		s.io(mpIwa);
		s.io(mpEwa);
		s.io(mpMasa);
		s.io(mpCra);
		s.io(mpTwa);
		s.io(mpTra);
		s.io(mpYsel);
		requireSteps(s, mpIwa, sizeof(dspMems) / sizeof(dspMems[0]), "SCSP DSP IWA");
		requireSteps(s, mpEwa, sizeof(dspEfreg) / sizeof(dspEfreg[0]), "SCSP DSP EWA");
		requireSteps(s, mpMasa, sizeof(dspMadrs) / sizeof(dspMadrs[0]), "SCSP DSP MASA");
		requireSteps(s, mpCra, sizeof(dspCoef) / sizeof(dspCoef[0]), "SCSP DSP CRA");
		s.io(mpFlags);
		s.io(mpReads);
		s.io(mpWrites);
		s.io(mpAlive);
		s.io(dspDirty);
		s.io(activeDsp);
		s.io(dspOptimize);
		s.io(cddaBuf);
		// The CDDA ring: sectors are written at cddaNextEnt, and samples read cddaRemaining bytes behind it.
		s.ioCount(cddaNextEnt, sizeof(cddaBuf) - STATE_CDDA_SECTOR, "SCSP CDDA write offset");
		s.require(cddaNextEnt % STATE_CDDA_SECTOR == 0, "SCSP CDDA write offset");
		s.ioCount(cddaRemaining, sizeof(cddaBuf), "SCSP CDDA bytes pending");
		s.require(cddaRemaining % STATE_CDDA_SAMPLE == 0, "SCSP CDDA bytes pending");
		s.io(cddaPreroll);
		// RBL, 2 bits, and RBP, 7 ($402): the effects ring's length is a shift by RBL.
		s.ioIndex(dspRbl, 4, "SCSP DSP RBL");
		s.ioIndex(dspRbp, 0x80, "SCSP DSP RBP");
		s.io(dspMdecCt);
		s.io(dspInputs);
		s.io(dspFrcReg);
		s.io(dspYReg);
		s.io(dspSftReg);
		s.io(dspReadsPending);
		s.io(dspReadsValue);
		s.io(dspWritePending);
		s.io(dspWriteValue);
		s.io(dspRwAddr);
		s.io(dspAdrsReg);
		s.io(egCounter);
		// bus, reg, ram: wiring (machine::reset connects the master and allocates the memory again).
		// keyHook, setHook, endHook: wiring (machine::reset connects the diagnostics again).
	}
}
