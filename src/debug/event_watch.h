/**
 *    Name:         event_watch.h
 *    Description:  The debugging core's events worth a look (#8, docs/debug-contract.md section 10): an SH-2 that waits
 *                  on an address nothing changes, an undefined instruction, a write no device takes and a
 *                  breakpoint's stop, each with its context. It only observes: with it on, the machine runs as
 *                  without it. The stuck wait needs no model; debug/annotator.h is the optional one.
 *    Version:      0.1.1
 *    Created:      26-12-2026
 *    Modified:     31-12-2026 (0.1.1: a model is told what the waited register's bits say, #8), 26-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace saturn
{
class Sh2;

namespace debug
{
	// The stuck wait's default, in frames. The longest wait for a device measured on the console is the CD block's
	// Auth Device to EFLS, 268-283 fields (sdk/tests/cd_auth, system_bus.h): 300 is past it, and past the longest seek
	// measured (CD_SEEK_CONSOLE_US, 702 ms) seven times. 5 s at 60 frames a second.
	constexpr int STUCK_WAIT_FRAMES = 300;
	// The most events of one power-on: each costs a context, and with an annotator a request.
	constexpr size_t EVENTS_MOST = 32;
	// The most of one kind among the machine's conditions: a loop that walks past a memory would take them all.
	constexpr int EVENTS_OF_A_KIND = 4;

	// What is done with a kind of alert (#92, docs/debug-contract.md section 5): nothing, a line, or a line and the
	// run stops at that frame's end.
	enum class AlertMode { Off, Log, Stop };
	// The kinds that can be set; a breakpoint's event is a stop already.
	const std::vector<std::string>& alertKinds();
	// "off", "log", "stop".
	const char* alertModeName(AlertMode mode);
	bool parseAlertMode(const std::string& text, AlertMode& mode);

	// The chip and the register of an SH-2's address, by the memory map's regions (debugger.cpp) and the registers'
	// offsets of each chip's manual. `name` is "" for memory and for a register not listed.
	struct AddressName
	{
		std::string chip;       // "VDP1", "SMPC", ..., "work RAM high"; "" where the map serves nothing
		std::string name;       // "EDSR", "SF", ...
		std::string what;       // what its bits say, "" for one not waited on as a rule
		bool registers = false;
		std::string text() const;       // "VDP1 EDSR (05D00010)"
		uint32_t address = 0;
	};
	AddressName nameAddress(uint32_t address);

	struct Event
	{
		int number = 0;             // from 1, in the order met
		// One of alertKinds(), or "breakpoint"
		std::string kind;
		int64_t frame = 0;
		std::string cpu;            // "master", "slave", "68000", "dma", or the device's own ("vdp1", "cd", ...)
		std::string summary;        // one line: what, on which register and chip, at which PC
		// The stuck wait's: what it reads. 0 and "" for the others but the address of a write.
		uint32_t address = 0, value = 0, size = 0, pc = 0;
		std::string chip, reg;
		std::string context;        // the text a model is given; no instruction of the program unless code was asked
		std::vector<uint8_t> png;   // the screen at the frame's end, when screenshots were asked
	};

	class EventWatch
	{
	public:
		struct Options
		{
			int waitFrames = STUCK_WAIT_FRAMES;
			bool context = false;       // gather each event's context (only a reader of it needs it)
			bool code = false;          // with the instructions around the PC: the program's own code
			bool screenshot = false;
			std::map<std::string, AlertMode> modes;    // by kind; one not named is Log
		};
		// One at a time: it takes the hooks of Sh2, M68kCore and SystemBus while it lives.
		explicit EventWatch(const Options& options);
		~EventWatch();
		EventWatch(const EventWatch&) = delete;
		EventWatch& operator=(const EventWatch&) = delete;

		// Called once for each event, on the thread that runs the frames, between two frames (a breakpoint's: at its stop).
		std::function<void(const Event&)> onEvent;

		// The SH-2s' data accesses (Sh2::accessHook): hookAccesses() for a run with no debugging session, which has
		// the hook for its watchpoints and calls access() itself.
		void hookAccesses();
		void access(Sh2& c, uint32_t address, uint32_t size, bool write, uint32_t value);
		void illegal(Sh2& c, uint16_t opcode, uint32_t address, uint32_t vector);
		void unknownWrite(uint32_t address, int size);
		void breakpoint(Sh2& c, int id);
		// The SH-2's address error (SH7604 hardware manual, table 4.6), and its watchdog's overflow with a reset.
		void addressError(Sh2& c, uint32_t address, uint32_t size);
		void watchdogReset(Sh2& c);
		// A condition the machine met (SystemBus::alertHook), and a 68000's code no instruction has.
		void machine(const char* kind, uint32_t address, uint32_t size, const char* what);
		void illegal68k(uint32_t pc, uint16_t opcode);

		AlertMode mode(const std::string& kind) const;
		// From the next event on; a stop gathers its context and screen for the dump.
		void setMode(const std::string& kind, AlertMode mode) { options_.modes[kind] = mode; }
		// The event of a kind set to Stop that was delivered since the last call, 0 for none: whoever runs the
		// frames asks after each frameEnd and stops there.
		int takeStop() { const int due = stopDue_; stopDue_ = 0; return due; }
		// After each frame, `frame` the frames run since the power-on.
		void frameEnd(int64_t frame);
		// A replay of frames already run (a step back): nothing is looked at, and the waits start again.
		void mute(bool muted);
		// A new power-on: everything is forgotten.
		void reset();

		const std::vector<Event>& events() const { return events_; }
		int waitFrames() const { return options_.waitFrames; }

	private:
		// One instruction's read of one address: what it has seen.
		struct Poll
		{
			int64_t frame = -1;         // the frame `reads` counts in
			uint32_t reads = 0, pairs = 0, same = 0;
			uint64_t sum = 0, count = 0;        // the CPU's accesses as the last read was made
			uint64_t last = 0;          // the last pass's signature
			uint64_t signature = 0;     // the frame's: a pass equal to the one before
			uint64_t held = 0;          // the signature the still frames share
			uint32_t value = 0, size = 0;
			bool seen = false;          // value was read
			bool changed = false;       // in this frame
			bool literal = false;       // a PC-relative load: a constant, not a wait
			int still = 0;              // frames in a row
		};
		struct Access
		{
			uint32_t pc = 0, address = 0, value = 0;
			uint8_t cpu = 0, size = 0;
			bool write = false;
		};
		struct Cpu
		{
			std::unordered_map<uint64_t, Poll> polls;    // by (pc << 32) | address
			uint64_t sum = 0, count = 0;
			uint64_t countAtFrame = 0;      // `count` as the last frame ended
			int asleep = 0;                 // frames in a row asleep with no access
		};
		static constexpr size_t RECENT = 64;

		void raise(Event event, Sh2* c);
		void gather(Event& event, Sh2* c);
		void pulse(uint32_t address, uint32_t size);
		void dmaOverList(uint32_t address, uint32_t size, const char* by);
		// What a frame's end alone shows: the processors stopped and the tables outside VRAM.
		void frameState();
		void deliver();

		Options options_;
		std::array<Cpu, 2> cpus_;
		std::array<Access, RECENT> recent_{};
		uint64_t recentCount_ = 0;
		int64_t frame_ = 0;         // frames run: the one running is frame_ + 1
		bool muted_ = false;
		int raised_ = 0;
		int stopDue_ = 0;
		std::set<std::tuple<std::string, int, uint32_t, uint32_t>> told_;    // kind, cpu, pc, address
		std::vector<Event> events_;
		std::vector<Event> pending_;    // met inside a frame, delivered at its end
		// The pulse's: each VDP register word written in the frame, what it held when the frame began and whether it
		// has held anything else since. `held_` is the registers as the last frame left them.
		std::map<uint32_t, bool> written_;
		std::map<std::string, int> raisedOf_;     // the machine's conditions, by kind
		std::array<std::vector<uint8_t>, 2> held_;
	};
}
}
