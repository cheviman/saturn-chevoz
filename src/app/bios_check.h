/**
 *    Name:         bios_check.h
 *    Description:  The BIOS the player supplies (#91, cheviman/saturn-recomp#5: an executable can't carry Sega's): recognised as one of
 *                  the dumps the emulator was measured with, or as a Saturn BIOS by its own header, or refused;
 *                  with the console's area its header gives and what the emulator showed with it (#130), and the
 *                  BIOSes of a folder, for the Settings page to offer them (Sebas, 30-11-2026). saturn-bios, the open boot
 *                  ROM, is one of them, by its own name in it: it has no header of Sega's (30-12-2026).
 *    Version:      0.4.0
 *    Created:      29-11-2026
 *    Modified:     30-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "machine/host_text.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <regex>
#include <string>
#include <vector>

namespace saturn
{
namespace app
{
	// The boot ROM is 512 KB (the bus's bootRom, 00000000H-0007FFFFH).
	const size_t BIOS_SIZE = 0x80000;
	// The dump's own header: "BTR" at 800H, the version after it, the region mark at 809H. The same bytes
	// SystemBus::_detectAreaBios reads to set the area code (verified there against the 11 dumps).
	const size_t BIOS_HEADER_AT = 0x800;
	const size_t BIOS_VERSION_LENGTH = 10;   // "BTR_1.000U": the header as a version string
	const size_t BIOS_AREA_AT = 0x809;       // 'U' on the US/EU dumps, 'J' on the Japanese ones
	// What saturn-bios (github.com/cheviman/saturn-bios) writes first on the serial port, in the ROM since its 0.1.0.
	// It has nothing at 800H that says what it is, and it looks at no disc's area: its own area is none.
	const char* const OPEN_BIOS_TEXT = "saturn-bios: ";
	const char* const OPEN_BIOS_NAME = "saturn-bios";
	const uint32_t BIOS_FNV_BASIS = 0x811C9DC5u;   // FNV-1a 32, as --frame-hashes
	const uint32_t BIOS_FNV_PRIME = 0x01000193u;

	struct KnownBios
	{
		uint32_t fnv1a;      // FNV-1a 32 of the whole 512 KB, as the frame hashes are taken
		const char* name;
		const char* note;    // what the emulator showed with it when games don't boot as on the others; "" otherwise
	};

	// The dumps in htmlsaturn's bios/ folder, hashed on 29-11-2026 (11 files, 9 different images: the EUR file is
	// 1.01a (U)'s bytes and "Oct 12, 1994" is 1.003 (J)'s). A dump not in this list may still be a good BIOS: it is
	// accepted by its header and the menu says it isn't one the emulator was measured with.
	// 1.003 (J) draws nothing in the emulator (30-11-2026): Sega Rally (U) as North America stays black 760 frames
	// where 1.00 (J) and 1.01 (J) draw, and with Virtua Fighter 2 (J) the display is still off at frame 1800 where
	// 1.01 (J) shows the logo by frame 300. //? what the console does with this dump isn't known: no console ran it.
	const KnownBios KNOWN_BIOSES[] = {
		{ 0x193C190Bu, "Saturn 1.00 (J)", "" },
		{ 0xB09095E1u, "Saturn 1.003 (J)", "This dump drew nothing in the emulator with any disc (30-11-2026): choose another (Settings, BIOS)." },
		{ 0xFD57B5B5u, "Saturn 1.01 (J)", "" },
		{ 0xBA30CA1Cu, "Saturn 1.00a (U)", "" },
		{ 0x12FED9EBu, "Saturn 1.01a (U/E)", "" },
		{ 0x346B9A0Eu, "V-Saturn 1.01 (J)", "" },
		{ 0x09A39F95u, "Hi-Saturn 1.01 (J)", "" },
		{ 0xB0E5F83Eu, "Hi-Saturn 1.02 (J)", "" },
		{ 0xE6AE580Du, "GameNavi Hi-Saturn 1.03 (J)", "" },
	};

	enum class BiosVerdict { KNOWN, SATURN_HEADER, OPEN_BIOS, NOT_A_BIOS };

	struct BiosCheck
	{
		BiosVerdict verdict = BiosVerdict::NOT_A_BIOS;
		std::string name;      // the known dump's name, or the header's version string, or why it was refused
		char area = 0;         // the console's area the dump gives (biosArea), 0 when refused and for OPEN_BIOS
		std::string note;      // KNOWN_BIOSES' note, empty for a dump games boot on
	};

	// The file name says Europe: SystemBus::_detectAreaBios's rule (its SMPC_RE_BIOS_PAL), since the US and the
	// European dumps are the same bytes and only the name tells them apart.
	inline bool biosNamePal(const std::string& fileName)
	{
		static const std::regex re(R"(\b(eur|euro|europe|europa|pal)\b|\(e\)|\[e\])", std::regex::ECMAScript | std::regex::icase);
		return std::regex_search(fileName, re);
	}

	// The console's area a dump gives the machine (SystemBus::_detectAreaBios): 'J' unless the mark at 809H is
	// 'U', then 'E' when the file name says Europe and 'U' otherwise. 0 when the header isn't a BIOS's.
	inline char biosArea(const uint8_t* data, size_t size, const std::string& fileName)
	{
		if(size <= BIOS_AREA_AT || data[BIOS_HEADER_AT] != 'B' || data[BIOS_HEADER_AT + 1] != 'T' || data[BIOS_HEADER_AT + 2] != 'R') return 0;
		if(data[BIOS_AREA_AT] != 'U') return 'J';
		return biosNamePal(fileName) ? 'E' : 'U';
	}

	inline BiosCheck checkBios(const uint8_t* data, size_t size, const std::string& fileName = std::string())
	{
		BiosCheck result;
		if(size != BIOS_SIZE) { result.name = "not 512 KB (" + std::to_string(size) + " bytes)"; return result; }
		uint32_t h = BIOS_FNV_BASIS;
		for(size_t i = 0; i < size; i++) { h ^= data[i]; h *= BIOS_FNV_PRIME; }
		for(const KnownBios& k : KNOWN_BIOSES)
			if(k.fnv1a == h)
			{
				result.verdict = BiosVerdict::KNOWN;
				result.name = k.name;
				result.note = k.note;
				result.area = biosArea(data, size, fileName);
				return result;
			}
		if(data[BIOS_HEADER_AT] == 'B' && data[BIOS_HEADER_AT + 1] == 'T' && data[BIOS_HEADER_AT + 2] == 'R')
		{
			result.verdict = BiosVerdict::SATURN_HEADER;
			result.name.assign(reinterpret_cast<const char*>(data + BIOS_HEADER_AT), BIOS_VERSION_LENGTH);
			result.area = biosArea(data, size, fileName);
			return result;
		}
		const std::string text = OPEN_BIOS_TEXT;
		if(std::search(data, data + size, text.begin(), text.end()) != data + size)
		{
			result.verdict = BiosVerdict::OPEN_BIOS;
			result.name = OPEN_BIOS_NAME;
			return result;
		}
		result.name = "no Saturn BIOS header at 800H, and not saturn-bios";
		return result;
	}

	// One BIOS of a folder: its path, its file name and what checkBios said of it.
	struct BiosFile
	{
		std::string path;
		std::string file;
		BiosCheck check;
	};

	// The Saturn BIOSes in `folder`, by file name whatever the case (Sebas, 30-11-2026: "que lea el directorio y
	// permita elegir libre entre la que convenga"). Only the files of 512 KB are opened, and only those checkBios
	// takes for a BIOS are listed; subfolders aren't entered. A folder that can't be read is an empty list.
	inline std::vector<BiosFile> listBioses(const std::string& folder)
	{
		std::vector<BiosFile> found;
		std::error_code ec;
		for(std::filesystem::directory_iterator it(std::filesystem::u8path(folder), ec), end; !ec && it != end; it.increment(ec))
		{
			std::error_code fe;
			if(!it->is_regular_file(fe) || fe || it->file_size(fe) != BIOS_SIZE || fe) continue;
			std::ifstream in(it->path(), std::ios::binary);
			const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
			BiosFile f;
			f.path = utf8Of(it->path());
			f.file = utf8Of(it->path().filename());
			f.check = checkBios(bytes.data(), bytes.size(), f.file);
			if(f.check.verdict != BiosVerdict::NOT_A_BIOS) found.push_back(f);
		}
		auto lower = [](std::string s) { for(char& c : s) if(c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a'); return s; };
		std::sort(found.begin(), found.end(), [&lower](const BiosFile& a, const BiosFile& b) {
			const std::string x = lower(a.file), y = lower(b.file);
			return x != y ? x < y : a.file < b.file;
		});
		return found;
	}
}
}
