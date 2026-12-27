/**
 *    Name:         libretro_core.cpp
 *    Description:  chevoz as a libretro core (#93): the machine of chevoz_headless and chevoz's window behind
 *                  libretro.h, for RetroArch and the frontends built on libretro. The frontend owns the window, the
 *                  sound, the input and the menus; this file gives it each frame as composed (the one --frame-hashes
 *                  hashes), the SCSP's sound, and reads the pads. The MCP, gdb and Saturn Explorer's taps are not
 *                  here: a frontend doesn't expect a core to open a socket.
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */

#include "libretro/libretro.h"

#include "app/bios_check.h"
#include "app/region_check.h"
#include "headless/audio_out.h"
#include "machine/machine.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace saturn;
using namespace saturn::machine;

namespace
{
	constexpr const char* CORE_NAME = "chevoz";
	constexpr const char* CORE_VERSION = "0.1.0";
	constexpr const char* CORE_EXTENSIONS = "cue|iso|bin|img|chd|m3u";
	// An .m3u is a short list: a larger file, or more discs, is not one.
	constexpr size_t M3U_MAX_BYTES = 0x10000;
	constexpr size_t M3U_MAX_DISCS = 99;
	constexpr double AUDIO_RATE = WavFloatWriter::SAMPLE_RATE;
	constexpr float AUDIO_FULL_SCALE = 32768.0f;   // the SCSP's 16-bit sample is the float times this
	// The picture without interlace or hi-res, and its 4:3 screen; the largest one is the VDP2's (704x512).
	constexpr unsigned BASE_WIDTH = 320, BASE_HEIGHT = 224;
	constexpr float ASPECT = 4.0f / 3.0f;
	// A path the frontend gives: longer than any of the three systems takes is refused unread.
	constexpr size_t PATH_MAX_BYTES = 4096;
	constexpr unsigned MESSAGE_FRAMES = 600;   // ten seconds on an NTSC field rate
	constexpr unsigned PORTS = 2;
	// The core's options (libretro's variables: the name's text, then the values, the first one the default). Region:
	// the window's setting (#91). Cartridge: what --cart takes, "auto" the one the disc's serial asks for. The Action
	// Replay isn't offered: its flash needs an image the core has no place for. All of them apply at the next load.
	constexpr const char* OPTION_REGION = "chevoz_region";
	constexpr const char* OPTION_CARTRIDGE = "chevoz_cartridge";
	constexpr const char* OPTION_BIOS = "chevoz_bios";
	constexpr const char* AUTO = "auto";
	constexpr size_t BIOS_VALUES_MAX = 64;
	// Every this many frames the cartridge's backup memory is compared with what its file holds, and written when a
	// game changed it (a second, as the window waits).
	constexpr int64_t BACKUP_WRITE_FRAMES = 60;
	// The state the frontend keeps: this header, the machine's state (machine::saveState) and zeros to the declared size.
	struct StateHeader
	{
		char magic[4];
		uint32_t version;
		uint32_t disc;        // the disk control's index
		uint32_t inDrive;     // the disc the machine's reader holds, an index of the content's discs
		uint32_t ejected;
		uint32_t length;      // of the machine's state
	};
	constexpr char STATE_MAGIC[4] = { 'C', 'H', 'L', 'R' };
	constexpr uint32_t STATE_HEADER_VERSION = 1;
	// The size is declared once a content is loaded and may not grow, while the machine's state grows with the picture:
	// every buffer Vdp2::serialize and Vdp1::serialize size by the frame's dots, at the VDP2's largest, in bytes a dot:
	// fb, _alpha, priorities, shadowOk, _offsetTop, fbBeforeOffset, _images, _lncOfPixel, _gradDots, _gradOn,
	// spriteShown, _fb32 and the VDP1's output.
	constexpr size_t STATE_BYTES_A_DOT = 4 + 1 + 1 + 1 + 3 * sizeof(int16_t) + 4 + VDP2_COMPOSE_DEPTH * 8 + 3 + 3 + 1 + 1
		+ sizeof(uint32_t) + 4;
	// And what else grows while a game runs: the per-line latches of up to 512 lines, the sprite window's mask (a byte
	// a dot, 704 x 512), the sound CPU from SNDON on and the chips' queues.
	constexpr size_t STATE_SLACK = 2 * 1024 * 1024;

	// The RetroPad's button for each bit of the two bytes the SATURN pad sends (ST-169-R1 table 3.10), from bit 7
	// down: Right Left Down Up Start A C B, then R X Y Z L. The window's default map (#88): South A, East B, right
	// shoulder C, West X, North Y, left shoulder Z, the triggers L and R.
	constexpr unsigned FIRST_BYTE[8] = { RETRO_DEVICE_ID_JOYPAD_RIGHT, RETRO_DEVICE_ID_JOYPAD_LEFT,
		RETRO_DEVICE_ID_JOYPAD_DOWN, RETRO_DEVICE_ID_JOYPAD_UP, RETRO_DEVICE_ID_JOYPAD_START, RETRO_DEVICE_ID_JOYPAD_B,
		RETRO_DEVICE_ID_JOYPAD_R, RETRO_DEVICE_ID_JOYPAD_A };
	constexpr unsigned SECOND_BYTE[5] = { RETRO_DEVICE_ID_JOYPAD_R2, RETRO_DEVICE_ID_JOYPAD_Y,
		RETRO_DEVICE_ID_JOYPAD_X, RETRO_DEVICE_ID_JOYPAD_L, RETRO_DEVICE_ID_JOYPAD_L2 };

	retro_environment_t environment = nullptr;
	retro_video_refresh_t videoRefresh = nullptr;
	retro_audio_sample_batch_t audioBatch = nullptr;
	retro_input_poll_t inputPoll = nullptr;
	retro_input_state_t inputState = nullptr;
	retro_log_printf_t logPrint = nullptr;

	// What the frontend plugged into each port: kept here because the bus is built anew at each load.
	bool portPlugged[PORTS] = { true, true };

	struct Content
	{
		bool loaded = false;
		bool failed = false;               // the machine threw: no more frames
		std::vector<std::string> discs;    // the content's discs, an .m3u's lines or the one file (UTF-8)
		unsigned disc = 0;                 // the one the frontend chose; discs.size() is none
		std::string inDrive;               // the file machine::reader was read from
		bool ejected = false;
		size_t stateBytes = 0;             // what retro_serialize_size declared
		std::string cartFile;              // the cartridge's backup memory, in the frontend's save folder; "" none
		std::vector<uint8_t> cartSaved;    // the memory as it was read or last written
		std::string biosName;
		std::vector<uint8_t> bios;
		std::string region = "bios";
		std::vector<uint32_t> picture;     // the frame as XRGB8888
		unsigned width = BASE_WIDTH, height = BASE_HEIGHT;
		AudioFrame sound;
		std::vector<int16_t> samples;
	};
	Content content;

	void say(retro_log_level level, const char* format, ...)
	{
		char text[1024];
		va_list args;
		va_start(args, format);
		std::vsnprintf(text, sizeof text, format, args);
		va_end(args);
		if(logPrint) logPrint(level, "[%s] %s\n", CORE_NAME, text);
		else std::fprintf(stderr, "[%s] %s\n", CORE_NAME, text);
	}

	// An error or a notice the player must see: the log and the frontend's screen.
	void show(retro_log_level level, const std::string& text)
	{
		say(level, "%s", text.c_str());
		retro_message message = { text.c_str(), MESSAGE_FRAMES };
		if(environment) environment(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
	}

	std::string directory(unsigned which)
	{
		const char* path = nullptr;
		if(!environment || !environment(which, &path) || !path) return std::string();
		const void* end = std::memchr(path, 0, PATH_MAX_BYTES);
		return end ? std::string(path) : std::string();
	}

	// The loader takes the host's narrow encoding, as argv gives it (the debugging core's load does the same); the
	// frontend's paths are UTF-8. Throws for a name the host's encoding can't write.
	//? On Windows a name outside the system's code page isn't loaded: the loader would need wide paths throughout.
	std::string hostPath(const std::string& utf8)
	{
		return fs::u8path(utf8).string();
	}

	// The BIOS of `system` for the disc: among the dumps whose area the disc names, a measured one that draws first;
	// without one, the first that draws. Empty path when the folder has none.
	app::BiosFile chooseBios(const std::string& system, const std::string& discAreas)
	{
		app::BiosFile best;
		int bestScore = -1;
		for(const app::BiosFile& f : app::listBioses(system))
		{
			int score = 0;
			if(discAreas.find(f.check.area) != std::string::npos) score += 4;
			if(f.check.note.empty()) score += 2;
			if(f.check.verdict == app::BiosVerdict::KNOWN) score += 1;
			if(score > bestScore) { bestScore = score; best = f; }
		}
		return best;
	}

	bool readFile(const std::string& utf8, std::vector<uint8_t>& bytes)
	{
		std::ifstream in(fs::u8path(utf8), std::ios::binary);
		if(!in.is_open()) return false;
		bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
		return true;
	}

	bool isM3u(const std::string& path)
	{
		std::string extension = fs::u8path(path).extension().u8string();
		for(char& c : extension) if(c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
		return extension == ".m3u";
	}

	// The discs an .m3u lists, one a line, '#' a comment: files inside its own folder, as a cue's FILE (a list made
	// by someone else must not name a network share or climb out). Throws DiscError.
	std::vector<std::string> readM3u(const std::string& path)
	{
		const fs::path file = fs::u8path(path);
		std::ifstream in(file, std::ios::binary);
		if(!in.is_open()) throw DiscError("can't read " + path);
		std::string text(M3U_MAX_BYTES + 1, '\0');
		in.read(&text[0], static_cast<std::streamsize>(text.size()));
		text.resize(static_cast<size_t>(in.gcount()));
		if(text.size() > M3U_MAX_BYTES) throw DiscError(path + ": too large for an .m3u");
		if(text.compare(0, 3, "\xEF\xBB\xBF") == 0) text.erase(0, 3);
		std::vector<std::string> discs;
		std::istringstream lines(text);
		for(std::string line; std::getline(lines, line);)
		{
			const size_t from = line.find_first_not_of(" \t\r"), to = line.find_last_not_of(" \t\r");
			if(from == std::string::npos || line[from] == '#') continue;
			line = line.substr(from, to - from + 1);
			if(line.find('\0') != std::string::npos) throw DiscError(path + ": not a text list");
			const fs::path name = fs::u8path(line);
			if(!insideFolder(name) || discFileOf(name.extension().u8string().insert(0, "d")) == DiscFile::NONE)
				throw DiscError(path + ": \"" + line + "\" is not a disc image inside the list's folder");
			const fs::path disc = file.parent_path() / name;
			std::error_code missing;
			if(!fs::is_regular_file(disc, missing)) throw DiscError(path + ": the disc \"" + line + "\" is not there");
			if(discs.size() == M3U_MAX_DISCS) throw DiscError(path + ": more discs than a game has");
			discs.push_back(disc.u8string());
		}
		if(discs.empty()) throw DiscError(path + ": the list names no disc");
		return discs;
	}

	uint32_t discIndex(const std::string& path)
	{
		const auto at = std::find(content.discs.begin(), content.discs.end(), path);
		return static_cast<uint32_t>(at - content.discs.begin());
	}

	size_t declaredStateBytes()
	{
		const size_t most = static_cast<size_t>(VDP2_MAX_WIDTH) * VDP2_MAX_HEIGHT;
		const size_t now = std::min(most, static_cast<size_t>(vdp2->width) * vdp2->height);
		return sizeof(StateHeader) + saveState().size() + (most - now) * STATE_BYTES_A_DOT + STATE_SLACK;
	}

	bool serialize(uint8_t* data, size_t size)
	{
		const std::vector<uint8_t> state = saveState();
		if(size < sizeof(StateHeader) || state.size() > size - sizeof(StateHeader))
		{
			say(RETRO_LOG_ERROR, "the state needs %zu bytes, the frontend gives %zu", state.size() + sizeof(StateHeader), size);
			return false;
		}
		StateHeader header = {};
		std::memcpy(header.magic, STATE_MAGIC, sizeof header.magic);
		header.version = STATE_HEADER_VERSION;
		header.disc = content.disc;
		header.inDrive = discIndex(content.inDrive);
		header.ejected = content.ejected;
		header.length = static_cast<uint32_t>(state.size());
		std::memcpy(data, &header, sizeof header);
		std::memcpy(data + sizeof header, state.data(), state.size());
		std::memset(data + sizeof header + state.size(), 0, size - sizeof header - state.size());
		return true;
	}

	// The bytes are anybody's: the header is checked here, the machine's state by machine::loadState, which throws
	// with the machine as it was; the drive goes back to what it held.
	bool unserialize(const uint8_t* data, size_t size)
	{
		StateHeader header;
		if(size < sizeof header) return false;
		std::memcpy(&header, data, sizeof header);
		if(std::memcmp(header.magic, STATE_MAGIC, sizeof header.magic) || header.version != STATE_HEADER_VERSION
			|| header.length > size - sizeof header || header.disc > content.discs.size() || header.ejected > 1
			|| header.inDrive >= content.discs.size())
		{
			show(RETRO_LOG_ERROR, "This is not a state of this core's version and content");
			return false;
		}
		const std::vector<uint8_t> state(data + sizeof header, data + sizeof header + header.length);
		CdReader* const wired = bus.cdReader;
		const std::string& path = content.discs[header.inDrive];
		std::unique_ptr<CdReader> other;
		try
		{
			// Another disc of the list: read, and the reader swapped, since the state names its disc by it.
			if(path != content.inDrive)
			{
				other = readDisc(hostPath(path));
				reader.swap(other);
			}
			bus.wireDrive(header.ejected ? nullptr : reader.get(), nullptr);
			loadState(state);
		}
		catch(const std::exception& e)
		{
			if(other) reader.swap(other);
			bus.wireDrive(wired, nullptr);
			show(RETRO_LOG_ERROR, std::string("The state can't be loaded: ") + e.what());
			return false;
		}
		content.inDrive = path;
		content.disc = header.disc;
		content.ejected = header.ejected != 0;
		return true;
	}

	// The disc `path` into the drive of the powered machine. Throws DiscError, and the drive keeps what it had.
	void putInDrive(const std::string& path)
	{
		std::unique_ptr<CdReader> next;
		if(path != content.inDrive) next = readDisc(hostPath(path));
		if(!bus.mountDisc(next ? next.get() : reader.get())) throw DiscError("Could not mount the disc");
		if(next) reader = std::move(next);
		content.inDrive = path;
	}

	// The frontend's disk control: the tray opened, another disc chosen, the tray closed on it.
	//? The console's tray and what the CD block says while it opens aren't modelled or measured: the disc is taken
	//? out and put in at once, as SystemBus::ejectDisc and mountDisc do it.
	bool setEjected(bool ejected)
	{
		if(!content.loaded) return false;
		if(ejected == content.ejected) return true;
		try
		{
			if(ejected) bus.ejectDisc();
			else if(content.disc < content.discs.size()) putInDrive(content.discs[content.disc]);
			content.ejected = ejected;
			return true;
		}
		catch(const std::exception& e)
		{
			show(RETRO_LOG_ERROR, std::string("The disc can't be loaded: ") + e.what());
			return false;
		}
	}
	bool getEjected() { return content.ejected; }
	unsigned getImageIndex() { return content.disc; }
	unsigned getImageCount() { return static_cast<unsigned>(content.discs.size()); }
	bool setImageIndex(unsigned index)
	{
		if(!content.ejected) return false;
		content.disc = std::min(index, getImageCount());
		return true;
	}
	bool addImageIndex()
	{
		if(!content.loaded || content.discs.size() >= M3U_MAX_DISCS) return false;
		content.discs.emplace_back();
		return true;
	}
	bool replaceImageIndex(unsigned index, const retro_game_info* info)
	{
		if(!content.ejected || index >= content.discs.size()) return false;
		if(!info)
		{
			content.discs.erase(content.discs.begin() + index);
			if(content.disc > index) content.disc--;
			return true;
		}
		if(!info->path || !std::memchr(info->path, 0, PATH_MAX_BYTES)) return false;
		content.discs[index] = info->path;
		return true;
	}

	// The internal backup memory is the frontend's to keep (RETRO_MEMORY_SAVE_RAM); a backup cartridge's is a file of
	// its own beside it, <content>.cart.bkr, the window's format. No save folder, no file. Throws DiscError.
	void readCartBackup(const std::string& path)
	{
		content.cartFile.clear();
		const std::string folder = directory(RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY);
		if(!cart || !cart->bupram) return;
		if(folder.empty())
		{
			show(RETRO_LOG_WARN, "No save folder: the backup cartridge's memory won't be kept");
			return;
		}
		const fs::path file = fs::u8path(folder) / (fs::u8path(path).stem().u8string() + ".cart.bkr");
		content.cartFile = file.u8string();
		bool loaded = false;
		std::string error;
		// A file of another size is another cartridge's: refused, so it isn't written over.
		if(!readBackupImage(hostPath(content.cartFile), cart->buf.data(), cart->buf.size(), loaded, error)) throw DiscError(error);
		content.cartSaved = cart->buf;
	}

	// By its bytes, not Cartridge::dirty: the SH-2's writes through the bus's page table don't set it.
	void writeCartBackup()
	{
		if(content.cartFile.empty() || !cart || !cart->bupram || cart->buf == content.cartSaved) return;
		std::error_code made;
		fs::create_directories(fs::u8path(content.cartFile).parent_path(), made);
		if(writeBackupImage(hostPath(content.cartFile), cart->bufferRaw(), cart->buf.size())) content.cartSaved = cart->buf;
		else show(RETRO_LOG_ERROR, "Can't write the cartridge's backup memory to " + content.cartFile);
	}

	// The machine powered on with the content's BIOS and `disc`, in chevoz_headless's order, so its frames are the
	// headless's. Throws as insertDisc does.
	void powerOn(std::unique_ptr<CdReader> disc)
	{
		build();
		applyBios(content.biosName, content.bios.data(), content.bios.size());
		insertDisc(disc.get());
		reader = std::move(disc);
		applyRegion(content.region);
		cpuSlave->tracing = true;
		cpu->tracing = true;
	}

	std::string option(const char* key, const char* fallback)
	{
		retro_variable variable = { key, nullptr };
		if(!environment || !environment(RETRO_ENVIRONMENT_GET_VARIABLE, &variable) || !variable.value) return fallback;
		return std::memchr(variable.value, 0, PATH_MAX_BYTES) ? std::string(variable.value) : std::string(fallback);
	}

	// The variables, with the BIOSes the system folder holds now. The strings are kept: a frontend may read them later.
	void declareOptions()
	{
		static std::string bios, cartridge;
		bios = std::string("BIOS (next load); ") + AUTO;
		const std::string system = directory(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY);
		size_t listed = 0;
		if(!system.empty())
			for(const app::BiosFile& f : app::listBioses(system))
				// '|' separates the values.
				if(f.file.find('|') == std::string::npos && listed++ < BIOS_VALUES_MAX) bios += "|" + f.file;
		cartridge = std::string("Cartridge (next load); ") + AUTO;
		// Without the Action Replay, whose flash has no file here, and the NetLink, which has no line.
		for(const CartOption& c : CART_OPTIONS)
			if(c.type != Cartridge::ACTION_REPLAY && c.type != Cartridge::NETLINK) cartridge += std::string("|") + c.name;
		const retro_variable variables[] = {
			{ OPTION_REGION, "Region (next load); bios|disc|japan|north-america|europe" },
			{ OPTION_CARTRIDGE, cartridge.c_str() },
			{ OPTION_BIOS, bios.c_str() },
			{ nullptr, nullptr } };
		environment(RETRO_ENVIRONMENT_SET_VARIABLES, const_cast<retro_variable*>(variables));
	}

	// The BIOS the option names, among the system folder's; else the one chosen for the disc.
	app::BiosFile optionBios(const std::string& system, const std::string& discAreas)
	{
		const std::string wanted = option(OPTION_BIOS, AUTO);
		if(wanted != AUTO)
		{
			for(const app::BiosFile& f : app::listBioses(system))
				if(f.file == wanted) return f;
			show(RETRO_LOG_WARN, "The BIOS " + wanted + " is not in the system folder: another is taken");
		}
		return chooseBios(system, discAreas);
	}

	bool load(const std::string& path)
	{
		const std::string system = directory(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY);
		const std::vector<std::string> discs = isM3u(path) ? readM3u(path) : std::vector<std::string>{ path };
		std::unique_ptr<CdReader> disc = readDisc(hostPath(discs[0]));
		const auto* info = disc->info();
		const std::string areas = info ? info->region : std::string();
		const app::BiosFile bios = system.empty() ? app::BiosFile() : optionBios(system, areas);
		if(bios.path.empty() || !readFile(bios.path, content.bios) || content.bios.size() != app::BIOS_SIZE)
		{
			show(RETRO_LOG_ERROR, "No Saturn BIOS: copy a 512 KB BIOS file into the frontend's system folder"
				+ (system.empty() ? std::string(" (it gave none)") : ": " + system));
			return false;
		}
		content.biosName = bios.file;
		content.region = option(OPTION_REGION, "bios");
		cartOverride = CART_BY_SERIAL;
		const std::string wantedCart = option(OPTION_CARTRIDGE, AUTO);
		for(const CartOption& c : CART_OPTIONS)
			if(wantedCart == c.name && c.type != Cartridge::ACTION_REPLAY && c.type != Cartridge::NETLINK) cartOverride = c.type;
		powerOn(std::move(disc));
		content.discs = discs;
		content.inDrive = discs[0];
		readCartBackup(path);
		content.stateBytes = declaredStateBytes();
		say(RETRO_LOG_INFO, "BIOS %s (%s)", bios.file.c_str(), bios.check.name.c_str());
		const std::string notice = app::regionNotice(info ? info->title : std::string(), areas,
			app::consoleArea(content.region, bios.check.area), content.region == "bios");
		if(!notice.empty()) show(RETRO_LOG_WARN, notice);
		return true;
	}

	void unload()
	{
		if(content.loaded) writeCartBackup();
		// powerOff also ends the machine's threads, which must not outlive the library.
		powerOff();
		content = Content();
	}

	void readPads()
	{
		if(inputPoll) inputPoll();
		for(unsigned port = 0; port < PORTS; port++)
		{
			Controller& pad = bus.ports[port];
			pad.kind = portPlugged[port] ? CONTROLLER_PAD : CONTROLLER_NONE;
			const auto pressed = [port](unsigned id)
			{
				return inputState && inputState(port, RETRO_DEVICE_JOYPAD, 0, id) != 0;
			};
			// 0 = pressed; the second byte's bits 2-0 are 1.
			uint8_t first = 0xFF, second = 0xFF;
			for(int i = 0; i < 8; i++) if(pressed(FIRST_BYTE[i])) first &= static_cast<uint8_t>(~(0x80 >> i));
			for(int i = 0; i < 5; i++) if(pressed(SECOND_BYTE[i])) second &= static_cast<uint8_t>(~(0x80 >> i));
			pad.a = portPlugged[port] ? first : 0xFF;
			pad.b = portPlugged[port] ? second : 0xFF;
		}
	}

	void geometry(retro_game_geometry& g)
	{
		g.base_width = content.width;
		g.base_height = content.height;
		g.max_width = VDP2_MAX_WIDTH;
		g.max_height = VDP2_MAX_HEIGHT;
		g.aspect_ratio = ASPECT;
	}

	// The frame composed as --frame-hashes composes it, its RGBA as XRGB8888 with the alpha in the unused byte.
	void giveVideo()
	{
		bool displayOff = false;
		std::string error;
		if(!composeFrame(displayOff, error))
		{
			say(RETRO_LOG_ERROR, "VDP1 compose: %s", error.c_str());
		}
		else
		{
			const std::vector<uint8_t>& fb = vdp2->fb;
			const unsigned width = static_cast<unsigned>(vdp2->width), height = static_cast<unsigned>(vdp2->height);
			content.picture.resize(fb.size() / 4);
			for(size_t i = 0; i < content.picture.size(); i++)
				content.picture[i] = static_cast<uint32_t>(fb[i * 4 + 3]) << 24 | static_cast<uint32_t>(fb[i * 4]) << 16
					| static_cast<uint32_t>(fb[i * 4 + 1]) << 8 | fb[i * 4 + 2];
			if(width != content.width || height != content.height)
			{
				content.width = width;
				content.height = height;
				retro_game_geometry g;
				geometry(g);
				if(environment) environment(RETRO_ENVIRONMENT_SET_GEOMETRY, &g);
			}
		}
		if(videoRefresh && content.picture.size() >= static_cast<size_t>(content.width) * content.height)
			videoRefresh(content.picture.data(), content.width, content.height, content.width * sizeof(uint32_t));
	}

	void giveAudio()
	{
		drainAudio(bus.scspEngine, content.sound);
		content.samples.resize(content.sound.left.size() * 2);
		const auto sample = [](float v)
		{
			return static_cast<int16_t>(std::max(-32768.0f, std::min(32767.0f, std::round(v * AUDIO_FULL_SCALE))));
		};
		for(size_t i = 0; i < content.sound.left.size(); i++)
		{
			content.samples[i * 2] = sample(content.sound.left[i]);
			content.samples[i * 2 + 1] = sample(content.sound.right[i]);
		}
		if(!audioBatch) return;
		// A frontend may take part of a batch; one that takes nothing gets no retry.
		for(size_t done = 0, frames = content.sound.left.size(); done < frames;)
		{
			const size_t taken = audioBatch(content.samples.data() + done * 2, frames - done);
			if(!taken) break;
			done += taken;
		}
	}
}

// Nothing thrown crosses into the frontend: a C caller can't catch it.

RETRO_API unsigned retro_api_version(void) { return RETRO_API_VERSION; }

RETRO_API void retro_set_environment(retro_environment_t cb)
{
	environment = cb;
	retro_log_callback log = {};
	logPrint = cb(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &log) ? log.log : nullptr;
	bool noGame = false;
	cb(RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME, &noGame);
	try { declareOptions(); }
	catch(const std::exception& e) { say(RETRO_LOG_WARN, "core options: %s", e.what()); }
	static const retro_controller_description pads[] = { { "SATURN pad", RETRO_DEVICE_JOYPAD }, { "None", RETRO_DEVICE_NONE } };
	static const retro_controller_info ports[PORTS + 1] = { { pads, 2 }, { pads, 2 }, { nullptr, 0 } };
	cb(RETRO_ENVIRONMENT_SET_CONTROLLER_INFO, const_cast<retro_controller_info*>(ports));
	static const retro_disk_control_callback disks = { setEjected, getEjected, getImageIndex, setImageIndex,
		getImageCount, replaceImageIndex, addImageIndex };
	cb(RETRO_ENVIRONMENT_SET_DISK_CONTROL_INTERFACE, const_cast<retro_disk_control_callback*>(&disks));
}

RETRO_API void retro_set_video_refresh(retro_video_refresh_t cb) { videoRefresh = cb; }
RETRO_API void retro_set_audio_sample(retro_audio_sample_t) {}   // the sound goes in batches
RETRO_API void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb) { audioBatch = cb; }
RETRO_API void retro_set_input_poll(retro_input_poll_t cb) { inputPoll = cb; }
RETRO_API void retro_set_input_state(retro_input_state_t cb) { inputState = cb; }

RETRO_API void retro_init(void)
{
	for(bool& plugged : portPlugged) plugged = true;
}

RETRO_API void retro_deinit(void)
{
	try { unload(); }
	catch(const std::exception& e) { say(RETRO_LOG_ERROR, "%s", e.what()); }
}

RETRO_API void retro_get_system_info(retro_system_info* info)
{
	std::memset(info, 0, sizeof(*info));
	info->library_name = CORE_NAME;
	info->library_version = CORE_VERSION;
	info->valid_extensions = CORE_EXTENSIONS;
	info->need_fullpath = true;   // the disc loader reads the files a cue names
}

RETRO_API void retro_get_system_av_info(retro_system_av_info* info)
{
	std::memset(info, 0, sizeof(*info));
	geometry(info->geometry);
	// The field's rate: the SH-2's clock over a field's cycles, by region and HRESO (59.83 or 49.92 Hz).
	double fps = 60000.0 / 1001;
	if(content.loaded)
	{
		bus.latchFieldTiming();
		fps = static_cast<double>(bus.clockHz()) / (static_cast<double>(bus.linesPerFrame) * bus.cyclesPerLine);
	}
	info->timing.fps = fps;
	info->timing.sample_rate = AUDIO_RATE;
}

RETRO_API void retro_set_controller_port_device(unsigned port, unsigned device)
{
	if(port < PORTS) portPlugged[port] = device != RETRO_DEVICE_NONE;
}

RETRO_API bool retro_load_game(const retro_game_info* game)
{
	try
	{
		if(content.loaded) unload();
		if(!game || !game->path || !std::memchr(game->path, 0, PATH_MAX_BYTES))
		{
			show(RETRO_LOG_ERROR, "No disc: the core needs the path of a .cue, .chd, .iso, .bin, .img or .m3u");
			return false;
		}
		retro_pixel_format format = RETRO_PIXEL_FORMAT_XRGB8888;
		if(!environment || !environment(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &format))
		{
			show(RETRO_LOG_ERROR, "The frontend takes no XRGB8888 video");
			return false;
		}
		if(!load(game->path)) { unload(); return false; }
		content.loaded = true;
		return true;
	}
	catch(const std::exception& e)
	{
		show(RETRO_LOG_ERROR, std::string("The disc can't be loaded: ") + e.what());
		unload();
		return false;
	}
}

RETRO_API bool retro_load_game_special(unsigned, const retro_game_info*, size_t) { return false; }

RETRO_API void retro_unload_game(void)
{
	try { unload(); }
	catch(const std::exception& e) { say(RETRO_LOG_ERROR, "%s", e.what()); }
}

// A power cycle: what the console's batteries keep (the backup memory, SMEM, the clock) goes on.
RETRO_API void retro_reset(void)
{
	if(!content.loaded) return;
	try
	{
		const auto backup = std::make_unique<decltype(bus.backupRam)>(bus.backupRam);
		const auto smem = bus.smpcSmem;
		const int64_t rtcMs = bus.rtcMs;
		writeCartBackup();
		const std::vector<uint8_t> cartMemory = cart && cart->bupram ? cart->buf : std::vector<uint8_t>();
		std::unique_ptr<CdReader> disc = std::move(reader);
		powerOn(std::move(disc));
		// The tray is closed on the disc the drive held: the disk control says so.
		content.ejected = false;
		content.disc = discIndex(content.inDrive);
		bus.backupRam = *backup;
		if(cart && cart->bupram && cart->buf.size() == cartMemory.size()) std::copy(cartMemory.begin(), cartMemory.end(), cart->buf.begin());
		bus.smpcSmem = smem;
		bus.rtcMs = rtcMs;
		content.failed = false;
	}
	catch(const std::exception& e)
	{
		show(RETRO_LOG_ERROR, std::string("Reset failed: ") + e.what());
		content.failed = true;
	}
}

RETRO_API void retro_run(void)
{
	if(!content.loaded || content.failed) return;
	try
	{
		readPads();
		runFrame();
		giveVideo();
		giveAudio();
		if(framesEmulated % BACKUP_WRITE_FRAMES == 0) writeCartBackup();
	}
	catch(const std::exception& e)
	{
		show(RETRO_LOG_ERROR, std::string("The emulation stopped: ") + e.what());
		content.failed = true;
	}
	catch(...)
	{
		show(RETRO_LOG_ERROR, "The emulation stopped");
		content.failed = true;
	}
}

RETRO_API size_t retro_serialize_size(void) { return content.loaded ? content.stateBytes : 0; }

RETRO_API bool retro_serialize(void* data, size_t size)
{
	if(!content.loaded || !data) return false;
	try { return serialize(static_cast<uint8_t*>(data), size); }
	catch(const std::exception& e) { say(RETRO_LOG_ERROR, "save state: %s", e.what()); return false; }
}

RETRO_API bool retro_unserialize(const void* data, size_t size)
{
	if(!content.loaded || !data) return false;
	try
	{
		if(!unserialize(static_cast<const uint8_t*>(data), size)) return false;
		content.failed = false;
		return true;
	}
	catch(const std::exception& e) { say(RETRO_LOG_ERROR, "load state: %s", e.what()); return false; }
}

RETRO_API void retro_cheat_reset(void) {}
RETRO_API void retro_cheat_set(unsigned, bool, const char*) {}

RETRO_API unsigned retro_get_region(void) { return content.loaded && bus.isPal() ? RETRO_REGION_PAL : RETRO_REGION_NTSC; }

// The internal backup memory, 64 KB as the bus holds it: the frontend loads its file into it after retro_load_game
// and saves it from there.
RETRO_API void* retro_get_memory_data(unsigned id)
{
	return content.loaded && id == RETRO_MEMORY_SAVE_RAM ? bus.backupRam.data() : nullptr;
}

RETRO_API size_t retro_get_memory_size(unsigned id)
{
	return content.loaded && id == RETRO_MEMORY_SAVE_RAM ? bus.backupRam.size() : 0;
}
