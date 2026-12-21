/**
 *    Name:         core_thread.cpp
 *    Description:  The machine's thread without a window, a game or a Sega BIOS (#91, #130): a disc made by the test
 *                  (test_discs.h) and a boot ROM whose program only loops. A state of an earlier frame, once loaded,
 *                  is handed over to the window, and so are the frames after it; a disc started after another hands
 *                  its frames over too; a save asked for as a game closes isn't made by the next game. A file that is
 *                  no disc is refused with the reason (#233). The video viewers' read (#262) is made between two frames,
 *                  and a run read before every frame ends in the state of one nobody looked at.
 *    Version:      0.1.2
 *    Created:      29-11-2026
 *    Modified:     21-12-2026 (0.1.2: the video viewers' read, #262), 10-12-2026
 *    Author:       Sebastian Toyos
 */

#include "app/core_thread.h"
#include "app/state_slots.h"
#include "test_discs.h"

#include <chrono>
#include <filesystem>
#include <functional>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using namespace saturn::app;

// The boot ROM's size (512 KB, 00000000H-0007FFFFH), where its program starts and its stack: the SH-2 takes its PC
// from vector 0 and its SP from vector 1 at power-on (SH7604 manual, table 4.4).
constexpr size_t ROM_BYTES = 0x80000;
constexpr uint32_t CODE_AT = 0x100;
constexpr uint32_t RESET_SP = 0x06100000;
constexpr uint16_t BRA_SELF = 0xAFFE;   // BRA -2: PC + 4 - 4, itself (SH7604 manual, table 2.16)
constexpr uint16_t NOP = 0x0009;        // its delay slot
constexpr int STEPS = 5;                // frames run past the state's
constexpr auto DEADLINE = std::chrono::seconds(60);

static int failures = 0;

static void expect(bool ok, const std::string& what)
{
	if(ok) return;
	std::cerr << "FAIL " << what << std::endl;
	failures++;
}

// Waits for the core's thread to get somewhere; a thread that never does fails the test instead of hanging it.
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

static std::vector<uint8_t> bootRom()
{
	std::vector<uint8_t> rom(ROM_BYTES, 0);
	auto word = [&rom](uint32_t at, uint16_t v) { rom[at] = static_cast<uint8_t>(v >> 8); rom[at + 1] = static_cast<uint8_t>(v); };
	auto longword = [&word](uint32_t at, uint32_t v) { word(at, static_cast<uint16_t>(v >> 16)); word(at + 2, static_cast<uint16_t>(v)); };
	longword(0, CODE_AT);
	longword(4, RESET_SP);
	word(CODE_AT, BRA_SELF);
	word(CODE_AT + 2, NOP);
	return rom;
}

// Runs some frames, pauses and takes the last one: its number, or -1.
static int64_t runAndPause(CoreThread& core, Frame& shown)
{
	if(!waitFor([&core] { return core.frameCount() >= STEPS; })) return -1;
	core.setPaused(true);
	// The frame being run when the pause came ends after it: the count stands still once it has.
	int64_t last = -1;
	if(!waitFor([&core, &last] {
		const int64_t now = core.frameCount();
		const bool still = now == last;
		last = now;
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
		return still && core.frameCount() == now;
	})) return -1;
	core.takeFrame(shown);
	return shown.number;
}

int main(int argc, char** argv)
{
	const fs::path folder = fs::path(argc > 1 ? argv[1] : ".") / "core_thread";
	fs::remove_all(folder);
	const std::string bios = (folder / "bios.bin").string();
	const std::string first = (folder / "first.iso").string(), second = (folder / "second.iso").string();
	testdiscs::write(bios, bootRom());
	testdiscs::write(first, testdiscs::image(testdiscs::header("T-0001G", "FIRST"), testdiscs::SECTOR_USER, true));
	testdiscs::write(second, testdiscs::image(testdiscs::header("T-0002G", "SECOND"), testdiscs::SECTOR_USER, true));

	CoreThread core(nullptr);
	Frame shown;
	std::string error, message;
	bool ok = false;

	// A file that is neither a disc nor a folder (#233) is the window's error with the reason, not the folder's first
	// image mounted: the BIOS and both discs are beside it. The first disc's start below is the control.
	const std::string notDisc = (folder / "hello.elf").string();
	testdiscs::writeText(notDisc, "\x7f" "ELF");
	expect(!core.start(bios, notDisc, 0, true, error) && error.find("neither a disc image") != std::string::npos,
		"a file that is no disc is refused with the reason (" + error + ")");

	// A state of an earlier frame. The window keeps the newest frame it took, as here.
	expect(core.start(bios, first, 0, true, error), "the first disc starts: " + error);
	expect(core.discProduct() == "T-0001G", "it is the first disc, not the BIOS or the other image beside it (" + core.discProduct() + ")");
	const int64_t saved = runAndPause(core, shown);
	expect(saved >= STEPS, "frames run and the last is taken (" + std::to_string(saved) + ")");
	expect(!core.takeFrame(shown), "a frame is taken once");
	const uint32_t savedHash = shown.hash;
	const std::string slot = (folder / "slot.state").string();
	core.saveState(slot, 0);
	expect(waitFor([&] { return core.takeStateResult(ok, message); }) && ok, "a state is saved: " + message);
	for(int i = 0; i < STEPS; i++) core.stepFrame();
	expect(waitFor([&core, saved] { return core.frameCount() >= saved + STEPS; }), "frames run past the state");
	expect(core.takeFrame(shown) && shown.number == saved + STEPS, "the later frame is taken (" + std::to_string(shown.number) + ")");

	core.loadState(slot);
	expect(waitFor([&] { return core.takeStateResult(ok, message); }) && ok, "the state is loaded: " + message);
	expect(core.takeFrame(shown) && shown.number == saved && shown.hash == savedHash,
		"the state's own frame is handed over after a later one (frame " + std::to_string(shown.number) + ", the state's " + std::to_string(saved) + ")");
	core.stepFrame();
	expect(waitFor([&core, saved] { return core.frameCount() == saved + 1; }), "a frame runs from the state");
	expect(core.takeFrame(shown) && shown.number == saved + 1, "and it is handed over, though a later one was before");

	// The video viewers' read (#262), between two frames of the paused run: made at the frame the run stands at, and a
	// run read before every frame ends in the state, byte for byte, of one nobody looked at. Control: a frame more is
	// told apart by the same comparison.
	{
		const int64_t at = core.frameCount();
		core.requestVideo();
		VideoView view;
		expect(waitFor([&] { return core.takeVideo(view); }), "the video viewers' read is handed over");
		expect(view.error.empty() && view.frame == at,
			"it is read at the paused frame (" + std::to_string(view.frame) + " of " + std::to_string(at) + ") " + view.error);
		expect(!view.list.ended.empty() && view.dots.size() == view.list.tables.size(), "the list is walked, each table with its dots");
		expect(view.vdp2.cycles.timings == 4 || view.vdp2.cycles.timings == 8, "the cycle patterns are read");
		expect(!core.takeVideo(view), "a read is taken once");

		// The state `count` frames past the slot's, read by the viewers before every frame or not; empty when a step
		// failed.
		const auto runFrom = [&](bool look, const std::string& path, int count) -> std::vector<uint8_t>
		{
			core.loadState(slot);
			if(!(waitFor([&] { return core.takeStateResult(ok, message); }) && ok)) return {};
			for(int i = 0; i < count; i++)
			{
				if(look)
				{
					core.requestVideo();
					VideoView seen;
					if(!waitFor([&] { return core.takeVideo(seen); }) || !seen.error.empty()) return {};
				}
				const int64_t before = core.frameCount();
				core.stepFrame();
				if(!waitFor([&core, before] { return core.frameCount() == before + 1; })) return {};
			}
			core.saveState(path, 2);
			if(!(waitFor([&] { return core.takeStateResult(ok, message); }) && ok)) return {};
			std::vector<uint8_t> state;
			std::string readError;
			if(!readStateSlotState(path, state, readError)) return {};
			return state;
		};
		const std::vector<uint8_t> plain = runFrom(false, (folder / "plain.state").string(), STEPS);
		const std::vector<uint8_t> looked = runFrom(true, (folder / "looked.state").string(), STEPS);
		const std::vector<uint8_t> further = runFrom(false, (folder / "further.state").string(), STEPS + 1);
		expect(!plain.empty() && plain == looked,
			"a run read by the video viewers before every frame ends in the state of one nobody looked at");
		expect(!further.empty() && further != plain, "control: a frame more is told apart");
	}

	// A save asked for as the game closes: the thread has ended, so nobody makes it; the next game must not either.
	core.stop();
	const std::string late = (folder / "late.state").string();
	core.saveState(late, 1);
	expect(core.start(bios, second, 0, true, error), "the second disc starts: " + error);
	expect(core.discProduct() == "T-0002G", "it is the second disc (" + core.discProduct() + ")");
	const int64_t secondFrame = runAndPause(core, shown);
	expect(secondFrame >= STEPS, "the second disc's frames are handed over after the first's (" + std::to_string(secondFrame) + ")");
	expect(!core.stateBusy() && !core.takeStateResult(ok, message) && !fs::exists(late), "the first game's save isn't made by the second");
	core.stop();

	if(failures) std::cerr << failures << " failed" << std::endl;
	else std::cout << "core thread: every check passed" << std::endl;
	return failures ? 1 : 0;
}
