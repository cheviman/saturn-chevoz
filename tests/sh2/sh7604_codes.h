/**
 *    Name:         sh7604_codes.h
 *    Description:  The SH7604's instruction codes as its hardware manual lists them (tables 2.12-2.17,
 *                  pp. 33-41: 142 codes, n, m, i and d free bits) and the ones that rewrite the PC (note 2
 *                  of table 4.1, p. 65), for the tests that tell undefined code apart (#72): a code that
 *                  matches none is undefined code, which takes the general (4) or slot (6) illegal
 *                  instruction exception (4.5.3 and 4.5.4, pp. 74-75).
 *    Version:      0.1.0
 *    Created:      22-11-2026
 *    Modified:     22-11-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include <cstdint>

namespace sh7604
{

// Tables 2.12 (data transfer), 2.13 (arithmetic), 2.14 (logic), 2.15 (shift), 2.16 (branch) and 2.17 (system
// control), in the manual's bit order: the first character is bit 15.
static const char* const INSTRUCTION_CODES[] = {
	"0000000000001000", "0000000000001001", "0000000000001011", "0000000000011000", "0000000000011001", "0000000000011011",
	"0000000000101000", "0000000000101011", "0000mmmm00000011", "0000mmmm00100011", "0000nnnn00000010", "0000nnnn00001010",
	"0000nnnn00010010", "0000nnnn00011010", "0000nnnn00100010", "0000nnnn00101001", "0000nnnn00101010", "0000nnnnmmmm0100",
	"0000nnnnmmmm0101", "0000nnnnmmmm0110", "0000nnnnmmmm0111", "0000nnnnmmmm1100", "0000nnnnmmmm1101", "0000nnnnmmmm1110",
	"0000nnnnmmmm1111", "0001nnnnmmmmdddd", "0010nnnnmmmm0000", "0010nnnnmmmm0001", "0010nnnnmmmm0010", "0010nnnnmmmm0100",
	"0010nnnnmmmm0101", "0010nnnnmmmm0110", "0010nnnnmmmm0111", "0010nnnnmmmm1000", "0010nnnnmmmm1001", "0010nnnnmmmm1010",
	"0010nnnnmmmm1011", "0010nnnnmmmm1100", "0010nnnnmmmm1101", "0010nnnnmmmm1110", "0010nnnnmmmm1111", "0011nnnnmmmm0000",
	"0011nnnnmmmm0010", "0011nnnnmmmm0011", "0011nnnnmmmm0100", "0011nnnnmmmm0101", "0011nnnnmmmm0110", "0011nnnnmmmm0111",
	"0011nnnnmmmm1000", "0011nnnnmmmm1010", "0011nnnnmmmm1011", "0011nnnnmmmm1100", "0011nnnnmmmm1101", "0011nnnnmmmm1110",
	"0011nnnnmmmm1111", "0100mmmm00000110", "0100mmmm00000111", "0100mmmm00001010", "0100mmmm00001011", "0100mmmm00001110",
	"0100mmmm00010110", "0100mmmm00010111", "0100mmmm00011010", "0100mmmm00011110", "0100mmmm00100110", "0100mmmm00100111",
	"0100mmmm00101010", "0100mmmm00101011", "0100mmmm00101110", "0100nnnn00000000", "0100nnnn00000001", "0100nnnn00000010",
	"0100nnnn00000011", "0100nnnn00000100", "0100nnnn00000101", "0100nnnn00001000", "0100nnnn00001001", "0100nnnn00010000",
	"0100nnnn00010001", "0100nnnn00010010", "0100nnnn00010011", "0100nnnn00010101", "0100nnnn00011000", "0100nnnn00011001",
	"0100nnnn00011011", "0100nnnn00100000", "0100nnnn00100001", "0100nnnn00100010", "0100nnnn00100011", "0100nnnn00100100",
	"0100nnnn00100101", "0100nnnn00101000", "0100nnnn00101001", "0100nnnnmmmm1111", "0101nnnnmmmmdddd", "0110nnnnmmmm0000",
	"0110nnnnmmmm0001", "0110nnnnmmmm0010", "0110nnnnmmmm0011", "0110nnnnmmmm0100", "0110nnnnmmmm0101", "0110nnnnmmmm0110",
	"0110nnnnmmmm0111", "0110nnnnmmmm1000", "0110nnnnmmmm1001", "0110nnnnmmmm1010", "0110nnnnmmmm1011", "0110nnnnmmmm1100",
	"0110nnnnmmmm1101", "0110nnnnmmmm1110", "0110nnnnmmmm1111", "0111nnnniiiiiiii", "10000000nnnndddd", "10000001nnnndddd",
	"10000100mmmmdddd", "10000101mmmmdddd", "10001000iiiiiiii", "10001001dddddddd", "10001011dddddddd", "10001101dddddddd",
	"10001111dddddddd", "1001nnnndddddddd", "1010dddddddddddd", "1011dddddddddddd", "11000000dddddddd", "11000001dddddddd",
	"11000010dddddddd", "11000011iiiiiiii", "11000100dddddddd", "11000101dddddddd", "11000110dddddddd", "11000111dddddddd",
	"11001000iiiiiiii", "11001001iiiiiiii", "11001010iiiiiiii", "11001011iiiiiiii", "11001100iiiiiiii", "11001101iiiiiiii",
	"11001110iiiiiiii", "11001111iiiiiiii", "1101nnnndddddddd", "1110nnnniiiiiiii",
};

// JMP, JSR, BRA, BSR, RTS, RTE, BT and BF, TRAPA, BF/S, BT/S, BSRF and BRAF: in a delay slot, a slot illegal
// instruction (4.5.3, p. 74).
static const char* const REWRITES_PC[] = {
	"0100mmmm00101011", "0100mmmm00001011", "1010dddddddddddd", "1011dddddddddddd", "0000000000001011",
	"0000000000101011", "10001001dddddddd", "10001011dddddddd", "11000011iiiiiiii", "10001111dddddddd",
	"10001101dddddddd", "0000mmmm00000011", "0000mmmm00100011",
};

//? PREF @Rn (0000nnnn10000011) is not among the SH7604's codes, so by the manual it is undefined code; the
//? native keeps it as the no-op it was (sh2.cpp, group0) until the console says (#72).
constexpr uint16_t PREF_MASK = 0xF0FF;
constexpr uint16_t PREF_CODE = 0x0083;

// '0' and '1' must equal the bit; n, m, i and d match either.
inline bool matches(const char* pattern, uint16_t op)
{
	for(int b = 0; b < 16; b++)
	{
		const char c = pattern[b];
		const int bit = (op >> (15 - b)) & 1;
		if((c == '0' && bit != 0) || (c == '1' && bit != 1))
			return false;
	}
	return true;
}

template<size_t N> inline bool matchesAny(const char* const (&codes)[N], uint16_t op)
{
	for(size_t i = 0; i < N; i++)
		if(matches(codes[i], op))
			return true;
	return false;
}

inline bool defined(uint16_t op) { return matchesAny(INSTRUCTION_CODES, op); }
inline bool rewritesPc(uint16_t op) { return matchesAny(REWRITES_PC, op); }
inline bool isPref(uint16_t op) { return (op & PREF_MASK) == PREF_CODE; }
// Undefined code as the native treats it: not in the manual's codes, PREF left out (see above).
inline bool undefinedCode(uint16_t op) { return !defined(op) && !isPref(op); }

}
