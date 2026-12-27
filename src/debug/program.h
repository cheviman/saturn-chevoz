/**
 *    Name:         program.h
 *    Description:  A program just built (an ELF, or a bare binary and its load address) as the disc folder that boots
 *                  it (#165): the debugging core's load takes one besides a disc. Nothing is skipped: the BIOS reads
 *                  the IP.BIN and the program off that disc, as it reads any other, and the IP.BIN's loader jumps to
 *                  the 1st read address.
 *    Version:      0.1.1
 *    Created:      09-12-2026
 *    Modified:     21-12-2026 (0.1.1: #291, an ELF's loadable segments on their own), 09-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace saturn
{
namespace debug
{
	struct Program
	{
		std::vector<uint8_t> image;     // what the 1st read puts at `address`
		uint32_t address = 0;           // where it goes and where it starts
	};

	// True when the file starts with ELF's magic.
	bool isElf(const std::filesystem::path& file);

	// One loadable segment of an ELF: its file bytes at its physical address (p_paddr, where objcopy -O binary and the
	// loader put them), the part past its file size (.bss) left out.
	struct Segment
	{
		uint32_t address = 0;
		std::vector<uint8_t> bytes;
	};

	// The loadable segments with bytes of an ELF32 big-endian SH executable, in its program headers' order (#291: what an
	// ELF's symbols are checked against, readElf's program). Throws DebugError: not one, or a segment past the file.
	std::vector<Segment> readElfSegments(const std::filesystem::path& file);

	// The program of an ELF32 big-endian SH executable: its loadable segments' bytes by their physical addresses, the
	// gaps 0 (what objcopy -O binary writes). Throws DebugError: not one, or its entry is not its lowest address
	// (the IP.BIN's loader jumps to the 1st read address).
	Program readElf(const std::filesystem::path& file);

	// The whole file as a program at `address`. Throws DebugError.
	Program readBinary(const std::filesystem::path& file, uint32_t address);

	// Writes into the empty folder `folder` the disc folder that boots `program`, whose file is `file`. With
	// <file's stem>.cd beside it (the SDK's disc folder, saturn_add_disc's), that folder with its 1st-read file
	// replaced; else the program and an IP.BIN: `ip` when given, else <stem>.ip/IP.BIN or IP.BIN beside the file.
	// The IP.BIN's 1st read address is the program's. With `within` (#357, a program an MCP client named), what is read
	// from beside the program, and `ip`, is inside that folder, asked just before (headless/mcp_files.h). Throws DebugError.
	void writeProgramFolder(const std::filesystem::path& file, const Program& program, const std::filesystem::path& ip,
		const std::filesystem::path& folder, const std::filesystem::path& within = {});
}
}
