/**
 *    Name:         dsp_dma_program.cpp
 *    Description:  SCU DSP: a program loads another program into program RAM through the DMA, in each of the four
 *                  forms of the D0 -> RAM command, and runs it (#241). The expected values come from the SCU User's
 *                  Manual (ST-097-R5, third version), p. 89 "Loading a Program by the DMA command": MVI Imm,[RA0]
 *                  sets the external transfer address, DMA D0,[PRG],SImm sets the word count and begins the transfer,
 *                  MVI Imm,[PC] sets the program's start address; the PRG selection is bit 10 of the DMA command
 *                  (pp. 134, 136, 138), and the four forms are pp. 132 (immediate count), 136 (immediate, hold), 134
 *                  (count from data RAM), 138 (count from data RAM, hold). Hold: RA0 keeps its start value (p. 87,
 *                  Table 4.6). Where the loaded words go in program RAM is not given by those pages; the test takes
 *                  program RAM address 0 (scu.cpp's choice for #241, a //? there), so the case checks the order of
 *                  the words from that address. The control: the same test against scu.cpp's decoding before #241
 *                  (bits 14-10 / 14-11, which ignore bit 10) must fail: the immediate form moves nothing, and the
 *                  held one and the count-from-RAM forms write data RAM 0 instead of program RAM (4 of 4 fail).
 *    Version:      0.1.0
 *    Created:      21-12-2026
 *    Modified:     21-12-2026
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
	// EX + LE, with the loader's address in the P field: starts the program there (scu.h, _writeControl)
	constexpr std::uint32_t PCP_EX_LE = (1u << saturn::PCP_EX) | (1u << saturn::PCP_LE);
	// the loader is four commands and the loaded program three, plus the delay slot of the jump: under 64
	constexpr int MAX_STEPS = 64;

	// MVI unconditional (Figure 4.6, p. 120): 10 in bits 31-30, the destination in 29-26, 0 in 25, the immediate in
	// 24-0.
	constexpr std::uint32_t MVI = 0x80000000u;
	constexpr int MVI_DEST_SHIFT = 26;
	// the MVI destinations used here (p. 121): 0000 MC0 (data RAM 0, CT0++), 0110 RA0, 1100 PC (TOP takes the PC and
	// the program jumps, after one delay slot)
	constexpr std::uint32_t MVI_MC0 = 0x0u << MVI_DEST_SHIFT;
	constexpr std::uint32_t MVI_RA0 = 0x6u << MVI_DEST_SHIFT;
	constexpr std::uint32_t MVI_PC = 0xCu << MVI_DEST_SHIFT;
	// the immediate's width (p. 120): 25 bits
	constexpr std::uint32_t IMM_MASK = 0x01FFFFFFu;
	// NOP (an operation command with no operation) and END (p. 157)
	constexpr std::uint32_t NOP = 0x00000000u;
	constexpr std::uint32_t END = 0xF0000000u;

	// The DMA command (Figures 4.8 and 4.9, p. 131): 1100 in bits 31-28, the add number in 17-15, hold in 14, the
	// count's format in 13 (0 an immediate in 7-0, 1 a data RAM bank in 2-0), the direction in 12 (0: D0 to RAM,
	// pp. 132, 134), the PRG selection in 10 (pp. 134, 136, 138: 1 the program RAM, with bits 9-8 at 00).
	constexpr std::uint32_t DMA = 0xCu << 28;
	constexpr int ADD_SHIFT = 15;
	constexpr std::uint32_t HOLD = 1u << 14;
	constexpr std::uint32_t COUNT_FROM_RAM = 1u << 13;
	constexpr std::uint32_t PRG = 1u << 10;
	// the add field's value (pp. 132, 134): 001 add 1, one long word
	constexpr std::uint32_t ADD_1 = 0x1;
	// the count's data RAM bank (pp. 134, 138): 010 M2, CT2 unchanged; 110 MC2, CT2++ after the read
	constexpr std::uint32_t COUNT_BANK = 2;
	constexpr std::uint32_t COUNT_M2 = 0x2;
	constexpr std::uint32_t COUNT_MC2 = 0x6;
	constexpr std::uint32_t COUNT = 3;

	// the loaded program's image, three long words in work RAM-H (Figure 1.3, p. 4); the byte address is long-word
	// aligned, so RA0 (p. 87: it counts long words) takes it divided by 4
	constexpr std::uint32_t IMAGE_BASE = 0x06010000u;
	constexpr std::uint32_t IMAGE_WORDS = 3;
	// what the bus gives back beyond the image, so a read outside it is visible
	constexpr std::uint32_t OUTSIDE_TAG = 0xDEADBEEFu;
	// the loaded program's two values, each with the case's index mixed in (p. 120: the immediate is data)
	constexpr std::uint32_t VALUE0 = 0x1A5A5u;
	constexpr std::uint32_t VALUE1 = 0x2B6B6u;

	// the loader's four commands in program RAM, from PC 0xF0
	constexpr std::uint32_t LOADER_PC = 0xF0;
	constexpr std::uint32_t LOADER_STEPS = 4;

	struct Case
	{
		std::string name;
		std::uint32_t command;
		bool hold;
		// CT2 after the count's read: 0 with M2, 1 with MC2 (p. 134)
		std::uint32_t expCt2;
	};

	void addCase(std::vector<Case>& cases, const std::string& name, std::uint32_t command, bool hold,
		std::uint32_t expCt2)
	{
		Case c;
		c.name = name;
		c.command = command;
		c.hold = hold;
		c.expCt2 = expCt2;
		cases.push_back(c);
	}

	bool runCase(const Case& cs, std::uint32_t caseIndex)
	{
		auto eng = std::make_unique<saturn::ScuDspEngine>();
		// the loaded program's image: word i is the i-th command, the last END (p. 157)
		std::vector<std::uint32_t> image = {
			MVI | MVI_MC0 | ((VALUE0 + caseIndex) & IMM_MASK),
			MVI | MVI_MC0 | ((VALUE1 + caseIndex) & IMM_MASK),
			END
		};
		std::vector<std::uint32_t> reads;
		eng->connectBus(
			[&image, &reads](std::uint32_t a) -> std::uint32_t {
				reads.push_back(a);
				std::uint32_t off = a - IMAGE_BASE;
				return off < image.size() * 4u ? image[off / 4] : OUTSIDE_TAG;
			},
			[](std::uint32_t, std::uint32_t) {},
			[](std::uint32_t, std::uint16_t) {});
		// the count from data RAM, for the two forms that read it (pp. 134, 138)
		eng->md[COUNT_BANK][0] = COUNT;
		// the loader: RA0 <- the image's address, the DMA under test, the jump to the loaded program and its delay slot
		const std::uint32_t loader[LOADER_STEPS] = {MVI | MVI_RA0 | (IMAGE_BASE / 4), cs.command, MVI | MVI_PC | 0, NOP};
		for(std::uint32_t i = 0; i < LOADER_STEPS; i++)
			eng->programRam[LOADER_PC + i] = loader[i];
		// every command the DSP runs, in order (scu.h, stepHook)
		std::vector<std::uint32_t> pcs;
		eng->stepHook = [&pcs](const saturn::ScuDspEngine&, std::uint32_t pc, std::uint32_t) { pcs.push_back(pc); };
		eng->writeRegister(PCP_OFFSET, PCP_EX_LE | LOADER_PC);
		eng->execute(MAX_STEPS);

		// what the pages above say the case must leave behind
		std::vector<std::uint32_t> expReads = {IMAGE_BASE, IMAGE_BASE + 4, IMAGE_BASE + 8};
		std::vector<std::uint32_t> expPcs = {LOADER_PC, LOADER_PC + 1, LOADER_PC + 2, LOADER_PC + 3, 0, 1, 2};
		std::uint32_t expRa0 = IMAGE_BASE / 4 + (cs.hold ? 0 : COUNT);
		bool ok = reads == expReads;
		for(std::uint32_t i = 0; ok && i < IMAGE_WORDS; i++)
			ok = eng->programRam[i] == image[i];
		ok = ok && eng->programRam[IMAGE_WORDS] == 0;
		for(std::uint32_t i = 0; ok && i < LOADER_STEPS; i++)
			ok = eng->programRam[LOADER_PC + i] == loader[i];
		ok = ok && pcs == expPcs;
		ok = ok && eng->md[0][0] == (VALUE0 + caseIndex) && eng->md[0][1] == (VALUE1 + caseIndex);
		ok = ok && eng->ct[0] == IMAGE_WORDS - 1;
		ok = ok && eng->ct[COUNT_BANK] == cs.expCt2;
		ok = ok && eng->ra0 == expRa0;
		ok = ok && ((eng->pcp >> saturn::PCP_EX) & 1) == 0;
		ok = ok && ((eng->pcp >> saturn::PCP_T0) & 1) == 0;
		if(ok)
		{
			std::cout << "ok " << cs.name << std::endl;
			return true;
		}
		std::cout << "FAIL " << cs.name << ": RA0 expected 0x" << std::hex << expRa0 << " got 0x" << eng->ra0
			<< ", CT0 " << std::dec << static_cast<int>(eng->ct[0]) << ", CT" << std::dec << COUNT_BANK << " "
			<< static_cast<int>(eng->ct[COUNT_BANK]) << ", ended "
			<< (((eng->pcp >> saturn::PCP_EX) & 1) == 0 ? "yes" : "no") << ", T0 "
			<< (((eng->pcp >> saturn::PCP_T0) & 1) == 0 ? "0" : "1");
		std::cout << "\n  program RAM: expected";
		for(std::uint32_t i = 0; i < IMAGE_WORDS; i++)
			std::cout << " [" << std::hex << i << "] " << image[i];
		std::cout << ", got";
		for(std::uint32_t i = 0; i < IMAGE_WORDS + 1; i++)
			std::cout << " [" << std::hex << i << "] " << eng->programRam[i];
		std::cout << std::dec << "\n  PCs: expected";
		for(std::uint32_t i = 0; i < expPcs.size(); i++)
			std::cout << " " << std::hex << expPcs[i];
		std::cout << ", got";
		for(size_t i = 0; i < pcs.size(); i++)
			std::cout << " " << std::hex << pcs[i];
		std::cout << std::dec << "\n  reads: expected";
		for(std::uint32_t i = 0; i < expReads.size(); i++)
			std::cout << " " << std::hex << expReads[i];
		std::cout << ", got";
		for(size_t i = 0; i < reads.size(); i++)
			std::cout << " " << std::hex << reads[i];
		std::cout << std::dec << "\n  data RAM 0: expected 0x" << std::hex << (VALUE0 + caseIndex) << ", 0x"
			<< (VALUE1 + caseIndex) << ", got 0x" << eng->md[0][0] << ", 0x" << eng->md[0][1] << std::dec << std::endl;
		return false;
	}
}

int main()
{
	std::vector<Case> cases;
	// the four forms of the D0 -> RAM DMA command (pp. 132, 134, 136, 138), each with its count field
	addCase(cases, "imm", DMA | (ADD_1 << ADD_SHIFT) | PRG | COUNT, false, 0);
	addCase(cases, "imm_hold", DMA | (ADD_1 << ADD_SHIFT) | HOLD | PRG | COUNT, true, 0);
	addCase(cases, "from_ram", DMA | (ADD_1 << ADD_SHIFT) | COUNT_FROM_RAM | PRG | COUNT_MC2, false, 1);
	addCase(cases, "from_ram_hold", DMA | (ADD_1 << ADD_SHIFT) | COUNT_FROM_RAM | HOLD | PRG | COUNT_M2, true, 0);

	int failed = 0;
	for(size_t i = 0; i < cases.size(); i++)
		if(!runCase(cases[i], static_cast<std::uint32_t>(i)))
			failed++;
	std::cout << "SCU DSP DMA program load, four forms: " << cases.size() << " cases, " << failed << " failed"
		<< std::endl;
	return failed == 0 ? 0 : 1;
}
