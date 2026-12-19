/**
 *    Name:         sh2-block.h
 *    Description:  What the code sh2c translates (cheviman/saturn-recomp#4) runs against: a block of translated SH-2 code is a function
 *                  that runs its instructions as step() runs them, with each instruction's handler known when it
 *                  was translated (sh2-ops.h), and stops where the next instruction step() would run is not the
 *                  block's next one.
 *    Version:      0.1.0
 *    Created:      26-11-2026
 *    Modified:     26-11-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "sh2/sh2-ops.h"

#include <cstddef>
#include <cstdint>

namespace saturn
{

// A translated block: runs at most `steps` of the CPU's steps and returns how many it ran, each one what a call to
// step() would have done. It returns early when the next step is not its next instruction: a branch was taken, an
// exception or an interrupt moved the PC, the CPU halted or sleeps. The caller goes on with step() (the interpreter)
// or with the block at the new PC.
using Sh2BlockFn = int32_t (*)(Sh2& cpu, int32_t steps);

struct Sh2Block
{
	uint32_t address;        // its first instruction
	uint32_t instructions;   // how many it holds; a delayed branch's slot is not one of them (the branch runs it)
	uint32_t states;         // the states of table 2.17 (SH7604 manual, pp. 35-41) if no branch is taken and no slot runs
	const char* name;
	Sh2BlockFn run;
};

}

// One instruction of a block, at ADDR with code OP: step(), with the handler HANDLER sh2-ops.def gives OP. The fetch
// still goes through the instruction cache (readInstr): its state is the interpreter's, and when it brings another
// code (the code was written over, or the step took an interrupt and fetched the handler's first instruction), that
// code runs through execute() as the interpreter runs it.
#define SH2_BLOCK_STEP(ADDR, OP, HANDLER)                                            \
	if(done == steps || cpu.pc != (ADDR)) return done;                               \
	{                                                                                \
		::saturn::Sh2::StepFrame frame;                                              \
		if(cpu.stepBegin(frame) >= 0) return done + 1;                               \
		const uint16_t fetched = cpu.stepFetch();                               \
		cpu.executing = true;                                                        \
		if(fetched == (OP)) cpu.HANDLER(OP); else cpu.execute(fetched);              \
		cpu.executing = false;                                                       \
		cpu.stepEnd(frame, fetched);                                                 \
		done++;                                                                      \
	}

// An instruction whose code sh2-ops.def does not have, undefined code: execute() takes its exception.
#define SH2_BLOCK_STEP_UNDEFINED(ADDR, OP)                                           \
	if(done == steps || cpu.pc != (ADDR)) return done;                               \
	{                                                                                \
		::saturn::Sh2::StepFrame frame;                                              \
		if(cpu.stepBegin(frame) >= 0) return done + 1;                               \
		const uint16_t fetched = cpu.stepFetch();                               \
		cpu.executing = true;                                                        \
		cpu.execute(fetched);                                                        \
		cpu.executing = false;                                                       \
		cpu.stepEnd(frame, fetched);                                                 \
		done++;                                                                      \
	}
