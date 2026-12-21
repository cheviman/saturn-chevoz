/**
 *    Name:         ui_video.h
 *    Description:  The development layer's video viewers (#262): VDP1's command list with what each table drew,
 *                  VDP2's screens, its cycle patterns bank by bank, and the occupancy of VDP1 VRAM, VDP2 VRAM and
 *                  colour RAM, drawn from a VideoView (core_thread.h) the core read between two frames. The panels
 *                  touch no machine: they draw what they are given, so a test draws them with data of its own.
 *    Version:      0.1.0
 *    Created:      21-12-2026
 *    Modified:     21-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "app/core_thread.h"

#include <cstdint>
#include <vector>

struct ImFont;

namespace saturn
{
namespace app
{
	// The panels' tabs, in their order.
	enum VideoTab { VIDEO_TAB_VDP1, VIDEO_TAB_VDP2, VIDEO_TAB_CYCLES, VIDEO_TAB_VRAM, VIDEO_TAB_COUNT };
	// The memories of the VRAM tab, in vramMap's names' order: "vdp1-vram", "vdp2-vram", "cram".
	enum VideoMemory { VIDEO_VDP1_VRAM, VIDEO_VDP2_VRAM, VIDEO_CRAM, VIDEO_MEMORY_COUNT };

	// What the panels keep from one ImGui frame to the next.
	struct VideoPanelState
	{
		VideoView view;               // the newest read the core handed over
		bool haveView = false;
		int selected = -1;            // the VDP1 table chosen, its place in view.list.tables; -1 none
		int tab = VIDEO_TAB_VDP1;     // the tab shown in the last frame drawn
		int tabAsked = -1;            // a tab to bring to the front in the next frame (a test, a shortcut); -1 none
		int memory = VIDEO_VDP1_VRAM; // the VRAM tab's memory
		// Where the last frame drew the VDP1 canvas, in screen points: a bank dot (x, y) is at
		// (canvasX + x * canvasScale, canvasY + y * canvasScale). canvasScale 0: not drawn.
		float canvasX = 0, canvasY = 0, canvasScale = 0;
	};

	// One run of a table's dots on a row of the drawn bank, x0 to x1 inclusive.
	struct DotRun
	{
		int y, x0, x1;
	};
	// The dots table `index` wrote, as runs in row order, each dot once: what the highlight marks. Empty for a table
	// that wrote none or an index outside the list.
	std::vector<DotRun> tableRuns(const VideoView& view, int index);
	// The table whose dots include bank dot (x, y), the last one written there (the one on top); -1 none.
	int tableAt(const VideoView& view, int x, int y);
	// A memory's bytes as vramMap covers it.
	uint32_t memoryBytes(int memory);

	// The viewers' window ("Video", with `open` its close box). canRead: a run is going, so a read can be asked.
	// True when the user asked for a new read this frame.
	bool drawVideoPanels(VideoPanelState& state, ImFont* mono, float k, bool* open, bool canRead);
}
}
