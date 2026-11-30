/**
 *    Name:         library.cpp
 *    Description:  saturn's game library (#263) on discs made here, whose answers are known because this file wrote
 *                  them: a cue of raw 2352-byte sectors with an audio track, a 2048-byte .iso, a program .bin and a
 *                  lone IP.BIN that are not discs (no ISO 9660 volume after the header), the user's pictures beside a
 *                  disc and in a covers folder. A second Library on the same data folder must open no disc file, and
 *                  a changed disc is read again. The IP.BIN layout is Sega's (ST-040-R4 is not among the manuals the
 *                  repo allows: the offsets are CdReader::parseHeader's, the reader the run uses).
 *    Version:      0.1.1
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */
#include "app/library.h"
#include "test_discs.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using saturn::app::Disc;
using saturn::app::DiscState;
using saturn::app::Library;
using saturn::app::PictureSource;

namespace
{
	using namespace testdiscs;
	const size_t AUDIO_BYTES = SECTOR_RAW * 10;   // an audio track of ten sectors

	int failures = 0;

	void check(bool ok, const char* what)
	{
		if(!ok) { std::printf("FAIL %s\n", what); failures++; }
	}

	std::vector<Disc> scanned(Library& library)
	{
		library.scan();
		while(library.scanning()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
		return library.discs();
	}

	const Disc* find(const std::vector<Disc>& discs, const std::string& title)
	{
		for(const Disc& d : discs) if(d.title == title) return &d;
		return nullptr;
	}
}

int main(int argc, char** argv)
{
	const fs::path work = fs::absolute(argc > 1 ? fs::path(argv[1]) : fs::path("library-test"));
	std::error_code ec;
	fs::remove_all(work, ec);
	const fs::path games = work / "games";
	const fs::path data = work / "data";
	fs::create_directories(data);

	// A cue of two FILEs: track 1 raw data, track 2 audio.
	write(games / "Alpha" / "Alpha (Track 01).bin", image(header("T-1234G", "ALPHA STORY"), SECTOR_RAW, true));
	write(games / "Alpha" / "Alpha (Track 02).bin", std::vector<uint8_t>(AUDIO_BYTES, 0));
	writeText(games / "Alpha" / "Alpha.cue",
		"FILE \"Alpha (Track 01).bin\" BINARY\r\n  TRACK 01 MODE1/2352\r\n    INDEX 01 00:00:00\r\n"
		"FILE \"Alpha (Track 02).bin\" BINARY\r\n  TRACK 02 AUDIO\r\n    INDEX 00 00:00:00\r\n    INDEX 01 00:02:00\r\n");
	write(games / "Alpha" / "Alpha.png", std::vector<uint8_t>(8, 0));
	// A 2048-byte image, its picture in the covers folder; a Janus test disc beside it.
	write(games / "beta.iso", image(header("MK-81000", "BETA RACING"), SECTOR_USER, true));
	write(games / "covers" / "beta.jpg", std::vector<uint8_t>(8, 0));
	write(games / "sdk" / "hello.iso", image(header("JANUS", "HELLO"), SECTOR_USER, true));
	// Not discs: a program, and an IP.BIN with no volume after it.
	write(games / "sdk" / "hello.bin", std::vector<uint8_t>(4096, 0x5A));
	write(games / "sdk" / "hello.cd" / "IP.BIN", header("JANUS", "HELLO"));

	const std::string dataDir = data.string() + "/";
	{
		Library library(dataDir);
		library.folders = { games.string() };
		library.downloads = true;
		library.bios = "bios.bin";
		check(library.saveSettings(), "settings saved");
		const std::vector<Disc> discs = scanned(library);
		check(discs.size() == 3, "three discs found");
		if(discs.size() != 3)
			for(const Disc& d : discs) std::printf("  found \"%s\" at %s\n", d.title.c_str(), d.path.c_str());
		std::printf("  first scan: %d disc files opened\n", library.discFilesOpened());
		const Disc* alpha = find(discs, "ALPHA STORY");
		const Disc* beta = find(discs, "BETA RACING");
		const Disc* hello = find(discs, "HELLO");
		check(alpha && beta && hello, "every title from its IP.BIN");
		if(alpha && beta && hello)
		{
			check(discs[0].title == "ALPHA STORY" && discs[2].title == "HELLO", "sorted by title");
			check(alpha->product == "T-1234G" && alpha->version == "V1.001" && alpha->region == "JUE" && alpha->peripherals == "JA"
				&& alpha->device == "CD-1/1", "the IP.BIN's fields, trimmed");
			check(fs::path(alpha->path).filename() == "Alpha.cue", "a cue is the disc's path");
			check(fs::path(alpha->trackFile).filename() == "Alpha (Track 01).bin", "the cue's track 1 file");
			check(alpha->files.size() == 2, "both FILEs of the cue");
			check(alpha->key() == "T-1234G|V1.001|CD-1/1|ALPHA STORY", "the key");
			check(alpha->pictureSource() == PictureSource::USER && fs::path(alpha->picture()).filename() == "Alpha.png", "a picture beside the disc");
			check(beta->pictureSource() == PictureSource::USER && fs::path(beta->picture()).filename() == "beta.jpg", "a picture in a covers folder");
			check(hello->pictureSource() == PictureSource::NONE && hello->testDisc() && !alpha->testDisc(), "no picture; the test disc");
			check(fs::path(hello->framePicture).parent_path().filename() == "frames", "the frame's place");
		}
		// Alpha: the cue and track 1; beta, hello.iso, hello.bin and IP.BIN: one each.
		check(library.discFilesOpened() == 6, "the first scan opens each candidate once");
		check(library.discsFromCache() == 0, "nothing cached yet");
		if(hello)
		{
			library.setFavourite(hello->key(), true);
			library.addPlayed(hello->key(), 90, 1764400000);
			library.addPlayed(hello->key(), 30, 1764400100);
			write(hello->framePicture, std::vector<uint8_t>(8, 0));
			library.frameWritten(hello->key());
			const std::vector<Disc> again = library.discs();
			const Disc* h = find(again, "HELLO");
			check(h && h->pictureSource() == PictureSource::FRAME && h->picture() == hello->framePicture, "the frame once written");
		}
	}
	{
		Library library(dataDir);
		library.loadSettings();
		check(library.folders.size() == 1 && library.folders[0] == games.string() && library.downloads && library.bios == "bios.bin", "settings read back");
		const std::vector<Disc> discs = scanned(library);
		check(discs.size() == 3, "the second start finds the three");
		check(library.discFilesOpened() == 0, "the second start opens no disc file");
		check(library.discsFromCache() == 3, "the three from the cache");
		const Disc* hello = find(discs, "HELLO");
		check(hello && hello->frameExists && hello->pictureSource() == PictureSource::FRAME, "the frame found on a new start");
		if(hello)
		{
			const DiscState st = library.state(hello->key());
			check(st.favourite && st.playedSeconds == 120 && st.lastPlayed == 1764400100, "the state read back");
		}
		const Disc* alpha = find(discs, "ALPHA STORY");
		check(alpha && alpha->files.size() == 2 && fs::path(alpha->trackFile).filename() == "Alpha (Track 01).bin", "the cue's files from the cache");
	}
	{
		// beta changes (another size): read again; the rest from the cache. A disc taken away is gone.
		std::vector<uint8_t> more = image(header("MK-81000", "BETA RACING 2"), SECTOR_USER, true);
		more.resize(more.size() + SECTOR_USER, 0);
		write(games / "beta.iso", more);
		fs::remove(games / "sdk" / "hello.iso");
		Library library(dataDir);
		library.loadSettings();
		const std::vector<Disc> discs = scanned(library);
		check(discs.size() == 2 && find(discs, "BETA RACING 2") && !find(discs, "HELLO"), "a changed disc read again, a removed one gone");
		check(library.discFilesOpened() == 1, "only the changed disc opened");
	}
	{
		// A cue whose FILE leaves its folder ("..", a root) is not followed, though the file is there: a scanned
		// library must not reach outside it (a UNC path would send the user's credentials to its host).
		write(work / "outside.bin", image(header("T-6666G", "OUTSIDE"), SECTOR_RAW, true));
		writeText(work / "games2" / "evil" / "evil.cue", "FILE \"../../outside.bin\" BINARY\r\n  TRACK 01 MODE1/2352\r\n    INDEX 01 00:00:00\r\n");
		writeText(work / "games2" / "rooted" / "rooted.cue", "FILE \"" + (work / "outside.bin").string() + "\" BINARY\r\n  TRACK 01 MODE1/2352\r\n    INDEX 01 00:00:00\r\n");
		Library library((work / "data2").string() + "/");
		library.folders = { (work / "games2").string() };
		const std::vector<Disc> discs = scanned(library);
		check(discs.empty(), "a cue's FILE outside its folder is not followed");
	}
	fs::remove_all(work, ec);
	if(failures) { std::printf("%d failed\n", failures); return 1; }
	std::printf("library: all passed\n");
	return 0;
}
