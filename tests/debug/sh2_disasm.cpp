/**
 *    Name:         sh2_disasm.cpp
 *    Description:  The SH-2 disassembler's test program (#92): writes the listing of every 16-bit word, word N at the
 *                  address 2 N, for tests/debug/sh2_disasm.py to assemble back; with --swap, MOV Rm,Rn's row has its
 *                  operands swapped, the control. Without an output file it checks sh2Listing's notes.
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */
#include "debug/sh2_disasm.h"

#include <cstdio>
#include <cstring>
#include <iostream>

using namespace saturn::debug;

static int failures = 0;

static void expect(bool ok, const std::string& what)
{
	if(ok) return;
	std::cerr << "FAIL " << what << std::endl;
	failures++;
}

int main(int argc, char** argv)
{
	if(argc > 1)
	{
		const bool swap = argc > 2 && std::strcmp(argv[2], "--swap") == 0;
		std::FILE* out = std::fopen(argv[1], "w");
		if(!out) return 2;
		for(uint32_t word = 0; word < 0x10000; word++)
		{
			const uint32_t pc = word * 2;
			const Sh2Code code = swap && (word & 0xF00F) == 0x6003 ? sh2Format((uint16_t)word, pc, "0110nnnnmmmm0011", "MOV Rn,Rm")
				: sh2Disassemble((uint16_t)word, pc);
			// The address as the distance from the instruction, which as resolves where it stands.
			std::fprintf(out, "%u\t%ld\t%s\n", code.data ? 1u : 0u,
				code.hasAddress ? (long)(int32_t)(code.address - pc) : 0L, code.text.c_str());
		}
		return std::fclose(out) == 0 ? 0 : 2;
	}

	// A listing over our own words: a call through a literal, a branch back, a word that is no instruction.
	const uint16_t program[] = { 0xD101, 0x410B, 0xAFFC, 0x0009, 0x0600, 0x4000, 0x0000 };
	const auto read = [&](uint32_t at, uint16_t& word)
	{
		if(at < 0x06000000 || at >= 0x06000000 + sizeof program) return false;
		word = program[(at - 0x06000000) / 2];
		return true;
	};
	const auto name = [](uint32_t at) { return at == 0x06004000 ? std::string("_main") : at < 0x0600000A ? std::string("_start") : std::string(); };
	const std::vector<Sh2Line> lines = sh2Listing(0x06000001, 16, read, name);
	expect(lines.size() == 7 && lines[0].pc == 0x06000000, "from an even address to where the words end");
	expect(lines[0].code.text == "mov.l 0x06000008,r1" && lines[0].note == "= 0x06004000 <_main>",
		"a literal's address, value and name: " + lines[0].code.text + " " + lines[0].note);
	expect(lines[1].code.text == "jsr @r1" && lines[1].note.empty() && lines[1].name == "_start", "a register operand: " + lines[1].code.text);
	expect(lines[2].code.text == "bra 0x06000000" && lines[2].note == "<_start>", "a branch's target and its name: " + lines[2].code.text + " " + lines[2].note);
	expect(lines[6].code.data && lines[6].code.text == ".word 0x0000", "a word no instruction has: " + lines[6].code.text);
	expect(sh2Listing(0x06000000, 2, read, {}).size() == 2, "as many as asked, with no names");
	if(failures) std::cerr << failures << " failed" << std::endl;
	else std::cout << "sh2 disasm: every check passed" << std::endl;
	return failures ? 1 : 0;
}
