/**
 *    Name:         state_slots.h
 *    Description:  The save state's files (#264): one file a slot, holding when it was saved, a thumbnail of the
 *                  frame on the screen then and the machine's bytes (machine::saveState), in the data folder.
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace saturn
{
namespace app
{
	// The guide's States tab (local/ui.pen, "Pause guide (full screen)"): the quick slot, then the numbered ones.
	const int STATE_SLOT_QUICK = 0;
	const int STATE_SLOTS = 8;                 // quick + 7 numbered: the tab's row scrolls past the five it shows
	const char* const STATES_FOLDER = "states";
	const char* const STATE_FILE_MAGIC = "SATSLOT1";   // 8 bytes, then the fields below in this order
	// The thumbnail's width: the guide's card is 160 points wide at 1x; the height keeps the frame's aspect.
	const int STATE_THUMB_WIDTH = 160;

	// A slot as the tab shows it. `exists` false: an empty slot (no file, or one this build can't read).
	struct StateSlot
	{
		int slot = 0;
		bool exists = false;
		int64_t savedAt = 0;              // seconds since 1970-01-01 UTC
		int64_t frame = 0;                // the machine's frame count when it was saved
		int thumbWidth = 0, thumbHeight = 0;
		std::vector<uint8_t> thumbRgba;   // thumbWidth * thumbHeight * 4
	};

	// The file of a slot: <dataFolder>/states/<product>/quick.state or slot<N>.state. A product number with
	// characters a file name can't hold ('/', '\\', ':', '*', '?', '"', '<', '>', '|', spaces) has them as '_'.
	std::string stateSlotPath(const std::string& dataFolder, const std::string& product, int slot);

	// Scales an RGBA frame down to STATE_THUMB_WIDTH wide (nearest pixel, the height by the frame's aspect, at
	// least 1); a frame already that narrow or narrower is kept as it is.
	void makeThumbnail(const std::vector<uint8_t>& rgba, int width, int height,
		std::vector<uint8_t>& thumb, int& thumbWidth, int& thumbHeight);

	// Writes the slot's file whole (a temporary beside it, then renamed): magic, savedAt (int64), frame (int64),
	// thumbWidth and thumbHeight (int32), the thumbnail's bytes, the state's length (uint64) and its bytes; all
	// little-endian. Creates the folders. False with the reason in `error`.
	bool writeStateSlot(const std::string& path, const StateSlot& info, const std::vector<uint8_t>& state,
		std::string& error);
	// Reads the slot's header and thumbnail (not the state): exists false when there is no file or it isn't one.
	StateSlot readStateSlotInfo(const std::string& path, int slot);
	// Reads the state's bytes. False with the reason in `error`.
	bool readStateSlotState(const std::string& path, std::vector<uint8_t>& state, std::string& error);
	bool deleteStateSlot(const std::string& path);
}
}
