/**
 *    Name:         m68k_core_state.cpp
 *    Description:  The 68000 CPU core's part of the save state (#264): the registers, the prefetch and the timing,
 *                  walked in one order for saving and loading (machine/state_io.h).
 *    Version:      0.2.0
 *    Created:      29-11-2026
 *    Modified:     02-12-2026
 *    Author:       Sebastian Toyos
 */

#include "m68k_core/m68k_core.h"
#include "machine/state_io.h"

namespace saturn
{
	void M68kCore::serialize(StateIo& s)
	{
		s.tag("m68kcore");
		s.io(tot_cycles);
		s.io(pendingInterrupts);
		s.io(frameRowCycles);
		s.io(SPCFLAG_TRACE_val);
		s.io(SPCFLAG_DOTRACE_val);
		s.io(prefetch1);
		s.io(prefetch2);
		s.io(regs.d);
		s.io(regs.a);
		s.io(regs.t);
		s.io(regs.s);
		s.ioIndex(regs.intmask, 8, "68000 interrupt mask");	// SR bits 10-8
		s.io(regs.x);
		s.io(regs.n);
		s.io(regs.z);
		s.io(regs.v);
		s.io(regs.c);
		s.io(regs.usp);
		s.io(regs.isp);
		s.io(regs.pc);
		s.io(regs.stopped);
		s.io(fault.op);
		s.io(fault.pc);
		s.io(fault.ad);
		s.io(fault.ia);
		s.io(cpu_cycles);
		// memory, mfp, BUG: wiring (the host connects them in the constructor).
		// ldeaTable, steaTable, exeaTable: wiring (the function pointers are built in _fillEaTables).
		// iTab: cache (the instruction table is rebuilt in mkiTab).
	}
}
