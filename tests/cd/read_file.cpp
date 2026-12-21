/**
 *    Name:         read_file.cpp
 *    Description:  Standalone test for CdReader::readFile (#311): on a 20-sector in-memory image every file
 *                  that lies inside the image is read back byte for byte, and a file whose sectors do not all
 *                  lie in the image is refused (nullopt) instead of being read short or copied past the end.
 *                  The refusal cases are the sizes that wrapped the old 32-bit sector count to a 0-byte buffer
 *                  (0xFFFFFFFF and 0xFFFFF801, the smallest size that wrapped it). With a disc image and the
 *                  folder it was built from as arguments, every file of its root directory is compared against
 *                  the file on disc.
 *    Version:      0.1.0
 *    Created:      21-12-2026
 *    Modified:     21-12-2026
 *    Author:       Sebastian Toyos
 */
#include "cd/cd.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace
{
	// The image: 20 sectors of 2048 bytes, as CdReader::detectSizeSector reads a 2048-byte-sector disc
	constexpr uint32_t SECTOR_BYTES = 2048;
	constexpr uint32_t IMAGE_SECTORS = 20;
	constexpr uint64_t IMAGE_BYTES = static_cast<uint64_t>(IMAGE_SECTORS) * SECTOR_BYTES;

	// The first 16 bytes of the IP.BIN: the system name of a Saturn disc, which detectSizeSector looks for.
	// These bytes are not the pattern below, so a case that covers them (the whole image) is compared against
	// the image itself and not against the pattern.
	constexpr const char* SYSTEM_NAME = "SEGA SEGASATURN ";
	constexpr size_t SYSTEM_NAME_LEN = 16;

	// The byte pattern of the image: i * 7 + i / 2048, so that a sector read from the wrong lba differs
	constexpr uint32_t PATTERN_MUL = 7;
	constexpr uint32_t PATTERN_DIV = 2048;
	constexpr uint32_t PATTERN_MASK = 0xFF;

	// The sizes that wrapped the old 32-bit sector count to 0 (0xFFFFF801 * 2048 = 0x1_FFFF_F800, 0 bytes)
	constexpr uint32_t SIZE_WRAP = 0xFFFFFFFFu;
	constexpr uint32_t SIZE_WRAP_MIN = 0xFFFFF801u;

	// A file of 1 byte takes one sector, so 2049 bytes from the last sector need one sector past it
	constexpr uint32_t PAST_END_SIZE = SECTOR_BYTES + 1;

	// The record name of an ISO9660 file carries the version suffix ";1" (ECMA-119 9.1.1), which the file on
	// disc does not have
	constexpr const char* VERSION_SUFFIX = ";1";

	int failures = 0;

	uint8_t imageByte(uint64_t i)
	{
		return static_cast<uint8_t>((i * PATTERN_MUL + i / PATTERN_DIV) & PATTERN_MASK);
	}

	std::vector<uint8_t> buildImage()
	{
		std::vector<uint8_t> bytes(static_cast<size_t>(IMAGE_BYTES));
		for(uint64_t i = 0; i < IMAGE_BYTES; i++) bytes[static_cast<size_t>(i)] = imageByte(i);
		std::memcpy(bytes.data(), SYSTEM_NAME, SYSTEM_NAME_LEN);
		return bytes;
	}

	// Prints one case line and counts the failure
	void report(const char* name, bool ok, const std::string& why)
	{
		if(ok)
		{
			std::printf("PASS %s\n", name);
			return;
		}
		failures++;
		std::printf("FAIL %s: %s\n", name, why.c_str());
	}

	// Compares the bytes readFile gave with the image's own bytes at [lba, lba + size): the image holds the
	// system name in its first 16 bytes, so the comparison is against the image, never against the pattern
	bool matchesImage(const std::vector<uint8_t>& image, uint32_t lba, uint32_t size, const std::vector<uint8_t>& out)
	{
		if(out.size() != size) return false;
		const uint64_t first = static_cast<uint64_t>(lba) * SECTOR_BYTES;
		for(uint32_t i = 0; i < size; i++)
		{
			if(out[i] != image[static_cast<size_t>(first + i)]) return false;
		}
		return true;
	}

	// A case whose answer is the refusal: the name is printed with what was refused
	void expectRefused(saturn::CdReader& disc, const char* name, const std::string& what, uint32_t lba, uint32_t size)
	{
		if(disc.readFile(lba, size).has_value())
		{
			report(name, false, "read " + std::to_string(size) + " bytes instead of refusing");
			return;
		}
		std::printf("PASS %s: %s\n", name, what.c_str());
	}

	// The name of the file on disc: the record's name without its ";1" version suffix
	std::string nameOfDiscFile(const std::string& record)
	{
		if(record.size() >= 2 && record.compare(record.size() - 2, 2, VERSION_SUFFIX) == 0)
			return record.substr(0, record.size() - 2);
		return record;
	}

	bool readFileWhole(const std::filesystem::path& path, std::vector<uint8_t>& out)
	{
		std::ifstream in(path, std::ios::binary);
		if(!in) return false;
		out.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		return true;
	}

	// The control: every file of the disc's root directory, against the file of the folder it was built from
	int control(int, char** argv)
	{
		saturn::CdReader disc;
		std::vector<uint8_t> bytes;
		if(!readFileWhole(std::filesystem::path(argv[1]), bytes))
		{
			std::printf("FAIL image: %s could not be read\n", argv[1]);
			return 1;
		}
		if(!disc.loadImage(bytes.data(), bytes.size(), std::filesystem::path(argv[1]).filename().string()))
		{
			std::printf("FAIL image: %s could not be loaded\n", argv[1]);
			return 1;
		}
		std::filesystem::path folder(argv[2]);
		int compared = 0;
		for(const saturn::CdReader::DirRecord& record : disc.listFiles("/"))
		{
			if(record.isDirectory) continue;
			const std::string name = nameOfDiscFile(record.name);
			const std::filesystem::path path = folder / name;
			std::vector<uint8_t> onDisc;
			if(!std::filesystem::exists(path) || !readFileWhole(path, onDisc))
			{
				std::printf("SKIP %s: not in the folder\n", name.c_str());
				continue;
			}
			const auto read = disc.readFile(record.lba, record.size);
			if(!read.has_value())
			{
				report(("file " + name).c_str(), false, "readFile refused lba " + std::to_string(record.lba) + " size " + std::to_string(record.size));
				continue;
			}
			compared++;
			if(*read == onDisc)
			{
				std::printf("PASS file %s (%zu bytes)\n", name.c_str(), onDisc.size());
				continue;
			}
			report(("file " + name).c_str(), false, "differs from the file on disc (" + std::to_string(read->size()) + " bytes read, " + std::to_string(onDisc.size()) + " on disc)");
		}
		if(compared == 0)
		{
			std::printf("FAIL control: no file of the disc was compared\n");
			return 1;
		}
		return 0;
	}
}

int main(int argc, char** argv)
{
	if(argc == 3) return control(argc, argv);

	const std::vector<uint8_t> bytes = buildImage();
	saturn::CdReader disc;
	if(!disc.loadImage(bytes.data(), bytes.size(), "read_file.iso"))
	{
		std::printf("FAIL image: read_file.iso could not be loaded\n");
		std::printf("read_file: 1 failures\n");
		return 1;
	}

	// A file inside the image, read back byte for byte
	{
		const auto out = disc.readFile(2, 5000);
		report("inside", out.has_value() && matchesImage(bytes, 2, 5000, *out), out.has_value() ? "bytes differ from the image" : "readFile refused it");
	}
	// A file that ends on the image's last sector is read: the check is lba + sectors - 1 <= lastLba
	{
		const auto out = disc.readFile(0, static_cast<uint32_t>(IMAGE_BYTES));
		report("to the end", out.has_value() && matchesImage(bytes, 0, static_cast<uint32_t>(IMAGE_BYTES), *out), out.has_value() ? "bytes differ from the image" : "readFile refused it");
	}
	{
		const auto out = disc.readFile(IMAGE_SECTORS - 1, SECTOR_BYTES);
		report("last sector", out.has_value() && matchesImage(bytes, IMAGE_SECTORS - 1, SECTOR_BYTES, *out), out.has_value() ? "bytes differ from the image" : "readFile refused it");
	}
	// A 0-byte file has no sector at all, so it lies in the image whatever its lba
	{
		const auto out = disc.readFile(5, 0);
		report("empty", out.has_value() && out->empty(), out.has_value() ? "not empty" : "readFile refused it");
	}

	// The refusals: the sectors of the file do not all lie in the image
	expectRefused(disc, "one past the end", "refused: lba 19 size 2049", IMAGE_SECTORS - 1, PAST_END_SIZE);
	expectRefused(disc, "size 0xFFFFFFFF", "refused: lba 0 size 4294967295", 0, SIZE_WRAP);
	expectRefused(disc, "size 0xFFFFF801", "refused: lba 0 size 4294965249", 0, SIZE_WRAP_MIN);
	expectRefused(disc, "lba past the end", "refused: lba 20 size 1", IMAGE_SECTORS, 1);
	// lba + sectors is counted in 64 bits: in 32 the last sector of this file, lba 0xFFFFFFFF, would not be past the end
	expectRefused(disc, "lba 0xFFFFFFFF", "refused: lba 4294967295 size 2048", 0xFFFFFFFFu, SECTOR_BYTES);

	std::printf("read_file: %d failures\n", failures);
	return failures ? 1 : 0;
}
