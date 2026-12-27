/**
 *    Name:         program.cpp
 *    Description:  debug/program.h (#165): an ELF or a bare binary as the disc folder that boots it.
 *    Version:      0.1.1
 *    Created:      09-12-2026
 *    Modified:     21-12-2026 (0.1.1: #291, an ELF's loadable segments on their own), 09-12-2026
 *    Author:       Sebastian Toyos
 */
#include "debug/program.h"
#include "headless/mcp_files.h"
#include "machine/host_text.h"

#include "debug/debugger.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <system_error>

namespace saturn
{
namespace debug
{
	namespace
	{
		namespace fs = std::filesystem;

		// The ELF32 header and program header (System V ABI, "ELF Header" and "Program Header"), as byte offsets.
		constexpr uint8_t ELF_MAGIC[4] = { 0x7F, 'E', 'L', 'F' };
		constexpr size_t ELF_CLASS_AT = 4, ELF_DATA_AT = 5;
		constexpr uint8_t ELF_CLASS_32 = 1, ELF_DATA_BIG = 2;
		constexpr size_t E_TYPE_AT = 16, E_MACHINE_AT = 18, E_ENTRY_AT = 24, E_PHOFF_AT = 28, E_PHENTSIZE_AT = 42,
			E_PHNUM_AT = 44, ELF_HEADER_BYTES = 52;
		constexpr uint16_t ET_EXEC = 2, EM_SH = 42;
		constexpr size_t P_TYPE_AT = 0, P_OFFSET_AT = 4, P_PADDR_AT = 12, P_FILESZ_AT = 16, PHDR_BYTES = 32;
		constexpr uint32_t PT_LOAD = 1;

		// The IP.BIN's system ID: "SEGA SEGASATURN " first, and the 1st read address at F0H (the SDK's ip.sx, from
		// libyaul's; the BIOS reads the file there).
		constexpr char SYSTEM_ID[] = "SEGA SEGASATURN ";
		constexpr size_t SYSTEM_ID_BYTES = sizeof SYSTEM_ID - 1, FIRST_READ_AT = 0xF0, SYSTEM_ID_AREA = 0x100;
		constexpr char IP_NAME[] = "IP.BIN";
		// The name saturn_add_disc gives its 1st-read file (the first of the root by name, which is what the BIOS takes).
		constexpr char FIRST_FILE[] = "A.BIN";
		// The primary volume's abstract, bibliography and copyright files, as saturn_add_disc fills them.
		constexpr const char* VOLUME_FILES[] = { "ABS.TXT", "BIB.TXT", "CPY.TXT" };
		constexpr char VOLUME_TEXT[] = "empty\n";

		// Where a 1st read can go, on the bus: work RAM high past the BIOS's vectors and the IP.BIN itself (which the
		// SDK's ip.x puts at 06002000H), and work RAM low.
		constexpr uint32_t BUS_MASK = 0x07FFFFFF;
		constexpr uint32_t WRAM_HIGH_FIRST = 0x06004000, WRAM_HIGH_END = 0x06100000;
		constexpr uint32_t WRAM_LOW_AT = 0x00200000, WRAM_LOW_END = 0x00300000;

		std::vector<uint8_t> readFile(const fs::path& file)
		{
			std::ifstream in(file, std::ios::binary);
			if(!in) throw DebugError("can't open " + file.u8string());
			std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
			if(in.bad()) throw DebugError("can't read " + file.u8string());
			return bytes;
		}

		void writeFile(const fs::path& file, const std::vector<uint8_t>& bytes)
		{
			std::ofstream out(file, std::ios::binary | std::ios::trunc);
			out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
			out.flush();
			if(!out) throw DebugError("can't write " + file.u8string());
		}

		uint32_t be32(const std::vector<uint8_t>& b, size_t at)
		{
			return static_cast<uint32_t>(b[at]) << 24 | b[at + 1] << 16 | b[at + 2] << 8 | b[at + 3];
		}
		uint16_t be16(const std::vector<uint8_t>& b, size_t at) { return static_cast<uint16_t>(b[at] << 8 | b[at + 1]); }

		void checkPlace(const Program& p, const fs::path& file)
		{
			const uint32_t from = p.address & BUS_MASK;
			const uint64_t end = static_cast<uint64_t>(from) + p.image.size();
			if(p.image.empty()) throw DebugError(file.u8string() + ": nothing to load");
			if(!((from >= WRAM_HIGH_FIRST && end <= WRAM_HIGH_END) || (from >= WRAM_LOW_AT && end <= WRAM_LOW_END)))
			{
				char text[128];
				std::snprintf(text, sizeof text, ": %zu bytes at %08X are not in work RAM past the IP.BIN (06004000-060FFFFF"
					" or 00200000-002FFFFF)", p.image.size(), p.address);
				throw DebugError(file.u8string() + text);
			}
		}
	}

	bool isElf(const std::filesystem::path& file)
	{
		std::ifstream in(file, std::ios::binary);
		char magic[4] = {};
		return in.read(magic, 4) && std::memcmp(magic, ELF_MAGIC, 4) == 0;
	}

	// An ELF's header checked and its loadable segments with bytes; `b` is the whole file, `name` its path for the errors.
	static std::vector<Segment> segmentsOf(const std::vector<uint8_t>& b, const std::string& name)
	{
		if(b.size() < ELF_HEADER_BYTES || std::memcmp(b.data(), ELF_MAGIC, 4) != 0) throw DebugError(name + ": not an ELF");
		if(b[ELF_CLASS_AT] != ELF_CLASS_32 || b[ELF_DATA_AT] != ELF_DATA_BIG || be16(b, E_MACHINE_AT) != EM_SH
			|| be16(b, E_TYPE_AT) != ET_EXEC)
			throw DebugError(name + ": not a big-endian SH executable (ELF32, MSB, EM_SH, ET_EXEC)");
		const uint32_t phoff = be32(b, E_PHOFF_AT);
		const uint16_t entsize = be16(b, E_PHENTSIZE_AT), count = be16(b, E_PHNUM_AT);
		if(entsize < PHDR_BYTES || static_cast<uint64_t>(phoff) + static_cast<uint64_t>(entsize) * count > b.size())
			throw DebugError(name + ": its program headers are past the file");
		std::vector<Segment> segments;
		for(uint16_t i = 0; i < count; i++)
		{
			const size_t at = phoff + static_cast<size_t>(entsize) * i;
			const uint32_t offset = be32(b, at + P_OFFSET_AT), size = be32(b, at + P_FILESZ_AT);
			if(be32(b, at + P_TYPE_AT) != PT_LOAD || size == 0) continue;
			if(static_cast<uint64_t>(offset) + size > b.size()) throw DebugError(name + ": a segment is past the file");
			Segment s;
			s.address = be32(b, at + P_PADDR_AT);
			s.bytes.assign(b.begin() + offset, b.begin() + offset + size);
			segments.push_back(std::move(s));
		}
		return segments;
	}

	std::vector<Segment> readElfSegments(const std::filesystem::path& file)
	{
		return segmentsOf(readFile(file), file.u8string());
	}

	Program readElf(const std::filesystem::path& file)
	{
		const std::vector<uint8_t> b = readFile(file);
		const std::string name = file.u8string();
		const std::vector<Segment> segments = segmentsOf(b, name);
		if(segments.empty()) throw DebugError(name + ": no loadable segment");
		uint64_t low = UINT64_MAX, high = 0;
		for(const Segment& s : segments)
		{
			low = std::min<uint64_t>(low, s.address);
			high = std::max<uint64_t>(high, static_cast<uint64_t>(s.address) + s.bytes.size());
		}
		// Work RAM is 1 MB each: more than that is no program of this machine.
		if(high - low > WRAM_HIGH_END - WRAM_HIGH_FIRST) throw DebugError(name + ": its segments span more than work RAM holds");
		Program p;
		p.address = static_cast<uint32_t>(low);
		p.image.assign(static_cast<size_t>(high - low), 0);
		for(const Segment& s : segments)
			std::memcpy(p.image.data() + (s.address - p.address), s.bytes.data(), s.bytes.size());
		const uint32_t entry = be32(b, E_ENTRY_AT);
		if((entry & BUS_MASK) != (p.address & BUS_MASK))
		{
			char text[128];
			std::snprintf(text, sizeof text, ": its entry %08X is not its lowest address %08X, where the IP.BIN's loader jumps",
				entry, p.address);
			throw DebugError(name + text);
		}
		checkPlace(p, file);
		return p;
	}

	Program readBinary(const std::filesystem::path& file, uint32_t address)
	{
		Program p;
		p.address = address;
		p.image = readFile(file);
		checkPlace(p, file);
		return p;
	}

	void writeProgramFolder(const std::filesystem::path& file, const Program& program, const std::filesystem::path& ip,
		const std::filesystem::path& folder, const std::filesystem::path& within)
	{
		const fs::path beside = file.parent_path().empty() ? fs::path(".") : file.parent_path();
		const std::string stem = file.stem().u8string();
		const fs::path disc = beside / fs::u8path(stem + ".cd");
		std::error_code ec;
		fs::path first = folder / FIRST_FILE;
		fs::path ipFrom = ip;
		std::string why;
		if(fs::is_directory(disc, ec))
		{
			if(!mcpAllowsTree(within, disc, why)) throw DebugError(why);   // the copy goes through links
			fs::copy(disc, folder, fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
			if(ec) throw DebugError("can't copy the disc folder " + disc.u8string() + ": " + systemText(ec));
			// The 1st-read file is the root's first by name, IP.BIN apart (the system area, not a file of the root).
			std::map<std::string, fs::path> names;   // by utf8Of, in order (#356: a listing's name never throws)
			for(fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
				if(it->is_regular_file(ec) && utf8Of(it->path().filename()) != IP_NAME) names[utf8Of(it->path().filename())] = it->path();
			if(!names.empty()) first = names.begin()->second;
			if(ipFrom.empty()) ipFrom = folder / IP_NAME;
		}
		if(!ip.empty() && !mcpAllows(within, ip, why)) throw DebugError(why);
		if(ipFrom.empty())
		{
			const fs::path candidates[] = { beside / fs::u8path(stem + ".ip") / IP_NAME, beside / IP_NAME };
			for(const fs::path& c : candidates)
				if(fs::is_regular_file(c, ec))
				{
					if(!mcpAllows(within, c, why)) throw DebugError(why);
					ipFrom = c;
					break;
				}
			if(ipFrom.empty())
				throw DebugError(file.u8string() + ": no IP.BIN: neither " + stem + ".cd, " + stem
					+ ".ip/IP.BIN nor IP.BIN beside it; give its path as `ip`");
		}
		std::vector<uint8_t> bytes = readFile(ipFrom);
		if(bytes.size() < SYSTEM_ID_AREA || std::memcmp(bytes.data(), SYSTEM_ID, SYSTEM_ID_BYTES) != 0)
			throw DebugError(ipFrom.u8string() + ": not an IP.BIN (no SEGA SEGASATURN system ID)");
		for(int i = 0; i < 4; i++) bytes[FIRST_READ_AT + i] = static_cast<uint8_t>(program.address >> (24 - 8 * i));
		writeFile(folder / IP_NAME, bytes);
		writeFile(first, program.image);
		// The three files the primary volume names must be there (tools/disc/satdisc_iso.c); saturn_add_disc's text.
		for(const char* name : VOLUME_FILES)
			if(!fs::exists(folder / name, ec)) writeFile(folder / name, std::vector<uint8_t>(VOLUME_TEXT, VOLUME_TEXT + sizeof VOLUME_TEXT - 1));
	}
}
}
