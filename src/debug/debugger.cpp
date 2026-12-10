/**
 *    Name:         debugger.cpp
 *    Description:  The debugging core of debug/debugger.h (#11) over the machine of machine/machine.h.
 *    Version:      0.1.1
 *    Created:      04-12-2026
 *    Modified:     10-12-2026 (#632: a disc's file by the loader's own list, discFileOf)
 *    Author:       Sebastian Toyos
 */
#include "debug/debugger.h"
#include "debug/program.h"

#include "headless/audio_out.h"
#include "m68k_core/m68k_core.h"
#include "machine/png.h"
#include "scsp/scsp.h"
#include "vdp1/vdp1.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>

namespace saturn
{
namespace debug
{
	namespace
	{
		using namespace saturn::machine;

		// The SH7604's address spaces (hardware manual, table 7.3): bits 31-29 pick the area. 000 (cached) and 001
		// (cache-through) reach the external bus at the low 27 bits; the rest is the CPU's own.
		constexpr uint32_t AREA_BITS = 0xE0000000;
		constexpr uint32_t AREA_CACHED = 0x00000000;
		constexpr uint32_t AREA_THROUGH = 0x20000000;
		constexpr uint32_t BUS_MASK = 0x07FFFFFF;
		constexpr uint32_t BUS_SIZE = 0x08000000;
		constexpr int PAGE_SHIFT = 16;      // the bus's page table: 64 KB pages (bus.h)

		// The ranges are the ones the bus decodes (SystemBus::_buildPages and _mmioReadDevice), whose addresses are the
		// Saturn's memory map (SCU User's Manual, Figure 1.3, p. 4; ST-169-R1 for the SMPC's).
		constexpr uint32_t BIOS_AT = 0x00000000, BIOS_BYTES = 0x80000;
		constexpr uint32_t SMPC_AT = 0x00100000, SMPC_RANGE = 0x80000;
		constexpr uint32_t BACKUP_AT = 0x00180000, BACKUP_RANGE = 0x80000;
		constexpr uint32_t WRAM_LOW_AT = 0x00200000, WRAM_BYTES = 0x100000;
		constexpr uint32_t SOUND_AT = 0x05A00000, SOUND_RANGE = 0x100000;
		constexpr uint32_t SCSP_AT = 0x05B00000, SCSP_RANGE = 0x100000;
		constexpr uint32_t VDP1_VRAM_AT = 0x05C00000, VDP1_VRAM_BYTES = 0x80000;
		constexpr uint32_t VDP1_FB_AT = 0x05C80000, VDP1_FB_RANGE = 0x80000;
		constexpr uint32_t VDP1_REGS_AT = 0x05D00000, VDP1_REGS_RANGE = 0x80000;
		constexpr uint32_t VDP2_VRAM_AT = 0x05E00000, VDP2_VRAM_BYTES = 0x80000;
		constexpr uint32_t CRAM_AT = 0x05F00000, CRAM_RANGE = 0x80000;
		constexpr uint32_t VDP2_REGS_AT = 0x05F80000, VDP2_REGS_RANGE = 0x40000;
		constexpr uint32_t SCU_REGS_AT = 0x05FE0000, SCU_REGS_RANGE = 0x10000;
		constexpr uint32_t WRAM_HIGH_AT = 0x06000000, WRAM_HIGH_RANGE = 0x2000000;
		// The CD block's registers (the A-bus's CS2) and its data port; the store is the 16 registers, 4 bytes apart.
		constexpr uint32_t CD_AT = 0x05890000, CD_RANGE = 0x10000, CD_BYTES = 0x40;
		constexpr uint32_t CD_DATA_AT = 0x05818000, CD_DATA_BYTES = 4;
		// Each SH-2's own areas (table 7.3): the address array and the data array fill their partitions with mirrors
		// of the 1 KB and 4 KB behind them (8.4.8, 8.4.9), and the on-chip registers are the top 512 bytes.
		constexpr uint32_t ADDRESS_ARRAY_AT = 0x60000000, PARTITION_BYTES = 0x20000000, ADDRESS_ARRAY_BYTES = 0x400;
		constexpr uint32_t DATA_ARRAY_AT = 0xC0000000, DATA_ARRAY_BYTES = 0x1000;
		constexpr uint32_t ONCHIP_AT = 0xFFFFFE00, ONCHIP_BYTES = 0x200;
		// The VDP1's COPR, two bytes of its registers: reading it walks the drawing in progress (ST-013-R3, 4.8).
		constexpr uint32_t COPR_END = VDP1_COPR + 2;

		uint64_t writeCount = 0;

		void requireMachine()
		{
			if(!cpu || !cpuSlave || !vdp1 || !vdp2) throw DebugError("no machine: load first");
		}

		std::string hex8(uint32_t v)
		{
			char text[9];
			std::snprintf(text, sizeof(text), "%08X", v);
			return text;
		}

		// One byte of a register region, as a program would read it now.
		uint8_t readRegister(const Region& r, uint32_t at)
		{
			// COPR is where a drawing on the clock stands at this cycle (#387), which the read walks: the walk draws
			// into the framebuffer and moves events, so the whole machine is kept and put back, as screenshot() does.
			if(r.start == VDP1_REGS_AT && (at & (r.store - 1)) >= VDP1_COPR && (at & (r.store - 1)) < COPR_END && vdp1->walkPending())
			{
				const std::vector<uint8_t> before = saveState();
				// Loading the state just saved changes nothing, so a state loadState refuses is found out before the
				// walk, and not after it.
				try { loadState(before); }
				catch(const std::exception& e) { throw DebugError(std::string("COPR mid-drawing: the machine can't be put back: ") + e.what()); }
				const uint8_t value = bus.readByte(at);
				loadState(before);
				return value;
			}
			uint8_t value = 0;
			const char* why = nullptr;
			if(!bus.peekByte(at, value, why)) throw DebugError("address " + hex8(at) + ": " + why);
			return value;
		}

		// `length` bytes from `address` of `which`'s own areas. TEMP goes along the run, as the program's reads of FRC
		// and FICR, upper byte first, make it.
		std::vector<uint8_t> readOwn(uint32_t address, size_t length, Cpu which)
		{
			const Sh2& c = which == Cpu::Master ? *cpu : *cpuSlave;
			if(length > 0 && length - 1 > UINT32_MAX - address)
				throw DebugError("address " + hex8(address) + ", " + std::to_string(length) + " bytes: past FFFFFFFF");
			std::vector<uint8_t> out;
			out.reserve(length);
			uint8_t temp = c.frt.temp;
			for(size_t i = 0; i < length; i++)
			{
				const uint32_t at = address + static_cast<uint32_t>(i);
				if(!c.peekable(at))
					throw DebugError("address " + hex8(at) + ": nothing to read there (the purge area is written only, "
						"80000000-BFFFFFFF is reserved, the on-chip registers start at FFFFFE00)");
				out.push_back(c.peekByte(at, temp));
			}
			return out;
		}

		const Region* regionOf(const std::vector<Region>& map, uint32_t at)
		{
			for(const Region& r : map)
				if(at >= r.start && at - r.start < r.size) return &r;
			return nullptr;
		}

		// The bus address of an SH-2 address, with the whole range checked to be on the external bus.
		uint32_t busAddress(uint32_t address, size_t length)
		{
			const uint32_t area = address & AREA_BITS;
			if(area != AREA_CACHED && area != AREA_THROUGH)
				throw DebugError("address " + hex8(address) + ": the SH-2's own areas (cache arrays, on-chip modules) are not writable");
			const uint32_t at = address & ~AREA_BITS;
			if(at >= BUS_SIZE || length > BUS_SIZE - at)
				throw DebugError("address " + hex8(address) + ", " + std::to_string(length) + " bytes: past the bus's 27 bits");
			return at & BUS_MASK;
		}

		std::string noRegion(uint32_t at)
		{
			return "address " + hex8(at) + ": nothing is served there (see the memory map)";
		}

		namespace fs = std::filesystem;

		// A folder of our own in the system's temporary one, removed with what it holds when this goes.
		struct TempFolder
		{
			fs::path path;
			TempFolder()
			{
				std::error_code ec;
				const fs::path root = fs::temp_directory_path(ec);
				if(ec) throw DebugError("no temporary folder: " + ec.message());
				const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
				for(int i = 0; i < 100; i++)
				{
					const fs::path at = root / ("saturn-load-" + std::to_string(stamp) + "-" + std::to_string(i));
					if(fs::create_directory(at, ec)) { path = at; return; }
				}
				throw DebugError("can't make a temporary folder in " + root.u8string());
			}
			~TempFolder()
			{
				std::error_code ignored;
				if(!path.empty()) fs::remove_all(path, ignored);
			}
		};

		// A loose image's system ID, at the start of its first sector (2048 bytes each) or past the sync and header of
		// a raw one (2352): what a Saturn disc says it is (ISO sector 0; the BIOS reads it there).
		bool isSaturnImage(const fs::path& file)
		{
			std::ifstream in(file, std::ios::binary);
			char head[32] = {};
			in.read(head, sizeof head);
			constexpr char ID[] = "SEGA SEGASATURN ";
			constexpr size_t ID_BYTES = sizeof ID - 1, RAW_SECTOR_USER_AT = 16;
			return std::memcmp(head, ID, ID_BYTES) == 0 || std::memcmp(head + RAW_SECTOR_USER_AT, ID, ID_BYTES) == 0;
		}

		// Whether `disc` is a program to be put on a disc (an ELF, or a binary with its address), and the program if so.
		// False for a disc; a file that is neither throws with the reason.
		bool programOf(const LoadOptions& options, const fs::path& path, Program& program)
		{
			std::error_code ec;
			if(!fs::is_regular_file(path, ec))
			{
				if(options.hasAddress) throw DebugError(options.disc + ": no such file");
				return false;
			}
			if(isElf(path))
			{
				if(options.hasAddress) throw DebugError(options.disc + ": an ELF says where it goes: no `address`");
				program = readElf(path);
				return true;
			}
			if(options.hasAddress)
			{
				program = readBinary(path, options.address);
				return true;
			}
			std::string ext = path.extension().u8string();
			std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			// The loader's own list (#632): it refuses any other file too, but here the reason names a program's ways in.
			const DiscFile kind = discFileOf(path.filename().u8string());   // the name alone: only its extension counts
			if(kind == DiscFile::NONE)
				throw DebugError(options.disc + ": neither a disc (.cue, .chd, .iso, .bin, .img or a folder), nor an ELF; a bare "
					"binary needs its load `address`");
			if(kind == DiscFile::IMAGE && ext != ".iso" && !isSaturnImage(path))
				throw DebugError(options.disc + ": no Saturn disc image (no SEGA SEGASATURN system ID); a bare binary needs "
					"its load `address`");
			return false;
		}
	}

	std::vector<Region> memoryMap()
	{
		requireMachine();
		std::vector<Region> map = {
			{ "bios", BIOS_AT, BIOS_BYTES, BIOS_BYTES, false, false },
			{ "smpc-regs", SMPC_AT, SMPC_RANGE, static_cast<uint32_t>(bus.smpc.size()), false, true },
			{ "backup", BACKUP_AT, BACKUP_RANGE, static_cast<uint32_t>(bus.backupRam.size()), true, false },
			{ "wram-low", WRAM_LOW_AT, WRAM_BYTES, static_cast<uint32_t>(bus.wramLow.size()), true, false },
			{ "sound-ram", SOUND_AT, SOUND_RANGE, static_cast<uint32_t>(bus.soundRam.size()), true, false },
			{ "scsp-regs", SCSP_AT, SCSP_RANGE, static_cast<uint32_t>(bus.scspRam.size()), false, true },
			{ "vdp1-vram", VDP1_VRAM_AT, VDP1_VRAM_BYTES, static_cast<uint32_t>(bus.vdp1Vram.size()), true, false },
			{ "vdp1-framebuffer", VDP1_FB_AT, VDP1_FB_RANGE, static_cast<uint32_t>(bus.vdp1Fb.size()), false, false },
			{ "vdp1-regs", VDP1_REGS_AT, VDP1_REGS_RANGE, static_cast<uint32_t>(bus.vdp1Regs.size()), false, true },
			{ "vdp2-vram", VDP2_VRAM_AT, VDP2_VRAM_BYTES, static_cast<uint32_t>(bus.vdp2Vram.size()), true, false },
			{ "cram", CRAM_AT, CRAM_RANGE, static_cast<uint32_t>(bus.cram.size()), true, false },
			{ "vdp2-regs", VDP2_REGS_AT, VDP2_REGS_RANGE, static_cast<uint32_t>(bus.vdp2Regs.size()), false, true },
			{ "scu-regs", SCU_REGS_AT, SCU_REGS_RANGE, static_cast<uint32_t>(bus.scuRegs.size()), false, true },
			{ "wram-high", WRAM_HIGH_AT, WRAM_HIGH_RANGE, static_cast<uint32_t>(bus.wramHigh.size()), true, false },
			{ "cd-data", CD_DATA_AT, CD_DATA_BYTES, CD_DATA_BYTES, false, true },
			{ "cd-regs", CD_AT, CD_RANGE, CD_BYTES, false, true },
			{ "sh2-address-array", ADDRESS_ARRAY_AT, PARTITION_BYTES, ADDRESS_ARRAY_BYTES, false, false, true },
			{ "sh2-data-array", DATA_ARRAY_AT, PARTITION_BYTES, DATA_ARRAY_BYTES, false, false, true },
			{ "sh2-onchip", ONCHIP_AT, ONCHIP_BYTES, ONCHIP_BYTES, false, true, true },
		};
		// The cartridge's memory, as it gives its pages to the bus.
		if(cart)
			for(const auto& p : cart->pages())
				map.push_back({ "cartridge", p.start, p.end - p.start, p.mask + 1, !p.ro, false });
		return map;
	}

	std::vector<uint8_t> readMemory(uint32_t address, size_t length, Cpu which)
	{
		const std::vector<Region> map = memoryMap();
		const uint32_t area = address & AREA_BITS;
		if(area != AREA_CACHED && area != AREA_THROUGH) return readOwn(address, length, which);
		const uint32_t from = busAddress(address, length);
		std::vector<uint8_t> out;
		out.reserve(length);
		for(size_t i = 0; i < length; i++)
		{
			const uint32_t at = from + static_cast<uint32_t>(i);
			const Region* r = regionOf(map, at);
			if(!r) throw DebugError(noRegion(at));
			if(r->registers)
			{
				out.push_back(readRegister(*r, at));
				continue;
			}
			// Memory: the bus's own page, so the mirrors are the ones a program sees.
			const Page& page = bus.pages[at >> PAGE_SHIFT];
			if(!page.buf) throw DebugError(noRegion(at));
			out.push_back(page.buf[at & page.mask]);
		}
		return out;
	}

	void writeMemory(uint32_t address, const std::vector<uint8_t>& bytes)
	{
		const std::vector<Region> map = memoryMap();
		const uint32_t from = busAddress(address, bytes.size());
		// All of them checked before any is written: a refused write changes nothing.
		for(size_t i = 0; i < bytes.size(); i++)
		{
			const uint32_t at = from + static_cast<uint32_t>(i);
			const Region* r = regionOf(map, at);
			if(!r) throw DebugError(noRegion(at));
			if(!r->writable || !bus.pages[at >> PAGE_SHIFT].buf)
				throw DebugError("address " + hex8(at) + ": " + r->name + " is not writable");
		}
		for(size_t i = 0; i < bytes.size(); i++) bus.writeByte(from + static_cast<uint32_t>(i), bytes[i]);
		if(!bytes.empty()) writeCount++;
	}

	uint64_t writesMade() { return writeCount; }

	Registers readRegisters(Cpu which)
	{
		requireMachine();
		const Sh2& c = which == Cpu::Master ? *cpu : *cpuSlave;
		Registers out{};
		for(size_t i = 0; i < c.r.size(); i++) out.r[i] = static_cast<uint32_t>(c.r[i]);
		out.pc = c.pc;
		out.pr = static_cast<uint32_t>(c.pr);
		out.gbr = static_cast<uint32_t>(c.gbr);
		out.vbr = static_cast<uint32_t>(c.vbr);
		out.sr = static_cast<uint32_t>(c.sr);
		out.mach = static_cast<uint32_t>(c.mach);
		out.macl = static_cast<uint32_t>(c.macl);
		out.cycles = c.cycles;
		out.running = which == Cpu::Master || bus.smpcSlaveOn;
		out.halted = c.halted;
		out.sleeping = c.sleeping;
		return out;
	}

	std::array<uint32_t, PC_HISTORY> pcHistory(Cpu which)
	{
		requireMachine();
		const Sh2& c = which == Cpu::Master ? *cpu : *cpuSlave;
		static_assert(PC_HISTORY == std::tuple_size<decltype(Sh2::histPc)>::value);
		std::array<uint32_t, PC_HISTORY> out{};
		for(size_t i = 0; i < PC_HISTORY; i++) out[i] = static_cast<uint32_t>(c.histPc[(static_cast<size_t>(c.histIdx) + i) % PC_HISTORY]);
		return out;
	}

	Screenshot screenshot()
	{
		requireMachine();
		Screenshot shot;
		std::string error;
		// Composing writes into chip members a save state keeps: the sprite window it reads off the VDP1's bank (#132)
		// and the VDPs' output buffers (measured: after a shot of a 320x224 frame the state was 71,680 bytes longer,
		// and 931,848 bytes still differed with the sprite window put back). So the machine is saved before and put
		// back after: observing never changes it, and every shot is composed as --png composes after the last frame,
		// whatever was shot before.
		const std::vector<uint8_t> before = saveState();
		const bool composed = composeFrame(shot.displayOff, error);
		if(composed)
		{
			shot.width = vdp2->width;
			shot.height = vdp2->height;
			shot.png = encodePng(shot.width, shot.height, vdp2->fb);
		}
		loadState(before);
		if(!composed) throw DebugError("VDP1 compose: " + error);
		return shot;
	}

	void Session::requireLoaded() const
	{
		if(!loaded_) throw DebugError("nothing is loaded: load first");
	}

	DiscInfo Session::load(const LoadOptions& options)
	{
		int cartType = CART_BY_SERIAL;
		if(!options.cart.empty())
		{
			for(const CartOption& c : CART_OPTIONS)
				if(options.cart == c.name) cartType = c.type;
			if(cartType == CART_BY_SERIAL) throw DebugError("cart " + options.cart + ": not a cartridge");
		}
		std::ifstream biosFile(std::filesystem::u8path(options.bios), std::ios::binary);
		if(options.bios.empty() || !biosFile.is_open()) throw DebugError("can't open the BIOS file: " + options.bios);
		const std::vector<uint8_t> bios((std::istreambuf_iterator<char>(biosFile)), std::istreambuf_iterator<char>());
		// Stricter than the command line: here the path comes from a client, and what is loaded as the BIOS can be read
		// back from address 0, so any file would be.
		if(bios.size() != BIOS_BYTES) throw DebugError("not a BIOS file (512 KB): " + options.bios);

		loaded_ = false;
		paused_ = true;
		fault_.clear();
		disc_ = DiscInfo();
		writeCount = 0;
		cartOverride = cartType;
		// A program's disc is built before the machine is powered, so a file that is refused leaves nothing half done.
		const std::filesystem::path given = std::filesystem::u8path(options.disc);
		std::unique_ptr<TempFolder> programFolder;
		if(!options.disc.empty())
		{
			Program program;
			if(programOf(options, given, program))
			{
				programFolder = std::make_unique<TempFolder>();
				writeProgramFolder(given, program, std::filesystem::u8path(options.ip), programFolder->path);
			}
		}
		else if(options.hasAddress) throw DebugError("`address` goes with a bare binary in `disc`");
		// chevoz_headless's order (headless.cpp), so a session's frames are its frames: the machine, the BIOS, the
		// disc with its cartridge.
		build();
		applyBios(std::filesystem::u8path(options.bios).filename().u8string(), bios.data(), bios.size());
		if(options.disc.empty()) chooseCartridge(nullptr);
		else
		{
			// The path arrives as UTF-8 (a JSON message's); the loader takes the host's narrow encoding, as argv gives it.
			try { reader = loadDiscFromCue((programFolder ? programFolder->path : given).string()); }
			catch(const DiscError& e) { throw DebugError(e.what()); }
			catch(const std::exception& e) { throw DebugError("disc " + options.disc + ": " + e.what()); }
			const auto* info = reader->info();
			if(info) { disc_.title = info->title; disc_.product = info->productNumber; }
		}
		if(cart) disc_.cartridge = cart->name;
		// As the headless: each CPU keeps its last PCs.
		cpu->tracing = true;
		cpuSlave->tracing = true;
		loaded_ = true;
		return disc_;
	}

	int64_t Session::frame() const { return loaded_ ? framesEmulated : 0; }

	void Session::pause() { requireLoaded(); paused_ = true; }

	void Session::resume()
	{
		requireLoaded();
		if(!fault_.empty()) throw DebugError(fault_);
		paused_ = false;
	}

	void Session::oneFrame()
	{
		const int64_t at = framesEmulated;
		try { runFrame(); }
		catch(const M68kCore::FatalError& e) { fault_ = "frame " + std::to_string(at) + ": 68000: " + e.message; }
		catch(const M68kCore::Exception23& e) { fault_ = "frame " + std::to_string(at) + ": 68000: exception " + std::to_string(e.num); }
		catch(const std::exception& e) { fault_ = "frame " + std::to_string(at) + ": " + e.what(); }
		if(!fault_.empty()) { paused_ = true; throw DebugError(fault_); }
		// The SCSP's samples are taken every frame, as the window takes them: nobody listens here.
		AudioFrame audio;
		drainAudio(bus.scspEngine, audio);
	}

	void Session::run(int64_t frames)
	{
		requireLoaded();
		if(!fault_.empty()) throw DebugError(fault_);
		paused_ = true;
		for(int64_t i = 0; i < frames; i++) oneFrame();
	}

	bool Session::advance()
	{
		if(!loaded_ || paused_) return false;
		oneFrame();
		return true;
	}
}
}
