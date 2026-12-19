/**
 *    Name:         sh1_only.cpp
 *    Description:  The SH-1-only check (#178): sh1_only.s, assembled with sh2eb-elf-as -isa=sh, runs on
 *                  LysergicWarp's CD block board through its C API, and the encodings of MUL.L and DT,
 *                  SH-2-only instructions, are illegal instructions there: two general illegal (vector 4) at
 *                  their own addresses and one slot illegal (vector 6) saving the branch's jump address, with
 *                  none of the three executed. The control is the same program with the three words made
 *                  NOPs: no exception, and the same end.
 *    Version:      0.1.0
 *    Created:      05-12-2026
 *    Modified:     05-12-2026
 *    Author:       Sebastian Toyos
 */
#include "cdblock.h"

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace
{

// The library's ROM size (cdblock.h, cdblock_create: "The ROM is 64 KB").
constexpr size_t ROM_SIZE = 0x10000;
// The instruction boundaries a run gets: the program takes about 60, and its end is a branch to itself.
constexpr uint64_t RUN_BUDGET = 2000;

// sh1_only.s's addresses and words, named the same there.
constexpr uint32_t RESULTS = 0x0f000000;
constexpr uint32_t MULL_AT = 0x480;
constexpr uint32_t DT_AT = 0x482;
constexpr uint32_t SLOT_AT = 0x4a0;
constexpr uint32_t SLOT_JUMP = SLOT_AT + 4; // where its BRA jumps
constexpr uint32_t DONE = 0x600d;
constexpr uint32_t R_ILLEGAL = 0, R_PC0 = 4, R_PC1 = 8, R_MACL_MULU = 12, R_DONE = 16, R_MACL_END = 20,
				   R_R1_END = 24, R_T_END = 28, R_SLOT = 32, R_SLOT_PC = 36;
// MULU r1,r2 with r1 = 3, r2 = 5; MUL.L r2,r1 with r1 = 1 would leave 5, DT r1 would leave r1 0 and T 1.
constexpr uint32_t MACL_MULU = 15, R1_KEPT = 1, T_KEPT = 0;

// The exception vectors (SH7032/SH7034 Hardware Manual REJ09B0272-0700, Table 4.2, p. 54).
constexpr uint32_t VECTOR_GENERAL_ILLEGAL = 4, VECTOR_SLOT_ILLEGAL = 6;
constexpr uint16_t SH1_NOP = 0x0009;

int g_fail = 0;

void check(bool ok, const char *what)
{
	std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
	if (!ok)
		++g_fail;
}

uint32_t peek32(cdblock_board *b, uint32_t address)
{
	uint8_t bytes[4] = {};
	cdblock_peek(b, address, bytes, 4);
	return uint32_t(bytes[0]) << 24 | uint32_t(bytes[1]) << 16 | uint32_t(bytes[2]) << 8 | bytes[3];
}

void put16(std::vector<uint8_t> &rom, uint32_t address, uint16_t word)
{
	rom[address] = uint8_t(word >> 8);
	rom[address + 1] = uint8_t(word);
}

struct Run
{
	int exit = -1;
	uint32_t results[10] = {};
	std::vector<uint32_t> vectors; // every exception the board logged, in order
	std::string error;
};

Run run(const std::vector<uint8_t> &rom)
{
	Run r;
	cdblock_board *b = cdblock_create(rom.data(), rom.size(), nullptr);
	if (!b)
	{
		r.error = cdblock_last_error(nullptr);
		return r;
	}
	r.exit = cdblock_run(b, RUN_BUDGET, nullptr);
	if (r.exit == CDBLOCK_EXIT_ERROR)
		r.error = cdblock_last_error(b);
	for (unsigned i = 0; i < 10; ++i)
		r.results[i] = peek32(b, RESULTS + 4 * i);
	for (size_t i = 0; i < cdblock_log_count(b); ++i)
	{
		cdblock_log_entry e;
		if (cdblock_log_get(b, i, &e) == 0 && e.kind == CDBLOCK_LOG_EXCEPTION)
			r.vectors.push_back(e.value);
	}
	cdblock_destroy(b);
	return r;
}

uint32_t at(const Run &r, uint32_t offset)
{
	return r.results[offset / 4];
}

} // namespace

int main(int argc, char **argv)
{
	if (argc != 2)
	{
		std::printf("usage: test_cdblock_sh1_only sh1_only.bin\n");
		return 2;
	}
	std::ifstream in(argv[1], std::ios::binary);
	std::vector<uint8_t> rom((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	if (rom.empty() || rom.size() > ROM_SIZE)
	{
		std::printf("FAIL %s: %zu bytes, not 1 to %zu\n", argv[1], rom.size(), ROM_SIZE);
		return 1;
	}
	rom.resize(ROM_SIZE, 0);
	check(rom[MULL_AT] == 0x01 && rom[MULL_AT + 1] == 0x27 && rom[DT_AT] == 0x41 && rom[DT_AT + 1] == 0x10 &&
			  rom[SLOT_AT + 2] == 0x41 && rom[SLOT_AT + 3] == 0x10,
		  "the image holds MUL.L r2,r1 and DT r1 where sh1_only.s puts them");

	const Run sh2 = run(rom);
	if (!sh2.error.empty())
		std::printf("     board: %s\n", sh2.error.c_str());
	check(sh2.exit == CDBLOCK_EXIT_BUDGET, "the run ends on its budget, in the program's end loop, not on an error");
	check(at(sh2, R_DONE) == DONE, "the program reaches its end");
	check(at(sh2, R_ILLEGAL) == 2 && at(sh2, R_PC0) == MULL_AT && at(sh2, R_PC1) == DT_AT,
		  "MUL.L and DT are general illegal instructions, each saving its own address");
	check(at(sh2, R_SLOT) == 1 && at(sh2, R_SLOT_PC) == SLOT_JUMP,
		  "DT in a delay slot is a slot illegal instruction, saving the branch's jump address");
	check(sh2.vectors ==
			  std::vector<uint32_t>{VECTOR_GENERAL_ILLEGAL, VECTOR_GENERAL_ILLEGAL, VECTOR_SLOT_ILLEGAL},
		  "the board logs vectors 4, 4 and 6, and no other exception");
	check(at(sh2, R_MACL_MULU) == MACL_MULU && at(sh2, R_MACL_END) == MACL_MULU,
		  "MULU (SH-1) runs; MUL.L leaves MACL as it was");
	check(at(sh2, R_R1_END) == R1_KEPT && at(sh2, R_T_END) == T_KEPT, "DT leaves r1 and T as they were");

	// The control: the three SH-2 words made SH-1 NOPs. Nothing is illegal, and the program ends the same.
	std::vector<uint8_t> nops = rom;
	put16(nops, MULL_AT, SH1_NOP);
	put16(nops, DT_AT, SH1_NOP);
	put16(nops, SLOT_AT + 2, SH1_NOP);
	const Run control = run(nops);
	if (!control.error.empty())
		std::printf("     board: %s\n", control.error.c_str());
	check(control.exit == CDBLOCK_EXIT_BUDGET && at(control, R_DONE) == DONE, "control: the program reaches its end");
	check(at(control, R_ILLEGAL) == 0 && at(control, R_SLOT) == 0 && control.vectors.empty(),
		  "control: with NOPs in their place, no exception");
	check(at(control, R_MACL_END) == MACL_MULU && at(control, R_R1_END) == R1_KEPT,
		  "control: MACL and r1 at the end as the SH-2 words left them");

	std::printf("%s\n", g_fail ? "FAIL" : "PASS");
	return g_fail ? 1 : 0;
}
