/**
 *    Name:         iso.h
 *    Description:  The disc the board's tests read (#180): an ISO 9660 image of one data track, with a root directory
 *                  and one file, and with or without a Saturn header.
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace
{
	constexpr uint32_t SECTORS = 64, ROOT_LBA = 20, FILE_LBA = 24, FILE_BYTES = 5000;

	void both32(uint8_t* p, uint32_t v)
	{
		for(int i = 0; i < 4; i++) { p[i] = static_cast<uint8_t>(v >> (8 * i)); p[7 - i] = p[i]; }
	}

	// One ISO 9660 record; returns its length.
	size_t record(uint8_t* p, uint32_t lba, uint32_t bytes, uint8_t flags, const std::string& name)
	{
		const size_t length = 33 + name.size() + (name.size() % 2 ? 0 : 1);
		std::memset(p, 0, length);
		p[0] = static_cast<uint8_t>(length);
		both32(p + 2, lba);
		both32(p + 10, bytes);
		p[25] = flags;
		p[32] = static_cast<uint8_t>(name.size());
		std::memcpy(p + 33, name.data(), name.size());
		return length;
	}

	std::vector<uint8_t> make_image(bool saturn)
	{
		std::vector<uint8_t> image(SECTORS * 2048, 0);
		for(size_t i = 2 * 2048; i < image.size(); i++) image[i] = static_cast<uint8_t>(i / 2048 + i);
		if(saturn) std::memcpy(image.data(), "SEGA SEGASATURN ", 16);
		uint8_t* pvd = image.data() + 16 * 2048;
		std::memset(pvd, 0, 2048);
		std::memcpy(pvd, "\001CD001\001", 7);
		record(pvd + 156, ROOT_LBA, 2048, 2, std::string(1, '\0'));
		uint8_t* root = image.data() + ROOT_LBA * 2048;
		std::memset(root, 0, 2048);
		size_t at = record(root, ROOT_LBA, 2048, 2, std::string(1, '\0'));
		at += record(root + at, ROOT_LBA, 2048, 2, std::string(1, '\1'));
		record(root + at, FILE_LBA, FILE_BYTES, 0, "A.BIN;1");
		return image;
	}
}
