/**
 *    Name:         covers.h
 *    Description:  Covers for chevoz's gallery downloaded on request only (#263): off by default, behind the "find
 *                  covers" button. A disc is matched by its track 1's CRC-32 in the Redump DAT libretro-database
 *                  keeps, and its box art comes from libretro-thumbnails by that Redump name. The request carries
 *                  only the game's name. The emulator ships no box art: the user fetches it.
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "app/library.h"

#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace saturn
{
namespace app
{
	// libretro-database's Redump DAT of the Saturn (clrmamepro format) and libretro-thumbnails' box art, by Redump
	// name (https://github.com/libretro/libretro-thumbnails: a name's & * / : ` < > ? \ | become _). The art comes
	// from the Saturn set's repository: measured 29-11-2026, thumbnails.libretro.com answered 404 for
	// "Sega - Saturn/Named_Boxarts/" and for Sonic 3D Blast (USA).png, the repository 200 with the PNG.
	constexpr const char* COVERS_DAT_URL = "https://raw.githubusercontent.com/libretro/libretro-database/master/metadat/redump/Sega%20-%20Saturn.dat";
	constexpr const char* COVERS_ART_URL = "https://raw.githubusercontent.com/libretro-thumbnails/Sega_-_Saturn/master/Named_Boxarts/";

	class Covers
	{
	public:
		// `datUrl` and `artUrl` are the two above; a test gives file:// ones.
		Covers(Library& library, std::string datUrl = COVERS_DAT_URL, std::string artUrl = COVERS_ART_URL);
		~Covers();   // waits for a search that runs

		// Starts a search on a thread of its own for every disc of `discs` that has no picture of the user's and no
		// downloaded cover; nothing when one runs or when the library's downloads setting is off. Nothing touches
		// the network outside a search.
		void find(const std::vector<Disc>& discs);
		bool running() const { return busy.load(); }
		// One line for the settings: what the search is doing or what it did.
		std::string status() const;
		int found() const { return fetched.load(); }

		// Redump's name for a CRC-32 and size of track 1 from a DAT's text: the game whose first rom has that size
		// and crc. Empty when none. (Public for the test.)
		static std::string nameInDat(const std::string& dat, uint64_t size, uint32_t crc);
		// The thumbnail's file name for a Redump name: & * / : ` < > ? \ | as _, then ".png", percent-encoded for
		// a URL (every byte but A-Z a-z 0-9 - _ . ~ as %XX).
		static std::string artFile(const std::string& name);

	private:
		void run(std::vector<Disc> discs);
		void search(const std::vector<Disc>& discs, const std::string& datText);
		void say(const std::string& line);
		// Fetches `url` to `path` with curl (SDL_CreateProcess): -f -s -S -L, to path + ".part" then renamed.
		bool fetch(const std::string& url, const std::string& path);

		Library& library;
		const std::string datUrl, artUrl;
		std::thread worker;
		std::atomic<bool> busy{false};
		std::atomic<bool> quit{false};
		std::atomic<int> fetched{0};
		mutable std::mutex lock;   // guards line
		std::string line;
	};
}
}
