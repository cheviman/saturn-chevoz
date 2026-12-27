/**
 *    Name:         covers.cpp
 *    Description:  The gallery's covers downloaded on request (#90): the search for a disc's Redump name in the
 *                  DAT and the fetch of its box art, off by default, behind the "find covers" button.
 *    Version:      0.1.1
 *    Created:      29-11-2026
 *    Modified:     27-12-2026 (0.1.1: paths taken as UTF-8, #356), 29-11-2026
 *    Author:       Sebastian Toyos
 */
#include "app/covers.h"
#include "machine/host_text.h"
#include "machine/png.h"

#include <SDL3/SDL.h>

#include <cctype>
#include <cstdint>
#include <stdexcept>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace saturn
{
namespace app
{
	// The DAT's file name in the data folder, the chunk size for the CRC-32 (1 MiB: a disc image's track is read
	// in blocks of this size), and the curl arguments (no progress, follow redirects, fail on HTTP errors).
	constexpr const char* DAT_FILE_NAME = "redump-saturn.dat";
	constexpr size_t CRC_CHUNK_SIZE = 1u << 20;
	constexpr const char* CURL_ARGS[] = {"curl", "-f", "-s", "-S", "-L", "-o"};

	Covers::Covers(Library& library, std::string datUrl, std::string artUrl)
		: library(library), datUrl(std::move(datUrl)), artUrl(std::move(artUrl))
	{
	}

	Covers::~Covers()
	{
		quit = true;
		if(worker.joinable()) worker.join();
	}

	void Covers::find(const std::vector<Disc>& discs)
	{
		if(busy.load() || !library.downloads) return;
		if(worker.joinable()) worker.join();
		quit = false;
		busy = true;
		fetched = 0;
		worker = std::thread(&Covers::run, this, discs);
	}

	std::string Covers::status() const
	{
		std::lock_guard<std::mutex> g(lock);
		return line;
	}

	void Covers::say(const std::string& text)
	{
		std::lock_guard<std::mutex> g(lock);
		line = text;
	}

	bool Covers::fetch(const std::string& url, const std::string& path)
	{
		const std::string part = path + ".part";
		const char* args[] = {CURL_ARGS[0], CURL_ARGS[1], CURL_ARGS[2], CURL_ARGS[3], CURL_ARGS[4], CURL_ARGS[5], part.c_str(), url.c_str(), nullptr};
		SDL_Process* p = SDL_CreateProcess(args, false);
		if(!p)
		{
			say("Covers need curl on the PATH.");
			return false;
		}
		int code = -1;
		SDL_WaitProcess(p, true, &code);
		SDL_DestroyProcess(p);
		if(code != 0)
		{
			std::error_code ec;
			fs::remove(pathFromUtf8(part), ec);
			return false;
		}
		std::error_code ec;
		const fs::path file = pathFromUtf8(path);
		if(fs::exists(file)) fs::remove(file, ec);
		fs::rename(pathFromUtf8(part), file, ec);
		return !ec;
	}

	std::string Covers::nameInDat(const std::string& dat, uint64_t size, uint32_t crc)
	{
		std::string name;
		bool inGame = false;
		bool firstRom = true;
		for(const char* line = dat.c_str(); *line; )
		{
			const char* end = line;
			while(*end && *end != '\n') end++;
			const std::string trimmed = [line, end] {
				const char* b = line;
				while(b < end && std::isspace(static_cast<unsigned char>(*b))) b++;
				const char* e = end;
				while(e > b && std::isspace(static_cast<unsigned char>(*(e - 1)))) e--;
				return std::string(b, e - b);
			}();
			line = *end ? end + 1 : end;
			if(trimmed == "game (")
			{
				inGame = true;
				firstRom = true;
				name.clear();
				continue;
			}
			if(!inGame) continue;
			if(trimmed.rfind("name \"", 0) == 0)
			{
				const auto q = trimmed.find('"', 6);
				if(q != std::string::npos) name = trimmed.substr(6, q - 6);
				continue;
			}
			if(firstRom && trimmed.rfind("rom (", 0) == 0)
			{
				firstRom = false;
				uint64_t romSize = 0;
				uint32_t romCrc = 0;
				const auto sizePos = trimmed.find(" size ");
				if(sizePos != std::string::npos) romSize = std::stoull(trimmed.substr(sizePos + 6));
				const auto crcPos = trimmed.find(" crc ");
				if(crcPos != std::string::npos) romCrc = static_cast<uint32_t>(std::stoul(trimmed.substr(crcPos + 5, 8), nullptr, 16));
				if(romSize == size && romCrc == crc) return name;
			}
		}
		return "";
	}

	std::string Covers::artFile(const std::string& name)
	{
		std::string s = name;
		for(char& c : s)
			if(c == '&' || c == '*' || c == '/' || c == ':' || c == '`' || c == '<' || c == '>' || c == '?' || c == '\\' || c == '|')
				c = '_';
		s += ".png";
		std::string out;
		out.reserve(s.size());
		static const char hex[] = "0123456789ABCDEF";
		for(unsigned char c : s)
		{
			if((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~')
				out += static_cast<char>(c);
			else
			{
				out += '%';
				out += hex[c >> 4];
				out += hex[c & 0xF];
			}
		}
		return out;
	}

	void Covers::run(std::vector<Disc> discs)
	{
		struct Guard { Covers* c; ~Guard() { c->busy = false; } } guard{this};

		const std::string dat = library.dataDir + DAT_FILE_NAME;
		if(!fs::exists(pathFromUtf8(dat)))
		{
			say("Fetching the Redump DAT...");
			if(!fetch(datUrl, dat))
			{
				say("The Redump DAT could not be fetched.");
				return;
			}
		}
		std::ifstream f(pathFromUtf8(dat), std::ios::binary);
		std::string datText((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
		try { search(discs, datText); }
		catch(const std::exception&) { say("The Redump DAT could not be read: delete redump-saturn.dat to fetch it again."); return; }
		if(!quit.load()) say(std::to_string(fetched.load()) + " covers found.");
	}

	// The search proper: a DAT whose numbers don't parse throws (std::stoull), and run() says so.
	void Covers::search(const std::vector<Disc>& discs, const std::string& datText)
	{

		for(const Disc& disc : discs)
		{
			if(quit.load()) break;
			if(!disc.userPicture.empty() || disc.coverExists) continue;
			std::error_code ec;
			const uint64_t size = fs::file_size(pathFromUtf8(disc.trackFile), ec);
			if(ec) continue;

			// A cheap check: does the DAT have any first rom of this size?
			bool hasSize = false;
			bool inGame = false;
			bool firstRom = true;
			for(const char* cursor = datText.c_str(); *cursor && !hasSize; )
			{
				const char* end = cursor;
				while(*end && *end != '\n') end++;
				const std::string trimmed = [cursor, end] {
					const char* b = cursor;
					while(b < end && std::isspace(static_cast<unsigned char>(*b))) b++;
					const char* e = end;
					while(e > b && std::isspace(static_cast<unsigned char>(*(e - 1)))) e--;
					return std::string(b, e - b);
				}();
				cursor = *end ? end + 1 : end;
				if(trimmed == "game (")
				{
					inGame = true;
					firstRom = true;
					continue;
				}
				if(!inGame) continue;
				if(firstRom && trimmed.rfind("rom (", 0) == 0)
				{
					firstRom = false;
					const auto sizePos = trimmed.find(" size ");
					if(sizePos != std::string::npos)
					{
						const uint64_t romSize = std::stoull(trimmed.substr(sizePos + 6));
						if(romSize == size) hasSize = true;
					}
				}
			}
			if(!hasSize) continue;

			say("Reading " + disc.title + "...");
			std::ifstream in(pathFromUtf8(disc.trackFile), std::ios::binary);
			uint32_t crc = 0xFFFFFFFFu;
			std::vector<uint8_t> buf(CRC_CHUNK_SIZE);
			while(in && !quit.load())
			{
				in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
				const std::streamsize n = in.gcount();
				if(n <= 0) break;
				crc = saturn::machine::pngCrc(buf.data(), static_cast<size_t>(n), crc);
			}
			crc ^= 0xFFFFFFFFu;
			const std::string name = nameInDat(datText, size, crc);
			if(name.empty()) continue;

			say("Fetching " + name + "...");
			if(fetch(artUrl + artFile(name), disc.coverPicture))
			{
				fetched++;
				library.coverWritten(disc.key());
			}
		}
	}
}
}
