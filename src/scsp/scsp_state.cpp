/**
 *    Name:         scsp_state.cpp
 *    Description:  The SCSP's part of the save state (#264): the slots, the DSP's registers and the ring buffer,
 *                  walked in one order for saving and loading (machine/state_io.h).
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */

#include "scsp/scsp.h"
#include "machine/state_io.h"

namespace saturn
{
	void ScspEngine::serialize(StateIo& s)
	{
		s.tag("scsp");
		s.io(slots);
		s.io(bufLeft);
		s.io(bufRight);
		s.io(writePos);
		s.io(posRead);
		s.io(count);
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
		s.io(mpFlags);
		s.io(mpReads);
		s.io(mpWrites);
		s.io(mpAlive);
		s.io(dspDirty);
		s.io(activeDsp);
		s.io(dspOptimize);
		s.io(cddaBuf);
		s.io(cddaNextEnt);
		s.io(cddaRemaining);
		s.io(cddaPreroll);
		s.io(dspRbl);
		s.io(dspRbp);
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
