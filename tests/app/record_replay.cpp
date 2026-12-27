/**
 *    Name:         record_replay.cpp
 *    Description:  The window's --record and --replay (#261) through its core thread, without a window, a game or a
 *                  Sega BIOS: a disc made by the test (test_discs.h) and a boot ROM that shows the pad it reads as
 *                  the back screen's color. Pads are changed between stepped frames as a player would, once from
 *                  power-on and once from a save state; the window's frames are written beside each recording, and
 *                  record_replay.py replays it in chevoz_headless. Here: the window replays its own recording to the
 *                  same frames with a player's pad held down, which the replay ignores, and a recording of another
 *                  disc is refused.
 *    Version:      0.1.1
 *    Created:      26-12-2026
 *    Modified:     26-12-2026 (0.1.1: the boot ROM written with test_rom.h, shared with the libretro host, #93)
 *    Author:       Sebastian Toyos
 */

#include "app/core_thread.h"
#include "app/state_slots.h"
#include "test_discs.h"
#include "test_rom.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using namespace saturn::app;

constexpr int FRAMES = 90;              // the recorded run's
constexpr int STATE_AT = 20;            // the second recording starts from the state saved after this frame
constexpr auto DEADLINE = std::chrono::seconds(120);

static int failures = 0;

static void expect(bool ok, const std::string& what)
{
	if(ok) return;
	std::cerr << "FAIL " << what << std::endl;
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

// The program (test_rom.h): the SATURN pad read in SH-2 direct mode (ST-169-R1 p.7-9: DDR1 0x60 for TH and TR
// out, IOSEL), its four nibbles put together as an RGB555 word at the start of VDP2 VRAM, where the back screen's
// color is after reset (BKTA 0, ST-058-R2 ch. 7), with the display on (TVMD bit 15).
static std::vector<uint8_t> bootRom()
{
	testrom::Program p;
	p.load(1, 0x20100079);   // DDR1
	p.load(2, 0x2010007D);   // IOSEL
	p.load(3, 0x20100075);   // PDR1
	p.load(4, 0x25F80000);   // TVMD
	p.load(5, 0x25E00000);   // VDP2 VRAM
	p.load(7, 0x00008000);
	p.movImm(0, 0x60); p.storeByte(0, 1);
	p.movImm(0, 0x01); p.storeByte(0, 2);
	p.storeWord(7, 4);
	const uint32_t loop = p.at;
	p.readPad(3, 6);
	p.storeWord(6, 5);
	p.branch(loop);
	return p.rom;
}

// What the player does, by the frame the machine is at: presses on port 1, and a 3D pad plugged in port 2.
static void play(CoreThread& core, int64_t frame)
{
	PadBytes one{ PAD_KIND_PAD }, two;
	if(frame >= 30 && frame < 45) one.first = 0x7F;                // Right
	if(frame >= 40 && frame < 50) one.second = 0x78;               // R
	if(frame >= 60 && frame < 61) one.first = 0xF7;                // Start, one frame
	if(frame >= 70) { two.kind = PAD_KIND_PAD3D; two.ax = static_cast<uint8_t>(frame); }
	core.setPad(0, one);
	core.setPad(1, two);
}

// A run of FRAMES frames: stepped with the pads of play() when `played`, else left to run. Its frame lines, as
// --frame-hashes writes them, to `out`.
static std::vector<FrameHash> run(CoreThread& core, const std::string& bios, const std::string& disc, bool played,
	const std::string& out)
{
	std::string error;
	if(!core.start(bios, disc, FRAMES, true, error)) { expect(false, "the run starts: " + error); return {}; }
	if(played)
	{
		core.setPaused(true);
		// The frame being run when the pause came ends after it.
		int64_t at = core.frameCount();
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		at = core.frameCount();
		while(at < FRAMES && !core.finished())
		{
			play(core, at);
			core.stepFrame();
			if(!waitFor([&core, at] { return core.frameCount() > at || core.finished(); })) break;
			at = core.frameCount();
		}
	}
	expect(waitFor([&core] { return core.finished(); }), "the run ends");
	core.stop();
	expect(core.failure().empty(), "the run has no failure: " + core.failure());
	std::ofstream file(out, std::ios::binary);
	char line[64];
	for(const FrameHash& h : core.frameHashes())
	{
		std::snprintf(line, sizeof line, "%lld %08x %dx%d\n", (long long)h.number, (unsigned)h.hash, h.width, h.height);
		file << line;
	}
	return core.frameHashes();
}

static bool same(const std::vector<FrameHash>& a, const std::vector<FrameHash>& b)
{
	if(a.size() != b.size()) return false;
	for(size_t i = 0; i < a.size(); i++)
		if(a[i].number != b[i].number || a[i].hash != b[i].hash) return false;
	return true;
}

int main(int argc, char** argv)
{
	const fs::path folder = fs::path(argc > 1 ? argv[1] : ".");
	fs::remove_all(folder);
	const std::string bios = (folder / "bios.bin").string();
	const std::string disc = (folder / "disc.iso").string(), other = (folder / "other.iso").string();
	testdiscs::write(bios, bootRom());
	testdiscs::write(disc, testdiscs::image(testdiscs::header("T-0001G", "FIRST"), testdiscs::SECTOR_USER, true));
	testdiscs::write(other, testdiscs::image(testdiscs::header("T-0002G", "SECOND"), testdiscs::SECTOR_USER, true));
	const std::string record = (folder / "power.rec").string(), stateRecord = (folder / "state.rec").string();

	CoreThread core(nullptr);
	core.recordNext(record);
	const auto recorded = run(core, bios, disc, true, (folder / "power.hashes").string());
	std::set<uint32_t> pictures;
	for(const FrameHash& h : recorded) pictures.insert(h.hash);
	expect(recorded.size() == FRAMES && pictures.size() >= 4,
		"the recorded run's picture follows the pad (" + std::to_string(pictures.size()) + " pictures)");

	// A player's pad held down changes nothing of a replay.
	PadBytes held{ PAD_KIND_PAD };
	held.first = 0x00;
	core.setPad(0, held);
	core.replayNext(record);
	const auto replayed = run(core, bios, disc, false, (folder / "replay.hashes").string());
	expect(same(recorded, replayed), "the window replays its recording to the same frames");
	// Control: the same pad without the replay gives others.
	const auto live = run(core, bios, disc, false, (folder / "live.hashes").string());
	expect(!same(recorded, live), "control: without --replay the player's pad is the input");

	std::string error;
	core.replayNext(record);
	expect(!core.start(bios, other, FRAMES, true, error) && error.find("of the disc") != std::string::npos,
		"a recording of another disc is refused (" + error + ")");
	core.stop();

	// From a save state: the slot the window saved at STATE_AT, as --load-state takes it.
	const std::string slot = (folder / "slot.state").string();
	core.setPad(0, PadBytes{ PAD_KIND_PAD });
	core.saveAtFrame(STATE_AT, slot);
	run(core, bios, disc, false, (folder / "saving.hashes").string());
	core.saveAtFrame(-1, "");
	core.loadBeforeStart(slot);
	core.recordNext(stateRecord);
	const auto fromState = run(core, bios, disc, true, (folder / "state.hashes").string());
	expect(!fromState.empty() && fromState.front().number > STATE_AT && fs::exists(stateRecord + ".state"),
		"a recording from a state has the state beside it");
	core.loadBeforeStart(slot);
	core.replayNext(stateRecord);
	expect(same(fromState, run(core, bios, disc, false, (folder / "state-replay.hashes").string())),
		"and replays from that state to the same frames");

	if(failures) std::cerr << failures << " failed" << std::endl;
	else std::cout << "record and replay: every check passed" << std::endl;
	return failures ? 1 : 0;
}
