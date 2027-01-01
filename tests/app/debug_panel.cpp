/**
 *    Name:         debug_panel.cpp
 *    Description:  The "Debugger" panel (ui_debug.h, #92) on a running CoreThread: each action asked of the machine
 *                  and what the panel then shows, with the panel drawn on ImGui's null backends around them.
 *    Version:      0.1.1
 *    Created:      26-12-2026
 *    Modified:     01-01-2027 (0.1.1: what another face does inside a frame is followed, #92), 26-12-2026
 *    Author:       Sebastian Toyos
 */
#include "app/ui_debug.h"
#include "test_discs.h"

#include <imgui.h>
#include "imgui_impl_null.h"

#include <chrono>
#include <cstring>
#include <functional>
#include <iostream>
#include <thread>

using namespace saturn::app;
namespace debug = saturn::debug;
namespace fs = std::filesystem;

// The boot ROM's size, and where its program starts and its stack (SH7604 manual, table 4.4: PC and SP at power-on).
constexpr size_t ROM_BYTES = 0x80000;
constexpr uint32_t CODE_AT = 0x100;
constexpr uint32_t RESET_SP = 0x06100000;

static int failures = 0;

static void expect(bool ok, const std::string& what)
{
	if(ok) return;
	std::cerr << "FAIL " << what << std::endl;
	failures++;
}

int main(int argc, char** argv)
{
	const fs::path folder = fs::path(argc > 1 ? argv[1] : ".") / "debug_panel";
	fs::remove_all(folder);
	std::vector<uint8_t> rom(ROM_BYTES, 0);
	const auto word = [&rom](uint32_t at, uint16_t v) { rom[at] = (uint8_t)(v >> 8); rom[at + 1] = (uint8_t)v; };
	word(2, CODE_AT);
	word(4, (uint16_t)(RESET_SP >> 16));
	word(CODE_AT, 0x0009);           // NOP
	word(CODE_AT + 2, 0xAFFD);       // BRA CODE_AT
	word(CODE_AT + 4, 0x0009);       // NOP, its slot
	const std::string bios = (folder / "bios.bin").string(), disc = (folder / "disc.iso").string();
	testdiscs::write(bios, rom);
	testdiscs::write(disc, testdiscs::image(testdiscs::header("T-0001G", "PANEL"), testdiscs::SECTOR_USER, true));

	ImGui::CreateContext();
	ImGuiIO& io = ImGui::GetIO();
	io.IniFilename = nullptr;
	ImGui_ImplNullPlatform_Init();
	ImGui_ImplNullRender_Init();

	CoreThread core(nullptr);
	DebugPanelState panel;
	bool open = true;
	const auto draw = [&](CoreThread* shownCore)
	{
		ImGui_ImplNullPlatform_NewFrame();
		ImGui_ImplNullRender_NewFrame();
		io.DisplaySize = ImVec2(1280, 720);
		ImGui::NewFrame();
		drawDebugPanel(panel, shownCore, ImGui::GetFont(), 1.0f, &open);
		ImGui::Render();
	};
	// Draws until the answer asked for is shown.
	const auto answered = [&]
	{
		const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(60);
		while(panel.asked.valid() && std::chrono::steady_clock::now() < end)
		{
			draw(&core);
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		return !panel.asked.valid() && panel.have;
	};
	const auto does = [&](DebugAction action, uint32_t value = 0)
	{
		return askDebug(core, panel, action, value) && answered();
	};

	draw(nullptr);
	std::string error;
	expect(core.start(bios, disc, 0, true, error), "the disc starts: " + error);
	core.setPaused(true);

	expect(does(DebugAction::StepFrame) && panel.shown.error.empty() && !panel.shown.held, "a frame is stepped: " + panel.shown.error);
	const std::vector<uint64_t>& master = panel.shown.registers[0];
	expect(master.size() == 23 && master[16] >= CODE_AT && master[16] <= CODE_AT + 4, "the master's registers, PC in the loop");
	expect(does(DebugAction::AddBreak, CODE_AT) && panel.shown.breakpoints.size() == 1, "a breakpoint is listed");
	core.setPaused(false);
	const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(60);
	while(!core.heldInFrame() && std::chrono::steady_clock::now() < end) std::this_thread::sleep_for(std::chrono::milliseconds(1));
	draw(&core);
	expect(answered() && panel.shown.held && panel.shown.registers[0][16] == CODE_AT && panel.shown.breakpoints[0].hits == 1
		&& panel.shown.stop.find("breakpoint, master") == 0, "stopped at it, the panel reads it by itself: " + panel.shown.stop);
	expect(does(DebugAction::Remove, (uint32_t)panel.shown.breakpoints[0].id) && panel.shown.breakpoints.empty(), "it is removed");
	expect(does(DebugAction::StepInstruction) && panel.shown.registers[0][16] == CODE_AT + 2 && panel.shown.stop.find("step") == 0,
		"one instruction: " + panel.shown.stop);
	expect(does(DebugAction::StepLine) && panel.shown.held && panel.shown.stop.find("line") == 0, "one line: " + panel.shown.stop);
	// Another face (the MCP hands CoreThread::call its closures too) steps and writes inside the same frame: the panel
	// follows with nobody asking it to.
	{
		draw(&core);
		expect(!panel.asked.valid() && !debugMoved(core, panel), "control: with nothing asked, the panel doesn't read again");
		uint64_t before = 0, after = 0;
		core.call([&](debug::Session& session)
		{
			before = debug::readRegisters(debug::Cpu::Master).pc;
			session.step(debug::Processor::Master);
			after = debug::readRegisters(debug::Cpu::Master).pc;
		}).get();
		const int64_t frame = core.frameCount();
		draw(&core);
		expect(answered() && after != before && panel.shown.registers[0][16] == after && core.frameCount() == frame,
			"another face's step, in the same frame, is shown: " + panel.shown.stop);
		core.call([](debug::Session&) { debug::writeRegister(debug::Processor::Master, 3, 0x12345678); }).get();
		draw(&core);
		expect(answered() && panel.shown.registers[0][3] == 0x12345678, "and a register it writes");
		draw(&core);
		expect(!panel.asked.valid(), "control: the panel's own read isn't taken for another's");
	}
	std::strcpy(panel.memoryAt, "00000100");
	expect(does(DebugAction::Read) && panel.shown.memory.size() == DEBUG_MEMORY_BYTES && panel.shown.memory[1] == 0x09 && panel.shown.memory[2] == 0xAF,
		"the memory at the address: " + panel.shown.error);
	std::strcpy(panel.memoryAt, "FFFF0000");
	expect(does(DebugAction::Read) && panel.shown.memory.empty() && !panel.shown.error.empty(), "control: a range that can't be read says why");
	expect(does(DebugAction::AddWatch, 0x06000000) && panel.shown.watchpoints.size() == 1, "a watchpoint is listed");
	// The code around the PC and the trace, over this test's own ROM.
	expect(does(DebugAction::Read) && panel.shown.code.size() == 16 && !panel.shown.trace.empty(), "the code and the trace are listed");
	bool nop = false;
	for(const auto& line : panel.shown.code) nop |= line.pc == CODE_AT + 2 && line.code.text == "bra 0x00000100";
	expect(nop, "the loop's branch is in it");
	std::strcpy(panel.stopAt, "7");
	std::strcpy(panel.watchValue, "5A");
	expect(does(DebugAction::AddWatch, 0x06000010) && panel.shown.watchpoints.size() == 2 && panel.shown.watchpoints[1].condition.set
		&& panel.shown.watchpoints[1].condition.value == 0x5A && panel.shown.watchpoints[1].nth == 7, "a watchpoint with a value, from its 7th hit");
	expect(panel.shown.alerts.empty(), "a run with no watch lists no alert");
	std::strcpy(panel.elf, "no-such.elf");
	expect(does(DebugAction::LoadElf) && !panel.shown.symbols && !panel.shown.error.empty(), "control: an ELF that isn't there says why");
	panel.processor = 2;    // the 68000, before SNDON
	draw(&core);
	core.stop();
	draw(nullptr);
	expect(!askDebug(core, panel, DebugAction::Read) || (answered() && !panel.shown.error.empty()), "with the game closed, it says so");

	ImGui_ImplNullRender_Shutdown();
	ImGui_ImplNullPlatform_Shutdown();
	ImGui::DestroyContext();
	if(failures) std::cerr << failures << " failed" << std::endl;
	else std::cout << "debug panel: every check passed" << std::endl;
	return failures ? 1 : 0;
}
