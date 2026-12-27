/**
 *    Name:         symbols.cpp
 *    Description:  debug/symbols.h (#291): an SH-2 ELF's symbols and line table for the debugging core's faces.
 *    Version:      0.1.1
 *    Created:      21-12-2026
 *    Modified:     21-12-2026 (0.1.1: #309, gdb's non-is_stmt rows)
 *    Author:       Sebastian Toyos
 */
#include "debug/symbols.h"

#include "debug/debugger.h"

extern "C" {
#include "elf.h"
#include "dwarf_line.h"
#include "dwarf_info.h"
}

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace saturn
{
namespace debug
{
	namespace
	{
		// The bus address: the cache-through mirror 2xxxxxxx is the same byte as 0xxxxxxx.
		constexpr uint32_t BUS_MASK = 0x07FFFFFF;

		// A file's path with '\' taken as '/' (the line table has '/', Windows a path may give '\').
		std::string slashify(const std::string& path)
		{
			std::string out = path;
			for(char& c : out)
				if(c == '\\') c = '/';
			return out;
		}

		// A symbol counts when it is defined and a name, an object or a function: not STT_FILE (3), a section (4) or
		// the like, which share a name with no address.
		constexpr uint8_t STT_OBJECT = 1;    // System V ABI, "Symbol Table": elf.h names only NOTYPE and FUNC
		bool symbolKind(uint8_t type)
		{
			return type == ELF_STT_NOTYPE || type == STT_OBJECT || type == ELF_STT_FUNC;
		}

		// One entry of gdb's kept line table for a file: a row the line table kept, with the line it names.
		struct Kept
		{
			uint32_t address;
			uint32_t line;
			bool is_stmt;
		};

		// Drops from the end of a file's kept entries every entry at `address`: gdb's line-0 marker at a file switch
		// and the end_sequence row both take away the entries at their own address.
		void dropAt(std::vector<Kept>& entries, uint32_t address)
		{
			while(!entries.empty() && entries.back().address == address)
				entries.pop_back();
		}
	}

	struct Symbols::Tables
	{
		elf_t elf = {};
		dwarf_line_t lines = {};
		bool hasLines = false;
		dwarf_info_t info = {};
		std::vector<Segment> segments;
		// Here, not in ~Symbols: a constructor that throws half way frees what it read too (both are safe on empty).
		~Tables()
		{
			dwarf_info_free(&info);
			dwarf_line_free(&lines);
			elf_free(&elf);
		}
	};

	Symbols::Symbols(const std::filesystem::path& file) : file_(file), tables_(std::make_unique<Tables>())
	{
		char error[256] = {};
		if(!elf_load(&tables_->elf, file_.u8string().c_str(), error, sizeof error))
			throw DebugError(file_.u8string() + ": " + error);

		const elf_section_t* secLine = elf_section_find(&tables_->elf, ".debug_line");
		const elf_section_t* secLineStr = elf_section_find(&tables_->elf, ".debug_line_str");
		const elf_section_t* secStr = elf_section_find(&tables_->elf, ".debug_str");
		if(secLine != NULL && secLine->data != NULL && secLine->size > 0)
		{
			tables_->hasLines = dwarf_line_read(&tables_->lines,
				secLine->data, secLine->size,
				secLineStr != NULL ? secLineStr->data : NULL, secLineStr != NULL ? secLineStr->size : 0,
				secStr != NULL ? secStr->data : NULL, secStr != NULL ? secStr->size : 0,
				error, sizeof error);
			if(!tables_->hasLines)
				throw DebugError(file_.u8string() + ": " + error);
		}

		// The inlined calls, for inlinedAt. An ELF whose records can't be read still has its symbols and lines.
		if(tables_->hasLines)
		{
			dwarf_info_sections_t sections = {};
			const auto take = [&](const char* name, const uint8_t*& data, size_t& size)
			{
				const elf_section_t* found = elf_section_find(&tables_->elf, name);
				if(found != NULL && found->data != NULL) { data = found->data; size = found->size; }
			};
			take(".debug_info", sections.info, sections.info_size);
			take(".debug_abbrev", sections.abbrev, sections.abbrev_size);
			take(".debug_str", sections.str, sections.str_size);
			take(".debug_line_str", sections.line_str, sections.line_str_size);
			take(".debug_str_offsets", sections.str_offsets, sections.str_offsets_size);
			take(".debug_addr", sections.addr, sections.addr_size);
			take(".debug_ranges", sections.ranges, sections.ranges_size);
			take(".debug_rnglists", sections.rnglists, sections.rnglists_size);
			if(!dwarf_info_read(&tables_->info, &sections, &tables_->lines, error, sizeof error))
				dwarf_info_free(&tables_->info);
		}

		tables_->segments = readElfSegments(file_);
	}

	std::vector<std::string> Symbols::inlinedAt(uint32_t address) const
	{
		const dwarf_info_t& info = tables_->info;
		const uint32_t at = address & BUS_MASK;
		// A call's parent comes before it, so the last one that holds the address is the innermost.
		uint32_t innermost = DWARF_INFO_NONE;
		for(uint32_t i = 0; i < info.inline_count; ++i)
		{
			const dwarf_info_inline_t& call = info.inlines[i];
			for(uint32_t r = call.range_first; r < call.range_first + call.range_count; ++r)
				if(at >= (info.ranges[r].low & BUS_MASK) && at < (info.ranges[r].low & BUS_MASK) + (info.ranges[r].high - info.ranges[r].low))
					innermost = i;
		}
		std::vector<std::string> names;
		for(uint32_t i = innermost; i != DWARF_INFO_NONE; i = info.inlines[i].parent)
			if(info.inlines[i].name != NULL) names.push_back(std::string("_") + info.inlines[i].name);
		return names;
	}

	Symbols::~Symbols() = default;

	void Symbols::checkLoaded(const std::vector<uint8_t>& bios, const Program* program) const
	{
		if(tables_->segments.empty())
			throw DebugError(file_.u8string() + ": not the ELF loaded: it has no loadable segment");

		for(const Segment& segment : tables_->segments)
		{
			const uint32_t from = segment.address & BUS_MASK;
			const uint64_t end = static_cast<uint64_t>(from) + segment.bytes.size();
			const std::vector<uint8_t>* loaded = nullptr;
			uint64_t base = 0;
			// A segment inside the BIOS's 512 KB from 0 is a boot ROM's (tests/debug/gdb/target.ld): the BIOS loaded.
			if(!bios.empty() && end <= bios.size())
			{
				loaded = &bios;
				base = 0;
			}
			else if(program != nullptr)
			{
				const uint32_t at = program->address & BUS_MASK;
				const uint64_t imageEnd = static_cast<uint64_t>(at) + program->image.size();
				if(from >= at && end <= imageEnd)
				{
					loaded = &program->image;
					base = at;
				}
			}
			if(loaded == nullptr)
			{
				char text[160];
				std::snprintf(text, sizeof text,
					": its segment at %08X (%zu bytes) is not in what load put in the machine", segment.address,
					segment.bytes.size());
				throw DebugError(file_.u8string() + text);
			}

			for(size_t i = 0; i < segment.bytes.size(); ++i)
			{
				// `from` is the segment's bus address and `base` where the loaded bytes begin, so the segment's byte
				// i is the loaded byte at from - base + i: a segment not at 0 is not at the start of the image.
				const uint8_t want = (*loaded)[static_cast<size_t>(from - base + i)];
				if(segment.bytes[i] == want)
					continue;
				char text[160];
				std::snprintf(text, sizeof text,
					": not the ELF loaded: its byte at %08X is %02X, the machine was loaded with %02X",
					segment.address + static_cast<uint32_t>(i), segment.bytes[i], want);
				throw DebugError(file_.u8string() + text);
			}
		}
	}

	std::string Symbols::functionAt(uint32_t address) const
	{
		constexpr uint32_t BUS = 0x07FFFFFF;
		const elf_symbol_t* best = nullptr;
		for(uint32_t i = 0; i < tables_->elf.symbol_count; ++i)
		{
			const elf_symbol_t& sym = tables_->elf.symbols[i];
			if(sym.shndx == ELF_SHN_UNDEF || sym.type != ELF_STT_FUNC || (sym.value & BUS) > (address & BUS)) continue;
			if(sym.size != 0 && (address & BUS) >= (sym.value & BUS) + sym.size) continue;
			if(!best || (sym.value & BUS) > (best->value & BUS)) best = &sym;
		}
		return best ? best->name : std::string();
	}

	Symbols::Symbol Symbols::symbol(const std::string& name) const
	{
		// The name as given first; only when no symbol has it, with gcc's '_' before it.
		for(const std::string& wanted : { name, "_" + name })
		{
			std::vector<Symbol> found;
			for(uint32_t i = 0; i < tables_->elf.symbol_count; ++i)
			{
				const elf_symbol_t& sym = tables_->elf.symbols[i];
				if(sym.shndx == ELF_SHN_UNDEF || !symbolKind(sym.type) || wanted != sym.name)
					continue;
				// The same name twice at one address is one symbol, with the first size the ELF gives.
				auto same = std::find_if(found.begin(), found.end(), [&](const Symbol& f) { return f.address == sym.value; });
				if(same == found.end())
					found.push_back(Symbol{ sym.name, sym.value, sym.size });
				else if(same->size == 0)
					same->size = sym.size;
			}
			if(found.size() == 1)
				return found[0];
			if(found.size() > 1)
			{
				std::string list;
				for(const Symbol& f : found)
				{
					char text[16];
					std::snprintf(text, sizeof text, "%08X", f.address);
					list += list.empty() ? text : ", " + std::string(text);
				}
				throw DebugError(file_.u8string() + ": " + std::to_string(found.size()) + " symbols named " + wanted + ": at " + list);
			}
		}
		throw DebugError(file_.u8string() + ": no symbol named " + name);
	}

	std::vector<Symbols::Symbol> Symbols::functions() const
	{
		std::vector<Symbol> found;
		for(uint32_t i = 0; i < tables_->elf.symbol_count; ++i)
		{
			const elf_symbol_t& sym = tables_->elf.symbols[i];
			if(sym.shndx != ELF_SHN_UNDEF && sym.type == ELF_STT_FUNC)
				found.push_back(Symbol{ sym.name, sym.value, sym.size });
		}
		return found;
	}

	std::vector<uint8_t> Symbols::loadedBytes(uint32_t address, size_t length) const
	{
		const uint32_t from = address & BUS_MASK;
		for(const Segment& segment : tables_->segments)
		{
			const uint32_t at = segment.address & BUS_MASK;
			if(from >= at && static_cast<uint64_t>(from - at) + length <= segment.bytes.size())
				return std::vector<uint8_t>(segment.bytes.begin() + (from - at), segment.bytes.begin() + (from - at + length));
		}
		return {};
	}

	Symbols::Line Symbols::line(const std::string& file, uint32_t line) const
	{
		if(!tables_->hasLines)
			throw DebugError(file_.u8string() + ": has no line table");

		const std::string want = slashify(file);
		std::vector<uint32_t> candidates;
		for(uint32_t i = 0; i < tables_->lines.file_count; ++i)
		{
			const std::string path = slashify(tables_->lines.files[i]);
			if(path == want || (path.size() > want.size() + 1
				&& path.compare(path.size() - want.size() - 1, want.size() + 1, "/" + want) == 0))
				candidates.push_back(i);
		}

		// A file entry may have no row at all; only a file with one can be the one asked for.
		candidates.erase(std::remove_if(candidates.begin(), candidates.end(),
			[&](uint32_t index) {
				for(uint32_t r = 0; r < tables_->lines.row_count; ++r)
					if(tables_->lines.rows[r].file == index)
						return false;
				return true;
			}),
			candidates.end());

		if(candidates.empty())
			throw DebugError(file_.u8string() + ": no file " + file + " in the line table");

		std::vector<std::string> paths;
		for(uint32_t index : candidates)
		{
			const std::string path = slashify(tables_->lines.files[index]);
			if(std::find(paths.begin(), paths.end(), path) == paths.end())
				paths.push_back(path);
		}
		if(paths.size() > 1)
		{
			std::string list;
			for(const std::string& path : paths)
				list += list.empty() ? path : ", " + path;
			throw DebugError(file_.u8string() + ": " + file + " is several files: " + list);
		}

		const uint32_t index = candidates[0];
		const std::string path = slashify(tables_->lines.files[index]);

		// gdb's kept line table, sequence by sequence: a sequence is the rows from the first row after an
		// end_sequence row (or the start) to an end_sequence row inclusive. gdb 16.3's dwarf2/read.c,
		// lnp_state_machine::record_line, with a state machine of its own for each sequence (dwarf_decode_lines_1).
		//? gdb also puts a line-0 marker in the old file at a DW_LNS_set_file before a sequence's first row, and
		//? resets m_line_has_non_zero_discriminator at every DW_LNS_set_file and non-zero line advance: dwarf_line's
		//? rows carry neither, so the marker is not modelled and the flag is reset where a row's file or line is
		//? not the row's before it (a set_file to the same file, or advances that add up to 0, are taken as none).
		std::vector<std::vector<Kept>> kept(tables_->lines.file_count);
		bool havePrev = false;          // gdb's m_last_subfile is not NULL
		uint32_t prevFile = 0;          // m_last_subfile
		uint32_t prevLine = 0;          // m_last_line
		uint32_t lastAddress = 0;       // m_last_address: 0 at a sequence's start (gdbarch_adjust_dwarf2_line on 0)
		bool stmtAtAddress = false;     // m_stmt_at_address: an is_stmt row has been seen at lastAddress
		bool rowBefore = false;         // the sequence has had a row: rowFile and rowLine are its registers
		uint32_t rowFile = 0;
		uint32_t rowLine = 0;
		bool lineDiscriminated = false; // m_line_has_non_zero_discriminator
		for(uint32_t r = 0; r < tables_->lines.row_count; ++r)
		{
			const dwarf_line_row_t& row = tables_->lines.rows[r];
			if(row.end_sequence)
			{
				// Its address is the first one past the sequence: the entries the sequence kept there go.
				if(havePrev)
					dropAt(kept[prevFile], row.address);
				havePrev = false;
				lastAddress = 0;
				stmtAtAddress = false;
				rowBefore = false;
				lineDiscriminated = false;
				continue;
			}

			// The line's discriminator flag starts again with the line or the file; a row's discriminator sets it.
			if(rowBefore && rowFile == row.file && rowLine == row.line)
				lineDiscriminated = lineDiscriminated || row.discriminator != 0;
			else
				lineDiscriminated = row.discriminator != 0;
			rowBefore = true;
			rowFile = row.file;
			rowLine = row.line;

			// A non-is_stmt row in another file at the address an is_stmt row was seen at is not recorded, so the
			// switch's marker does not take away the is_stmt entries there (#309); a line-0 row is not recorded.
			const bool fileChanged = !havePrev || prevFile != row.file;
			const bool ignore = (fileChanged && lastAddress == row.address && !row.is_stmt && stmtAtAddress)
				|| row.line == 0;
			if(!ignore)
			{
				// A switch to another file puts a line-0 marker in the old one at this address, and gdb drops the
				// old file's entries at that marker.
				if(havePrev && prevFile != row.file)
					dropAt(kept[prevFile], row.address);
				// dwarf_record_line_p: the same file and line again is recorded again, but not once the line has had
				// a non-zero discriminator (gdb PR 17276). blend's main.c:91 has a non-is_stmt row at 0x600c3b6 and
				// its is_stmt row at 0x600c3b8 right after it, no discriminator: gdb starts the line there (#309).
				if(!(havePrev && prevFile == row.file && prevLine == row.line && lineDiscriminated))
					kept[row.file].push_back(Kept{ row.address, row.line, row.is_stmt });
				prevFile = row.file;
				prevLine = row.line;
				havePrev = true;
			}

			if(lastAddress != row.address)
			{
				stmtAtAddress = false;
				lastAddress = row.address;
			}
			stmtAtAddress = stmtAtAddress || row.is_stmt;
		}

		const std::vector<Kept>& entries = kept[index];

		// Whether `at` is in the line `wantLine` as gdb 16.3's find_pc_sect_line (symtab.c) finds it: the last kept
		// entry at `at` (gdb's table is stable-sorted by address, so in kept order), and when that one is not
		// is_stmt, the is_stmt entry gdb steps back to among the entries at the same address before it. A
		// non-is_stmt row of line 91 after the is_stmt rows of line 79 at 0x600c376 (blend) leaves 79 there (#309).
		auto lastAt = [&](uint32_t at, uint32_t wantLine)
		{
			std::vector<const Kept*> here;
			for(const Kept& entry : entries)
				if(entry.address == at)
					here.push_back(&entry);
			if(here.empty())
				return false;
			size_t best = here.size() - 1;
			if(!here[best]->is_stmt)
			{
				size_t tmp = best;
				while(tmp > 0 && !here[tmp]->is_stmt)
					--tmp;
				if(here[tmp]->is_stmt)
					best = tmp;
			}
			return here[best]->line == wantLine;
		};

		// The lowest address a kept is_stmt row of `wantLine` starts at, and whether it has one (0 is an address).
		auto startAt = [&](uint32_t wantLine, uint32_t& at)
		{
			bool found = false;
			for(const Kept& entry : entries)
				if(entry.is_stmt && entry.line == wantLine && (!found || entry.address < at))
				{
					at = entry.address;
					found = true;
				}
			return found;
		};

		std::vector<uint32_t> places;
		for(const Kept& entry : entries)
			if(entry.is_stmt && entry.line == line)
				places.push_back(entry.address);
		std::sort(places.begin(), places.end());
		places.erase(std::unique(places.begin(), places.end()), places.end());

		// gdb says a line has no code when nothing of it is kept at its start: another line of the same file is kept
		// there after it, or no row of it was kept at all.
		if(places.empty() || !lastAt(places.front(), line))
		{
			std::vector<uint32_t> after;
			for(const Kept& entry : entries)
				if(entry.is_stmt && entry.line > line)
					after.push_back(entry.line);
			std::sort(after.begin(), after.end());
			after.erase(std::unique(after.begin(), after.end()), after.end());

			char text[96];
			uint32_t next = 0;
			bool hasNext = false;
			for(uint32_t candidate : after)
			{
				uint32_t at = 0;
				if(startAt(candidate, at) && lastAt(at, candidate))
				{
					next = candidate;
					hasNext = true;
					break;
				}
			}
			if(hasNext)
				std::snprintf(text, sizeof text, ":%u has no code; the next line with code is %u", line, next);
			else
				std::snprintf(text, sizeof text, ":%u has no code, nor any line after it", line);
			throw DebugError(path + text);
		}

		return Line{ path, line, places.front(), std::move(places) };
	}

	bool Symbols::parseLine(const std::string& spec, std::string& file, uint32_t& line)
	{
		const size_t colon = spec.rfind(':');
		if(colon == std::string::npos || colon == 0)
			return false;
		const std::string digits = spec.substr(colon + 1);
		if(digits.size() < 1 || digits.size() > 9)
			return false;
		for(char c : digits)
			if(c < '0' || c > '9')
				return false;
		const uint32_t value = static_cast<uint32_t>(std::strtoul(digits.c_str(), nullptr, 10));
		if(value == 0)
			return false;
		file = spec.substr(0, colon);
		line = value;
		return true;
	}
}
}
