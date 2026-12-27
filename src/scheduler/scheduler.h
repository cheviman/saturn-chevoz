/**
 *    Name:         scheduler.h
 *    Description:  MASTER CLOCK of the system and event queue; a line-for-line port of htmlsaturn's scheduler.js.
 *    Version:      0.1.6
 *    Created:      16-11-2026
 *    Modified:     27-12-2026 (#355: EV_NETLINK), 21-12-2026 (0.1.6: #171, EV_SMPC), 18-12-2026 (#297: EV_VBLANK_OUT_IRQ), 12-12-2026 (#212: EV_VDP1_CHANGE)
 *    Author:       Sebastian Toyos
 */

#pragma once

#include <cstdint>
#include <array>
#include <vector>
#include <string>
#include <functional>
#include <memory>

namespace saturn
{

// Forward declarations
class Sh2;
class SystemBus;
class Scheduler;
class ScuDspEngine;
class Vdp1;
class Vdp2;
class ScspEngine;
class CdReader;
class Cartridge;
class M68k;
class M68kCore;
class StateIo;   // machine/state_io.h: the save state's walk (#91)

// Event types. They are integers and not strings because the dispatch is a hot path
// (~265 events per frame) and a switch over integers is a jump table.
static constexpr int EV_HBLANK_IN  = 0;   // a new video line starts
static constexpr int EV_VBLANK_IN  = 1;   // active display ended
static constexpr int EV_VBLANK_OUT = 2;   // the next frame starts
static constexpr int EV_CD_SECTOR  = 3;   // the reader delivers a sector
static constexpr int EV_SCU_DMA    = 4;   // an SCU DMA transfer ends (#126)
static constexpr int EV_SCU_TIMER1 = 5;   // the SCU's timer 1 counts down to 0 (#110)
static constexpr int EV_VDP1_END   = 6;   // the VDP1 fetches its list's draw end command (#146)
static constexpr int EV_VDP1_CHANGE = 7;  // the VDP1 changes its frame buffers, past V-Blank-OUT (#212)
static constexpr int EV_VBLANK_OUT_IRQ = 8;   // V-Blank-OUT's interrupt, in the blank's last line (#297)
static constexpr int EV_SMPC       = 9;   // an SMPC command's time ends: SF, its interrupt, its effect at the end (#171)
static constexpr int EV_SCU_DSP    = 10;  // the SCU DSP's program ends a DMA command or END, or its DMA ends (#224)
static constexpr int EV_NETLINK    = 11;  // the NetLink modem's next step (#355)
static constexpr int EV_TYPES      = 12;

// Names for the events, indexed by type.
extern const std::array<std::string, EV_TYPES> EV_NAMES;

class Scheduler
{
public:
	// SYSTEM clock, in SH-2 cycles (26.84 MHz in NTSC 320 mode). It is MONOTONIC:
	// nobody resets it. That is exactly the difference with cpuMaster.cycles, which
	// goes back to zero on every cpu.reset() and carried the video line with it.
	int64_t cycle;

	// Event queue. They are FEW and always the same ones (one per live type at a time), so
	// a small array sorted by insertion beats a heap: less indirection and
	// no allocations per event.
	//? Using std::vector for the queue as it is variable size and sorted.
	std::vector<std::pair<int, int64_t>> queue; // type, cycle

	// Statistics for the probes: how many events of each type were dispatched.
	std::array<uint32_t, EV_TYPES> dispatched;

	// Video timing (see bootFrame). Startup values = NTSC 320x224.
	int64_t frameStart;
	int64_t cyclesPerFrame;
	int32_t lines;
	int32_t line;
	// The frame's displayed lines, as bootFrame placed its VBlank-OUT: the bus counts VCNT from the display's first
	// line with it (#139), so a TVMD written in the frame moves both at the next one, together.
	int32_t linesVisible = 0;

	// --- TIME WITHIN THE SEGMENT (see cycleAlive) ---
	// The clock above advances IN JUMPS: it updates when the CPU reaches the next
	// event. But WHILE the CPU runs that segment -1708 cycles, a whole line- the
	// emulated code can ask where the beam is, and with the clock frozen at the
	// edge the answer is always "the line is just starting".
	// That is not theoretical: the Saturn BIOS syncs with HBLANK by polling bit
	// 2 of TVSTAT ("MOV.W @(0x4,R3),R0 / TST #0x4 / BT") with IMASK at 15. If the bit
	// is never asserted, it spins forever — which is exactly where SF Alpha got stuck
	// (a 3-instruction loop at 0x2000056c) when the scheduler was hooked up.
	Sh2* cpu;       // the master SH-2, which is the one that consumes the segment
	int64_t cpuBase; // cpu.cycles at the start of the current segment

	// The CPU whose progress the clock interpolates within the segment.
	void connectCpu(Sh2* cpu);

	// Updates the internal base cycle counter to the current CPU cycle count,
	// establishing the start of the current execution segment.
	void markSegment(int64_t ahead = 0);

	// Calculates the current system cycle by adding the CPU's progress within the
	// current segment to the base scheduler cycle, handling negative progress from CPU resets.
	int64_t cycleAlive();

	// Empties the event queue without resetting the system clock or video state.
	void clear();

	// Inserts an event of a specific type at an absolute cycle into the queue,
	// replacing any existing event of the same type and maintaining sorted order by cycle.
	void scheduleIn(int type, int64_t cycle);

	// Schedules an event to occur a specified number of cycles from the current system cycle.
	void schedule(int type, int64_t inside);

	// Removes the first event of a specific type from the queue if it exists.
	void cancel(int type);

	// Returns the cycle count of the next scheduled event, or INT64_MAX if the queue is empty.
	//? JS uses Infinity, C++ uses INT64_MAX as a sentinel for "no event".
	int64_t nextCycle();

	// Removes and returns the type of the first event in the queue if its cycle is less than
	// or equal to the current system cycle, incrementing its dispatch counter; returns -1 if no event is expired.
	int takeExpired();

	// Initializes video frame timing by setting the frame start cycle, total cycles per frame,
	// total lines, and scheduling the initial HBlank-IN and VBlank-OUT events based on the specified visible lines.
	void bootFrame(int64_t cyclesPerFrame, int32_t lines, int32_t linesVisible);

	// Calculates the absolute system cycle at which a specific video line starts using ceiling division
	// to prevent drift and ensure correct line boundaries.
	int64_t cycleOfLine(int32_t n);

	// Increments the current line counter and schedules the next HBlank-IN event if the frame has
	// not ended, returning the line number that just started.
	int32_t nextLine();

	// Calculates the current video line number by deriving the position within the frame from the cycleAlive() value.
	int32_t currentLine();

	// Calculates the fraction (0.0 to 1.0) of the current video line that has elapsed,
	// used for horizontal counter and HBlank status bit.
	double fractionOfLine();

	// Returns an object containing the current cycle, a list of pending events with their relative timing,
	// and a string summary of dispatched event counts.
	//? Returns a struct or map? JS returns an object. We'll use a struct.
	struct StateInfo
	{
		int64_t cycle;
		std::vector<std::pair<int, int64_t>> events; // type, relative cycle
		std::string summary;
	};
	StateInfo state();

	// The save state's walk (#91, machine/state_io.h): every member that changes while the machine runs; `cpu` is
	// wiring, set again by machine::reset().
	void serialize(StateIo& s);
};

} // namespace saturn