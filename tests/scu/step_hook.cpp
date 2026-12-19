/**
 *    Name:         step_hook.cpp
 *    Description:  SCU DSP: the step hook (cheviman/saturn-fullset#49) is called once for every command executed, in the order they
 *                  execute, with the command's address and word, and a run with it leaves the DSP as a run without
 *                  it. The order is worked out from the SCU User's Manual (ST-97-R5-072694): a loop bottom goes
 *                  back to TOP while LOP is not 0 (Figure 4.3, p. 86; BTM p. 154) and a jump is taken after the
 *                  command that follows it (Figure 4.2, p. 85).
 *    Version:      0.1.1
 *    Created:      29-11-2026
 *    Modified:     10-12-2026 (#251: the hook is given the engine)
 *    Author:       Sebastian Toyos
 */
#include "scu/scu.h"

#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace
{
	// the Program Control Port offset (scu.h)
	constexpr std::uint32_t PCP_OFFSET = 0x80u;
	// EX + LE with the P field 0: starts the program at PC 0 (scu.h, _writeControl)
	constexpr std::uint32_t PCP_EX_LE = (1u << saturn::PCP_EX) | (1u << saturn::PCP_LE);
	// a program that never reaches END fails instead of hanging; this one executes 15 commands
	constexpr int MAX_STEPS = 64;
	// 48-bit registers are compared on their low 48 bits (scu.h)
	constexpr std::uint64_t MASK48 = 0xFFFFFFFFFFFFULL;

	// The program, each word by the manual's formats (tools/dsp/dsp_isa.h has every field's page):
	const std::vector<std::uint32_t> PROGRAM = {
		0xA8000002u,   // 00  MVI 2,LOP    load immediate (10), destination LOP (1010 in bits 29-26)
		0x00001B03u,   // 01  MOV 3,TOP    D1 bus immediate (01 in bits 13-12), destination TOP (1011)
		0x00001C00u,   // 02  MOV 0,CT0    destination CT0 (1100)
		0x00001005u,   // 03  MOV 5,MC0    destination data RAM 0 at CT0, CT0 incremented
		0xE0000000u,   // 04  BTM
		0x00000000u,   // 05  NOP          the loop bottom's following command
		0xD0000008u,   // 06  JMP 8
		0x00001007u,   // 07  MOV 7,MC0    the jump's following command
		0xF0000000u    // 08  END
	};
	// The addresses in the order they execute: LOP 2 runs the loop from TOP (3) three times, each pass through
	// BTM's following command; JMP 8 goes to END after its own.
	const std::vector<std::uint32_t> ORDER = { 0, 1, 2, 3, 4, 5, 3, 4, 5, 3, 4, 5, 6, 7, 8 };
	// What it leaves in data RAM 0: three 5s from the loop and the 7 of the jump's following command.
	const std::vector<std::uint32_t> RAM0 = { 5, 5, 5, 7 };

	std::unique_ptr<saturn::ScuDspEngine> run(std::vector<std::pair<std::uint32_t, std::uint32_t>>* seen)
	{
		auto eng = std::make_unique<saturn::ScuDspEngine>();
		for (size_t i = 0; i < PROGRAM.size(); ++i)
			eng->programRam[i] = PROGRAM[i];
		if (seen != nullptr)
			eng->stepHook = [seen](const saturn::ScuDspEngine&, std::uint32_t pc, std::uint32_t word) { seen->emplace_back(pc, word); };
		eng->writeRegister(PCP_OFFSET, PCP_EX_LE);
		eng->execute(MAX_STEPS);
		return eng;
	}
}

int main()
{
	int failures = 0;
	auto fail = [&failures](const std::string& what) { std::cout << "FAIL " << what << std::endl; failures++; };

	std::vector<std::pair<std::uint32_t, std::uint32_t>> seen;
	const auto hooked = run(&seen);
	const auto plain = run(nullptr);

	if (hooked->executing() || plain->executing())
		fail("the program did not reach END");

	// The hook saw every command, in order, with its word.
	if (seen.size() != ORDER.size())
		fail("the hook was called " + std::to_string(seen.size()) + " times, not " + std::to_string(ORDER.size()));
	else
		for (size_t i = 0; i < ORDER.size(); ++i)
			if (seen[i].first != ORDER[i] || seen[i].second != PROGRAM[ORDER[i]])
				fail("call " + std::to_string(i) + ": address " + std::to_string(seen[i].first) + ", not " + std::to_string(ORDER[i]));

	// What the program leaves, by the manual.
	for (size_t i = 0; i < RAM0.size(); ++i)
		if (plain->md[0][i] != RAM0[i])
			fail("data RAM 0 word " + std::to_string(i) + " is " + std::to_string(plain->md[0][i]));
	if (plain->ct[0] != RAM0.size()) fail("CT0 is " + std::to_string(plain->ct[0]));
	if (plain->lop != 0) fail("LOP is " + std::to_string(plain->lop));
	if (plain->top != 3) fail("TOP is " + std::to_string(plain->top));

	// The control of the comparison below: a run of another program is told apart.
	{
		auto other = std::make_unique<saturn::ScuDspEngine>();
		other->programRam[0] = PROGRAM[0];
		other->programRam[1] = 0xF0000000u;
		other->writeRegister(PCP_OFFSET, PCP_EX_LE);
		other->execute(MAX_STEPS);
		if (other->md[0] == plain->md[0] && other->pc == plain->pc)
			fail("the control: another program's run compares equal");
	}

	// With the hook and without it the DSP is left the same.
	if (hooked->programRam != plain->programRam) fail("program RAM differs with the hook");
	if (hooked->md != plain->md) fail("data RAM differs with the hook");
	if (hooked->pcp != plain->pcp) fail("the program control port differs with the hook");
	if (hooked->pc != plain->pc) fail("PC differs with the hook");
	if (hooked->top != plain->top || hooked->lop != plain->lop) fail("TOP or LOP differs with the hook");
	if (hooked->ct != plain->ct) fail("CT0-CT3 differ with the hook");
	if (hooked->rx != plain->rx || hooked->ry != plain->ry) fail("RX or RY differs with the hook");
	if ((hooked->ac & MASK48) != (plain->ac & MASK48) || (hooked->p & MASK48) != (plain->p & MASK48)) fail("AC or P differs with the hook");
	if ((hooked->alu & MASK48) != (plain->alu & MASK48) || (hooked->mul & MASK48) != (plain->mul & MASK48)) fail("ALU or MUL differs with the hook");
	if (hooked->ra0 != plain->ra0 || hooked->wa0 != plain->wa0) fail("RA0 or WA0 differs with the hook");

	if (failures != 0)
	{
		std::cout << "scu_dsp_step_hook: " << failures << " failed" << std::endl;
		return 1;
	}
	std::cout << "scu_dsp_step_hook: " << ORDER.size() << " commands seen in order, the DSP left the same" << std::endl;
	return 0;
}
