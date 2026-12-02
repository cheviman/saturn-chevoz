/**
 *    Name:         scheduler_state.cpp
 *    Description:  The scheduler's part of the save state (#264): the system clock, the event queue and the frame's
 *                  timing, walked in one order for saving and loading (machine/state_io.h).
 *    Version:      0.1.1
 *    Created:      29-11-2026
 *    Modified:     02-12-2026
 *    Author:       Sebastian Toyos
 */

#include "scheduler/scheduler.h"
#include "machine/state_io.h"

namespace saturn
{
	void Scheduler::serialize(StateIo& s)
	{
		s.tag("scheduler");
		s.io(cycle);
		s.io(queue);
		s.io(dispatched);
		s.io(frameStart);
		s.io(cyclesPerFrame);
		s.io(lines);
		s.io(line);
		s.io(linesVisible);   // #357, version 5
		s.io(cpuBase);
		// cpu: wiring (machine::reset connects the master again).
	}
}
