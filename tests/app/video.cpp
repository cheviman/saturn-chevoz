/**
 *    Name:         video.cpp
 *    Description:  Tests the video viewers (ui_video.h): tableRuns, tableAt and memoryBytes on a view the test
 *                  builds, and drawVideoPanels driven through every tab, the VRAM tab's three memories and a click
 *                  on the VDP1 canvas.
 *    Version:      0.1.0
 *    Created:      21-12-2026
 *    Modified:     21-12-2026
 *    Author:       Sebastian Toyos
 */
#include "app/ui_video.h"
#include "app/ui_theme.h"

#include <imgui.h>
#include "imgui_impl_null.h"

#include <cmath>
#include <cfloat>
#include <cstdio>
#include <string>
#include <vector>

// The window size: the panels get the whole window, as the dev layer's windows do.
static const int WIN_W = 1280;
static const int WIN_H = 720;

namespace
{
	bool g_failed = false;

	void fail(const char* what, const std::string& got)
	{
		std::printf("FAIL %s (got %s)\n", what, got.c_str());
		g_failed = true;
	}

	void checkInt(const char* what, int expected, int got)
	{
		if (expected != got)
			fail(what, std::to_string(got));
	}

	void checkBool(const char* what, bool expected, bool got)
	{
		if (expected != got)
			fail(what, got ? "true" : "false");
	}

	// The view the test draws: one frame of a machine that walked a three-table list, two VDP2 screens and the
	// memories' regions. Every value is a constant, so a failure names the data it came from.
	saturn::app::VideoView makeView()
	{
		saturn::app::VideoView view;

		view.frame = 900;                 // the frame the core read

		// The bank the list drew: 512 by 256 dots, 16 bits a dot, the walk ended on the draw end table.
		view.list.bankWidth  = 512;
		view.list.bankHeight = 256;
		view.list.bits       = 16;
		view.list.ended      = "end";

		// Table 0: the system clipping, which draws nothing.
		{
			saturn::debug::Vdp1Table t;
			t.index   = 0;
			t.address = 0x00;
			t.command = "system clipping";
			t.jump    = "next";
			t.dots    = 0;
			t.left = t.top = t.right = t.bottom = -1;
			view.list.tables.push_back(t);
		}
		// Table 1: the polygon, the box x 10..13, y 20..21: 8 dots.
		{
			saturn::debug::Vdp1Table t;
			t.index   = 1;
			t.address = 0x20;
			t.command = "polygon";
			t.jump    = "next";
			t.dots    = 8;
			t.left = 10; t.top = 20; t.right = 13; t.bottom = 21;
			view.list.tables.push_back(t);
		}
		// Table 2: the line, x 12..15 on y 21: 4 dots, (12, 21) and (13, 21) shared with the polygon, and the line
		// is the one written last, so the one on top.
		{
			saturn::debug::Vdp1Table t;
			t.index   = 2;
			t.address = 0x40;
			t.command = "line";
			t.jump    = "next";
			t.dots    = 4;
			t.left = 12; t.top = 21; t.right = 15; t.bottom = 21;
			view.list.tables.push_back(t);
		}

		// The dots each table wrote, as bank dot indices (y * 512 + x), in the order written. Table 1's row 20 twice
		// over: a repeat tableRuns must drop. Table 2's right to left: the order the walk wrote them in.
		view.dots.push_back({});                                                     // table 0 wrote none
		view.dots.push_back({                                                       // table 1
			20 * 512 + 10, 20 * 512 + 11, 20 * 512 + 12, 20 * 512 + 13,             // row 20
			20 * 512 + 10, 20 * 512 + 11, 20 * 512 + 12, 20 * 512 + 13,             // row 20 again
			21 * 512 + 10, 21 * 512 + 11, 21 * 512 + 12, 21 * 512 + 13              // row 21
		});
		view.dots.push_back({                                                       // table 2, right to left
			21 * 512 + 15, 21 * 512 + 14, 21 * 512 + 13, 21 * 512 + 12
		});

		// VDP2: the display on, two screens, nbg1 left out of the frame by the cycle patterns.
		view.vdp2.displayOff = false;
		{
			saturn::debug::Vdp2Screen nbg0;
			nbg0.name      = "nbg0";
			nbg0.drawn     = true;
			nbg0.colors    = 16;
			nbg0.cellDots  = 8;
			nbg0.nameWords = 1;
			nbg0.planeAddresses = {0x2000, 0x4000, 0x6000, 0x8000};
			nbg0.priority  = 3;
			view.vdp2.screens.push_back(nbg0);
		}
		{
			saturn::debug::Vdp2Screen nbg1;
			nbg1.name      = "nbg1";
			nbg1.drawn     = false;
			nbg1.colors    = 256;
			nbg1.cellDots  = 16;
			nbg1.nameWords = 2;
			nbg1.planeAddresses = {0xC000};
			nbg1.priority  = 5;
			view.vdp2.screens.push_back(nbg1);
		}
		// The cycle patterns: 8 slots, the bank split in two, the first slot taken by nbg0 (4, then the 15s of the
		// screens that follow), the second slot's 14 not obeyed: the VDP2 keeps 15 there.
		view.vdp2.cycles.timings = 8;
		view.vdp2.cycles.splitA  = true;
		view.vdp2.cycles.splitB  = false;
		view.vdp2.cycles.value[0]   = {4, 0, 15, 15, 15, 15, 15, 15};
		view.vdp2.cycles.obeyed[0]  = {4, 0, 15, 15, 15, 15, 15, 15};
		view.vdp2.cycles.value[1][0] = 14;
		view.vdp2.cycles.obeyed[1][0] = 15;
		view.vdp2.cycles.faults = {"nbg1 character needed 2 reserved 1"};

		// The memories' regions, as vramMap covers them.
		view.vdp1Vram = {{0x00,   0x60,  "vdp1 tables"}};
		view.vdp2Vram = {{0x2000, 0xA000, "nbg0 pattern names"}};
		view.cram     = {{0x000,  0x020, "nbg0 palette"}};

		return view;
	}
}

int main()
{
	ImGui::CreateContext();
	ImGuiIO& io = ImGui::GetIO();
	io.IniFilename = nullptr;
	io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_DockingEnable;   // as main.cpp
	ImGui_ImplNullPlatform_Init();
	ImGui_ImplNullRender_Init();
	io.BackendFlags |= ImGuiBackendFlags_HasGamepad;

	saturn::app::theme::apply(1.0f);
	saturn::app::Fonts fonts = saturn::app::theme::loadFonts(1.0f);

	saturn::app::VideoView view = makeView();

	// 1. tableRuns: the dots of a table as runs in row order, each dot once.
	{
		std::vector<saturn::app::DotRun> runs = saturn::app::tableRuns(view, 1);
		checkInt("1. table 1 has two runs", 2, (int)runs.size());
		if (runs.size() == 2)
		{
			checkInt("1. table 1 run 0 y", 20, runs[0].y);
			checkInt("1. table 1 run 0 x0", 10, runs[0].x0);
			checkInt("1. table 1 run 0 x1", 13, runs[0].x1);
			checkInt("1. table 1 run 1 y", 21, runs[1].y);
			checkInt("1. table 1 run 1 x0", 10, runs[1].x0);
			checkInt("1. table 1 run 1 x1", 13, runs[1].x1);
		}
		runs = saturn::app::tableRuns(view, 2);
		checkInt("1. table 2 has one run", 1, (int)runs.size());
		if (runs.size() == 1)
		{
			checkInt("1. table 2 run 0 y", 21, runs[0].y);
			checkInt("1. table 2 run 0 x0", 12, runs[0].x0);
			checkInt("1. table 2 run 0 x1", 15, runs[0].x1);
		}
		checkInt("1. table 0 wrote no dot", 0, (int)saturn::app::tableRuns(view, 0).size());
		checkInt("1. a table past the list", 0, (int)saturn::app::tableRuns(view, 7).size());
		checkInt("1. no table at -1", 0, (int)saturn::app::tableRuns(view, -1).size());
	}

	// 2. tableAt: the last table written at a bank dot.
	checkInt("2. (12, 21) is the line's, on top of the polygon's", 2, saturn::app::tableAt(view, 12, 21));
	checkInt("2. (10, 21) is the polygon's", 1, saturn::app::tableAt(view, 10, 21));
	checkInt("2. (11, 20) is the polygon's", 1, saturn::app::tableAt(view, 11, 20));
	checkInt("2. (16, 21) past the line", -1, saturn::app::tableAt(view, 16, 21));
	checkInt("2. (0, 0) no table", -1, saturn::app::tableAt(view, 0, 0));

	// 3. memoryBytes: what vramMap covers of each memory.
	checkInt("3. vdp1-vram", 0x80000, (int)saturn::app::memoryBytes(saturn::app::VIDEO_VDP1_VRAM));
	checkInt("3. vdp2-vram", 0x80000, (int)saturn::app::memoryBytes(saturn::app::VIDEO_VDP2_VRAM));
	checkInt("3. cram", 0x1000, (int)saturn::app::memoryBytes(saturn::app::VIDEO_CRAM));

	// 4. The panels, tab by tab.
	saturn::app::VideoPanelState state;
	state.view = view;
	state.haveView = true;

	// Whether any frame asked for a read: nobody presses Read in this test.
	bool asked = false;
	// Which panels a frame draws: `state`'s, or another's (section 6).
	saturn::app::VideoPanelState* drawn = &state;
	auto frame = [&]() -> bool {
		ImGui_ImplNullPlatform_NewFrame();
		ImGui_ImplNullRender_NewFrame();
		io.DisplaySize = ImVec2(WIN_W, WIN_H);
		ImGui::NewFrame();
		ImGui::SetNextWindowPos(ImVec2(0, 0));
		bool open = true;
		const bool now = saturn::app::drawVideoPanels(*drawn, fonts.mono, 1.0f, &open, true);
		asked |= now;
		ImGui::Render();
		return now;
	};

	// Keep the mouse away until the canvas is clicked.
	io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);

	for (int t = saturn::app::VIDEO_TAB_VDP1; t <= saturn::app::VIDEO_TAB_VRAM; t++)
	{
		state.tabAsked = t;
		for (int i = 0; i < 3; i++)
			frame();
		checkInt("4. tab shown", t, state.tab);
		checkInt("4. tabAsked cleared", -1, state.tabAsked);
		// The VRAM tab draws its three memories one after the other.
		if (t == saturn::app::VIDEO_TAB_VRAM)
		{
			for (int m = 0; m < saturn::app::VIDEO_MEMORY_COUNT; m++)
			{
				state.memory = m;
				frame();
				frame();
			}
		}
	}

	// 5. Back on the VDP1 tab, the canvas is drawn and its dots take a click.
	state.tabAsked = saturn::app::VIDEO_TAB_VDP1;
	for (int i = 0; i < 3; i++)
		frame();
	checkBool("5. the canvas is drawn", true, state.canvasScale > 0);

	auto click = [&](float x, float y) {
		io.AddMousePosEvent(x, y);
		frame();
		io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
		frame();
		io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
		frame();
		frame();
	};
	auto dot = [&](int bx, int by) {
		// The first whole screen point inside the bank dot: ImGui floors the mouse's position, and at a scale under 1
		// (this window's, 240 points for 256 rows) the floor of a dot's middle may be the dot before it.
		click(std::ceil(state.canvasX + bx * state.canvasScale), std::ceil(state.canvasY + by * state.canvasScale));
	};

	dot(12, 21);
	checkInt("5. a click on the line's dot selects the line", 2, state.selected);
	dot(10, 20);
	checkInt("5. a click on the polygon's dot selects the polygon", 1, state.selected);
	dot(100, 100);
	checkInt("5. a click on no dot keeps the choice", 1, state.selected);

	// 6. A view with an error: every tab draws what it has, and ImGui's asserts don't fire.
	{
		saturn::app::VideoPanelState bad;
		bad.view = saturn::app::VideoView{};
		bad.view.error = "no machine";
		bad.haveView = true;
		drawn = &bad;
		for (int t = saturn::app::VIDEO_TAB_VDP1; t <= saturn::app::VIDEO_TAB_VRAM; t++)
		{
			bad.tabAsked = t;
			for (int i = 0; i < 3; i++)
				frame();
			checkInt("6. the tab is shown with the error", t, bad.tab);
		}
		checkBool("6. no canvas without a list", true, bad.canvasScale == 0);
		drawn = &state;
	}

	// 7. Nobody pressed Read: no frame asked for one.
	checkBool("7. no read was asked", false, asked);

	ImGui_ImplNullRender_Shutdown();
	ImGui_ImplNullPlatform_Shutdown();
	ImGui::DestroyContext();

	if (g_failed)
		return 1;
	std::printf("video panels: all passed\n");
	return 0;
}
