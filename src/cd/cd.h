/**
 *    Name:         cd.h
 *    Description:  Sega Saturn disc image reader/parser; a line-for-line port of htmlsaturn's cd.js.
 *    Version:      0.1.2
 *    Created:      16-11-2026
 *    Modified:     21-12-2026
 *    Author:       Sebastian Toyos
 */

#pragma once

#include <cstdint>
#include <array>
#include <vector>
#include <string>
#include <functional>
#include <memory>
#include <map>
#include <optional>

namespace saturn
{

class Sh2;
class SystemBus;
class Scheduler;
class ScuDspEngine;
class Vdp1;
class Vdp2;
class ScspEngine;
class CdReader;
class Cartridge;
class M68k;
class M68kCore;

// The bytes of one FILE of a cue (or of a loose image), held once and shared by every track
// that file holds, as cd.js shares one Uint8Array between them: a copy per track cost tracks x
// file size, 40 GB for a 500 MB single-FILE disc of 41 tracks (#42).
using CdBin = std::shared_ptr<const std::vector<uint8_t>>;
using CdBinMap = std::map<std::string, CdBin>;

class CdReader
{
public:
	struct Track;
	struct Msf;
	struct HeaderGame;
	struct DirRecord;
	struct RootDir;
	// State
	std::vector<Track> tracks; // track table (one per TRACK on the disc)
	std::unique_ptr<HeaderGame> headerGame; // cache of the parsed Saturn header (null: none / not a Saturn disc)
	uint32_t sizeBlockIso; // ISO9660 logical block size, taken from the PVD
	RootDir* rootDir; // {lba, size} of the ISO9660 root directory

	// Constructor
	CdReader();

	// Helpers
	static std::string text(const uint8_t* bytes, size_t start, size_t length);
	static uint32_t u32be(const uint8_t* bytes, size_t off);
	static uint32_t u32le(const uint8_t* bytes, size_t off);
	static uint16_t u16le(const uint8_t* bytes, size_t off);

	// Track management
	void buildTrack(uint32_t number, const std::string& type, uint32_t sectorSize, uint32_t lbaStart, size_t offsetFile, const CdBin& file);
	Track* trackOf(uint32_t lba);

	// Loading
	bool loadImage(const uint8_t* bytesImage, size_t bytesImageLen, const std::string& fileName);
	bool loadImage(CdBin image, const std::string& fileName);
	uint32_t detectSizeSector(const uint8_t* bytes, size_t bytesLen);
	bool loadCue(const std::string& textCue, const CdBinMap& mapOfBins);
	static std::vector<std::string> filesOfCue(const std::string& textCue);
	CdBin resolveBin(const std::string& name, const CdBinMap& mapOfBins);
	std::vector<uint8_t> normUint8(const std::vector<uint8_t>& x);
	Msf parseMsf(const std::string& str);
	void reset();
	void postMount();

	// Sector reading
	std::array<uint8_t, 2048> readSector(uint32_t lba);
	std::array<uint8_t, 2048> readSectorFad(uint32_t fad);
	std::array<uint8_t, 2352> readSectorRaw2352(uint32_t lba);
	std::vector<uint8_t> readSectorRaw(uint32_t lba);

	// Header parsing
	HeaderGame* parseHeader();   // nullptr where the JS returns null
	static std::vector<std::string> mapRegions(const std::string& symbols);
	HeaderGame* info();
	std::vector<uint8_t> getIpBin();

	// ISO9660 parsing
	void parsePvd();
	DirRecord parseDirRecord(const uint8_t* buf, size_t bufLen, size_t off);
	std::vector<DirRecord> readDirectory(uint32_t lba, uint32_t size);
	DirRecord* resolvePath(const std::string& path);
	std::vector<DirRecord> listFiles(const std::string& path = "/");
	DirRecord* findFile(const std::string& name);
	// nullopt when the file's sectors do not all lie in the image (#311)
	std::optional<std::vector<uint8_t>> readFile(uint32_t lba, uint32_t size);

public: // the nested types are used by the bus (the JS has no private)
	// Internal structures
	// A track's view of its file: the whole file, as in cd.js, read from offsetFile on (#42)
	struct FileBytes
	{
		CdBin file;
		size_t size() const { return this->file ? this->file->size() : 0; }
		uint8_t operator[](size_t i) const { return (*this->file)[i]; }
		const uint8_t* data() const { return this->file ? this->file->data() : nullptr; }
	};

	struct Track
	{
		uint32_t number;
		std::string type; // 'data' | 'audio'
		uint32_t sectorSize;
		uint32_t lbaStart;
		uint32_t lbaPregap;   // INDEX 00's LBA; lbaStart when the track has none
		size_t offsetFile;
		FileBytes bytes; // shared with the other tracks of its file, never copied (#42)
		uint32_t sectorsCount;
		uint32_t lbaEnd;
	};

	// The Saturn header of sector 0, field for field as cd.js parseHeader builds it
	struct HeaderGame
	{
		std::string system;        // "SEGA SEGASATURN "
		std::string maker;         // company / maker id
		std::string productNumber; // T-xxxx / GS-xxxx
		std::string version;       // V1.000
		std::string date;          // DD/MM/YYYY
		std::string rawDate;
		std::string device;        // CD-1/1
		std::string region;        // JTUBKAEL
		std::vector<std::string> regions;
		std::string peripherals;   // J M A ...
		std::string title;         // name of the game
		uint32_t ipSize;           // size of the IP.BIN
		uint32_t mSh2Stack;        // master SH-2 stack
		uint32_t sSh2Stack;        // slave SH-2 stack
		uint32_t firstProgAddr;    // 1st read address
		uint32_t firstProgSize;    // 1st read size
		uint32_t ipLba;            // the IP starts at LBA 0
	};

	struct RootDir
	{
		uint32_t lba;
		uint32_t size;
	};

	struct Msf
	{
		uint8_t minute;
		uint8_t second;
		uint8_t frame;
	};

	struct DirRecord
	{
		std::string name;
		uint32_t lba;
		uint32_t size;
		bool isDirectory;
		uint8_t len; // #14: record length, matches htmlsaturn cd.js:690
	};
};

} // namespace saturn
