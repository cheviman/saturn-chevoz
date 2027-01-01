/**
 *    Name:         m68k.cpp
 *    Description:  Ported from htmlsaturn (comments kept).
 *    Version:      0.1.1
 *    Created:      17-11-2026
 *    Modified:     22-12-2026 (#328: its writes to sound RAM told to the bus's RingWatch)
 *    Author:       Sebastian Toyos
 */
#include "sh2/sh2.h"
#include "cart/cart.h"
#include "cd/cd.h"
#include "m68k/m68k.h"
#include "m68k_core/m68k_core.h"
#include "scheduler/scheduler.h"
#include "scsp/ring_watch.h"
#include "system_bus/write_record.h"
#include "scsp/scsp.h"
#include "scu/scu.h"
#include "system_bus/system_bus.h"
#include "vdp1/vdp1.h"
#include "vdp1_worker/vdp1_worker.h"
#include "vdp2/vdp2.h"
#include "vdp2_worker/vdp2_worker.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <cctype>
#include <algorithm>
#include <string>
#include <vector>
#include <array>
#include <functional>
#include <sstream>
#include <stdexcept>
#include <memory>
#include <regex>
#include <map>

namespace saturn
{

// ==== chunk m68k_00 ====
M68k::M68k(SystemBus* bus) : bus(bus)
{
	auto& R = bus->soundRam;
	const uint32_t M = 0x7FFFF;   // sound RAM: 512 KB

	// The alerts' sound-ram-overrun (#92): the 512 KB repeat up to the SCSP's registers at 100000H, so an address past
	// them there reads and writes the RAM again.
	const auto past = [](uint32_t a, uint32_t size)
	{
		if((a & 0x180000) == 0x080000 && SystemBus::alertHook) SystemBus::alertHook("sound-ram-overrun", a, size, "the 68000 addresses past sound RAM's 512 KB");
	};

	// Memory interface EstyJs expects (big-endian, like the 68000).
	this->memory.readByte  = [this, bus, &R, M, past](uint32_t a) -> uint32_t { past(a, 1); return (a & 0x100000) ? bus->scspRead68k(a, 1, this->cpu->tot_cycles) : R[a & M]; };
	this->memory.readWord  = [this, bus, &R, M, past](uint32_t a) -> uint32_t { past(a, 2); return (a & 0x100000) ? bus->scspRead68k(a, 2, this->cpu->tot_cycles) : ((static_cast<uint32_t>(R[a & M]) << 8) | R[(a + 1) & M]); };
	this->memory.readLong  = [this, bus, &R, M, past](uint32_t a) -> uint32_t { past(a, 4); return (a & 0x100000) ? bus->scspRead68k(a, 4, this->cpu->tot_cycles) : ((static_cast<uint32_t>(R[a & M]) << 24) | (static_cast<uint32_t>(R[(a + 1) & M]) << 16) | (static_cast<uint32_t>(R[(a + 2) & M]) << 8) | R[(a + 3) & M]); };
	this->memory.writeByte = [this, bus, &R, M, past](uint32_t a, uint32_t v) { past(a, 1); if(a & 0x100000) bus->scspWrite68k(a, v, 1, this->cpu->tot_cycles); else { R[a & M] = v & 0xFF; if(bus->tracingSoundRam()) bus->traceSound68k(a & M, v, 1, this->cpu->fault.pc, this->cpu->tot_cycles); } };
	this->memory.writeWord = [this, bus, &R, M, past](uint32_t a, uint32_t v) { past(a, 2); if(a & 0x100000) bus->scspWrite68k(a, v, 2, this->cpu->tot_cycles); else { R[a & M] = (v >> 8) & 0xFF; R[(a + 1) & M] = v & 0xFF; if(bus->tracingSoundRam()) bus->traceSound68k(a & M, v, 2, this->cpu->fault.pc, this->cpu->tot_cycles); } };
	this->memory.writeLong = [this, bus, &R, M, past](uint32_t a, uint32_t v) { past(a, 4); if(a & 0x100000) bus->scspWrite68k(a, v, 4, this->cpu->tot_cycles); else { R[a & M] = (v >> 24) & 0xFF; R[(a + 1) & M] = (v >> 16) & 0xFF; R[(a + 2) & M] = (v >> 8) & 0xFF; R[(a + 3) & M] = v & 0xFF; if(bus->tracingSoundRam()) bus->traceSound68k(a & M, v, 4, this->cpu->fault.pc, this->cpu->tot_cycles); } };

	// With the DSP's ring watched (#328) each write to sound RAM is told to the watch after it is made; without it, the
	// writes are the ones above, which ask nothing. Chosen as the 68000 is made; the watch may be let go of after.
	if(bus->ringWatch || bus->writeRecord)
	{
		const auto told = [this, bus](std::function<void(uint32_t, uint32_t)> write, int size)
		{
			return [this, bus, write, size](uint32_t a, uint32_t v)
			{
				write(a, v);
				if(a & 0x100000) return;
				const RingWatch::Writer by = { Initiator::M68K, 0, this->cpu->fault.pc };
				if(bus->ringWatch) bus->ringWatch->wrote(a, size, by);
				if(bus->writeRecord)
					for(int i = 0; i < size; i++) bus->writeRecord->wrote(WriteRecord::SOUND_RAM, (a + i) & 0x7FFFF, by);
			};
		};
		this->memory.writeByte = told(this->memory.writeByte, 1);
		this->memory.writeWord = told(this->memory.writeWord, 2);
		this->memory.writeLong = told(this->memory.writeLong, 4);
	}

	// The SCSP interrupts the 68k. We reuse EstyJs's "mfp" hook to
	// hand it the SCSP's interrupt level (SCIPD & SCIEB via SCILV).
	//
	// getInterrupt() = 30 (the level 6 autovector), NOT 0:
	// EstyJs is an Atari ST core and in interrupt(nr) it treats level 6 as the
	// ST MFP's VECTORED interrupt -> it does exception(mfp.getInterrupt())
	// instead of exception(nr + 24) like the other levels. On the Saturn the SCSP is
	// AUTOVECTORED on all 7 levels (Yabause: C68K_INTERRUPT_AUTOVECTOR_EX = 24 and
	// C68K_AUTOVECTOR_CALLBACK commented out -> vector = level + 24 always; scsp.c only
	// does M68K->SetIRQ(level) without installing an ack callback). With getInterrupt()=>0
	// a level 6 IRQ did exception(0) -> memory.readLong(0) = the initial stack pointer
	// from the vector table, and the 68k jumped off to execute garbage. Returning 30
	// (= 6 + 24) reproduces the correct autovector without touching the vendor code.
	M68kCore::Mfp mfp;
	mfp.doInterrupts = [bus]() -> int { return bus->scspLevel68k(); };
	mfp.getInterrupt = []() -> int { return 30; };
	mfp.timerCycles = []() {};
	// BUG is EstyJs's debug logger. By default it is a no-op, but if a
	// sink is installed (this.sinkLog) the logger hands it every line. It is useful for
	// using the disassembler EstyJs already ships: since Processor() is called WITHOUT
	// `new`, its `this.diss(addr, n)` / `this.dissFault(n)` end up hanging off the
	// global object and spit the text out through BUG.say(). With the sink in place you
	// can disassemble the routine the sound driver is running.
	M68k* yo = this;
	M68kCore::Bug bug;
	bug.say = [yo](const std::string& s) { if(yo->sinkLog) yo->sinkLog(s); };
	bug.colFn = [](int) {};
	bug.info = [](const std::string&) {};

	// access (memory.readWord(...)), so wrapping m68k.memory.readWord from
	// the outside is enough to instrument/trace the 68k's accesses without touching the
	// vendor code. The tests and the debug probes use it.

	this->cpu.reset(new M68kCore(&this->memory, mfp, bug));
	this->cpu->setup();
	this->halted = false;
}

// Reset: reads SP and PC from the vector table at address 0 (like the real 68000).
// RESET is also the ONLY way out of the HALT state (see run()).
void M68k::reset()
{
	this->halted = false;
	this->cpu->reset(0);
}

// Runs `cycles` cycles of the 68000. EstyJs cannot cut an instruction in
// half, so the block overshoots a bit and the leftover is carried to the next one
// (the core's tot_cycles): amortized, it delivers exactly the cycles requested, which
// is what it takes to mesh it with the SH-2 without running it ahead or behind.
// The default of 512 is EstyJs's historical block (one Atari ST scanline).
void M68k::run(int cycles)
{
	// HALT: the 68000 with the HALT line asserted executes nothing and only leaves through RESET.
	// Handing it cycles would be making it
	// run; doing nothing is what the real hardware does.
	if(this->halted) return;

	this->cpu->setRowCycles(cycles);
	try { this->cpu->runCode(); }
	catch(const std::runtime_error& e)
	{
		// DOUBLE BUS FAULT: an access failed while a group 0 exception was being processed
		// (bus/address error). The real MC68000 halts and asserts the HALT line
		// and stays there until the next RESET; it does NOT disappear.
		// Before, this reached index.html/headless, which did m68k = null: the chip
		// vanished because of a state the hardware does have, and on top of that with no way back.
		// The rest of the exceptions are rethrown ON PURPOSE: a FatalError from the core
		// ('invalid size', invalid addressing mode) is a bug of OURS and covering it
		// with a halt would make it invisible.
		if(std::string(e.what()) == "double address/bus-error")
		{
			this->halted = true;
			const auto& r = this->cpu->getRegs();
			std::fprintf(stderr, "HTMLSATURN: double bus fault in the sound 68000 -> HALT (it leaves with the next SMPC reset), PC=0x%x\n", static_cast<uint32_t>(r.pc));
			return;
		}
		throw;
	}
}

}
