/**
 *    Name:         heaps_panel.cpp
 *    Description:  The "Heaps" panel (ui_heaps.h, #263) on a running CoreThread, drawn on ImGui's null backends: a
 *                  row for every frame stepped, sound RAM's written bytes in them, the memories the chips read when
 *                  asked, the blocks summed by caller, and no reader on the machine once it closes. The program is a
 *                  boot ROM that writes two bytes of sound RAM. Given saturn-fullset's sdk/tests/heaps_probe, built,
 *                  and a BIOS, its heaps and the function that leaks are shown too.
 *    Version:      0.1.1
 *    Created:      26-12-2026
 *    Modified:     27-12-2026 (0.1.1: a pause adds no row; it waits for an answer, not for no question standing), 26-12-2026
 *    Author:       Sebastian Toyos
 */
#include "app/ui_heaps.h"
#include "machine/machine.h"
#include "test_discs.h"

#include <imgui.h>
#include "imgui_impl_null.h"

#include <chrono>
#include <iostream>
#include <thread>

using namespace saturn::app;
namespace fs = std::filesystem;

// The boot ROM's size, and where its program starts and its stack (SH7604 manual, table 4.4: PC and SP at power-on).
constexpr size_t ROM_BYTES = 0x80000;
constexpr uint32_t CODE_AT = 0x100;
constexpr uint32_t RESET_SP = 0x06100000;
// Sound RAM, cache-through (SCU User's Manual, figure 1.3, p. 4).
constexpr uint32_t SOUND_AT = 0x25A00000;

static int failures = 0;

static void expect(bool ok, const std::string& what)
{
	if(ok) return;
	std::cerr << "FAIL " << what << std::endl;
	failures++;
}

static bool waitFor(const std::function<bool()>& done)
{
	const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(60);
	while(!done() && std::chrono::steady_clock::now() < end) std::this_thread::sleep_for(std::chrono::milliseconds(1));
	return done();
}

int main(int argc, char** argv)
{
	const fs::path folder = fs::path(argc > 1 ? argv[1] : ".") / "heaps_panel";
	fs::remove_all(folder);
	std::vector<uint8_t> rom(ROM_BYTES, 0);
	const auto word = [&rom](uint32_t at, uint16_t v) { rom[at] = (uint8_t)(v >> 8); rom[at + 1] = (uint8_t)v; };
	word(2, CODE_AT);
	word(4, (uint16_t)(RESET_SP >> 16));
	word(CODE_AT, 0xD101);           // MOV.L @(1,PC),R1: the literal at CODE_AT + 8
	word(CODE_AT + 2, 0x2121);       // MOV.W R2,@R1
	word(CODE_AT + 4, 0xAFFE);       // BRA here
	word(CODE_AT + 6, 0x0009);       // NOP, its slot
	word(CODE_AT + 8, (uint16_t)(SOUND_AT >> 16));
	word(CODE_AT + 10, (uint16_t)SOUND_AT);
	const std::string bios = (folder / "bios.bin").string(), disc = (folder / "disc.iso").string();
	testdiscs::write(bios, rom);
	testdiscs::write(disc, testdiscs::image(testdiscs::header("T-0001G", "PANEL"), testdiscs::SECTOR_USER, true));

	ImGui::CreateContext();
	ImGuiIO& io = ImGui::GetIO();
	io.IniFilename = nullptr;
	ImGui_ImplNullPlatform_Init();
	ImGui_ImplNullRender_Init();

	CoreThread core(nullptr);
	HeapsPanelState panel;
	bool open = true;
	const auto draw = [&](CoreThread* shownCore)
	{
		ImGui_ImplNullPlatform_NewFrame();
		ImGui_ImplNullRender_NewFrame();
		io.DisplaySize = ImVec2(1280, 720);
		ImGui::NewFrame();
		drawHeapsPanel(panel, shownCore, 1.0f, &open);
		ImGui::Render();
	};
	// Draws until the rows reach `frame`.
	const auto reaches = [&](int64_t frame)
	{
		return waitFor([&] { draw(&core); return !panel.rows.empty() && panel.rows.back().frame >= frame; });
	};
	// Draws until an answer to a question asked from now on was taken. The panel asks again as it is drawn, every 100 ms:
	// a draw that takes longer always leaves one asked, so none standing is not the sign to wait for.
	const auto answered = [&]
	{
		const auto from = std::chrono::steady_clock::now();
		std::chrono::steady_clock::time_point asked{};
		return waitFor([&]
		{
			draw(&core);
			if(asked == std::chrono::steady_clock::time_point{} && panel.askedAt >= from) asked = panel.askedAt;
			return asked != std::chrono::steady_clock::time_point{} && (!panel.asked.valid() || panel.askedAt != asked);
		});
	};

	draw(nullptr);
	std::string error;
	core.startPaused();      // a pause asked for after start() comes frames late where the core thread is quick (Linux)
	expect(core.start(bios, disc, 0, true, error), "the disc starts: " + error);
	expect(!core.framesWatched(), "control: no panel drawn, no reader");

	expect(waitFor([&] { draw(&core); return !panel.rows.empty(); }), "the panel puts the reader there: " + panel.error);
	expect(core.framesWatched() && panel.rows.size() == 1 && panel.rows[0].frame == 0 && panel.rows[0].soundRam == 0
		&& panel.rows[0].video[0] == -1, "paused before the first frame: one row, nothing written, the video memories not read");
	const bool twice = answered() && answered();
	expect(twice && panel.rows.size() == 1, "still paused, no row is added: " + std::to_string(panel.rows.size()));
	for(int i = 0; i < 4; i++) core.stepFrame();
	expect(reaches(4), "the frames stepped arrive");
	bool each = panel.rows.size() == 5;
	for(size_t i = 0; each && i < panel.rows.size(); i++) each = panel.rows[i].frame == (int64_t)i;
	expect(each, "a row for every frame: " + std::to_string(panel.rows.size()));
	expect(panel.rows.back().soundRam == 2, "sound RAM's two bytes written: " + std::to_string(panel.rows.back().soundRam));

	panel.video = true;
	expect(answered(), "answered with the video memories asked");
	core.stepFrame();
	expect(reaches(5) && panel.rows.back().video[0] >= 0 && panel.rows.back().video[1] >= 0 && panel.rows.back().video[2] >= 0,
		"the next row has the video memories");

	panel.elfAsked = "no-such.elf";
	expect(waitFor([&] { draw(&core); return !panel.error.empty(); }), "control: an ELF that isn't there says why");
	expect(core.framesWatched() && !panel.rows.empty() && panel.rows.back().soundRam == 2, "and the memories go on being read");

	const std::vector<CallerUse> sums = byCaller({ { 0, 0x100, 8, 1, 4, "a" }, { 0, 0x200, 100, 1, 4, "b" }, { 0, 0x300, 16, 1, 4, "a" },
		{ 1, 0x400, 4, 0, 0, "" } });
	expect(sums.size() == 3 && sums[0].caller == "b" && sums[1].caller == "a" && sums[1].blocks == 2 && sums[1].bytes == 24
		&& sums[2].caller.empty() && sums[2].heap == 1, "the blocks are summed by caller and heap, the most bytes first");

	closeHeaps(&core, panel);
	expect(waitFor([&] { return !core.framesWatched(); }) && panel.rows.empty(), "closed, the reader is off the machine");
	core.stepFrame();
	expect(waitFor([&] { return core.frameCount() >= 6; }) && !panel.asked.valid() && panel.rows.empty(), "and nothing is read");

	expect(waitFor([&] { draw(&core); return !panel.rows.empty(); }), "open again, it reads again");
	core.stop();
	expect(!core.framesWatched(), "the run's end drops the reader");
	closeHeaps(nullptr, panel);
	draw(nullptr);

	// The probe's disc: its program's own heaps, and the block it never frees under the function that asked for it.
	if(argc > 3)
	{
		const fs::path probe = argv[2];
		CoreThread run(nullptr);
		for(const auto& cart : saturn::machine::CART_OPTIONS)
			if(std::string(cart.name) == "ram-4m") run.setCart((int)cart.type);
		HeapsPanelState shown;
		shown.elfAsked = (probe / "heaps_probe.elf").string();
		const auto step = [&]
		{
			ImGui_ImplNullPlatform_NewFrame();
			ImGui_ImplNullRender_NewFrame();
			ImGui::NewFrame();
			drawHeapsPanel(shown, &run, 1.0f, &open);
			ImGui::Render();
		};
		expect(run.start(argv[3], (probe / "heaps_probe.cue").string(), 0, true, error), "the probe starts: " + error);
		const bool leaked = waitFor([&]
		{
			step();
			for(const CallerUse& use : shown.callers)
				if(use.caller == "scene_load_leaky" && use.bytes == 12340) return true;
			return false;
		});
		expect(leaked && shown.error.empty() && !shown.rows.empty() && shown.rows.back().present[0],
			"the probe's high heap is graphed and its leak listed by function: " + shown.error);
		run.stop();
		closeHeaps(nullptr, shown);
	}

	ImGui_ImplNullRender_Shutdown();
	ImGui_ImplNullPlatform_Shutdown();
	ImGui::DestroyContext();
	if(failures) std::cerr << failures << " failed" << std::endl;
	else std::cout << "heaps panel: every check passed" << std::endl;
	return failures ? 1 : 0;
}
