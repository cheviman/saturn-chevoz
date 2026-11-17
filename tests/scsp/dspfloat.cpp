/**
 *    Name:         dspfloat.cpp
 *    Description:  The SCSP DSP's float conversions against htmlsaturn's (the cases come from
 *                  export-dspfloat.mjs): dspFloatAInteger on all 65,536 inputs, integerADspFloat on all
 *                  2^24 inputs, compared as one FNV-1a hash per block of 65,536.
 *    Version:      0.1.0
 *    Created:      17-11-2026
 *    Modified:     17-11-2026
 *    Author:       Sebastian Toyos
 */
#include "scsp/scsp.h"

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

int main(int argc, char** argv)
{
	if(argc < 2)
	{
		std::cerr << "Usage: " << argv[0] << " <case file from export-dspfloat.mjs>" << std::endl;
		return 2;
	}
	std::ifstream in(argv[1]);
	if(!in)
	{
		std::cerr << "can't read " << argv[1] << std::endl;
		return 2;
	}
	int checked = 0, failed = 0;
	std::string line;
	while(std::getline(in, line))
	{
		if(line.empty() || line[0] == '#') continue;
		std::istringstream s(line);
		char kind;
		uint32_t a, expected;
		s >> kind >> std::hex >> a >> expected;
		uint32_t got;
		if(kind == 'F')
			got = static_cast<uint32_t>(saturn::dspFloatAInteger(static_cast<int>(a)));
		else
		{
			uint32_t h = 0x811C9DC5u;   // the hash of export-dspfloat.mjs
			for(uint32_t i = 0; i < 0x10000; i++)
			{
				const uint32_t r = static_cast<uint32_t>(saturn::integerADspFloat(static_cast<int>(a * 0x10000 + i))) & 0xFFFF;
				h = (h ^ (r & 0xFF)) * 0x01000193u;
				h = (h ^ (r >> 8)) * 0x01000193u;
			}
			got = h;
		}
		checked++;
		if(got != expected)
		{
			if(failed < 20)
				std::printf("%s %x: expected %x, got %x\n", kind == 'F' ? "dspFloatAInteger" : "integerADspFloat block", a, expected, got);
			failed++;
		}
	}
	std::printf("SCSP DSP floats against htmlsaturn: %d checked, %d failed\n", checked, failed);
	return failed == 0 && checked > 0 ? 0 : 1;
}
