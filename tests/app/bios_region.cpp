/**
 *    Name:         bios_region.cpp
 *    Description:  What the window says before a disc boots (#130): the BIOS's area from its header and its file
 *                  name, the console's area from the Region setting, the notice when the disc isn't for it, the
 *                  one-colour frame and the no-picture notice, and the BIOSes of a folder. Pure functions over
 *                  synthetic headers and frames, and a folder the test writes.
 *    Version:      0.3.0
 *    Created:      30-11-2026
 *    Modified:     30-12-2026 (saturn-bios, by its own name)
 *    Author:       Sebastian Toyos
 */

#include "app/bios_check.h"
#include "app/core_thread.h"
#include "app/region_check.h"

#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

using namespace saturn::app;

static int failures = 0;

static void expect(bool ok, const std::string& what)
{
	if(ok) return;
	std::cerr << "FAIL " << what << std::endl;
	failures++;
}

// A 512 KB dump with `version` as its header at 800H, every other byte zero.
static std::vector<uint8_t> dump(const char* version)
{
	std::vector<uint8_t> bytes(BIOS_SIZE, 0);
	std::memcpy(bytes.data() + BIOS_HEADER_AT, version, std::strlen(version));
	return bytes;
}

int main(int argc, char** argv)
{
	const std::string::size_type npos = std::string::npos;

	// 1. The BIOS's area: the header's mark, then the file name for the US/EU bytes.
	const std::vector<uint8_t> j = dump("BTR_1.003J"), u = dump("BTR_1.01aU"), zeros(BIOS_SIZE, 0);
	expect(biosArea(j.data(), j.size(), "Sega Saturn BIOS (Oct 12, 1994).bin") == 'J', "a J header: Japan, whatever the name");
	expect(biosArea(u.data(), u.size(), "Bios Saturn 1.01a (U) [!].bin") == 'U', "a U header with a US name: North America");
	expect(biosArea(u.data(), u.size(), "Sega Saturn BIOS (EUR).bin") == 'E', "a U header with EUR in the name: Europe");
	expect(biosArea(u.data(), u.size(), "D:/bios/Saturn (E).bin") == 'E', "a U header with (E) in the name: Europe");
	expect(biosArea(zeros.data(), zeros.size(), "x.bin") == 0, "no header: no area");

	// 2. checkBios carries the area and the note.
	BiosCheck c = checkBios(j.data(), j.size(), "x.bin");
	expect(c.verdict == BiosVerdict::SATURN_HEADER && c.name == "BTR_1.003J" && c.area == 'J' && c.note.empty(),
		"a header the hash list doesn't know: accepted by it, with its area and no note");
	c = checkBios(zeros.data(), zeros.size());
	expect(c.verdict == BiosVerdict::NOT_A_BIOS && c.area == 0, "zeros: refused, no area");
	std::vector<uint8_t> open = zeros;
	std::memcpy(open.data() + 0x3A074, OPEN_BIOS_TEXT, std::strlen(OPEN_BIOS_TEXT));
	c = checkBios(open.data(), open.size(), "saturn-bios.bin");
	expect(c.verdict == BiosVerdict::OPEN_BIOS && c.name == "saturn-bios" && c.area == 0 && c.note.empty(),
		"saturn-bios: taken by its own name, with no area");
	open[0x3A074] = 0;
	expect(checkBios(open.data(), open.size(), "saturn-bios.bin").verdict == BiosVerdict::NOT_A_BIOS, "its file name alone: refused");
	c = checkBios(j.data(), 100);
	expect(c.verdict == BiosVerdict::NOT_A_BIOS, "not 512 KB: refused");
	int notes = 0;
	for(const KnownBios& k : KNOWN_BIOSES)
	{
		expect(k.name[0] != 0, "a known dump has a name");
		if(k.note[0] != 0) notes++;
	}
	expect(notes == 1, "one known dump has a note: 1.003 (J), the one that drew nothing");

	// 3. The console's area in force.
	expect(consoleArea("japan", 'U') == 'J' && consoleArea("north-america", 'J') == 'U' && consoleArea("europe", 'J') == 'E',
		"a forced region wins over the BIOS's area");
	expect(consoleArea("disc", 'J') == 0, "Region: Disc: no area to compare, the disc boots");
	expect(consoleArea("bios", 'J') == 'J' && consoleArea("", 'U') == 'U', "bios, or no mode: the BIOS's area");

	// 4. The region notice.
	std::string n = regionNotice("SEGA RALLY", "U", 'J', true);
	expect(!n.empty() && n.find("SEGA RALLY") == 0 && n.find("Japan") != npos && n.find("BIOS's area") != npos,
		"a U disc on a Japanese console: the notice names the disc, the area and the BIOS as its source");
	n = regionNotice("VIRTUA FIGHTER 2", "JT", 'U', false);
	expect(!n.empty() && n.find("North America") != npos && n.find("Region setting") != npos,
		"a JT disc on a forced North America: the notice names the setting as the source");
	expect(regionNotice("X", "JUE", 'J', true).empty() && regionNotice("X", "BKUT", 'U', true).empty(),
		"the field holds the console's symbol: nothing to say");
	expect(regionNotice("X", "U", 0, true).empty(), "Region: Disc: nothing to say");
	expect(regionNotice("X", "", 'J', true).empty(), "a field that wasn't read: nothing is said that isn't known");

	// 5. The one-colour frame.
	Frame f;
	expect(oneColour(f), "no pixels: one colour");
	f.width = 320;
	f.height = 224;
	f.rgba.assign(320 * 224 * 4, 0);
	for(size_t i = 3; i < f.rgba.size(); i += 4) f.rgba[i] = 255;
	expect(oneColour(f), "all black: one colour");
	f.rgba[4 * 1000 + 1] = 1;
	expect(!oneColour(f), "one pixel's green differs: a picture");
	f.rgba[4 * 1000 + 1] = 0;
	f.rgba[4 * 1000 + 3] = 0;
	expect(oneColour(f), "only an alpha differs: still one colour");
	f.rgba[4 * (320 * 224 - 1)] = 7;
	expect(!oneColour(f), "the last pixel differs: a picture");
	f.rgba[4 * (320 * 224 - 1)] = 0;
	f.displayOff = true;
	f.rgba[0] = 9;
	expect(oneColour(f), "the display off: one colour whatever the pixels");

	// 6. The no-picture notice.
	n = noPictureNotice("Saturn 1.003 (J) (a dump the emulator was measured with)", 10, "");
	expect(n.find("10 s") != npos && n.find("Saturn 1.003 (J)") != npos && n.find("another dump") != npos,
		"no note: the seconds, the BIOS and the advice to try another dump");
	n = noPictureNotice("B", 10, "This dump drew nothing.");
	expect(n.find("This dump drew nothing.") != npos && n.find("another dump") == npos, "a note: the note instead of the advice");

	// 7. The BIOSes of a folder: the 512 KB files with a BIOS's header, by file name whatever the case; a file of
	// another size, one with no header and a subfolder aren't listed.
	{
		namespace fs = std::filesystem;
		const fs::path folder = fs::path(argc > 1 ? argv[1] : ".") / "bios-region-test";
		std::error_code ec;
		fs::remove_all(folder, ec);
		fs::create_directories(folder / "sub");
		auto write = [&folder](const char* name, const std::vector<uint8_t>& bytes) {
			std::ofstream out(folder / name, std::ios::binary);
			out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
		};
		write("b japan.bin", j);
		write("A usa.bin", u);
		write("c (EUR).bin", u);
		write("zeros.bin", zeros);
		write("short.bin", std::vector<uint8_t>(100, 0));
		write("sub/inside.bin", j);
		const std::vector<BiosFile> list = listBioses(folder.u8string());
		expect(list.size() == 3, "three BIOSes listed of five files and a subfolder (" + std::to_string(list.size()) + ")");
		if(list.size() == 3)
		{
			expect(list[0].file == "A usa.bin" && list[1].file == "b japan.bin" && list[2].file == "c (EUR).bin", "by file name, whatever the case");
			expect(list[0].check.area == 'U' && list[1].check.area == 'J' && list[2].check.area == 'E', "each with the area its header and name give");
			expect(list[1].path.find("b japan.bin") != npos && list[1].path.size() > list[1].file.size(), "the path holds the folder");
		}
		expect(listBioses((folder / "missing").u8string()).empty(), "a folder that isn't there: an empty list");
		fs::remove_all(folder, ec);
	}

	if(failures)
	{
		std::cerr << failures << " failure(s)" << std::endl;
		return 1;
	}
	std::cout << "bios_region: ok" << std::endl;
	return 0;
}
