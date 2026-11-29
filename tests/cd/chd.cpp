/**
 *    Name:         chd.cpp
 *    Description:  A CD CHD against the .cue/.bin it was made from (#262): chd_fixture.chd's bins, tracks and
 *                  sectors through loadCue are the .cue/.bin's, and a damaged copy stops with DiscError.
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */

#include "cd/cd.h"
#include "machine/chd_disc.h"
#include "machine/machine.h"

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace
{

// The CD-ROM sector size used by the fixture's bins, in bytes.
constexpr uint32_t SECTOR = 2352;

// The number of frames per second on a CD-ROM, used to convert the cue's
// MM:SS:FF timestamps into frame counts.
constexpr uint32_t FRAMES_PER_SECOND = 75;

// chd_fixture.py's patterns: its LCG (the C standard's example rand()) and the ramps' steps and offsets.
constexpr uint32_t DATA_SEED = 262;
constexpr uint32_t LCG_MUL = 1103515245u;
constexpr uint32_t LCG_ADD = 12345u;
constexpr uint32_t LCG_SHIFT = 24;
constexpr uint32_t RAMP2_STEP = 3;
constexpr uint32_t RAMP2_OFFSET = 0;
constexpr uint32_t RAMP3_STEP = 5;
constexpr uint32_t RAMP3_OFFSET = 7;
constexpr uint32_t RAMP_SECTION_SHIFT = 11;

// The number of sectors in track 1: 17 frames.
constexpr uint32_t TRACK1_SECTORS = 17;

// The number of sectors in track 2: 150 + 75 = 225 frames.
constexpr uint32_t TRACK2_SECTORS = 2 * FRAMES_PER_SECOND + 75;

// The number of sectors in track 3: 50 frames.
constexpr uint32_t TRACK3_SECTORS = 50;

// The offset (in bytes) of the map's offset field in the CHD v5 header.
// MAME's chd.h (V5 header, 124 bytes, big-endian): the map offset is the u64 at byte 40.
constexpr size_t CHD_MAP_OFFSET_FIELD = 40;

// The offset (in bytes) of the metadata's first entry's offset field in the
// CHD v5 header. MAME's chd.h: the u64 at byte 48.
constexpr size_t CHD_METADATA_OFFSET_FIELD = 48;

// The offset (in bytes) of the data length field within a metadata entry.
// MAME's chd.h: the 24-bit big-endian length at entry + 5.
constexpr size_t CHD_METADATA_DATA_LEN_OFFSET = 5;

// The offset (in bytes) of the next entry's offset field within a metadata
// entry. MAME's chd.h: the u64 at entry + 8.
constexpr size_t CHD_METADATA_NEXT_OFFSET = 8;

// The size (in bytes) of the fixed part of a metadata entry before its data.
// MAME's chd.h: 16 bytes (the tag, a flags byte, the 24-bit length at +5, the u64 next at +8).
constexpr size_t CHD_METADATA_FIXED_SIZE = 16;

// The name of the temporary file used for the damaged CHD test.
constexpr const char* DAMAGED_CHD_NAME = "test_cd_chd_damaged.chd";

// The name of the temporary file used for the not-a-CHD test.
constexpr const char* NOT_CHD_NAME = "test_cd_chd_not.chd";

// The cue text for the fixture, matching the FILE names that the CHD's
// readChdAsCue produces.
constexpr const char* CUE_TEXT =
	"FILE \"chd_fixture (Track 1).bin\" BINARY\n"
	"  TRACK 01 MODE1/2352\n"
	"    INDEX 01 00:00:00\n"
	"FILE \"chd_fixture (Track 2).bin\" BINARY\n"
	"  TRACK 02 AUDIO\n"
	"    INDEX 00 00:00:00\n"
	"    INDEX 01 00:02:00\n"
	"FILE \"chd_fixture (Track 3).bin\" BINARY\n"
	"  TRACK 03 AUDIO\n"
	"    PREGAP 00:02:00\n"
	"    INDEX 01 00:00:00\n";

// The FILE names in the cue, in order.
constexpr const char* CUE_FILE_NAMES[] = {
	"chd_fixture (Track 1).bin",
	"chd_fixture (Track 2).bin",
	"chd_fixture (Track 3).bin"
};

// The number of FILE entries in the cue.
constexpr size_t CUE_FILE_COUNT = 3;

// Generate the noise pattern for track 1, as tests/cd/chd_fixture.py does.
// The LCG: x = x * 1103515245 + 12345 (mod 2^32), byte = x >> 24.
std::vector<uint8_t> makeTrack1()
{
	std::vector<uint8_t> data(TRACK1_SECTORS * SECTOR);
	uint32_t x = DATA_SEED;
	for (size_t i = 0; i < data.size(); i++)
	{
		x = x * LCG_MUL + LCG_ADD;
		data[i] = static_cast<uint8_t>(x >> LCG_SHIFT);
	}
	return data;
}

// Generate the ramp pattern for a track, as tests/cd/chd_fixture.py does.
// byte i = (i * step + offset + (i >> 11)) & 0xFF.
std::vector<uint8_t> makeRamp(uint32_t sectorCount, uint32_t step, uint32_t offset)
{
	std::vector<uint8_t> data(sectorCount * SECTOR);
	for (size_t i = 0; i < data.size(); i++)
	{
		data[i] = static_cast<uint8_t>(i * step + offset + (i >> RAMP_SECTION_SHIFT));
	}
	return data;
}

// Generate the ramp pattern for track 2.
std::vector<uint8_t> makeTrack2()
{
	return makeRamp(TRACK2_SECTORS, RAMP2_STEP, RAMP2_OFFSET);
}

// Generate the ramp pattern for track 3.
std::vector<uint8_t> makeTrack3()
{
	return makeRamp(TRACK3_SECTORS, RAMP3_STEP, RAMP3_OFFSET);
}

// Read a big-endian 64-bit integer from a byte buffer.
uint64_t readU64BE(const std::vector<uint8_t>& data, size_t offset)
{
	uint64_t value = 0;
	for (int i = 0; i < 8; i++)
	{
		value = (value << 8) | data[offset + i];
	}
	return value;
}

// Read a big-endian 24-bit integer from a byte buffer.
uint32_t readU24BE(const std::vector<uint8_t>& data, size_t offset)
{
	return (static_cast<uint32_t>(data[offset]) << 16) |
		   (static_cast<uint32_t>(data[offset + 1]) << 8) |
		   static_cast<uint32_t>(data[offset + 2]);
}

// Read an entire file into a byte vector.
std::vector<uint8_t> readFile(const std::filesystem::path& path)
{
	std::ifstream in(path, std::ios::binary);
	std::vector<uint8_t> buf;
	if (in)
	{
		buf.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
	}
	return buf;
}

// Write a byte vector to a file.
void writeFile(const std::filesystem::path& path, const std::vector<uint8_t>& data)
{
	std::ofstream out(path, std::ios::binary);
	out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
}

} // anonymous namespace

int main(int argc, char** argv)
{
	if (argc != 2)
	{
		std::cerr << "usage: test_cd_chd <chd_fixture.chd>\n";
		return 2;
	}

	const std::filesystem::path chdPath = argv[1];
	int failures = 0;

	// Worked-out bins for the three tracks.
	const auto track1 = makeTrack1();
	const auto track2 = makeTrack2();
	const auto track3 = makeTrack3();

	// Check 1: readChdAsCue returns the correct bins.
	saturn::machine::ChdAsCue chd;
	try
	{
		chd = saturn::machine::readChdAsCue(chdPath);
	}
	catch (const saturn::machine::DiscError& e)
	{
		std::cerr << "chd: readChdAsCue threw DiscError: " << e.what() << "\n";
		return 1;
	}

	if (chd.bins.size() != CUE_FILE_COUNT)
	{
		std::cerr << "chd: expected " << CUE_FILE_COUNT << " bins, got " << chd.bins.size() << "\n";
		failures++;
	}
	else
	{
		const std::vector<std::string> expectedNames = { "track01.bin", "track02.bin", "track03.bin" };
		const std::vector<std::vector<uint8_t>> expectedData = { track1, track2, track3 };
		for (size_t i = 0; i < CUE_FILE_COUNT; i++)
		{
			auto it = chd.bins.find(expectedNames[i]);
			if (it == chd.bins.end())
			{
				std::cerr << "chd: missing bin " << expectedNames[i] << "\n";
				failures++;
				continue;
			}
			const auto& bin = *it->second;
			if (bin.size() != expectedData[i].size())
			{
				std::cerr << "chd: bin " << expectedNames[i] << " size " << bin.size()
						  << " != expected " << expectedData[i].size() << "\n";
				failures++;
				continue;
			}
			for (size_t j = 0; j < bin.size(); j++)
			{
				if (bin[j] != expectedData[i][j])
				{
					std::cerr << "chd: bin " << expectedNames[i] << " differs at byte " << j
							  << " (got " << static_cast<int>(bin[j])
							  << ", expected " << static_cast<int>(expectedData[i][j]) << ")\n";
					failures++;
					break;
				}
			}
		}
	}

	// Check 2: loadCue on the control cue and on the CHD's cue produce the
	// same tracks.
	saturn::CdBinMap controlMap;
	for (size_t i = 0; i < CUE_FILE_COUNT; i++)
	{
		const std::vector<uint8_t>& data = (i == 0) ? track1 : (i == 1) ? track2 : track3;
		controlMap[CUE_FILE_NAMES[i]] = std::make_shared<const std::vector<uint8_t>>(data);
	}

	saturn::CdReader control;
	if (!control.loadCue(CUE_TEXT, controlMap))
	{
		std::cerr << "chd: control.loadCue failed\n";
		failures++;
	}

	saturn::CdReader fromChd;
	if (!fromChd.loadCue(chd.textCue, chd.bins))
	{
		std::cerr << "chd: fromChd.loadCue failed\n";
		failures++;
	}
	else if (control.tracks.size() != fromChd.tracks.size())
	{
		std::cerr << "chd: track count " << fromChd.tracks.size()
				  << " != control " << control.tracks.size() << "\n";
		failures++;
	}
	else
	{
		for (size_t i = 0; i < control.tracks.size(); i++)
		{
			const auto& a = control.tracks[i];
			const auto& b = fromChd.tracks[i];
			if (a.number != b.number)
			{
				std::cerr << "chd: track " << i << " number " << b.number
						  << " != " << a.number << "\n";
				failures++;
			}
			if (a.type != b.type)
			{
				std::cerr << "chd: track " << i << " type \"" << b.type
						  << "\" != \"" << a.type << "\"\n";
				failures++;
			}
			if (a.sectorSize != b.sectorSize)
			{
				std::cerr << "chd: track " << i << " sectorSize " << b.sectorSize
						  << " != " << a.sectorSize << "\n";
				failures++;
			}
			if (a.lbaStart != b.lbaStart)
			{
				std::cerr << "chd: track " << i << " lbaStart " << b.lbaStart
						  << " != " << a.lbaStart << "\n";
				failures++;
			}
			if (a.sectorsCount != b.sectorsCount)
			{
				std::cerr << "chd: track " << i << " sectorsCount " << b.sectorsCount
						  << " != " << a.sectorsCount << "\n";
				failures++;
			}
			if (a.lbaEnd != b.lbaEnd)
			{
				std::cerr << "chd: track " << i << " lbaEnd " << b.lbaEnd
						  << " != " << a.lbaEnd << "\n";
				failures++;
			}
		}
	}

	// Check 3: every sector from 0 to the last track's lbaEnd + 2*75 is the
	// same in both readers.
	if (fromChd.tracks.size() > 0)
	{
		const uint32_t lastLbaEnd = fromChd.tracks.back().lbaEnd;
		const uint32_t maxLba = lastLbaEnd + 2 * FRAMES_PER_SECOND;
		uint32_t firstDiffLba = 0;
		uint32_t diffCount = 0;
		for (uint32_t lba = 0; lba <= maxLba; lba++)
		{
			auto aSec = control.readSector(lba);
			auto bSec = fromChd.readSector(lba);
			auto aRaw = control.readSectorRaw(lba);
			auto bRaw = fromChd.readSectorRaw(lba);
			if (aSec != bSec || aRaw != bRaw)
			{
				if (diffCount == 0)
				{
					firstDiffLba = lba;
				}
				diffCount++;
			}
		}
		if (diffCount > 0)
		{
			std::cerr << "chd: " << diffCount << " sectors differ, first at LBA "
					  << firstDiffLba << "\n";
			failures++;
		}
	}

	// Check 4: a damaged CHD throws DiscError with "damaged" in the message.
	{
		const std::vector<uint8_t> original = readFile(chdPath);
		if (original.empty())
		{
			std::cerr << "chd: cannot read " << chdPath << "\n";
			return 1;
		}

		if (original.size() < CHD_MAP_OFFSET_FIELD + 8)
		{
			std::cerr << "chd: file too small for CHD header\n";
			failures++;
		}
		else
		{
			const uint64_t mapOffset = readU64BE(original, CHD_MAP_OFFSET_FIELD);
			const uint64_t metadataOffset = readU64BE(original, CHD_METADATA_OFFSET_FIELD);

			// Walk the metadata entries to find the end of the last entry's data.
			size_t off = static_cast<size_t>(metadataOffset);
			size_t lastDataEnd = off;
			while (true)
			{
				if (off + CHD_METADATA_FIXED_SIZE > original.size())
				{
					break;
				}
				const uint32_t dataLen = readU24BE(original, off + CHD_METADATA_DATA_LEN_OFFSET);
				const uint64_t nextOff = readU64BE(original, off + CHD_METADATA_NEXT_OFFSET);
				lastDataEnd = off + CHD_METADATA_FIXED_SIZE + dataLen;
				if (nextOff == 0)
				{
					break;
				}
				off = static_cast<size_t>(nextOff);
			}

			// The hunks lie between the end of the last metadata entry's data
			// and the map's offset; flip the byte at the middle of that span.
			std::vector<uint8_t> damaged = original;
			const size_t hunkStart = lastDataEnd;
			const size_t hunkEnd = static_cast<size_t>(mapOffset);
			if (hunkEnd > hunkStart)
			{
				const size_t mid = hunkStart + (hunkEnd - hunkStart) / 2;
				damaged[mid] ^= 0xFF;
			}

			const std::filesystem::path damagedPath =
				std::filesystem::temp_directory_path() / DAMAGED_CHD_NAME;

			writeFile(damagedPath, damaged);

			bool threw = false;
			std::string what;
			try
			{
				saturn::machine::readChdAsCue(damagedPath);
			}
			catch (const saturn::machine::DiscError& e)
			{
				threw = true;
				what = e.what();
			}
			std::cerr << "chd: damaged readChdAsCue: " << (threw ? "threw" : "did not throw")
					  << (threw ? ": " + what : "") << "\n";
			if (!threw)
			{
				std::cerr << "chd: damaged CHD did not throw DiscError\n";
				failures++;
			}
			else if (what.find("damaged") == std::string::npos)
			{
				std::cerr << "chd: damaged CHD DiscError message does not contain \"damaged\": "
						  << what << "\n";
				failures++;
			}

			// Control: the undamaged bytes must not throw.
			writeFile(damagedPath, original);
			try
			{
				saturn::machine::readChdAsCue(damagedPath);
			}
			catch (const saturn::machine::DiscError& e)
			{
				std::cerr << "chd: undamaged CHD threw DiscError: " << e.what() << "\n";
				failures++;
			}

			std::filesystem::remove(damagedPath);
		}
	}

	// Check 5: a file that is not a CHD throws DiscError.
	{
		const std::filesystem::path notPath =
			std::filesystem::temp_directory_path() / NOT_CHD_NAME;
		{
			std::ofstream out(notPath, std::ios::binary);
			out.write(CUE_TEXT, static_cast<std::streamsize>(std::strlen(CUE_TEXT)));
		}
		bool threw = false;
		try
		{
			saturn::machine::readChdAsCue(notPath);
		}
		catch (const saturn::machine::DiscError&)
		{
			threw = true;
		}
		if (!threw)
		{
			std::cerr << "chd: non-CHD file did not throw DiscError\n";
			failures++;
		}
		std::filesystem::remove(notPath);
	}

	if (failures == 0)
	{
		std::cout << "chd: the bins, the tracks, every sector, the damaged and the non-CHD file all pass\n";
		return 0;
	}
	std::cerr << "chd: " << failures << " failures\n";
	return 1;
}
