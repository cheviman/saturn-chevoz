/**
 *    Name:         symbols.h
 *    Description:  An SH-2 ELF's symbols and line table for the debugging core's faces (#291): a breakpoint or a read by
 *                  a symbol's name or by file:line, as gdb and nm give them. The ELF is read by satsym's readers
 *                  (third_party/saturn-fullset/tools/sym: elf.c, dwarf_line.c), not a second ELF reader; it is
 *                  only used when its loadable bytes are what load put in the machine.
 *    Version:      0.1.0
 *    Created:      21-12-2026
 *    Modified:     21-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "debug/program.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace saturn
{
namespace debug
{
	class Symbols
	{
	public:
		// Reads `file`: its symbol table and its .debug_line. Throws DebugError: not an SH ELF, or a table that
		// can't be read. An ELF with no .debug_line has symbols and no lines.
		explicit Symbols(const std::filesystem::path& file);
		~Symbols();
		Symbols(const Symbols&) = delete;
		Symbols& operator=(const Symbols&) = delete;

		// Throws DebugError unless every byte the ELF's loadable segments put (readElfSegments, at their physical
		// addresses) is the byte load put there: in `bios` from address 0, or in `program` from its address
		// (nullptr when load had none). An ELF rebuilt since, or another program's, is refused: its symbols would
		// name other addresses.
		void checkLoaded(const std::vector<uint8_t>& bios, const Program* program) const;

		struct Symbol
		{
			std::string name;       // as the ELF has it: a C name with the SH ABI's leading '_'
			uint32_t address = 0;
			uint32_t size = 0;      // st_size; 0 when the ELF gives none
		};
		// The defined symbol (function, object or no type) named `name`, or else `_name` (gcc's SH targets put '_'
		// before every C name: nm shows main as _main). Throws DebugError: none, or several at different addresses.
		Symbol symbol(const std::string& name) const;
		// The name of the function `address` is in (#321): the last function symbol at or before it whose size, when
		// the ELF gives one, reaches it; the cache-through mirror counts as the same address. "" when none does.
		std::string functionAt(uint32_t address) const;
		// The functions GCC inlined whose code holds `address` (.debug_info, satsym's dwarf_info.c), the innermost
		// first, each as its symbol would be named ('_' before it). Empty: none, or the ELF has no such records.
		std::vector<std::string> inlinedAt(uint32_t address) const;

		// The ELF's defined functions, in its symbol table's order (#263: a caller's name).
		std::vector<Symbol> functions() const;
		// `length` bytes the loadable segments put at `address` (their physical address); empty when one segment
		// doesn't hold them all.
		std::vector<uint8_t> loadedBytes(uint32_t address, size_t length) const;

		struct Line
		{
			std::string file;       // the path as the line table has it
			uint32_t line = 0;
			uint32_t address = 0;   // where the line starts: its lowest address, gdb's "info line" "starts at address"
			std::vector<uint32_t> places;   // every address a row of the line starts at, sorted, address first
		};
		// The rows of `line` (is_stmt, not end_sequence) in the one file whose path is `file` or ends in "/" + `file`
		// ('\' taken as '/'). Throws DebugError: no such file, several, or a line with no row (the message names the
		// next line of the file that has one, which gdb would move to).
		Line line(const std::string& file, uint32_t line) const;

		// "file:line" at its last ':' (so "D:/x/main.c:12" works); false when it isn't one.
		static bool parseLine(const std::string& spec, std::string& file, uint32_t& line);

		const std::filesystem::path& file() const { return file_; }

	private:
		struct Tables;
		std::filesystem::path file_;
		std::unique_ptr<Tables> tables_;
	};
}
}
