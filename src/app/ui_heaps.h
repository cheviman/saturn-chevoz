/**
 *    Name:         ui_heaps.h
 *    Description:  The development layer's "Heaps" panel (#263): the program's heaps, sound RAM and the video
 *                  memories frame by frame as graphs, and the blocks in use by the function that asked for them
 *                  (debug/heaps.h). The reader hangs on the core's thread while the panel is open and only reads;
 *                  closed, nothing is read. The interface asks for what it gathered and never waits.
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "app/core_thread.h"
#include "debug/heaps.h"

#include <chrono>
#include <future>
#include <memory>
#include <string>
#include <vector>

namespace saturn::app
{
	// The frames the graphs keep: a minute of NTSC.
	constexpr size_t HEAPS_ROWS = 3600;

	// The blocks in use of one function in one heap.
	struct CallerUse
	{
		std::string caller;     // "": asked for before the reader was watching
		int heap = 0;
		uint32_t blocks = 0;
		uint64_t bytes = 0;
	};
	// The most bytes first.
	std::vector<CallerUse> byCaller(const std::vector<debug::LiveBlock>& live);

	// What one ask brought back.
	struct HeapsAnswer
	{
		std::vector<debug::HeapTracker::Frame> rows;
		std::vector<CallerUse> callers;
		bool fresh = false;       // a new reader made them: the graphs start over
		bool read = false;        // callers was read: not while a stop holds the machine inside a frame
		std::string error;        // why the ELF's heaps can't be read
	};

	struct HeapsPanelState
	{
		char elf[512] = "";       // as typed
		std::string elfAsked;     // the one being read, from "Read ELF"; "": memories only, no heaps
		bool video = false;       // the video memories too, every frame
		std::vector<debug::HeapTracker::Frame> rows;
		std::vector<CallerUse> callers;
		std::string error;
		CoreThread* watched = nullptr;      // the core with a reader on it
		std::future<void> asked;
		std::shared_ptr<HeapsAnswer> answer;       // the core thread's until `asked` is ready
		std::chrono::steady_clock::time_point askedAt{};
	};

	// Hands the core thread an ask for what the reader gathered, putting the reader there first; false while the
	// last one isn't answered.
	bool askHeaps(CoreThread& core, HeapsPanelState& state);
	// Takes the answer that is ready; true when it did.
	bool takeHeaps(HeapsPanelState& state);
	// Takes the reader off the machine: from here on nothing is read.
	void closeHeaps(CoreThread* core, HeapsPanelState& state);
	// The panel's window, closed by `*open`. `core` is null with no game running.
	void drawHeapsPanel(HeapsPanelState& state, CoreThread* core, float k, bool* open);
}
