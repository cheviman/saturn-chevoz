/**
 *    Name:         debugger.h
 *    Description:  The debugging core (#7): the calls of the debugging contract (docs/debug-contract.md, #2) that
 *                  every face makes, the MCP first and then Saturn Explorer's tap (#34) and the window's development
 *                  layer (#92): load, run, pause, resume, step a frame, read and write memory, the SH-2s' registers
 *                  and the screenshot; then (#164) a step of one instruction of either SH-2, the 68000 or the SCU DSP
 *                  and of one line, breakpoints and watchpoints, every processor's registers read and written, input
 *                  and save states.
 *                  #6: frame hashes and the step back, a frame or an instruction, from states kept every few frames.
 *                  #291: what load put in the machine, for an ELF's symbols to be checked against.
 *                  #265: back to the last write of an address.
 *                  #262: whether a stop holds the frame, for the video viewers (debug/video.h).
 *                  #319: the SCSP's slots as the chip runs them.
 *                  #328: the notices of the SCSP's DSP writing its ring over what the program put in sound RAM.
 *    Version:      0.5.0
 *    Created:      04-12-2026
 *    Modified:     26-12-2026 (0.5.0: #319, soundSlots), 22-12-2026 (0.4.0: #328, dspRingNotices), 21-12-2026 (0.3.4: #262, frameIsHeld; 0.3.1: #291, the BIOS and the program loaded; 0.3.2: #265, runBackToWrite; 0.3.3: #303, a disc's
 *                  1st-read program), 12-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "machine/machine.h"
#include "debug/program.h"
#include "debug/sci_log.h"
#include "debug/sh2_disasm.h"
#include "scsp/ring_watch.h"

#include <array>
#include <memory>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <future>
#include <map>
#include <stdexcept>
#include <filesystem>
#include <string>
#include <vector>

// Two parts. The free calls observe (and write) the machine as it stands between two frames, whoever runs its loop:
// the window's core thread can make them as well as a Session. Session is for a face with no loop of its own: it
// loads and powers on the machine and runs its frames.
//
// Observing never changes the machine (the contract, section 1). Memory is read from the chips' stores, not through
// the bus: a read the SH-2 makes can move a chip (the CD block's data port, a flag a read arms) and charge waits.
// A register is read as a program would read it at this point (#166): computed bits (VDP2's TVSTAT among them) are
// made, and what that read consumes or clears is put back after (SystemBus::peekByte). The SH-2s' cache arrays and
// on-chip modules are each CPU's own (the `cpu` argument; Sh2::peekByte), and the CD block's registers are served
// with the same rule. What has no read without effect is refused with the reason, never made up: the CD block board's
// (#179) data port and CR4.
// Work RAM is read as the memory holds it: a line an SH-2's cache still has from before a DMA is not shown.
namespace saturn
{
class WriteRecord;

namespace debug
{
	class EventWatch;       // debug/event_watch.h (#8)
	// What a call can't do, with the reason a face shows as it is.
	struct DebugError : std::runtime_error
	{
		explicit DebugError(const std::string& what) : std::runtime_error(what) {}
	};

	enum class Cpu { Master, Slave };

	// A range the calls serve: of the 27-bit bus, or of an SH-2's own areas (`perCpu`, a 32-bit address).
	// `writable`: the contract marks it W (section 6).
	struct Region
	{
		const char* name;
		uint32_t start;     // on the bus; the cached and cache-through addresses of the SH-2 mean the same bytes
		uint32_t size;      // bytes of the range; a smaller store repeats through it
		uint32_t store;     // bytes of the store behind it
		bool writable;
		bool registers;     // registers, read as a program reads them (see above)
		bool perCpu = false;   // each SH-2's own: its cache arrays and on-chip modules
	};
	// The regions of the machine in force (a cartridge's memory is there when it has some).
	std::vector<Region> memoryMap();

	// `length` bytes from `address`, an SH-2's address (cached or cache-through), the bus's, or one of `cpu`'s own
	// areas. All of them must be in served regions. Throws DebugError. Changes nothing.
	std::vector<uint8_t> readMemory(uint32_t address, size_t length, Cpu cpu = Cpu::Master);

	// Writes the bytes into memory marked W, as a byte write of the bus stores them (color RAM's mirror and the
	// backup memory's dirty flag included). An SH-2 whose cache holds the line keeps the old one, as after a DMA.
	// A write breaks determinism against a run recorded without it: writesMade() says how many were made.
	// Throws DebugError, with nothing written, when any byte falls outside a writable region.
	void writeMemory(uint32_t address, const std::vector<uint8_t>& bytes);
	// The writes writeMemory made since the last power-on of a Session.
	uint64_t writesMade();

	struct Registers
	{
		uint32_t r[16];
		uint32_t pc, pr, gbr, vbr, sr, mach, macl;
		int64_t cycles;     // the CPU's own cycle count, as --trace's mc= and sc=
		bool running;       // the slave: SMPC has it on; the master: always
		bool halted;
		bool sleeping;
	};
	Registers readRegisters(Cpu cpu);

	// One of the SCSP's 32 slots as the chip runs it (#319): what its registers say of it and what no register holds,
	// the envelope's segment and level and where the phase is. Position, segment and level are what $408 gives for the
	// slot MSLC names (system_bus.cpp's _scspRefreshCa: CA is position / 4096, the segment, level / 32).
	struct SoundSlot
	{
		bool keyOn = false;         // KYONB ($00 b11)
		bool sounding = false;      // the sound generator runs it: false once its envelope is off (released to 3FFH, or
		                            // a one-pass sample past LEA)
		int phase = 3;              // the envelope's segment, $408's SGC: 0 attack, 1 decay 1, 2 decay 2, 3 release
		uint16_t level = 0x3FF;     // the envelope's attenuation, 0 (the loudest) to 3FFH; 3FFH once it is off
		uint32_t position = 0;      // the sample it plays, counted from SA; 0 once its release ended ($408's CA)
		bool pcm8 = false;          // PCM8B
		int loop = 0;               // LPCTL: 0 none, 1 forward, 2 reverse, 3 alternating
		int octave = 0;             // OCT, -8 to 7
		uint32_t fns = 0;           // FNS
		uint32_t start = 0;         // SA, a byte address in sound RAM
		uint32_t loopStart = 0;     // LSA, in samples from SA
		uint32_t loopEnd = 0;       // LEA, the same
		int totalLevel = 0;         // TL as written
		int directLevel = 0, directPan = 0;     // DISDL, DIPAN
		int effectLevel = 0, effectPan = 0;     // EFSDL, EFPAN
		int attackRate = 0, decay1Rate = 0, decay2Rate = 0, releaseRate = 0, decayLevel = 0;   // AR, D1R, D2R, RR, DL
	};
	constexpr size_t SOUND_SLOTS = 32;
	// Read from the engine's own state and the registers' store: changes nothing. Throws DebugError with no machine.
	std::array<SoundSlot, SOUND_SLOTS> soundSlots();

	// The CD block's drive (#320), of whichever model runs: the high-level one or the board (#179).
	struct CdDrive
	{
		bool present = false;       // false: no disc in a block that runs (none mounted, held by CDOFF, not up yet)
		bool board = false;         // the board's, else the high-level block's
		int status = -1;            // the status code a report carries (CR1's bits 11-8: 0 BUSY, 1 PAUSE, 2 STANDBY, 3 PLAY,
		                            // 4 SEEK, 5 SCAN, ...), -1 when the response registers hold a rejection
		uint32_t fad = 0xFFFFFF;    // the FAD the pickup is at, FFFFFFH when it has none
		bool audio = false;         // that FAD is in an audio track
		// The last Play command's range as its words give it: a FAD with bit 23 set (the end the FAD past the last),
		// a track and index without it, 800000H before any.
		uint32_t playStart = 0x800000, playEnd = 0x800000;
	};
	// Changes nothing: the board's response registers and drive are read without marking them. Throws DebugError with
	// no machine.
	CdDrive cdDrive();

	// The ring of PCs each SH-2 keeps in a Session (Sh2::histPc, 16 of them), oldest first: how it got where it is.
	// Zeros until that many instructions ran.
	constexpr size_t PC_HISTORY = 16;
	std::array<uint32_t, PC_HISTORY> pcHistory(Cpu cpu);

	// `count` instructions from `from` as `cpu` reads them (#92, sh2_disasm.h): the list ends where nothing can be read
	// without changing the machine. With `symbols`, the functions' names.
	class Symbols;
	std::vector<Sh2Line> disassemble(Cpu cpu, uint32_t from, size_t count, const Symbols* symbols);
	// The trace: the instructions at the CPU's last PCs (pcHistory), oldest first, those that ran.
	std::vector<Sh2Line> trace(Cpu cpu, const Symbols* symbols);

	struct Screenshot
	{
		int width = 0, height = 0;
		bool displayOff = false;        // TVMD's DISP 0: the frame is the blanking's colour (#86)
		std::vector<uint8_t> png;       // the bytes --png writes for this frame
	};
	// The frame composed from the chips as they stand, as the headless's --png composes it. Composing writes into the
	// chips' output buffers, so the machine is saved and put back around it (saveState, loadState). Throws DebugError.
	Screenshot screenshot();

	// Whether a session's stop holds a frame where it stands (#164): the calls that compose a frame or redraw the VDP1's
	// list refuse it (screenshot, frameHash, debug/video.h).
	bool frameIsHeld();

	// What a frame hash names (#6): the frame composed now, as --frame-hashes composes it, and the whole machine.
	struct FrameHash
	{
		int64_t frame = 0;          // frames run since the power-on
		uint32_t picture = 0;       // FNV-1a 32 of the composed RGBA: the number --frame-hashes writes for this frame
		int width = 0, height = 0;
		uint32_t state = 0;         // FNV-1a 32 of saveState's bytes: every member the machine keeps
	};
	// Between two frames only (as screenshot). Changes nothing: the machine is saved and put back around composing.
	// Throws DebugError.
	FrameHash frameHash();

	struct LoadOptions
	{
		std::string bios;       // the BIOS file
		// What to run: a game folder, a disc folder, .cue, .chd or a loose image; or a program just built, an ELF or a
		// bare binary with `address` (#165), put on a disc of its own (debug/program.h). "" leaves the tray empty.
		std::string disc;
		std::string ip;         // a program's IP.BIN, when none is beside it
		bool hasAddress = false;    // `disc` is a bare binary
		uint32_t address = 0;       // where it is loaded and starts
		std::string cdblockFirmware;    // a CD block firmware image: the block runs on its SH-1 board (#179); "" high level
		std::string cart;       // --cart's names (machine::CART_OPTIONS); "" is the one the disc asks for
		bool dspRingNotices = false;    // watch the SCSP's DSP write its ring over the program's sound RAM (#328)
		bool recordWrites = false;      // keep who wrote each byte of the video and sound memories, for vramMap (#321)
		// The folder an MCP client's files are in (#357): every file opened because of `disc` is inside it, asked just
		// before the open. Empty, the user's own load: anywhere.
		std::filesystem::path within;
	};

	struct DiscInfo
	{
		std::string title, product;     // IP.BIN's; "" without a disc
		std::string cartridge;          // the cartridge in the slot; "" when empty
	};

	// The processors a debugger steps and stops (#164): the two SH-2s, the sound 68000 and the SCU DSP. A gdb stub
	// (cheviman/saturn-fullset#688) serves the two SH-2s as two threads of one program.
	enum class Processor { Master, Slave, M68k, ScuDsp };
	constexpr int PROCESSORS = 4;
	const char* processorName(Processor p);              // "master", "slave", "m68k", "scu-dsp"
	bool processorFromName(const std::string& name, Processor& p);

	// Every processor's registers in one fixed order, the one a register write and a gdb stub's 'g' and 'P' packets
	// number them by. Each value is the register's bits (a 48-bit DSP register is in the low 48), unsigned.
	//  - an SH-2: gdb's numbering for the SH (its sh-tdep.h): R0-R15 (0-15), PC 16, PR 17, GBR 18, VBR 19, MACH 20,
	//    MACL 21, SR 22: 23 registers of 32 bits.
	//  - the 68000: gdb's for the m68k: D0-D7 (0-7), A0-A7 (8-15, A7 the stack pointer of the mode SR's S picks),
	//    SR 16, PC 17: 18 registers, SR of 16 bits.
	//  - the SCU DSP (no gdb target has one): PC, TOP, LOP, CT0-CT3 as wide as the engine holds them (scu.cpp's masks:
	//    8, 8, 16 and 6 bits), RX, RY, RA0, WA0 (32 bits), then AC and P (48 bits): 13 registers.
	struct RegisterInfo
	{
		const char* name;
		int bits;
	};
	const std::vector<RegisterInfo>& registerLayout(Processor p);
	// The values in registerLayout's order. Changes nothing. Throws DebugError when the processor isn't there (the
	// 68000 before the first SNDON, or the machine not built).
	std::vector<uint64_t> readRegisterFile(Processor p);
	// Writes one register, by its index in registerLayout. A write breaks determinism against a run recorded without
	// it, as writeMemory does: writesMade() counts it. Throws DebugError, with nothing written, for an index past the
	// layout, a value wider than the register, or a value the processor can't hold (SR's bits an SH-2 has no place
	// for are refused, not dropped; an odd 68000 PC, which the CPU would take as an address error).
	void writeRegister(Processor p, size_t index, uint64_t value);

	// A breakpoint stops a processor before it runs the instruction at `address` (gdb's Z0 and Z1). An SH-2's
	// address is compared as the CPU puts it on its bus: the cached and the cache-through address of a byte (areas 000
	// and 001) are one, as in readMemory. The 68000's is its 24-bit address in sound RAM's map, the DSP's its program
	// RAM index (0-255).
	//? An SH-2 runs a delayed branch and its slot as one step, as the console accepts nothing between them (SH7604
	//? hardware manual 4.6.1): a breakpoint on a slot's instruction doesn't stop. A loop the CPU proved idle (Sh2::idle)
	//? is charged without being run (stepsBlock's dry jump): a breakpoint in it stops at the passes it runs, the two
	//? that prove it and the ones after a chunk's start, not at every pass the console would make.
	struct Breakpoint
	{
		int id = 0;
		Processor processor = Processor::Master;
		uint32_t address = 0;
		uint64_t hits = 0;      // the times it was reached
		uint64_t nth = 1;       // it stops at the nth of them and at every one after (#92)
	};
	// A watchpoint stops an SH-2 once it made a data access that overlaps [address, address + length) (gdb's Z2 write,
	// Z3 read, Z4 access): after the instruction that made it, with its PC past that instruction, as a gdb stub reports
	// one. `processors`: which SH-2s it watches, a bit per Processor (1 << Master, 1 << Slave), both by default, so
	// one Z packet covers both threads. Addresses as a breakpoint's. A fetch is not a data access.
	//? The 68000's accesses and the DMAs' (SCU, SH-2 DMAC, the CD block's) are not watched yet.
	enum class Access { Read = 1, Write = 2, Any = 3 };
	// A write watchpoint's condition (#92): it stops only for a write whose value, as the access wrote it at its own
	// size, is `value` under `mask` (or isn't, with `differs`).
	struct WatchCondition
	{
		bool set = false;
		uint32_t value = 0;
		uint32_t mask = 0xFFFFFFFF;
		bool differs = false;
		bool met(uint32_t written) const { return !set || ((written & mask) == (value & mask)) != differs; }
	};
	struct Watchpoint
	{
		int id = 0;
		uint32_t address = 0;
		uint32_t length = 1;
		Access access = Access::Write;
		unsigned processors = (1u << static_cast<int>(Processor::Master)) | (1u << static_cast<int>(Processor::Slave));
		uint64_t hits = 0;      // the accesses that met it
		uint64_t nth = 1;       // as a breakpoint's
		WatchCondition condition;
	};

	// Why a run came back. A stop inside a frame leaves the frame there: the calls read the machine at that point, and
	// the next run goes on from it.
	enum class StopKind
	{
		Frames,         // the frames asked for ran; between two frames
		Step,           // the processor ran its instruction (or an SH-2 entered an exception)
		Line,           // a line began (H-Blank-IN)
		Breakpoint,
		Watchpoint,
		Limit,          // a step's frames ran out before the processor ran an instruction (asleep, held, halted)
		Fault,          // a chip threw: fault() says what
		Alert           // an alert set to stop (#92, debug/event_watch.h); between two frames
	};
	const char* stopKindName(StopKind k);   // "frames", "step", "line", "breakpoint", "watchpoint", "limit", "fault", "alert"
	struct Stop
	{
		StopKind kind = StopKind::Frames;
		bool inFrame = false;           // stopped inside a frame, not between two
		Processor processor = Processor::Master;   // whose step, breakpoint or watchpoint
		int id = 0;                     // the breakpoint's or the watchpoint's
		uint32_t pc = 0;                // the processor's PC at the stop
		uint32_t address = 0;           // a watchpoint's: the access's address, as the CPU gave it
		uint32_t size = 0;              //   its bytes
		bool write = false;             //   a write; then `value` is what it wrote
		uint32_t value = 0;
		int32_t line = -1;              // a Line stop's line
	};

	// A controller's state handed to the SMPC: what its peripheral data reports when the program reads the port.
	// Controller is the bus's (system_bus.h): the kind and its fields, the buttons as the cable sends them (0 =
	// pressed).
	struct InputChange
	{
		int64_t frame = 0;      // set before this frame begins
		int port = 0;           // 0 or 1: the SMPC's ports 1 and 2
		Controller controller;
	};

	// The face whose loop runs the machine when a Session is attached to it (#92, the window's CoreThread): the
	// Session's runs make its frames through these, so a panel's and the MCP's steps are the face's own frames. All are
	// called on the thread that calls the Session.
	struct Host
	{
		virtual ~Host() = default;
		virtual bool beforeFrame() = 0;     // the frame's input; false: don't run it, the run ends there
		virtual void afterFrame() = 0;      // a frame ended: its sound, picture and files
		virtual void stateLoaded() = 0;     // loadState put another state in the machine
		virtual bool hostPaused() const = 0;
		virtual void setHostPaused(bool on) = 0;    // the face's pause is the only one
	};

	// The machine run by calls. One per process, as the machine (machine.h). Its frames run on a thread of its own,
	// so a stop inside a frame (a step, a breakpoint) can hold the frame where it stands and hand the machine to the
	// calls: the frame goes on from there when a run is asked for again. Only one of the two threads touches the
	// machine at a time; the calls are made from the session's thread, as before.
	class Session
	{
	public:
		Session();
		~Session();
		Session(const Session&) = delete;
		Session& operator=(const Session&) = delete;

		// Powers on (again, #130) with this BIOS and disc or program, as chevoz_headless does, paused before the first
		// frame. A program's disc is made in memory: the BIOS reads and starts it as any disc. A frame held by a stop
		// is run to its end first, with nothing stopping it. Breakpoints, watchpoints and inputs stay.
		// Throws DebugError; the session is then not loaded.
		DiscInfo load(const LoadOptions& options);
		// Hosted (#92): takes the machine as `host` built and runs it, powering nothing on; `bios` is the BIOS's bytes.
		// load, setHistory and the steps back are then refused: the host's input isn't the Session's to replay. An input
		// set now stays over the host's own until the Session goes.
		void attach(Host& host, const DiscInfo& disc, const std::vector<uint8_t>& bios);
		bool loaded() const { return loaded_; }
		bool paused() const { return host_ ? host_->hostPaused() : paused_; }
		// What the last load put in the machine (#291), what an ELF's symbols are checked against (debug/symbols.h):
		// the BIOS's bytes, and the program with its file when `disc` was one (nullptr and "" when it wasn't). A disc's
		// own program (#303) is its 1st-read file at the IP.BIN's 1st read address, with no file: an ELF is named to it.
		const std::vector<uint8_t>& loadedBios() const { return loadedBios_; }
		const Program* loadedProgram() const { return loadedProgramFile_.empty() && !hasFirstRead_ ? nullptr : &loadedProgram_; }
		const std::string& loadedProgramFile() const { return loadedProgramFile_; }
		// Frames run since the power-on: inside a frame, the one running.
		int64_t frame() const;
		// A stop holds a frame where it stands.
		bool inFrame() const { return last_.inFrame; }
		// The last run's stop.
		const Stop& lastStop() const { return last_; }
		void pause();
		void resume();
		// Runs until `frames` frames have ended (a frame held by a stop counts as one) or something stops it, and leaves
		// the session paused. run(0) runs nothing. Step a frame is run(1). Throws DebugError.
		Stop run(int64_t frames);
		// One instruction of `p`: runs until it has run one (the other processors run meanwhile as in any frame, and
		// may stop it first at a breakpoint or a watchpoint). `limit`: the frames that may end before it does; then the
		// stop is Limit. Throws DebugError.
		Stop step(Processor p, int64_t limit = 60);
		// Runs until the next line begins (H-Blank-IN). Throws DebugError.
		Stop stepLine();
		// For the face's loop between its own messages: runs one frame when loaded and not paused. True when it ran.
		// Throws DebugError.
		bool advance();
		// Why the machine can't run on, "" while it can: a chip threw in a frame. Only a load clears it.
		const std::string& fault() const { return fault_; }
		const DiscInfo& disc() const { return disc_; }
		// The notices since the power-on of a load with dspRingNotices (#328, scsp/ring_watch.h); null without it. They
		// stay over a state loaded and a step back, each with its frame, and none is given twice. Who wrote a byte before
		// the state that was loaded isn't known, so what the DSP writes over it isn't told.
		const std::vector<RingWatch::Notice>* dspRingNotices() const { return ringWatch_ ? &ringWatch_->notices() : nullptr; }

		// Breakpoints and watchpoints: each gets an id, never reused in the session's life. Cost nothing the machine
		// sees: a run with them that never hit is the run without them, byte for byte.
		int addBreakpoint(Processor p, uint32_t address, uint64_t nth = 1);
		// A condition goes with access Write alone. Throws DebugError.
		int addWatchpoint(uint32_t address, uint32_t length, Access access, unsigned processors, const WatchCondition& condition = {}, uint64_t nth = 1);
		// False when there was none with that id.
		bool removeBreakpoint(int id);
		bool removeWatchpoint(int id);
		const std::vector<Breakpoint>& breakpoints() const { return breakpoints_; }
		const std::vector<Watchpoint>& watchpoints() const { return watchpoints_; }

		// Input: a controller set now (the SMPC reports it from its next read), or before a frame begins. Changes of one
		// frame and port apply in the order they were given. Throws DebugError for a port other than 0 and 1.
		void setInput(int port, const Controller& controller);
		void scheduleInput(const InputChange& change);
		const std::vector<InputChange>& scheduledInputs() const { return inputs_; }

		// The save state of machine/machine.h (#91), the same bytes the window's slots write (app/state_slots.cpp).
		// Taken between two frames only: inside one, saveState throws DebugError (run(1) ends the frame).
		// loadState ends a held frame first, unstopped, and the state's frame is the session's; it throws DebugError
		// with the reason (machine::loadState's StateError) and the machine as it was.
		std::vector<uint8_t> saveState();
		void loadState(const std::vector<uint8_t>& bytes);

		// Time travel (#6), the LLE way: the machine is never run backwards nor patched. The session keeps a save
		// state every `interval` frames, at a frame's start, and a step back loads the nearest one at or before the
		// point and runs forward from it to the point: the machine is deterministic (the frames, the scheduled inputs),
		// so the run from the state is the run that was made. Each processor's instructions are counted from its
		// frame's start in every run that can stop, which is how a point inside a frame is found again.
		// What breaks the history: a write (writeMemory, writeRegister), an input set now (setInput), a state loaded,
		// a power-on. It starts again at the next frame's start; a step back to before it throws DebugError.
		// `keep`: the most states held, the oldest dropped first: a step back reaches interval * keep frames at most.
		// The states are held deflated (docs/decisions.md has their sizes).
		// interval 0 turns it off (the default) and frees the states.
		struct History
		{
			int64_t interval = 0;
			size_t keep = 0;
			size_t states = 0;          // states held
			uint64_t bytes = 0;         // their bytes, as held (deflated)
			uint64_t stateBytes = 0;    // the latest one's bytes, as saveState gives them
			int64_t first = -1;         // the earliest frame a step back reaches; -1 with none
			int64_t last = -1;          // the latest state's frame
		};
		void setHistory(int64_t interval, size_t keep);
		History history() const;
		// Undoes `p`'s last instruction: the machine stands where a step of `p` that ran that instruction started from
		// (registers and memory equal), held inside that frame (a Step stop of `p`), or at the frame's start when that
		// was its first instruction of the frame. Breakpoints and watchpoints don't stop the run to it. Throws DebugError
		// when the history doesn't reach it, or `p` ran no instruction in the last `limit` frames.
		Stop stepBack(Processor p, int64_t limit = 60);
		// The frame's start: of the frame held by a stop, or of the frame before when between two.
		Stop stepBackFrame();
		// #265: back to the last write of [address, address + length) before this point, on whichever SH-2 made it: the
		// machine stands right after the instruction that made it, where a watchpoint on the range stops a forward run.
		// Strictly before: from a stop right after a write of the range, the one before it, so calls in a row walk back
		// through the writes. The frames are run again from the history's states with the SH-2s' accesses watched; the
		// last write overlapping the range is the answer. The stop is a Watchpoint one with id 0 (no watchpoint was set):
		// the write's address as the CPU gave it, its size and the value written. Throws DebugError, with the machine
		// where it was, when the history doesn't reach a write (none since its oldest state), or this point inside a frame
		// can't be found again (its instructions weren't counted from the frame's start).
		//? Only the SH-2s' writes are seen, as a watchpoint sees them: the 68000's and the DMAs' (SCU, SH-2 DMAC, the CD
		//? block's) are not watched yet.
		Stop runBackToWrite(uint32_t address, uint32_t length = 1);

		// #8: the session feeds `watch` the frames it runs (not a step back's replays), its breakpoints' stops and its
		// power-ons. It observes; null takes it off. The caller keeps it alive while set.
		void setEventWatch(EventWatch* watch) { eventWatch_ = watch; }
		EventWatch* eventWatch() const { return eventWatch_; }

		// The thread the frames run on (debugger.cpp), the chips' hooks with it.
		struct Core;

	private:
		void requireLoaded() const;
		void requireOwnMachine(const char* what) const;
		Host* host_ = nullptr;
		std::map<int, Controller> heldInputs_;      // hosted: the inputs set now, by port
		bool keepArmed_ = false;                    // hosted: a step's run goes on into another frame
		Stop goOnce(int64_t frames, int stepWhat, bool line, bool unstopped, int seekWhat, uint64_t seekCount,
			uint64_t seekEvent);
		// seekWhat >= 0: a run to the point where that processor's count in the frame reaches seekCount (an SH-2:
		// right after its instruction of that number; the 68000 or the DSP: at its hook before the instruction of that
		// number), with nothing else stopping it. seekEvent > 0 (#265): a run to the hook at which the frame's count of
		// hooks met (every processor's, Core::events) reaches it, with nothing else stopping it.
		Stop go(int64_t frames, int stepWhat, bool line, bool unstopped, int seekWhat = -1, uint64_t seekCount = 0,
			uint64_t seekEvent = 0);
		void finishFrame();
		// The history (#6).
		struct Snapshot
		{
			int64_t frame = 0;
			// saveState's bytes, deflated on a thread of its own: a state is mostly zeros and repeats, and deflating
			// one takes longer than saving it, which the frames would wait for (docs/decisions.md).
			std::shared_future<std::vector<uint8_t>> packed;
			size_t size = 0;                // saveState's bytes
		};
		void clearHistory();
		void checkHistory();
		void takeSnapshot();      // on the core thread, at a frame's start
		// The machine at the start of `frame`, or at `processor`'s count `count` inside it (go's seek), from the latest
		// state at or before it.
		// event > 0 (#265): at the frame's hook of that number instead (go's seekEvent).
		Stop seek(int64_t frame, int processor, uint64_t count, uint64_t event = 0);
		// `p`'s count at the end of `frame`, by a run of that frame from the history.
		uint64_t countOfFrame(int64_t frame, Processor p);

		bool loaded_ = false;
		bool paused_ = true;
		std::string fault_;
		DiscInfo disc_;
		Stop last_;
		std::vector<Breakpoint> breakpoints_;
		std::vector<Watchpoint> watchpoints_;
		std::vector<InputChange> inputs_;
		int nextId_ = 1;
		int64_t historyInterval_ = 0;
		size_t historyKeep_ = 0;
		std::deque<Snapshot> snapshots_;
		uint64_t historyWrites_ = 0;    // writesMade() as the history began
		uint64_t inputsSet_ = 0;        // setInput's calls since the power-on
		uint64_t historyInputs_ = 0;    // and as the history began
		bool replaying_ = false;        // a step back's run: no state is taken
		std::unique_ptr<RingWatch> ringWatch_;      // the bus's, while this machine is loaded (#328)
		std::unique_ptr<WriteRecord> writeRecord_;  // the same, for the maps' writers (#321)
		std::unique_ptr<Core> core_;
		EventWatch* eventWatch_ = nullptr;
		SciLog sciLog_;          // the SH-2s' SCI lines into runLog() (#92)
		std::vector<uint8_t> loadedBios_;
		Program loadedProgram_;
		std::string loadedProgramFile_;     // UTF-8, as load's `disc` gave it; "" without a program
		bool hasFirstRead_ = false;         // loadedProgram_ is a disc's 1st-read file (#303)
	};
}
}
