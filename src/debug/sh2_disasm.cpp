/**
 *    Name:         sh2_disasm.cpp
 *    Description:  The SH-2 disassembler (sh2_disasm.h). The operands are the mnemonic's own words in sh2-ops.def
 *                  (Rn, Rm, #imm, disp, label), filled from the code's fields. A displacement is counted in the
 *                  instruction's size and an immediate is signed where the SH7604 programming manual sign-extends it
 *                  (MOV #imm, ADD #imm, CMP/EQ #imm) and zero-extended elsewhere.
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */
#include "debug/sh2_disasm.h"

#include <array>
#include <cctype>
#include <cstdio>

namespace saturn
{
namespace debug
{
	namespace
	{
		struct Row
		{
			const char* code;
			const char* mnemonic;
		};
		constexpr Row ROWS[] = {
#define SH2_OP(handler, code, states, mnemonic) { code, mnemonic },
#include "sh2/sh2-ops.def"
#undef SH2_OP
		};

		// Each of the 65536 words' row, -1 for none. The rows' fixed bits don't overlap.
		const std::array<int16_t, 0x10000>& rowOfWord()
		{
			static const std::array<int16_t, 0x10000> table = [] {
				std::array<int16_t, 0x10000> t;
				t.fill(-1);
				for(size_t r = 0; r < sizeof ROWS / sizeof ROWS[0]; r++)
				{
					unsigned fixed = 0, value = 0;
					for(int i = 0; i < 16; i++)
					{
						const char c = ROWS[r].code[i];
						if(c == '0' || c == '1') fixed |= 0x8000u >> i;
						if(c == '1') value |= 0x8000u >> i;
					}
					for(unsigned word = 0; word < 0x10000; word++)
						if((word & fixed) == value) t[word] = static_cast<int16_t>(r);
				}
				return t;
			}();
			return table;
		}

		// The field `letter` of the code, and its width in `bits`.
		unsigned fieldOf(uint16_t word, const char* code, char letter, int& bits)
		{
			unsigned value = 0;
			bits = 0;
			for(int i = 0; i < 16; i++)
				if(code[i] == letter) { value = value << 1 | (word >> (15 - i) & 1); bits++; }
			return value;
		}

		int32_t signedOf(unsigned value, int bits)
		{
			return bits && value >> (bits - 1) ? static_cast<int32_t>(value) - (1 << bits) : static_cast<int32_t>(value);
		}

		std::string hex(uint32_t value, int digits)
		{
			char out[16];
			std::snprintf(out, sizeof out, "0x%0*X", digits, value);
			return out;
		}

		void replace(std::string& in, const std::string& what, const std::string& with)
		{
			for(size_t at = in.find(what); at != std::string::npos; at = in.find(what, at + with.size()))
				in.replace(at, what.size(), with);
		}
	}

	Sh2Code sh2Format(uint16_t word, uint32_t pc, const char* code, const char* mnemonic)
	{
		Sh2Code out;
		std::string text = mnemonic;
		const std::string op = text.substr(0, text.find(' '));
		for(char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		int bits = 0;
		const unsigned n = fieldOf(word, code, 'n', bits);
		const unsigned m = fieldOf(word, code, 'm', bits);
		const int scale = op.size() > 2 && op[op.size() - 2] == '.' && op.back() == 'L' ? 4
			: op.size() > 2 && op[op.size() - 2] == '.' && op.back() == 'W' ? 2 : 1;
		if(text.find("label") != std::string::npos)
		{
			const unsigned d = fieldOf(word, code, 'd', bits);
			out.hasAddress = true;
			out.address = pc + 4 + static_cast<uint32_t>(signedOf(d, bits) * 2);
			replace(text, "label", hex(out.address, 8));
		}
		else if(text.find("@(disp,pc)") != std::string::npos)
		{
			// MOVA's and MOV.L's base is PC + 4 with its two low bits cleared.
			const unsigned d = fieldOf(word, code, 'd', bits);
			const bool mova = op == "MOVA";
			const int size = mova ? 4 : scale;
			out.hasAddress = true;
			out.address = (size == 4 ? (pc + 4) & ~3u : pc + 4) + d * size;
			out.literal = mova ? 0 : size;
			replace(text, "@(disp,pc)", hex(out.address, 8));
		}
		else if(text.find("disp") != std::string::npos)
		{
			const unsigned d = fieldOf(word, code, 'd', bits);
			replace(text, "disp", std::to_string(d * scale));
		}
		if(text.find("#imm") != std::string::npos)
		{
			const unsigned i = fieldOf(word, code, 'i', bits);
			const bool sign = op == "MOV" || op == "ADD" || op == "CMP/EQ";
			replace(text, "#imm", "#" + std::to_string(sign ? signedOf(i, bits) : static_cast<int32_t>(i)));
		}
		// In the operands alone: CLRMAC has "rm" in its name.
		const size_t space = text.find(' ');
		if(space != std::string::npos)
		{
			std::string operands = text.substr(space);
			replace(operands, "rn", "r" + std::to_string(n));
			replace(operands, "rm", "r" + std::to_string(m));
			text.replace(space, std::string::npos, operands);
		}
		out.text = std::move(text);
		return out;
	}

	Sh2Code sh2Disassemble(uint16_t word, uint32_t pc)
	{
		const int row = rowOfWord()[word];
		if(row >= 0) return sh2Format(word, pc, ROWS[row].code, ROWS[row].mnemonic);
		Sh2Code out;
		out.text = ".word " + hex(word, 4);
		out.data = true;
		return out;
	}

	std::vector<Sh2Line> sh2Listing(uint32_t from, size_t count, const std::function<bool(uint32_t, uint16_t&)>& read,
		const std::function<std::string(uint32_t)>& name)
	{
		std::vector<Sh2Line> lines;
		for(uint32_t pc = from & ~1u; lines.size() < count; pc += 2)
		{
			Sh2Line line;
			line.pc = pc;
			if(!read(pc, line.word)) break;
			line.code = sh2Disassemble(line.word, pc);
			if(name) line.name = name(pc);
			if(line.code.hasAddress)
			{
				uint16_t high = 0, low = 0;
				const uint32_t at = line.code.address;
				if(line.code.literal == 2 && read(at, low))
					line.note = "= " + hex(static_cast<uint32_t>(signedOf(low, 16)), 8);
				else if(line.code.literal == 4 && read(at, high) && read(at + 2, low))
				{
					const uint32_t value = static_cast<uint32_t>(high) << 16 | low;
					line.note = "= " + hex(value, 8);
					const std::string of = name ? name(value) : std::string();
					if(!of.empty()) line.note += " <" + of + ">";
				}
				else if(!line.code.literal)
				{
					const std::string of = name ? name(at) : std::string();
					if(!of.empty()) line.note = "<" + of + ">";
				}
			}
			lines.push_back(std::move(line));
		}
		return lines;
	}
}
}
