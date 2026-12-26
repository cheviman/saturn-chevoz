/**
 *    Name:         scu_state.cpp
 *    Description:  The SCU DSP's part of the save state (#91): the program RAM, data RAM, registers and flags,
 *                  walked in one order for saving and loading (machine/state_io.h).
 *    Version:      0.3.0
 *    Created:      29-11-2026
 *    Modified:     26-12-2026 (#224: the program's clock and its DMA's end)
 *    Author:       Sebastian Toyos
 */

#include "scu/scu.h"
#include "machine/state_io.h"

// jmpaddr with no jump pending (the engine's own mark); a pending one is a program RAM address (#131).
#define STATE_DSP_NO_JUMP	-1

namespace saturn
{
	void ScuDspEngine::serialize(StateIo& s)
	{
		s.tag("scudspengine");
		s.io(programRam);
		s.io(md);
		s.io(pcp);
		s.ioIndex(pc, programRam.size(), "SCU DSP PC");
		s.ioIndex(top, programRam.size(), "SCU DSP TOP");
		s.io(lop);
		s.io(jmpaddr);
		s.require(jmpaddr >= STATE_DSP_NO_JUMP && jmpaddr < static_cast<int32_t>(programRam.size()), "SCU DSP jump address");
		s.io(delayed);
		s.ioIndex(dataRamPage, md.size(), "SCU DSP data RAM page");
		s.ioIndex(dataRamReadAddress, md[0].size(), "SCU DSP data RAM read address");
		for(auto& c : ct) s.ioIndex(c, md[0].size(), "SCU DSP CT");
		s.io(rx);
		s.io(ry);
		s.io(ac);
		s.io(p);
		s.io(alu);
		s.io(mul);
		s.io(incFlg);
		s.io(ra0);
		s.io(wa0);
		s.io(at);       // #224, version 50, with dmaEnd
		s.io(dmaEnd);
		s.require(dmaEnd >= 0, "SCU DSP DMA end");
		// readLong, writeLong, onFinish: wiring (the bus connects them at reset).
	}
}
