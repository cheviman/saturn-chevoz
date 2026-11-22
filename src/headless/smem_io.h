/**
 *    Name:         smem_io.h
 *    Description:  The SMPC's SMEM out of and into the native headless (#151): the 4 bytes --smem gives at
 *                  power-on, and the --smem-file that keeps them between runs as the console's battery does.
 *    Version:      0.1.0
 *    Created:      22-11-2026
 *    Modified:     22-11-2026
 *    Author:       Sebastian Toyos
 */

#pragma once

#include "system_bus/system_bus.h"

#include <array>
#include <cstdint>
#include <string>

namespace saturn
{
	using Smem = std::array<uint8_t, SystemBus::SMPC_SMEM_BYTES>;

	// --smem's text: exactly two hex digits per byte, SMEM1 first, in the order INTBACK returns them in
	// OREG12-15 (ST-169-R1 p.41): "000000a5" is SMEM4 = 0xA5. False for anything else, with nothing written.
	bool parseSmem(const std::string& text, Smem& smem);

	// The bytes as parseSmem reads them, lower case: what the headless prints and the tests compare.
	std::string smemText(const Smem& smem);

	// --smem-file: the battery. The file holds the 4 bytes and nothing else. A missing file is a console whose
	// battery was just put in: SMEM is 0 (ST-169-R1 p.44, zeroed upon battery insertion with power off) and
	// *existed is false. Throws std::runtime_error when the file is there and can't be read or isn't 4 bytes
	// long: a wrong file is not taken for an empty battery.
	Smem readSmemFile(const std::string& path, bool* existed);

	// Writes the 4 bytes to the file, replacing it. Throws std::runtime_error when it can't.
	void writeSmemFile(const std::string& path, const Smem& smem);
}
