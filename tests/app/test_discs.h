/**
 *    Name:         test_discs.h
 *    Description:  Discs written by saturn's library tests (#263), so their answers are known: an IP.BIN at
 *                  CdReader::parseHeader's offsets in sector 0 and an ISO 9660 primary volume descriptor in sector
 *                  16 (ECMA-119: type 1, "CD001", the block size at 128, the root's record at 156).
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace testdiscs
{
	namespace fs = std::filesystem;

	const size_t SECTOR_USER = 2048;
	const size_t SECTOR_RAW = 2352;
	const size_t RAW_USER_OFFSET = 16;    // a mode 1 raw sector: 12 bytes of sync, 4 of header, then the user data
	const size_t PVD_SECTOR = 16;
	const size_t SECTORS = 24;            // the header, the volume descriptor and a few more

	inline void put(std::vector<uint8_t>& sector, size_t at, const std::string& text, size_t width)
	{
		for(size_t i = 0; i < width; i++) sector[at + i] = i < text.size() ? static_cast<uint8_t>(text[i]) : ' ';
	}

	// Sector 0's user data: the IP.BIN fields at CdReader::parseHeader's offsets.
	inline std::vector<uint8_t> header(const std::string& product, const std::string& title)
	{
		std::vector<uint8_t> s(SECTOR_USER, 0);
		put(s, 0x00, "SEGA SEGASATURN", 16);
		put(s, 0x10, "SEGA TP T-000", 16);
		put(s, 0x20, product, 10);
		put(s, 0x2A, "V1.001", 6);
		put(s, 0x30, "19961122", 8);
		put(s, 0x38, "CD-1/1", 8);
		put(s, 0x40, "JUE", 16);
		put(s, 0x50, "JA", 16);
		put(s, 0x60, title, 112);
		return s;
	}

	inline std::vector<uint8_t> volume()
	{
		std::vector<uint8_t> s(SECTOR_USER, 0);
		s[0] = 1;
		std::memcpy(&s[1], "CD001", 5);
		s[6] = 1;
		s[128] = SECTOR_USER & 0xFF; s[129] = SECTOR_USER >> 8;
		s[156] = 34;          // the root's record length
		s[158] = 20;          // its extent, LBA 20
		s[166] = 0x00; s[167] = 0x08;   // its size, 2048
		s[181] = 2;           // a directory
		return s;
	}

	// SECTORS sectors at `size` bytes each: sector 0 the header, 16 the volume descriptor when asked for.
	inline std::vector<uint8_t> image(const std::vector<uint8_t>& head, size_t size, bool withVolume)
	{
		std::vector<uint8_t> out(SECTORS * size, 0);
		const size_t user = size == SECTOR_RAW ? RAW_USER_OFFSET : 0;
		if(size == SECTOR_RAW)
			for(size_t n = 0; n < SECTORS; n++)
			{
				uint8_t* s = &out[n * size];
				for(int i = 1; i < 11; i++) s[i] = 0xFF;   // the sync: 00, ten FF, 00
				s[15] = 1;                                // mode 1
			}
		std::memcpy(&out[user], head.data(), SECTOR_USER);
		if(withVolume)
		{
			const std::vector<uint8_t> pvd = volume();
			std::memcpy(&out[PVD_SECTOR * size + user], pvd.data(), SECTOR_USER);
		}
		return out;
	}

	inline void write(const fs::path& path, const std::vector<uint8_t>& bytes)
	{
		fs::create_directories(path.parent_path());
		std::ofstream f(path, std::ios::binary);
		f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
	}

	inline void writeText(const fs::path& path, const std::string& text)
	{
		fs::create_directories(path.parent_path());
		std::ofstream f(path, std::ios::binary);
		f << text;
	}
}
