/**
 *    Name:         debugger.cpp
 *    Description:  The debugging core of debug/debugger.h (#7) over the machine of machine/machine.h.
 *    Version:      0.5.0
 *    Created:      04-12-2026
 *    Modified:     26-12-2026 (0.5.0: #319, soundSlots), 22-12-2026 (0.4.0: #328, the DSP's ring notices), 21-12-2026 (0.3.7: #262, frameIsHeld; 0.3.6: #34, readMemory takes a page's run of memory at once; 0.3.1: #291, load keeps the BIOS and the program it put in; 0.3.2: #265, runBackToWrite: the
 *                  frame's hooks counted, a seek to one of them and the SH-2s' writes recorded in a replay; 0.3.3: #303, a disc's
 *                  1st-read program kept at load, a file past work RAM high's size not read; 0.3.4: #311, a 1st-read file CdReader::readFile refuses is no program; 0.3.5: #295, the Action Replay's flash and
 *                  Comms Link as a register region), 12-12-2026 (#233: a disc's file by the loader's own list, discFileOf; 0.2.0: #164, steps, breakpoints,
 *                  watchpoints, every processor's registers, input and save states, the frames on a thread of their own;
 *                  0.3.0: #6, frame hashes, the history of states and the step back by a run from the nearest one)
 *    Author:       Sebastian Toyos
 */
#include "debug/debugger.h"
#include "headless/mcp_files.h"
#include "machine/host_text.h"
#include "debug/event_watch.h"
#include "debug/symbols.h"
#include "debug/log_stream.h"
#include "debug/program.h"
#include "cd/cd.h"
#include "cd/cd_board.h"
#include "system_bus/write_record.h"

#include "headless/audio_out.h"
#include "m68k_core/m68k_core.h"
#include "machine/png.h"
#include "miniz.h"
#include "scsp/scsp.h"
#include "scu/scu.h"
#include "vdp1/vdp1.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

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
		constexpr size_t CD_FIRMWARE_BYTES = 0x10000;    // the CD block's SH-1 mask ROM (#179)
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

		// The CD block's status byte: the code in its low nibble, FFH a rejected command; FAD 150 is the disc's 00:02:00.
		constexpr int CD_STATUS_MASK = 0x0F, CD_REJECTED = 0xFF;
		constexpr uint32_t CD_FIRST_FAD = 150;
		constexpr uint32_t SLOT_REG_BYTES = 0x20;      // a slot's registers (ST-077-R2 p. 25, Figure 4.2)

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
			// COPR is where a drawing on the clock stands at this cycle (#146), which the read walks: the walk draws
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
				if(ec) throw DebugError("no temporary folder: " + systemText(ec));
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

		// #303: what the BIOS puts in the machine from a disc, for an ELF's symbols to be checked against: the 1st-read
		// file at the IP.BIN's 1st read address (its F0H). The file is the root's first record, which is the first by name
		// (ECMA-119 9.3 keeps a directory's records in their identifiers' order), the one writeProgramFolder replaces as a
		// program's. False, with nothing to check against, when the disc has no Saturn header or its root no file.
		//? The 1st read size (F4H) is not looked at: the whole file is taken, as a program's disc puts it whole.
		// A record's size is the disc's word: a file larger than work RAM high (1 MB, SCU User's Manual, Figure 1.3, p. 4),
		// where a 1st read goes, is no program the BIOS could load, and is not read; a file whose sectors run past the
		// image is refused by CdReader::readFile (#311).
		constexpr uint32_t FIRST_READ_MOST = 0x100000;
		bool firstReadOf(CdReader& disc, Program& program)
		{
			const CdReader::HeaderGame* header = disc.info();
			if(!header) return false;
			for(const CdReader::DirRecord& record : disc.listFiles("/"))
			{
				if(record.isDirectory || record.size > FIRST_READ_MOST) return false;
				program.address = header->firstProgAddr;
				std::optional<std::vector<uint8_t>> image = disc.readFile(record.lba, record.size);
				if(!image) return false;
				program.image = std::move(*image);
				return true;
			}
			return false;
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
			std::string why;
			if(!mcpAllows(options.within, path, why)) throw DebugError(why);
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
			// The loader's own list (#233): it refuses any other file too, but here the reason names a program's ways in.
			const DiscFile kind = discFileOf(path.filename());   // the name alone: only its extension counts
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
		// The Action Replay's flash and Comms Link (#295): registers, read as a program would (a flash read in its
		// program cycle toggles I/O6, which the bus's peek puts back).
		if(cart && !cart->flash.empty())
			map.push_back({ "cartridge-flash-link", CART_CS0_START, AR_DECODED_END, AR_DECODED_END, false, true });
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
		size_t i = 0;
		while(i < length)
		{
			const uint32_t at = from + static_cast<uint32_t>(i);
			const Region* r = regionOf(map, at);
			if(!r) throw DebugError(noRegion(at));
			if(r->registers)
			{
				out.push_back(readRegister(*r, at));
				i++;
				continue;
			}
			// Memory: the bus's own page, so the mirrors are the ones a program sees. The bytes up to the end of the
			// page or of the region are one run, the same page and region for each (#34: a snapshot of Saturn
			// Explorer's reads 3.6 MB, and finding the region byte by byte took 80 ms of it).
			const Page& page = bus.pages[at >> PAGE_SHIFT];
			if(!page.buf) throw DebugError(noRegion(at));
			const uint64_t pageEnd = (static_cast<uint64_t>(at >> PAGE_SHIFT) + 1) << PAGE_SHIFT;
			const uint64_t regionEnd = static_cast<uint64_t>(r->start) + r->size;
			const size_t run = static_cast<size_t>(std::min<uint64_t>(length - i, std::min(pageEnd, regionEnd) - at));
			const uint32_t first = at & page.mask;
			const size_t was = out.size();
			out.resize(was + run);
			if(static_cast<uint64_t>(first) + run <= static_cast<uint64_t>(page.mask) + 1)
				std::memcpy(out.data() + was, page.buf + first, run);
			else
				for(size_t k = 0; k < run; k++) out[was + k] = page.buf[(at + k) & page.mask];
			i += run;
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
		// The debugger's, not the CPU's a stop may hold (#328).
		const Initiator held = bus.initiator;
		bus.initiator = Initiator::NONE;
		for(size_t i = 0; i < bytes.size(); i++) bus.writeByte(from + static_cast<uint32_t>(i), bytes[i]);
		bus.initiator = held;
		bus.beamForget(from, static_cast<uint32_t>(bytes.size()));   // #359: seen in the whole frame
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

	std::array<SoundSlot, SOUND_SLOTS> soundSlots()
	{
		requireMachine();
		const ScspEngine* engine = bus.scspEngine;
		if(!engine) throw DebugError("no SCSP");
		std::array<SoundSlot, SOUND_SLOTS> out;
		for(size_t i = 0; i < SOUND_SLOTS; i++)
		{
			const ScspSlot& s = engine->slots[i];
			// The registers as written (ST-077-R2 p. 25, Figure 4.2: 20H bytes a slot, big-endian words).
			const auto word = [&](uint32_t off) -> int
			{
				const size_t at = i * SLOT_REG_BYTES + off;
				return bus.scspRam[at] << 8 | bus.scspRam[at + 1];
			};
			const int envelope = word(0x08), loop = word(0x0A), level = word(0x0C), sends = word(0x16);
			SoundSlot& slot = out[i];
			slot.keyOn = s.key != 0;
			slot.sounding = !s.egOff;
			slot.phase = s.ecurp & 3;
			slot.level = static_cast<uint16_t>(s.egOff ? SCSP_ENV_MASK : s.att);
			slot.position = s.egOff && s.ecurp == PHASE_RELEASE ? 0 : static_cast<uint32_t>(s.fcnt) >> SCSP_FREQ_LB;
			slot.pcm8 = s.pcm8b != 0;
			slot.loop = s.lpctl;
			slot.octave = s.oct;
			slot.fns = static_cast<uint32_t>(s.fns);
			slot.start = static_cast<uint32_t>(s.sa);
			slot.loopStart = static_cast<uint32_t>(word(0x04));
			slot.loopEnd = static_cast<uint32_t>(word(0x06));
			slot.totalLevel = level & 0xFF;
			slot.directLevel = sends >> 13 & 7;
			slot.directPan = sends >> 8 & 0x1F;
			slot.effectLevel = sends >> 5 & 7;
			slot.effectPan = sends & 0x1F;
			slot.attackRate = envelope & 0x1F;
			slot.decay1Rate = envelope >> 6 & 0x1F;
			slot.decay2Rate = envelope >> 11 & 0x1F;
			slot.releaseRate = loop & 0x1F;
			slot.decayLevel = loop >> 5 & 0x1F;
		}
		return out;
	}

	CdDrive cdDrive()
	{
		requireMachine();
		CdDrive out;
		out.board = static_cast<bool>(bus.cdBoard);
		if(!bus.cdReader || bus.smpcCdHeld) return out;
		if(bus.cdBoard)
		{
			uint16_t cr[4];
			if(!bus.cdBoard->peekResponse(cr)) return out;
			out.present = true;
			if((cr[0] >> 8) != CD_REJECTED) out.status = cr[0] >> 8 & CD_STATUS_MASK;
			uint32_t fad = 0;
			if(bus.cdBoard->driveFrame(fad)) out.fad = fad;
			out.playStart = bus.cdBoard->playStart();
			out.playEnd = bus.cdBoard->playEnd();
		}
		else
		{
			if(!bus.cd) return out;
			out.present = true;
			out.status = bus.cd->pos.status & CD_STATUS_MASK;
			out.fad = bus.cd->pos.fad;
			if(bus.cd->playCmdStart || bus.cd->playCmdEnd)
			{
				out.playStart = bus.cd->playCmdStart;
				out.playEnd = bus.cd->playCmdEnd;
			}
		}
		// FAD 150 is the image's first sector.
		if(out.fad != 0xFFFFFF && out.fad >= CD_FIRST_FAD)
			for(const auto& t : bus.cdReader->tracks)
			{
				const uint32_t lba = out.fad - CD_FIRST_FAD;
				if(lba >= t.lbaStart && lba - t.lbaStart < t.sectorsCount) out.audio = t.type == "audio";
			}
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

	std::vector<Sh2Line> disassemble(Cpu cpu, uint32_t from, size_t count, const Symbols* symbols)
	{
		requireMachine();
		const auto read = [cpu](uint32_t at, uint16_t& word)
		{
			try
			{
				const std::vector<uint8_t> bytes = readMemory(at, 2, cpu);
				word = static_cast<uint16_t>(bytes[0] << 8 | bytes[1]);
				return true;
			}
			catch(const DebugError&) { return false; }
		};
		std::function<std::string(uint32_t)> name;
		if(symbols) name = [symbols](uint32_t at) { return symbols->functionAt(at); };
		return sh2Listing(from, count, read, name);
	}

	std::vector<Sh2Line> trace(Cpu cpu, const Symbols* symbols)
	{
		std::vector<Sh2Line> lines;
		for(const uint32_t pc : pcHistory(cpu))
		{
			if(!pc) continue;    // the ring's place not written yet
			for(Sh2Line& line : disassemble(cpu, pc, 1, symbols)) lines.push_back(std::move(line));
		}
		return lines;
	}

	namespace
	{
		// A session's stop holds a frame where it stands (#164): set by Session as its last stop changes.
		bool frameHeld = false;
	}

	bool frameIsHeld() { return frameHeld; }

	Screenshot screenshot()
	{
		requireMachine();
		// The machine is saved and put back around the composition, and a state is taken between two frames only.
		if(frameHeld) throw DebugError("a stop holds the frame where it stands: a screenshot composes a whole frame, and run 1 ends it");
		Screenshot shot;
		std::string error;
		// Composing writes into chip members a save state keeps: the sprite window it reads off the VDP1's bank (#27)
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

	namespace
	{
		// FNV-1a 32, the hash chevoz_headless's --frame-hashes and --trace write (headless.cpp).
		constexpr uint32_t FNV_OFFSET = 2166136261u;
		constexpr uint32_t FNV_PRIME = 16777619u;
		uint32_t fnv1a(const uint8_t* data, size_t length)
		{
			uint32_t h = FNV_OFFSET;
			for(size_t i = 0; i < length; i++) { h ^= data[i]; h *= FNV_PRIME; }
			return h;
		}
	}

	FrameHash frameHash()
	{
		requireMachine();
		if(frameHeld) throw DebugError("a stop holds the frame where it stands: a frame hash composes a whole frame, and run 1 ends it");
		FrameHash out;
		out.frame = framesEmulated;
		std::string error;
		bool displayOff = false;
		// As screenshot: composing writes into members the state keeps, so the machine is put back after it. The state
		// is hashed as it stood before composing.
		const std::vector<uint8_t> before = saveState();
		out.state = fnv1a(before.data(), before.size());
		const bool composed = composeFrame(displayOff, error);
		if(composed)
		{
			out.width = vdp2->width;
			out.height = vdp2->height;
			out.picture = fnv1a(vdp2->fb.data(), vdp2->fb.size());
		}
		loadState(before);
		if(!composed) throw DebugError("VDP1 compose: " + error);
		return out;
	}

	// ============================================================================
	//   PROCESSORS AND THEIR REGISTERS (#164)
	// ============================================================================
	namespace
	{
		const char* const PROCESSOR_NAMES[PROCESSORS] = { "master", "slave", "m68k", "scu-dsp" };

		// SR's bits an SH-2 holds: M, Q, I3-I0, S, T, the mask LDC Rm,SR stores (sh2-ops.h, SH7604 hardware manual 2.1).
		constexpr uint32_t SH2_SR_BITS = 0x000003F3;
		// SR's bits the 68000 holds: T (15), S (13), I2-I0 (10-8) and the CCR's X N Z V C (4-0), as getSR() makes it.
		constexpr uint32_t M68K_SR_BITS = 0x0000A71F;
		// The 68000's address bus is 24 bits: its PC as the bus sees it.
		constexpr uint32_t M68K_ADDRESS_MASK = 0x00FFFFFF;
		// The DSP's program RAM is 256 words (scu.h's programRam): its PC is 8 bits.
		constexpr uint32_t DSP_PC_MASK = 0xFF;
		// AC and P are 48 bits; the engine's AD2 leaves them masked to 48 (scu.cpp, SCU_MASK48).
		constexpr uint64_t BITS48 = 0x0000FFFFFFFFFFFFull;

		enum Sh2Reg { SH2_PC = 16, SH2_PR, SH2_GBR, SH2_VBR, SH2_MACH, SH2_MACL, SH2_SR, SH2_COUNT };
		enum M68kReg { M68K_A0 = 8, M68K_SR = 16, M68K_PC, M68K_COUNT };
		enum DspReg { DSP_PC, DSP_TOP, DSP_LOP, DSP_CT0, DSP_RX = DSP_CT0 + 4, DSP_RY, DSP_RA0, DSP_WA0, DSP_AC, DSP_P, DSP_COUNT };

		std::vector<RegisterInfo> sh2Layout()
		{
			static const char* const R[16] = { "r0", "r1", "r2", "r3", "r4", "r5", "r6", "r7", "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15" };
			std::vector<RegisterInfo> out;
			for(const char* n : R) out.push_back({ n, 32 });
			for(const char* n : { "pc", "pr", "gbr", "vbr", "mach", "macl", "sr" }) out.push_back({ n, 32 });
			return out;
		}

		std::vector<RegisterInfo> m68kLayout()
		{
			static const char* const R[16] = { "d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7", "a0", "a1", "a2", "a3", "a4", "a5", "a6", "a7" };
			std::vector<RegisterInfo> out;
			for(const char* n : R) out.push_back({ n, 32 });
			out.push_back({ "sr", 16 });
			out.push_back({ "pc", 32 });
			return out;
		}

		std::vector<RegisterInfo> dspLayout()
		{
			return { { "pc", 8 }, { "top", 8 }, { "lop", 16 }, { "ct0", 6 }, { "ct1", 6 }, { "ct2", 6 }, { "ct3", 6 },
				{ "rx", 32 }, { "ry", 32 }, { "ra0", 32 }, { "wa0", 32 }, { "ac", 48 }, { "p", 48 } };
		}

		Sh2& sh2Of(Processor p)
		{
			requireMachine();
			return p == Processor::Master ? *cpu : *cpuSlave;
		}

		M68kCore& m68kOf()
		{
			requireMachine();
			if(!m68k || !m68k->cpu) throw DebugError("the 68000 isn't there: no SNDON has started it since the power-on");
			return *m68k->cpu;
		}

		ScuDspEngine& dspOf()
		{
			requireMachine();
			if(!bus.scuDsp) throw DebugError("no SCU DSP: load first");
			return *bus.scuDsp;
		}

		// The address a breakpoint and a watchpoint compare: an SH-2's cached (000) and cache-through (001) areas are
		// the same bytes (hardware manual, table 7.3), so the area bits go; the other areas are their own addresses.
		uint32_t sh2Key(uint32_t address)
		{
			const uint32_t area = address & AREA_BITS;
			return area == AREA_CACHED || area == AREA_THROUGH ? address & ~AREA_BITS : address;
		}

		uint32_t breakKey(Processor p, uint32_t address)
		{
			switch(p)
			{
				case Processor::M68k: return address & M68K_ADDRESS_MASK;
				case Processor::ScuDsp: return address & DSP_PC_MASK;
				default: return sh2Key(address);
			}
		}

		Processor processorOf(const Sh2& c) { return c.slave ? Processor::Slave : Processor::Master; }
	}

	const char* processorName(Processor p) { return PROCESSOR_NAMES[static_cast<int>(p)]; }

	bool processorFromName(const std::string& name, Processor& p)
	{
		for(int i = 0; i < PROCESSORS; i++)
			if(name == PROCESSOR_NAMES[i]) { p = static_cast<Processor>(i); return true; }
		return false;
	}

	const std::vector<RegisterInfo>& registerLayout(Processor p)
	{
		static const std::vector<RegisterInfo> sh2 = sh2Layout(), m68 = m68kLayout(), dsp = dspLayout();
		switch(p)
		{
			case Processor::M68k: return m68;
			case Processor::ScuDsp: return dsp;
			default: return sh2;
		}
	}

	std::vector<uint64_t> readRegisterFile(Processor p)
	{
		std::vector<uint64_t> out;
		if(p == Processor::M68k)
		{
			M68kCore& k = m68kOf();
			for(int32_t d : k.regs.d) out.push_back(static_cast<uint32_t>(d));
			for(int32_t a : k.regs.a) out.push_back(static_cast<uint32_t>(a));
			out.push_back(k.getSR());
			out.push_back(k.regs.pc);
			return out;
		}
		if(p == Processor::ScuDsp)
		{
			const ScuDspEngine& e = dspOf();
			out = { e.pc, e.top, e.lop, e.ct[0], e.ct[1], e.ct[2], e.ct[3], static_cast<uint32_t>(e.rx), static_cast<uint32_t>(e.ry),
				e.ra0, e.wa0, e.ac & BITS48, e.p & BITS48 };
			return out;
		}
		const Sh2& c = sh2Of(p);
		for(int32_t r : c.r) out.push_back(static_cast<uint32_t>(r));
		out.push_back(c.pc);
		out.push_back(c.pr);
		out.push_back(c.gbr);
		out.push_back(c.vbr);
		out.push_back(static_cast<uint32_t>(c.mach));
		out.push_back(static_cast<uint32_t>(c.macl));
		out.push_back(c.sr);
		return out;
	}

	void writeRegister(Processor p, size_t index, uint64_t value)
	{
		const std::vector<RegisterInfo>& layout = registerLayout(p);
		if(index >= layout.size()) throw DebugError(std::string(processorName(p)) + " has " + std::to_string(layout.size()) + " registers: no " + std::to_string(index));
		const RegisterInfo& info = layout[index];
		if(value >> info.bits) throw DebugError(std::string(processorName(p)) + " " + info.name + " is " + std::to_string(info.bits) + " bits");
		const uint32_t v32 = static_cast<uint32_t>(value);
		if(p == Processor::M68k)
		{
			M68kCore& k = m68kOf();
			if(index == M68K_SR && (v32 & ~M68K_SR_BITS)) throw DebugError("m68k sr: the 68000 holds only T, S, I2-I0 and X N Z V C (A71F)");
			if(index == M68K_PC && (v32 & 1)) throw DebugError("m68k pc: an instruction's address is even");
			if(index < M68K_A0) k.regs.d[index] = static_cast<int32_t>(v32);
			else if(index < M68K_SR) k.regs.a[index - M68K_A0] = static_cast<int32_t>(v32);
			else if(index == M68K_SR) k.setSR(v32);   // the stack pointers trade places as S changes, as on the CPU
			else k.setPC(v32);                       // refills the two prefetched words from the new PC
		}
		else if(p == Processor::ScuDsp)
		{
			ScuDspEngine& e = dspOf();
			switch(index)
			{
				case DSP_PC: e.pc = v32; break;
				case DSP_TOP: e.top = v32; break;
				case DSP_LOP: e.lop = v32; break;
				case DSP_RX: e.rx = static_cast<int32_t>(v32); break;
				case DSP_RY: e.ry = static_cast<int32_t>(v32); break;
				case DSP_RA0: e.ra0 = v32; break;
				case DSP_WA0: e.wa0 = v32; break;
				case DSP_AC: e.ac = value; break;
				case DSP_P: e.p = value; break;
				default: e.ct[index - DSP_CT0] = v32; break;
			}
		}
		else
		{
			Sh2& c = sh2Of(p);
			if(index == SH2_SR && (v32 & ~SH2_SR_BITS)) throw DebugError(std::string(processorName(p)) + " sr: an SH-2 holds only M, Q, I3-I0, S and T (3F3)");
			if(index == SH2_PC && (v32 & 1)) throw DebugError(std::string(processorName(p)) + " pc: an instruction's address is even");
			if(index < SH2_PC) c.r[index] = static_cast<int32_t>(v32);
			else switch(index)
			{
				case SH2_PC: c.pc = v32; c.invalidateFetch(); break;
				case SH2_PR: c.pr = v32; break;
				case SH2_GBR: c.gbr = v32; break;
				case SH2_VBR: c.vbr = v32; break;
				case SH2_MACH: c.mach = static_cast<int32_t>(v32); break;
				case SH2_MACL: c.macl = static_cast<int32_t>(v32); break;
				default: c.sr = v32; break;
			}
			// An idle loop is proven against a snapshot of the registers (Sh2::idleSnap): written, the proof is void,
			// and the CPU proves it again.
			c.idle = false;
			c.idleBackPC = -1;
		}
		writeCount++;
	}

	const char* stopKindName(StopKind k)
	{
		static const char* const NAMES[] = { "frames", "step", "line", "breakpoint", "watchpoint", "limit", "fault", "alert" };
		return NAMES[static_cast<int>(k)];
	}

	// ============================================================================
	//   THE SESSION'S CORE THREAD (#164)
	// ============================================================================
	// The frames run on this thread; the session's thread asks for a run (go) and waits until the core stops, at a
	// frame's end or in a hook (hold). Strictly one of the two runs at a time: the handover goes through the mutex, so
	// each sees what the other wrote. The goal (framesLeft, stepWhat...) and the session's lists are written by the
	// session's thread only while the core waits.
	struct Session::Core : FrameHooks
	{
		enum class Phase { Waiting, Go, Stopped, Quit };

		explicit Core(Session& owner) : s(owner), thread([this] { main(); }) {}
		~Core()
		{
			{ std::lock_guard<std::mutex> lk(m); phase = Phase::Quit; }
			cv.notify_all();
			if(thread.joinable()) thread.join();
		}

		Session& s;
		std::mutex m;
		std::condition_variable cv;
		Phase phase = Phase::Waiting;
		// The goal of the run asked for.
		int64_t framesLeft = 0;     // frame ends before the run is over (a held frame's end counts)
		int stepWhat = -1;          // the Processor stepped, -1 for none
		bool line = false;          // stop when a line begins
		bool unstopped = false;     // nothing stops: a held frame run to its end for a load
		bool stepArmed = false;     // the 68000 or the DSP: its next instruction hook follows one it ran
		// #6: each processor's count in the frame running, from its start: an SH-2's instructions run (sh2After with
		// one executed), the 68000's and the DSP's instruction hooks met (each before its instruction). Kept by every run
		// whose hooks count (`counting`); `countsValid` says the frame's hooks counted from its start.
		bool counting = false;
		bool countsValid = false;
		uint64_t count[PROCESSORS] = {};
		int seekWhat = -1;          // go's seek: hold when this processor's count reaches seekCount
		uint64_t seekCount = 0;
		// #265: the hooks met in the frame running, from its start, every processor's (sh2Before, sh2After, the 68000's
		// and the DSP's instruction hooks, lineBegun), counted where `count` is. A point inside a frame is one of them,
		// whichever stop held it there (a breakpoint before an SH-2's instruction is no processor's count: the other
		// SH-2 and the chips may run between the end of one of its instructions and the start of the next).
		uint64_t events = 0;
		uint64_t seekEvent = 0;     // go's seekEvent: hold at the hook that brings `events` to it; 0 for none
		// #265's recorder: the last SH-2 write overlapping [recordFrom, recordTo) in the run, and the hook after it at
		// which that write's instruction was done (its CPU's sh2After), where a watchpoint holds.
		struct Write
		{
			bool seen = false;
			int64_t frame = 0;
			uint64_t after = 0;     // `events` at that sh2After
			Processor processor = Processor::Master;
			uint32_t address = 0, size = 0, value = 0;
		};
		bool recording = false;
		uint64_t recordFrom = 0, recordTo = 0;
		uint64_t recordBefore = 0;  // a write done at this hook or later is not recorded; 0 for no end
		Write lastWrite;            // done: its sh2After was met
		Write pendingWrite[2];      // made by an instruction still running, one per SH-2
		// A watchpoint met inside an SH-2's instruction, stopped at once that instruction is done (sh2After).
		bool watchPending[2] = { false, false };
		Stop watchStop[2];
		Stop stop;                  // what the core hands back
		std::thread thread;         // last: started once the members above are made

		void main()
		{
			std::unique_lock<std::mutex> lk(m);
			for(;;)
			{
				cv.wait(lk, [this] { return phase == Phase::Go || phase == Phase::Quit; });
				if(phase == Phase::Quit) return;
				lk.unlock();
				const Stop done = runFrames();
				lk.lock();
				stop = done;
				phase = Phase::Stopped;
				cv.notify_all();
			}
		}

		// Frames from the start of one, until the goal's frames have ended. A hook may hold the thread inside one.
		Stop runFrames()
		{
			while(framesLeft > 0)
			{
				// A frame's start: a state for the history (#6), and the counts begin again. The inputs of this frame
				// come after the state, so a run from it applies them as this one does.
				if(s.historyInterval_ > 0 && !s.replaying_) s.takeSnapshot();
				for(uint64_t& n : count) n = 0;
				events = 0;
				countsValid = counting;
				for(const auto& held : s.heldInputs_) bus.ports[held.first] = held.second;
				for(const InputChange& change : s.inputs_)
					if(change.frame == framesEmulated) bus.ports[change.port] = change.controller;
				const int64_t at = framesEmulated;
				std::string fault;
				try { runFrame(); }
				catch(const M68kCore::FatalError& e) { fault = "frame " + std::to_string(at) + ": 68000: " + e.message; }
				catch(const M68kCore::Exception23& e) { fault = "frame " + std::to_string(at) + ": 68000: exception " + std::to_string(e.num); }
				catch(const std::exception& e) { fault = "frame " + std::to_string(at) + ": " + e.what(); }
				catch(...) { fault = "frame " + std::to_string(at) + ": an exception of no known type"; }
				if(!fault.empty())
				{
					s.fault_ = fault;
					Stop f;
					f.kind = StopKind::Fault;
					return f;
				}
				// A hosted session's host does its own (Host::afterFrame).
				if(!s.host_)
				{
					SciLog::flush();   // the log's lines of the frame (#92)
					// The SCSP's samples are taken every frame, as the window takes them: nobody listens here.
					AudioFrame audio;
					drainAudio(bus.scspEngine, audio);
				}
				framesLeft--;
				if(s.eventWatch_)
				{
					s.eventWatch_->frameEnd(framesEmulated);
					if(const int due = s.eventWatch_->takeStop())
					{
						Stop alert;
						alert.kind = StopKind::Alert;
						alert.id = due;
						return alert;
					}
				}
			}
			Stop done;
			done.kind = stepWhat >= 0 || line ? StopKind::Limit : StopKind::Frames;
			return done;
		}

		// Holds the core inside a frame and hands the machine to the session's thread, until it asks for a run again.
		void hold(Stop at)
		{
			at.inFrame = true;
			std::unique_lock<std::mutex> lk(m);
			stop = at;
			phase = Phase::Stopped;
			cv.notify_all();
			cv.wait(lk, [this] { return phase == Phase::Go || phase == Phase::Quit; });
		}

		const Breakpoint* breakAt(Processor p, uint32_t key)
		{
			for(Breakpoint& b : s.breakpoints_)
				if(b.processor == p && b.address == key && ++b.hits >= b.nth) return &b;
			return nullptr;
		}

		// #265: counts a hook; true when it is the one go's seekEvent asked for, and the core was held there.
		bool event(Processor p, uint32_t pc)
		{
			events++;
			if(seekEvent == 0 || events != seekEvent) return false;
			Stop at;
			at.kind = StopKind::Step;
			at.processor = p;
			at.pc = pc;
			hold(at);
			return true;
		}

		void sh2Before(Sh2& c) override
		{
			const Processor p = processorOf(c);
			if(event(p, c.pc) || unstopped) return;
			if(const Breakpoint* b = breakAt(p, sh2Key(c.pc)))
			{
				Stop at;
				at.kind = StopKind::Breakpoint;
				at.processor = p;
				at.id = b->id;
				at.pc = c.pc;
				hold(at);
			}
		}

		void sh2After(Sh2& c, bool executed) override
		{
			const Processor p = processorOf(c);
			const int i = static_cast<int>(p);
			events++;
			if(executed) count[i]++;
			// #265: the instruction that made a write the recorder looks for is done: here a watchpoint holds. One that
			// makes it at the point the record ends (recordBefore) is not before it.
			if(pendingWrite[i].seen)
			{
				if(recordBefore == 0 || events < recordBefore)
				{
					lastWrite = pendingWrite[i];
					lastWrite.after = events;
				}
				pendingWrite[i].seen = false;
			}
			if((seekEvent != 0 && events == seekEvent) || (executed && seekWhat == i && count[i] == seekCount))
			{
				Stop at;
				at.kind = StopKind::Step;
				at.processor = p;
				at.pc = c.pc;
				hold(at);
				return;
			}
			if(unstopped) return;
			if(watchPending[i])
			{
				watchPending[i] = false;
				Stop at = watchStop[i];
				at.pc = c.pc;
				hold(at);
			}
			else if(stepWhat == i && executed)
			{
				Stop at;
				at.kind = StopKind::Step;
				at.processor = p;
				at.pc = c.pc;
				hold(at);
			}
		}

		void lineBegun(int32_t begun) override
		{
			events++;
			if(seekEvent != 0 && events == seekEvent)
			{
				Stop at;
				at.kind = StopKind::Line;
				at.line = begun;
				hold(at);
				return;
			}
			if(unstopped || !line) return;
			Stop at;
			at.kind = StopKind::Line;
			at.line = begun;
			hold(at);
		}

		// The 68000's and the DSP's hooks come before each instruction: a step stops at the hook after the one that
		// followed the instruction it ran.
		void beforeInstruction(Processor p, uint32_t pc)
		{
			const int i = static_cast<int>(p);
			count[i]++;
			events++;
			if((seekEvent != 0 && events == seekEvent) || (seekWhat == i && count[i] == seekCount))
			{
				Stop at;
				at.kind = StopKind::Step;
				at.processor = p;
				at.pc = pc;
				hold(at);
				return;
			}
			if(unstopped) return;
			const Breakpoint* b = breakAt(p, breakKey(p, pc));
			bool stepped = false;
			if(stepWhat == static_cast<int>(p))
			{
				stepped = stepArmed;
				stepArmed = true;
			}
			if(!b && !stepped) return;
			Stop at;
			at.kind = b ? StopKind::Breakpoint : StopKind::Step;
			at.processor = p;
			at.id = b ? b->id : 0;
			at.pc = pc;
			hold(at);
		}

		void access(Sh2& c, uint32_t address, uint32_t size, bool write, uint32_t value)
		{
			const int i = static_cast<int>(processorOf(c));
			const uint64_t from = sh2Key(address), to = from + size;
			if(s.eventWatch_) s.eventWatch_->access(c, address, size, write, value);
			// #265: compared as a watchpoint compares, and as it reports: an instruction's first write of the range.
			if(recording && write && from < recordTo && recordFrom < to && !pendingWrite[i].seen)
			{
				Write& w = pendingWrite[i];
				w.seen = true;
				w.frame = framesEmulated;
				w.processor = processorOf(c);
				w.address = address;
				w.size = size;
				w.value = value;
			}
			if(unstopped) return;
			if(watchPending[i]) return;
			for(Watchpoint& w : s.watchpoints_)
			{
				if(!(w.processors & (1u << i)) || !(static_cast<int>(w.access) & (write ? 2 : 1))) continue;
				if(from >= static_cast<uint64_t>(w.address) + w.length || w.address >= to) continue;
				if(!w.condition.met(value)) continue;
				if(++w.hits < w.nth) continue;
				Stop& at = watchStop[i];
				at = Stop();
				at.kind = StopKind::Watchpoint;
				at.processor = processorOf(c);
				at.id = w.id;
				at.address = address;
				at.size = size;
				at.write = write;
				at.value = write ? value : 0;
				watchPending[i] = true;
				return;
			}
		}
	};

	namespace
	{
		// The hooks the chips call are plain functions (Sh2::accessHook, M68kCore::instructionHook): the session's
		// core they go to. One session per process.
		Session::Core* activeCore = nullptr;
	}

	Session::Session() = default;

	Session::~Session()
	{
		if(ringWatch_) bus.watchRing(nullptr);
		if(writeRecord_) bus.recordWrites(nullptr);
		if(!core_) return;
		try { if(loaded_ && last_.inFrame) finishFrame(); }
		catch(...) {}
		core_.reset();
		frameHooks = nullptr;
		Sh2::accessHook = nullptr;
		M68kCore::instructionHook = nullptr;
		if(bus.scuDsp) bus.scuDsp->stepHook = nullptr;
		activeCore = nullptr;
	}

	void Session::requireLoaded() const
	{
		if(!loaded_) throw DebugError("nothing is loaded: load first");
	}

	// A run. A hosted session's is made a frame at a time, between its host's two calls; a held frame's beforeFrame
	// was made before it stopped.
	Stop Session::go(int64_t frames, int stepWhat, bool line, bool unstopped, int seekWhat, uint64_t seekCount, uint64_t seekEvent)
	{
		if(!host_) return goOnce(frames, stepWhat, line, unstopped, seekWhat, seekCount, seekEvent);
		requireLoaded();
		Stop at = last_;
		keepArmed_ = false;
		for(int64_t done = 0; done < frames; done++)
		{
			if(!last_.inFrame && !host_->beforeFrame()) break;
			at = goOnce(1, stepWhat, line, unstopped, seekWhat, seekCount, seekEvent);
			keepArmed_ = true;
			if(at.inFrame)
			{
				if(!unstopped) host_->setHostPaused(true);
				break;
			}
			host_->afterFrame();
			if(at.kind == StopKind::Alert)
			{
				host_->setHostPaused(true);
				break;
			}
		}
		keepArmed_ = false;
		return at;
	}

	// A run on the core thread. The chips' hooks are set for what this run can stop at, and only then: with no
	// breakpoint, watchpoint or step to look for, a frame runs as it runs without a debugger, not even calling one.
	Stop Session::goOnce(int64_t frames, int stepWhat, bool line, bool unstopped, int seekWhat, uint64_t seekCount, uint64_t seekEvent)
	{
		requireLoaded();
		if(!core_) { core_ = std::make_unique<Core>(*this); }
		Core& c = *core_;
		activeCore = &c;
		bool sh2Breaks = false, m68kBreaks = false, dspBreaks = false;
		for(const Breakpoint& b : breakpoints_)
		{
			if(b.processor == Processor::M68k) m68kBreaks = true;
			else if(b.processor == Processor::ScuDsp) dspBreaks = true;
			else sh2Breaks = true;
		}
		const bool stepsSh2 = stepWhat == static_cast<int>(Processor::Master) || stepWhat == static_cast<int>(Processor::Slave);
		const bool watches = !watchpoints_.empty();
		// A write or an input set now since the history began: its states don't lead here any more (#6).
		if(!replaying_) checkHistory();
		const bool looks = !unstopped;
		// #6: with the history on, a run that can stop inside a frame counts every processor's instructions from the
		// frame's start, so a step back finds the point again; a seek counts always. A run that can't stop counts
		// nothing: it ends between two frames, where no count is needed.
		const bool canStop = looks && (sh2Breaks || m68kBreaks || dspBreaks || watches || stepWhat >= 0 || line);
		// #265: a seek by hook, and the recorder's runs, count too: the hooks they count are the ones a counting run meets.
		const bool counting = seekWhat >= 0 || seekEvent > 0 || c.recording || (historyInterval_ > 0 && canStop);
		frameHooks = counting || (looks && (sh2Breaks || watches || stepsSh2 || line)) ? core_.get() : nullptr;
		Sh2::accessHook = (looks && watches) || c.recording || eventWatch_ ? +[](Sh2& c2, uint32_t a, uint32_t size, bool write, uint32_t value) {
			if(activeCore) activeCore->access(c2, a, size, write, value);
		} : nullptr;
		M68kCore::instructionHook = counting || (looks && (m68kBreaks || stepWhat == static_cast<int>(Processor::M68k))) ? +[](M68kCore& k) {
			if(activeCore) activeCore->beforeInstruction(Processor::M68k, k.regs.pc);
		} : nullptr;
		// The DSP's hook (cheviman/saturn-fullset#49) is a member of the engine, which a SYSRES builds anew and hands it to (machine.cpp).
		if(bus.scuDsp)
		{
			if(counting || (looks && (dspBreaks || stepWhat == static_cast<int>(Processor::ScuDsp))))
				bus.scuDsp->stepHook = [](const ScuDspEngine&, uint32_t pc, uint32_t) {
					if(activeCore) activeCore->beforeInstruction(Processor::ScuDsp, pc);
				};
			else bus.scuDsp->stepHook = nullptr;
		}
		if(eventWatch_) eventWatch_->mute(replaying_);
		{
			std::unique_lock<std::mutex> lk(c.m);
			c.framesLeft = frames;
			c.stepWhat = stepWhat;
			c.line = line;
			c.unstopped = unstopped;
			c.seekWhat = seekWhat;
			c.seekCount = seekCount;
			c.seekEvent = seekEvent;
			// A frame held goes on with hooks that count or not as this run's: its counts mean nothing once they differ.
			if(last_.inFrame && c.counting != counting) c.countsValid = false;
			c.counting = counting;
			// Held before the 68000's or the DSP's instruction, that instruction is the step's: it runs as the core goes on.
			const bool armed = keepArmed_ && c.stepArmed;
			c.stepArmed = armed || last_.inFrame && stepWhat == static_cast<int>(last_.processor)
				&& (last_.processor == Processor::M68k || last_.processor == Processor::ScuDsp)
				&& (last_.kind == StopKind::Step || last_.kind == StopKind::Breakpoint);
			c.phase = Core::Phase::Go;
			c.cv.notify_all();
			c.cv.wait(lk, [&c] { return c.phase == Core::Phase::Stopped; });
			last_ = c.stop;
		}
		if(last_.kind == StopKind::Fault) last_.inFrame = false;
		frameHeld = last_.inFrame;
		paused_ = true;
		if(last_.kind == StopKind::Fault) throw DebugError(fault_);
		if(eventWatch_ && !replaying_ && last_.kind == StopKind::Breakpoint && last_.processor <= Processor::Slave)
			eventWatch_->breakpoint(last_.processor == Processor::Master ? *machine::cpu : *machine::cpuSlave, last_.id);
		return last_;
	}

	// A held frame run to its end with nothing stopping it, before the machine is built or loaded anew. A fault in it
	// is the old machine's and goes with it.
	void Session::finishFrame()
	{
		if(!last_.inFrame) return;
		try { go(1, -1, false, true); }
		catch(const DebugError&) {}
		last_ = Stop();
		frameHeld = false;
	}

	void Session::attach(Host& host, const DiscInfo& disc, const std::vector<uint8_t>& bios)
	{
		if(!cpu || !cpuSlave || !vdp1 || !vdp2) throw DebugError("no machine to attach to");
		host_ = &host;
		disc_ = disc;
		loadedBios_ = bios;
		// The disc's own program (#303), so a face's ELF is checked against what the disc loaded.
		if(reader)
		{
			try { hasFirstRead_ = firstReadOf(*reader, loadedProgram_); }
			catch(const std::exception&) { hasFirstRead_ = false; }
			if(!hasFirstRead_) loadedProgram_ = Program();
		}
		loaded_ = true;
		last_ = Stop();
		fault_.clear();
		frameHeld = false;
	}

	void Session::requireOwnMachine(const char* what) const
	{
		if(host_) throw DebugError(std::string(what) + ": not on the window's machine, which runs its own input and discs");
	}

	DiscInfo Session::load(const LoadOptions& options)
	{
		requireOwnMachine("load");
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

		// The core may be held inside a frame of the machine about to be taken apart.
		if(loaded_) finishFrame();
		loaded_ = false;
		paused_ = true;
		fault_.clear();
		disc_ = DiscInfo();
		last_ = Stop();
		writeCount = 0;
		inputsSet_ = 0;
		clearHistory();
		if(eventWatch_) eventWatch_->reset();
		loadedBios_.clear();
		loadedProgram_ = Program();
		loadedProgramFile_.clear();
		hasFirstRead_ = false;
		cartOverride = cartType;
		// A program's disc is built before the machine is powered, so a file that is refused leaves nothing half done.
		const std::filesystem::path given = std::filesystem::u8path(options.disc);
		std::unique_ptr<TempFolder> programFolder;
		Program program;
		bool isProgram = false;
		if(!options.disc.empty())
		{
			isProgram = programOf(options, given, program);
			if(isProgram)
			{
				programFolder = std::make_unique<TempFolder>();
				writeProgramFolder(given, program, std::filesystem::u8path(options.ip), programFolder->path, options.within);
			}
		}
		else if(options.hasAddress) throw DebugError("`address` goes with a bare binary in `disc`");
		// chevoz_headless's order (headless.cpp), so a session's frames are its frames: the machine, the BIOS, the
		// disc with its cartridge.
		std::vector<uint8_t> firmware;
		if(!options.cdblockFirmware.empty())
		{
			std::ifstream in(std::filesystem::u8path(options.cdblockFirmware), std::ios::binary);
			firmware.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
			// The mask ROM's size, so that a client can't have any other file run or read through it.
			if(firmware.size() != CD_FIRMWARE_BYTES) throw DebugError("not a CD block firmware image (64 KB): " + options.cdblockFirmware);
		}
		cdblockFirmware = firmware;
		build();
		// The bus is a new one, without the last load's watch (#328).
		ringWatch_ = options.dspRingNotices ? std::make_unique<RingWatch>() : nullptr;
		if(ringWatch_) bus.watchRing(ringWatch_.get());
		writeRecord_ = options.recordWrites ? std::make_unique<WriteRecord>() : nullptr;
		if(writeRecord_) bus.recordWrites(writeRecord_.get());
		applyBios(std::filesystem::u8path(options.bios).filename().u8string(), bios.data(), bios.size());
		if(options.disc.empty()) chooseCartridge(nullptr);
		else
		{
			// A program's disc is the temporary one just written, from files already held to `within`.
			try { reader = programFolder ? loadDiscFromCue(programFolder->path) : loadDiscFromCue(given, options.within); }
			catch(const DiscError& e) { throw DebugError(e.what()); }
			catch(const std::exception& e) { throw DebugError("disc " + options.disc + ": " + e.what()); }
			const auto* info = reader->info();
			if(info) { disc_.title = info->title; disc_.product = info->productNumber; }
			// #303: a disc's own program, read before the first frame as the loader's checks read it.
			if(!isProgram)
			{
				try { hasFirstRead_ = firstReadOf(*reader, loadedProgram_); }
				catch(const std::exception&) { hasFirstRead_ = false; }
				if(!hasFirstRead_) loadedProgram_ = Program();
			}
		}
		if(cart) disc_.cartridge = cart->name;
		// As the headless: each CPU keeps its last PCs.
		cpu->tracing = true;
		cpuSlave->tracing = true;
		loadedBios_ = bios;
		if(isProgram)
		{
			loadedProgram_ = std::move(program);
			loadedProgramFile_ = options.disc;
		}
		loaded_ = true;
		sciLog_.attach(*cpu, *cpuSlave, [](const std::string& line) { runLog().add(LogLevel::INFO, line); });
		return disc_;
	}

	int64_t Session::frame() const { return loaded_ ? framesEmulated : 0; }

	void Session::pause() { requireLoaded(); paused_ = true; if(host_) host_->setHostPaused(true); }

	void Session::resume()
	{
		requireLoaded();
		if(!fault_.empty()) throw DebugError(fault_);
		paused_ = false;
		if(host_) host_->setHostPaused(false);
	}

	Stop Session::run(int64_t frames)
	{
		requireLoaded();
		if(!fault_.empty()) throw DebugError(fault_);
		paused_ = true;
		if(host_) host_->setHostPaused(true);   // a run or a step leaves the machine paused
		if(frames <= 0) return last_;
		return go(frames, -1, false, false);
	}

	Stop Session::step(Processor p, int64_t limit)
	{
		requireLoaded();
		if(!fault_.empty()) throw DebugError(fault_);
		if(limit < 1) throw DebugError("a step's limit is at least one frame");
		if(host_) host_->setHostPaused(true);
		return go(limit, static_cast<int>(p), false, false);
	}

	Stop Session::stepLine()
	{
		requireLoaded();
		if(!fault_.empty()) throw DebugError(fault_);
		if(host_) host_->setHostPaused(true);
		// A line begins every 1,700-odd cycles; two frames' ends bound it should a SYSRES take the frame.
		return go(2, -1, true, false);
	}

	bool Session::advance()
	{
		// Hosted, the host asks for each of its frames, and its pause is what go() sets.
		if(host_) { go(1, -1, false, false); return true; }
		if(!loaded_ || paused_) return false;
		const Stop at = go(1, -1, false, false);
		// A breakpoint or a watchpoint met while running leaves the session paused there.
		paused_ = at.kind != StopKind::Frames;
		return true;
	}

	int Session::addBreakpoint(Processor p, uint32_t address, uint64_t nth)
	{
		Breakpoint b;
		b.id = nextId_++;
		b.processor = p;
		b.address = breakKey(p, address);
		b.nth = nth ? nth : 1;
		breakpoints_.push_back(b);
		return b.id;
	}

	int Session::addWatchpoint(uint32_t address, uint32_t length, Access access, unsigned processors, const WatchCondition& condition, uint64_t nth)
	{
		if(condition.set && access != Access::Write) throw DebugError("a watchpoint's condition is on the value written: access must be write");
		const unsigned sh2s = (1u << static_cast<int>(Processor::Master)) | (1u << static_cast<int>(Processor::Slave));
		if(length == 0) throw DebugError("a watchpoint's length is at least 1 byte");
		if(processors == 0 || (processors & ~sh2s)) throw DebugError("a watchpoint watches the SH-2s' accesses: master, slave or both");
		Watchpoint w;
		w.id = nextId_++;
		w.address = sh2Key(address);
		w.length = length;
		w.access = access;
		w.processors = processors;
		w.condition = condition;
		w.nth = nth ? nth : 1;
		watchpoints_.push_back(w);
		return w.id;
	}

	bool Session::removeBreakpoint(int id)
	{
		const auto at = std::find_if(breakpoints_.begin(), breakpoints_.end(), [id](const Breakpoint& b) { return b.id == id; });
		if(at == breakpoints_.end()) return false;
		breakpoints_.erase(at);
		return true;
	}

	bool Session::removeWatchpoint(int id)
	{
		const auto at = std::find_if(watchpoints_.begin(), watchpoints_.end(), [id](const Watchpoint& w) { return w.id == id; });
		if(at == watchpoints_.end()) return false;
		watchpoints_.erase(at);
		// A hit met and not yet stopped at goes with it.
		if(core_) core_->watchPending[0] = core_->watchPending[1] = false;
		return true;
	}

	void Session::setInput(int port, const Controller& controller)
	{
		if(host_ && (port == 0 || port == 1)) heldInputs_[port] = controller;
		requireLoaded();
		if(port < 0 || port >= SMPC_PORTS) throw DebugError("the SMPC has ports 0 and 1 (its ports 1 and 2)");
		bus.ports[port] = controller;
		// No frame says when it came, so no run from a state makes it again: the history begins anew (#6).
		inputsSet_++;
	}

	void Session::scheduleInput(const InputChange& change)
	{
		if(change.port < 0 || change.port >= SMPC_PORTS) throw DebugError("the SMPC has ports 0 and 1 (its ports 1 and 2)");
		// The frames that began are gone: a change for one would never be applied.
		const int64_t first = framesEmulated + (last_.inFrame ? 1 : 0);
		if(loaded_ && change.frame < first) throw DebugError("frame " + std::to_string(change.frame) + " has begun: the first a change can be set before is " + std::to_string(first));
		inputs_.push_back(change);
		// States past it are of a run without it (they are there after a step back): a run from them isn't this one.
		while(!snapshots_.empty() && snapshots_.back().frame > change.frame) snapshots_.pop_back();
	}

	std::vector<uint8_t> Session::saveState()
	{
		requireLoaded();
		if(last_.inFrame) throw DebugError("a state is taken between two frames, and a stop holds this one: run 1 ends it");
		return machine::saveState();
	}

	void Session::loadState(const std::vector<uint8_t>& bytes)
	{
		requireLoaded();
		finishFrame();
		try { machine::loadState(bytes); }
		catch(const StateError& e) { throw DebugError(std::string("state: ") + e.what()); }
		if(ringWatch_) ringWatch_->restart();
		if(machine::bus.writeRecord) machine::bus.writeRecord->restart();     // the load's, or a tracker's (#263)
		fault_.clear();
		last_ = Stop();
		paused_ = true;
		clearHistory();
		if(host_) { host_->setHostPaused(true); host_->stateLoaded(); }
	}

	// ============================================================================
	//   TIME TRAVEL (#6)
	// ============================================================================
	void Session::clearHistory()
	{
		snapshots_.clear();
		historyWrites_ = writesMade();
		historyInputs_ = inputsSet_;
	}

	void Session::checkHistory()
	{
		if(writesMade() != historyWrites_ || inputsSet_ != historyInputs_) clearHistory();
	}

	namespace
	{
		// Deflate's fastest level: a 10 MB state comes to 1-19 % of its size (measured on the SDK's stream and mic3d
		// discs, Sonic R and Daytona USA, docs/decisions.md).
		constexpr int HISTORY_LEVEL = MZ_BEST_SPEED;

		std::vector<uint8_t> deflateState(const std::vector<uint8_t>& bytes, int64_t frame)
		{
			mz_ulong packedSize = mz_compressBound(static_cast<mz_ulong>(bytes.size()));
			std::vector<uint8_t> packed(packedSize);
			if(mz_compress2(packed.data(), &packedSize, bytes.data(), static_cast<mz_ulong>(bytes.size()), HISTORY_LEVEL) != MZ_OK)
				throw DebugError("the history could not deflate frame " + std::to_string(frame) + "'s state");
			packed.resize(packedSize);
			packed.shrink_to_fit();
			return packed;
		}
	}

	// On the core thread, at a frame's start (Core::runFrames), while the session's thread waits for it.
	void Session::takeSnapshot()
	{
		if(!snapshots_.empty() && framesEmulated < snapshots_.back().frame + historyInterval_) return;
		Snapshot taken;
		taken.frame = framesEmulated;
		auto bytes = std::make_shared<const std::vector<uint8_t>>(machine::saveState());
		taken.size = bytes->size();
		// Deflated beside the frames, from the copy: the machine goes on meanwhile (docs/decisions.md has the times).
		const int64_t frame = framesEmulated;
		taken.packed = std::async(std::launch::async, [bytes, frame] { return deflateState(*bytes, frame); }).share();
		snapshots_.push_back(std::move(taken));
		while(snapshots_.size() > historyKeep_) snapshots_.pop_front();
	}

	void Session::setHistory(int64_t interval, size_t keep)
	{
		if(interval > 0) requireOwnMachine("history");
		if(interval < 0) throw DebugError("the history's interval is a number of frames, 0 to turn it off");
		if(interval > 0 && keep == 0) throw DebugError("the history keeps one state at least");
		const bool wasOn = historyInterval_ > 0;
		historyInterval_ = interval;
		historyKeep_ = interval > 0 ? keep : 0;
		if(!interval || !wasOn) clearHistory();
		while(snapshots_.size() > historyKeep_) snapshots_.pop_front();
	}

	Session::History Session::history() const
	{
		History h;
		h.interval = historyInterval_;
		h.keep = historyKeep_;
		h.states = snapshots_.size();
		for(const Snapshot& taken : snapshots_) h.bytes += taken.packed.get().size();
		if(!snapshots_.empty())
		{
			h.first = snapshots_.front().frame;
			h.last = snapshots_.back().frame;
			h.stateBytes = snapshots_.back().size;
		}
		return h;
	}

	Stop Session::seek(int64_t frame, int processor, uint64_t count, uint64_t event)
	{
		const Snapshot* from = nullptr;
		for(const Snapshot& taken : snapshots_)
			if(taken.frame <= frame) from = &taken;
		if(!from)
		{
			if(snapshots_.empty()) throw DebugError("the history holds no state yet: it begins at a frame's start, and again after a write, an input set now or a state loaded");
			throw DebugError("the history reaches back to frame " + std::to_string(snapshots_.front().frame) + "'s start: frame " + std::to_string(frame) + " is before it");
		}
		std::vector<uint8_t> bytes(from->size);
		mz_ulong size = static_cast<mz_ulong>(bytes.size());
		const std::vector<uint8_t>& packed = from->packed.get();
		if(mz_uncompress(bytes.data(), &size, packed.data(), static_cast<mz_ulong>(packed.size())) != MZ_OK || size != bytes.size())
			throw DebugError("the history's state of frame " + std::to_string(from->frame) + " does not inflate");
		finishFrame();
		replaying_ = true;
		struct Replay { bool& on; ~Replay() { on = false; } } replay{ replaying_ };
		try { machine::loadState(bytes); }
		catch(const StateError& e) { throw DebugError(std::string("state: ") + e.what()); }
		if(ringWatch_) ringWatch_->restart();
		if(machine::bus.writeRecord) machine::bus.writeRecord->restart();     // the load's, or a tracker's (#263)
		fault_.clear();
		last_ = Stop();
		frameHeld = false;
		if(frame > from->frame) go(frame - from->frame, -1, false, true);
		if(event == 0 && (processor < 0 || count == 0)) return last_;
		const Stop at = event ? go(1, -1, false, true, -1, 0, event) : go(1, -1, false, true, processor, count);
		// The run from the state is the run that was made, or the machine is not deterministic: a member the state
		// misses, found by bisecting frames from here (tests/debug/rewind.py), never covered.
		if(!at.inFrame)
			throw DebugError("the run from frame " + std::to_string(from->frame) + "'s state ended frame " + std::to_string(frame)
				+ " before " + (event ? "hook " + std::to_string(event) : std::string(processorName(static_cast<Processor>(processor))) + " made count " + std::to_string(count))
				+ ": the replay is not the run (#6)");
		return at;
	}

	uint64_t Session::countOfFrame(int64_t frame, Processor p)
	{
		seek(frame, -1, 0);
		replaying_ = true;
		struct Replay { bool& on; ~Replay() { on = false; } } replay{ replaying_ };
		// A seek that never arrives counts the whole frame.
		go(1, -1, false, true, static_cast<int>(p), UINT64_MAX);
		return core_->count[static_cast<int>(p)];
	}

	Stop Session::stepBack(Processor p, int64_t limit)
	{
		requireOwnMachine("step_back");
		requireLoaded();
		if(historyInterval_ <= 0) throw DebugError("the history is off: setHistory turns it on (MCP: history)");
		checkHistory();
		const int i = static_cast<int>(p);
		const bool sh2 = p == Processor::Master || p == Processor::Slave;
		int64_t frame = framesEmulated;
		uint64_t ran = 0;
		if(last_.inFrame)
		{
			if(!core_ || !core_->countsValid)
				throw DebugError("this frame's instructions weren't counted from its start (the history was turned on, or the run's stops changed, inside it): step back a frame first");
			ran = core_->count[i];
			// Held at the 68000's or the DSP's own hook, before the instruction there: that one hasn't run.
			if(!sh2 && ran > 0 && last_.processor == p && (last_.kind == StopKind::Step || last_.kind == StopKind::Breakpoint)) ran--;
		}
		for(int64_t back = 0; ran == 0; back++)
		{
			if(back >= limit) throw DebugError(std::string(processorName(p)) + " ran no instruction in the " + std::to_string(limit) + " frames before");
			if(--frame < 0) throw DebugError(std::string(processorName(p)) + " ran no instruction since the power-on");
			ran = countOfFrame(frame, p);
		}
		// Undo instruction `ran`: an SH-2 stands right after the one before it (or at the frame's start when it was the
		// first), where a step that ran it started; the 68000 and the DSP at their hook before it, where theirs did.
		return seek(frame, i, sh2 ? ran - 1 : ran);
	}

	Stop Session::runBackToWrite(uint32_t address, uint32_t length)
	{
		requireOwnMachine("run_back_to_write");
		requireLoaded();
		if(length == 0) throw DebugError("a write's range is at least 1 byte");
		if(historyInterval_ <= 0) throw DebugError("the history is off: setHistory turns it on (MCP: history)");
		checkHistory();
		if(snapshots_.empty()) throw DebugError("the history holds no state yet: it begins at a frame's start, and again after a write, an input set now or a state loaded");
		if(!core_) core_ = std::make_unique<Core>(*this);
		Core& c = *core_;
		// The point: inside a frame, the hook it is held at, whatever held it; between two, the end of the frame before.
		const Stop was = last_;
		const int64_t here = framesEmulated;
		uint64_t point = 0;
		if(was.inFrame)
		{
			if(!c.countsValid)
				throw DebugError("this frame's hooks weren't counted from its start (the history was turned on, or the run's stops changed, inside it): step back a frame first");
			point = c.events;
		}
		const int64_t lastFrame = was.inFrame ? here : here - 1;
		const int64_t oldest = snapshots_.front().frame;
		const uint64_t from = sh2Key(address);
		char range[64];
		std::snprintf(range, sizeof range, "%08X-%08X", address, static_cast<uint32_t>(address + length - 1));
		Core::Write found;
		if(lastFrame >= oldest)
		{
			// Each state's frames run once, from the latest state back: the first run that sees a write has the last one.
			// The states are walked by frame, not by index: a seek loads one of them and they stay as they are.
			std::vector<std::pair<int64_t, int64_t>> spans;      // [first, last] frames of each state's run
			for(size_t s = 0; s < snapshots_.size(); s++)
			{
				const int64_t first = snapshots_[s].frame;
				if(first > lastFrame) break;
				const int64_t end = s + 1 < snapshots_.size() ? std::min(lastFrame, snapshots_[s + 1].frame - 1) : lastFrame;
				spans.emplace_back(first, end);
			}
			struct Recording
			{
				Core& c;
				bool& replaying;
				~Recording() { c.recording = false; c.recordBefore = 0; replaying = false; }
			};
			for(auto span = spans.rbegin(); span != spans.rend() && !found.seen; ++span)
			{
				seek(span->first, -1, 0);
				replaying_ = true;
				Recording guard{ c, replaying_ };
				c.recording = true;
				c.recordFrom = from;
				c.recordTo = from + length;
				c.recordBefore = 0;
				c.lastWrite = Core::Write();
				c.pendingWrite[0] = c.pendingWrite[1] = Core::Write();
				// The frames that end before the point run whole; the point's own frame runs to the point's hook.
				const bool cut = was.inFrame && span->second == here;
				const int64_t whole = span->second - span->first + (cut ? 0 : 1);
				if(whole > 0) go(whole, -1, false, true);
				if(cut)
				{
					c.recordBefore = point;
					if(!go(1, -1, false, true, -1, 0, point).inFrame)
						throw DebugError("the run from frame " + std::to_string(span->first) + "'s state ended frame " + std::to_string(here)
							+ " before hook " + std::to_string(point) + ": the replay is not the run (#6)");
				}
				found = c.lastWrite;
			}
		}
		if(!found.seen)
		{
			// Where it was: the point found again, as the stop that held it there.
			if(lastFrame >= oldest)
			{
				if(was.inFrame)
				{
					seek(here, -1, 0, point);
					last_ = was;
					frameHeld = true;
				}
				else
				{
					seek(here, -1, 0);
					last_ = was;
				}
			}
			throw DebugError(std::string("no SH-2 wrote ") + range + " since frame " + std::to_string(oldest)
				+ "'s start, the history's oldest state: the machine is where it was");
		}
		Stop at = seek(found.frame, -1, 0, found.after);
		if(at.processor != found.processor)
			throw DebugError("the run to the write of frame " + std::to_string(found.frame) + " held at another processor's hook: the replay is not the run (#6)");
		at.kind = StopKind::Watchpoint;
		at.id = 0;
		at.address = found.address;
		at.size = found.size;
		at.write = true;
		at.value = found.value;
		last_ = at;
		return last_;
	}

	Stop Session::stepBackFrame()
	{
		requireOwnMachine("step_back");
		requireLoaded();
		if(historyInterval_ <= 0) throw DebugError("the history is off: setHistory turns it on (MCP: history)");
		checkHistory();
		const int64_t frame = last_.inFrame ? framesEmulated : framesEmulated - 1;
		if(frame < 0) throw DebugError("frame 0 starts at the power-on: there is no frame before it");
		return seek(frame, -1, 0);
	}
}
}
