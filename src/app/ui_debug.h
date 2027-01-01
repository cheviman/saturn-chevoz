/**
 *    Name:         ui_debug.h
 *    Description:  The development layer's "Debugger" panel (#92): step an instruction or a line, every processor's
 *                  registers, the code around the PC and the last PCs run, breakpoints and watchpoints, and memory, all debug::Session's on the window's machine
 *                  (CoreThread::call). What the panel shows is a copy taken on the core's thread; the interface never
 *                  waits for it.
 *    Version:      0.1.1
 *    Created:      26-12-2026
 *    Modified:     01-01-2027 (0.1.1: it follows what the MCP does inside a frame, #92), 26-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "app/core_thread.h"
#include "debug/debugger.h"
#include "debug/event_watch.h"
#include "debug/symbols.h"

#include <future>
#include <memory>

struct ImFont;

namespace saturn::app
{
	constexpr size_t DEBUG_MEMORY_BYTES = 256;

	// The machine as the panel last read it.
	struct DebugSnapshot
	{
		int64_t frame = 0;
		uint64_t calls = 0;         // CoreThread::callsServed() at the read
		bool held = false;          // inside a frame
		std::string stop;           // how the last run or step ended
		std::vector<uint64_t> registers[debug::PROCESSORS];     // debug::registerLayout's order; empty: not there
		std::vector<debug::Breakpoint> breakpoints;
		std::vector<debug::Watchpoint> watchpoints;
		std::vector<debug::Sh2Line> code;       // around the PC of the SH-2 looked at
		std::vector<debug::Sh2Line> trace;      // its last PCs
		// The alerts' modes, debug::alertKinds()'s order; empty: the run has no watch (--alerts).
		std::vector<debug::AlertMode> alerts;
		// The ELF's names, kept while its bytes are what the machine loaded.
		std::shared_ptr<const debug::Symbols> symbols;
		uint32_t memoryAt = 0;
		std::vector<uint8_t> memory;        // empty when the range can't be read
		std::string error;                  // why the last action or the memory's read failed
	};

	struct DebugPanelState
	{
		DebugSnapshot shown;
		bool have = false;
		int processor = 0;                  // debug::Processor: whose registers, steps and breakpoints
		char breakAt[9] = "";
		char watchValue[9] = "";            // "": the watchpoint stops at any write
		char stopAt[6] = "";                // the hit a new break or watch stops from; "": the first
		char elf[512] = "";                 // the program's ELF, for its names
		char memoryAt[9] = "06000000";
		std::future<void> asked;
		std::shared_ptr<DebugSnapshot> answer;      // the core thread's until `asked` is ready
		bool askedHeld = false;                     // held and frame at the last read, to read again when they move
		int64_t askedFrame = -1;
	};

	// What the panel asks of the Session, then the machine is read again. `value`: the address of AddBreak and
	// AddWatch, the id of Remove. LoadElf reads the ELF the state names.
	// SetAlert's `value`: the kind's index times 3, plus the mode.
	enum class DebugAction { Read, StepInstruction, StepLine, StepFrame, AddBreak, AddWatch, Remove, LoadElf, SetAlert };

	// Hands the action to the core thread; false while the last one isn't answered.
	bool askDebug(CoreThread& core, DebugPanelState& state, DebugAction action, uint32_t value = 0);
	// Takes the answer that is ready; true when it did.
	bool takeDebug(DebugPanelState& state);
	// Whether the machine may have moved since the panel's last read: another frame, a stop inside one, or something
	// another face asked of the debugger (a step, a register or a byte written over the MCP).
	bool debugMoved(const CoreThread& core, const DebugPanelState& state);
	// The panel's window, closed by `*open`. `core` is null with no game running.
	void drawDebugPanel(DebugPanelState& state, CoreThread* core, ImFont* mono, float k, bool* open);
}
