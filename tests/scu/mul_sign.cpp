/**
 *    Name:         mul_sign.cpp
 *    Description:  SCU DSP: the multiplier takes RX and RY as 32-bit two's complement (#196), and AD2 cuts its sum to
 *                  48 bits before Z. The expected products and flags are worked out from the SCU User's Manual
 *                  (ST-097-R5, third version): MOV SImm,[d] sign-extends bit 7 to D31 (p. 117), MVI's Imm is signed
 *                  25-bit data (p. 120), PH:PL is 48 bits and PH extends PL by sign (Figure 4.1, p. 75; MOV [s],P,
 *                  p. 107), AD2 adds [ACH][ACL] and [PH][PL] and sets Z "when operation result is 0" (p. 97).
 *                  Jo Engine's benchmark checks its DSP's dot products against the CPU's signed ones (cheviman/saturn-fullset#81).
 *                  The control: the same test against scu.h with RX and RY declared unsigned again must fail.
 *    Version:      0.1.0
 *    Created:      08-12-2026
 *    Modified:     08-12-2026
 *    Author:       Sebastian Toyos
 */
#include "scu/scu.h"

#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace
{
	// the Program Control Port offset (scu.h)
	constexpr std::uint32_t PCP_OFFSET = 0x80u;
	// EX + LE with the P field 0: starts the program at PC 0 (scu.h, _writeControl)
	constexpr std::uint32_t PCP_EX_LE = (1u << saturn::PCP_EX) | (1u << saturn::PCP_LE);
	// the longest program is 6 commands; one that never reaches END fails instead of hanging
	constexpr int MAX_STEPS = 32;
	// 48-bit registers are compared on their low 48 bits (scu.h)
	constexpr std::uint64_t MASK48 = 0xFFFFFFFFFFFFULL;

	// The operation command (Figure 4.5, p. 92): bits 31-30 00, ALU 29-26, X-bus 25-20, Y-bus 19-14, D1-bus 13-0.
	// The source fields name a data RAM bank at its CT, without CT++: 000 M0, 001 M1, 010 M2, 011 M3.
	constexpr std::uint32_t SRC_M0 = 0x0, SRC_M1 = 0x1, SRC_M2 = 0x2;
	constexpr std::uint32_t ALU_OR = 0x2u << 26;              // OR, 0010
	constexpr std::uint32_t ALU_AD2 = 0x6u << 26;             // AD2, 0110
	constexpr std::uint32_t X_MOV_S_X = 1u << 25;             // MOV [s],X: bit 25, source in bits 22-20
	constexpr int X_SRC_SHIFT = 20;
	constexpr std::uint32_t X_MOV_MUL_P = 0x2u << 23;         // MOV MUL,P: bits 24-23 = 10
	constexpr std::uint32_t Y_MOV_S_Y = 1u << 19;             // MOV [s],Y: bit 19, source in bits 16-14
	constexpr std::uint32_t Y_MOV_ALU_A = 0x2u << 17;         // MOV ALU,A: bits 18-17 = 10
	constexpr std::uint32_t Y_MOV_S_A = 0x3u << 17;           // MOV [s],A: bits 18-17 = 11, source in bits 16-14
	constexpr int Y_SRC_SHIFT = 14;
	// MVI Imm,[d] (Figure 4.6, p. 120): bits 31-30 10, destination 29-26 (0100 RX), bit 25 0, Imm 24-0
	constexpr std::uint32_t MVI = 0x2u << 30;
	constexpr std::uint32_t MVI_RX = 0x4u << 26;
	constexpr std::uint32_t MVI_IMM_MASK = 0x1FFFFFFu;
	// END (p. 157): 1111 in bits 31-28
	constexpr std::uint32_t END = 0xF0000000u;

	struct Case
	{
		std::string name;
		std::vector<std::uint32_t> program;
		std::uint32_t m0 = 0, m1 = 0, m2 = 0;   // data RAM banks 0-2, word 0
		std::uint64_t expP;                      // P after the program, its low 48 bits
		bool checkAd2 = false;                   // AD2's AC and flags, for the AD2 case
		std::uint64_t expAc = 0;
		bool expZ = false, expS = false, expC = false;
	};

	std::uint64_t product48(std::int64_t x, std::int64_t y)
	{
		return static_cast<std::uint64_t>(x * y) & MASK48;
	}

	// MOV M1,X and MOV M0,Y, then MOV MUL,P: the multiplier's output is the product of the RX and RY the step
	// before left (scu.cpp, step()), so P holds M1 x M0
	Case fromRam(const std::string& name, std::int32_t x, std::int32_t y)
	{
		Case c;
		c.name = name;
		c.m1 = static_cast<std::uint32_t>(x);
		c.m0 = static_cast<std::uint32_t>(y);
		c.program = {X_MOV_S_X | (SRC_M1 << X_SRC_SHIFT) | Y_MOV_S_Y | (SRC_M0 << Y_SRC_SHIFT), X_MOV_MUL_P, END};
		c.expP = product48(x, y);
		return c;
	}

	bool runCase(const Case& cs)
	{
		auto eng = std::make_unique<saturn::ScuDspEngine>();
		for(size_t i = 0; i < cs.program.size(); ++i)
			eng->programRam[i] = cs.program[i];
		eng->md[0][0] = cs.m0;
		eng->md[1][0] = cs.m1;
		eng->md[2][0] = cs.m2;
		eng->writeRegister(PCP_OFFSET, PCP_EX_LE);
		eng->execute(MAX_STEPS);

		if(eng->executing())
		{
			std::cout << "FAIL " << cs.name << ": still executing after " << MAX_STEPS << " steps" << std::endl;
			return false;
		}
		const std::uint64_t p = eng->p & MASK48;
		if(p != cs.expP)
		{
			std::cout << "FAIL " << cs.name << ": P expected 0x" << std::hex << cs.expP << " got 0x" << p << std::dec
				<< std::endl;
			return false;
		}
		if(cs.checkAd2)
		{
			const std::uint64_t ac = eng->ac & MASK48;
			if(ac != cs.expAc || eng->flagZ() != cs.expZ || eng->flagS() != cs.expS || eng->flagC() != cs.expC)
			{
				std::cout << "FAIL " << cs.name << ": AC/Z/S/C expected 0x" << std::hex << cs.expAc << std::dec << "/"
					<< cs.expZ << "/" << cs.expS << "/" << cs.expC << " got 0x" << std::hex << ac << std::dec << "/"
					<< eng->flagZ() << "/" << eng->flagS() << "/" << eng->flagC() << std::endl;
				return false;
			}
		}
		std::cout << "ok " << cs.name << std::endl;
		return true;
	}
}

int main()
{
	std::vector<Case> cases;

	// The rows with a negative operand: unsigned, -3 x 5 is FFFFFFFDH x 5 = 4FFFFFFF1H, not -15.
	cases.push_back(fromRam("neg_x", -3, 5));
	cases.push_back(fromRam("neg_y", 3, -5));
	cases.push_back(fromRam("neg_both", -3, -5));
	cases.push_back(fromRam("neg_x_wide", -0x10000, 0x10000));
	cases.push_back(fromRam("min_x", INT32_MIN, 2));
	// The rows the sign doesn't change (the test's own control: they pass with the registers unsigned too).
	cases.push_back(fromRam("pos", 3, 5));
	cases.push_back(fromRam("pos_max", INT32_MAX, INT32_MAX));

	// RX from MVI's signed immediate (p. 120): MVI #-3,RX; MOV M0,Y; MOV MUL,P.
	{
		Case c;
		c.name = "mvi_rx";
		c.m0 = 5;
		c.program = {MVI | MVI_RX | (static_cast<std::uint32_t>(-3) & MVI_IMM_MASK), Y_MOV_S_Y | (SRC_M0 << Y_SRC_SHIFT),
			X_MOV_MUL_P, END};
		c.expP = product48(-3, 5);
		cases.push_back(c);
	}

	// AD2 of an AC that ALU results cut at bit 47 and a P of 15 (3 x 5, the same signed or not): -15 + 15 is 0 in
	// 48 bits, so Z is 1 and the carry out of bit 47 is 1 (p. 97). MOV M2,A loads -15 sign-extended; OR with P 0 and
	// MOV ALU,A leave it cut at 48 bits (ALU results are [ACH][ACL]); then RX 3, RY 5, P = MUL, AD2 into A.
	{
		Case c;
		c.name = "ad2_zero";
		c.m2 = static_cast<std::uint32_t>(-15);
		c.m1 = 3;
		c.m0 = 5;
		c.program = {
			Y_MOV_S_A | (SRC_M2 << Y_SRC_SHIFT),
			ALU_OR | Y_MOV_ALU_A | X_MOV_S_X | (SRC_M1 << X_SRC_SHIFT),
			Y_MOV_S_Y | (SRC_M0 << Y_SRC_SHIFT),
			X_MOV_MUL_P,
			ALU_AD2 | Y_MOV_ALU_A,
			END};
		c.expP = 15;
		c.checkAd2 = true;
		c.expAc = 0;
		c.expZ = true;
		c.expS = false;
		c.expC = true;
		cases.push_back(c);
	}

	int failed = 0;
	for(const Case& c : cases)
		if(!runCase(c))
			failed++;
	std::cout << "SCU DSP multiplier sign and AD2: " << cases.size() << " cases, " << failed << " failed" << std::endl;
	return failed == 0 ? 0 : 1;
}
