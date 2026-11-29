/**
 *    Name:         settings.cpp
 *    Description:  The player's settings file (#264): what is written is read back after a "restart" (a second
 *                  Settings over the same folder), a game's value overrides the global one for that game only, a
 *                  hand-edited file with comments and unknown keys reads, and a missing file is the defaults.
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */

#include "app/settings.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace fs = std::filesystem;
using saturn::app::Settings;

static int failures = 0;

static void expect(bool ok, const std::string& what)
{
	if(ok) return;
	std::cerr << "FAIL " << what << std::endl;
	failures++;
}

int main(int argc, char** argv)
{
	// The folder the test owns: under the build's (argv[1]) or the current one.
	const fs::path folder = fs::path(argc > 1 ? argv[1] : ".") / "settings-test";
	std::error_code ec;
	fs::remove_all(folder, ec);
	fs::create_directories(folder);

	// A missing file: the defaults, and load still succeeds.
	{
		Settings s;
		expect(s.load(folder.string()), "a missing file loads");
		expect(s.get("video.filter", "nearest") == "nearest", "a missing key gives the fallback");
		expect(s.getInt("audio.volume", 80) == 80, "a missing int gives the fallback");
		expect(s.getBool("video.vsync", true), "a missing bool gives the fallback");
	}

	// Written, then read by a second Settings (the restart).
	{
		Settings s;
		s.load(folder.string());
		s.setInt("audio.volume", 35, false);
		s.setBool("video.vsync", false, false);
		s.set("video.filter", "linear", false);
		s.setGame("T-8106G");
		s.set("video.filter", "nearest", true);
		s.setInt("audio.volume", 70, true);
		// A per-game write with no game running goes to the global section.
		Settings t;
		t.load((folder / "other").string());
		t.set("x", "1", true);
		expect(t.get("x", "") == "1", "a per-game write without a game is global");
		expect(s.save(), "save");
	}
	{
		Settings s;
		expect(s.load(folder.string()), "the saved file loads");
		expect(s.getInt("audio.volume", 0) == 35, "the global int survives a restart");
		expect(!s.getBool("video.vsync", true), "the global bool survives a restart");
		expect(s.get("video.filter", "") == "linear", "the global string survives a restart");
		s.setGame("T-8106G");
		expect(s.get("video.filter", "") == "nearest", "the game's value overrides the global one");
		expect(s.getInt("audio.volume", 0) == 70, "the game's int overrides the global one");
		expect(!s.getBool("video.vsync", true), "a key the game doesn't set shows the global one");
		expect(s.gameOverrides("video.filter"), "gameOverrides sees the game's key");
		expect(!s.gameOverrides("video.vsync"), "gameOverrides doesn't see a global key");
		s.setGame("MK-81009");
		expect(s.get("video.filter", "") == "linear", "another game sees the global value");
		s.setGame("T-8106G");
		s.clearForGame("video.filter");
		expect(s.get("video.filter", "") == "linear", "a cleared override shows the global value");
		expect(s.save(), "save after clear");
		Settings r;
		r.load(folder.string());
		r.setGame("T-8106G");
		expect(r.get("video.filter", "") == "linear", "the clear survives a restart");
		expect(r.getInt("audio.volume", 0) == 70, "the other override survives the clear");
	}

	// A file written by hand: comments, blank lines, spaces around '=', a value with spaces, unknown keys and
	// sections kept through a save.
	{
		std::ofstream f(folder / "settings.ini", std::ios::binary);
		f << "# written by hand\n\n[global]\n  video.filter=linear  \naudio.device = Speakers (Realtek Audio)\n"
			"future.key = kept\n\n[game T-8106G]\naudio.volume = 12\n[future section]\nz = 9\n";
	}
	{
		Settings s;
		expect(s.load(folder.string()), "a hand-written file loads");
		expect(s.get("video.filter", "") == "linear", "spaces around a value are trimmed");
		expect(s.get("audio.device", "") == "Speakers (Realtek Audio)", "a value keeps its inner spaces");
		s.setGame("T-8106G");
		expect(s.getInt("audio.volume", 0) == 12, "a hand-written game section reads");
		expect(s.getInt("audio.latency", -5) == -5, "a non-number int is the fallback");
		s.set("audio.latency", "abc", false);
		expect(s.getInt("audio.latency", -5) == -5, "a value that isn't a number gives the int fallback");
		expect(s.save(), "save a hand-written file");
		Settings r;
		r.load(folder.string());
		expect(r.get("future.key", "") == "kept", "an unknown key survives a save");
		std::ifstream in(folder / "settings.ini", std::ios::binary);
		std::string all((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		expect(all.find("[future section]") != std::string::npos && all.find("z = 9") != std::string::npos, "an unknown section survives a save");
		expect(all.find('\r') == std::string::npos, "the file is written with LF line endings on every platform");
	}

	// An empty folder: the settings live for this run, save says it couldn't.
	{
		Settings s;
		expect(s.load(""), "an empty folder loads the defaults");
		s.set("a", "b", false);
		expect(s.get("a", "") == "b", "an empty folder keeps values for the run");
		expect(!s.save(), "an empty folder can't save");
	}

	fs::remove_all(folder, ec);
	if(failures) { std::cerr << failures << " failure(s)" << std::endl; return 1; }
	std::cout << "settings: ok" << std::endl;
	return 0;
}
