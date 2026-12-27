/**
 *    Name:         data_port.cpp
 *    Description:  SCU DSP: the address of the data RAM's ports is one 8-bit count, page in bits 7-6 and word in 5-0
 *                  (SCU User's Manual, ST-097-R5, third version: Figure 3.16 and Table 3.5, p. 53; RA7-0 in the
 *                  register map), that goes up 1 on each access to the data port (p. 54; Figure 2.20, p. 37), writes
 *                  and reads alike. So a run of accesses goes from the end of a page into the next one (#353).
 *                  The control: the same test against scu.cpp with the count held in its page (the native before
 *                  #353) must fail: the third word lands in word 0 of the page it started in.
 *    Version:      0.1.0
 *    Created:      27-12-2026
 *    Modified:     27-12-2026
 *    Author:       Sebastian Toyos
 */
#include "scu/scu.h"

#include <cstdint>
#include <iostream>
#include <memory>

namespace
{
	// the ports' offsets (3.3, pp. 51-54): data RAM address and data
	constexpr std::uint32_t OFF_PDA = 0x88, OFF_PDD = 0x8C;
	// two words before the end of page 0, two after
	constexpr std::uint32_t START = 0x3E;
	constexpr std::uint32_t COUNT = 4;
	constexpr std::uint32_t TAG = 0xC0DE0000u;
	// a whole data RAM, as X-Men vs. Street Fighter writes it from address 0
	constexpr std::uint32_t ALL = 0x100;

	int failed = 0;

	void check(const char* name, std::uint32_t got, std::uint32_t expected)
	{
		if(got == expected) return;
		std::cout << "FAIL " << name << ": expected 0x" << std::hex << expected << " got 0x" << got << std::dec << std::endl;
		failed++;
	}
}

int main()
{
	auto eng = std::make_unique<saturn::ScuDspEngine>();

	eng->writeRegister(OFF_PDA, START);
	for(std::uint32_t i = 0; i < COUNT; i++)
		eng->writeRegister(OFF_PDD, TAG | i);
	check("write page 0 word 3EH", eng->md[0][0x3E], TAG | 0);
	check("write page 0 word 3FH", eng->md[0][0x3F], TAG | 1);
	check("write page 1 word 00H", eng->md[1][0x00], TAG | 2);
	check("write page 1 word 01H", eng->md[1][0x01], TAG | 3);
	check("page 0 word 00H untouched", eng->md[0][0x00], 0);

	eng->writeRegister(OFF_PDA, START);
	for(std::uint32_t i = 0; i < COUNT; i++)
		check("read across the page", eng->readRegister(OFF_PDD), TAG | i);

	eng->writeRegister(OFF_PDA, 0);
	for(std::uint32_t i = 0; i < ALL; i++)
		eng->writeRegister(OFF_PDD, TAG | i);
	for(std::uint32_t i = 0; i < ALL; i++)
		check("the whole data RAM from 00H", eng->md[i >> 6][i & 0x3F], TAG | i);

	std::cout << "SCU DSP data RAM port: " << failed << " failed" << std::endl;
	return failed == 0 ? 0 : 1;
}
