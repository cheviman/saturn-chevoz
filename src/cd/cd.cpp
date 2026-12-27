/**
 *    Name:         cd.cpp
 *    Description:  Ported from htmlsaturn (comments kept).
 *    Version:      0.1.3
 *    Created:      17-11-2026
 *    Modified:     21-12-2026
 *    Author:       Sebastian Toyos
 */
#include "sh2/sh2.h"
#include "cart/cart.h"
#include "cd/cd.h"
#include "m68k/m68k.h"
#include "m68k_core/m68k_core.h"
#include "scheduler/scheduler.h"
#include "scsp/scsp.h"
#include "scu/scu.h"
#include "system_bus/system_bus.h"
#include "vdp1/vdp1.h"
#include "vdp1_worker/vdp1_worker.h"
#include "vdp2/vdp2.h"
#include "vdp2_worker/vdp2_worker.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <cctype>
#include <algorithm>
#include <string>
#include <vector>
#include <array>
#include <functional>
#include <sstream>
#include <stdexcept>
#include <memory>
#include <regex>
#include <map>

namespace saturn
{

// ==== chunk cd_00 ====
CdReader::CdReader()
{
	this->headerGame = nullptr;
	this->sizeBlockIso = 2048;
	this->rootDir = nullptr;
}

std::string CdReader::text(const uint8_t* bytes, size_t start, size_t length)
{
	std::string s = "";
	for(size_t i = 0; i < length; i++)
	{
		const uint8_t c = bytes[start + i];
		if(c == 0) break;
		s += static_cast<char>(c);
	}
	// Trim trailing whitespace
	size_t endpos = s.find_last_not_of(" \t\n\r\f\v");
	if(endpos == std::string::npos)
	{
		s = "";
	}
	else
	{
		s = s.substr(0, endpos + 1);
	}
	return s;
}

uint32_t CdReader::u32be(const uint8_t* bytes, size_t off)
{
	return static_cast<uint32_t>(((static_cast<uint32_t>(bytes[off]) << 24) | (static_cast<uint32_t>(bytes[off + 1]) << 16) | (static_cast<uint32_t>(bytes[off + 2]) << 8) | static_cast<uint32_t>(bytes[off + 3])));
}

uint32_t CdReader::u32le(const uint8_t* bytes, size_t off)
{
	return static_cast<uint32_t>((static_cast<uint32_t>(bytes[off]) | (static_cast<uint32_t>(bytes[off + 1]) << 8) | (static_cast<uint32_t>(bytes[off + 2]) << 16) | (static_cast<uint32_t>(bytes[off + 3]) << 24)));
}

uint16_t CdReader::u16le(const uint8_t* bytes, size_t off)
{
	return static_cast<uint16_t>((static_cast<uint16_t>(bytes[off]) | (static_cast<uint16_t>(bytes[off + 1]) << 8)) & 0xFFFF);
}

void CdReader::buildTrack(uint32_t number, const std::string& type, uint32_t sectorSize, uint32_t lbaStart, size_t offsetFile, const CdBin& file)
{
	Track track;
	track.number = number;
	track.type = type;
	track.sectorSize = sectorSize;
	track.lbaStart = lbaStart;
	track.lbaPregap = lbaStart;
	track.offsetFile = offsetFile;
	track.bytes.file = file; // the file's bytes are shared, as cd.js keeps the same Uint8Array (#42)
	const size_t bytesLen = track.bytes.size();
	
	// how many sectors fit from offsetFile to the end of the file
	// (clamped to 0: an offset outside the file must not give a negative track)
	int64_t available = static_cast<int64_t>(bytesLen) - static_cast<int64_t>(offsetFile);
	int64_t count = 0;
	if(sectorSize > 0 && available > 0) count = available / sectorSize; // hardening: a sector size of 0 would divide by zero
	if(count < 0) count = 0;
	track.sectorsCount = static_cast<uint32_t>(count);
	
	track.lbaEnd = lbaStart + track.sectorsCount - 1; // last valid LBA
	this->tracks.push_back(track);
}

CdReader::Track* CdReader::trackOf(uint32_t lba)
{
	for(size_t i = 0; i < this->tracks.size(); i++)
	{
		const Track& p = this->tracks[i];
		if(lba >= p.lbaStart && lba <= p.lbaEnd) return &this->tracks[i];
	}
	return nullptr;
}

bool CdReader::loadImage(const uint8_t* bytesImage, size_t bytesImageLen, const std::string& fileName)
{
	return this->loadImage(std::make_shared<const std::vector<uint8_t>>(bytesImage, bytesImage + bytesImageLen), fileName);
}

// The image's bytes are taken as they are, with no copy (#42).
bool CdReader::loadImage(CdBin image, const std::string& fileName)
{
	(void)fileName;
	if(!image) image = std::make_shared<const std::vector<uint8_t>>();
	this->reset();

	const uint32_t sectorSize = this->detectSizeSector(image->data(), image->size());
	// Data track 1, starts at LBA 0 (FAD 150), offset 0.
	this->buildTrack(1, "data", sectorSize, 0, 0, image);

	this->postMount();
	return this->tracks.size() > 0;
}

uint32_t CdReader::detectSizeSector(const uint8_t* bytes, size_t bytesLen)
{
	if(bytesLen >= 16) // hardening: bytes[0..15] are only valid when the buffer is at least 16 bytes
	{
		// sync of a raw sector (mode1/mode2)
		const uint8_t sync[12] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
		bool isSync = true;
		for(int i = 0; i < 12; i++) if(bytes[i] != sync[i]) { isSync = false; break; }
		if(isSync) return 2352;

		// If the Saturn magic is at offset 0 -> plain user data (2048).
		if(CdReader::text(bytes, 0, 15) == "SEGA SEGASATURN") return 2048;
	}

	// ISO9660 PVD check: for 2048 the "CD001" is at LBA16 (+1 byte).
	if(bytesLen > 16 * 2048 + 6 && CdReader::text(bytes, 16 * 2048 + 1, 5) == "CD001") return 2048;
	// For 2352 mode1 the "CD001" is at LBA16 with offset 16 (sync+header).
	if(bytesLen > 16 * 2352 + 22 && CdReader::text(bytes, 16 * 2352 + 16 + 1, 5) == "CD001") return 2352;

	// Last resort: by divisibility of the size.
	if(bytesLen % 2352 == 0) return 2352;
	return 2048;
}

bool CdReader::loadCue(const std::string& textCue, const CdBinMap& mapOfBins)
{
	this->reset();
	try { // hardening: std::stoi throws on non-numeric CUE text

		std::vector<std::string> lines;
		std::stringstream ss(textCue);
		std::string line;
		while(std::getline(ss, line))
		{
			if(!line.empty() && line.back() == '\r') line.pop_back();
			lines.push_back(line);
		}

		CdBin currentBin;          // Uint8Array of the FILE in progress
		uint32_t baseDisc = 0;             // FAD of byte 0 of the FILE in progress (0 = first FILE)
		uint32_t pregap = 0;                // accumulated in FAD (frames)
		int numTrack = 0;
		std::string trackType = "data";
		uint32_t sizeSectorTrack = 2352;
		std::vector<Track> pending;           // tracks before resolving fad_end
		int64_t index0 = -1;                  // the current track's INDEX 00, in its file's frames

		auto msfAFad = [](uint8_t m, uint8_t s, uint8_t f) -> uint32_t {
			return (m * 4500) + (s * 75) + f;
		};

		for(size_t ln = 0; ln < lines.size(); ln++)
		{
			std::string line = lines[ln];
			// Trim
			size_t start = line.find_first_not_of(" \t\n\r");
			size_t end = line.find_last_not_of(" \t\n\r");
			if(start == std::string::npos) continue;
			line = line.substr(start, end - start + 1);
		
			if(line.empty()) continue;

			// Split by whitespace
			std::vector<std::string> parts;
			std::stringstream ssLine(line);
			std::string part;
			while(ssLine >> part)
			{
				parts.push_back(part);
			}

			if(parts.empty()) continue;

			std::string word = parts[0];
			for(char& c : word) c = toupper(c);

			if(word == "FILE")
			{
				// Close the previous FILE: its bytes take up REAL sectors on the disc,
				// so the next one starts after it. sizeSectorTrack still holds the one
				// from the last TRACK read, which is exactly that of the file being closed.
				// In a single-FILE cue this never runs (currentBin is null the
				// first time) and baseDisc stays at 0 -> the INDEXes are still
				// absolute, same as before.
				if(currentBin) baseDisc += static_cast<uint32_t>(currentBin->size() / sizeSectorTrack);

				// FILE "name.bin" BINARY  -> extract the name between quotes
				size_t q1 = line.find('"');
				size_t q2 = std::string::npos;
				if(q1 != std::string::npos)
				{
					q2 = line.find('"', q1 + 1);
				}
			
				std::string name;
				if(q1 != std::string::npos && q2 != std::string::npos)
				{
					name = line.substr(q1 + 1, q2 - q1 - 1);
				}
				else if(parts.size() > 1)
				{
					name = parts[1];
				}
			
				currentBin = this->resolveBin(name, mapOfBins);
				if(!currentBin)
				{
					// Fallback: first bin in the map if the name does not match.
					if(mapOfBins.size() == 1)
					{
						auto it = mapOfBins.begin();
						currentBin = it->second;
					}
				}
			}
			else if(word == "TRACK")
			{
				if(parts.size() > 1)
				{
					numTrack = std::stoi(parts[1]);
					index0 = -1;
				}
				std::string mode = (parts.size() > 2) ? parts[2] : "";
				for(char& c : mode) c = toupper(c);
			
				if(mode.find("AUDIO") == 0)
				{
					trackType = "audio";
					sizeSectorTrack = 2352;
				}
				else // MODE1/xxxx or MODE2/xxxx
				{
					trackType = "data";
					size_t bar = mode.find("/");
					if(bar != std::string::npos)
					{
						sizeSectorTrack = std::stoi(mode.substr(bar + 1));
						if(sizeSectorTrack <= 0) return false;   // hardening: a size of 0 divides by zero below
					}
					else
					{
						sizeSectorTrack = 2352;
					}
				}
			}
			else if(word == "PREGAP")
			{
				if(parts.size() > 1)
				{
					Msf t = this->parseMsf(parts[1]);
					pregap += msfAFad(t.minute, t.second, t.frame);
				}
			}
			else if(word == "INDEX")
			{
				if(parts.size() > 2)
				{
					int idx = std::stoi(parts[1]);
					Msf t = this->parseMsf(parts[2]);
					if(idx == 0) index0 = msfAFad(t.minute, t.second, t.frame);
					if(idx == 1 && currentBin)
					{
						uint32_t fadMsf = msfAFad(t.minute, t.second, t.frame);
						// The INDEX places the track INSIDE its file; baseDisc places the
						// file inside the disc. Added together they give the absolute FAD of INDEX 01.
						uint32_t fadStart = baseDisc + fadMsf + pregap + 150;
						uint32_t offset = fadMsf * sizeSectorTrack;  // byte inside the bin
					
						Track p;
						p.number = numTrack;
						p.type = trackType;
						p.sectorSize = sizeSectorTrack;
						p.lbaStart = fadStart - 150;             // we work in LBA
						p.lbaPregap = index0 < 0 ? p.lbaStart : p.lbaStart - (fadMsf - static_cast<uint32_t>(index0));
						p.offsetFile = offset;
						p.bytes.file = currentBin; // shared, not copied (#42)
						pending.push_back(p);
					}
				}
			}
		}

		// Materialize the tracks (buildTrack computes lbaEnd from the file size).
		std::sort(pending.begin(), pending.end(), [](const Track& a, const Track& b) {
			return a.lbaStart < b.lbaStart;
		});
		for(const auto& p : pending)
		{
			this->buildTrack(p.number, p.type, p.sectorSize, p.lbaStart, p.offsetFile, p.bytes.file);
			this->tracks.back().lbaPregap = p.lbaPregap;
		}

		// buildTrack stretches each track to the END OF ITS FILE. In a split cue that
		// is already correct (one file = one track), but in a single-FILE one it leaves
		// ALL the tracks ending at the end of the bin: track 1 eats the whole
		// disc and trackOf() returns it for any LBA, hiding the audio ones.
		// A track ends where the next one starts: trim (it only shrinks).
		for(size_t i = 0; i + 1 < this->tracks.size(); i++) // hardening: i < size() - 1 wraps when tracks is empty
		{
			Track& p = this->tracks[i];
			uint32_t limit = this->tracks[i + 1].lbaStart - 1;
			if(p.lbaEnd <= limit) continue;
			p.lbaEnd = limit;
			int64_t count = static_cast<int64_t>(limit) - static_cast<int64_t>(p.lbaStart) + 1;
			if(count < 0) count = 0;
			p.sectorsCount = static_cast<uint32_t>(count);
		}

		this->postMount();
		return this->tracks.size() > 0;
	}
	catch(const std::exception&) { return false; } // hardening: reject the image on any parse error
}

std::vector<uint8_t> CdReader::normUint8(const std::vector<uint8_t>& x)
{
	return x;
}


void CdReader::reset()
{
	this->tracks.clear();
	this->headerGame = nullptr;
	this->sizeBlockIso = 2048;
	this->rootDir = nullptr;
}
// ==== chunk cd_01 ====
// Helper for BCD conversion used in readSectorRaw2352
static uint8_t bcdEncode(uint32_t n)
{
	return static_cast<uint8_t>(((n / 10) << 4) | (n % 10));
}

std::vector<std::string> saturn::CdReader::filesOfCue(const std::string& textCue)
{
	const std::vector<std::string> names = {}; // placeholder, will be filled
	std::vector<std::string> result;
	
	// Split lines
	std::vector<std::string> lines;
	size_t start = 0;
	while (start < textCue.size())
	{
		size_t end = textCue.find_first_of("\r\n", start);
		if (end == std::string::npos)
		{
			lines.push_back(textCue.substr(start));
			break;
		}
		lines.push_back(textCue.substr(start, end - start));
		start = end + 1;
	}

	for (const auto& line : lines)
	{
		// Trim
		size_t b = line.find_first_not_of(" \t\n\r");
		size_t e = line.find_last_not_of(" \t\n\r");
		std::string l;
		if (b != std::string::npos && e != std::string::npos && b <= e)
			l = line.substr(b, e - b + 1);
		
		if (l.empty()) continue;

		// Check if starts with FILE (case-insensitive, word boundary)
		if (l.size() < 4) continue;
		std::string first4 = l.substr(0, 4);
		for (auto& c : first4) c = std::toupper(c);
		if (first4 != "FILE") continue;
		// Ensure it's a word boundary (next char is not alphanumeric/underscore, or end of string)
		if (l.size() > 4)
		{
			char next = l[4];
			if (std::isalnum(static_cast<unsigned char>(next)) || next == '_') continue;
		}

		// Extract name
		std::string name;
		size_t q1 = l.find('"');
		if (q1 != std::string::npos)
		{
			size_t q2 = l.find('"', q1 + 1);
			if (q2 != std::string::npos)
			{
				name = l.substr(q1 + 1, q2 - q1 - 1);
			}
		}
		else
		{
			// No quotes: split by whitespace and take second part
			// l is "FILE name.bin BINARY"
			// Skip "FILE"
			size_t pos = 4;
			// Skip spaces
			while (pos < l.size() && l[pos] == ' ') pos++;
			size_t endPos = l.find_first_of(" \t", pos);
			if (endPos == std::string::npos) endPos = l.size();
			name = l.substr(pos, endPos - pos);
		}

		// The name as the cue writes it, its folder included: the native headless reads it relative to the
		// cue's folder (#56). htmlsaturn's cd.js drops the folder because the browser hands it a flat list of
		// files; resolveBin() still falls back to the base name.
		if (!name.empty())
			result.push_back(name);
	}
	return result;
}

saturn::CdBin saturn::CdReader::resolveBin(const std::string& name, const CdBinMap& mapOfBins)
{
	if (mapOfBins.empty()) return nullptr;

	// The name as the cue writes it first: two files of the same base name in two folders are two files (#56).
	auto exact = mapOfBins.find(name);
	if (exact != mapOfBins.end()) return exact->second;

	// Get base name
	std::string base = name;
	size_t lastSlash = base.find_last_of("/\\");
	if (lastSlash != std::string::npos)
		base = base.substr(lastSlash + 1);
	
	// To lower case
	for (auto& c : base) c = std::tolower(c);

	for (const auto& pair : mapOfBins)
	{
		std::string key = pair.first;
		size_t lastSlashKey = key.find_last_of("/\\");
		if (lastSlashKey != std::string::npos)
			key = key.substr(lastSlashKey + 1);
		for (auto& c : key) c = std::tolower(c);

		if (key == base)
			return pair.second;
	}
	return nullptr;
}





// ------------------------------------------------------------ sector reading

// Returns the 2048 user data bytes of sector LBA.
//ok, 15-07-2026
std::array<uint8_t, 2048> saturn::CdReader::readSector(uint32_t lba)
{
	auto* p = this->trackOf(lba);
	if (!p) return std::array<uint8_t, 2048>{};

	const uint64_t base = p->offsetFile + static_cast<uint64_t>(lba - p->lbaStart) * p->sectorSize;
	std::array<uint8_t, 2048> out = {};

	if (p->type == "audio")
	{
		// CDDA: there is no "user" data; we return the first 2048 raw bytes.
		for (size_t i = 0; i < 2048; i++)
		{
			if (base + i < p->bytes.size())
				out[i] = p->bytes[base + i];
		}
		return out;
	}

	if (p->sectorSize == 2048)
	{
		for (size_t i = 0; i < 2048; i++)
		{
			if (base + i < p->bytes.size())
				out[i] = p->bytes[base + i];
		}
		return out;
	}

	if (p->sectorSize == 2352)
	{
		// sync(12) + header(4: min,sec,frame,mode). The mode is in byte 15.
		uint8_t mode = 0;
		if (base + 15 < p->bytes.size())
			mode = p->bytes[base + 15];
		uint64_t start;
		if (mode == 2)
		{
			// Mode2: if it is Form1/Form2 there is a subheader(8). Data at +24.
			// (Form2 is 2324 bytes; truncated to 2048 -> see the //? note at the top.)
			start = base + 24;
		}
		else
		{
			// Mode1 (or unknown): sync(12)+header(4) -> data at +16.
			start = base + 16;
		}
		for (size_t i = 0; i < 2048; i++)
		{
			if (start + i < p->bytes.size())
				out[i] = p->bytes[start + i];
		}
		return out;
	}

	if (p->sectorSize == 2336)
	{
		// Mode2 without sync/header: subheader(8) + data.
		uint64_t start = base + 8;
		for (size_t i = 0; i < 2048; i++)
		{
			if (start + i < p->bytes.size())
				out[i] = p->bytes[start + i];
		}
		return out;
	}

	if (p->sectorSize == 2448)
	{
		// 2352 (data) + 96 (subchannel). Data as in the 2352 case.
		uint8_t mode = 0;
		if (base + 15 < p->bytes.size())
			mode = p->bytes[base + 15];
		uint64_t start = base + (mode == 2 ? 24 : 16);
		for (size_t i = 0; i < 2048; i++)
		{
			if (start + i < p->bytes.size())
				out[i] = p->bytes[start + i];
		}
		return out;
	}

	// odd size: return whatever is there.
	for (size_t i = 0; i < 2048; i++)
	{
		if (base + i < p->bytes.size())
			out[i] = p->bytes[base + i];
	}
	return out;
}

// Same as readSector but taking the CD block's FAD (Frame Address).

// ALWAYS returns a 2352-byte raw sector (sync + header + data), which is
// the format in which the real CD block keeps the sectors in its buffers: the
// filters look at the MSF header and at the subheader of mode2 sectors, so the
// 2048 user bytes are not enough. If the image is 2048 (.iso), the sync and the
// mode1 header are synthesized from the LBA. The EDC/ECC stays at zero (nobody looks at it).
//ok, 16-07-2026
std::array<uint8_t, 2352> saturn::CdReader::readSectorRaw2352(uint32_t lba)
{
	auto* p = this->trackOf(lba);
	std::array<uint8_t, 2352> out = {};
	if (!p) return out;

	const uint64_t base = p->offsetFile + static_cast<uint64_t>(lba - p->lbaStart) * p->sectorSize;

	// 2352 and 2448 (2352 + subchannel) already start with the raw sector.
	if (p->sectorSize == 2352 || p->sectorSize == 2448)
	{
		for (size_t i = 0; i < 2352; i++)
		{
			if (base + i < p->bytes.size())
				out[i] = p->bytes[base + i];
		}
		return out;
	}

	// Sync of a raw sector: 00 FF*10 00.
	out[0] = 0x00;
	for (int i = 1; i <= 10; i++) out[i] = 0xFF;
	out[11] = 0x00;

	// Header: absolute MSF in BCD (FAD = LBA + 150) + mode byte.
	const uint32_t fad = lba + 150;
	out[12] = bcdEncode(fad / 4500);
	out[13] = bcdEncode((fad / 75) % 60);
	out[14] = bcdEncode(fad % 75);

	if (p->sectorSize == 2336)
	{
		// Mode2 without sync/header: the rest (subheader + data) goes as is.
		out[15] = 0x02;
		for (size_t i = 0; i < 2336; i++)
		{
			if (base + i < p->bytes.size())
				out[16 + i] = p->bytes[base + i];
		}
		return out;
	}

	// 2048 (.iso): mode1, user data from byte 16.
	out[15] = 0x01;
	for (size_t i = 0; i < 2048; i++)
	{
		if (base + i < p->bytes.size())
			out[16 + i] = p->bytes[base + i];
	}
	return out;
}

// Returns the full raw sector (sectorSize bytes) of a track. Useful for the
// CD block when the game asks for raw sectors (2352) instead of user data.
std::vector<uint8_t> saturn::CdReader::readSectorRaw(uint32_t lba)
{
	auto* p = this->trackOf(lba);
	if (!p) return std::vector<uint8_t>(2352, 0);
	const uint64_t base = p->offsetFile + static_cast<uint64_t>(lba - p->lbaStart) * p->sectorSize;
	std::vector<uint8_t> res;
	for (uint32_t i = 0; i < p->sectorSize; i++)
	{
		if (base + i < p->bytes.size())
			res.push_back(p->bytes[base + i]);
		else
			res.push_back(0);
	}
	return res;
}

// ----------------------------------------------------------- Saturn header (IP)

// Parses the Saturn CD-ROM header in sector 0 of the data track (LBA 0).
// Offsets taken from Yabause cs2.c (Cs2GetIP). The IP.BIN (Initial Program) takes up
// space from LBA 0 and its size is in the ipsize field (offset 0xE0).
//ok, 15-07-2026

// Maps the Saturn area symbols to readable names.

// Returns the game header (parsing it if needed).

// restored from the translation (the fix had dropped them)

CdReader::Msf CdReader::parseMsf(const std::string& str)
{
	struct Msf res = {0, 0, 0};
	if (str.empty()) return res;
	
	size_t c1 = str.find(':');
	if (c1 == std::string::npos) return res;
	size_t c2 = str.find(':', c1 + 1);
	if (c2 == std::string::npos) return res;

	res.minute = static_cast<uint8_t>(std::stoi(str.substr(0, c1)));
	res.second = static_cast<uint8_t>(std::stoi(str.substr(c1 + 1, c2 - c1 - 1)));
	res.frame = static_cast<uint8_t>(std::stoi(str.substr(c2 + 1)));
	return res;
}


void CdReader::postMount()
{
	try { this->parsePvd(); }      catch(...) { /* image without a valid ISO9660 */ }
	try { this->parseHeader(); }   catch(...) { /* image without a Saturn header */ }
}

std::array<uint8_t, 2048> CdReader::readSectorFad(uint32_t fad)
{
	return this->readSector(fad - 150);
}
// ==== chunk cd_02 ====
// Returns a copy of the IP.BIN (Initial Program) as a Uint8Array. Its size is
// ipSize (rounded to sectors). The CD block can load it into WRAM at boot.

// --------------------------------------------------------------- ISO9660 (FS)

// Parses the Primary Volume Descriptor (LBA 16) and stores the root directory.
// ISO9660 layout: 2048-byte descriptor; type(0)=1, "CD001"(1..5), version(6)=1.
// Logical block size at 128 (both-endian u16). Root dir record at 156 (34 b).
//ok, 15-07-2026
void CdReader::parsePvd()
{
	// Look for the PVD (type 1) from LBA 16; stop at the terminator (type 255).
	std::array<uint8_t, 2048> pvdSector;
	bool found = false;
	for(uint32_t lba = 16; lba < 32; lba++)
	{
		std::array<uint8_t, 2048> s = this->readSector(lba);
		if(CdReader::text(s.data(), 1, 5) != "CD001") break;
		uint8_t type = s[0];
		if(type == 1) { pvdSector = s; found = true; break; } // hardening: keep the sector alive (s dies each turn)
		if(type == 255) break; // set terminator
	}
	if(!found) { this->rootDir = nullptr; return; }

	this->sizeBlockIso = CdReader::u16le(pvdSector.data(), 128) ? CdReader::u16le(pvdSector.data(), 128) : 2048; // hardening: JS || returns the value, C++ || gives a bool

	// Directory record of the root starting at offset 156.
	DirRecord rr = this->parseDirRecord(pvdSector.data(), 2048, 156); // hardening: pass the sector length
	this->rootDir = new RootDir{ rr.lba, rr.size };
}

// Parses an ISO9660 "directory record" starting at an offset inside a buffer.
// Structure: [0]=len, [1]=extAttrLen, [2..9]=extent LBA (both-endian, LE at 2),
// [10..17]=data length (both-endian, LE at 10), [25]=flags (bit1=directory),
// [32]=identifier len, [33..]=identifier.
CdReader::DirRecord CdReader::parseDirRecord(const uint8_t* buf, size_t bufLen, size_t off)
{
	if(off + 33 > bufLen) return { "", 0, 0, false, 0 }; // hardening: the fixed offsets must fit the buffer
	uint8_t len = buf[off];
	if(len == 0) return { "", 0, 0, false, 0 };
	uint32_t lba    = CdReader::u32le(buf, off + 2);
	uint32_t size = CdReader::u32le(buf, off + 10);
	uint8_t flags  = buf[off + 25];
	uint8_t idLen  = buf[off + 32];
	if(off + 33 + idLen > bufLen) return { "", 0, 0, false, 0 }; // hardening: the name must fit the buffer
	std::string name;
	if(idLen == 1 && buf[off + 33] == 0x00)      name = ".";
	else if(idLen == 1 && buf[off + 33] == 0x01) name = "..";
	else
	{
		name = CdReader::text(buf, off + 33, idLen);
		// Strip the ";1" version suffix that ISO9660 adds to files.
		size_t pv = name.find(";");
		if(pv != std::string::npos) name = name.substr(0, pv);
	}
	return {
		name,
		lba,
		size,
		(flags & 0x02) != 0,
		len // #14: record length from buf[off], same byte htmlsaturn reads at cd.js:641
	};
}

// Reads a complete ISO9660 directory (it can take up several sectors) and returns
// the list of its entries. Records do not cross a sector boundary: a len=0
// means "skip to the next sector".
//ok, 15-07-2026
std::vector<CdReader::DirRecord> CdReader::readDirectory(uint32_t lba, uint32_t size)
{
	// hardening: compute in size_t so a crafted size cannot overflow the buffer
	size_t sectors = std::max<size_t>(1, (static_cast<size_t>(size) + 2047) / 2048);
	// never more sectors than the image has
	size_t totalSectors = 0;
	for(const Track& t : this->tracks) totalSectors += t.sectorsCount;
	if(sectors > totalSectors) sectors = totalSectors;
	std::vector<uint8_t> buf(sectors * 2048);
	for(size_t i = 0; i < sectors; i++)
	{
		std::array<uint8_t, 2048> s = this->readSector(lba + i);
		std::copy(s.begin(), s.end(), buf.begin() + i * 2048);
	}

	std::vector<DirRecord> inputs;
	size_t off = 0;
	while(off < size && off < buf.size())   // hardening: the buffer may be shorter than the size the record declares
	{
		uint8_t len = buf[off];
		if(len == 0)
		{
			// skip to the next sector boundary
			size_t nextBoundary = (off / 2048 + 1) * 2048;
			if(nextBoundary <= off) break;
			off = nextBoundary;
			continue;
		}
		DirRecord rec = this->parseDirRecord(buf.data(), buf.size(), off); // hardening: pass the buffer length
		if(rec.len > 0 && rec.name != "." && rec.name != "..") // #14: filter on record length, matching htmlsaturn cd.js:690
			inputs.push_back({ rec.name, rec.lba, rec.size, rec.isDirectory, rec.len });
		off += len;
	}
	return inputs;
}

// Walks the ISO9660 tree down to the requested path (e.g. "/", "/MPEG", "/DATA/X.BIN")
// and returns the directory record of the last component. Returns null if it does not exist.
CdReader::DirRecord* CdReader::resolvePath(const std::string& path)
{
	if(!this->rootDir) return nullptr;
	DirRecord current;
	current.lba = this->rootDir->lba;
	current.size = this->rootDir->size;
	current.isDirectory = true;
	
	std::vector<std::string> parts;
	std::string p = path;
	if(p.empty()) p = "/";
	size_t start = 0;
	while(start < p.size())
	{
		size_t end = p.find('/', start);
		if(end == std::string::npos) end = p.size();
		if(end > start) parts.push_back(p.substr(start, end - start));
		start = end + 1;
	}
	
	for(const auto& part : parts)
	{
		if(!current.isDirectory) return nullptr;
		auto children = this->readDirectory(current.lba, current.size);
		DirRecord* found = nullptr;
		std::string partUpper = part;
		std::transform(partUpper.begin(), partUpper.end(), partUpper.begin(), ::toupper);
		for(const auto& h : children)
		{
			std::string hUpper = h.name;
			std::transform(hUpper.begin(), hUpper.end(), hUpper.begin(), ::toupper);
			if(hUpper == partUpper)
			{
				found = new DirRecord(h);
				break;
			}
		}
		if(!found) return nullptr;
		current = *found;
		delete found;
	}
	
	DirRecord* result = new DirRecord(current);
	return result;
}

// Lists the files/directories of a path. path="/" is the root directory.
//ok, 15-07-2026
std::vector<CdReader::DirRecord> CdReader::listFiles(const std::string& path)
{
	DirRecord* addr = nullptr;
	if(path == "/" || path == "")
	{
		if(this->rootDir)
		{
			static DirRecord tempRoot;
			tempRoot.lba = this->rootDir->lba;
			tempRoot.size = this->rootDir->size;
			tempRoot.isDirectory = true;
			tempRoot.name = "/";
			addr = &tempRoot;
		}
		else
		{
			addr = nullptr;
		}
	}
	else
	{
		addr = this->resolvePath(path);
	}
	
	if(!addr || !addr->isDirectory)
	{
		if(addr && path != "/" && path != "") delete addr;
		return std::vector<DirRecord>();
	}
	
	auto result = this->readDirectory(addr->lba, addr->size);
	if(addr && path != "/" && path != "") delete addr;
	return result;
}

// Looks up a file by name in the WHOLE tree (recursive). Returns the first one
// that matches (case-insensitive, without the ";1"). null if it does not exist.
//ok, 15-07-2026
CdReader::DirRecord* CdReader::findFile(const std::string& name)
{
	if(!this->rootDir) return nullptr;
	
	std::string target = name;
	// Strip path
	size_t lastSlash = target.find_last_of("/\\");
	if(lastSlash != std::string::npos)
		target = target.substr(lastSlash + 1);
	std::transform(target.begin(), target.end(), target.begin(), ::toupper);
	
	std::set<uint32_t> visited;
	
	// Recursive lambda
	std::function<DirRecord*(uint32_t, uint32_t)> findIn = [&](uint32_t lba, uint32_t size) -> DirRecord*
	{
		if(visited.count(lba)) return nullptr; // anti-loop guard
		visited.insert(lba);
		auto children = this->readDirectory(lba, size);
		
		// Files at this level first.
		for(const auto& h : children)
		{
			if(!h.isDirectory)
			{
				std::string hUpper = h.name;
				std::transform(hUpper.begin(), hUpper.end(), hUpper.begin(), ::toupper);
				if(hUpper == target)
				{
					DirRecord* res = new DirRecord(h);
					return res;
				}
			}
		}
		
		// Then recursion into subdirectories.
		for(const auto& h : children)
		{
			if(h.isDirectory)
			{
				DirRecord* r = findIn(h.lba, h.size);
				if(r) return r;
			}
		}
		return nullptr;
	};
	
	return findIn(this->rootDir->lba, this->rootDir->size);
}

// Reads the full content of a file (by its record). A record's lba and size are the disc's word (ECMA-119 9.1.3, 9.1.4:
// two 32-bit fields), so the sectors are counted in 64 bits and the buffer sized in size_t, and a file whose sectors do
// not all lie in the image, by its last track's last sector, is refused (nullopt): a size from 0xFFFFF801 up wrapped the
// old 32-bit count to a 0-byte buffer, which the sectors were then copied past (#311). readDirectory caps its sectors
// at the image's count; a file is refused instead, because a file cut short is not the file its record names.
//ok, 21-12-2026
std::optional<std::vector<uint8_t>> CdReader::readFile(uint32_t lba, uint32_t size)
{
	constexpr uint64_t SECTOR_BYTES = 2048;
	const uint64_t sectors = (static_cast<uint64_t>(size) + SECTOR_BYTES - 1) / SECTOR_BYTES;
	if(sectors == 0) return std::vector<uint8_t>();
	// the image's last sector: the highest lbaEnd of its tracks
	bool any = false;
	uint64_t lastLba = 0;
	for(const Track& t : this->tracks)
	{
		if(t.sectorsCount == 0) continue;
		any = true;
		lastLba = std::max<uint64_t>(lastLba, t.lbaEnd);
	}
	if(!any || static_cast<uint64_t>(lba) + sectors - 1 > lastLba) return std::nullopt;
	// at most the image's sectors from here on, so the product fits a size_t on every host
	std::vector<uint8_t> out(static_cast<size_t>(sectors * SECTOR_BYTES));
	for(uint64_t i = 0; i < sectors; i++)
	{
		std::array<uint8_t, 2048> s = this->readSector(static_cast<uint32_t>(lba + i));
		std::copy(s.begin(), s.end(), out.begin() + static_cast<size_t>(i * SECTOR_BYTES));
	}
	out.resize(size);
	return out;
}
// ==== chunk cd_hand (hand port) ====

// ---- Hand port of cd.js parseHeader / mapRegions / info / getIpBin (the drafts filled the header
// ---- with guessed fields and invented getIpBin).

// Reads the Saturn header of sector 0. null (nullptr) if the disc is not a Saturn disc.
CdReader::HeaderGame* CdReader::parseHeader()
{
	const auto s = this->readSector(0);
	if(CdReader::text(s.data(), 0, 15) != "SEGA SEGASATURN")
	{
		this->headerGame.reset();
		return nullptr;
	}

	std::string region = CdReader::text(s.data(), 0x40, 16);
	region.erase(std::remove_if(region.begin(), region.end(), [](unsigned char c) { return std::isspace(c); }), region.end());
	// Date stored as YYYYMMDD (0x30..0x37).
	const std::string yyyymmdd = CdReader::text(s.data(), 0x30, 8);
	const std::string date = (yyyymmdd.length() == 8)
		? yyyymmdd.substr(6, 2) + "/" + yyyymmdd.substr(4, 2) + "/" + yyyymmdd.substr(0, 4)
		: yyyymmdd;

	auto h = std::make_unique<HeaderGame>();
	h->system        = CdReader::text(s.data(), 0x00, 16);                 // "SEGA SEGASATURN "
	h->maker         = CdReader::text(s.data(), 0x10, 16);                 // company / maker id
	h->productNumber = CdReader::text(s.data(), 0x20, 10);                 // T-xxxx / GS-xxxx
	h->version       = CdReader::text(s.data(), 0x2A, 6);                  // V1.000
	h->date          = date;                                               // DD/MM/YYYY
	h->rawDate       = yyyymmdd;
	h->device        = CdReader::text(s.data(), 0x38, 8);                  // CD-1/1
	h->region        = region;                                             // JTUBKAEL
	h->regions       = CdReader::mapRegions(region);
	h->peripherals   = CdReader::text(s.data(), 0x50, 16);                 // J M A ...
	h->title         = CdReader::text(s.data(), 0x60, 112);                // name of the game
	// IP (Initial Program) fields, big-endian u32:
	h->ipSize        = CdReader::u32be(s.data(), 0xE0);                    // size of the IP.BIN
	h->mSh2Stack     = CdReader::u32be(s.data(), 0xE8);                    // master SH-2 stack
	h->sSh2Stack     = CdReader::u32be(s.data(), 0xEC);                    // slave SH-2 stack
	h->firstProgAddr = CdReader::u32be(s.data(), 0xF0);                    // 1st read address
	h->firstProgSize = CdReader::u32be(s.data(), 0xF4);                    // 1st read size
	h->ipLba         = 0;                                                  // the IP starts at LBA 0
	this->headerGame = std::move(h);
	return this->headerGame.get();
}

// Maps the Saturn area symbols to readable names.
std::vector<std::string> CdReader::mapRegions(const std::string& symbols)
{
	static const std::map<char, std::string> names = { {'J', "Japan"}, {'T', "Taiwan/Asia"}, {'U', "USA"}, {'B', "Brazil"},
	                  {'K', "Korea"}, {'A', "Asia (NTSC)"}, {'E', "Europe"}, {'L', "Latin America"} };
	std::vector<std::string> r;
	for(const char c : symbols)
	{
		const auto it = names.find(c);
		if(it != names.end()) r.push_back(it->second);
	}
	return r;
}

// Returns the game header (parsing it if needed).
CdReader::HeaderGame* CdReader::info()
{
	if(!this->headerGame) this->parseHeader();
	return this->headerGame.get();
}

// Returns a copy of the IP.BIN (Initial Program). Its size is ipSize (rounded to sectors). The CD
// block can load it into WRAM at boot. Empty where the JS returns null.
std::vector<uint8_t> CdReader::getIpBin()
{
	const HeaderGame* h = this->info();
	if(!h) return {};
	const uint32_t size = h->ipSize > 0 ? h->ipSize : 0x8000;      // fallback 32KB (16 sectors)
	const uint32_t sectors = (size + 2047) / 2048;                  // Math.ceil(size / 2048)
	std::vector<uint8_t> out(sectors * 2048);
	for(uint32_t i = 0; i < sectors; i++)
	{
		const auto sec = this->readSector(i);
		std::copy(sec.begin(), sec.end(), out.begin() + i * 2048);
	}
	out.resize(size);                                               // subarray(0, size)
	return out;
}


}
