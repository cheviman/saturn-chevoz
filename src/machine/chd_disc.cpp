/**
 *    Name:         chd_disc.cpp
 *    Description:  A CD CHD image read as the .cue and .bin files it was made from (#89).
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */

#include "machine/chd_disc.h"
#include "machine/host_text.h"
#include "machine/machine.h"

#include <libchdr/chd.h>
#include <libchdr/cdrom.h>

#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace saturn
{
namespace machine
{

namespace
{
	// A cue's MM:SS:FF counts CD frames (sectors): 75 a second, 60 seconds a minute (the Red Book's MSF, as
	// CdReader::loadCue reads it back).
	constexpr uint32_t FRAMES_PER_SECOND = 75;
	constexpr uint32_t SECONDS_PER_MINUTE = 60;
	constexpr uint32_t FRAMES_PER_MINUTE = FRAMES_PER_SECOND * SECONDS_PER_MINUTE;
	// The MSF address space ends at 99:59:74: no disc a cue can say holds more frames. It also bounds what a damaged
	// or hostile CHD's metadata can make this reader allocate (about 1 GB of 2352-byte sectors).
	constexpr uint64_t MSF_MINUTES = 100;
	constexpr uint64_t MAX_DISC_FRAMES = MSF_MINUTES * FRAMES_PER_MINUTE;
	// The bytes of one CD audio sample of one channel: the CHD keeps them big-endian, a .bin little-endian.
	constexpr uint32_t AUDIO_SAMPLE_BYTES = 2;
	// The pregap's sectors are stored in the track's frames when the CHT2's PGTYPE starts with this letter
	// (MAME's cdrom.h: "V" for a pregap held in the data, as a Redump .bin holds it before INDEX 01).
	constexpr char PREGAP_IN_DATA = 'V';
	// Room for one track's metadata text ("TRACK:%d TYPE:%s SUBTYPE:%s FRAMES:%d PREGAP:%d PGTYPE:%s PGSUB:%s
	// POSTGAP:%d" is under 128 bytes for every type name chd.h knows).
	constexpr size_t METADATA_TEXT_SIZE = 256;

	// A track type of chd.h's CHT2 metadata: the bytes of sector data each of its frames holds (the first ones of the
	// frame's CD_MAX_SECTOR_DATA; the CD_MAX_SUBCODE_DATA after them are subcode, which a .bin doesn't carry) and the
	// cue's mode for those sectors.
	struct TrackType
	{
		const char* name;
		uint32_t dataSize;
		const char* cueMode;
	};
	const TrackType TRACK_TYPES[] = {
		{ "MODE1", 2048, "MODE1/2048" },
		{ "MODE1_RAW", 2352, "MODE1/2352" },
		{ "MODE2", 2336, "MODE2/2336" },
		{ "MODE2_FORM1", 2048, "MODE2/2048" },
		{ "MODE2_FORM2", 2324, "MODE2/2324" },
		{ "MODE2_FORM_MIX", 2336, "MODE2/2336" },
		{ "MODE2_RAW", 2352, "MODE2/2352" },
		{ "AUDIO", 2352, "AUDIO" },
	};

	const TrackType* trackType(const std::string& name)
	{
		for(const auto& type : TRACK_TYPES)
			if(name == type.name) return &type;
		return nullptr;
	}

	// One track as the CHD's metadata gives it.
	struct ChdTrack
	{
		uint32_t number = 0;
		std::string type;
		uint32_t frames = 0;   // stored frames, the pregap's first when it is held in the data
		uint32_t pregap = 0;
		std::string pgtype;
		uint32_t postgap = 0;
	};

	// "KEY:value KEY:value ..." into its fields. Parsed by hand, not with sscanf: a field missing or out of range is
	// a refusal, never a value left as it was.
	bool parseTrackMetadata(const std::string& text, bool withGaps, ChdTrack& track)
	{
		std::map<std::string, std::string> fields;
		std::istringstream words(text);
		std::string word;
		while(words >> word)
		{
			const size_t colon = word.find(':');
			if(colon == std::string::npos) return false;
			fields[word.substr(0, colon)] = word.substr(colon + 1);
		}
		auto number = [&](const char* key, uint32_t& out) {
			const auto it = fields.find(key);
			if(it == fields.end() || it->second.empty()) return false;
			const char* first = it->second.data();
			const char* last = first + it->second.size();
			const auto [end, error] = std::from_chars(first, last, out);
			return error == std::errc() && end == last;
		};
		auto name = [&](const char* key, std::string& out) {
			const auto it = fields.find(key);
			if(it == fields.end()) return false;
			out = it->second;
			return true;
		};
		if(!number("TRACK", track.number) || !name("TYPE", track.type) || !number("FRAMES", track.frames)) return false;
		if(!withGaps) return true;
		return number("PREGAP", track.pregap) && name("PGTYPE", track.pgtype) && number("POSTGAP", track.postgap);
	}

	// "MM:SS:FF" of a frame count, two digits each.
	std::string msf(uint32_t frames)
	{
		char text[16];
		std::snprintf(text, sizeof(text), "%02u:%02u:%02u", frames / FRAMES_PER_MINUTE,
			(frames / FRAMES_PER_SECOND) % SECONDS_PER_MINUTE, frames % FRAMES_PER_SECOND);
		return text;
	}

	std::string twoDigits(uint32_t number)
	{
		char text[16];
		std::snprintf(text, sizeof(text), "%02u", number);
		return text;
	}

	struct FileCloser
	{
		void operator()(FILE* file) const { std::fclose(file); }
	};
	struct ChdCloser
	{
		void operator()(chd_file* chd) const { chd_close(chd); }
	};

	std::unique_ptr<FILE, FileCloser> openRead(const std::filesystem::path& path)
	{
		FILE* file = nullptr;
#ifdef _WIN32
		// The wide name: a disc's name in any script opens (fopen takes the ANSI code page's).
		if(_wfopen_s(&file, path.c_str(), L"rb") != 0) file = nullptr;
#else
		file = std::fopen(path.c_str(), "rb");
#endif
		return std::unique_ptr<FILE, FileCloser>(file);
	}
}

ChdAsCue readChdAsCue(const std::filesystem::path& path)
{
	const std::string name = utf8Of(path);
	auto file = openRead(path);
	if(!file) throw DiscError("can't open the CHD " + name);

	// chd_open_file doesn't own the FILE: the CHD is closed first, the FILE after it (declared before).
	chd_file* opened = nullptr;
	const chd_error openError = chd_open_file(file.get(), CHD_OPEN_READ, nullptr, &opened);
	if(openError != CHDERR_NONE) throw DiscError(name + " is not a CHD libchdr can read: " + chd_error_string(openError));
	std::unique_ptr<chd_file, ChdCloser> chd(opened);

	const chd_header* header = chd_get_header(chd.get());
	if(header->hunkbytes == 0 || header->hunkbytes % CD_FRAME_SIZE != 0)
	{
		std::ostringstream message;
		message << name << " is not a CD CHD: its hunk of " << header->hunkbytes << " bytes is not whole "
			<< CD_FRAME_SIZE << "-byte frames";
		throw DiscError(message.str());
	}
	const uint32_t framesPerHunk = header->hunkbytes / CD_FRAME_SIZE;
	const uint64_t framesStored = static_cast<uint64_t>(header->totalhunks) * framesPerHunk;

	char text[METADATA_TEXT_SIZE];
	uint32_t textLength = 0;
	if(chd_get_metadata(chd.get(), GDROM_TRACK_METADATA_TAG, 0, text, sizeof(text) - 1, &textLength, nullptr, nullptr)
		== CHDERR_NONE)
		throw DiscError(name + " is a GD-ROM CHD, not a Saturn CD");

	// The tracks: CHT2 (with the gaps), or the older CHTR without them.
	std::vector<ChdTrack> tracks;
	for(uint32_t index = 0; index < CD_MAX_TRACKS; index++)
	{
		bool withGaps = true;
		std::memset(text, 0, sizeof(text));
		if(chd_get_metadata(chd.get(), CDROM_TRACK_METADATA2_TAG, index, text, sizeof(text) - 1, &textLength, nullptr,
			nullptr) != CHDERR_NONE)
		{
			withGaps = false;
			std::memset(text, 0, sizeof(text));
			if(chd_get_metadata(chd.get(), CDROM_TRACK_METADATA_TAG, index, text, sizeof(text) - 1, &textLength, nullptr,
				nullptr) != CHDERR_NONE)
				break;
		}
		ChdTrack track;
		if(!parseTrackMetadata(text, withGaps, track)) throw DiscError(name + ": track metadata it can't read: " + text);
		// chdman writes the tracks 1, 2, 3... in order: the bins and the cue are built in that order.
		if(track.number != index + 1)
			throw DiscError(name + ": track metadata out of order: " + text);
		tracks.push_back(track);
	}
	if(tracks.empty()) throw DiscError(name + " has no CD track metadata");

	ChdAsCue result;
	std::ostringstream cue;
	std::vector<uint8_t> hunk(header->hunkbytes);
	int64_t hunkHeld = -1;
	uint64_t chdFrame = 0;   // the CHD frame of the track's first stored frame
	uint64_t discFrames = 0; // the frames the cue's disc spans so far, unstored pregaps included
	for(const ChdTrack& track : tracks)
	{
		const TrackType* type = trackType(track.type);
		if(!type) throw DiscError(name + ": track " + std::to_string(track.number) + " has a type the cue can't say: " + track.type);
		const bool pregapStored = track.pregap > 0 && !track.pgtype.empty() && track.pgtype[0] == PREGAP_IN_DATA;
		if(pregapStored)
		{
			if(track.pregap > track.frames)
				throw DiscError(name + ": track " + std::to_string(track.number) + "'s pregap is longer than its frames");
			//? a pregap stored in another sector size than its track's (PGTYPE "VMODE1" before a MODE1_RAW track):
			//? chdman writes the track's own type for a cue's INDEX 00, and a cue can't say two sizes in one FILE.
			const TrackType* pregapType = trackType(track.pgtype.substr(1));
			if(!pregapType || pregapType->dataSize != type->dataSize)
				throw DiscError(name + ": track " + std::to_string(track.number) + "'s pregap is stored as " + track.pgtype
					+ ", which its bin can't hold beside " + track.type);
		}
		discFrames += static_cast<uint64_t>(track.frames) + (pregapStored ? 0 : track.pregap) + track.postgap;
		if(discFrames > MAX_DISC_FRAMES)
			throw DiscError(name + ": its tracks run past 99:59:74, the last address of a CD");
		if(chdFrame + track.frames > framesStored)
			throw DiscError(name + " is cut short: track " + std::to_string(track.number) + " needs frames past its "
				+ std::to_string(header->totalhunks) + " hunks");

		// The track's bin: the sector data of every stored frame, in order. Every hunk is read whole through libchdr,
		// which checks its CRC: a damaged one is an error here, never a sector of zeros the CD block would read.
		std::vector<uint8_t> bytes(static_cast<size_t>(track.frames) * type->dataSize);
		const bool audio = track.type == "AUDIO";
		for(uint32_t frame = 0; frame < track.frames; frame++)
		{
			const uint64_t at = chdFrame + frame;
			const uint32_t hunkNumber = static_cast<uint32_t>(at / framesPerHunk);
			if(hunkNumber != hunkHeld)
			{
				const chd_error readError = chd_read(chd.get(), hunkNumber, hunk.data());
				if(readError != CHDERR_NONE)
				{
					std::ostringstream message;
					message << "the CHD's hunk " << hunkNumber << " (track " << track.number << ") is damaged: "
						<< chd_error_string(readError) << "; no sector of it is made up (" << name << ")";
					throw DiscError(message.str());
				}
				hunkHeld = hunkNumber;
			}
			uint8_t* sector = bytes.data() + static_cast<size_t>(frame) * type->dataSize;
			std::memcpy(sector, hunk.data() + static_cast<size_t>(at % framesPerHunk) * CD_FRAME_SIZE, type->dataSize);
			if(audio)
				for(uint32_t b = 0; b + 1 < type->dataSize; b += AUDIO_SAMPLE_BYTES) std::swap(sector[b], sector[b + 1]);
		}
		// chdman pads every track to a whole number of CD_TRACK_PADDING frames (measured: chd_fixture's 17, 225 and
		// 50 frames take 300 units).
		chdFrame += track.frames + (CD_TRACK_PADDING - track.frames % CD_TRACK_PADDING) % CD_TRACK_PADDING;

		// One FILE per track, as the Redump sets most CHDs are made from split their discs. A single-FILE .cue holds
		// the same sectors, but CdReader stretches each of its tracks over the next one's pregap, where a split one
		// leaves the pregap in no track: the CHD doesn't say which the .cue was, and the split one is chosen.
		const std::string bin = "track" + twoDigits(track.number) + ".bin";
		result.bins[bin] = std::make_shared<const std::vector<uint8_t>>(std::move(bytes));
		cue << "FILE \"" << bin << "\" BINARY\n";
		cue << "  TRACK " << twoDigits(track.number) << " " << type->cueMode << "\n";
		if(pregapStored)
		{
			cue << "    INDEX 00 00:00:00\n";
			cue << "    INDEX 01 " << msf(track.pregap) << "\n";
		}
		else
		{
			if(track.pregap > 0) cue << "    PREGAP " << msf(track.pregap) << "\n";
			cue << "    INDEX 01 00:00:00\n";
		}
		if(track.postgap > 0) cue << "    POSTGAP " << msf(track.postgap) << "\n";
	}
	result.textCue = cue.str();
	return result;
}

}
}
