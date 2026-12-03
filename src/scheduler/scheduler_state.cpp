/**
 *    Name:         scheduler_state.cpp
 *    Description:  The scheduler's part of the save state (#264): the system clock, the event queue and the frame's
 *                  timing, walked in one order for saving and loading (machine/state_io.h).
 *    Version:      0.2.1
 *    Created:      29-11-2026
 *    Modified:     02-12-2026
 *    Author:       Sebastian Toyos
 */

#include "scheduler/scheduler.h"
#include "machine/state_io.h"
#include "system_bus/system_bus.h"

namespace saturn
{
	void Scheduler::serialize(StateIo& s)
	{
		s.tag("scheduler");
		s.io(cycle);
		// One event per type at most (scheduleIn replaces it), and takeExpired counts it in dispatched[type] (#333).
		s.ioMax(queue, EV_TYPES, "scheduler queue length");
		for(const auto& e : queue) s.require(e.first >= 0 && e.first < EV_TYPES, "scheduler event type");
		s.io(dispatched);
		s.io(frameStart);
		s.io(cyclesPerFrame);
		// lines divides the frame (cycleOfLine, currentLine), and the line in progress sizes the VDP2's latches.
		s.io(lines);
		// 0 until the first bootFrame (a state saved before the first frame), and at most PAL's lines.
		s.require(lines >= 0 && lines <= SystemBus::FIELD_LINES_PAL, "scheduler line count");
		s.ioCount(line, static_cast<uint64_t>(lines < 0 ? 0 : lines), "scheduler line");
		// #357: the displayed lines are some of the field's (VCNT's origin, currentLine).
		s.io(linesVisible);
		s.require(linesVisible >= 0 && linesVisible <= lines, "scheduler displayed lines");
		s.io(cpuBase);
		// cpu: wiring (machine::reset connects the master again).
	}
}
