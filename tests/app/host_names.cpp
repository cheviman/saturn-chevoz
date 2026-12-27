/**
 *    Name:         host_names.cpp
 *    Description:  The host's own files under a folder named with letters no one code page writes (#356): the BIOS,
 *                  the disc, the log, the settings, the backup memories, the state slots, a recording and its state,
 *                  the pictures, the gallery's state, cache and covers are written and read back there, and nothing
 *                  else appears beside the folder (a path read as the code page's makes a second, misnamed one).
 *                  Every path handed over is UTF-8, as SDL's and the window's command line's are.
 *    Version:      0.1.0
 *    Created:      27-12-2026
 *    Modified:     27-12-2026
 *    Author:       Sebastian Toyos
 */
#include "app/core_thread.h"
#include "app/covers.h"
#include "app/library.h"
#include "app/log_file.h"
#include "app/pictures.h"
#include "app/settings.h"
#include "app/state_slots.h"
#include "machine/host_text.h"
#include "machine/machine.h"
#include "machine/png.h"
#include "test_discs.h"

#include <SDL3/SDL.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using namespace saturn::app;
using saturn::utf8Of;

// Japanese, an n with a tilde and Chinese: no ANSI code page holds the three.
static const fs::path NAMES = fs::path(u8"セーブ ñ 測試");

constexpr size_t ROM_BYTES = 0x80000;   // the boot ROM, 00000000H-0007FFFFH
constexpr uint32_t CODE_AT = 0x100;
constexpr uint32_t BACKUP_BYTE = 0x00180001;   // the internal backup RAM's first byte (odd addresses)
constexpr uint8_t BACKUP_VALUE = 0x5A;
constexpr int FRAMES = 8;
constexpr auto DEADLINE = std::chrono::seconds(60);

static int failures = 0;

static void expect(bool ok, const std::string& what)
{
	if(ok) return;
	std::cout << "FAIL " << what << std::endl;
	failures++;
}

static bool waitFor(const std::function<bool()>& ready)
{
	const auto end = std::chrono::steady_clock::now() + DEADLINE;
	while(!ready())
	{
		if(std::chrono::steady_clock::now() > end) return false;
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	return true;
}

// PC and SP from vectors 0 and 1 (SH7604 manual, table 4.4), then BRA on itself and its delay slot.
static std::vector<uint8_t> bootRom()
{
	std::vector<uint8_t> rom(ROM_BYTES, 0);
	const uint8_t vectors[] = { 0x00, 0x00, 0x01, 0x00, 0x06, 0x10, 0x00, 0x00 };
	for(size_t i = 0; i < sizeof vectors; i++) rom[i] = vectors[i];
	rom[CODE_AT] = 0xAF; rom[CODE_AT + 1] = 0xFE; rom[CODE_AT + 2] = 0x00; rom[CODE_AT + 3] = 0x09;
	return rom;
}

static std::vector<uint8_t> bytesOf(const fs::path& path)
{
	std::ifstream f(path, std::ios::binary);
	return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

static std::string fileUrl(const fs::path& path)
{
	// Percent-encoded: curl takes a URL, and these names aren't a URL's characters.
	const std::string raw = utf8Of(path);
	std::string url = raw.front() == '/' ? "file://" : "file:///";
	for(unsigned char c : raw)
	{
		if(c == '\\') url += '/';
		else if(c < 0x80 && c != ' ') url += static_cast<char>(c);
		else { const char* hex = "0123456789ABCDEF"; url += '%'; url += hex[c >> 4]; url += hex[c & 15]; }
	}
	return url;
}

static void settingsAndLog(const fs::path& data)
{
	const std::string folder = utf8Of(data);
	{
		LogFile log;
		std::string error;
		expect(log.open(folder, error), "the log opens: " + error);
		log.write("a line");
		log.close();
		expect(!bytesOf(data / "logs" / LOG_FILE).empty(), "the log is in the data folder");
	}
	{
		LogFile log;
		std::string error;
		expect(log.open(folder, error) && fs::exists(data / "logs" / LOG_FILE_PREVIOUS), "the log before is kept: " + error);
	}
	Settings settings;
	expect(settings.load(folder), "no settings file yet is no error");
	settings.set("video.vsync", "false", false);
	expect(settings.save() && fs::exists(data / SETTINGS_FILE), "the settings are saved in the data folder");
	Settings again;
	expect(again.load(folder) && again.get("video.vsync", "") == "false", "and read back");
}

static void machineFiles(const fs::path& root, const fs::path& data)
{
	const std::string bios = utf8Of(root / "bios.bin"), disc = utf8Of(root / "games" / "game.iso");
	const std::string slot = stateSlotPath(utf8Of(data), "T-0001G", 1);
	const std::string record = utf8Of(data / "run.rec"), stateRecord = utf8Of(data / "from-state.rec");
	std::string error, message;
	bool ok = false;

	CoreThread core(nullptr);
	core.setBackupFolder(utf8Of(data / "backups"), false);
	if(!core.start(bios, disc, 0, true, error)) { expect(false, "the BIOS and the disc are read: " + error); return; }
	// Frames run first: a slot's thumbnail is the newest frame's.
	expect(waitFor([&core] { return core.frameCount() >= 3; }), "frames run");
	core.setPaused(true);
	core.requestVideo();
	VideoView between;
	expect(waitFor([&] { return core.takeVideo(between); }), "the run pauses");
	saturn::machine::bus.writeByte(BACKUP_BYTE, BACKUP_VALUE);
	core.saveState(slot, 1);
	expect(waitFor([&] { return core.takeStateResult(ok, message); }) && ok, "a state slot is written: " + message);
	core.loadState(slot);
	expect(waitFor([&] { return core.takeStateResult(ok, message); }) && ok, "and loaded: " + message);
	expect(readStateSlotInfo(slot, 1).exists && fs::exists(data / "states" / "T-0001G" / "slot1.state"),
		"the slot is in the data folder");
	core.stop();
	const fs::path backup = data / "backups" / "T-0001G.internal.bkr";
	expect(fs::exists(backup), "the backup memory is written in the data folder");

	core.recordNext(record);
	if(!core.start(bios, disc, FRAMES, true, error)) expect(false, "a run records: " + error);
	else
	{
		expect(saturn::machine::bus.readByte(BACKUP_BYTE) == BACKUP_VALUE, "the backup memory is read back");
		waitFor([&core] { return core.finished(); });
		core.stop();
	}
	expect(fs::exists(data / "run.rec"), "the recording is written");
	core.replayNext(record);
	if(!core.start(bios, disc, FRAMES, true, error)) expect(false, "the recording is read: " + error);
	else
	{
		waitFor([&core] { return core.finished(); });
		core.stop();
		expect(core.failure().empty(), "and replays: " + core.failure());
	}
	core.loadBeforeStart(slot);
	core.recordNext(stateRecord);
	if(!core.start(bios, disc, 0, true, error)) expect(false, "a run records from the slot: " + error);
	core.stop();
	expect(fs::exists(data / "from-state.rec.state"), "the recording's state is beside it");
	expect(deleteStateSlot(slot) && !fs::exists(data / "states" / "T-0001G" / "slot1.state"), "the slot is deleted");
}

static void gallery(const fs::path& root, const fs::path& data)
{
	using namespace testdiscs;
	const std::vector<uint8_t> dots(4 * 4 * 4, 0x80);
	const std::string own = utf8Of(root / "games" / "game.png");
	expect(saturn::machine::writePng(own, 4, 4, dots) && fs::exists(root / "games" / "game.png"), "a picture is written");
	std::vector<uint8_t> rgba;
	int width = 0, height = 0;
	expect(decodePicture(own, rgba, width, height) && width == 4 && rgba == dots, "and read back");

	// A second disc with no picture of the user's, for the covers: its art served from a file.
	write(root / "games" / "other.iso", image(header("T-7G", "GAMMA"), SECTOR_USER, true));
	const std::vector<uint8_t> other = bytesOf(root / "games" / "other.iso");
	char crc[16];
	std::snprintf(crc, sizeof crc, "%08X", saturn::machine::pngCrc(other.data(), other.size()) ^ 0xFFFFFFFFu);
	writeText(root / "remote" / "Saturn.dat",
		"clrmamepro (\n\tname \"Sega - Saturn\"\n)\n\ngame (\n\tname \"Gamma (Japan)\"\n\trom ( name \"Gamma (Japan) (Track 1).bin\" size " +
		std::to_string(other.size()) + " crc " + crc + " md5 0 sha1 0 )\n)\n");
	const std::vector<uint8_t> art = { 0x89, 'P', 'N', 'G', 1, 2, 3, 4 };
	write(root / "remote" / "art" / "Gamma (Japan).png", art);

	const std::string folder = utf8Of(data) + "/";
	std::string key;
	{
		Library library(folder);
		library.folders = { utf8Of(root / "games") };
		library.downloads = true;
		library.scan();
		waitFor([&library] { return !library.scanning(); });
		Covers covers(library, fileUrl(root / "remote" / "Saturn.dat"), fileUrl(root / "remote" / "art") + "/");
		covers.find(library.discs());
		waitFor([&covers] { return !covers.running(); });
		expect(covers.found() == 1, "a cover is fetched: " + covers.status());
		for(const Disc& d : library.discs())
		{
			if(d.title == "GAMMA") expect(d.coverExists && bytesOf(saturn::pathFromUtf8(d.coverPicture)) == art, "the cover is in the data folder");
			else
			{
				key = d.key();
				expect(!d.userPicture.empty() && decodePicture(d.userPicture, rgba, width, height), "the user's picture is found and read");
				expect(saturn::machine::writePng(d.framePicture, 4, 4, dots), "the last frame's picture is written");
				library.frameWritten(key);
				library.addPlayed(key, 7, 1000);
			}
		}
	}
	expect(fs::exists(data / "library-cache.tsv") && fs::exists(data / "library-state.tsv"), "the gallery's files are in the data folder");
	Library again(folder);
	expect(again.state(key).playedSeconds == 7, "the time played is read back");
	again.folders = { utf8Of(root / "games") };
	again.scan();
	waitFor([&again] { return !again.scanning(); });
	int frames = 0;
	for(const Disc& d : again.discs()) if(d.frameExists && decodePicture(d.framePicture, rgba, width, height)) frames++;
	expect(again.discs().size() == 2 && frames == 1, "the discs and the last frame's picture are found again");
}

int main(int argc, char** argv)
{
	if(!SDL_Init(0)) { std::cout << "FAIL SDL_Init: " << SDL_GetError() << std::endl; return 1; }
	const fs::path work = fs::absolute(argc > 1 ? fs::path(argv[1]) : fs::path("host-names-test"));
	fs::remove_all(work);
	const fs::path root = work / NAMES, data = root / "data";
	testdiscs::write(root / "bios.bin", bootRom());
	testdiscs::write(root / "games" / "game.iso", testdiscs::image(testdiscs::header("T-0001G", "FIRST"), testdiscs::SECTOR_USER, true));
	fs::create_directories(data);

	const auto step = [](const char* what, const std::function<void()>& run)
	{
		try { run(); }
		catch(const std::exception& e) { expect(false, std::string(what) + " threw: " + e.what()); }
	};
	step("the settings and the log", [&] { settingsAndLog(data); });
	step("the machine's files", [&] { machineFiles(root, data); });
	step("the gallery", [&] { gallery(root, data); });

	int beside = 0;
	for(const auto& entry : fs::directory_iterator(work)) { (void)entry; beside++; }
	expect(beside == 1, "nothing is made beside the folder (" + std::to_string(beside) + " entries)");

	SDL_Quit();
	if(failures) { std::cout << failures << " failed" << std::endl; return 1; }
	std::cout << "host names: every check passed" << std::endl;
	return 0;
}
