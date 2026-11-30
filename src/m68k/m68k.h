/**
 *    Name:         m68k.h
 *    Description:  Adapter for the Saturn's Motorola 68EC000 sound CPU; a line-for-line port of htmlsaturn's m68k.js.
 *    Version:      0.1.0
 *    Created:      16-11-2026
 *    Modified:     16-11-2026
 *    Author:       Sebastian Toyos
 */

#pragma once

#include <cstdint>
#include <array>
#include <vector>
#include <string>
#include <functional>
#include <memory>

#include "m68k_core/m68k_core.h"

namespace saturn {

class StateIo;   // machine/state_io.h: the save state's walk (#264)

class SystemBus;

class M68k
{
public:
	// The save state's walk (#264): every member that changes while the machine runs, saved and loaded in one order.
	void serialize(StateIo& s);
	// bus: the Saturn's Bus. The 68k sees the sound RAM at 0x000000-0x07FFFF and the
	// SCSP registers at 0x100000+ (shared with the SH-2).
	SystemBus* bus;

	// The memory interface is kept: EstyJs resolves it by property on every
	// access (memory.readWord(...)), so wrapping m68k.memory.readWord from
	// the outside is enough to instrument/trace the 68k's accesses without touching the
	// vendor code. The tests and the debug probes use it.
	M68kCore::Memory memory;

	std::unique_ptr<M68kCore> cpu;

	bool halted;

	// the sink the BUG logger hands every line to (unset: no-op)
	std::function<void(const std::string&)> sinkLog;

	M68k(SystemBus* bus);

	void reset();

	void run(int cycles = 512);
};

} // namespace saturn