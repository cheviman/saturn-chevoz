/**
 *    Name:         dsp_end.cpp
 *    Description:  SCU DSP: the program end interrupt flag E (PPAF bit 18) is cleared by the CPU's write of 0 to it,
 *                  so each run that ends with ENDI after such a write interrupts again (#468). The reference is the
 *                  Saturn technical bulletin No. 26 (SCU): when the DSP is activated, 0 is set to E, and with E at 1
 *                  the program's ENDI raises no termination interrupt. Sonic R's loader
 *                  writes 0 to PPAF before each program; with E kept on every write it hung after its first ENDI.
 *    Version:      0.1.0
 *    Created:      05-12-2026
 *    Modified:     05-12-2026
 *    Author:       Sebastian Toyos
 */
#include "scu/scu.h"

#include <cstdint>
#include <iostream>
#include <memory>
#include <string>

namespace
{
	// the Program Control Port offset (scu.h)
	constexpr std::uint32_t PCP_OFFSET = 0x80u;
	// EX + LE with the P field 0 and E (bit 18) written as 0: starts the program at PC 0 (scu.h, _writeControl)
	constexpr std::uint32_t PCP_EX_LE = (1u << saturn::PCP_EX) | (1u << saturn::PCP_LE);
	// the same start with bit 18 written as 1, as a start that ORs EX into the value it read leaves it
	constexpr std::uint32_t PCP_EX_LE_E = PCP_EX_LE | (1u << saturn::PCP_E);
	// E as the port reads it back (bit 18 is in the read mask, scu.cpp readRegister)
	constexpr std::uint32_t PCP_E_BIT = 1u << saturn::PCP_E;
	// ENDI: the end commands' 1111 in bits 31-28 and bit 27 set for the interrupt (SCU User's Manual 4.12, p. 156)
	constexpr std::uint32_t ENDI = 0xF8000000u;
	// a one-command program; a run that never reaches ENDI fails instead of hanging
	constexpr int MAX_STEPS = 8;

	// One run of the program from PC 0 after the given write of the port.
	void run(saturn::ScuDspEngine& eng, std::uint32_t start)
	{
		eng.writeRegister(PCP_OFFSET, start);
		eng.execute(MAX_STEPS);
	}
}

int main()
{
	int failures = 0;
	auto fail = [&failures](const std::string& what) { std::cout << "FAIL " << what << std::endl; failures++; };

	auto eng = std::make_unique<saturn::ScuDspEngine>();
	eng->programRam[0] = ENDI;
	int ends = 0;
	eng->onFinish = [&ends]() { ends++; };

	// First run: E starts at 0 (the port's initial value 00000000H, Figure 3.14), ENDI sets it and interrupts.
	run(*eng, PCP_EX_LE);
	if (eng->executing()) fail("the first run did not reach ENDI");
	if (ends != 1) fail("the first ENDI gave " + std::to_string(ends) + " interrupts, not 1");
	if ((eng->readRegister(PCP_OFFSET) & PCP_E_BIT) == 0) fail("E reads 0 after the first ENDI");

	// The bulletin's sequence, as Sonic R's loader does it: 0 written to the port, then the start. E is 0 again
	// and the second ENDI interrupts.
	eng->writeRegister(PCP_OFFSET, 0);
	if ((eng->readRegister(PCP_OFFSET) & PCP_E_BIT) != 0) fail("E still reads 1 after 0 was written to it");
	run(*eng, PCP_EX_LE);
	if (ends != 2) fail("the second ENDI after E was written 0 gave " + std::to_string(ends - 1) + " interrupts, not 1");

	// The control: a start that writes bit 18 as 1 leaves E at 1, so its ENDI is held back by the gate the
	// bulletin describes. Whether that write would set E from 0 is not known (scu.cpp's //?); here E is 1 already.
	const int before = ends;
	run(*eng, PCP_EX_LE_E);
	if (eng->executing()) fail("the control run did not reach ENDI");
	if (ends != before) fail("the control: an ENDI with E left at 1 interrupted");

	if (failures != 0)
	{
		std::cout << "scu_dsp_end: " << failures << " failed" << std::endl;
		return 1;
	}
	std::cout << "scu_dsp_end: E cleared by a write of 0, two ENDI interrupts, the control held back" << std::endl;
	return 0;
}
