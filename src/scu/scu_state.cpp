/**
 *    Name:         scu_state.cpp
 *    Description:  The SCU DSP's part of the save state (#264): the program RAM, data RAM, registers and flags,
 *                  walked in one order for saving and loading (machine/state_io.h).
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */

#include "scu/scu.h"
#include "machine/state_io.h"

namespace saturn
{
	void ScuDspEngine::serialize(StateIo& s)
	{
		s.tag("scudspengine");
		s.io(programRam);
		s.io(md);
		s.io(pcp);
		s.io(pc);
		s.io(top);
		s.io(lop);
		s.io(jmpaddr);
		s.io(delayed);
		s.io(dataRamPage);
		s.io(dataRamReadAddress);
		s.io(ct);
		s.io(rx);
		s.io(ry);
		s.io(ac);
		s.io(p);
		s.io(alu);
		s.io(mul);
		s.io(incFlg);
		s.io(ra0);
		s.io(wa0);
		// readLong, writeLong, onFinish: wiring (the bus connects them at reset).
	}
}
