/**
 *    Name:         bios_check.h
 *    Description:  The BIOS the player supplies (#264, #57: an executable can't carry Sega's): recognised as one of
 *                  the dumps the emulator was measured with, or as a Saturn BIOS by its own header, or refused.
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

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
	const uint32_t BIOS_FNV_BASIS = 0x811C9DC5u;   // FNV-1a 32, as --frame-hashes
	const uint32_t BIOS_FNV_PRIME = 0x01000193u;

	struct KnownBios
	{
		uint32_t fnv1a;      // FNV-1a 32 of the whole 512 KB, as the frame hashes are taken
		const char* name;
	};

	// The dumps in htmlsaturn's bios/ folder, hashed on 29-11-2026 (11 files, 9 different images: the EUR file is
	// 1.01a (U)'s bytes and "Oct 12, 1994" is 1.003 (J)'s). A dump not in this list may still be a good BIOS: it is
	// accepted by its header and the menu says it isn't one the emulator was measured with.
	const KnownBios KNOWN_BIOSES[] = {
		{ 0x193C190Bu, "Saturn 1.00 (J)" },
		{ 0xB09095E1u, "Saturn 1.003 (J)" },
		{ 0xFD57B5B5u, "Saturn 1.01 (J)" },
		{ 0xBA30CA1Cu, "Saturn 1.00a (U)" },
		{ 0x12FED9EBu, "Saturn 1.01a (U/E)" },
		{ 0x346B9A0Eu, "V-Saturn 1.01 (J)" },
		{ 0x09A39F95u, "Hi-Saturn 1.01 (J)" },
		{ 0xB0E5F83Eu, "Hi-Saturn 1.02 (J)" },
		{ 0xE6AE580Du, "GameNavi Hi-Saturn 1.03 (J)" },
	};

	enum class BiosVerdict { KNOWN, SATURN_HEADER, NOT_A_BIOS };

	struct BiosCheck
	{
		BiosVerdict verdict = BiosVerdict::NOT_A_BIOS;
		std::string name;      // the known dump's name, or the header's version string, or why it was refused
	};

	inline BiosCheck checkBios(const uint8_t* data, size_t size)
	{
		BiosCheck result;
		if(size != BIOS_SIZE) { result.name = "not 512 KB (" + std::to_string(size) + " bytes)"; return result; }
		uint32_t h = BIOS_FNV_BASIS;
		for(size_t i = 0; i < size; i++) { h ^= data[i]; h *= BIOS_FNV_PRIME; }
		for(const KnownBios& k : KNOWN_BIOSES)
			if(k.fnv1a == h) { result.verdict = BiosVerdict::KNOWN; result.name = k.name; return result; }
		if(data[BIOS_HEADER_AT] == 'B' && data[BIOS_HEADER_AT + 1] == 'T' && data[BIOS_HEADER_AT + 2] == 'R')
		{
			result.verdict = BiosVerdict::SATURN_HEADER;
			result.name.assign(reinterpret_cast<const char*>(data + BIOS_HEADER_AT), BIOS_VERSION_LENGTH);
			return result;
		}
		result.name = "no Saturn BIOS header at 800H";
		return result;
	}
}
}
