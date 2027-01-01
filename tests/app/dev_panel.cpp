/**
 *    Name:         dev_panel.cpp
 *    Description:  The development layer's "Machine" panel (ui_dev.h) on ImGui's null backends, its text read back
 *                  through ImGui's own log: the rate and the sound queued ahead of the speakers beside it (#143), with
 *                  no sound device ("-") and with SDL's dummy device, which takes the samples at their own rate, so the
 *                  core is paced as in the window. The lead is then at most the frames the core waits at
 *                  (CORE_AUDIO_FRAMES_AHEAD, core_thread.cpp: three frames of 736 samples at 44,100 Hz, 50.1 ms).
 *                  The program is a boot ROM that loops. And the "Log" panel at its first size: every box inside it, and
 *                  room for LOG_LINES_SEEN lines (#92).
 *    Version:      0.1.1
 *    Created:      27-12-2026
 *    Modified:     01-01-2027 (0.1.1: the Log panel's first size, #92), 27-12-2026
 *    Author:       Sebastian Toyos
 */
#include "app/ui_dev.h"
#include "app/ui_theme.h"
#include "machine/machine.h"
#include "test_discs.h"

#include <imgui.h>
#include <imgui_internal.h>
#include "imgui_impl_null.h"

#include <chrono>
#include <cstdio>
#include <iostream>
#include <thread>

using namespace saturn::app;
namespace fs = std::filesystem;

// The boot ROM's size, and where its program starts and its stack (SH7604 manual, table 4.4: PC and SP at power-on).
constexpr size_t ROM_BYTES = 0x80000;
constexpr uint32_t CODE_AT = 0x100;
constexpr uint32_t RESET_SP = 0x06100000;
// Three frames of the SCSP's sound: 44,100 / 60 rounded up, 736 samples each.
constexpr double LEAD_MAX_MS = 3 * 736 * 1000.0 / 44100;
// What the log must show before anybody makes its panel taller: a run's first lines (chevoz's own are four).
constexpr int LOG_LINES_SEEN = 5;

static int failures = 0;

static void expect(bool ok, const std::string& what)
{
	if(ok) return;
	std::cerr << "FAIL " << what << std::endl;
	failures++;
}

static std::string copied;

// One frame of the interface; its text, as ImGui logs it.
static std::string draw(App& app)
{
	ImGui_ImplNullPlatform_NewFrame();
	ImGui_ImplNullRender_NewFrame();
	ImGui::GetIO().DisplaySize = ImVec2(1280, 720);
	ImGui::NewFrame();
	copied.clear();
	ImGui::LogToClipboard();
	drawDevLayer(app);
	ImGui::LogFinish();
	ImGui::Render();
	return copied;
}

// The line of `text` with `label` in it, or nothing.
static std::string lineOf(const std::string& text, const std::string& label)
{
	const size_t at = text.find(label);
	if(at == std::string::npos) return std::string();
	const size_t from = text.rfind('\n', at), to = text.find('\n', at);
	return text.substr(from == std::string::npos ? 0 : from + 1, to - (from == std::string::npos ? 0 : from + 1));
}

int main(int argc, char** argv)
{
	const fs::path folder = fs::path(argc > 1 ? argv[1] : ".") / "dev_panel";
	fs::remove_all(folder);
	std::vector<uint8_t> rom(ROM_BYTES, 0);
	const auto word = [&rom](uint32_t at, uint16_t v) { rom[at] = (uint8_t)(v >> 8); rom[at + 1] = (uint8_t)v; };
	word(2, CODE_AT);
	word(4, (uint16_t)(RESET_SP >> 16));
	word(CODE_AT, 0xAFFE);           // BRA here
	word(CODE_AT + 2, 0x0009);       // NOP, its slot
	const std::string bios = (folder / "bios.bin").string(), disc = (folder / "disc.iso").string();
	testdiscs::write(bios, rom);
	testdiscs::write(disc, testdiscs::image(testdiscs::header("T-0001G", "PANEL"), testdiscs::SECTOR_USER, true));

	SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");
	if(!SDL_Init(SDL_INIT_AUDIO)) { std::cerr << "FAIL SDL audio: " << SDL_GetError() << std::endl; return 1; }

	ImGui::CreateContext();
	ImGuiIO& io = ImGui::GetIO();
	io.IniFilename = nullptr;
	ImGui_ImplNullPlatform_Init();
	ImGui_ImplNullRender_Init();
	ImGui::GetPlatformIO().Platform_SetClipboardTextFn = [](ImGuiContext*, const char* text) { copied = text; };

	App app;
	app.devVisible = true;
	app.fonts = theme::loadFonts(1.0f);
	theme::apply(1.0f);

	expect(draw(app).find("No disc running.") != std::string::npos, "control: with no run, the panel says so");

	{
		draw(app);
		const ImGuiWindow* log = ImGui::FindWindowByName("Log");
		const ImGuiWindow* lines = nullptr;
		for(const ImGuiWindow* w : ImGui::GetCurrentContext()->Windows) if(log && w->ParentWindow == log) lines = w;
		expect(log != nullptr && lines != nullptr, "the Log panel and its lines are drawn");
		if(log && lines)
		{
			expect(log->ScrollMax.x <= 0, "every box of the log is inside its panel: " + std::to_string(log->ScrollMax.x) + " points out");
			const float line = app.fonts.mono->LegacySize + ImGui::GetStyle().ItemSpacing.y;
			const float room = lines->InnerRect.GetHeight();
			std::cout << "log: room for " << room / line << " lines" << std::endl;
			expect(room >= LOG_LINES_SEEN * line, "the log opens with room for its lines: " + std::to_string(room / line));
		}
	}

	std::string error;
	{
		CoreThread core(nullptr);
		app.core = &core;
		expect(core.start(bios, disc, 0, true, error), "the disc starts: " + error);
		draw(app);
		const std::string text = draw(app);
		const std::string lead = lineOf(text, "audio lead");
		expect(!lineOf(text, "fps").empty() && !lead.empty() && lead.find('-') != std::string::npos && lead.find("ms") == std::string::npos,
			"no sound device: the rate, and a dash for the lead: " + text);
		app.core = nullptr;
	}

	const SDL_AudioSpec spec{ SDL_AUDIO_F32, 2, 44100 };
	SDL_AudioStream* sound = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
	expect(sound != nullptr && SDL_ResumeAudioStreamDevice(sound), std::string("the dummy device opens: ") + SDL_GetError());
	if(sound)
	{
		CoreThread core(sound);
		app.core = &core;
		expect(core.start(bios, disc, 0, false, error), "the disc starts paced: " + error);
		// The first figure comes after a second of the run.
		const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(60);
		while(core.audioLeadMs() < 0.0 && std::chrono::steady_clock::now() < end)
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		core.setPaused(true);
		// A paused run keeps its last figures: what is drawn is what the core says.
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		draw(app);
		const std::string text = draw(app);
		const std::string lead = lineOf(text, "audio lead");
		const double ms = core.audioLeadMs();
		char wanted[64];
		std::snprintf(wanted, sizeof wanted, "%.1f ms, %lld dry", ms, (long long)core.audioDryCount());
		expect(ms >= 0.0 && ms <= LEAD_MAX_MS, "the lead is between none and three frames of sound: " + std::to_string(ms));
		expect(lead.find(wanted) != std::string::npos, std::string("the panel shows \"") + wanted + "\" beside the rate: " + text);
		app.core = nullptr;
		core.stop();
		SDL_DestroyAudioStream(sound);
	}

	ImGui_ImplNullRender_Shutdown();
	ImGui_ImplNullPlatform_Shutdown();
	ImGui::DestroyContext();
	SDL_Quit();
	if(failures) return 1;
	std::cout << "PASS" << std::endl;
	return 0;
}
