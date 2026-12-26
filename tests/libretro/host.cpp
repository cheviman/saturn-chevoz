/**
 *    Name:         host.cpp
 *    Description:  A libretro host of our own (#93): it loads chevoz_libretro as a frontend does (LoadLibrary or
 *                  dlopen, nothing of the emulator linked) and drives it with a disc and a boot ROM the test writes
 *                  (test_discs.h, test_rom.h): a program that shows both pads, a count of its loops and a byte of the
 *                  backup memory as the back screen's color and plays a square wave, so no game and no Sega BIOS is
 *                  needed. It writes each frame's hash, the sound and the input, which libretro.py compares with
 *                  chevoz_headless's run of the same files; here, what a frontend does that the headless has no run
 *                  to compare with. With a BIOS and a disc given, the frames are theirs.
 *                    test_libretro_host <core> <work folder> <chd> [<bios> <disc>]
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */

#include "libretro/libretro.h"

#include "app/test_discs.h"
#include "app/test_rom.h"

#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace fs = std::filesystem;

constexpr int FRAMES = 1200;
constexpr uint32_t FNV_BASIS = 0x811C9DC5u, FNV_PRIME = 0x01000193u;   // --frame-hashes' FNV-1a 32
constexpr unsigned PORTS = 2;

static int failures = 0;

static void expect(bool ok, const std::string& what)
{
	if(ok) return;
	std::cerr << "FAIL " << what << std::endl;
	failures++;
}

static uint32_t fnv1a(const uint8_t* data, size_t size)
{
	uint32_t h = FNV_BASIS;
	for(size_t i = 0; i < size; i++) { h ^= data[i]; h *= FNV_PRIME; }
	return h;
}

// ---------------------------------------------------------------------------- the player

// What is held, by frame: the RetroPad's button, and the bit of the SATURN pad's bytes it must be (ST-169-R1 table
// 3.10; 0 = the first byte, 1 = the second).
struct Press { int from, to; unsigned port, id; int byte; uint8_t bit; };
static const Press PRESSES[] = {
	{ 30, 45, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, 0, 0x80 }, { 40, 50, 0, RETRO_DEVICE_ID_JOYPAD_R, 0, 0x02 },
	{ 60, 61, 0, RETRO_DEVICE_ID_JOYPAD_START, 0, 0x08 }, { 100, 300, 1, RETRO_DEVICE_ID_JOYPAD_B, 0, 0x04 },
	{ 320, 340, 0, RETRO_DEVICE_ID_JOYPAD_LEFT, 0, 0x40 }, { 350, 370, 0, RETRO_DEVICE_ID_JOYPAD_DOWN, 0, 0x20 },
	{ 380, 400, 0, RETRO_DEVICE_ID_JOYPAD_UP, 0, 0x10 }, { 500, 700, 1, RETRO_DEVICE_ID_JOYPAD_R2, 1, 0x80 },
	{ 600, 650, 0, RETRO_DEVICE_ID_JOYPAD_L2, 1, 0x08 }, { 800, 900, 0, RETRO_DEVICE_ID_JOYPAD_A, 0, 0x01 },
	{ 850, 880, 0, RETRO_DEVICE_ID_JOYPAD_Y, 1, 0x40 }, { 870, 920, 0, RETRO_DEVICE_ID_JOYPAD_X, 1, 0x20 },
	{ 910, 960, 1, RETRO_DEVICE_ID_JOYPAD_L, 1, 0x10 }, { 1000, 1100, 1, RETRO_DEVICE_ID_JOYPAD_A, 0, 0x01 },
};

static bool held(unsigned port, unsigned id, int frame)
{
	for(const Press& p : PRESSES)
		if(p.port == port && p.id == id && frame >= p.from && frame < p.to) return true;
	return false;
}

// The same input as chevoz_headless's --input: port 2's pad plugged in at frame 0, then each change of the bytes.
static std::string inputJson()
{
	std::string out = "[{\"frame\":0,\"set\":{\"peripheral2\":\"pad\"}}";
	int last[PORTS][2] = { { 0xFF, 0xFF }, { 0xFF, 0xFF } };
	for(int f = 0; f < FRAMES; f++)
		for(unsigned port = 0; port < PORTS; port++)
			for(int byte = 0; byte < 2; byte++)
			{
				int value = 0xFF;
				for(const Press& p : PRESSES)
					if(p.port == port && p.byte == byte && f >= p.from && f < p.to) value &= ~p.bit;
				if(value == last[port][byte]) continue;
				last[port][byte] = value;
				out += ",{\"frame\":" + std::to_string(f) + ",\"set\":{\"pad" + std::to_string(port + 1)
					+ (byte ? "b" : "a") + "\":" + std::to_string(value) + "}}";
			}
	return out + "]\n";
}

// ---------------------------------------------------------------------------- the frontend

struct Frontend
{
	std::string system, save;
	std::map<std::string, std::string> options;
	std::vector<std::string> messages;
	std::map<std::string, std::string> variables;   // what the core declared
	int frame = 0;                        // what held() is asked about
	uint32_t hash = 0;
	unsigned width = 0, height = 0;
	std::vector<int16_t> audio;
	int videoCalls = 0;
	retro_disk_control_callback disks = {};
};
static Frontend front;

static void logPrint(retro_log_level level, const char* format, ...)
{
	char text[2048];
	va_list args;
	va_start(args, format);
	std::vsnprintf(text, sizeof text, format, args);
	va_end(args);
	if(level >= RETRO_LOG_WARN) std::cerr << "core: " << text;
}

static bool environment(unsigned cmd, void* data)
{
	switch(cmd)
	{
	case RETRO_ENVIRONMENT_GET_LOG_INTERFACE: static_cast<retro_log_callback*>(data)->log = logPrint; return true;
	case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY: *static_cast<const char**>(data) = front.system.c_str(); return true;
	case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY: *static_cast<const char**>(data) = front.save.c_str(); return true;
	case RETRO_ENVIRONMENT_SET_VARIABLES:
		front.variables.clear();
		for(const retro_variable* v = static_cast<const retro_variable*>(data); v->key; v++) front.variables[v->key] = v->value;
		return true;
	case RETRO_ENVIRONMENT_GET_VARIABLE:
	{
		retro_variable* v = static_cast<retro_variable*>(data);
		const auto found = front.options.find(v->key);
		v->value = found == front.options.end() ? nullptr : found->second.c_str();
		return v->value != nullptr;
	}
	case RETRO_ENVIRONMENT_SET_DISK_CONTROL_INTERFACE: front.disks = *static_cast<const retro_disk_control_callback*>(data); return true;
	case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT: return *static_cast<const retro_pixel_format*>(data) == RETRO_PIXEL_FORMAT_XRGB8888;
	case RETRO_ENVIRONMENT_SET_MESSAGE: front.messages.push_back(static_cast<const retro_message*>(data)->msg); return true;
	case RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME:
	case RETRO_ENVIRONMENT_SET_CONTROLLER_INFO:
	case RETRO_ENVIRONMENT_SET_GEOMETRY:
		return true;
	default: return false;
	}
}

// The frame back to the RGBA the core composed (the alpha rides in XRGB8888's unused byte), hashed as --frame-hashes.
static void video(const void* data, unsigned width, unsigned height, size_t pitch)
{
	front.videoCalls++;
	if(!data) return;
	std::vector<uint8_t> rgba(static_cast<size_t>(width) * height * 4);
	for(unsigned y = 0; y < height; y++)
	{
		const uint32_t* line = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(data) + y * pitch);
		for(unsigned x = 0; x < width; x++)
		{
			uint8_t* to = &rgba[(static_cast<size_t>(y) * width + x) * 4];
			to[0] = static_cast<uint8_t>(line[x] >> 16);
			to[1] = static_cast<uint8_t>(line[x] >> 8);
			to[2] = static_cast<uint8_t>(line[x]);
			to[3] = static_cast<uint8_t>(line[x] >> 24);
		}
	}
	front.hash = fnv1a(rgba.data(), rgba.size());
	front.width = width;
	front.height = height;
}

static size_t audioBatch(const int16_t* data, size_t frames)
{
	front.audio.insert(front.audio.end(), data, data + frames * 2);
	return frames;
}

static void inputPoll() {}

static int16_t inputState(unsigned port, unsigned device, unsigned, unsigned id)
{
	return device == RETRO_DEVICE_JOYPAD && held(port, id, front.frame) ? 1 : 0;
}

// ---------------------------------------------------------------------------- the core

#define CORE_FUNCTIONS(F) \
	F(retro_api_version) F(retro_set_environment) F(retro_set_video_refresh) F(retro_set_audio_sample) \
	F(retro_set_audio_sample_batch) F(retro_set_input_poll) F(retro_set_input_state) F(retro_init) F(retro_deinit) \
	F(retro_get_system_info) F(retro_get_system_av_info) F(retro_set_controller_port_device) F(retro_reset) \
	F(retro_run) F(retro_serialize_size) F(retro_serialize) F(retro_unserialize) F(retro_load_game) \
	F(retro_unload_game) F(retro_get_region) F(retro_get_memory_data) F(retro_get_memory_size)

struct Core
{
#define DECLARE(name) decltype(&::name) name = nullptr;
	CORE_FUNCTIONS(DECLARE)
#undef DECLARE
	void* library = nullptr;

	bool open(const std::string& path)
	{
#ifdef _WIN32
		library = LoadLibraryW(fs::u8path(path).c_str());
		const auto find = [this](const char* name) { return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(library), name)); };
#else
		library = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
		const auto find = [this](const char* name) { return dlsym(library, name); };
#endif
		if(!library) return false;
		bool all = true;
#define FIND(name) name = reinterpret_cast<decltype(name)>(find(#name)); all = all && name;
		CORE_FUNCTIONS(FIND)
#undef FIND
		return all;
	}

	void close()
	{
		if(!library) return;
#ifdef _WIN32
		FreeLibrary(static_cast<HMODULE>(library));
#else
		dlclose(library);
#endif
		library = nullptr;
	}

	// A frontend's start: environment first, then init and the other callbacks.
	void start()
	{
		retro_set_environment(environment);
		retro_init();
		retro_set_video_refresh(video);
		retro_set_audio_sample_batch(audioBatch);
		retro_set_input_poll(inputPoll);
		retro_set_input_state(inputState);
	}

	bool load(const std::string& path)
	{
		retro_game_info game = {};
		game.path = path.c_str();
		if(!retro_load_game(&game)) return false;
		for(unsigned port = 0; port < PORTS; port++) retro_set_controller_port_device(port, RETRO_DEVICE_JOYPAD);
		return true;
	}

	// One frame with the input of frame `n` (0 the first): its hash.
	uint32_t run(int n)
	{
		front.frame = n;
		retro_run();
		return front.hash;
	}

	std::vector<uint32_t> runTo(int from, int to)
	{
		std::vector<uint32_t> hashes;
		for(int n = from; n < to; n++) hashes.push_back(run(n));
		return hashes;
	}
};

// ---------------------------------------------------------------------------- the boot ROM

constexpr uint32_t BACKUP_AT = 0x00188001;   // a byte of the backup memory past what the format writes
constexpr uint32_t CART_ID_AT = 0x24FFFFFF;       // the cartridge's ID, the last byte of CS1
constexpr uint32_t CART_BACKUP_AT = 0x24001001;   // a backup cartridge's byte past its signature

// Both pads, a count of loops and BACKUP_AT's byte at the start, mixed into the back screen's color; `tvmd` is the
// display's mode. SCSP slot 0 loops a square wave (ST-077-R2: KYONEX, KYONB and a normal loop in the slot's first
// word, AR and RR 31, DISDL 7, MVOL 15). The header's "BTR" and mark at 800H make it a BIOS by checkBios.
// `area` is the mark at 809H: 'J', or 'U', which in a file named "(E)" is a European console's (bios_check.h).
static std::vector<uint8_t> bootRom(uint16_t tvmd, char area = 'J', uint32_t tint = 0)
{
	testrom::Program p;
	std::memcpy(&p.rom[0x800], "BTR_1.000", 9);
	p.rom[0x809] = static_cast<uint8_t>(area);
	p.load(1, 0x20100079);   // DDR1
	p.load(2, 0x2010007D);   // IOSEL
	p.load(3, 0x20100075);   // PDR1
	p.load(4, 0x25F80000);   // TVMD
	p.load(5, 0x25E00000);   // VDP2 VRAM
	p.load(14, 0x20100077);  // PDR2
	p.load(7, tvmd);
	p.movImm(0, 0x60); p.storeByte(0, 1);
	p.load(1, 0x2010007B);   // DDR2
	p.storeByte(0, 1);
	p.movImm(0, 0x03); p.storeByte(0, 2);
	p.storeWord(7, 4);
	// The square wave: 32 samples up, 32 down, at sound RAM 1000H.
	p.load(10, 0x25A01000);
	for(const uint32_t level : { 0x30003000u, 0xD000D000u })
	{
		p.load(11, level);
		for(int i = 0; i < 16; i++) { p.storeLong(11, 10); p.addImm(10, 4); }
	}
	const uint16_t slot[][2] = { { 0x02, 0x1000 }, { 0x04, 0 }, { 0x06, 0x40 }, { 0x08, 0x001F }, { 0x0A, 0x001F },
		{ 0x0C, 0 }, { 0x0E, 0 }, { 0x10, 0 }, { 0x16, 0xE000 }, { 0x400, 0x000F }, { 0x00, 0x1820 } };
	for(const auto& [offset, value] : slot)
	{
		p.load(10, 0x25B00000 + offset);
		p.load(11, value);
		p.storeWord(11, 10);
	}
	// The backup byte: read, shown (R13, shifted into the color's high bits) and written back one more.
	p.load(12, BACKUP_AT);
	p.op(0x60C0);                        // MOV.B @R12,R0
	p.op(0x6D03);                        // MOV R0,R13
	p.addImm(0, 1);
	p.storeByte(0, 12);
	// The cartridge: its ID byte, and a byte of a backup cartridge's memory read, shown and written back one more.
	p.load(12, CART_ID_AT);
	p.op(0x60C0);                        // MOV.B @R12,R0
	p.op(0x2D0A);                        // XOR R0,R13
	p.load(12, CART_BACKUP_AT);
	p.op(0x60C0);
	p.op(0x2D0A);
	p.addImm(0, 1);
	p.storeByte(0, 12);
	p.load(11, tint);
	p.op(0x2DBA);                        // XOR R11,R13
	p.op(0x4D08); p.op(0x4D08); p.op(0x4D00);   // R13 << 5
	p.movImm(8, 0);
	const uint32_t loop = p.at;
	p.readPad(3, 6);
	p.readPad(14, 9);
	p.addImm(8, 1);
	p.op(0x6083);                        // MOV R8,R0
	p.op(0x4019); p.op(0x4009);          // SHLR8, SHLR2: a new value every thousand loops
	p.op(0x4900);                        // SHLL R9
	p.op(0x269A);                        // XOR R9,R6
	p.op(0x260A);                        // XOR R0,R6
	p.op(0x26DA);                        // XOR R13,R6
	p.storeWord(6, 5);
	p.branch(loop);
	return p.rom;
}

// ---------------------------------------------------------------------------- the checks

struct Files
{
	fs::path work;
	std::string bios, disc;
};

static std::string frameLine(int n)
{
	char line[64];
	std::snprintf(line, sizeof line, "%d %08x %ux%u\n", n + 1, static_cast<unsigned>(front.hash), front.width, front.height);
	return line;
}

// FRAMES frames: the hashes, the sound and the input for libretro.py's run of chevoz_headless.
static void frames(Core& core, const Files& files)
{
	core.start();
	if(!core.load(files.disc)) { expect(false, "the disc loads"); return; }
	front.audio.clear();
	std::ofstream hashes(files.work / "core.hashes", std::ios::binary);
	for(int n = 0; n < FRAMES; n++)
	{
		core.run(n);
		hashes << frameLine(n);
	}
	std::ofstream audio(files.work / "core.audio", std::ios::binary);
	audio.write(reinterpret_cast<const char*>(front.audio.data()), static_cast<std::streamsize>(front.audio.size() * 2));
	retro_system_av_info av = {};
	core.retro_get_system_av_info(&av);
	expect(av.timing.sample_rate == 44100 && av.timing.fps > 49 && av.timing.fps < 61, "44.1 kHz and a field's rate");
	core.retro_unload_game();
	core.retro_deinit();
	testdiscs::writeText(files.work / "input.json", inputJson());
}

// A load that must be refused: false, a message, and the next load working is checked by what runs after.
static void refused(Core& core, const std::string& path, const std::string& word, const std::string& what)
{
	front.messages.clear();
	const bool loaded = core.load(path);
	expect(!loaded, what + " is refused");
	bool said = false;
	for(const std::string& m : front.messages) said = said || m.find(word) != std::string::npos;
	expect(said, what + ": the message says \"" + word + "\" (" + (front.messages.empty() ? "none" : front.messages.back()) + ")");
	if(loaded) core.retro_unload_game();
}

static void refusals(Core& core, const Files& files)
{
	core.start();
	const std::string system = front.system;
	front.system = (files.work / "empty-system").u8string();
	fs::create_directories(fs::u8path(front.system));
	refused(core, files.disc, "BIOS", "a system folder with no BIOS");
	testdiscs::write(fs::u8path(front.system) / "short.bin", std::vector<uint8_t>(1000, 0));
	testdiscs::write(fs::u8path(front.system) / "zeros.bin", std::vector<uint8_t>(testrom::ROM_BYTES, 0));
	refused(core, files.disc, "BIOS", "files that are no BIOS");
	front.system = system;
	refused(core, (files.work / "none.cue").u8string(), "disc", "a disc that isn't there");
	testdiscs::writeText(files.work / "bad.cue", "FILE \"absent.bin\" BINARY\n  TRACK 01 MODE1/2352\n    INDEX 01 00:00:00\n");
	refused(core, (files.work / "bad.cue").u8string(), "disc", "a cue whose bin is missing");
	testdiscs::writeText(files.work / "text.cue", "not a cue");
	refused(core, (files.work / "text.cue").u8string(), "disc", "a cue with no tracks");
	testdiscs::writeText(files.work / "bad.chd", "MComprHD and nothing");
	refused(core, (files.work / "bad.chd").u8string(), "disc", "a cut CHD");
	testdiscs::write(files.work / "empty.iso", {});
	refused(core, (files.work / "empty.iso").u8string(), "disc", "an empty image");
	refused(core, std::string(100000, 'a'), "disc", "a path longer than any file's");
	expect(!core.retro_load_game(nullptr), "no game is refused");
	core.retro_run();   // nothing loaded: nothing happens
	expect(core.load(files.disc), "a good disc loads after the refusals");
	const uint32_t first = core.run(0);
	expect(first != 0, "and runs");
	core.retro_unload_game();
	core.retro_deinit();
}

// A frame run at `n`, its hash and its sound.
struct Shot
{
	uint32_t hash;
	std::vector<int16_t> sound;
	bool operator==(const Shot& o) const { return hash == o.hash && sound == o.sound; }
};

static Shot shoot(Core& core, int n)
{
	front.audio.clear();
	const uint32_t hash = core.run(n);
	return { hash, front.audio };
}

static std::vector<uint8_t> save(Core& core)
{
	std::vector<uint8_t> state(core.retro_serialize_size());
	if(state.empty() || !core.retro_serialize(state.data(), state.size())) state.clear();
	return state;
}

static bool restore(Core& core, const std::vector<uint8_t>& state)
{
	return core.retro_unserialize(state.data(), state.size());
}

// A state saved at STATE_AT gives, loaded, the frames of the run that didn't stop, also after the content was
// closed and loaded again; a run-ahead of one frame leaves the run's frames and state as they were and shows the
// next frame while the input holds; bytes that are no state are refused and the run goes on.
static void states(Core& core, const Files& files)
{
	constexpr int STATE_AT = 200, END = 320;
	core.start();
	if(!core.load(files.disc)) return;
	std::vector<Shot> plain;
	std::vector<uint8_t> at;
	for(int n = 0; n < END; n++)
	{
		if(n == STATE_AT) at = save(core);
		plain.push_back(shoot(core, n));
	}
	const std::vector<uint8_t> end = save(core);
	const size_t size = core.retro_serialize_size();
	expect(!at.empty() && !end.empty() && at.size() == size && end.size() == size, "a state of the declared size, the same at both");

	const auto again = [&](const std::string& what)
	{
		expect(restore(core, at), what + ": the state loads");
		bool same = true;
		for(int n = STATE_AT; n < END; n++) same = shoot(core, n) == plain[n] && same;
		expect(same, what + ": the frames and the sound of the run that didn't stop");
		expect(save(core) == end, what + ": and its state");
	};
	again("in the same run");
	core.retro_unload_game();
	if(!core.load(files.disc)) return;
	expect(core.retro_serialize_size() == size, "the same content declares the same size");
	again("after the content is closed and loaded again");

	// The control: the state run a frame further is told apart.
	restore(core, at);
	shoot(core, STATE_AT);
	expect(save(core) != at, "control: a frame more is another state");

	// Run-ahead of one frame, as a frontend does it: the real frame, the state kept, the next frame shown, back.
	core.retro_unload_game();
	if(!core.load(files.disc)) return;
	bool real = true, ahead = true;
	int compared = 0;
	for(int n = 0; n < END; n++)
	{
		real = shoot(core, n) == plain[n] && real;
		const std::vector<uint8_t> kept = save(core);
		const Shot shown = shoot(core, n);   // the input of this frame, held into the next
		bool holds = n + 1 < END;
		for(unsigned port = 0; port < PORTS; port++)
			for(unsigned id = 0; id <= RETRO_DEVICE_ID_JOYPAD_R3; id++) holds = holds && held(port, id, n) == held(port, id, n + 1);
		if(holds) { ahead = shown.hash == plain[n + 1].hash && ahead; compared++; }
		restore(core, kept);
	}
	// What run-ahead costs a frame besides the frames themselves: one save and one load.
	const auto start = std::chrono::steady_clock::now();
	const std::vector<uint8_t> timed = save(core);
	const auto saved = std::chrono::steady_clock::now();
	restore(core, timed);
	const auto loaded = std::chrono::steady_clock::now();
	std::cout << "state of " << timed.size() << " bytes: saved in " << std::chrono::duration<double, std::milli>(saved - start).count()
		<< " ms, loaded in " << std::chrono::duration<double, std::milli>(loaded - saved).count() << " ms" << std::endl;
	expect(real, "run-ahead: the run's frames and sound as without it");
	expect(save(core) == end, "run-ahead: the run's state as without it");
	expect(ahead && compared > END / 2, "run-ahead: the frame shown is the next one");

	// Bytes that are no state of this core. Each is refused and leaves the run where it was.
	const auto reject = [&](std::vector<uint8_t> bytes, const std::string& what)
	{
		expect(!core.retro_unserialize(bytes.data(), bytes.size()), what + " is refused");
		expect(save(core) == end, what + ": the machine is as it was");
	};
	reject(std::vector<uint8_t>(at.begin(), at.begin() + 10), "a state cut inside its header");
	reject(std::vector<uint8_t>(at.begin(), at.begin() + 5000), "a cut state");
	std::vector<uint8_t> bad = at;
	bad[0] ^= 0xFF;
	reject(bad, "another magic");
	bad = at;
	std::memset(&bad[20], 0xFF, 4);    // the header's length
	reject(bad, "a length past the end");
	bad = at;
	std::memset(&bad[24], 0, 4096);    // the machine's state's own header
	reject(bad, "a state with its machine's header zeroed");
	bad = at;
	std::memset(&bad[12], 0x7F, 4);    // the disc in the drive
	reject(bad, "a disc the content doesn't have");
	std::vector<uint8_t> tiny(1000);
	expect(!core.retro_serialize(tiny.data(), tiny.size()), "no state into too small a buffer");
	core.retro_unload_game();
	expect(core.retro_serialize_size() == 0 && !core.retro_unserialize(at.data(), at.size()), "no state with no content");
	core.retro_deinit();
}

// At the largest picture (704 x 512: PAL, 256 lines in double density interlace, TVMD 80E3H, ST-058-R2) the state
// still fits the size declared at load.
static void largest(Core& core, const Files& files)
{
	const fs::path system = files.work / "system-large";
	testdiscs::write(system / "large (E).bin", bootRom(0x80E3, 'U'));
	const std::string before = front.system;
	front.system = system.u8string();
	core.start();
	if(core.load(files.disc))
	{
		const size_t declared = core.retro_serialize_size();
		core.runTo(0, 10);
		std::vector<uint8_t> state(declared);
		expect(core.retro_serialize(state.data(), state.size()), "the state of the largest picture fits");
		uint32_t length = 0;
		std::memcpy(&length, &state[20], sizeof length);   // the header's length of the machine's state
		std::cout << "largest picture " << front.width << "x" << front.height << ": a state of " << length << " bytes, "
			<< declared << " declared" << std::endl;
		expect(core.retro_unserialize(state.data(), state.size()), "and loads");
		core.retro_unload_game();
	}
	else expect(false, "the large ROM loads");
	core.retro_deinit();
	front.system = before;
}

// Every kind of disc file loads and runs the same frames, the program not reading the disc; an .m3u's discs are
// changed through the disk control, a disc taken out and put in; a path with an accent loads.
static void content(Core& core, const Files& files, const std::string& chd)
{
	const fs::path folder = files.work / fs::u8path("discos \xC3\xB1");
	const std::vector<uint8_t> head = testdiscs::header("T-0001G", "FIRST");
	const std::vector<uint8_t> raw = testdiscs::image(head, testdiscs::SECTOR_RAW, true);
	testdiscs::write(folder / "game.bin", raw);
	testdiscs::write(folder / "game.img", raw);
	testdiscs::write(folder / "game.iso", testdiscs::image(head, testdiscs::SECTOR_USER, true));
	testdiscs::writeText(folder / "game.cue", "FILE \"game.bin\" BINARY\n  TRACK 01 MODE1/2352\n    INDEX 01 00:00:00\n");
	fs::copy_file(fs::u8path(chd), folder / "game.chd");
	testdiscs::writeText(folder / "two.m3u", "\xEF\xBB\xBF# two discs\r\ngame.cue\r\ngame.iso\r\n");

	core.start();
	std::vector<uint32_t> first;
	for(const char* name : { "game.iso", "game.cue", "game.bin", "game.img", "game.chd", "two.m3u" })
	{
		if(!core.load((folder / name).u8string())) { expect(false, std::string(name) + " loads"); continue; }
		const std::vector<uint32_t> hashes = core.runTo(0, 60);
		if(first.empty()) first = hashes;
		expect(hashes == first, std::string(name) + " runs as the .iso");
		core.retro_unload_game();
	}

	const retro_disk_control_callback& disks = front.disks;
	expect(disks.set_eject_state && core.load((folder / "two.m3u").u8string()), "the list loads, with disk control");
	if(!disks.set_eject_state) return;
	expect(disks.get_num_images() == 2 && disks.get_image_index() == 0 && !disks.get_eject_state(), "two discs, the first in");
	expect(!disks.set_image_index(1), "no disc is changed with the tray closed");
	core.runTo(0, 30);
	expect(disks.set_eject_state(true) && disks.get_eject_state(), "the tray opens");
	core.runTo(30, 60);
	expect(disks.set_image_index(1) && disks.set_eject_state(false) && disks.get_image_index() == 1, "the second disc goes in");
	core.runTo(60, 90);
	const std::vector<uint8_t> withSecond = save(core);
	const std::vector<uint32_t> after = core.runTo(90, 110);
	expect(disks.set_eject_state(true) && disks.set_image_index(0) && disks.set_eject_state(false), "back to the first");
	expect(restore(core, withSecond) && disks.get_image_index() == 1 && !disks.get_eject_state(),
		"a state brings its disc back into the drive");
	expect(core.runTo(90, 110) == after, "and its frames");
	expect(disks.set_eject_state(true) && disks.set_image_index(0), "another disc chosen with the tray open");
	core.retro_reset();
	expect(!disks.get_eject_state() && disks.get_image_index() == 1, "a reset closes the tray on the disc the drive held");
	retro_game_info absent = {};
	const std::string gone = (folder / "gone.iso").u8string();
	absent.path = gone.c_str();
	front.messages.clear();
	expect(disks.set_eject_state(true) && disks.replace_image_index(1, &absent) && !disks.set_eject_state(false)
		&& disks.get_eject_state() && !front.messages.empty(), "a disc that isn't there leaves the tray open, with a message");
	expect(disks.set_image_index(0) && disks.set_eject_state(false), "the first disc goes back");
	expect(disks.replace_image_index(0, nullptr) == false, "no image is removed with the tray closed");
	core.runTo(90, 120);
	core.retro_unload_game();
	core.retro_deinit();

	const std::pair<const char*, std::string> lists[] = {
		{ "outside.m3u", "../disc.iso\n" }, { "rooted.m3u", "//server/share/game.iso\n" }, { "empty.m3u", "# nothing\n" },
		{ "missing.m3u", "game.iso\nnone.iso\n" }, { "nested.m3u", "two.m3u\n" }, { "huge.m3u", std::string(100000, '#') },
	};
	core.start();
	for(const auto& [name, text] : lists)
	{
		testdiscs::writeText(folder / name, text);
		refused(core, (folder / name).u8string(), "disc", name);
	}
	core.retro_deinit();
}

// The program adds one to a byte of the backup memory at each power on and shows what it read: the frontend's copy
// of RETRO_MEMORY_SAVE_RAM, given back after a load, is what the console then reads.
static void saveRam(Core& core, const Files& files)
{
	constexpr size_t AT = BACKUP_AT & 0xFFFF;   // the backup memory's 64 KB, as the bus holds them
	core.start();
	if(!core.load(files.disc)) return;
	const auto memory = [&core] { return static_cast<uint8_t*>(core.retro_get_memory_data(RETRO_MEMORY_SAVE_RAM)); };
	const size_t size = core.retro_get_memory_size(RETRO_MEMORY_SAVE_RAM);
	expect(memory() && size == 0x10000, "64 KB of save RAM");
	if(!memory() || size != 0x10000) return;
	const uint8_t formatted = memory()[AT];
	const std::vector<uint32_t> fresh = core.runTo(0, 10);
	expect(memory()[AT] == static_cast<uint8_t>(formatted + 1), "the program's write is in the save RAM");
	const std::vector<uint8_t> kept(memory(), memory() + size);
	core.retro_unload_game();
	expect(!core.retro_get_memory_data(RETRO_MEMORY_SAVE_RAM) && !core.retro_get_memory_size(RETRO_MEMORY_SAVE_RAM),
		"no save RAM with no content");
	if(!core.load(files.disc)) return;
	expect(memory()[AT] == formatted, "a load starts from the formatted memory");
	std::memcpy(memory(), kept.data(), kept.size());
	const std::vector<uint32_t> restored = core.runTo(0, 10);
	expect(memory()[AT] == static_cast<uint8_t>(formatted + 2), "the console reads the restored memory");
	expect(restored != fresh, "and shows it");
	core.retro_reset();
	core.runTo(0, 10);
	expect(memory()[AT] == static_cast<uint8_t>(formatted + 3), "a reset keeps the backup memory");
	core.retro_unload_game();
	core.retro_deinit();
}

// The core's options: the BIOS named, the region, the cartridge; a backup cartridge's memory is kept in the save
// folder and read back.
static void options(Core& core, const Files& files)
{
	testdiscs::write(fs::u8path(front.system) / "other.bin", bootRom(0x8000, 'J', 0x15));
	const auto picture = [&](const std::string& key, const std::string& value)
	{
		front.options.clear();
		if(!key.empty()) front.options[key] = value;
		std::vector<uint32_t> hashes;
		if(core.load(files.disc))
		{
			hashes = core.runTo(0, 10);
			core.retro_unload_game();
		}
		else expect(false, "the disc loads with " + key + " " + value);
		return hashes;
	};
	core.start();
	expect(front.variables.count("chevoz_region") && front.variables.count("chevoz_cartridge")
		&& front.variables["chevoz_bios"].find("auto|bios.bin|other.bin") != std::string::npos,
		"the options are declared, with the system folder's BIOSes (" + front.variables["chevoz_bios"] + ")");

	const std::vector<uint32_t> plain = picture("", "");
	expect(picture("chevoz_bios", "bios.bin") == plain, "the BIOS named is the one taken");
	expect(picture("chevoz_bios", "other.bin") != plain, "and another one gives its own picture");
	front.messages.clear();
	expect(picture("chevoz_bios", "gone.bin") == plain && !front.messages.empty(), "a BIOS that isn't there: another, with a message");

	for(const auto& [region, pal] : { std::pair<const char*, bool>{ "europe", true }, { "japan", false } })
	{
		front.options.clear();
		front.options["chevoz_region"] = region;
		if(!core.load(files.disc)) continue;
		retro_system_av_info av = {};
		core.retro_get_system_av_info(&av);
		expect(core.retro_get_region() == (pal ? RETRO_REGION_PAL : RETRO_REGION_NTSC) && (pal ? av.timing.fps < 51 : av.timing.fps > 59),
			std::string("region ") + region);
		core.retro_unload_game();
	}

	expect(picture("chevoz_cartridge", "none") == plain, "this disc's serial asks for no cartridge");
	expect(picture("chevoz_cartridge", "ram-1m") != plain, "a RAM cartridge is seen");
	const fs::path file = fs::u8path(front.save) / "disc.cart.bkr";
	expect(!fs::exists(file), "no cartridge file without a backup cartridge");
	const std::vector<uint32_t> first = picture("chevoz_cartridge", "backup-4m");
	expect(fs::exists(file) && fs::file_size(file) > 0, "a backup cartridge's memory is written to the save folder");
	expect(picture("chevoz_cartridge", "backup-4m") != first, "and read back: the program reads what it wrote");
	front.messages.clear();
	front.options["chevoz_cartridge"] = "backup-8m";
	expect(!core.load(files.disc) && !front.messages.empty(), "a file of another cartridge's size is refused, not written over");
	front.options.clear();
	fs::remove(file);
	fs::remove(fs::u8path(front.system) / "other.bin");
	core.retro_deinit();
}

// The picture follows the pads: the comparison with the headless means something.
static void follows(Core& core, const Files& files)
{
	core.start();
	if(!core.load(files.disc)) return;
	const std::vector<uint32_t> with = core.runTo(0, 60);
	core.retro_unload_game();
	core.load(files.disc);
	std::vector<uint32_t> without;
	for(int n = 0; n < 60; n++) without.push_back(core.run(100000));   // nothing held
	expect(with != without, "the picture follows the pad");
	core.retro_unload_game();
	core.retro_deinit();
}

int main(int argc, char** argv)
{
	if(argc != 4 && argc != 6)
	{
		std::cerr << "usage: " << argv[0] << " <core> <work folder> <chd> [<bios> <disc>]" << std::endl;
		return 2;
	}
	const bool own = argc == 4;
	const std::string chd = argv[3];
	Files files;
	files.work = fs::u8path(argv[2]);
	fs::remove_all(files.work);
	const fs::path system = files.work / "system";
	front.system = system.u8string();
	front.save = (files.work / "save").u8string();
	fs::create_directories(files.work / "save");
	if(own)
	{
		files.bios = (system / "bios.bin").u8string();
		files.disc = (files.work / "disc.iso").u8string();
		testdiscs::write(fs::u8path(files.bios), bootRom(0x8000));
		testdiscs::write(fs::u8path(files.disc), testdiscs::image(testdiscs::header("T-0001G", "FIRST"), testdiscs::SECTOR_USER, true));
	}
	else
	{
		fs::create_directories(system);
		fs::copy_file(fs::u8path(argv[4]), system / fs::u8path(argv[4]).filename());
		files.disc = argv[5];
	}

	Core core;
	if(!core.open(argv[1])) { std::cerr << "FAIL the core doesn't load, or lacks a function: " << argv[1] << std::endl; return 1; }
	expect(core.retro_api_version() == RETRO_API_VERSION, "libretro's API version");
	retro_system_info info = {};
	core.retro_get_system_info(&info);
	expect(info.need_fullpath && std::string(info.valid_extensions).find("chd") != std::string::npos, "a path, with chd among the extensions");

	frames(core, files);
	if(own)
	{
		refusals(core, files);
		follows(core, files);
		content(core, files, chd);
		states(core, files);
		largest(core, files);
		saveRam(core, files);
		options(core, files);
	}
	core.close();
	if(failures) return 1;
	std::cout << "libretro host: ok" << std::endl;
	return 0;
}
