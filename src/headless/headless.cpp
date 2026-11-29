/**
 *    Name:         headless.cpp
 *    Description:  Runs the native emulator without a window, frame by frame; a line-for-line port of htmlsaturn's headless.mjs.
 *    Version:      0.8.13
 *    Created:      17-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */

#include "sh2/sh2.h"
#include "scheduler/scheduler.h"
#include "system_bus/system_bus.h"
#include "vdp1/vdp1.h"
#include "vdp2/vdp2.h"
#include "m68k/m68k.h"
#include "cd/cd.h"
#include "cart/cart.h"
#include "scsp/scsp.h"
#include "headless/frame_io.h"
#include "headless/audio_out.h"
#include "headless/scsp_keys.h"
#include "headless/smem_io.h"
#include "headless/sci_out.h"
#include "headless/mednafen_debug.h"
#include "headless/vdp2_reads.h"
#include "headless/disc_folder.h"

#include <iostream>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#include <map>
#include <memory>
#include <filesystem>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <iomanip>
#include <chrono>
#include <algorithm>
#include <cctype>

namespace fs = std::filesystem;
using namespace saturn;

namespace
{
	// ============================================================================
	//   GLOBAL STATE AND TIMING CONSTANTS (ported from index.html as is).
	// ============================================================================
	static SystemBus bus;
	static Scheduler plan;
	static std::unique_ptr<Sh2> cpu;
	static std::unique_ptr<Sh2> cpuSlave;
	static Vdp2* vdp2 = nullptr;
	static Vdp1* vdp1 = nullptr;
	static bool biosLoaded = false;
	static std::unique_ptr<M68k> m68k;
	static std::unique_ptr<CdReader> reader;     // the disc must outlive the run
	static std::unique_ptr<Cartridge> cart;      // same for the cartridge (bus.putCartridge keeps a pointer)
	static int64_t framesEmulated = 0;

	static const int32_t HISTORY_PC_SIZE = 64;
	static std::vector<int32_t> pcHistory(HISTORY_PC_SIZE, 0);
	static int32_t historyPcWritten = 0;

	static const int32_t HZ_AUDIO = 44100;
	static const int32_t HZ_M68K = HZ_AUDIO * 256;

	// TVMD (VDP2 180000H, ST-058-R2 p. 16): LSMD bits 7-6, 3 = double-density interlace (#211).
	static const uint32_t HEADLESS_TVMD = 0x00;
	static const int HEADLESS_LSMD_SHIFT = 6;
	static const int HEADLESS_LSMD_MASK = 0x3;
	static const int HEADLESS_LSMD_DOUBLE = 3;

	struct RegionInfo
	{
		std::string name;
		int32_t vertical;
	};

	// The field in progress (#197): its lines and its SH-2 cycles, from the bus (latchFieldTiming) as the frame
	// starts, by region and HRESO. They used to be a constant per region (447,443 and 537,482 cycles), agreeing
	// with neither the bus's lines nor the console.
	static int32_t fieldLines = 0;
	static int64_t fieldCycles = 0;
	// What each SH-2 ran past the last segment's end, charged to the next segment (#197). An instruction, or a dry
	// jump, can end past the segment; that overshoot was never charged, so the CPU ran more cycles a field than
	// the field has: 447,522.99 against the 447,443 it was given, measured with sdk/tests/field_length.
	static int64_t masterAhead = 0;
	static int64_t slaveAhead = 0;

	static RegionInfo REGIONS_ntsc;
	static RegionInfo REGIONS_pal;

	static const RegionInfo& currentRegion()
	{
		return bus.isPal() ? REGIONS_pal : REGIONS_ntsc;
	}

	static const int32_t CD_SECTORS_PER_SEC = 150;
	static double remainderSamples = 0;
	static double remainder68k = 0;
	static bool m68kDied = false;

	// ============================================================================
	//   ORCHESTRATION PORTED FROM index.html (without the UI). Faithful copies of:
	//   stepsBlock / correrInterleaved / runFrame / reset.
	// ============================================================================
	// Returns the cycles the segment ran: n, or less when the bus put an event inside it (an SCU DMA's end, #326),
	// which the master stops at so the event lands on its cycle and not at the end of the line.
	static int32_t stepsBlock(int32_t n)
	{
		bus.segmentCut = false;   // the segment's end was read from the queue just now
		cpu->idle = false; if(cpuSlave) cpuSlave->idle = false;   // re-evaluate idle every chunk: the other CPU/DMA may have touched the polled memory
		// By CYCLES, not by steps (faithful copy of index.html: see the long comment there).
		// It is counted RELATIVE: the cycle counter goes back to zero on cpu.reset(), and against an
		// absolute target that reset left the while spinning. The `d <= 0` covers the CPU
		// asleep (SLEEP, it consumes no cycles) and the reset.
		// Each CPU runs the segment less what it already ran of it (#197): its cycles and the clock's stay one count.
		int64_t spentM = 0;
		// The bus the two SH-2 share (#117): each one's accesses wait for the other's bus time, the master's for the
		// slave's last segment, the slave's for the master's segment just run.
		//? A dry jump (runDry) charges no bus time: a CPU spinning on a cache-through flag takes the bus from the
		//? other on the console, and not here.
		const bool slaveRuns = bus.smpcSlaveOn && cpuSlave;
		// The beam's clock (#228): the segment starts at plan.cycle, and each CPU stands past it by what it already ran.
		cpu->busSegmentBegin(slaveRuns ? cpuSlave.get() : nullptr, plan.cycle + masterAhead);
		while(spentM < n - masterAhead && !cpu->halted)
		{
			// Dry jump (see SH2.runDry): 58-74% of the steps are idle-skip, i.e.
			// iterations that only make time pass. They are charged in one go up to the cycle before
			// the next timer event, without changing anything of what happens.
			if(cpu->idle || cpu->sleeping)
			{
				const int32_t jump = cpu->runDry(static_cast<int32_t>(n - masterAhead - spentM));
				if(jump > 0){ spentM += jump; continue; }
			}
			pcHistory[historyPcWritten++ & (HISTORY_PC_SIZE - 1)] = static_cast<int32_t>(cpu->pc);
			int64_t before = cpu->cycles;
			cpu->step();
			int64_t d = cpu->cycles - before;
			spentM += d > 0 ? d : 1;
			// An event the step put inside the segment cuts it there (#326); the slave and the chips run the same cut.
			if(bus.segmentCut)
			{
				bus.segmentCut = false;
				const int64_t next = plan.nextCycle() - plan.cycle;
				if(next > 0 && next < n) { n = static_cast<int32_t>(next); }
				if(spentM >= n - masterAhead) break;
			}
		}
		const int64_t targetM = n - masterAhead;
		// A halted CPU owes nothing: time goes on without it.
		masterAhead = std::max<int64_t>(0, spentM - targetM);
		cpu->busSegmentEnd();
		if(slaveRuns)
		{
			cpuSlave->busSegmentBegin(cpu.get(), plan.cycle + slaveAhead);
			const int64_t targetS = n - slaveAhead;
			int64_t spentS = 0;
			while(spentS < targetS && !cpuSlave->halted)
			{
				if(cpuSlave->idle || cpuSlave->sleeping)
				{
					const int32_t jump = cpuSlave->runDry(static_cast<int32_t>(targetS - spentS));
					if(jump > 0){ spentS += jump; continue; }
				}
				int64_t before = cpuSlave->cycles;
				cpuSlave->step();
				int64_t d = cpuSlave->cycles - before;
				spentS += d > 0 ? d : 1;
			}
			slaveAhead = std::max<int64_t>(0, spentS - targetS);
			cpuSlave->busSegmentEnd();
		}
		else
		{
			slaveAhead = 0;
			// A slave that doesn't run takes nothing from the master's bus.
			if(cpuSlave) { cpuSlave->busHeldLast = 0; cpuSlave->busCountLast = 0; }
		}
		// An event the slave put inside the segment lands at its end: the master has run past it.
		//? Up to a segment late, a line at most: the slave's SCU DMA starts are not cut for.
		bus.segmentCut = false;
		return n;
	}

	// Advances the chips that do NOT need cycle precision -the sound 68k, the SCSP and the
	// CD reader- by their share of the SH-2's `cycles`. It is "catch-up": they are brought up to
	// date every time the CPU stops at an event, instead of running them on their own
	// event. One event per audio sample would be 735 per frame, more cuts than the 281
	// chunks we came here precisely to remove; and audio does not depend on the exact cycle.
	//
	// The fractional accumulators (remainderSamples, remainder68k, and the internal cd.accum) make sure
	// nothing is lost between segments: it is the same reason they existed before.
	// SNDON's reset of the sound CPU (#173). The SMPC's manual: the 68000 is held in reset at power on and
	// begins execution via a power-on vector from the SNDON command (ST-169-R1 p. 3, Table 1.1), when the command ends
	// (30 us at least, p. 25). It used to be applied only at the start of the next frame, and until then the
	// 68000 ran on from the PC and registers it was stopped with, over the memory the SH-2 had just loaded:
	// with Janus's sound driver (#106) the BIOS driver's stale context wrote 0x501-0x551, 0x700 and 0x770 of
	// the new image between SNDON and the frame's end, and the driver refused or never took its commands.
	static void reset68kIfPending()
	{
		if(!bus.reset68k) return;
		bus.reset68k = false;
		try{ if(!m68k) m68k = std::make_unique<M68k>(&bus); m68k->reset(); }
		catch(const M68kCore::FatalError& e){ std::cerr << "HEADLESS: the sound 68k failed to start: " << e.message << std::endl; m68k.reset(); m68kDied = true; }
		catch(const std::exception& e){ std::cerr << "HEADLESS: the sound 68k failed to start: " << e.what() << std::endl; m68k.reset(); m68kDied = true; }
		catch(...){ std::cerr << "HEADLESS: the sound 68k failed to start" << std::endl; m68k.reset(); m68kDied = true; }
	}

	static void advancePeripherals(int64_t cycles)
	{
		if(cycles <= 0) return;
		// The SCSP, the sound CPU and the CD run on their own clocks: an SH-2 cycle is 1 / clockHz() of a second,
		// the clock CKCHG320/CKCHG352 set for the region (#197; before, a field's share at 60000/1001 or 50 Hz).
		const double hz = static_cast<double>(bus.clockHz());

		remainderSamples += (double)cycles * HZ_AUDIO / hz;
		int32_t samples = (int32_t)std::floor(remainderSamples);
		remainderSamples -= samples;

		remainder68k += (double)cycles * HZ_M68K / hz;
		int32_t cycles68k = (int32_t)std::floor(remainder68k);
		remainder68k -= cycles68k;

		// The CD delivers SPREAD OUT over time (one sector every ~6.67 ms on the real HW), not in a
		// burst: in a burst, 2-3 sectors arrived TOGETHER at the frame edge and the games'
		// sequencer saw impossible states at the end of a stream.
		bus.cdTick((double)cycles * CD_SECTORS_PER_SEC / hz);
		bus.smpcTick(cycles);   // the SMPC command takes time: see bus.smpcTick
		// A SNDON that ended in this segment resets the 68000 now, before it runs its cycles of the segment.
		reset68kIfPending();

		// THE SCSP ALWAYS RUNS, whether or not the sound 68000 is on. On power-up
		// the SMPC first releases the reset of the SCSP -the sound system
		// operates once the SMPC has released the SCSP reset- and only afterwards, with
		// the driver already downloaded, it resets the 68000 so that it starts (once the download has finished,
		// the SMPC resets the sound CPU, which enables it to operate). That is, SNDON/
		// SNDOFF gate the CPU, not the chip.
		// Hanging it off the 68k left MUTE everything the SCSP does on its own: the envelopes in progress
		// froze and CD audio -which comes in through EXTS and does not go through the 68000- did not play.
		// The SCSP's internal DMA steals memory cycles from the 68000, which executes from the sound
		// RAM: while it runs, the sound CPU advances less.
		bool withSound = (m68k != nullptr) && bus.smpcSoundOn;
		if(withSound && bus.scsp.dmaRemaining > 0)
			cycles68k = (int32_t)std::floor((double)cycles68k * (1.0 - bus.scsp.dmaFrac));

		auto run68k = [&](int32_t c) {
			if(!withSound || !m68k) return;
			try{ m68k->run(c); }
			catch(const M68kCore::FatalError& e){ std::cerr << "HEADLESS: the sound 68k failed, it is disabled: " << e.message << std::endl; m68k.reset(); m68kDied = true; }
			catch(const std::exception& e){ std::cerr << "HEADLESS: the sound 68k failed, it is disabled: " << e.what() << std::endl; m68k.reset(); m68kDied = true; }
			catch(...){ std::cerr << "HEADLESS: the sound 68k failed, it is disabled" << std::endl; m68k.reset(); m68kDied = true; }   // the JS catch(e) takes anything
		};

		// ✖ DEAD HYPOTHESIS (27-07-2026): interleaving the SCSP and the 68000 PER SAMPLE.
		// The idea was to give the sound CPU the resolution the chip asks for -the timers and bit 10
		// of SCIPD, one interrupt per sample (1 sample = 22.68 us), change at
		// 44,100 Hz, and advancing the whole segment in one go the 68000 only sees the state every 2-3
		// samples-. The cost was measured and it was cheap: diag/bench-audio.mjs gave 18.21 -> 19.95
		// ms per second of audio with grain 1, i.e. +0.03 ms per 16.68 ms frame.
		// BUT IT BROKE SEGA RALLY: `health.mjs` dropped it from 80% image and 230 colors to 28% and
		// 144, which is exactly where it was before the SCSP always ran. The rest
		// of the 10 games did not move. It was not investigated further: the repo's rule is to first remove the
		// change that breaks something that worked. It is noted that Rally is sensitive to the ORDER in which
		// the cycles are handed to the 68000, not only to how many.
		bus.scspTick(static_cast<uint32_t>(samples));
		run68k(cycles68k);
	}

	// Dispatches a scheduler event. It is the only place where WHAT happens at each
	// moment of the frame is decided; the WHEN belongs to the scheduler.
	static void dispatchEvent(int ev)
	{
		switch(ev)
		{
			case EV_HBLANK_IN:
			{
				const int32_t line = plan.nextLine();
				// #131: the VDP2 reads the rotation parameter tables on every display line; the
				// frame is drawn at its end, so each line's read is kept now. The frame starts at
				// VBlank-IN, so the display lines are the last linesVisibleTv() ones. It goes before
				// hblankIn(): what an HBlank-IN interrupt or DMA writes lands on the next line.
				vdp2->latchRotationLine(line - (fieldLines - static_cast<int32_t>(bus.linesVisibleTv())));
				bus.hblankIn(line);
				break;
			}
			case EV_VBLANK_OUT:
				// The vertical retrace ended: the active display comes back.
				bus.vblankOut();
				break;
			case EV_SCU_DMA:
				// An SCU DMA transfer's time is up: its end interrupt (#326).
				bus.scuDmaEvent();
				break;
		}
	}

	// ONE FRAME, BY EVENTS.
	//
	// Replaces correrInterleaved and the two "phases" with their magic fractions
	// (FRAC_CICLOS_FASE_LARGA = 400000/446880). Now the CPU runs from event to event and each
	// event lands on ITS cycle, taken from the real geometry of the frame.
	//
	// Along the way it fixes something that was gross: with the phases, VBlank lasted 89.5% of the
	// frame (vblankIn started the frame and vblankOut only arrived after the long phase).
	// On the hardware it is 39 lines out of 263 = 14.8% (#197), and now it comes from there: the frame starts in
	// active display (VBlank-OUT) and enters VBlank on reaching line 224.
	static void runFrame()
	{
		reset68kIfPending();
		// The field's lines and cycles, by region and HRESO (#197): a TVMD written in the frame takes effect at the
		// next one.
		bus.latchFieldTiming();
		fieldLines = static_cast<int32_t>(bus.linesPerFrame);
		fieldCycles = static_cast<int64_t>(bus.linesPerFrame) * bus.cyclesPerLine;

		// Starts the frame: leaves VBlank and the video events of this frame are scheduled.
		// The frame STARTS at VBlank-IN (see Scheduler.bootFrame): it is the tick the games
		// sync to, and it leaves the whole frame ahead for their work.
		bus.vblankIn();
		vdp2->rotationFrameStart();   // #131: none of this frame's lines has read the rotation tables yet
		// The VISIBLE lines come from the TVMD's VRESO, not from a per-region constant: with 240
		// or 256 the V blank lasts less and VBlank-OUT lands earlier. See bus.linesVisibleTv().
		plan.bootFrame(fieldCycles, fieldLines, bus.linesVisibleTv());
		int64_t frameEnd = plan.cycle + fieldCycles;

		while(plan.cycle < frameEnd && !cpu->halted)
		{
			// The CPU runs in one go up to the next event. That segment is what used to be
			// a fixed chunk of 1700 cycles, but now its length is decided by the HARDWARE (when
			// the next line is due, the next VBlank...), not by a constant.
			int64_t until = std::min(plan.nextCycle(), frameEnd);
			int64_t segment = until - plan.cycle;
			if(segment > 0)
			{
				// markSegment: while the CPU runs, beam position queries
				// interpolate with its progress (see Scheduler.cycleAlive). Without this the clock
				// stays frozen at the edge during the whole line.
				plan.markSegment(masterAhead);
				// The master may stop short of `until` for an event the segment put inside it (#326).
				segment = stepsBlock((int32_t)segment);
				advancePeripherals(segment);
				plan.cycle += segment;
			}
			int ev;
			while((ev = plan.takeExpired()) != -1) dispatchEvent(ev);
		}
		// If the CPU ended up halted, the system clock carries on the same: time does not stop
		// because a chip hangs. That is exactly what did not happen when the clock was
		// cpuMaster.cycles.
		if(plan.cycle < frameEnd){ advancePeripherals(frameEnd - plan.cycle); plan.cycle = frameEnd; }

		// THE VDP1 PLOT GOES AT THE END OF THE FRAME, not at the VBlank-IN event.
		//
		// It looks more faithful to put it at VBlank-IN -that is when the real chip starts drawing
		// with PTMR=2- but it breaks: the VBlank-IN IRQ gets QUEUED, the game's handler runs
		// afterwards, and the game requests the plot (writes PTMR) INSIDE that handler. Plotting at
		// the same instant as VBlank-IN, the plot runs BEFORE the request and lags a whole
		// frame. Measured on 25-07-2026: with the plot at VBlank-IN SF Alpha falls into the
		// BootROM (PC 0x2000056c) at ~750 frames; at the end of the frame, it keeps running.
		// Here the game has already had the whole VBlank to request it, which is the window it uses.
		if(biosLoaded){ vdp2->configureResolution(); vdp1->plot(); }   // cfgVideo is always null in the headless

		bus.cdPeriodic();
		bus.rtcTick();
		framesEmulated++;
	}

	// reset() from index.html, without setRunUI/refresh.
	static void reset()
	{
		cpu = std::make_unique<Sh2>(bus, "master");
		bus.connectCpu(cpu.get());
		// The scheduler interpolates its clock with the progress of THIS CPU: if it is not reconnected,
		// it keeps the old object -which no longer runs- and the clock stops advancing within the
		// segment. It is the same trap the probes have documented ("do not destructure
		// cpu/cpuSlave: reset() reassigns them").
		plan.connectCpu(cpu.get());
		cpuSlave = std::make_unique<Sh2>(bus, "slave");
		bus.connectCpuSlave(cpuSlave.get());
		bus.smpcSlaveOn = false;
		bus.resetCdBlock();
		if(biosLoaded){ cpu->reset(); cpuSlave->reset(); }
		historyPcWritten = 0;
		if(bus.scspEngine) bus.scspEngine->reset();
	}

	// applyBios() from index.html, without the UI.
	static void applyBios(const std::string& name, const uint8_t* data, size_t size)
	{
		bus.loadBios(data, size, name);
		biosLoaded = true;
		reset();
	}

	// loadDisc() from index.html, adapted to files from the Node filesystem.
	// folder = the game's directory; the .cue lists the .bin files that are read from there.
	// the extension in lower case: the JS tests it with /\.cue$/i
	static std::string lowerExt(const fs::path& p)
	{
		std::string e = p.extension().string();
		for(auto& c : e) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		return e;
	}

	// --cart (#150): the backup carts by the name the issue gives them, the chip's Mbit as Yabause names its
	// types. Their sizes and IDs are cart.cpp's CART_SPECS (//? there: not in the manuals Sebas allows).
	// "none" (#156) leaves the slot empty whatever the disc's serial asks for. Until #167 every Janus disc
	// carried the product ID T-99901G, which CART_GAMES gives the 1 MB RAM cart; now its default is JANUS.
	struct CartOption { const char* name; int type; };
	static const CartOption CART_OPTIONS[] = {
		{ "none", Cartridge::NONE },
		{ "backup-4m", Cartridge::BACKUP_512K },
		{ "backup-8m", Cartridge::BACKUP_1M },
		{ "backup-16m", Cartridge::BACKUP_2M },
		{ "backup-32m", Cartridge::BACKUP_4M },
	};
	static const int CART_BY_SERIAL = -1;
	// The cartridge --cart puts in the slot instead of the one the disc's serial asks for (headless.mjs's choice).
	static int cartOverride = CART_BY_SERIAL;
	// --unformatted (#150): the backup memories start as nothing has formatted them, so the format is the BIOS's own
	// work, instead of formatted as bus.js and cart.js leave them (an image loaded with --backup or --cart-backup wins).
	static bool unformattedBackup = false;

	// Reads a backup image (--backup, --cart-backup, #150) over `size` bytes at `dest`. A missing file is not an
	// error: the run starts with the memory as the console leaves it and the file is written at the end. A file of
	// another size is: half an image loaded would be a memory no run wrote. Returns false with the reason in `error`.
	static bool readBackupImage(const std::string& path, uint8_t* dest, size_t size, bool& loaded, std::string& error)
	{
		loaded = false;
		std::error_code ec;
		if(!fs::exists(path, ec)) return true;
		std::ifstream file(path, std::ios::binary);
		if(!file.is_open()) { error = "can't read " + path; return false; }
		std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
		if(bytes.size() != size)
		{
			error = path + " has " + std::to_string(bytes.size()) + " bytes, the memory " + std::to_string(size);
			return false;
		}
		std::copy(bytes.begin(), bytes.end(), dest);
		loaded = true;
		return true;
	}

	// Writes a backup memory back to its image at the end of the run (#150), the bytes as the bus holds them.
	static bool writeBackupImage(const std::string& path, const uint8_t* data, size_t size)
	{
		std::ofstream file(path, std::ios::binary);
		if(!file.is_open()) return false;
		file.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
		return static_cast<bool>(file);
	}

	static std::unique_ptr<CdReader> loadDiscFromCue(const std::string& path)
	{
		// ACCEPTS A FOLDER, A DISC FOLDER (#70) OR A LOOSE FILE (.cue/.iso/.bin/.img). It used to be folders only:
		// a game saved as "X-Men vs. Street Fighter (Japan).cue" + its .bin next to it
		// threw "ENOTDIR: not a directory" and NO probe could mount it (26-07-2026,
		// Sebas asked for all the Japanese games to boot). With a file we work
		// on its containing folder, which is where the .bin files the cue references live.
		fs::path folder = path;
		std::error_code listError;
		// An error here (the path doesn't exist, no permission) reads as "not a folder": the listing below says it.
		if(!fs::is_directory(path, listError)) folder = fs::path(path).parent_path();
		// A bare name ("X.cue", run from its folder) has an empty parent, and listing "" throws a filesystem_error
		// nothing caught: the run ended in a fail-fast (0xC0000409 on Windows) with no message (#246). Its folder is
		// the current one, as "./X.cue" gives and as headless.mjs's dirname() returns.
		if(folder.empty()) folder = ".";

		// Listed with error codes: a folder the emulator can't list is a message and exit 1, not an exception.
		std::vector<std::string> files;
		for(fs::directory_iterator it(folder, listError), end; !listError && it != end; it.increment(listError))
			files.push_back(it->path().filename().string());
		if(listError)
		{
			std::cerr << "HEADLESS: can't list the disc's folder " << folder.string() << ": " << listError.message() << std::endl;
			exit(1);
		}

		// If we were given a specific .cue, IT IS THAT ONE. If we were given a folder, the first one there is.
		std::string cueName;
		if(path != folder.string() && lowerExt(fs::path(path)) == ".cue")
			cueName = fs::path(path).filename().string();
		else
		{
			for(const auto& f : files)
				if(lowerExt(fs::path(f)) == ".cue")
				{
					cueName = f;
					break;
				}
		}

		auto reader = std::make_unique<CdReader>();
		bool ok = false;

		// A DISC FOLDER (#70): a folder holding an IP.BIN is the SDK's <name>.cd before mastering. It is checked first:
		// its A.BIN is a .bin, which the loose-image search below would take as an image. The folder becomes the image
		// satdisc would write from it, in memory, and the CD block reads it sector by sector as any image: no file is
		// served above the sector.
		if(fs::is_directory(path, listError) && isDiscFolder(files))
		{
			std::string error;
			CdBin image = buildDiscFolderImage(folder, error);
			if(!image)
			{
				std::cerr << "HEADLESS: the disc folder " << folder.string() << " can't be a disc: " << error << std::endl;
				exit(1);
			}
			ok = reader->loadImage(image, folder.filename().string());
		}
		else if(!cueName.empty())
		{
			std::ifstream cueFile(folder / cueName);
			if(!cueFile.is_open())
			{
				std::cerr << "HEADLESS: failed to open cue file: " << cueName << std::endl;
				exit(1);
			}
			std::stringstream buffer;
			buffer << cueFile.rdbuf();
			std::string text = buffer.str();

			auto requests = CdReader::filesOfCue(text);
			// Map name->bytes, resolving each .bin relative to the game's folder.
			std::map<std::string, std::string> available;
			for(const auto& n : files) available[n] = n; // case sensitive map for now, JS uses lower

			CdBinMap mapOfBins;
			for(const auto& n : requests)
			{
				// The path the cue writes, relative to its folder, folders included: libyaul's make-cue and
				// Janus's satdisc cue put the audio tracks in a folder beside the cue (#178).
				fs::path real;
				std::error_code ec;
				if(fs::is_regular_file(folder / fs::path(n), ec)) real = folder / fs::path(n);
				else
				{
					// Otherwise its base name in the cue's folder, in any case, as htmlsaturn finds it.
					std::string lowerN = fs::path(n).filename().string();
					for(auto& c : lowerN) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
					for(const auto& [k, v] : available)
					{
						std::string lowerK = k;
						for(auto& c : lowerK) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
						if(lowerK == lowerN) { real = folder / v; break; }
					}
				}
				if(real.empty())
				{
					std::cerr << "HEADLESS: The .bin the cue asks for is missing: " << n << std::endl;
					exit(1);
				}
				std::ifstream binFile(real, std::ios::binary);
				if(!binFile.is_open())
				{
					std::cerr << "HEADLESS: failed to open bin file: " << real.string() << std::endl;
					exit(1);
				}
				std::vector<uint8_t> data((std::istreambuf_iterator<char>(binFile)), std::istreambuf_iterator<char>());
				mapOfBins[n] = std::make_shared<const std::vector<uint8_t>>(std::move(data)); // held once, the tracks share it (#160)
			}
			ok = reader->loadCue(text, mapOfBins);
		}
		else
		{
			// No cue: first loose .iso/.bin/.img.
			std::string loose;
			for(const auto& f : files)
			{
				const auto ext = lowerExt(fs::path(f));
				if(ext == ".iso" || ext == ".bin" || ext == ".img")
				{
					loose = f;
					break;
				}
			}
			if(loose.empty())
			{
				std::cerr << "HEADLESS: The folder has no .cue or .iso/.bin/.img: " << folder.string() << std::endl;
				exit(1);
			}
			std::ifstream imgFile(folder / loose, std::ios::binary);
			if(!imgFile.is_open())
			{
				std::cerr << "HEADLESS: failed to open image file: " << loose << std::endl;
				exit(1);
			}
			std::vector<uint8_t> data((std::istreambuf_iterator<char>(imgFile)), std::istreambuf_iterator<char>());
			ok = reader->loadImage(std::make_shared<const std::vector<uint8_t>>(std::move(data)), loose); // no copy (#160)
		}

		if(!ok || !bus.mountDisc(reader.get()))
		{
			std::cerr << "HEADLESS: Could not mount the disc (image without readable tracks)" << std::endl;
			exit(1);
		}

		auto* info = reader->info();
		int cartType = Cartridge::NONE;
		if(cartOverride != CART_BY_SERIAL)
			cartType = cartOverride;   // --cart (#150)
		else if(info)
			cartType = Cartridge::typeForSerial(info->productNumber);
		cart = (cartType == Cartridge::NONE) ? nullptr : std::make_unique<Cartridge>(cartType);
		if(cart && unformattedBackup) cart->blankBackup();   // --unformatted (#150): only a backup cart has one
		bus.putCartridge(cart.get());

		return reader;
	}

	// ============================================================================
	//   MAIN PROGRAM
	// ============================================================================
	static std::string hexStr(uint32_t v, int width)
	{
		std::stringstream ss;
		ss << "0x" << std::hex << std::setfill('0') << std::setw(width) << v;
		return ss.str();
	}

	// FNV-1a 32 over a memory block: the per-frame state hash of --trace (same as emu/tests/compare/trace.mjs)
	static uint32_t fnv1a(const uint8_t* data, size_t len)
	{
		uint32_t h = 0x811C9DC5;
		for(size_t i = 0; i < len; i++)
		{
			h ^= data[i];
			h *= 0x01000193;
		}
		return h;
	}

	static uint32_t tvmd(){ return vdp2->_r(0x00); }
	static uint32_t bgon(){ return vdp2->_r(0x20); }

	// ============================================================================
	//   THE FRAME AS A PNG (#153): what sdk/tests/frame.mjs writes from htmlsaturn.
	// ============================================================================
	// PNG (ISO/IEC 15948, W3C PNG 2nd ed.): the 8-byte signature, chunks of length, type, data and the
	// CRC-32 of type and data (polynomial 0xEDB88320, reflected), IHDR at 8 bits per channel colour type
	// 6 (RGBA), each row led by filter type 0. The IDAT stream is zlib (RFC 1950) holding deflate
	// (RFC 1951) stored blocks: the emulator links no zlib, and the test compares the decoded pixels,
	// not the file's bytes, so an uncompressed stream is the same picture.
	#define PNG_CRC_POLY       0xEDB88320u   // PNG spec, annex D
	#define PNG_BIT_DEPTH      8
	#define PNG_COLOUR_RGBA    6             // PNG spec, IHDR: truecolour with alpha
	#define PNG_FILTER_NONE    0
	#define ZLIB_CMF           0x78          // RFC 1950: deflate, 32 KiB window
	#define ZLIB_FLG           0x01          // RFC 1950: FCHECK so that (CMF*256 + FLG) % 31 == 0, no dictionary
	#define ADLER_MOD          65521u        // RFC 1950: the largest prime below 65536
	#define DEFLATE_STORED_MAX 65535u        // RFC 1951: a stored block's LEN is 16 bits

	static uint32_t pngCrc(const uint8_t* data, size_t len, uint32_t crc = 0xFFFFFFFFu)
	{
		for(size_t i = 0; i < len; i++)
		{
			crc ^= data[i];
			for(int k = 0; k < 8; k++) crc = (crc >> 1) ^ (PNG_CRC_POLY & (0u - (crc & 1u)));
		}
		return crc;
	}

	static void putBe32(std::vector<uint8_t>& v, uint32_t x)
	{
		v.push_back(static_cast<uint8_t>(x >> 24)); v.push_back(static_cast<uint8_t>(x >> 16));
		v.push_back(static_cast<uint8_t>(x >> 8)); v.push_back(static_cast<uint8_t>(x));
	}

	static void pngChunk(std::vector<uint8_t>& out, const char* type, const std::vector<uint8_t>& data)
	{
		putBe32(out, static_cast<uint32_t>(data.size()));
		const size_t at = out.size();
		out.insert(out.end(), type, type + 4);
		out.insert(out.end(), data.begin(), data.end());
		putBe32(out, pngCrc(out.data() + at, out.size() - at) ^ 0xFFFFFFFFu);
	}

	// w x h pixels, RGBA, row after row: the layout of Vdp2::fb.
	static bool writePng(const std::string& path, int w, int h, const std::vector<uint8_t>& rgba)
	{
		const size_t row = static_cast<size_t>(w) * 4;
		std::vector<uint8_t> raw;
		raw.reserve((row + 1) * h);
		for(int y = 0; y < h; y++)
		{
			raw.push_back(PNG_FILTER_NONE);
			raw.insert(raw.end(), rgba.begin() + y * row, rgba.begin() + (y + 1) * row);
		}

		std::vector<uint8_t> z = { ZLIB_CMF, ZLIB_FLG };
		for(size_t p = 0; p < raw.size() || p == 0; )
		{
			const size_t n = std::min<size_t>(DEFLATE_STORED_MAX, raw.size() - p);
			const bool last = p + n == raw.size();
			z.push_back(last ? 1 : 0);   // BFINAL, BTYPE 00 (stored)
			z.push_back(static_cast<uint8_t>(n)); z.push_back(static_cast<uint8_t>(n >> 8));
			z.push_back(static_cast<uint8_t>(~n)); z.push_back(static_cast<uint8_t>(~n >> 8));
			z.insert(z.end(), raw.begin() + p, raw.begin() + p + n);
			p += n;
			if(last) break;
		}
		uint32_t a = 1, b = 0;
		for(uint8_t c : raw) { a = (a + c) % ADLER_MOD; b = (b + a) % ADLER_MOD; }
		putBe32(z, (b << 16) | a);

		std::vector<uint8_t> ihdr;
		putBe32(ihdr, static_cast<uint32_t>(w)); putBe32(ihdr, static_cast<uint32_t>(h));
		ihdr.push_back(PNG_BIT_DEPTH); ihdr.push_back(PNG_COLOUR_RGBA);
		ihdr.push_back(0); ihdr.push_back(0); ihdr.push_back(0);   // compression, filter method, no interlace

		std::vector<uint8_t> file = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
		pngChunk(file, "IHDR", ihdr);
		pngChunk(file, "IDAT", z);
		pngChunk(file, "IEND", {});
		std::ofstream f(path, std::ios::binary);
		f.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
		return static_cast<bool>(f);
	}

	// The frame as frame.mjs composes it (htmlsaturn's index.html, drawTv): VDP2's layers, then VDP1's
	// framebuffer composed by priority, and every sprite pixel compose() leaves opaque (alpha not 0) put
	// over the VDP2 frame, byte by byte; the VDP2 frame keeps its own alpha. Returns 0 written, 1 a compose
	// error, with frame.mjs's FAIL line on stdout (sdk/tests/framecheck.py reads it, #154), 2 the file could not
	// be written. With the display off (TVMD DISP 0) the frame is the one the VDP2 outputs then, the blanking's
	// colour at the resolution TVMD gives, and is written like any other (#249; frame.mjs still says "no video").
	static int writeFramePng(const std::string& path)
	{
		std::unique_ptr<Vdp2::Vdp2Config> cfg(vdp2->configFromRegisters());
		vdp1->publishSpriteWindow();   // the VDP2 reads the sprite window from the VDP1's display bank (#132)
		// Double-density interlace: render() draws one field a call (vdp2.cpp), so the picture gets both fields of
		// these registers and memory, as the TV weaves them (#211); otherwise one call, as before.
		if(((vdp2->_r(HEADLESS_TVMD) >> HEADLESS_LSMD_SHIFT) & HEADLESS_LSMD_MASK) == HEADLESS_LSMD_DOUBLE)
		{
			const int forced = vdp2->fieldForced;
			vdp2->fieldForced = 0;
			vdp2->render(cfg.get());
			vdp2->fieldForced = 1;
			vdp2->render(cfg.get());
			vdp2->fieldForced = forced;
		}
		else
			vdp2->render(cfg.get());
		const std::vector<uint8_t>* sprites = nullptr;
		// #215: in double-density interlace each field takes the VDP1 bank drawn for it
		vdp1->weaveFields = (((vdp2->_r(HEADLESS_TVMD) >> HEADLESS_LSMD_SHIFT) & HEADLESS_LSMD_MASK) == HEADLESS_LSMD_DOUBLE);
		try { sprites = &vdp1->compose(&vdp2->priorities, &vdp2->fb, &vdp2->shadowOk, &vdp2->fbBeforeOffset, &vdp2->spriteShown, &vdp2->_alpha, &vdp2->spriteLineColor); }
		catch(const std::exception& e) { vdp1->weaveFields = false; std::cout << "FAIL VDP1 compose: " << e.what() << std::endl; return 1; }
		vdp1->weaveFields = false;
		std::vector<uint8_t>& fb = vdp2->fb;
		for(size_t i = 0, n = std::min(sprites->size(), fb.size()); i + 3 < n; i += 4)
		{
			if((*sprites)[i + 3] == 0) continue;
			fb[i] = (*sprites)[i]; fb[i + 1] = (*sprites)[i + 1]; fb[i + 2] = (*sprites)[i + 2];
		}
		if(!writePng(path, vdp2->width, vdp2->height, fb)) { std::cerr << "HEADLESS: --png: can't write " << path << std::endl; return 2; }
		std::clog << "HEADLESS: frame " << vdp2->width << "x" << vdp2->height << (cfg->displayOff ? " (display off)" : "") << " -> " << path << std::endl;
		return 0;
	}
}

int main(int argc, char** argv)
{
	{
		if(argc < 4)
		{
			std::cerr << "Usage: " << argv[0] << " <game folder or .cue> <frames> <bios file> [--trace [dumpFrame]] [--events=F0-F1] [--png <file>] [--input <file.json>] [--dump <dir>] [--audio <file.wav>] [--smem <8 hex digits>] [--smem-file <file>] [--cart none|backup-4m|backup-8m|backup-16m|backup-32m] [--backup <file>] [--cart-backup <file>] [--unformatted] [--sci-out <file>] [--mednafen-debug <file>] [--vdp2-reads <file>] [--scsp-keys <file>]" << std::endl;
			std::cerr << "  --audio: the SCSP's output as a 32-bit float stereo WAV at 44,100 Hz, float so the samples keep the engine's bits (diag/audio-hash.mjs's hash, #105)" << std::endl;
			std::cerr << "  --smem: the SMPC's 4 bytes of battery-backed memory at power-on, SMEM1 first as INTBACK returns them in OREG12-15 (ST-169-R1 p.41); without it they are 0, a console with no battery (p.44) (#151)" << std::endl;
			std::cerr << "  --smem-file: the battery: SMEM at power-on comes from the file (4 bytes; a missing file is 0, a battery just put in), and after the last frame the file gets SMEM as the run left it, so what the BIOS or the program wrote with SETSMEM is there for the next run; --smem, if given too, replaces the file's bytes at power-on (#151)" << std::endl;
			std::cerr << "  --cart: that backup cartridge in the slot instead of the one the disc's serial asks for (#150); none: the slot empty (#156)" << std::endl;
			std::cerr << "  --backup, --cart-backup: the internal and the cartridge's backup memory, loaded from the image at power-on when the file exists and written to it at the end (#150)" << std::endl;
			std::cerr << "  --unformatted: both backup memories start as nothing has formatted them, so formatting them is the BIOS's own work (#150)" << std::endl;
			std::cerr << "  --sci-out: each character the SH-2s' SCI shifts out, one text line \"<frame> <master|slave> <cycle> <byte>\": the cycle its last stop bit ended on that CPU's counter (--trace's mc=/sc=), the byte in hex; text, so a diff or a grep reads it and one file keeps both CPUs apart (#149)" << std::endl;
			std::cerr << "  --mednafen-debug: every byte the SH-2s write to CS0's 0x02100001 (0x22100001), where libjanus's DBGIO_DEV_MEDNAFEN_DEBUG device puts its text, raw and in order; the program sees the same bus with or without it (#207)" << std::endl;
			std::cerr << "  --vdp2-reads: after every frame, each screen the VDP2's cycle patterns or ZMCTL leave without the VRAM reads it needs, one text line \"<frame> <screen> <read> <drawn|left-out> <detail>\" (ST-058-R2 Tables 3.2-3.4, 5.2 and p. 61; vdp2_reads.h has the format) (#130, #176)" << std::endl;
			std::cerr << "  --scsp-keys: every key on and off a slot takes, and every write of a sounding slot's pitch, level or place (#203), keyed on or in its release, and every release's end (#208), one text line \"<frame> <sample> <on|off|set|end> <slot> <the slot's 16 register words>\", sample being the index in --audio's WAV of the first sample after it (scsp_keys.h has the format) (#200)" << std::endl;
			return 2;
		}

		const std::string gamePath = argv[1];
		const int maxFrames = std::atoi(argv[2]);
		const std::string biosPath = argv[3];
		// --trace: one state line per frame (emu/tests/compare/trace.mjs prints the same from the JS), nothing else
		const bool traceMode = argc > 4 && std::string(argv[4]) == "--trace";
		// --events=F0-F1 (#134): inside those frames, one "ev" line per chip register access and per
		// interrupt the master takes, with its PC and cycles (trace.mjs prints the same from the JS)
		int eventFrom = -1, eventTo = -1;
		for(int i = 4; i < argc; i++)
			if(std::sscanf(argv[i], "--events=%d-%d", &eventFrom, &eventTo) == 2) break;
			else eventFrom = eventTo = -1;
		const int dumpFrame = argc > 5 && argv[5][0] != '-' ? std::atoi(argv[5]) : -1;
		// --png <file> (#153): after the last frame, the frame as sdk/tests/frame.mjs writes it
		std::string pngPath;
		for(int i = 4; i + 1 < argc; i++)
			if(std::string(argv[i]) == "--png") { pngPath = argv[i + 1]; break; }
		// --input <file.json> and --dump <dir> (#154): sdk/tests/frame.mjs's, so sdk/tests/framecheck.py runs
		// the SDK's frame checks on either emulator with the same arguments: the input steps set bus fields
		// before their frame, the dump is the chips' memories after the last one.
		// --audio <file.wav> (#105): the SCSP's output of every frame run, as a 32-bit float stereo WAV at 44,100 Hz.
		// Float and not 16-bit: the samples keep the bits the engine produced, so the file reproduces
		// diag/audio-hash.mjs's hash and a difference between emulators is not rounded away (docs/decisions.md).
		// --smem <8 hex digits> and --smem-file <file> (#151): the SMPC's SMEM at power-on, and the file that keeps it
		// between runs. The file is written at the end of the run, not at each SETSMEM: SETSMEM already keeps the
		// bytes for the rest of the run (system_bus.cpp), and the battery only matters at the next power-on, so one
		// write after the last frame keeps the run itself untouched (docs/decisions.md).
		// --cart, --backup, --cart-backup and --unformatted (#150): the backup memories a program saves to (#35 checks
		// its output with them). Native only: htmlsaturn and sdk/tests/frame.mjs stay as they are (22-11-2026).
		// --sci-out <file> (#149): every character the SCI of either SH-2 shifts out (sci_out.h has the format).
		// --mednafen-debug <file> (#207): the bytes written to the Mednafen debug port, 0x02100001 (mednafen_debug.h).
		// --vdp2-reads <file> (#130): the screens the cycle patterns or ZMCTL leave without their reads, every frame
		// (vdp2_reads.h has the format). Native only: htmlsaturn stays fixed since 22-11-2026.
		std::string inputPath, dumpDir, audioPath, smemArg, smemPath, cartName, backupPath, cartBackupPath, sciOutPath, mednafenDebugPath, vdp2ReadsPath, scspKeysPath;
		for(int i = 4; i + 1 < argc; i++)
		{
			if(std::string(argv[i]) == "--input") inputPath = argv[i + 1];
			else if(std::string(argv[i]) == "--dump") dumpDir = argv[i + 1];
			else if(std::string(argv[i]) == "--audio") audioPath = argv[i + 1];
			else if(std::string(argv[i]) == "--cart") cartName = argv[i + 1];
			else if(std::string(argv[i]) == "--backup") backupPath = argv[i + 1];
			else if(std::string(argv[i]) == "--cart-backup") cartBackupPath = argv[i + 1];
			else if(std::string(argv[i]) == "--smem") smemArg = argv[i + 1];
			else if(std::string(argv[i]) == "--smem-file") smemPath = argv[i + 1];
			else if(std::string(argv[i]) == "--sci-out") sciOutPath = argv[i + 1];
			else if(std::string(argv[i]) == "--mednafen-debug") mednafenDebugPath = argv[i + 1];
			else if(std::string(argv[i]) == "--vdp2-reads") vdp2ReadsPath = argv[i + 1];
			else if(std::string(argv[i]) == "--scsp-keys") scspKeysPath = argv[i + 1];
		}
		// An option with no value after it is a usage error, not an option left out: a run that silently started
		// with a cold SMEM would be taken for one that started with the bytes asked for.
		if(std::string(argv[argc - 1]) == "--smem" || std::string(argv[argc - 1]) == "--smem-file")
		{
			std::cerr << "HEADLESS: " << argv[argc - 1] << " needs a value" << std::endl;
			return 2;
		}
		Smem smemPowerOn{};
		bool smemFileExisted = false;
		if(!smemPath.empty())
		{
			try { smemPowerOn = readSmemFile(smemPath, &smemFileExisted); }
			catch(const std::exception& e) { std::cerr << "HEADLESS: --smem-file: " << e.what() << std::endl; return 2; }
		}
		if(!smemArg.empty() && !parseSmem(smemArg, smemPowerOn))
		{
			std::cerr << "HEADLESS: --smem: " << smemArg << " is not 8 hex digits (SMEM1 to SMEM4)" << std::endl;
			return 2;
		}
		for(int i = 4; i < argc; i++)
			if(std::string(argv[i]) == "--unformatted") unformattedBackup = true;
		if(!cartName.empty())
		{
			for(const CartOption& c : CART_OPTIONS)
				if(cartName == c.name) cartOverride = c.type;
			if(cartOverride == CART_BY_SERIAL)
			{
				std::cerr << "HEADLESS: --cart " << cartName << ": not a cartridge (none, backup-4m, backup-8m, backup-16m or backup-32m)" << std::endl;
				return 2;
			}
		}
		// A run that writes the frame, the dump, a backup image, the SCI's output, the VDP2's reads or the SCSP's keys wants the state at exactly frame N, as frame.mjs
		// runs it: no hang detection, no wall clock, and stdout keeps only frame.mjs's lines (input, dump, FAIL).
		const bool frameMode = !pngPath.empty() || !inputPath.empty() || !dumpDir.empty() || !audioPath.empty()
			|| !backupPath.empty() || !cartBackupPath.empty() || !sciOutPath.empty() || !vdp2ReadsPath.empty() || !scspKeysPath.empty();
		if(frameMode && maxFrames < 1) { std::cerr << "HEADLESS: <frames> must be a positive integer" << std::endl; return 2; }
		std::vector<InputStep> inputSteps;
		if(!inputPath.empty())
		{
			try { inputSteps = readInputSteps(inputPath, maxFrames); }
			catch(const std::exception& e) { std::cerr << "HEADLESS: " << e.what() << std::endl; return 2; }
		}
		std::ostream& out = (traceMode || frameMode) ? std::clog : std::cout;

		out << "HEADLESS: BIOS = " << fs::path(biosPath).filename().string() << std::endl;
		out << "HEADLESS: game = " << gamePath << std::endl;
		out << "HEADLESS: frame cap = " << maxFrames << std::endl;

		// Initialize regions
		// The field's timing is the bus's (latchFieldTiming, #197).
		REGIONS_ntsc.name = "NTSC";
		REGIONS_ntsc.vertical = 224;

		REGIONS_pal.name = "PAL";
		REGIONS_pal.vertical = 240;

		// The state block of headless.mjs: the system clock on the bus, both SH-2 connected, the VDPs.
		bus.connectScheduler(&plan);
		cpu = std::make_unique<Sh2>(bus, "master");
		bus.connectCpu(cpu.get());
		plan.connectCpu(cpu.get());   // its progress interpolates the clock within each segment
		cpuSlave = std::make_unique<Sh2>(bus, "slave");
		bus.connectCpuSlave(cpuSlave.get());
		vdp2 = new Vdp2(&bus);
		bus.connectVdp2(vdp2);   // its cycle patterns grant the CPU's VRAM accesses (#228)
		vdp1 = new Vdp1(&bus);

		// --- Boot: BIOS, disc, reset (same order as the browser) ---
		std::ifstream biosFile(biosPath, std::ios::binary);
		if(!biosFile.is_open())
		{
			std::cerr << "HEADLESS: failed to open BIOS file: " << biosPath << std::endl;
			return 2;   // a load error, as frame.mjs's (#154)
		}
		std::vector<uint8_t> biosBytes((std::istreambuf_iterator<char>(biosFile)), std::istreambuf_iterator<char>());
		applyBios(fs::path(biosPath).filename().string(), biosBytes.data(), biosBytes.size());
		// SMEM at power-on (#151): the bus's constructor left it at 0, a console with no battery; nothing before the
		// first frame writes it, so this is what the BIOS's first INTBACK reads.
		bus.smpcSmem = smemPowerOn;
		if(!smemArg.empty() || !smemPath.empty())
			out << "HEADLESS: SMEM at power-on = " << smemText(smemPowerOn)
				<< (smemArg.empty() ? (smemFileExisted ? " (from --smem-file)" : " (--smem-file not there yet: 0)") : " (--smem)") << std::endl;

		out << "HEADLESS: detected region = " << currentRegion().name << " (esPal=" << (bus.isPal() ? "true" : "false") << ")" << std::endl;

		reader = loadDiscFromCue(gamePath);
		const auto* info = reader->info();
		std::string regions;
		if(info) for(const auto& r : info->regions) regions += (regions.empty() ? "" : ",") + r;
		out << "HEADLESS: disc mounted -> " << ((info && !info->title.empty()) ? info->title : "(no header)")
			<< " | " << ((info && !info->productNumber.empty()) ? info->productNumber : "-")
			<< " | tracks: " << reader->tracks.size() << " | disc region: " << (regions.empty() ? "-" : regions) << std::endl;

		// The backup memories at power-on (#150): as the console leaves them unformatted with --unformatted (the
		// cartridge's was left so by loadDiscFromCue), then the images that exist over them.
		if(unformattedBackup) bus.blankBackup();
		if(!cartBackupPath.empty() && !(cart && cart->bupram))
		{
			std::cerr << "HEADLESS: --cart-backup: the slot has no backup cartridge (--cart backup-4m, backup-8m, backup-16m or backup-32m)" << std::endl;
			delete vdp2; delete vdp1;
			return 2;
		}
		{
			std::string error;
			bool loaded = false;
			if(!backupPath.empty())
			{
				if(!readBackupImage(backupPath, bus.backupRam.data(), bus.backupRam.size(), loaded, error))
				{
					std::cerr << "HEADLESS: --backup: " << error << std::endl;
					delete vdp2; delete vdp1;
					return 2;
				}
				out << "HEADLESS: internal backup memory = " << (loaded ? backupPath : "(no image yet: the console's, written at the end)") << std::endl;
			}
			if(!cartBackupPath.empty())
			{
				if(!readBackupImage(cartBackupPath, cart->buf.data(), cart->buf.size(), loaded, error))
				{
					std::cerr << "HEADLESS: --cart-backup: " << error << std::endl;
					delete vdp2; delete vdp1;
					return 2;
				}
				out << "HEADLESS: cartridge backup memory = " << (loaded ? cartBackupPath : "(no image yet: the cartridge's, written at the end)") << std::endl;
			}
		}
		if(cart) out << "HEADLESS: cartridge = " << cart->name << " (id " << hexStr(cart->id, 2) << ")" << (unformattedBackup ? ", unformatted" : "") << std::endl;

		// Slave tracing from now on: when X-Men stops the slave (halted), its histPc
		// keeps the last 16 PCs BEFORE dying (where it jumped into nowhere from).
		cpuSlave->tracing = true;
		cpu->tracing = true;

		// The audio of each frame (#105): drained after every frame when --trace hashes it or --audio writes it.
		WavFloatWriter audioFile;
		if(!audioPath.empty() && !audioFile.open(audioPath))
		{
			std::cerr << "HEADLESS: --audio: can't write " << audioPath << std::endl;
			delete vdp2; delete vdp1;
			return 2;
		}
		AudioFrame audio;

		// The SCI's characters (#149). Connected after applyBios: its reset() builds both CPUs anew.
		SciOutWriter sciOut;
		if(!sciOutPath.empty())
		{
			if(!sciOut.open(sciOutPath))
			{
				std::cerr << "HEADLESS: --sci-out: can't write " << sciOutPath << std::endl;
				delete vdp2; delete vdp1;
				return 2;
			}
			sciOut.attach(*cpu, *cpuSlave);
		}
		// The Mednafen debug port (#207): the bus's own hook, which reset() doesn't touch.
		MednafenDebugWriter mednafenDebug;
		if(!mednafenDebugPath.empty())
		{
			if(!mednafenDebug.open(mednafenDebugPath))
			{
				std::cerr << "HEADLESS: --mednafen-debug: can't write " << mednafenDebugPath << std::endl;
				delete vdp2; delete vdp1;
				return 2;
			}
			mednafenDebug.attach(bus);
		}
		// The VDP2's missing reads (#130).
		Vdp2ReadsWriter vdp2Reads;
		if(!vdp2ReadsPath.empty() && !vdp2Reads.open(vdp2ReadsPath))
		{
			std::cerr << "HEADLESS: --vdp2-reads: can't write " << vdp2ReadsPath << std::endl;
			delete vdp2; delete vdp1;
			return 2;
		}
		// The SCSP's key on and off, with the slot's registers (#200). Connected after applyBios, as the SCI: the
		// engine is the bus's own, built once, and reset() keeps its hook.
		ScspKeysWriter scspKeys;
		if(!scspKeysPath.empty())
		{
			if(!bus.scspEngine || !scspKeys.open(scspKeysPath))
			{
				std::cerr << "HEADLESS: --scsp-keys: can't write " << scspKeysPath << std::endl;
				delete vdp2; delete vdp1;
				return 2;
			}
			scspKeys.attach(*bus.scspEngine);
		}

		// --- Run frames, instrumenting the boot and detecting the hang ---
		bool tvmdSawDisp = false;
		int64_t cyclesPeak = 0;
		bool hangDetected = false;
		std::string reasonHang;
		bool candidateLogged = false;

		// Window of end-of-frame PCs to detect the tight loop by its MODE (not by
		// range): that way it tolerates the frame occasionally cutting inside the VBlank handler,
		// which brings in a distant PC and used to break the range-based detector.
		const int WINDOW_PC = 96;
		std::vector<int32_t> ringPc(WINDOW_PC, -1);
		int ringIdx = 0, ringFull = 0;
		bool tightLoop = false;
		uint32_t pcMode = 0;
		int cntMode = 0;

		auto startTime = std::chrono::steady_clock::now();
		const auto CAP_MS = std::chrono::milliseconds(8 * 60 * 1000);

		for(int f = 0; f < maxFrames; f++)
		{
			bus.traceEvents = cpu->traceEvents = f >= eventFrom && f <= eventTo;
			for(const InputStep& step : inputSteps)
				if(step.frame == f)
				{
					applyInputStep(bus, step);
					std::cout << describeInputStep(step, f) << std::endl;
				}
			sciOut.setFrame(f);
			scspKeys.setFrame(f);
			try { runFrame(); }
			catch(const M68kCore::FatalError& e) { std::cerr << "DIAG frame " << f << ": FatalError " << e.error << " " << e.message << std::endl; throw; }
			catch(const M68kCore::Exception23& e) { std::cerr << "DIAG frame " << f << ": Exception23 " << e.num << std::endl; throw; }
			catch(const std::exception& e) { std::cerr << "DIAG frame " << f << ": " << e.what() << std::endl; throw; }
			catch(...) { std::cerr << "DIAG frame " << f << ": unknown exception" << std::endl; throw; }
			if(!sciOutPath.empty()) sciOut.endFrame(*cpu, *cpuSlave);
			if(!vdp2ReadsPath.empty()) vdp2Reads.endFrame(f, *vdp2);
			if(traceMode || !audioPath.empty())
			{
				drainAudio(bus.scspEngine, audio);
				audioFile.write(audio);
			}

			if(traceMode)
			{
				std::cout << "f=" << f
					<< " m=" << hexStr(cpu->pc, 8)
					<< " mc=" << cpu->cycles
					<< " s=" << hexStr(cpuSlave->pc, 8)
					<< " sc=" << cpuSlave->cycles   // the slave's own counter, as mc= is the master's (#118: #115's split of the frame)
					<< " sh=" << (bus.smpcSlaveOn ? 1 : 0)
					<< " wl=" << hexStr(fnv1a(bus.wramLow.data(), bus.wramLow.size()), 8)
					<< " wh=" << hexStr(fnv1a(bus.wramHigh.data(), bus.wramHigh.size()), 8)
					<< " vr=" << hexStr(fnv1a(bus.vdp2Vram.data(), bus.vdp2Vram.size()), 8)
					<< " v1=" << hexStr(fnv1a(bus.vdp1Vram.data(), bus.vdp1Vram.size()), 8)   // VDP1 VRAM: command and Gouraud tables (#118)
					<< " sr=" << hexStr(fnv1a(bus.soundRam.data(), bus.soundRam.size()), 8)
					<< " rt=" << bus.rtcMs // clock for frame-by-frame comparison (#66)
					<< " an=" << audio.left.size() << " au=" << hexStr(audioHash(audio), 8)   // the frame's samples and their hash, diag/audio-hash.mjs's mix (#105)
					<< "\n";
				if(f == dumpFrame)   // optional: write the five hashed blocks at that frame (trace.mjs does the same)
				{
					const auto dumpBlock = [f](const char* n, const uint8_t* d, size_t len) {
						std::ofstream out(std::string(n) + "_cpp_" + std::to_string(f) + ".bin", std::ios::binary);
						out.write(reinterpret_cast<const char*>(d), static_cast<std::streamsize>(len));
					};
					dumpBlock("wl", bus.wramLow.data(), bus.wramLow.size());
					dumpBlock("wh", bus.wramHigh.data(), bus.wramHigh.size());
					dumpBlock("vr", bus.vdp2Vram.data(), bus.vdp2Vram.size());
					dumpBlock("v1", bus.vdp1Vram.data(), bus.vdp1Vram.size());
					dumpBlock("sr", bus.soundRam.data(), bus.soundRam.size());
				}
				continue;   // trace.mjs runs plain frames: no progress lines, no hang detection
			}
			if(frameMode) continue;   // frame.mjs runs plain frames too

			const uint32_t tvmdVal = tvmd();

			if(tvmdVal & 0x8000) tvmdSawDisp = true;
			if(cpu->cycles > cyclesPeak) cyclesPeak = cpu->cycles;

			// Periodic log of the boot.
			if(f < 20 || f % 200 == 0)
			{
				std::cout << "f=" << f
					<< " pc=" << hexStr(cpu->pc, 8)
					<< " cycles=" << cpu->cycles
					<< " TVMD=" << hexStr(tvmdVal, 4) << (tvmdVal & 0x8000 ? " DISP" : " ----")
					<< " BGON=" << hexStr(bgon(), 4)
					<< " slaveOn=" << (bus.smpcSlaveOn ? "true" : "false")
					<< " sndOn=" << (bus.smpcSoundOn ? "true" : "false")
					<< " auth=" << (bus.cd ? std::to_string(bus.cd->authType) : "-")
					<< " cdSt=" << (bus.cd ? hexStr(bus.cd->pos.status & 0xFF, 2) : "-")
					<< std::endl;
			}

			// Hang detection by the MODE of the end-of-frame PCs.
			ringPc[ringIdx] = static_cast<int32_t>(cpu->pc); ringIdx = (ringIdx + 1) % WINDOW_PC;
			if(ringFull < WINDOW_PC) ringFull++;
			if(ringFull == WINDOW_PC && (f & 15) == 0)
			{
				// Most populated cluster: for each PC, how many land in [pc, pc+0x40).
				cntMode = 0; pcMode = 0;
				for(int i = 0; i < WINDOW_PC; i++)
				{
					const int64_t base = static_cast<uint32_t>(ringPc[i]);
					int c = 0;
					for(int j = 0; j < WINDOW_PC; j++){ const int64_t d = static_cast<int64_t>(static_cast<uint32_t>(ringPc[j])) - base; if(d >= 0 && d < 0x40) c++; }   // JS numbers: no wrap
					if(c > cntMode){ cntMode = c; pcMode = static_cast<uint32_t>(base); }
				}
				tightLoop = cntMode >= static_cast<int>(std::floor(WINDOW_PC * 0.78));   // >= ~75 out of 96 in a loop of <0x40
			}

			// REAL hang: a tight master loop + a DEAD CPU that corroborates that something
			// broke (the slave jumping into nowhere, or the sound 68k). A CD loading
			// wait is also a tight loop, but there no CPU dies: that is NOT a hang.
			if(tightLoop && tvmdSawDisp && (cpuSlave->halted || m68kDied))
			{
				hangDetected = true;
				reasonHang = "master in loop " + hexStr(pcMode, 8) + " (" + std::to_string(cntMode) + "/" + std::to_string(WINDOW_PC) + " frames)";
				if(cpuSlave->halted) reasonHang += " + slave HALTED at " + hexStr(cpuSlave->pc, 8);
				if(m68kDied) reasonHang += " + sound 68k DEAD";
				std::cout << "HEADLESS: hang detected at frame " << f << " -> " << reasonHang << std::endl;
				break;
			}
			// Tight loop without a dead CPU: probably a loading wait. Warn once and carry on.
			if(tightLoop && tvmdSawDisp && !candidateLogged)
			{
				std::cout << "HEADLESS: master confined to " << hexStr(pcMode, 8)
					<< " but no CPU died (probably a CD loading wait, not a hang); still running" << std::endl;
				candidateLogged = true;
			}

			auto now = std::chrono::steady_clock::now();
			if(std::chrono::duration_cast<std::chrono::milliseconds>(now - startTime) > CAP_MS)
			{
				std::cout << "HEADLESS: cut by wall clock (" << (CAP_MS.count() / 1000) << "s) at frame " << f << std::endl;
				break;
			}
		}

		// The counts of the warnings each CPU folded (#196), at the end of the run they were counted in.
		cpu->warnFlush();
		cpuSlave->warnFlush();

		// The dump goes out before the frame and whatever it gives, as frame.mjs's: a run with no video is
		// exactly when a test wants the chips' state.
		if(!dumpDir.empty())
		{
			try { std::cout << writeDump(bus, dumpDir) << std::endl; }
			catch(const std::exception& e) { std::cerr << "HEADLESS: --dump: " << e.what() << std::endl; delete vdp2; delete vdp1; return 2; }
		}
		if(!vdp2ReadsPath.empty() && !vdp2Reads.close()) { std::cerr << "HEADLESS: --vdp2-reads: can't write " << vdp2ReadsPath << std::endl; delete vdp2; delete vdp1; return 2; }
		if(!scspKeysPath.empty())
		{
			bus.scspEngine->keyHook = nullptr;   // the writer goes out of scope with this block
			if(!scspKeys.close()) { std::cerr << "HEADLESS: --scsp-keys: can't write " << scspKeysPath << std::endl; delete vdp2; delete vdp1; return 2; }
		}
		if(!mednafenDebugPath.empty() && !mednafenDebug.close(bus)) { std::cerr << "HEADLESS: --mednafen-debug: can't write " << mednafenDebugPath << std::endl; delete vdp2; delete vdp1; return 2; }
		if(!sciOutPath.empty() && !sciOut.close()) { std::cerr << "HEADLESS: --sci-out: can't write " << sciOutPath << std::endl; delete vdp2; delete vdp1; return 2; }
		if(!audioPath.empty() && !audioFile.close()) { std::cerr << "HEADLESS: --audio: can't write " << audioPath << std::endl; delete vdp2; delete vdp1; return 2; }
		// The battery keeps SMEM as the run left it (#151): what the BIOS or the program set with SETSMEM.
		if(!smemPath.empty())
		{
			try { writeSmemFile(smemPath, bus.smpcSmem); }
			catch(const std::exception& e) { std::cerr << "HEADLESS: --smem-file: " << e.what() << std::endl; delete vdp2; delete vdp1; return 2; }
			out << "HEADLESS: SMEM at the end = " << smemText(bus.smpcSmem) << " -> " << smemPath << std::endl;
		}
		// The backup memories back to their images (#150), after the last frame as the dump takes them.
		if(!backupPath.empty() && !writeBackupImage(backupPath, bus.backupRam.data(), bus.backupRam.size()))
			{ std::cerr << "HEADLESS: --backup: can't write " << backupPath << std::endl; delete vdp2; delete vdp1; return 2; }
		if(!cartBackupPath.empty() && !writeBackupImage(cartBackupPath, cart->bufferRaw(), cart->buf.size()))
			{ std::cerr << "HEADLESS: --cart-backup: can't write " << cartBackupPath << std::endl; delete vdp2; delete vdp1; return 2; }
		const int pngResult = pngPath.empty() ? 0 : writeFramePng(pngPath);
		if(traceMode || frameMode) { delete vdp2; delete vdp1; return pngResult; }

		std::string reason = hangDetected ? "hang-detected" : (tvmdSawDisp ? "frame-cap" : "video-never-started");

		// (the JSON state dump of headless.mjs is not ported yet)

		std::cout << std::endl << "===================== SUMMARY =====================" << std::endl;
		std::cout << "reason: " << reason << std::endl;
		std::cout << "frames run: " << framesEmulated << std::endl;
		std::cout << "TVMD ever saw DISP: " << (tvmdSawDisp ? "true" : "false") << " | TVMD now: " << hexStr(tvmd(), 4) << std::endl;
		std::cout << "master cycles (peak): " << cyclesPeak << std::endl;
		std::cout << "master pc: " << hexStr(cpu->pc, 8) << " sr: " << hexStr(cpu->sr, 8) << " imask: " << ((cpu->sr >> 4) & 0xF) << " halted: " << (cpu->halted ? "true" : "false") << std::endl;
		std::cout << "slave on: " << (bus.smpcSlaveOn ? "true" : "false") << " pc: " << hexStr(cpuSlave->pc, 8) << " halted: " << (cpuSlave->halted ? "true" : "false") << std::endl;

		uint32_t imr = bus._readRegBE(bus.scuRegs.data(), 0xA0, 4);
		uint32_t ist = bus._readRegBE(bus.scuRegs.data(), 0xA4, 4);
		std::cout << "scuPending: " << hexStr(bus.scuPending, 8) << " | IMR: " << hexStr(imr, 8) << " | IST: " << hexStr(ist, 8) << std::endl;

		// (headless.mjs then prints the master loop and its PC-relative literals, from the dump: not ported yet)
		delete vdp2;
		delete vdp1;
		return pngResult;
	}
}