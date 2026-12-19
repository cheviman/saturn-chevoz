/**
 *    Name:         machine.h
 *    Description:  The emulated console as one machine: its chips, the frame loop, the BIOS and the disc loader, shared
 *                  by chevoz_headless and chevoz's window (#261: one loader, not two).
 *    Version:      0.4.21
 *    Created:      29-11-2026
 *    Modified:     18-12-2026 (#899, STATE_VERSION 42), 17-12-2026 (0.4.20: #822, STATE_VERSION 40; 0.4.21: main's #834 merged, STATE_VERSION 41),
 *                  16-12-2026 (#834's 39 on main; 0.4.19: #822, STATE_VERSION 39; 0.4.18: cdDriveOde and STATE_VERSION 38, #634, #653),
 *                  12-12-2026 (#485: STATE_VERSION 32; #469, #470: 33 and 34; #643, #644: 35; #645-#647: 36;
 *                  0.4.15: #632, discFileOf; 0.4.16: #447, frameHooks; 0.4.17: #554, 37)
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "sh2/sh2.h"
#include "scheduler/scheduler.h"
#include "system_bus/system_bus.h"
#include "vdp1/vdp1.h"
#include "vdp2/vdp2.h"
#include "vdp2_worker/vdp2_worker.h"
#include "m68k/m68k.h"
#include "machine/state_io.h"
#include "cd/cd.h"
#include "cart/cart.h"

#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

// One machine per process: the state headless.cpp kept in file statics (htmlsaturn's index.html globals), moved here
// as it was, so the headless's runs stay byte for byte what they were. It powers on again in the same process (#332):
// build() takes apart the machine an earlier power-on left and builds it anew, so chevoz's window changes the disc
// and a libretro frontend reloads its content (#267) without a new process. Two machines at once remain out of reach.
namespace saturn
{
namespace machine
{
	// A disc that can't be loaded, with the reason and without a program's prefix: the headless prints "HEADLESS: "
	// before it and exits 1, as it did when the loader exited by itself; the window shows it.
	struct DiscError : std::runtime_error
	{
		explicit DiscError(const std::string& what) : std::runtime_error(what) {}
	};

	struct RegionInfo
	{
		std::string name;
		int32_t vertical;
	};

	// --cart (#150): the backup carts by the name the issue gives them, the chip's Mbit as Yabause names its
	// types. Their sizes and IDs are cart.cpp's CART_SPECS (//? there: not in the manuals Sebas allows).
	// "none" (#156) leaves the slot empty whatever the disc's serial asks for. Until #167 every Janus disc
	// carried the product ID T-99901G, which CART_GAMES gives the 1 MB RAM cart; now its default is JANUS.
	// ram-1m and ram-4m (#388): the two RAM carts, by their bytes as Janus's dram_cart_size_get gives them, so a
	// program's cartridge heap can be run on any disc; their maps and IDs are cart.cpp's too.
	struct CartOption { const char* name; int type; };
	const CartOption CART_OPTIONS[] = {
		{ "none", Cartridge::NONE },
		{ "backup-4m", Cartridge::BACKUP_512K },
		{ "backup-8m", Cartridge::BACKUP_1M },
		{ "backup-16m", Cartridge::BACKUP_2M },
		{ "backup-32m", Cartridge::BACKUP_4M },
		{ "ram-1m", Cartridge::RAM_1M },
		{ "ram-4m", Cartridge::RAM_4M },
	};
	const int CART_BY_SERIAL = -1;

	extern SystemBus bus;
	extern Scheduler plan;
	extern std::unique_ptr<Sh2> cpu;
	extern std::unique_ptr<Sh2> cpuSlave;
	extern Vdp2* vdp2;
	extern Vdp1* vdp1;
	extern bool biosLoaded;
	extern std::unique_ptr<M68k> m68k;
	extern std::unique_ptr<CdReader> reader;
	extern std::unique_ptr<Cartridge> cart;
	extern int64_t framesEmulated;
	extern RegionInfo REGIONS_ntsc;
	extern RegionInfo REGIONS_pal;
	extern bool m68kDied;
	extern int cartOverride;
	extern bool unformattedBackup;
	extern bool fullNamesDisc;
	// The SH-2s' segments end at every SCSP sample (#515, runFrame), true from the start; false ends them at the
	// scheduler's events only, the grain before #515: the control of tests/machine/scsp_sample_grain.cpp. Not machine
	// state: powerOff leaves it as the caller set it.
	extern bool scspSampleGrain;
	// The CD block's SH-1 firmware (#465, --cdblock-firmware): the 64 KB ROM image the board runs, empty for the
	// high-level CD block, the default. The caller's setting, as cartOverride: build() makes the board from it.
	extern std::vector<uint8_t> cdblockFirmware;
	// The high-level CD block's drive (#634, #653, --drive): false the console's own with its measured times, the
	// default; true an ODE in its place, the drive before 15-12-2026. The caller's setting: build() gives it to the bus.
	extern bool cdDriveOde;

	// The debugging core's view inside a frame (#447): the frame loop calls these at the points a debugger stops at,
	// so a stop needs no copy of the loop. Null when nobody debugs, and the caller's setting as scspSampleGrain: not
	// machine state, powerOff leaves it. They observe: what they do mustn't change the machine (debug/debugger.cpp
	// blocks the core's thread in them, and the frame goes on from where it stood).
	struct FrameHooks
	{
		virtual ~FrameHooks() = default;
		// Before an SH-2 runs a step() of stepsBlock: its PC is the instruction it is about to run.
		virtual void sh2Before(Sh2& c) = 0;
		// After that step(); `executed`: an instruction ran or an exception was entered (the PC moved). False when the
		// step only let time pass (SLEEP, a write buffer's wait).
		virtual void sh2After(Sh2& c, bool executed) = 0;
		// After an H-Blank-IN is dispatched: `line` is the line it began, plan.nextLine()'s.
		virtual void lineBegun(int32_t line) = 0;
	};
	extern FrameHooks* frameHooks;

	const RegionInfo& currentRegion();
	// Wires the chips as a console, before applyBios. A machine built before in this process is powered off first
	// (powerOff), so every power-on starts from the state a fresh process starts from (#332).
	void build();
	// Takes the machine apart: the chips, the disc and the cartridge freed, the bus and the scheduler built anew where
	// they are, and every piece of the machine's state above back to what the process starts with. What the caller
	// chose for the slot and the backup memories (cartOverride, unformattedBackup, fullNamesDisc) stays: it is the
	// caller's setting, not the machine's state. What the console's battery keeps across a power cycle (the backup
	// memory, SMEM, the clock) is not kept here: a fresh process gets the memories from their files (--backup,
	// --smem-file) and the clock from the bus's constructor, and so does the next power-on.
	void powerOff();
	void runFrame();
	void reset();
	void applyBios(const std::string& name, const uint8_t* data, size_t size);
	bool readBackupImage(const std::string& path, uint8_t* dest, size_t size, bool& loaded, std::string& error);
	bool writeBackupImage(const std::string& path, const uint8_t* data, size_t size);
	// What a loose file is to the loader, by its extension in any case: a cue, a CHD, an image (.iso, .bin or .img), or
	// none of them (#632). The debugging core's load (#448) takes its files by the same list.
	enum class DiscFile { NONE, CUE, CHD, IMAGE };
	DiscFile discFileOf(const std::string& path);
	// A folder, a disc folder or a loose .cue/.chd/.iso/.bin/.img, mounted on the bus with its cartridge. Throws DiscError,
	// also for a path that is neither (#632): a file of another kind, or nothing there.
	std::unique_ptr<CdReader> loadDiscFromCue(const std::string& path);
	// What the gallery (#263) reads of a disc without mounting it: track 1's first PEEK_SECTORS sectors, enough for
	// the IP.BIN in sector 0 (CdReader::info()) and the ISO 9660 volume descriptor in sector 16 (rootDir), at the
	// largest sector a track has (raw, 2352 bytes).
	const size_t PEEK_SECTORS = 32;
	const size_t PEEK_SECTOR_MAX = 2352;
	struct DiscPeek
	{
		std::unique_ptr<CdReader> reader;   // the head of track 1, loaded as a loose image
		std::string trackFile;              // the file holding track 1: the cue's first FILE, or the image itself
		std::vector<std::string> files;     // every FILE of a cue, resolved as the loader resolves them; empty for an image
		int filesOpened = 0;                // the cue and the track file: what a scan that peeks opens
	};
	// A .cue or a loose .iso/.bin/.img. Throws DiscError when a file is missing or can't be opened.
	DiscPeek peekDisc(const std::string& path);
	// Puts a cartridge in the slot: cartOverride's, or the one `disc`'s serial asks for. loadDiscFromCue calls it; the
	// window calls it again once the game's own settings are known, before the first frame (#264).
	void chooseCartridge(CdReader* disc);
	// The save state (#264): the whole machine between two frames, every chip's members walked by its serialize()
	// (machine/state_io.h) after this file's own. Taken and loaded only between runFrame() calls.
	//  - saveState: the bytes, with a header naming this build's state version, the disc's product number and the
	//    BIOS's hash, so a load into another disc or BIOS is refused instead of running garbage.
	//  - loadState: throws StateError with the reason and leaves the machine as it was (it takes a state of its own
	//    first and puts it back).
	// The disc and the BIOS are not in the state: they are files the load needs mounted as they were.
	// 2: the padded structs walk their members (StateIo's wholeBytes). 3: the SCU DMA's transfers still to end and the
	// cycle its engine is free from (#326), with the scheduler's fifth event. 4: the FTCSR flags each SH-2 has read
	// (#327). 5: the FRT's TEMP (#313). 6: the SCI's, the WDT's and the DMAC's status flags each SH-2 has read
	// (#360). 7: each queued interrupt's source, the on-chip ones held as levels (#268). 8: the VDP1's drawing state
	// without the colour mode's visibility mask (#282). 9: an inverted line's end codes found before it is drawn (#283).
	// 10: the SMPC's INTBACK peripheral phase, its V-BLANK-OUT wait and SF kept busy between batches (#281). 11: the
	// frame's displayed lines in the scheduler, VCNT's origin (#357). 12: each SCU DMA transfer's cursor, its data
	// moving as the time passes (#382). 13: the SCSP timers without their reload, a TIMx write sets the count (#289).
	// 14: the line timer 1's count ends in against timer 0, and the scheduler's sixth event (#287). 15: each SH-2's
	// hold on interrupts after LDC, STC, LDS and STS (#413). 16: the SMPC's CD block held in reset (#280) and the
	// command whose effect waits for its time's end (#278, #279). 17: the VDP1's drawing on the system clock, its next
	// table's cycle, its draw end and COPR's timeline, and the scheduler's seventh event (#387). 18: each SH-2's write
	// buffer (#325). 19: each SH-2's CCR write landing with the fetches after it (#422). 20: an inverted line's end
	// codes met as it is drawn again, as the console does (#283). 21: the time from V-BLANK-OUT to an INTBACK's first
	// batch of peripheral data (#426). 22: the VDP1's bank displayed in a 1-cycle field, erased when handed back
	// (#421). 23: the CD block coming up after CDON (#280). 24: the INTBACK's IREG1 (#281). 25: the VDP1's
	// Gouraud walk, its two ends' entries and its dots in place of its steps (#285). 26: the VDP2's images carry
	// their ratio, and the sprite layer is one of them (#294). 27: whether the CD block is the SH-1 board, and the
	// board's state with it (#465).
	// 28: a TIMx write's reload, which the timer's next count takes, as the console does (#289).
	// 29: the VDP1's drawing keeps the fraction of a cycle its tables left, the console's time a table and a
	// line (#428).
	// 30: an SCU DMA transfer held on an indirect entry the engine can't make (#286).
	// 31: which instruction raised the waiting CPU address error, and whether it was a delay slot (#364).
	// 32: the sound side's clock within its sample and the SCSP DMA's share of it, in place of the machine's count of
	// samples apart from the 68000's (#485).
	// 33: the CD block board's bus hold, which its DMA's units take (#469).
	// 34: the CD block board's refresh timer (#470).
	// 35: the CD block board's CPU leaves SLEEP past it and holds MACH's 10 bits (#643, #644): a 34 state can hold
	// the SLEEP's second pass and a MACH the SH-1 cannot.
	// 36: the CD block board's MPEG card requests on the clock, the disc's sessions and the TOC being read, and the
	// sector whose words go out at the drive's pace (#646, #647, #645).
	// 37: the frame buffer change's event and what it took at V-Blank-OUT (#554).
	// 38: the drive's first Play lock and the auth's wait (#634, #653).
	// 39: the SCU's sources held since the SH-2 took them, in place of the masked ones' latch, which is IST now (#822).
	// 40: the SCU's sources passed at their rise and not taken yet, whose IST bit the taking clears (#822).
	// 41: 40 with the late PEND's wait (#834, 39 on main before the merge).
	// 42: V-Blank-OUT's interrupt is an event of its own (#899).
	const uint32_t STATE_VERSION = 42;
	std::vector<uint8_t> saveState();
	void loadState(const std::vector<uint8_t>& bytes);
	// The product number a state was saved with, without loading it ("" when the bytes aren't a state).
	std::string stateProduct(const std::vector<uint8_t>& bytes);

	// The console's region (#264): the SMPC's area code, which the BIOS compares with the disc's before it boots it.
	//  "bios": as the BIOS's header gives it (SystemBus::_detectAreaBios, what every run did before #264);
	//  "disc": the disc's first area symbol among J, U and E (IP.BIN's area field as cd.cpp's mapRegions reads it);
	//  "japan", "north-america", "europe": forced. Call after the disc is mounted, before the first frame.
	// Returns the region now in force, by name.
	std::string applyRegion(const std::string& mode);

	// Composes the frame into vdp2->fb (RGBA, vdp2->width x vdp2->height). False with the reason when the VDP1's
	// compose throws; displayOff says whether TVMD's DISP was 0 (the frame is then the blanking's colour, #249).
	bool composeFrame(bool& displayOff, std::string& error);
	// The same composition of the machine as it is now, on the composing thread (#441): returns once the thread has
	// copied what it reads, having waited for the frame before, and `done` gets the frame there. The core goes on
	// meanwhile; vdp2->fb is not the frame until finishFrames(). saveState() calls that itself.
	bool composeFrameApart(vdp2_worker::FrameDone done, std::string& error);
	// Waits for the frames composed apart and leaves the VDPs' buffers as composing them in line would have.
	bool finishFrames(std::string& error);
	// Waits for the frame in hand without giving anything back: before what its `done` writes into goes away.
	void abandonFrames();
}
}
