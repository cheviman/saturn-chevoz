/**
 *    Name:         core_thread.cpp
 *    Description:  The machine's thread without a window, a game or a Sega BIOS (#91, #130): a disc made by the test
 *                  (test_discs.h) and a boot ROM whose program only loops. A state of an earlier frame, once loaded,
 *                  is handed over to the window, and so are the frames after it; a disc started after another hands
 *                  its frames over too; a save asked for as a game closes isn't made by the next game. A file that is
 *                  no disc is refused with the reason (#233). The video viewers' read (#262) is made between two frames,
 *                  and a run read before every frame ends in the state of one nobody looked at. The VDP2's layer switches
 *                  (#92) change the picture and not the state, and recompose a paused frame, and a program's SCI
 *                  lines reach the run's log with their source. A frame somebody else draws (#383) reaches the window
 *                  as that picture, and its pixels are the processor's where they are needed.
 *    Version:      0.1.5
 *    Created:      29-11-2026
 *    Modified:     31-12-2026 (0.1.5: frames drawn by the GPU, #383), 27-12-2026 (0.1.4: a pause is told by the core's own answer), 26-12-2026 (0.1.3: the layer switches, #92), 21-12-2026 (0.1.2: the video viewers' read, #262)
 *    Author:       Sebastian Toyos
 */

#include "app/core_thread.h"
#include "app/mcp_window.h"
#include "app/log_file.h"
#include "app/state_slots.h"
#include "debug/debugger.h"
#include "debug/event_watch.h"
#include "machine/machine.h"
#include "test_discs.h"
#include "vdp2_gpu/gpu_composer.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <functional>
#include <iostream>
#include <cstdlib>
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

// A boot ROM that waits on SMPC's SF (20100063), which stays as nothing was sent: mov.l @(disp,pc),r1 then
// mov.b @r1,r0 in a loop (SH7604 hardware manual, the two MOVs and BRA).
static std::vector<uint8_t> waitingRom()
{
	std::vector<uint8_t> rom = bootRom();
	const uint16_t code[] = { 0xD101, 0x6010, 0xAFFD, NOP };
	for(size_t i = 0; i < 4; i++)
	{
		rom[CODE_AT + i * 2] = static_cast<uint8_t>(code[i] >> 8);
		rom[CODE_AT + i * 2 + 1] = static_cast<uint8_t>(code[i]);
	}
	const uint8_t literal[] = { 0x20, 0x10, 0x00, 0x63 };
	for(size_t i = 0; i < 4; i++) rom[CODE_AT + 8 + i] = literal[i];
	return rom;
}

// Runs some frames, pauses and takes the last one: its number, or -1.
static int64_t runAndPause(CoreThread& core, Frame& shown)
{
	if(!waitFor([&core] { return core.frameCount() >= STEPS; })) return -1;
	core.setPaused(true);
	// The frame being run when the pause came ends after it. The video viewers' read is served between two frames, with
	// the one before composed and counted: asked for once paused, its answer says that no frame is left to come. (A count
	// standing still for 50 ms said it before, and on a loaded machine a frame takes longer.)
	core.requestVideo();
	VideoView between;
	if(!waitFor([&core, &between] { return core.takeVideo(between); })) return -1;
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

	// The development layer's layer switches (#92): NBG0 as a 16-color bitmap of dot 1, red, over a blue back screen
	// (ST-058-R2: BGON, CHCTLA's N0BMEN, PRINA, the cycle patterns' code 4 for NBG0's bitmap, BKTA). Off, the back
	// screen shows; the run ends in the same state either way, the switches being the window's.
	{
		const auto screen = []
		{
			using saturn::machine::bus;
			bus.writeWord(0x25F80000, 0x8000);                                    // TVMD: the display on
			for(uint32_t at = 0x25F80010; at < 0x25F80020; at += 2) bus.writeWord(at, 0x4444);
			bus.writeWord(0x25F80028, 0x0002);                                    // CHCTLA: NBG0 bitmap, 512x256
			bus.writeWord(0x25F800F8, 0x0007);                                    // PRINA: NBG0's priority
			bus.writeWord(0x25F800AC, 0x0002);                                    // BKTA: VRAM 0x40000
			bus.writeWord(0x25F800AE, 0x0000);
			bus.writeWord(0x25E40000, 0x7C00);                                    // the back screen, blue
			for(uint32_t at = 0x25E00000; at < 0x25E20000; at += 2) bus.writeWord(at, 0x1111);
			bus.writeWord(0x25F00002, 0x001F);                                    // color 1, red
			bus.writeWord(0x25F80020, 0x0001);                                    // BGON: NBG0
		};
		const auto run = [&](unsigned off, const std::string& path, Frame& picture) -> std::vector<uint8_t>
		{
			core.loadState(slot);
			if(!(waitFor([&] { return core.takeStateResult(ok, message); }) && ok)) return {};
			// The machine is written first, the switches set after: a switch makes the core thread compose the frame in
			// hand, and composing by lines (#339) puts each run of lines' registers in the bank and then puts back the
			// ones it found, over what another thread wrote meanwhile. Only the core thread writes the machine in the
			// window.
			screen();   // the core thread is paused with nothing asked of it
			core.setLayersOff(off);
			for(int i = 0; i < STEPS; i++)
			{
				const int64_t before = core.frameCount();
				core.stepFrame();
				if(!waitFor([&core, before] { return core.frameCount() == before + 1; })) return {};
			}
			core.takeFrame(picture);
			// A state holds the frame's picture too: the switches go back on and the frame in hand is composed again, so
			// what is left to differ is the machine's.
			if(off)
			{
				Frame redrawn = picture;
				core.setLayersOff(0);
				if(!waitFor([&] { return core.takeFrame(redrawn); }) || redrawn.number != picture.number) return {};
			}
			core.saveState(path, 2);
			if(!(waitFor([&] { return core.takeStateResult(ok, message); }) && ok)) return {};
			std::vector<uint8_t> state;
			std::string readError;
			if(!readStateSlotState(path, state, readError)) return {};
			return state;
		};
		const auto colour = [](const Frame& f) { return f.rgba.size() < 4 ? -1 : (f.rgba[0] > 200) * 4 + (f.rgba[1] > 200) * 2 + (f.rgba[2] > 200); };
		Frame on, off, again;
		const std::vector<uint8_t> shownState = run(0, (folder / "layers_on.state").string(), on);
		const std::vector<uint8_t> hiddenState = run(63, (folder / "layers_off.state").string(), off);
		expect(colour(on) == 4, "every switch on, NBG0's red (" + std::to_string(colour(on)) + ")");
		expect(colour(off) == 1, "every switch off, the back screen's blue (" + std::to_string(colour(off)) + ")");
		expect(!shownState.empty() && shownState == hiddenState, "the run with the layers off ends in the state of the one with them on");
		// Paused, a switch composes the frame in hand again, with no frame run.
		core.takeFrame(again);   // the newest so far: only a later one counts
		core.setLayersOff(63);
		expect(waitFor([&] { return core.takeFrame(again); }) && again.number == off.number && colour(again) == 1,
			"paused, the switches off take the red out of frame " + std::to_string(off.number));
		core.setLayersOff(0);
		expect(waitFor([&] { return core.takeFrame(again); }) && again.number == off.number && colour(again) == 4,
			"paused, the switches back on show the red again at frame " + std::to_string(off.number));
		// The VDP1's switches: a green polygon over the whole screen (ST-013-R3: the clipping, local and polygon tables,
		// PTMR 2 draws each frame; SPCTL bit 5 and PRISA put its RGB dots in front). Without textures and fill only its
		// white edges are left, the machine running the same.
		const auto polygon = []
		{
			using saturn::machine::bus;
			const uint16_t tables[4][12] = { { 0x0009, 0, 0, 0, 0, 0, 0, 0, 0, 0, 319, 223 }, { 0x000A },
				{ 0x0004, 0, 0x00C0, 0x83E0, 0, 0, 0, 0, 319, 0, 319, 223 }, { 0x8000 } };
			for(int t = 0; t < 4; t++)
				for(int w = 0; w < 12; w++) bus.writeWord(0x25C00000 + t * 32 + w * 2, tables[t][w]);
			for(int w = 12; w < 16; w++) bus.writeWord(0x25C00040 + w * 2, w == 13 ? 223 : 0);     // the polygon's D
			bus.writeWord(0x25D00006, 0);
			bus.writeWord(0x25D00008, 0);
			bus.writeWord(0x25D0000A, (320 / 8) << 9 | 223);
			bus.writeWord(0x25D00004, 2);
			bus.writeWord(0x25F800E0, 0x0020);
			bus.writeWord(0x25F800F0, 0x0007);
		};
		const auto drawn = [&](unsigned without, const std::string& path, Frame& picture) -> std::vector<uint8_t>
		{
			core.loadState(slot);
			if(!(waitFor([&] { return core.takeStateResult(ok, message); }) && ok)) return {};
			screen();
			polygon();
			core.setVdp1Off(without);
			for(int i = 0; i < 3; i++)
			{
				const int64_t before = core.frameCount();
				core.stepFrame();
				if(!waitFor([&core, before] { return core.frameCount() == before + 1; })) return {};
			}
			core.takeFrame(picture);
			if(without)
			{
				Frame redrawn = picture;
				core.setVdp1Off(0);
				if(!waitFor([&] { return core.takeFrame(redrawn); })) return {};
			}
			core.saveState(path, 2);
			if(!(waitFor([&] { return core.takeStateResult(ok, message); }) && ok)) return {};
			std::vector<uint8_t> state;
			std::string readError;
			if(!readStateSlotState(path, state, readError)) return {};
			return state;
		};
		Frame filled, wire;
		const std::vector<uint8_t> filledState = drawn(0, (folder / "vdp1_on.state").string(), filled);
		const std::vector<uint8_t> wireState = drawn(1, (folder / "vdp1_wire.state").string(), wire);
		const auto middle = [](const Frame& f) { const size_t at = (static_cast<size_t>(f.height) / 2 * f.width + f.width / 2) * 4;
			return f.rgba.size() <= at ? -1 : (f.rgba[at] > 200) * 4 + (f.rgba[at + 1] > 200) * 2 + (f.rgba[at + 2] > 200); };
		expect(middle(filled) == 2 && colour(filled) == 2, "the polygon fills the screen (" + std::to_string(middle(filled)) + ")");
		expect(middle(wire) == 4 && colour(wire) == 7, "without textures its white edges alone are over NBG0's red (" +
			std::to_string(middle(wire)) + " " + std::to_string(colour(wire)) + ")");
		expect(!filledState.empty() && filledState == wireState, "the run with the VDP1's switch off ends in the state of the one with it on");
	}

	// The run's log (#92): a program's SCI lines come with their source. The master's SCI is set as a program sets it,
	// at 9600 bit/s 8N1 (SH7604 manual, 13.2 and table 13.3): TE, then each character into TDR and TDRE cleared.
	{
		LogFile log;
		expect(log.open(folder.string(), error), "a log opens: " + error);
		core.loadState(slot);
		expect(waitFor([&] { return core.takeStateResult(ok, message); }) && ok, "the state is loaded: " + message);
		saturn::Sh2& master = *saturn::machine::cpu;
		master.writeByte(0xFFFFFE01, 22);     // BRR
		master.writeByte(0xFFFFFE02, 0x20);   // SCR: TE
		// Lines as sdk/tests/log sends them (cheviman/saturn-fullset#26), with what a face could change on the way.
		const std::string said[] = { "error: level 1", "warn: \"q\" \\ 100% %s", "info: a\ttab caf\xC3\xA9" };
		for(const char c : said[0] + "\n" + said[1] + "\n" + said[2] + "\n")
		{
			master.writeByte(0xFFFFFE03, static_cast<uint8_t>(c));
			master.writeByte(0xFFFFFE04, master.readByte(0xFFFFFE04) & ~0x80);
			const int64_t before = core.frameCount();
			core.stepFrame();
			expect(waitFor([&core, before] { return core.frameCount() == before + 1; }), "a frame sends the character");
		}
		std::cerr << "a test's error" << std::endl;
		std::string sci, errors;
		for(const LogLine& line : log.linesAfter(0))
		{
			if(line.source == "sci master" && line.level == LogLevel::INFO) sci += line.text + "|";
			if(line.level == LogLevel::ERROR) errors += line.source + ": " + line.text + "|";
		}
		log.close();
		// The panel draws these lines; the file has each after its time, byte for byte.
		std::ifstream written(folder / "logs" / "chevoz.log", std::ios::binary);
		const std::string file((std::istreambuf_iterator<char>(written)), std::istreambuf_iterator<char>());
		size_t from = 0;
		for(const std::string& text : said)
		{
			const size_t at = sci.find(": " + text + "|", from);
			expect(at != std::string::npos, "the panel has the master's line " + text + " (" + sci + ")");
			if(at == std::string::npos) break;
			const size_t start = sci.rfind("sci master f=", at);
			const std::string line = sci.substr(start, at + 2 + text.size() - start);
			expect(file.find(" " + line + "\n") != std::string::npos || file.find(" " + line + "\r\n") != std::string::npos,
				"and the log file the same bytes: " + line);
			from = at + 1;
		}
		expect(errors == "chevoz: a test's error|", "std::cerr's line is an error of the emulator's (" + errors + ")");
	}

	// The debugging core on the window's machine (#92, piece 2): a panel's or the MCP's closures on the core thread,
	// debug::Session's breakpoints, steps and runs through the window's own frames. The boot ROM loops at CODE_AT.
	{
		constexpr int K = 4;
		const auto ask = [&](const std::function<void(saturn::debug::Session&)>& what) -> std::string
		{
			try { core.call(what).get(); }
			catch(const std::exception& e) { return e.what(); }
			return "";
		};
		const auto stateNow = [&](const std::string& path) -> std::vector<uint8_t>
		{
			core.saveState(path, 2);
			std::vector<uint8_t> state;
			std::string readError;
			if(!(waitFor([&] { return core.takeStateResult(ok, message); }) && ok) || !readStateSlotState(path, state, readError)) return {};
			return state;
		};
		const auto load = [&]
		{
			core.loadState(slot);
			return waitFor([&] { return core.takeStateResult(ok, message); }) && ok;
		};
		// The control: K frames from the slot with no debugger.
		expect(load(), "the state is loaded: " + message);
		const int64_t from = core.frameCount();
		for(int i = 0; i < K; i++)
		{
			const int64_t before = core.frameCount();
			core.stepFrame();
			expect(waitFor([&core, before] { return core.frameCount() == before + 1; }), "a frame runs");
		}
		const std::vector<uint8_t> plain = stateNow((folder / "plain2.state").string());

		expect(load(), "the state is loaded again: " + message);
		int point = 0;
		std::string said = ask([&](saturn::debug::Session& s) { point = s.addBreakpoint(saturn::debug::Processor::Master, CODE_AT); });
		expect(said.empty() && point > 0, "a breakpoint is set on the window's machine: " + said);
		core.setPaused(false);
		expect(waitFor([&core] { return core.heldInFrame(); }) && core.paused() && core.frameCount() == from,
			"running, it stops at the breakpoint inside the next frame, the window paused");
		uint32_t pc = 0;
		bool held = false;
		said = ask([&](saturn::debug::Session& s) { pc = saturn::debug::readRegisters(saturn::debug::Cpu::Master).pc; held = s.inFrame() && s.paused(); });
		expect(said.empty() && pc == CODE_AT && held, "the registers are read where it stopped (pc " + std::to_string(pc) + ") " + said);
		core.saveState((folder / "held.state").string(), 2);
		expect(waitFor([&] { return core.takeStateResult(ok, message); }) && !ok && message.find("inside a frame") != std::string::npos,
			"a state isn't saved inside a frame: " + message);
		said = ask([&](saturn::debug::Session& s) { s.removeBreakpoint(point); s.step(saturn::debug::Processor::Master); });
		expect(said.empty() && core.heldInFrame(), "one instruction is stepped: " + said);
		said = ask([&](saturn::debug::Session& s) { s.stepLine(); });
		expect(said.empty() && core.heldInFrame() && core.frameCount() == from, "one line is stepped: " + said);
		said = ask([&](saturn::debug::Session& s) { s.run(K); });
		expect(said.empty() && !core.heldInFrame() && core.paused() && waitFor([&] { return core.frameCount() == from + K; }),
			"run " + std::to_string(K) + " ends the held frame and the rest, the window's own count: " + std::to_string(core.frameCount() - from) + " " + said);
		const std::vector<uint8_t> debugged = stateNow((folder / "debugged.state").string());
		expect(!plain.empty() && plain == debugged, "and the machine is the one of the run no debugger touched");
		said = ask([](saturn::debug::Session& s) { saturn::debug::LoadOptions o; s.load(o); });
		expect(said.find("window's machine") != std::string::npos, "control: the Session doesn't build the window's machine anew: " + said);
		// Held at a breakpoint as the game closes: the frame runs to its end and the next game starts.
		ask([&](saturn::debug::Session& s) { s.addBreakpoint(saturn::debug::Processor::Master, CODE_AT); });
		core.setPaused(false);
		expect(waitFor([&core] { return core.heldInFrame(); }), "held again");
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

	// The MCP against the playing window (#92): the server's tools on the CoreThread's machine, polled as the
	// interface's loop polls it, load started the way the window starts a disc.
	{
		std::vector<std::string> answers;
		std::string asked;
		McpWindow mcp([&](const std::string& line) { answers.push_back(line); }, [&](const std::string& disc) { asked = disc; });
		mcp.setFiles(folder);
		int id = 0;
		const auto tool = [&](const std::string& name, const std::string& args = "{}") -> std::string
		{
			const size_t before = answers.size();
			mcp.push("{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(++id) + ",\"method\":\"tools/call\",\"params\":{\"name\":\"" + name + "\",\"arguments\":" + args + "}}");
			waitFor([&]
			{
				mcp.poll(core);
				if(!asked.empty())
				{
					core.stop();
					core.start(bios, asked, 0, true, error);
					asked.clear();
				}
				return answers.size() > before;
			});
			return answers.size() > before ? answers.back() : std::string();
		};
		const auto has = [](const std::string& answer, const std::string& part) { return answer.find(part) != std::string::npos; };
		const auto good = [&](const std::string& answer) { return !answer.empty() && !has(answer, "\"isError\":true") && !has(answer, "\"error\":{"); };

		std::string a = tool("status");
		expect(has(a, "loaded\\\":false"), "with no game, status says nothing is loaded: " + a);
		// What the disc's cue names is held to the folder too: through a link out of it, refused by the window's loader.
		{
			const fs::path held = folder / "held", away = folder / "away";
			std::error_code made;
			fs::remove_all(held, made);
			fs::create_directories(held, made);
			testdiscs::write(away / "track.iso", testdiscs::image(testdiscs::header("T-0009G", "AWAY"), testdiscs::SECTOR_USER, true));
			testdiscs::writeText(held / "play.cue", "FILE \"sub/track.iso\" BINARY\r\n  TRACK 01 MODE1/2048\r\n    INDEX 01 00:00:00\r\n");
#ifdef _WIN32
			const std::string junction = "mklink /J \"" + (held / "sub").string() + "\" \"" + away.string() + "\" >nul";
			expect(std::system(junction.c_str()) == 0, "a junction is made");
#else
			fs::create_directory_symlink(away, held / "sub", made);
#endif
			std::string out = tool("load", "{\"disc\":\"held/play.cue\"}");
			expect(has(out, "a link is on the way") && has(out, "track.iso") && !core.started(), "a cue's FILE through a link isn't opened: " + out);
			fs::remove(held / "sub", made);
		}
		a = tool("load", "{\"disc\":\"../outside.cue\"}");
		expect(has(a, "isn't taken") && asked.empty() && !core.started(), "a disc outside the files folder isn't given to the window: " + a);
		std::string disc;
		for(const char c : second) disc += c == '\\' ? std::string("/") : std::string(1, c);
		a = tool("load", "{\"disc\":\"" + disc + "\"}");
		expect(good(a) && has(a, "paused\\\":true") && core.paused() && core.frameCount() == 0, "load starts the disc in the window, paused before the first frame: " + a);
		a = tool("step");
		expect(good(a) && waitFor([&core] { return core.frameCount() == 1; }) && core.takeFrame(shown), "step runs one frame, and the window has it: " + a);
		a = tool("add_breakpoint", "{\"cpu\":\"master\",\"address\":\"00000100\"}");
		expect(good(a), "a breakpoint on the master: " + a);
		a = tool("resume");
		expect(good(a) && waitFor([&core] { return core.heldInFrame(); }) && core.paused(), "resumed, the window's run stops at it: " + a);
		a = tool("registers", "{\"cpu\":\"master\"}");
		expect(good(a) && has(a, "00000100"), "the registers there: " + a);
		a = tool("write_memory", "{\"address\":\"06000000\",\"hex\":\"a5\"}");
		expect(good(a), "a byte is written in work RAM: " + a);
		a = tool("read_memory", "{\"address\":\"06000000\",\"length\":1}");
		expect(good(a) && has(a, "a5"), "and read back: " + a);
		a = tool("screenshot");
		expect(has(a, "\"isError\":true") && has(a, "holds the frame"), "control: no screenshot inside a held frame, as the headless says: " + a);
		a = tool("disassemble", "{\"address\":\"00000100\",\"count\":1}");
		expect(good(a) && has(a, "bra 0x00000100"), "the code at the PC: " + a);
		a = tool("trace");
		expect(good(a) && has(a, "bra 0x00000100"), "the trace: " + a.substr(0, 160));
		a = tool("log");
		expect(good(a) && has(a, "lines"), "the log: " + a.substr(0, 120));
		a = tool("remove_point", "{\"id\":1}");
		a = tool("run", "{\"frames\":3}");
		expect(good(a) && !core.heldInFrame() && waitFor([&core] { return core.frameCount() == 4; }), "run ends the frame and runs on: " + a);
		a = tool("screenshot");
		expect(good(a) && has(a, "png"), "a screenshot between two frames: " + a.substr(0, 200));
		a = tool("load", "{\"disc\":\"" + disc + "\",\"bios\":\"x\"}");
		expect(has(a, "disc alone"), "control: load takes no BIOS from the client: " + a);
		a = tool("step_back");
		expect(has(a, "\"isError\":true") && has(a, "window's machine"), "control: no step back on the window's machine: " + a);
		core.stop();
		a = tool("registers");
		expect(!a.empty(), "with the game closed, the server still answers: " + a.substr(0, 160));
	}

	// A watched run (#8): the alerts of the window's machine, from its first frame, with no client; the machine ends
	// as one nobody watched. The control is the same run unwatched, which has no debugger attached for it.
	{
		const std::string waiting = (folder / "waiting.bin").string();
		testdiscs::write(waiting, waitingRom());
		saturn::debug::EventWatch::Options options;
		options.waitFrames = 3;
		saturn::debug::EventWatch watch(options);
		std::string ends[2], hashes[2];
		for(int watched = 0; watched < 2; watched++)
		{
			core.setEventWatch(watched ? &watch : nullptr);
			expect(core.start(waiting, first, 10, true, error), "the waiting ROM starts: " + error);
			expect(waitFor([&core] { return core.finished(); }), "its frames run");
			core.stop();
			ends[watched] = core.endState();
			for(const auto& frame : core.frameHashes()) hashes[watched] += std::to_string(frame.number) + ":" + std::to_string(frame.hash) + " ";
			expect(watch.events().size() == static_cast<size_t>(watched),
				watched ? "the wait is told" : "control: an unwatched run tells nothing");
		}
		expect(!watch.events().empty() && watch.events()[0].kind == "stuck-wait" && watch.events()[0].address == 0x20100063,
			"and it is SF's, on the window's machine");
		expect(ends[0] == ends[1] && hashes[0] == hashes[1] && !hashes[0].empty(), "watched or not, the same frames and end state");
		core.setEventWatch(nullptr);
	}

	// Frames the GPU draws (#383), with a drawer that has none: the picture it gives is what the window takes, with no
	// pixels; a state saved then has its thumbnail, a run's end its last pixels, and they are the processor's (the ROM
	// draws nothing, so every frame is the first run's). A drawer that gives no picture leaves the processor's frame.
	{
		int drawn = 0;
		bool draws = true;
		core.setGpu([&drawn, &draws](saturn::Vdp2& vdp2, saturn::Vdp1&, bool&)
		{
			std::shared_ptr<saturn::vdp2_gpu::Picture> picture;
			if(!draws) return picture;
			drawn++;
			picture = std::make_shared<saturn::vdp2_gpu::Picture>();
			picture->width = vdp2.width;
			picture->height = vdp2.height;
			return picture;
		});
		Frame frame;
		expect(core.start(bios, first, 0, true, error), "a disc starts with the GPU drawing: " + error);
		expect(waitFor([&] { return core.takeFrame(frame); }) && frame.picture && frame.rgba.empty() && frame.width > 0,
			"the window takes the GPU's picture, with no pixels");
		core.setPaused(true);
		core.saveState((folder / "gpu.state").string(), 0);
		expect(waitFor([&] { return core.takeStateResult(ok, message); }) && ok, "a state is saved over a frame the GPU drew: " + message);
		core.stop();
		core.takeLast(frame);
		expect(drawn > 0 && frame.rgba.size() == static_cast<size_t>(frame.width) * frame.height * 4 && frame.hash == savedHash,
			"the run's last frame has the processor's pixels");
		draws = false;
		Frame other;
		expect(core.start(bios, first, 0, true, error), "a disc starts with a GPU that draws nothing: " + error);
		expect(waitFor([&] { return core.takeFrame(other); }) && !other.picture && other.hash == savedHash, "its frames are the processor's");
		core.stop();
		core.setGpu({});
	}

	if(failures) std::cerr << failures << " failed" << std::endl;
	else std::cout << "core thread: every check passed" << std::endl;
	return failures ? 1 : 0;
}
