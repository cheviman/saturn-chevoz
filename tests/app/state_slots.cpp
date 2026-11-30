/**
 *    Name:         state_slots.cpp
 *    Description:  The save state's slot files (#264): a slot written is read back (date, frame, thumbnail, state),
 *                  a missing or foreign file is an empty slot, the thumbnail keeps the frame's aspect.
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */

#include "app/state_slots.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace fs = std::filesystem;
using namespace saturn::app;

static int failures = 0;

static void expect(bool ok, const std::string& what)
{
	if(ok) return;
	std::cerr << "FAIL " << what << std::endl;
	failures++;
}

int main(int argc, char** argv)
{
	const fs::path folder = fs::path(argc > 1 ? argv[1] : ".") / "state-slots-test";
	std::error_code ec;
	fs::remove_all(folder, ec);

	// Paths: the quick slot and a numbered one, a product number with a character a file name can't hold.
	const std::string quick = stateSlotPath(folder.string(), "T-8106G", STATE_SLOT_QUICK);
	const std::string slot3 = stateSlotPath(folder.string(), "T-8106G", 3);
	expect(fs::path(quick).filename() == "quick.state", "the quick slot's file is quick.state");
	expect(fs::path(slot3).filename() == "slot3.state", "slot 3's file is slot3.state");
	expect(fs::path(slot3).parent_path().filename() == "T-8106G", "a slot lives in its product's folder");
	expect(fs::path(slot3).parent_path().parent_path().filename() == STATES_FOLDER, "under the states folder");
	expect(fs::path(stateSlotPath(folder.string(), "A/B:C D", 1)).parent_path().filename() == "A_B_C_D", "unsafe characters become _");

	// The thumbnail: 352x224 -> 160x101 (224 * 160 / 352 = 101.8, floored), nearest pixel.
	std::vector<uint8_t> frame(352 * 224 * 4);
	for(int y = 0; y < 224; y++)
		for(int x = 0; x < 352; x++)
		{
			uint8_t* p = &frame[(y * 352 + x) * 4];
			p[0] = static_cast<uint8_t>(x); p[1] = static_cast<uint8_t>(y); p[2] = 7; p[3] = 255;
		}
	std::vector<uint8_t> thumb;
	int tw = 0, th = 0;
	makeThumbnail(frame, 352, 224, thumb, tw, th);
	expect(tw == 160 && th == 101, "a 352x224 frame's thumbnail is 160x101, got " + std::to_string(tw) + "x" + std::to_string(th));
	expect(thumb.size() == static_cast<size_t>(tw * th * 4), "the thumbnail holds w*h*4 bytes");
	// Pixel (10, 20) of the thumbnail is the frame's (10*352/160, 20*224/101) = (22, 44).
	if(thumb.size() == static_cast<size_t>(tw * th * 4))
	{
		const uint8_t* p = &thumb[(20 * tw + 10) * 4];
		expect(p[0] == 22 && p[1] == 44 && p[2] == 7 && p[3] == 255, "the thumbnail takes the nearest pixel");
	}
	makeThumbnail(std::vector<uint8_t>(100 * 50 * 4, 9), 100, 50, thumb, tw, th);
	expect(tw == 100 && th == 50 && thumb.size() == 100 * 50 * 4, "a narrow frame is kept as it is");

	// A missing file: an empty slot.
	StateSlot none = readStateSlotInfo(slot3, 3);
	expect(!none.exists && none.slot == 3, "a missing file is an empty slot");

	// Written, then read back.
	StateSlot info;
	info.slot = 3;
	info.savedAt = 1795974660;
	info.frame = 1234;
	makeThumbnail(frame, 352, 224, info.thumbRgba, info.thumbWidth, info.thumbHeight);
	std::vector<uint8_t> state(300000);
	for(size_t i = 0; i < state.size(); i++) state[i] = static_cast<uint8_t>(i * 31 + 5);
	std::string error;
	expect(writeStateSlot(slot3, info, state, error), "write a slot: " + error);
	StateSlot back = readStateSlotInfo(slot3, 3);
	expect(back.exists, "the written slot exists");
	expect(back.slot == 3 && back.savedAt == 1795974660 && back.frame == 1234, "date and frame read back");
	expect(back.thumbWidth == 160 && back.thumbHeight == 101 && back.thumbRgba == info.thumbRgba, "the thumbnail reads back");
	std::vector<uint8_t> stateBack;
	expect(readStateSlotState(slot3, stateBack, error) && stateBack == state, "the state reads back byte for byte");
	expect(!fs::exists(slot3 + ".tmp"), "no temporary is left beside the slot");

	// Written over: the new one wins.
	info.frame = 99;
	state.resize(10);
	expect(writeStateSlot(slot3, info, state, error), "write over a slot");
	expect(readStateSlotInfo(slot3, 3).frame == 99, "the slot written over reads the new frame");
	expect(readStateSlotState(slot3, stateBack, error) && stateBack.size() == 10, "and the new state");

	// A file that isn't a slot, and one cut short: empty slot, and the state can't be read.
	{
		std::ofstream f(quick, std::ios::binary);
		f << "not a state";
	}
	expect(!readStateSlotInfo(quick, STATE_SLOT_QUICK).exists, "a foreign file is an empty slot");
	expect(!readStateSlotState(quick, stateBack, error), "a foreign file's state can't be read");
	{
		std::ifstream in(slot3, std::ios::binary);
		std::vector<char> all((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		std::ofstream out(quick, std::ios::binary);
		out.write(all.data(), static_cast<std::streamsize>(all.size() - 4));
	}
	expect(!readStateSlotState(quick, stateBack, error), "a file cut short can't be read");

	expect(deleteStateSlot(slot3) && !fs::exists(slot3), "delete removes the slot's file");
	expect(!readStateSlotInfo(slot3, 3).exists, "a deleted slot is empty");

	fs::remove_all(folder, ec);
	if(failures) { std::cerr << failures << " failure(s)" << std::endl; return 1; }
	std::cout << "state_slots: ok" << std::endl;
	return 0;
}
