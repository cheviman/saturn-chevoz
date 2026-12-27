/**
 *    Name:         disc_names.cpp
 *    Description:  Discs beside, inside and named with characters no Windows code page has (#356: U+F03E, what a
 *                  Cygwin program leaves on NTFS for '>'), by the loader and by the peek; and messages that go out as
 *                  JSON are UTF-8 whatever bytes a cue gave them. The discs are test_discs.h's, written here.
 *    Version:      0.1.0
 *    Created:      27-12-2026
 *    Modified:     27-12-2026
 *    Author:       Sebastian Toyos
 */
#include "machine/json.h"
#include "machine/machine.h"
#include "../app/test_discs.h"

#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace testdiscs;

namespace
{
	const std::string ODD = "\xEF\x80\xBE";   // U+F03E, in UTF-8
	int failures = 0;

	void check(bool ok, const std::string& what)
	{
		if(!ok) { std::printf("FAIL %s\n", what.c_str()); failures++; }
	}

	// RFC 3629, 4, enough for what these texts hold: every lead byte with its continuation bytes.
	bool wellFormed(const std::string& text)
	{
		for(size_t i = 0; i < text.size();)
		{
			const unsigned char c = static_cast<unsigned char>(text[i]);
			const size_t length = c < 0x80 ? 1 : c >= 0xC2 && c < 0xE0 ? 2 : c >= 0xE0 && c < 0xF0 ? 3 : c >= 0xF0 && c < 0xF5 ? 4 : 0;
			if(!length || i + length > text.size()) return false;
			for(size_t k = 1; k < length; k++)
				if((static_cast<unsigned char>(text[i + k]) & 0xC0) != 0x80) return false;
			i += length;
		}
		return true;
	}

	std::string cueOf(const std::string& bin)
	{
		return "FILE \"" + bin + "\" BINARY\r\n  TRACK 01 MODE1/2352\r\n    INDEX 01 00:00:00\r\n";
	}

	// "" when `path` mounts the disc `product`, else what happened.
	std::string mounts(const fs::path& path, const std::string& product)
	{
		try
		{
			saturn::machine::reader = saturn::machine::loadDiscFromCue(path.string());
			const auto* info = saturn::machine::reader->info();
			return info && info->productNumber.rfind(product, 0) == 0 ? "" : "another disc";
		}
		catch(const std::exception& e) { return e.what(); }
	}

	std::string peeks(const fs::path& path, const std::string& product)
	{
		try
		{
			const saturn::machine::DiscPeek peek = saturn::machine::peekDisc(path.string());
			const auto* info = peek.reader->info();
			return info && info->productNumber.rfind(product, 0) == 0 ? "" : "another disc";
		}
		catch(const std::exception& e) { return e.what(); }
	}

	void expect(const std::string& said, const std::string& what)
	{
		check(said.empty(), what + ": " + said);
	}
}

int main(int argc, char** argv)
{
	if(argc != 3)
	{
		std::fprintf(stderr, "usage: %s <work folder> <tests/cd/chd_fixture.chd>\n", argv[0]);
		return 2;
	}
	const fs::path work = fs::absolute(argv[1]);
	std::error_code ec;
	fs::remove_all(work, ec);
	saturn::machine::build();
	const std::vector<uint8_t> disc = image(header("T-3561G", "NAMES"), SECTOR_RAW, true);

	// A good cue beside files the code page can't name, which it doesn't name.
	const fs::path beside = work / "beside";
	write(beside / "play.bin", disc);
	writeText(beside / "play.cue", cueOf("play.bin"));
	for(const std::string& name : { ODD, "2" + ODD + "&1", "x." + ODD })
		writeText(beside / fs::u8path(name), "");
	expect(peeks(beside / "play.cue", "T-3561G"), "a cue beside U+F03E, by the peek");
	expect(mounts(beside / "play.cue", "T-3561G"), "a cue beside U+F03E, by the mount");
	expect(mounts(beside, "T-3561G"), "its folder");
	expect(mounts(beside / "play.bin", "T-3561G"), "its track, as a loose image");

	// The cue's own .bin with such a name, written in UTF-8; and one with a letter the code page does have.
	for(const std::string& bin : { ODD + ".bin", std::string("\xC3\xA9.bin") })
	{
		const fs::path own = work / (bin.size() > 6 ? "own-odd" : "own-accent");
		write(own / fs::u8path(bin), disc);
		writeText(own / "play.cue", cueOf(bin));
		expect(peeks(own / "play.cue", "T-3561G"), "a cue whose .bin is " + bin + ", by the peek");
		expect(mounts(own / "play.cue", "T-3561G"), "a cue whose .bin is " + bin + ", by the mount");
	}

	// Missing, it is named.
	const fs::path gone = work / "gone";
	writeText(gone / "play.cue", cueOf(ODD + "-gone.bin"));
	const std::string missing = mounts(gone / "play.cue", "T-3561G");
	check(missing.find(ODD + "-gone.bin") != std::string::npos, "a missing .bin is named: " + missing);

	// A cue's bytes in a code page (E9H, not UTF-8) reach the message, and what --mcp writes of it is UTF-8 (writeJson).
	writeText(gone / "page.cue", cueOf("caf\xE9.bin"));
	const std::string said = mounts(gone / "page.cue", "T-3561G");
	const std::string json = saturn::writeJson(saturn::jsonString(said));
	check(said.find("caf") != std::string::npos && wellFormed(json), "the message is UTF-8 as JSON: " + json);

	// A CHD with such a name, its folder given.
	const fs::path chd = work / "chd";
	fs::create_directories(chd);
	fs::copy_file(argv[2], chd / fs::u8path(ODD + ".chd"));
	try { saturn::machine::reader = saturn::machine::loadDiscFromCue(chd.string()); }
	catch(const std::exception& e) { check(false, std::string("a CHD named U+F03E: ") + e.what()); }

	saturn::machine::reader.reset();
	fs::remove_all(work, ec);
	if(failures) { std::printf("%d failed\n", failures); return 1; }
	std::printf("disc_names: all passed\n");
	return 0;
}
