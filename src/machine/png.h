/**
 *    Name:         png.h
 *    Description:  The frame as a PNG (#153), shared by the headless's --png and saturn's gallery (#263).
 *    Version:      0.2.0
 *    Created:      29-11-2026
 *    Modified:     04-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace saturn
{
namespace machine
{
	// CRC-32 (polynomial 0xEDB88320, reflected) of `len` bytes continuing from `crc`; the caller starts at 0xFFFFFFFF
	// and XORs the end with 0xFFFFFFFF, as PNG's chunks and ZIP's (and so the Redump DAT's crc field) do.
	uint32_t pngCrc(const uint8_t* data, size_t len, uint32_t crc = 0xFFFFFFFFu);
	// w x h pixels, RGBA, row after row: the layout of Vdp2::fb. The PNG file's bytes (#11: a screenshot answered
	// over MCP is these).
	std::vector<uint8_t> encodePng(int w, int h, const std::vector<uint8_t>& rgba);
	// The same bytes written to `path`. False when the file can't be written.
	bool writePng(const std::string& path, int w, int h, const std::vector<uint8_t>& rgba);
}
}
