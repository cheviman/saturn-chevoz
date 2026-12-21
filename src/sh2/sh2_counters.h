/**
 *    Name:         sh2_counters.h
 *    Description:  One SH-2's counts while it runs, for the headless's --counts (#292: instructions and instruction
 *                  cache misses per frame) and --profile (#229: the cycles spent at each PC in one frame). One
 *                  set of counters feeds both: the totals always, the table by PC only while `profiling` is on.
 *                  They observe: nothing of the CPU or the bus reads them, so a run counted and one not counted
 *                  are the same run (the frame hashes are the same with and without them).
 *    Version:      0.1.0
 *    Created:      21-12-2026
 *    Modified:     21-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include <cstdint>
#include <unordered_map>

namespace saturn
{

// Every cycle the CPU's counter (Sh2::cycles) goes forward is given to one PC, as one of three kinds:
// - an instruction's: its states (SH7604 hardware manual, tables 2.12-2.17, pp. 35-41), a taken branch's extra, and
//   what the bus and the cache hold it for (a fetch that misses, a fill, a wait for the bus, the contention of #75),
//   all on the instruction whose step they are charged in. A delayed branch's slot is an instruction of its own, at
//   its own address, with its own states and the bus time its fetch and its accesses take (Sh2::jumpDelayed).
// - an exception's: the exception handling taken at an instruction boundary (an interrupt, the NMI, an address error),
//   given to the address it lands on, the handler's first instruction, as the time the CPU spends getting there.
//   An exception an instruction raises (TRAPA, undefined code, a slot instruction that is illegal) is that
//   instruction's, as step() charges it with it. The bus time of the exception's stacking is charged where step()
//   charges it, with the instruction that ends the step: the handler's first.
// - idle: cycles no instruction runs in, at the PC the CPU stands at: SLEEP's wait, the idle loop the emulator
//   skips (Sh2::_stepEnd's detection, Sh2::runDry), a fetch that errs.
//? The idle loop the emulator skips runs on the console: its instructions are not counted here, only its cycles,
//? as idle at the loop's address. A count of instructions in a frame with idle cycles is short by those.
struct Sh2Counters
{
	struct Pc
	{
		uint64_t instructions = 0;   // the instructions that ran at this address
		uint64_t cycles = 0;         // every cycle given to it, of the three kinds
		uint64_t fetchMisses = 0;    // the fetches of this address the cache missed
		uint64_t idle = 0;           // of `cycles`, the idle ones
		uint64_t exceptions = 0;     // of `cycles`, the exception handling's
	};

	// Since the counters were attached, whatever the CPU did: the headless takes each frame's as the difference.
	uint64_t instructions = 0;
	uint64_t cycles = 0;
	uint64_t idle = 0;
	uint64_t exceptions = 0;
	// A fetch with the cache on, in the cacheable partition, of a line the cache doesn't hold (8.4.1, p. 217): a fill,
	// or with ID set a read that replaces nothing (CCR, p. 215).
	uint64_t fetchMisses = 0;
	// A fetch the cache isn't asked for: the cache off, or an address outside the cacheable partition (table 8.2,
	// p. 216). Not a miss: it reaches the bus or the CPU's own areas every time, as the program asked.
	uint64_t fetchesUncached = 0;

	// The table by PC, filled while `profiling` is on.
	bool profiling = false;
	std::unordered_map<uint32_t, Pc> pcs;

	// The cycles of the step running already given to another PC (an exception before the fetch, a delayed branch's
	// slot): the instruction that ends the step gets the rest.
	uint64_t stepGiven = 0;

	void ran(uint32_t pc, uint64_t stepCycles)
	{
		const uint64_t own = stepCycles - stepGiven;
		stepGiven = 0;
		instructions++;
		cycles += own;
		if(profiling)
		{
			Pc& e = pcs[pc];
			e.instructions++;
			e.cycles += own;
		}
	}
	void slot(uint32_t pc, uint64_t slotCycles)
	{
		stepGiven += slotCycles;
		instructions++;
		cycles += slotCycles;
		if(profiling)
		{
			Pc& e = pcs[pc];
			e.instructions++;
			e.cycles += slotCycles;
		}
	}
	void exception(uint32_t pc, uint64_t exceptionCycles)
	{
		stepGiven += exceptionCycles;
		cycles += exceptionCycles;
		exceptions += exceptionCycles;
		if(profiling)
		{
			Pc& e = pcs[pc];
			e.cycles += exceptionCycles;
			e.exceptions += exceptionCycles;
		}
	}
	// A step or a dry jump that ran no instruction: its cycles less what an exception in it already took.
	void idled(uint32_t pc, uint64_t stepCycles)
	{
		const uint64_t own = stepCycles - stepGiven;
		stepGiven = 0;
		if(own == 0) return;
		cycles += own;
		idle += own;
		if(profiling)
		{
			Pc& e = pcs[pc];
			e.cycles += own;
			e.idle += own;
		}
	}
	void fetchMissed(uint32_t pc)
	{
		fetchMisses++;
		if(profiling) pcs[pc].fetchMisses++;
	}
};

}
