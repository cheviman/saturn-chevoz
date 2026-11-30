/**
 *    Name:         m68k_state.cpp
 *    Description:  The M68k's part of the save state (#264): the halted flag, walked in one order for saving and
 *                  loading (machine/state_io.h).
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */

#include "m68k/m68k.h"
#include "m68k_core/m68k_core.h"
#include "machine/state_io.h"

namespace saturn
{
	void M68k::serialize(StateIo& s)
	{
		s.tag("m68k");
		s.io(halted);
		// The core's registers and pending interrupts are the 68000's state: the wrapper owns the core.
		cpu->serialize(s);
		// bus, memory, sinkLog: wiring (the constructor connects them to the bus).
	}
}
