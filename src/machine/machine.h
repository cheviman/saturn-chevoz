/**
 *    Name:         machine.h
 *    Description:  The emulated console as one machine: its chips, the frame loop, the BIOS and the disc loader, shared
 *                  by chevoz_headless and chevoz's window (#88: one loader, not two).
 *    Version:      0.4.38
 *    Created:      29-11-2026
 *    Modified:     31-12-2026 (#364: STATE_VERSION 70), 28-12-2026 (#360: STATE_VERSION 69; #378: STATE_VERSION 68), 27-12-2026 (#359: STATE_VERSION 66), 27-12-2026 (#355: --cart netlink and STATE_VERSION 64), 27-12-2026 (0.4.38: STATE_VERSION 63, the VDP1's erase registers as of the last change; 0.4.37: #351, STATE_VERSION 62), 26-12-2026 (0.4.36: #348, STATE_VERSION 61; 0.4.35: #347, STATE_VERSION 60; 0.4.34: #208, STATE_VERSION 59; 0.4.33: #307, STATE_VERSION 58; 0.4.32: #344, STATE_VERSION 57; 0.4.31: #93, insertDisc), 22-12-2026 (0.4.30: #284, STATE_VERSION 49), 21-12-2026 (0.4.25: #299, driveDisc, readDisc and putDriveDisc; 0.4.22: #161, STATE_VERSION 43; 0.4.23: #269, STATE_VERSION 44; 0.4.24: #171, STATE_VERSION 45;
 *                  0.4.26: #295, the Action Replay, --cart ar and STATE_VERSION 46; 0.4.27: #261, fnv1a and biosHash; 0.4.28: #308, STATE_VERSION 47; 0.4.29: #314, STATE_VERSION 48), 18-12-2026 (#297, STATE_VERSION 42), 17-12-2026 (0.4.20: #280, STATE_VERSION 40; 0.4.21: main's #285 merged, STATE_VERSION 41),
 *                  16-12-2026 (#285's 39 on main; 0.4.19: #280, STATE_VERSION 39; 0.4.18: cdDriveOde and STATE_VERSION 38, #235, #254),
 *                  12-12-2026 (#195: STATE_VERSION 32; #182, #183: 33 and 34; #244, #245: 35; #246-#248: 36;
 *                  0.4.15: #233, discFileOf; 0.4.16: #164, frameHooks; 0.4.17: #212, 37)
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

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

// One machine per process: the state headless.cpp kept in file statics (htmlsaturn's index.html globals), moved here
// as it was, so the headless's runs stay byte for byte what they were. It powers on again in the same process (#130):
// build() takes apart the machine an earlier power-on left and builds it anew, so chevoz's window changes the disc
// and a libretro frontend reloads its content (#93) without a new process. Two machines at once remain out of reach.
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

	// --cart (#32): the backup carts by the name the issue gives them, the chip's Mbit as Yabause names its
	// types. Their sizes and IDs are cart.cpp's CART_SPECS (//? there: not in the manuals Sebas allows).
	// "none" (#38) leaves the slot empty whatever the disc's serial asks for. Until cheviman/saturn-fullset#167 every Janus disc
	// carried the product ID T-99901G, which CART_GAMES gives the 1 MB RAM cart; now its default is JANUS.
	// ram-1m and ram-4m (cheviman/saturn-fullset#388): the two RAM carts, by their bytes as Janus's dram_cart_size_get gives them, so a
	// program's cartridge heap can be run on any disc; their maps and IDs are cart.cpp's too. ram-4m costs what the SAROO's
	// costs on the console, the one measured (#189, system_bus.cpp's CART_RAM_4M_WAITS).
	// ram-4m-saroo (#228): ram-4m with the SAROO's WAIT, which is late for some reads with CS0's external wait off.
	// ar (#295): the Action Replay, its two AT29C010A flash chips, its Comms Link and its 4 MB of DRAM.
	struct CartOption { const char* name; int type; };
	const CartOption CART_OPTIONS[] = {
		{ "none", Cartridge::NONE },
		{ "backup-4m", Cartridge::BACKUP_512K },
		{ "backup-8m", Cartridge::BACKUP_1M },
		{ "backup-16m", Cartridge::BACKUP_2M },
		{ "backup-32m", Cartridge::BACKUP_4M },
		{ "ram-1m", Cartridge::RAM_1M },
		{ "ram-4m", Cartridge::RAM_4M },
		{ "ram-4m-saroo", Cartridge::RAM_4M_SAROO },
		{ "ar", Cartridge::ACTION_REPLAY },
		{ "netlink", Cartridge::NETLINK },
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
	// The disc the console's own drive holds from the program's first CDOFF on (#299, putDriveDisc): null, the drive
	// keeps `reader`. Freed by powerOff with the disc.
	extern std::unique_ptr<CdReader> driveDisc;
	extern std::unique_ptr<Cartridge> cart;
	extern int64_t framesEmulated;
	// What the loader puts in the machine, a line each, for the log's "loader" source (#92, debug/log_taps.h): the
	// BIOS, the disc and its cartridge, a disc put in the drive. Null while that is off.
	extern std::atomic<void (*)(const std::string& what)> loaderHook;
	extern RegionInfo REGIONS_ntsc;
	extern RegionInfo REGIONS_pal;
	extern bool m68kDied;
	extern int cartOverride;
	extern bool unformattedBackup;
	extern bool fullNamesDisc;
	// The SH-2s' segments end at every SCSP sample (#201, runFrame), true from the start; false ends them at the
	// scheduler's events only, the grain before #201: the control of tests/machine/scsp_sample_grain.cpp. Not machine
	// state: powerOff leaves it as the caller set it.
	extern bool scspSampleGrain;
	// The waits that count their looks (Sh2::runCounted, #372) taken in one go, true from the start; false runs them
	// whole: the control of tests/machine/dual_bus.cpp. The caller's setting, as scspSampleGrain.
	extern bool countedWaits;
	// How far the master runs ahead of a running slave with no access on the bus (#388, machine.cpp).
	extern int64_t slaveLeadMost;
	// The CD block's SH-1 firmware (#179, --cdblock-firmware): the 64 KB ROM image the board runs, empty for the
	// high-level CD block, the default. The caller's setting, as cartOverride: build() makes the board from it.
	extern std::vector<uint8_t> cdblockFirmware;
	// The high-level CD block's drive (#235, #254, --drive): false the console's own with its measured times, the
	// default; true an ODE in its place, the drive before 15-12-2026. The caller's setting: build() gives it to the bus.
	extern bool cdDriveOde;
	// --drive saroo (#333): a SAROO in the block's place, with cdDriveOde true. The caller's setting, as cdDriveOde.
	extern bool cdDriveSaroo;

	// The debugging core's view inside a frame (#164): the frame loop calls these at the points a debugger stops at,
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
	// A second view inside a frame, for a reader that stays while a debugger arms and disarms frameHooks (#263,
	// debug/heaps.h): only sh2Before is called, before each step() of either SH-2. It observes, as frameHooks.
	extern FrameHooks* frameObserver;

	const RegionInfo& currentRegion();
	// Wires the chips as a console, before applyBios. A machine built before in this process is powered off first
	// (powerOff), so every power-on starts from the state a fresh process starts from (#130).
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
	bool readBackupImage(const std::filesystem::path& path, uint8_t* dest, size_t size, bool& loaded, std::string& error);
	bool writeBackupImage(const std::filesystem::path& path, const uint8_t* data, size_t size);
	// What a loose file is to the loader, by its extension in any case: a cue, a CHD, an image (.iso, .bin or .img), or
	// none of them (#233). The debugging core's load (#165) takes its files by the same list.
	enum class DiscFile { NONE, CUE, CHD, IMAGE };
	DiscFile discFileOf(const std::filesystem::path& path);
	// Whether a path a disc's list names (a cue's FILE, an .m3u's line, #93) stays inside the list's folder: not rooted
	// (a drive, a UNC \\host\share, a leading / or \) and with no "..".
	bool insideFolder(const std::filesystem::path& name);
	// A folder, a disc folder or a loose .cue/.chd/.iso/.bin/.img, mounted on the bus with its cartridge. Throws DiscError,
	// also for a path that is neither (#233): a file of another kind, or nothing there.
	// With `within` (#357, a disc an MCP client named), every file the loader opens for it is inside that folder, asked
	// just before the open (headless/mcp_files.h); a DiscError names the one that isn't.
	std::unique_ptr<CdReader> loadDiscFromCue(const std::filesystem::path& path, const std::filesystem::path& within = {});
	// loadDiscFromCue's second half, for a disc readDisc read before the machine was built (#93: the libretro core
	// picks the BIOS by the disc's area): mounted, with its cartridge. Throws DiscError.
	void insertDisc(CdReader* disc);
	// The same disc read as loadDiscFromCue reads it, neither mounted nor given its cartridge. Throws DiscError as it.
	std::unique_ptr<CdReader> readDisc(const std::filesystem::path& path, const std::filesystem::path& within = {});
	// The disc the console's own drive is to hold from the program's first CDOFF on (#299): read as readDisc reads it,
	// kept in driveDisc and given to the bus (SystemBus::cdDriveNext). After build, as loadDiscFromCue. For a program
	// that booted from another disc and plays one in the drive, as a SAROO boots it from its SD card while the console's
	// drive holds an audio CD (cheviman/saturn-fullset#902). Throws DiscError as readDisc.
	void putDriveDisc(const std::filesystem::path& path);
	// What the gallery (#90) reads of a disc without mounting it: track 1's first PEEK_SECTORS sectors, enough for
	// the IP.BIN in sector 0 (CdReader::info()) and the ISO 9660 volume descriptor in sector 16 (rootDir), at the
	// largest sector a track has (raw, 2352 bytes).
	const size_t PEEK_SECTORS = 32;
	const size_t PEEK_SECTOR_MAX = 2352;
	struct DiscPeek
	{
		std::unique_ptr<CdReader> reader;   // the head of track 1, loaded as a loose image
		std::string trackFile;              // the file holding track 1: the cue's first FILE, or the image itself (utf8Of)
		std::vector<std::string> files;     // every FILE of a cue, resolved as the loader resolves them; empty for an image
		int filesOpened = 0;                // the cue and the track file: what a scan that peeks opens
	};
	// A .cue or a loose .iso/.bin/.img. Throws DiscError when a file is missing or can't be opened.
	DiscPeek peekDisc(const std::filesystem::path& path);
	// Puts a cartridge in the slot: cartOverride's, or the one `disc`'s serial asks for. loadDiscFromCue calls it; the
	// window calls it again once the game's own settings are known, before the first frame (#91).
	void chooseCartridge(CdReader* disc);
	// The save state (#91): the whole machine between two frames, every chip's members walked by its serialize()
	// (machine/state_io.h) after this file's own. Taken and loaded only between runFrame() calls.
	//  - saveState: the bytes, with a header naming this build's state version, the disc's product number and the
	//    BIOS's hash, so a load into another disc or BIOS is refused instead of running garbage.
	//  - loadState: throws StateError with the reason and leaves the machine as it was (it takes a state of its own
	//    first and puts it back).
	// The disc and the BIOS are not in the state: they are files the load needs mounted as they were.
	// 2: the padded structs walk their members (StateIo's wholeBytes). 3: the SCU DMA's transfers still to end and the
	// cycle its engine is free from (#126), with the scheduler's fifth event. 4: the FTCSR flags each SH-2 has read
	// (cheviman/saturn-fullset#327). 5: the FRT's TEMP (#120). 6: the SCI's, the WDT's and the DMAC's status flags each SH-2 has read
	// (#140). 7: each queued interrupt's source, the on-chip ones held as levels (#94). 8: the VDP1's drawing state
	// without the colour mode's visibility mask (#105). 9: an inverted line's end codes found before it is drawn (#106).
	// 10: the SMPC's INTBACK peripheral phase, its V-BLANK-OUT wait and SF kept busy between batches (#104). 11: the
	// frame's displayed lines in the scheduler, VCNT's origin (#139). 12: each SCU DMA transfer's cursor, its data
	// moving as the time passes (#145). 13: the SCSP timers without their reload, a TIMx write sets the count (#112).
	// 14: the line timer 1's count ends in against timer 0, and the scheduler's sixth event (#110). 15: each SH-2's
	// hold on interrupts after LDC, STC, LDS and STS (#149). 16: the SMPC's CD block held in reset (#103) and the
	// command whose effect waits for its time's end (#101, #102). 17: the VDP1's drawing on the system clock, its next
	// table's cycle, its draw end and COPR's timeline, and the scheduler's seventh event (#146). 18: each SH-2's write
	// buffer (#125). 19: each SH-2's CCR write landing with the fetches after it (#154). 20: an inverted line's end
	// codes met as it is drawn again, as the console does (#106). 21: the time from V-BLANK-OUT to an INTBACK's first
	// batch of peripheral data (#155). 22: the VDP1's bank displayed in a 1-cycle field, erased when handed back
	// (#153). 23: the CD block coming up after CDON (#103). 24: the INTBACK's IREG1 (#104). 25: the VDP1's
	// Gouraud walk, its two ends' entries and its dots in place of its steps (#108). 26: the VDP2's images carry
	// their ratio, and the sprite layer is one of them (#117). 27: whether the CD block is the SH-1 board, and the
	// board's state with it (#179).
	// 28: a TIMx write's reload, which the timer's next count takes, as the console does (#112).
	// 29: the VDP1's drawing keeps the fraction of a cycle its tables left, the console's time a table and a
	// line (#157).
	// 30: an SCU DMA transfer held on an indirect entry the engine can't make (#109).
	// 31: which instruction raised the waiting CPU address error, and whether it was a delay slot (cheviman/saturn-fullset#364).
	// 32: the sound side's clock within its sample and the SCSP DMA's share of it, in place of the machine's count of
	// samples apart from the 68000's (#195).
	// 33: the CD block board's bus hold, which its DMA's units take (#182).
	// 34: the CD block board's refresh timer (#183).
	// 35: the CD block board's CPU leaves SLEEP past it and holds MACH's 10 bits (#244, #245): a 34 state can hold
	// the SLEEP's second pass and a MACH the SH-1 cannot.
	// 36: the CD block board's MPEG card requests on the clock, the disc's sessions and the TOC being read, and the
	// sector whose words go out at the drive's pace (#247, #248, #246).
	// 37: the frame buffer change's event and what it took at V-Blank-OUT (#212).
	// 38: the drive's first Play lock and the auth's wait (#235, #254).
	// 39: the SCU's sources held since the SH-2 took them, in place of the masked ones' latch, which is IST now (#280).
	// 40: the SCU's sources passed at their rise and not taken yet, whose IST bit the taking clears (#280).
	// 41: 40 with the late PEND's wait (#285, 39 on main before the merge).
	// 42: V-Blank-OUT's interrupt is an event of its own (#297).
	// 43: the manual erase taken at V-Blank-OUT and the field it erases the display bank in (#161).
	// 44: SETTIME's day of the week kept as it was sent (#269).
	// 45: an SMPC command's end an event at its own cycle, SmpcPending's at (#171).
	// 46: the Action Replay's two flash chips and its Comms Link registers (#295).
	// 47: the CD block board's DREQ1 unit to come and the word on its way to the FIFO (#308; 46 on its branch).
	// 48: the DMA ends kept while their level's next transfer runs (#314).
	// 49: the CD block's seek report (#284).
	// 50: $408's slot shown while a change of MSLC takes effect (#332).
	// 51: an optimized INTBACK's time over, kept for the next one (#287).
	// 52: the SCU DSP's clock and its DMA's end, and its event, EV_SCU_DSP (#224).
	// 53: the VDP2's registers by display line (#339).
	// 54: which disc is in the drive, the program's or --drive-disc's, and the second disc's name in the header (#312); the
	// CD block board's cycles run ahead for a host access (#313); the time to the drive's next report (#331).
	// 55: the CD block board's last Play command's range, for the debugger (#320).
	// 56: the sectors a disc check's partition held before it (#208).
	// 57: RAMCTL's CRKTE in each line's rotation parameters (#344).
	// 58: the master's bus cycles the slave has not reached yet, in place of the average shares (#307).
	// 59: the CD drive's tray opening, its first report and the request it keeps for after the disc is read,
	// and the pause's standby time (#208).
	// 60: each SH-2's CCR writes that wait to land, in place of one (#347).
	// 61: the SCI receiver's character (#348).
	// 62: a 3-line handshake peripheral's place in a direct-mode reading (#351).
	// 63: the VDP1's EWDR, EWLR and EWRR as of its last change.
	// 64: the NetLink modem, its event EV_NETLINK and its SCU source (#355).
	// 65: the CD block's flags still to come, its copy under way and the command's age (#180).
	// 66: the CD block's pending flags, each with its time, and its last 61 to 64 under way (#180).
	// 67: the VDP2 memory writes made under the display, by line (#359).
	// 68: the shared bus's record says which cycle is the master's next, and when the slave last let go (#378).
	// 69: the last frame's VDP2 registers and rotation tables by line, for double density's other field (#360).
	// 70: the NetLink's incoming call, its ringing and the look for a caller (#364).
	const uint32_t STATE_VERSION = 70;
	std::vector<uint8_t> saveState();
	void loadState(const std::vector<uint8_t>& bytes);
	// The product number a state was saved with, without loading it ("" when the bytes aren't a state).
	std::string stateProduct(const std::vector<uint8_t>& bytes);
	// FNV-1a 32, as --frame-hashes takes it.
	uint32_t fnv1a(const uint8_t* data, size_t size);
	// The boot ROM's FNV-1a 32: what a state's header and a recording (#261) name the BIOS by.
	uint32_t biosHash();

	// The console's region (#91): the SMPC's area code, which the BIOS compares with the disc's before it boots it.
	//  "bios": as the BIOS's header gives it (SystemBus::_detectAreaBios, what every run did before #91);
	//  "disc": the disc's first area symbol among J, U and E (IP.BIN's area field as cd.cpp's mapRegions reads it);
	//  "japan", "north-america", "europe": forced. Call after the disc is mounted, before the first frame.
	// Returns the region now in force, by name.
	std::string applyRegion(const std::string& mode);

	// Composes the frame into vdp2->fb (RGBA, vdp2->width x vdp2->height). False with the reason when the VDP1's
	// compose throws; displayOff says whether TVMD's DISP was 0 (the frame is then the blanking's colour, #86).
	bool composeFrame(bool& displayOff, std::string& error);
	// The same composition of the machine as it is now, on the composing thread (#162): returns once the thread has
	// copied what it reads, having waited for the frame before, and `done` gets the frame there. The core goes on
	// meanwhile; vdp2->fb is not the frame until finishFrames(). saveState() calls that itself.
	bool composeFrameApart(vdp2_worker::FrameDone done, std::string& error);
	// Who is asked first to draw the frames composed apart (#383, vdp2_worker::FrameComposer::setDrawer); null, nobody.
	// It stays over powerOff().
	void setFrameDrawer(vdp2_worker::FrameDrawer* drawer);
	// Waits for the frames composed apart and leaves the VDPs' buffers as composing them in line would have.
	bool finishFrames(std::string& error);
	// Waits for the frame in hand without giving anything back: before what its `done` writes into goes away.
	void abandonFrames();
}
}
