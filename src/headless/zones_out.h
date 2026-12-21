/**
 *    Name:         zones_out.h
 *    Description:  chevoz_headless --zones <file> (cheviman/saturn-fullset#693): the program's profiling zones (Janus's <sys/profile.h>),
 *                  each one's start and end cycle on the SH-2 that ran it, written as a Perfetto (Chrome trace JSON)
 *                  file with V-blank-in and the VDP1's drawings on the same timeline.
 *    Version:      0.1.1
 *    Created:      12-12-2026
 *    Modified:     21-12-2026 (0.1.1: #267, events placed by cycles + busClock, the per-frame anchors gone), 12-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "sh2/sh2.h"
#include "system_bus/system_bus.h"
#include "vdp1/vdp1.h"

#include <cstdint>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace saturn
{

// The channel (sdk/janus/libjanus/kernel/sys/profile.h, PROFILE_BEGIN_ADDR and PROFILE_END_ADDR): a zone's start is
// a longword write of its id to CS0's 0x00100010, its end one to 0x00100014, both through the cache-through
// partition. The id is the address of the zone's name, a C string in the program. They are beside the Mednafen debug
// port (0x00100001, #62) and taken for the same reason: a Saturn with nothing in the slot, or a cartridge with
// nothing at 0x021xxxxx, drops the write, and so does the native's bus with the option on or off. The option only
// looks at the write as the CPU gives it (Sh2::accessHook, the debugging core's tap, #164), so the program can't tell.
// 27 bits, as the bus decodes them: the cached and the cache-through address are one.
inline constexpr uint32_t ZONES_BEGIN_ADDR = 0x02100010;
inline constexpr uint32_t ZONES_END_ADDR = 0x02100014;
inline constexpr uint32_t ZONES_ADDR_MASK = 0x07FFFFFF;
// The longest name read for a zone; a longer one is cut there (the program's string is not changed).
inline constexpr size_t ZONES_NAME_MAX = 64;

// The file is the Chrome trace event format's JSON object ("traceEvents"), which Perfetto's UI opens as it is:
// - process 1 is the Saturn; thread 1 the master SH-2, thread 2 the slave, thread 3 the VDP1;
// - a zone is a complete event ("ph":"X") on its CPU's thread: "ts" its start and "dur" its length in microseconds,
//   and in "args" the same in that CPU's own cycles ("cycles", the length; "begin_cycle", the start on the counter
//   --trace prints as mc= and sc=). The cycles are the figure: the microseconds are them at the clock in force
//   (SystemBus::clockHz) when the zone began;
// - "ts" is on the system clock (Scheduler::cycle), the one both SH-2s, the VBLANK-IN and the VDP1 share, so the two
//   CPUs are side by side. A CPU's event is placed where that CPU stands on it: its cycles plus Sh2::busClock, which
//   moves with its counter (#267), so "dur" is its own cycles and Perfetto's nesting holds. Until #267 the doorbell's
//   burst ran the slave beside its time and its busClock went back by the burst at the next segment, so its zones
//   overlapped, and each CPU was placed from its counter at the last frame's end instead. Each thread's positions
//   only go forward: a SYSRES starts the clock again from 0, and an event it would put before the thread's last
//   goes at that event (its zone's "dur" is then shorter than its cycles; args keep the cycles);
// - each VBLANK-IN is an instant event ("ph":"i", "s":"p") named "V-blank in", with its frame in "args";
// - each VDP1 drawing seen with its end is a complete event named "VDP1 draw" on thread 3.
// A zone still open at the end of the run is a begin event ("ph":"B"), which Perfetto shows as not ended. An end
// whose id isn't the innermost open zone's on that CPU is left out and counted (mismatched()).
class ZonesWriter
{
public:
	bool open(const std::string& path);
	// Connects the tap: Sh2::accessHook, for both CPUs (it is one, and outlives a SYSRES's new Sh2s). Nothing else of
	// the debugging core may hold the hook in the same run: the headless doesn't run a debug::Session.
	void attach(SystemBus& bus, Sh2& master, Sh2& slave);
	// After each frame: that frame's VBLANK-IN (Scheduler::frameStart, where runFrame starts it) and the VDP1's last
	// drawing, if it has ended since the last call.
	void endFrame(int frame, int64_t frameStart, const Vdp1& vdp1);
	// Disconnects the tap, writes the file and closes it.
	bool close();
	uint64_t zones() const { return _zones; }
	uint64_t mismatched() const { return _mismatched; }

private:
	struct Open
	{
		uint32_t id;
		int64_t cycle;    // the CPU's own counter
		int64_t clock;    // its place on the system clock (_place)
		uint32_t hz;
	};
	// Where the CPU stands on the system clock (cycles + busClock), never before the thread's last event.
	int64_t _place(int which, const Sh2& c);
	static void _hook(Sh2& c, uint32_t addr, uint32_t size, bool write, uint32_t value);
	void _access(Sh2& c, uint32_t addr, uint32_t value);
	const std::string& _name(uint32_t id);
	static double _us(int64_t cycles, uint32_t hz);
	void _event(const std::string& text);

	std::ofstream _file;
	SystemBus* _bus = nullptr;
	std::vector<Open> _open[2];   // master, slave: the zones open, innermost last
	int64_t _last[2] = { INT64_MIN, INT64_MIN };   // each thread's last placed event
	std::map<uint32_t, std::string> _names;
	std::vector<std::string> _events;
	int64_t _vdp1Seen = -1;   // the start of the last VDP1 drawing written
	uint64_t _zones = 0;
	uint64_t _mismatched = 0;
};

}
