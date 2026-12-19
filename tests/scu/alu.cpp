/**
 *    Name:         alu.cpp
 *    Description:  SCU DSP: the ALU runs only for operation commands (#20). JMP, MVI, BTM, LPS and END
 *                  leave Z, S and C as they were, so a conditional JMP or MVI tests the last operation
 *                  command's flags. The expected registers, flags and Data RAM are worked out from the SCU
 *                  User's Manual (ST-097-R5, third version): Figure 4.5 p. 92 (only an operation command
 *                  has an ALU field), the JMP pages 142-152 (flag: no change), LPS p. 155 (LOP only), END
 *                  p. 157 (EX only), the MVI pages from p. 121 (only the destination). htmlsaturn still
 *                  runs the ALU on every word, so it can't be the reference here.
 *    Version:      0.1.0
 *    Created:      28-11-2026
 *    Modified:     28-11-2026
 *    Author:       Sebastian Toyos
 */
#include "scu/scu.h"

#include <array>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace
{
	// the Program Control Port offset (scu.h)
	constexpr std::uint32_t PCP_OFFSET = 0x80u;
	// EX + LE with the P field 0: starts the program at PC 0; the port's write keeps Z/S/C (scu.h, _writeControl)
	constexpr std::uint32_t PCP_EX_LE = (1u << saturn::PCP_EX) | (1u << saturn::PCP_LE);
	// the P field, the port's bits 7-0: after END it holds END's address + 1 (scu.cpp, _executeOthers)
	constexpr std::uint32_t PCP_P_MASK = 0xFFu;
	// the longest run is lps_loop's 16 steps; a program that never reaches END fails instead of hanging
	constexpr int MAX_STEPS = 64;
	// Data RAM: 4 banks of 64 32-bit words (scu.h)
	constexpr int BANKS = 4;
	constexpr int BANK_WORDS = 64;
	// Program RAM: 256 32-bit words (scu.h)
	constexpr int PROGRAM_WORDS = 256;
	// 48-bit registers are compared on their low 48 bits (scu.h)
	constexpr std::uint64_t MASK48 = 0xFFFFFFFFFFFFULL;

	struct RamWrite
	{
		int bank;
		int index;
		std::uint32_t value;
	};

	struct Case
	{
		std::string name;
		std::vector<std::uint32_t> program;
		// initial state
		std::uint32_t ac = 0;
		std::uint64_t p = 0;
		std::uint32_t ra0 = 0;
		std::uint32_t top = 0;
		std::uint32_t lop = 0;
		bool z = false;
		bool s = false;
		bool c = false;
		// expected state
		std::uint32_t endP = 0;
		bool expZ = false;
		bool expS = false;
		bool expC = false;
		std::uint32_t expRa0 = 0;
		std::uint32_t expRx = 0;
		std::uint64_t expP = 0;
		std::uint32_t expLop = 0;
		std::uint32_t expCt[BANKS] = {0, 0, 0, 0};
		std::vector<RamWrite> expRam;
		bool haveExpRa0 = false;
		bool haveExpRx = false;
		bool haveExpP = false;
		bool haveExpLop = false;
		bool haveExpCt = false;
	};

	bool runCase(const Case& cs)
	{
		auto eng = std::make_unique<saturn::ScuDspEngine>();

		// load the program into Program RAM
		for (size_t i = 0; i < cs.program.size(); ++i)
			eng->programRam[i] = cs.program[i];

		// set initial state
		eng->ac = cs.ac;
		eng->p = cs.p;
		eng->ra0 = cs.ra0;
		eng->top = cs.top;
		eng->lop = cs.lop;
		eng->_setBit(saturn::PCP_Z, cs.z);
		eng->_setBit(saturn::PCP_S, cs.s);
		eng->_setBit(saturn::PCP_C, cs.c);

		// start the program at PC 0
		eng->writeRegister(PCP_OFFSET, PCP_EX_LE);

		// run to completion
		eng->execute(MAX_STEPS);

		if (eng->executing())
		{
			std::cout << "FAIL " << cs.name << ": still executing after " << MAX_STEPS << " steps" << std::endl;
			return false;
		}

		// endP: the P field of pcp (low 8 bits) after END
		std::uint32_t endP = static_cast<std::uint32_t>(eng->pcp & PCP_P_MASK);
		if (endP != cs.endP)
		{
			std::cout << "FAIL " << cs.name << ": endP expected 0x" << std::hex << cs.endP
			          << " got 0x" << endP << std::dec << std::endl;
			return false;
		}

		// flags
		if (eng->flagZ() != cs.expZ)
		{
			std::cout << "FAIL " << cs.name << ": Z expected " << (cs.expZ ? 1 : 0)
			          << " got " << (eng->flagZ() ? 1 : 0) << std::endl;
			return false;
		}
		if (eng->flagS() != cs.expS)
		{
			std::cout << "FAIL " << cs.name << ": S expected " << (cs.expS ? 1 : 0)
			          << " got " << (eng->flagS() ? 1 : 0) << std::endl;
			return false;
		}
		if (eng->flagC() != cs.expC)
		{
			std::cout << "FAIL " << cs.name << ": C expected " << (cs.expC ? 1 : 0)
			          << " got " << (eng->flagC() ? 1 : 0) << std::endl;
			return false;
		}

		// ra0
		std::uint32_t expRa0 = cs.haveExpRa0 ? cs.expRa0 : cs.ra0;
		if (eng->ra0 != expRa0)
		{
			std::cout << "FAIL " << cs.name << ": ra0 expected 0x" << std::hex << expRa0
			          << " got 0x" << eng->ra0 << std::dec << std::endl;
			return false;
		}

		// rx
		std::uint32_t expRx = cs.haveExpRx ? cs.expRx : 0;
		if (static_cast<std::uint32_t>(eng->rx) != expRx)
		{
			std::cout << "FAIL " << cs.name << ": rx expected 0x" << std::hex << expRx
			          << " got 0x" << static_cast<std::uint32_t>(eng->rx) << std::dec << std::endl;
			return false;
		}

		// p (low 48 bits)
		std::uint64_t expP = cs.haveExpP ? cs.expP : cs.p;
		if ((eng->p & MASK48) != (expP & MASK48))
		{
			std::cout << "FAIL " << cs.name << ": p expected 0x" << std::hex << (expP & MASK48)
			          << " got 0x" << (eng->p & MASK48) << std::dec << std::endl;
			return false;
		}

		// lop
		std::uint32_t expLop = cs.haveExpLop ? cs.expLop : cs.lop;
		if (eng->lop != expLop)
		{
			std::cout << "FAIL " << cs.name << ": lop expected 0x" << std::hex << expLop
			          << " got 0x" << eng->lop << std::dec << std::endl;
			return false;
		}

		// ct
		if (cs.haveExpCt)
		{
			for (int b = 0; b < BANKS; ++b)
			{
				if (eng->ct[b] != cs.expCt[b])
				{
					std::cout << "FAIL " << cs.name << ": ct[" << b << "] expected 0x" << std::hex
					          << cs.expCt[b] << " got 0x" << eng->ct[b] << std::dec << std::endl;
					return false;
				}
			}
		}
		else
		{
			for (int b = 0; b < BANKS; ++b)
			{
				if (eng->ct[b] != 0)
				{
					std::cout << "FAIL " << cs.name << ": ct[" << b << "] expected 0x0 got 0x"
					          << std::hex << eng->ct[b] << std::dec << std::endl;
					return false;
				}
			}
		}

		// Data RAM: build the expected image and compare word by word
		std::array<std::array<std::uint32_t, BANK_WORDS>, BANKS> expMd{};
		for (const auto& w : cs.expRam)
			expMd[w.bank][w.index] = w.value;

		for (int b = 0; b < BANKS; ++b)
		{
			for (int i = 0; i < BANK_WORDS; ++i)
			{
				if (eng->md[b][i] != expMd[b][i])
				{
					std::cout << "FAIL " << cs.name << ": md[" << b << "][" << i << "] expected 0x"
					          << std::hex << expMd[b][i] << " got 0x" << eng->md[b][i] << std::dec
					          << std::endl;
					return false;
				}
			}
		}

		return true;
	}
} // namespace

int main()
{
	std::vector<Case> cases;

	// JMP's bits 29-26 are 0100, ADD: on the old dispatch ac+p=0 set Z and the JMP Z jumped
	cases.push_back({
		"jmp_z",
		{0xD3080003u, 0x00000000u, 0xF0000000u, 0xF0000000u},
		/* ac */ 0, /* p */ 0, /* ra0 */ 0, /* top */ 0, /* lop */ 0,
		/* z */ false, /* s */ false, /* c */ false,
		/* endP */ 3, /* expZ */ false, /* expS */ false, /* expC */ false,
		0, 0, 0, 0, {0, 0, 0, 0}, {},
		false, false, false, false, false
	});

	// the same JMP Z with Z=1: it jumps; the old dispatch's ADD of ac=1 cleared Z and it didn't
	cases.push_back({
		"jmp_z_control",
		{0xD3080003u, 0x00000000u, 0xF0000000u, 0xF0000000u},
		/* ac */ 1, /* p */ 0, /* ra0 */ 0, /* top */ 0, /* lop */ 0,
		/* z */ true, /* s */ false, /* c */ false,
		/* endP */ 4, /* expZ */ true, /* expS */ false, /* expC */ false,
		0, 0, 0, 0, {0, 0, 0, 0}, {},
		false, false, false, false, false
	});

	// MVI cheviman/saroo-clone#2,RA0: bits 29-26 are 0110, AD2: on the old dispatch ac+p=0 set Z
	cases.push_back({
		"mvi_ra0",
		{0x98000005u, 0xF0000000u},
		/* ac */ 0, /* p */ 0, /* ra0 */ 0, /* top */ 0, /* lop */ 0,
		/* z */ false, /* s */ false, /* c */ false,
		/* endP */ 2, /* expZ */ false, /* expS */ false, /* expC */ false,
		/* expRa0 */ 5, 0, 0, 0, {0, 0, 0, 0}, {},
		true, false, false, false, false
	});

	// MVI cheviman/saroo-clone#2,MC0: bits 29-26 are 0000, NOP, so the flags don't move on either dispatch (the control)
	cases.push_back({
		"mvi_mc0_control",
		{0x80000005u, 0xF0000000u},
		/* ac */ 0, /* p */ 0, /* ra0 */ 0, /* top */ 0, /* lop */ 0,
		/* z */ false, /* s */ false, /* c */ false,
		/* endP */ 2, /* expZ */ false, /* expS */ false, /* expC */ false,
		0, 0, 0, 0, {1, 0, 0, 0},
		{{0, 0, 5}},
		false, false, false, false, true
	});

	// MVI #3,MC1: bits 29-26 are 0001, AND: on the old dispatch ac&p=0 set Z and cleared C
	cases.push_back({
		"mvi_mc1",
		{0x84000007u, 0xF0000000u},
		/* ac */ 0, /* p */ 0, /* ra0 */ 0, /* top */ 0, /* lop */ 0,
		/* z */ false, /* s */ false, /* c */ true,
		/* endP */ 2, /* expZ */ false, /* expS */ false, /* expC */ true,
		0, 0, 0, 0, {0, 1, 0, 0},
		{{1, 0, 7}},
		false, false, false, false, true
	});

	// MVI #5,RX: bits 29-26 are 0100, ADD: on the old dispatch FFFFFFFF+1 set Z and C
	cases.push_back({
		"mvi_rx",
		{0x90000009u, 0xF0000000u},
		/* ac */ 0xFFFFFFFFu, /* p */ 1, /* ra0 */ 0, /* top */ 0, /* lop */ 0,
		/* z */ false, /* s */ false, /* c */ false,
		/* endP */ 2, /* expZ */ false, /* expS */ false, /* expC */ false,
		0, /* expRx */ 9, 0, 0, {0, 0, 0, 0}, {},
		false, true, false, false, false
	});

	// MVI cheviman/saturn-link#3,PL: bits 29-26 are 0101, SUB: on the old dispatch 0-1 set S and C (P is read before the MVI writes it)
	cases.push_back({
		"mvi_pl",
		{0x94000003u, 0xF0000000u},
		/* ac */ 0, /* p */ 1, /* ra0 */ 0, /* top */ 0, /* lop */ 0,
		/* z */ false, /* s */ false, /* c */ false,
		/* endP */ 2, /* expZ */ false, /* expS */ false, /* expC */ false,
		0, 0, /* expP */ 3, 0, {0, 0, 0, 0}, {},
		false, false, true, false, false
	});

	// MVI #6,LOP: bits 29-26 are 1010, SL: on the old dispatch 80000000 shifted left set Z and C
	cases.push_back({
		"mvi_lop",
		{0xA8000010u, 0xF0000000u},
		/* ac */ 0x80000000u, /* p */ 0, /* ra0 */ 0, /* top */ 0, /* lop */ 0,
		/* z */ false, /* s */ false, /* c */ false,
		/* endP */ 2, /* expZ */ false, /* expS */ false, /* expC */ false,
		0, 0, 0, /* expLop */ 0x10, {0, 0, 0, 0}, {},
		false, false, false, true, false
	});

	// MVI #3,RA0,Z with Z=0: no transfer; on the old dispatch its own AD2 set Z first and RA0 became 7
	cases.push_back({
		"mvi_cond_z",
		{0x9B080007u, 0xF0000000u},
		/* ac */ 0, /* p */ 0, /* ra0 */ 1, /* top */ 0, /* lop */ 0,
		/* z */ false, /* s */ false, /* c */ false,
		/* endP */ 2, /* expZ */ false, /* expS */ false, /* expC */ false,
		/* expRa0 */ 1, 0, 0, 0, {0, 0, 0, 0}, {},
		true, false, false, false, false
	});

	// the same MVI with Z=1: RA0 becomes 7; on the old dispatch AD2 of ac=1 cleared Z and RA0 stayed 1
	cases.push_back({
		"mvi_cond_z_control",
		{0x9B080007u, 0xF0000000u},
		/* ac */ 1, /* p */ 0, /* ra0 */ 1, /* top */ 0, /* lop */ 0,
		/* z */ true, /* s */ false, /* c */ false,
		/* endP */ 2, /* expZ */ true, /* expS */ false, /* expC */ false,
		/* expRa0 */ 7, 0, 0, 0, {0, 0, 0, 0}, {},
		true, false, false, false, false
	});

	// BTM with LOP=0 (no jump): bits 29-26 are 1000, SR: on the old dispatch 1 shifted right set Z and C
	cases.push_back({
		"btm",
		{0xE0000000u, 0xF0000000u},
		/* ac */ 1, /* p */ 0, /* ra0 */ 0, /* top */ 0, /* lop */ 0,
		/* z */ false, /* s */ false, /* c */ false,
		/* endP */ 2, /* expZ */ false, /* expS */ false, /* expC */ false,
		0, 0, 0, 0, {0, 0, 0, 0}, {},
		false, false, false, false, false
	});

	// the same BTM with ac=2: SR gives 1 with C=0, so the flags don't move on either dispatch (the control)
	cases.push_back({
		"btm_control",
		{0xE0000000u, 0xF0000000u},
		/* ac */ 2, /* p */ 0, /* ra0 */ 0, /* top */ 0, /* lop */ 0,
		/* z */ false, /* s */ false, /* c */ false,
		/* endP */ 2, /* expZ */ false, /* expS */ false, /* expC */ false,
		0, 0, 0, 0, {0, 0, 0, 0}, {},
		false, false, false, false, false
	});

	// LPS with LOP=0 (END runs once): bits 29-26 are 1010, SL: on the old dispatch 80000000 set Z and C
	cases.push_back({
		"lps",
		{0xE8000000u, 0xF0000000u},
		/* ac */ 0x80000000u, /* p */ 0, /* ra0 */ 0, /* top */ 0, /* lop */ 0,
		/* z */ false, /* s */ false, /* c */ false,
		/* endP */ 2, /* expZ */ false, /* expS */ false, /* expC */ false,
		0, 0, 0, 0, {0, 0, 0, 0}, {},
		false, false, false, false, false
	});

	// END: bits 29-26 are 1100, an undefined op, so the flags don't move on either dispatch (the control)
	cases.push_back({
		"end_control",
		{0xF0000000u},
		/* ac */ 0, /* p */ 0, /* ra0 */ 0, /* top */ 0, /* lop */ 0,
		/* z */ true, /* s */ true, /* c */ true,
		/* endP */ 1, /* expZ */ true, /* expS */ true, /* expC */ true,
		0, 0, 0, 0, {0, 0, 0, 0}, {},
		false, false, false, false, false
	});

	// an operation command's SUB (5-5) sets Z and JMP Z takes it; on the old dispatch the JMP's ADD (10) cleared Z
	cases.push_back({
		"op_flags_reach_jmp",
		{0x14000000u, 0xD3080004u, 0x00000000u, 0xF0000000u, 0xF0000000u},
		/* ac */ 5, /* p */ 5, /* ra0 */ 0, /* top */ 0, /* lop */ 0,
		/* z */ false, /* s */ false, /* c */ false,
		/* endP */ 5, /* expZ */ true, /* expS */ false, /* expC */ false,
		0, 0, 0, 0, {0, 0, 0, 0}, {},
		false, false, false, false, false
	});

	// MVI cheviman/saturn-link#2,LOP, then MVI cheviman/saturn-link#1,MC0 / BTM / NOP three times (TOP=1), then JMP Z,7: the body runs LOP+1 times and
	// Z=1 reaches the JMP; on the old dispatch the BTM's SR of ac=1 set C and the JMP's ADD cleared Z
	cases.push_back({
		"btm_loop",
		{0xA8000002u, 0x80000001u, 0xE0000000u, 0x00000000u, 0xD3080007u, 0x00000000u, 0xF0000000u, 0xF0000000u},
		/* ac */ 1, /* p */ 0, /* ra0 */ 0, /* top */ 1, /* lop */ 0,
		/* z */ true, /* s */ false, /* c */ false,
		/* endP */ 8, /* expZ */ true, /* expS */ false, /* expC */ false,
		0, 0, 0, /* expLop */ 0, {3, 0, 0, 0},
		{{0, 0, 1}, {0, 1, 1}, {0, 2, 1}},
		false, false, false, true, true
	});

	// MVI cheviman/saturn-link#3,LOP, LPS, MVI #5,MC1 (repeated LOP+1 = 4 times, p. 155), then JMP C,6: C=1 reaches the JMP; on
	// the old dispatch the MVI's AND cleared C and the JMP's ADD of 80000000 set S
	cases.push_back({
		"lps_loop",
		{0xA8000003u, 0xE8000000u, 0x84000009u, 0xD3200006u, 0x00000000u, 0xF0000000u, 0xF0000000u},
		/* ac */ 0x80000000u, /* p */ 0, /* ra0 */ 0, /* top */ 0, /* lop */ 0,
		/* z */ false, /* s */ false, /* c */ true,
		/* endP */ 7, /* expZ */ false, /* expS */ false, /* expC */ true,
		0, 0, 0, /* expLop */ 0, {0, 4, 0, 0},
		{{1, 0, 9}, {1, 1, 9}, {1, 2, 9}, {1, 3, 9}},
		false, false, false, true, true
	});

	int passed = 0;
	for (const auto& cs : cases)
	{
		if (runCase(cs))
		{
			std::cout << "PASS " << cs.name << std::endl;
			++passed;
		}
	}

	std::cout << passed << "/" << cases.size() << " passed" << std::endl;
	return passed == static_cast<int>(cases.size()) ? 0 : 1;
}
