/**
 *    Name:         library.cpp
 *    Description:  chevoz's game library (#90) on discs made here, whose answers are known because this file wrote
 *                  them: a cue of raw 2352-byte sectors with an audio track, a 2048-byte .iso, a program .bin and a
 *                  lone IP.BIN that are not discs (no ISO 9660 volume after the header), the user's pictures beside a
 *                  disc and in a covers folder. A second Library on the same data folder must open no disc file, and
 *                  a changed disc is read again. Every disc it lists is the one a run mounts. The IP.BIN layout is
 *                  Sega's (ST-040-R4 is not among the manuals the repo allows: the offsets are
 *                  CdReader::parseHeader's, the reader the run uses).
 *    Version:      0.3.2
 *    Created:      29-11-2026
 *    Modified:     28-12-2026 (0.3.2: a spoilt cache line, #374), 27-12-2026 (0.3.1: cover.png, #368), 16-12-2026 (0.3.0: folders linked into the library, a link to an ancestor and a folder reached by two links, #282)
 *    Author:       Sebastian Toyos
 */
#include "app/library.h"
#include "machine/machine.h"
#include "test_discs.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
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
	// A 2048-byte image, its picture in the covers folder; a Janus test disc beside it. Its title is in mixed case,
	// as "Sonic 3D Blast" is on its disc: by its letters it comes before ALPHA STORY, by its bytes after it (a capital
	// sorts before every small letter), and the gallery showed Sonic after STREET FIGHTER that way (30-11-2026).
	write(games / "beta.iso", image(header("MK-81000", "Air Racing"), SECTOR_USER, true));
	write(games / "covers" / "beta.jpg", std::vector<uint8_t>(8, 0));
	write(games / "sdk" / "hello.iso", image(header("JANUS", "HELLO"), SECTOR_USER, true));
	// Not discs: a program, and an IP.BIN with no volume after it.
	write(games / "sdk" / "hello.bin", std::vector<uint8_t>(4096, 0x5A));
	write(games / "sdk" / "hello.cd" / "IP.BIN", header("JANUS", "HELLO"));

	const std::string dataDir = data.string() + "/";
	{
		Library library(dataDir);
		library.folders = { games.string() };
		const std::vector<Disc> discs = scanned(library);
		check(discs.size() == 3, "three discs found");
		if(discs.size() != 3)
			for(const Disc& d : discs) std::printf("  found \"%s\" at %s\n", d.title.c_str(), d.path.c_str());
		std::printf("  first scan: %d disc files opened\n", library.discFilesOpened());
		const Disc* alpha = find(discs, "ALPHA STORY");
		const Disc* beta = find(discs, "Air Racing");
		const Disc* hello = find(discs, "HELLO");
		check(alpha && beta && hello, "every title from its IP.BIN");
		if(alpha && beta && hello)
		{
			check(discs[0].title == "Air Racing" && discs[1].title == "ALPHA STORY" && discs[2].title == "HELLO",
				"sorted by title, letter by letter whatever the case");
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
		library.folders = { games.string() };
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
		// A cache line whose size is no number, as another version or a write cut short leaves it (#374): its disc is
		// read again and the rest come from the cache. It ended the program, on the scan's thread.
		const fs::path cacheFile = fs::path(dataDir) / "library-cache.tsv";
		std::ifstream in(cacheFile, std::ios::binary);
		std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		in.close();
		const size_t beta = text.find("beta.iso\t");   // beta's own line: one file to open
		const size_t line = beta == std::string::npos ? 0 : text.rfind('\n', beta) + 1;
		const size_t size = text.find('\t', line) + 1;
		check(line > 0 && size > line, "the cache has a disc's line");
		text.replace(size, text.find('\t', size) - size, "cut");
		writeText(cacheFile, text);
		Library library(dataDir);
		library.folders = { games.string() };
		const std::vector<Disc> discs = scanned(library);
		check(discs.size() == 3, "a spoilt cache line: the same discs");
		check(library.discFilesOpened() == 1, "a spoilt cache line: its disc read again, only it");
	}
	{
		// beta changes (another size): read again; the rest from the cache. A disc taken away is gone.
		std::vector<uint8_t> more = image(header("MK-81000", "Air Racing 2"), SECTOR_USER, true);
		more.resize(more.size() + SECTOR_USER, 0);
		write(games / "beta.iso", more);
		fs::remove(games / "sdk" / "hello.iso");
		Library library(dataDir);
		library.folders = { games.string() };
		const std::vector<Disc> discs = scanned(library);
		check(discs.size() == 2 && find(discs, "Air Racing 2") && !find(discs, "HELLO"), "a changed disc read again, a removed one gone");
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
	{
		// What the gallery lists is what a run mounts (#90): several loose images in one folder beside a cue's tracks.
		// The loader took the folder's first cue or image whatever image it was given, so a game started another one.
		const fs::path mixed = work / "games3";
		write(mixed / "Alpha (Track 01).bin", image(header("T-0001G", "ALPHA"), SECTOR_RAW, true));
		write(mixed / "Alpha (Track 02).bin", std::vector<uint8_t>(AUDIO_BYTES, 0));
		writeText(mixed / "Alpha.cue",
			"FILE \"Alpha (Track 01).bin\" BINARY\r\n  TRACK 01 MODE1/2352\r\n    INDEX 01 00:00:00\r\n"
			"FILE \"Alpha (Track 02).bin\" BINARY\r\n  TRACK 02 AUDIO\r\n    INDEX 00 00:00:00\r\n    INDEX 01 00:02:00\r\n");
		write(mixed / "beta.iso", image(header("T-0002G", "BETA"), SECTOR_USER, true));
		write(mixed / "gamma.iso", image(header("T-0003G", "GAMMA"), SECTOR_USER, true));
		write(mixed / "delta.img", image(header("T-0004G", "DELTA"), SECTOR_USER, true));
		Library library((work / "data3").string() + "/");
		library.folders = { mixed.string() };
		const std::vector<Disc> discs = scanned(library);
		check(discs.size() == 4, "the cue's disc and the three loose images are listed");
		saturn::machine::build();
		auto mounted = [](const std::string& path) -> std::string
		{
			try { saturn::machine::reader = saturn::machine::loadDiscFromCue(path); }
			catch(const saturn::machine::DiscError& e) { return std::string("error: ") + e.what(); }
			const auto* info = saturn::machine::reader->info();
			return (info ? info->productNumber : std::string("no header")) + ", " +
				std::to_string(saturn::machine::reader->tracks.size()) + " tracks";
		};
		for(const Disc& d : discs)
		{
			const std::string expected = d.product + (d.title == "ALPHA" ? ", 2 tracks" : ", 1 tracks");
			const std::string got = mounted(d.path);
			if(got != expected) std::printf("  %s: expected %s, mounted %s\n", d.title.c_str(), expected.c_str(), got.c_str());
			check(got == expected, "the disc listed is the disc mounted");
		}
		// A track of a cue is that cue's disc, with its audio; a folder is its cue, as before.
		check(mounted((mixed / "Alpha (Track 01).bin").string()) == "T-0001G, 2 tracks", "a cue's track mounts the cue");
		check(mounted((mixed / "Alpha (Track 02).bin").string()) == "T-0001G, 2 tracks", "its audio track too");
		check(mounted(mixed.string()) == "T-0001G, 2 tracks", "the folder mounts its cue");
		check(mounted((mixed / "gone.iso").string()).rfind("error: ", 0) == 0, "an image that isn't there is an error, not another disc");
	}
	{
		// #356: names no code page has: the library's folder, a disc's .bin, and files beside a disc. The scan lists
		// them, and what it lists is what a run mounts.
		const std::string odd = "\xEF\x80\xBE";   // U+F03E
		const fs::path root = work / fs::u8path("games5 \xC3\xA9" + odd);
		write(root / fs::u8path(odd + ".bin"), image(header("T-0007G", "ODD"), SECTOR_RAW, true));
		writeText(root / "odd.cue", "FILE \"" + odd + ".bin\" BINARY\r\n  TRACK 01 MODE1/2352\r\n    INDEX 01 00:00:00\r\n");
		writeText(root / fs::u8path("2" + odd + "&1"), "");
		writeText(root / fs::u8path(odd + ".png"), "");
		Library library((work / "data5").string() + "/");
		library.folders = { root.u8string() };
		const std::vector<Disc> discs = scanned(library);
		check(discs.size() == 1 && discs[0].title == "ODD", "a library with names no code page has");
		if(discs.size() == 1)
		{
			saturn::machine::build();
			try { saturn::machine::reader = saturn::machine::loadDiscFromCue(fs::u8path(discs[0].path)); }
			catch(const saturn::machine::DiscError& e) { std::printf("  %s\n", e.what()); check(false, "and its disc mounts"); }
		}
	}
	{
		// cover.png (#368): the picture of the game its folder holds, all its discs, over the game's last screen; a
		// picture named as the disc comes first; in a folder of several games it is nobody's.
		const fs::path root = work / "games6";
		write(root / "Two" / "disc1.iso", image(header("T-0008G", "TWO DISCS"), SECTOR_USER, true));
		write(root / "Two" / "disc2.iso", image(header("T-0008G", "TWO DISCS B"), SECTOR_USER, true));
		write(root / "Two" / "Cover.PNG", std::vector<uint8_t>(8, 0));
		write(root / "Own" / "own.iso", image(header("T-0009G", "OWN"), SECTOR_USER, true));
		write(root / "Own" / "own.png", std::vector<uint8_t>(8, 0));
		write(root / "Own" / "cover.png", std::vector<uint8_t>(8, 0));
		write(root / "Mixed" / "a.iso", image(header("T-0010G", "MIXED A"), SECTOR_USER, true));
		write(root / "Mixed" / "b.iso", image(header("T-0011G", "MIXED B"), SECTOR_USER, true));
		write(root / "Mixed" / "cover.png", std::vector<uint8_t>(8, 0));
		Library library((work / "data6").string() + "/");
		library.folders = { root.string() };
		std::vector<Disc> discs = scanned(library);
		auto pictureOf = [&](const char* title)
		{
			const Disc* d = find(discs, title);
			return d ? fs::path(d->picture()).filename().string() : std::string("no disc");
		};
		check(discs.size() == 5, "five discs with their covers");
		check(pictureOf("TWO DISCS") == "Cover.PNG" && pictureOf("TWO DISCS B") == "Cover.PNG", "cover.png is on every disc of its folder's game");
		check(pictureOf("OWN") == "own.png", "a picture named as the disc comes before cover.png");
		check(pictureOf("MIXED A").empty() && pictureOf("MIXED B").empty(), "cover.png among several games is nobody's");
		// Added while the program runs: the game had its last screen, and the next scan puts the cover over it.
		write(root / "Late" / "late.iso", image(header("T-0012G", "LATE"), SECTOR_USER, true));
		discs = scanned(library);
		const Disc* late = find(discs, "LATE");
		check(late != nullptr, "a disc added is there after another scan");
		if(late) write(late->framePicture, std::vector<uint8_t>(8, 0));
		discs = scanned(library);
		check(find(discs, "LATE") && find(discs, "LATE")->pictureSource() == PictureSource::FRAME, "the last screen without a cover");
		write(root / "Late" / "cover.png", std::vector<uint8_t>(8, 0));
		discs = scanned(library);
		check(pictureOf("LATE") == "cover.png" && find(discs, "LATE")->pictureSource() == PictureSource::USER, "cover.png over the last screen");
	}
	{
		// Links (#282): the user's games linked into a library folder, as #279's run on macOS did. A folder linked into
		// the root is walked; a link to the root itself (an ancestor) ends there; a second link to the same folder adds
		// nothing. Without the right to make a link (Windows without developer mode), the case says so and isn't run.
		const fs::path store = work / "store" / "game";
		const fs::path lib = work / "lib";
		write(store / "gamma.iso", image(header("T-0005G", "GAMMA"), SECTOR_USER, true));
		write(lib / "delta.iso", image(header("T-0006G", "DELTA"), SECTOR_USER, true));
		std::error_code lec;
		fs::create_directory_symlink(store, lib / "game", lec);
		if(!lec) fs::create_directory_symlink(lib, lib / "loop", lec);
		if(!lec) fs::create_directory_symlink(store, lib / "again", lec);
		if(lec)
			std::printf("  links: not run, no link could be made here (%s)\n", lec.message().c_str());
		else
		{
			Library library((work / "data4").string() + "/");
			library.folders = { lib.string() };
			const std::vector<Disc> discs = scanned(library);
			auto count = [&](const std::string& title)
			{
				int n = 0;
				for(const Disc& d : discs) n += d.title == title;
				return n;
			};
			for(const Disc& d : discs) std::printf("  linked: \"%s\" at %s\n", d.title.c_str(), d.path.c_str());
			check(count("GAMMA") >= 1, "a folder linked into a root is scanned");
			check(count("DELTA") == 1, "a link to an ancestor ends the walk: the root's disc once");
			check(count("GAMMA") <= 1, "a disc reached by two links is listed once");
			check(discs.size() == 2, "the two discs, nothing else");
		}
	}
	fs::remove_all(work, ec);
	if(failures) { std::printf("%d failed\n", failures); return 1; }
	std::printf("library: all passed\n");
	return 0;
}
