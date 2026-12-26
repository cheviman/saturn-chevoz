/**
 *    Name:         sh2_disasm.h
 *    Description:  The SH-2 disassembler (#92), over the table the core dispatches on (sh2/sh2-ops.def): one list of
 *                  codes and mnemonics for both. The text is GNU as's (sh2eb-elf-as assembles it back), with a
 *                  branch's and a PC-relative operand's address written as such. It depends on neither the Session nor
 *                  the machine: the caller gives the words and, if it has them, the names.
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace saturn
{
namespace debug
{
	struct Sh2Code
	{
		std::string text;           // "mov.l 0x06004010,r1"; ".word 0x0000" for a code the table has no row for
		bool data = false;          // no instruction has this word
		bool hasAddress = false;    // the text names an address: a branch's target or a PC-relative operand's
		uint32_t address = 0;
		int literal = 0;            // the bytes a PC-relative load reads there (MOV.W 2, MOV.L 4), else 0
	};
	Sh2Code sh2Disassemble(uint16_t word, uint32_t pc);
	// One row of the table applied to a word: `code` its 16 characters (0, 1, n, m, i, d) and `mnemonic` its text.
	// sh2Disassemble is this with the word's row; the test's control gives it a row with its operands swapped.
	Sh2Code sh2Format(uint16_t word, uint32_t pc, const char* code, const char* mnemonic);

	struct Sh2Line
	{
		uint32_t pc = 0;
		uint16_t word = 0;
		Sh2Code code;
		// What the address is: its name when `name` gives one and, for a PC-relative load, the value read there and
		// that value's name. "" with no address.
		std::string note;
		std::string name;           // the function `pc` is in, "" when not known
	};
	// `count` instructions from `from` (made even). `read` gives the 16 bits at an address, false where nothing can be
	// read without changing the machine (the list ends there); `name` the function an address is in, or "", and may be
	// empty.
	std::vector<Sh2Line> sh2Listing(uint32_t from, size_t count, const std::function<bool(uint32_t, uint16_t&)>& read,
		const std::function<std::string(uint32_t)>& name);
}
}
