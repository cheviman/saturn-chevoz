/**
 *    Name:         covers.cpp
 *    Description:  The gallery's downloaded covers (#263) against a DAT and a box art served by file:// URLs, so no
 *                  network is touched: with downloads off nothing is fetched; on, a disc whose track 1 CRC-32 and
 *                  size are in the DAT gets the art filed under its Redump name, and a disc with the user's picture
 *                  is left alone. The CRC is worked out here with machine::pngCrc, the DAT's crc field being the
 *                  same CRC-32 (ZIP's).
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */
#include "app/covers.h"
#include "app/library.h"
#include "machine/png.h"
#include "test_discs.h"

#include <SDL3/SDL.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using saturn::app::Covers;
using saturn::app::Disc;
using saturn::app::Library;
using saturn::app::PictureSource;

namespace
{
	int failures = 0;

	void check(bool ok, const char* what)
	{
		if(!ok) { std::printf("FAIL %s\n", what); failures++; }
	}

	std::vector<uint8_t> bytesOf(const fs::path& path)
	{
		std::ifstream f(path, std::ios::binary);
		return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
	}

	std::vector<Disc> scanned(Library& library)
	{
		library.scan();
		while(library.scanning()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
		return library.discs();
	}

	void waitFor(Covers& covers)
	{
		while(covers.running()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
	}

	const Disc* find(const std::vector<Disc>& discs, const std::string& title)
	{
		for(const Disc& d : discs) if(d.title == title) return &d;
		return nullptr;
	}

	std::string fileUrl(const fs::path& path)
	{
		std::string p = path.generic_string();
		return p.front() == '/' ? "file://" + p : "file:///" + p;
	}
}

int main(int argc, char** argv)
{
	using namespace testdiscs;
	if(!SDL_Init(0)) { std::printf("FAIL SDL_Init: %s\n", SDL_GetError()); return 1; }
	const fs::path work = fs::absolute(argc > 1 ? fs::path(argv[1]) : fs::path("covers-test"));
	std::error_code ec;
	fs::remove_all(work, ec);
	const fs::path games = work / "games";
	const fs::path remote = work / "remote";
	fs::create_directories(work / "data");

	// The DAT's parsing and the art's file name, on known text.
	const std::string sample =
		"clrmamepro (\n\tname \"Sega - Saturn\"\n)\n\n"
		"game (\n\tname \"Alpha (Japan)\"\n\tserial \"T-1G\"\n"
		"\trom ( name \"Alpha (Japan) (Track 1).bin\" size 1000 crc 0000ABCD md5 0 sha1 0 serial \"T-1G\" )\n"
		"\trom ( name \"Alpha (Japan) (Track 2).bin\" size 2000 crc 12345678 md5 0 sha1 0 )\n)\n"
		"game (\n\tname \"Beta: The Game (USA)\"\n\tserial \"MK-2\"\n"
		"\trom ( name \"Beta (Track 01).bin\" size 1000 crc DEADBEEF md5 0 sha1 0 serial \"MK-2\" )\n)\n";
	check(Covers::nameInDat(sample, 1000, 0x0000ABCD) == "Alpha (Japan)", "a game by its first rom");
	check(Covers::nameInDat(sample, 1000, 0xDEADBEEF) == "Beta: The Game (USA)", "the same size, another crc");
	check(Covers::nameInDat(sample, 2000, 0x12345678).empty(), "a second track is not track 1");
	check(Covers::nameInDat(sample, 999, 0x0000ABCD).empty(), "the size must match");
	check(Covers::artFile("Beta: The Game (USA)") == "Beta_%20The%20Game%20%28USA%29.png", "the art's file name");
	check(Covers::artFile("A&B*C/D`E<F>G?H\\I|J") == "A_B_C_D_E_F_G_H_I_J.png", "every character libretro-thumbnails replaces");

	// A disc to match, one with the user's picture, and the DAT and art served from files.
	write(games / "gamma.iso", image(header("T-7G", "GAMMA"), SECTOR_USER, true));
	write(games / "delta.iso", image(header("T-8G", "DELTA"), SECTOR_USER, true));
	write(games / "delta.png", std::vector<uint8_t>(8, 7));
	const std::vector<uint8_t> gamma = bytesOf(games / "gamma.iso");
	const std::vector<uint8_t> delta = bytesOf(games / "delta.iso");
	char crcGamma[16], crcDelta[16];
	std::snprintf(crcGamma, sizeof crcGamma, "%08X", saturn::machine::pngCrc(gamma.data(), gamma.size()) ^ 0xFFFFFFFFu);
	std::snprintf(crcDelta, sizeof crcDelta, "%08X", saturn::machine::pngCrc(delta.data(), delta.size()) ^ 0xFFFFFFFFu);
	writeText(remote / "Saturn.dat",
		"clrmamepro (\n\tname \"Sega - Saturn\"\n)\n\n"
		"game (\n\tname \"Gamma (Japan)\"\n\trom ( name \"Gamma (Japan) (Track 1).bin\" size " + std::to_string(gamma.size()) +
		" crc " + crcGamma + " md5 0 sha1 0 )\n)\n"
		"game (\n\tname \"Delta (Japan)\"\n\trom ( name \"Delta (Japan) (Track 1).bin\" size " + std::to_string(delta.size()) +
		" crc " + crcDelta + " md5 0 sha1 0 )\n)\n");
	const std::vector<uint8_t> art = {0x89, 'P', 'N', 'G', 1, 2, 3, 4};
	write(remote / "art" / "Gamma (Japan).png", art);
	write(remote / "art" / "Delta (Japan).png", art);

	Library library(fs::path(work / "data").string() + "/");
	library.folders = { games.string() };
	std::vector<Disc> discs = scanned(library);
	check(discs.size() == 2, "two discs");
	Covers covers(library, fileUrl(remote / "Saturn.dat"), fileUrl(remote / "art") + "/");

	// Off: nothing fetched, not even the DAT.
	library.downloads = false;
	covers.find(discs);
	waitFor(covers);
	check(!fs::exists(work / "data" / "redump-saturn.dat") && covers.found() == 0, "downloads off: nothing fetched");

	// On: GAMMA gets its art; DELTA keeps the user's picture and fetches nothing.
	library.downloads = true;
	covers.find(discs);
	waitFor(covers);
	check(fs::exists(work / "data" / "redump-saturn.dat"), "the DAT fetched once asked");
	check(covers.found() == 1, "one cover found");
	discs = library.discs();
	const Disc* g = find(discs, "GAMMA");
	const Disc* d = find(discs, "DELTA");
	check(g && g->coverExists && g->pictureSource() == PictureSource::DOWNLOADED && bytesOf(g->coverPicture) == art, "GAMMA's art, byte for byte");
	check(d && !d->coverExists && !fs::exists(d->coverPicture) && d->pictureSource() == PictureSource::USER, "DELTA keeps the user's");
	check(!covers.status().empty(), "a status line");

	fs::remove_all(work, ec);
	SDL_Quit();
	if(failures) { std::printf("%d failed\n", failures); return 1; }
	std::printf("covers: all passed\n");
	return 0;
}
