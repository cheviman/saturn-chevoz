/**
 *    Name:         library.h
 *    Description:  saturn's game library (#263): the folders the user picked, scanned in the background for discs
 *                  identified by their IP.BIN, cached so a second start opens no disc, and what the user did with
 *                  each game (favourite, time played, last played).
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace saturn
{
namespace app
{
	// Where a game's picture comes from, in the order the gallery takes them (#263): the user's always wins, then a
	// frame of the game itself, then one downloaded on request.
	enum class PictureSource { NONE, USER, FRAME, DOWNLOADED };

	// One disc of the library: the file the user has and its IP.BIN's fields as CdReader::HeaderGame has them,
	// trailing spaces trimmed.
	struct Disc
	{
		std::string path;           // the .cue, .chd, .iso, .bin or .img
		std::string trackFile;      // the file holding track 1 (machine::DiscPeek::trackFile)
		std::vector<std::string> files;   // every FILE of a cue; empty for an image
		uint64_t size = 0;          // path's size and modification time as the folder's listing gives them
		int64_t mtime = 0;
		uint64_t trackSize = 0;     // trackFile's, the same way (equal to size/mtime for an image)
		int64_t trackMtime = 0;
		std::string title, product, version, date, device, region, peripherals, maker;
		std::string userPicture;    // an image beside the disc or in a covers folder, named as the disc; empty if none
		// The game's own frame (<data>/frames/<key>.png) and the downloaded cover (<data>/covers/<key>.png): the
		// paths, set whether the file exists or not; frameExists/coverExists say whether it does.
		std::string framePicture, coverPicture;
		bool frameExists = false, coverExists = false;

		// The disc's identity for favourites, time played and pictures: product, version, device and title of its
		// IP.BIN, so the same game keeps them when its file moves or is renamed. The title is in it because Janus's
		// discs all carry product JANUS, version and device alike (measured: the ten test discs had one key).
		std::string key() const;
		// The key as a file name: every character but A-Z a-z 0-9 . - becomes _.
		std::string fileKey() const;
		PictureSource pictureSource() const;
		// The picture to show for pictureSource(), empty for NONE.
		std::string picture() const;
		// Janus's discs: the SDK's default product ID (sdk/cmake/saturn.cmake, IP_PRODUCT_ID, #167), no game's.
		bool testDisc() const { return product == "JANUS"; }
	};

	// What the user did with a game, by Disc::key().
	struct DiscState
	{
		bool favourite = false;
		int64_t playedSeconds = 0;
		int64_t lastPlayed = 0;      // seconds since 1970-01-01 UTC; 0 = never
	};

	class Library
	{
	public:
		// `dataDir` ends with a separator: where library.ini (the settings), library-cache.tsv (what each disc's
		// IP.BIN said), library-state.tsv (DiscState) and the frames/ and covers/ folders go.
		explicit Library(const std::string& dataDir);
		~Library();   // stops a running scan

		// The settings, in library.ini: one "folder=<path>" line per library folder, "downloads=0|1",
		// "bios=<path>". //? #264: they move to the player's settings file when it exists.
		std::vector<std::string> folders;
		bool downloads = false;      // covers fetched on request only; off by default (#263)
		std::string bios;
		void loadSettings();
		bool saveSettings() const;

		// Scans the folders on a thread of its own, stopping a scan that runs; discs() fills in as discs are found.
		void scan();
		bool scanning() const { return busy.load(); }
		// The discs found by the last scan (the one running included), sorted by title, then path.
		std::vector<Disc> discs() const;

		DiscState state(const std::string& key) const;
		void setFavourite(const std::string& key, bool on);
		// Adds `seconds` of play to the game and sets its last played to `now`.
		void addPlayed(const std::string& key, int64_t seconds, int64_t now);
		// A frame of the game was written to its framePicture: the disc shows it from now on.
		void frameWritten(const std::string& key);
		// A cover was downloaded to its coverPicture.
		void coverWritten(const std::string& key);

		// Files of discs (cues and track files) the scans of this process opened, and discs taken from the cache:
		// a second start of an unchanged library opens none (#263's check).
		int discFilesOpened() const { return opened.load(); }
		int discsFromCache() const { return cached.load(); }

		const std::string dataDir;

	private:
		void run(std::vector<std::string> roots);
		void loadState();
		bool saveState() const;

		std::thread worker;
		std::atomic<bool> busy{false};
		std::atomic<bool> quit{false};
		std::atomic<int> opened{0};
		std::atomic<int> cached{0};
		mutable std::mutex lock;                 // guards found and states
		std::vector<Disc> found;
		std::map<std::string, DiscState> states;
	};
}
}
