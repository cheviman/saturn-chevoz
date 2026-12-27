/**
 *    Name:         se_live.h
 *    Description:  Saturn Explorer's live tap (#34): the face of the debugging contract (docs/debug-contract.md, #2) that
 *                  serves Saturn Explorer's live protocol, so its released client attaches to chevoz unchanged, beside
 *                  the MCP and the gdb stub. Every read goes through the debugging core's reads, which leave the machine
 *                  as it was: a run with a client attached and polling gives the frames of the run without it.
 *    Version:      0.2.0
 *    Created:      21-12-2026
 *    Modified:     26-12-2026 (0.2.0: #319, the SCSP's voices)
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "debug/debugger.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <ostream>
#include <string>
#include <vector>

// The protocol is Saturn Explorer's, read from its header SaturnExplorer/Integration/Common/SeLiveProtocol.h at tag v1.4
// of NoahSteam/RomHackingTools (GPL-3.0), with the client that reads it (Drivers/Live/src/LiveDriver.cpp, ReadSnapshot
// and PollLoop, and Drivers/Common/src/SaturnStateShared.cpp for the Yabause layouts) where the header leaves a layout
// out. Nothing of its code is here: the facts, in our words. Saturn Explorer is not Sega material, and its renderer is a
// viewer, not a reference for the hardware.
//
// Served: version 25. Every verb of it is read whole, payload included, so the stream never falls out of step:
//  - GET, PAU, RUN, STP n, IST n (instruction steps of the halted SH-2), BKP (execution breakpoints on both SH-2s, data
//    watchpoints on the one named), TRC (tracepoints, with their repeat policy), WRM and WRS (pokes through
//    writeMemory, so only what the contract marks W), INP (a SATURN pad on SMPC port 1 or 2), REW (taken, nothing
//    captured).
//  - Refused, counted as the protocol asks: LST and ELS (restore_failed), ESV (nothing written).
// Left out, each an empty section or block as the protocol allows ("a section may be 0 bytes: unavailable"), never a
// made-up value:
//  - the shadow call stack (v9): the core records none;
//  - the host keyboard map (v10): the headless has no keyboard (every button unbound);
//  - the savestate rewind stream (v16) and the emulator's save slots (v17): the capability bits say so.
// The capability word (control block +52) says what is served: the frame gate, execution breakpoints, data
// watchpoints, instruction steps, tracepoints. Not the VDP poke bit: it covers CRAM and the VDP1 frame buffer together,
// and the contract marks the frame buffer read-only (a CRAM poke is applied all the same).
namespace saturn
{
namespace debug
{
	// The protocol's constants this side uses (SeLiveProtocol.h v1.4).
	namespace selive
	{
		constexpr uint32_t VERSION = 25;
		constexpr size_t REQUEST_BYTES = 8;             // verb (4) + argument (u32 LE)
		constexpr size_t HEADER_BYTES = 48;             // magic + version + 10 section lengths
		constexpr uint32_t VRAM_BYTES = 0x80000;        // VDP1 VRAM, VDP2 VRAM
		constexpr uint32_t CRAM_BYTES = 0x1000;
		constexpr uint32_t VDP2_STRUCT_BYTES = 288;     // Yabause 0.9.15's Vdp2 register struct
		constexpr uint32_t VDP1_REGS_BYTES = 0x18;      // TVMR..MODR at their hardware offsets
		constexpr uint32_t WRAM_BYTES = 0x100000;       // low and high
		constexpr uint32_t VDP1_FB_BYTES = 0x40000;
		constexpr uint32_t CONTROL_BYTES = 56;
		constexpr uint32_t SH2_BYTES = 92;              // one CPU: 23 u32
		constexpr uint32_t SOUND_RAM_BYTES = 0x80000;
		constexpr uint32_t SLOT_BYTES = 36;             // v14: one SCSP slot's record
		constexpr uint32_t CD_BYTES = 16;               // v15: the CD drive's record
		constexpr uint32_t CD_IDLE = 0, CD_SEEK = 1, CD_READ = 2, CD_PLAY = 3, CD_PAUSE = 4, CD_SCAN = 5;
		constexpr uint32_t EVENT_BYTES = 104;           // id, cpu, frame, 23 registers
		constexpr uint32_t EVENTS_MOST = 64;            // per reply
		constexpr uint32_t LOG_LINES_MOST = 32;         // per reply
		// The protocol's record (SE_LIVE_LOG_LINE_LEN, SeLiveProtocol.h v1.4, NUL-terminated): a longer line is cut at 95.
		constexpr uint32_t LOG_LINE_BYTES = 96;
		constexpr uint32_t KEYMAP_ENTRIES = 2 * 13;     // two ports, 13 buttons, an int32 each
		constexpr uint32_t BREAKPOINT_DESC_BYTES = 12;
		constexpr uint32_t TRACE_DESC_BYTES = 16;
		constexpr uint32_t BREAKPOINTS_MOST = 1024;
		constexpr uint32_t TRACES_MOST = 256;
		constexpr uint32_t POKE_MOST = 1024 * 1024;
		// Control block stop reasons.
		constexpr uint32_t STOP_NONE = 0, STOP_EXEC_BP = 1, STOP_STEP = 2;
		// Capability bits (control block +52).
		constexpr uint32_t CAP_VDP_POKE = 1, CAP_FRAME_GATE = 2, CAP_STATE_REWIND = 4, CAP_EXEC_BP = 8, CAP_MEM_WATCH = 16,
			CAP_INSN_STEP = 32, CAP_TRACEPOINTS = 64, CAP_EMU_SAVE = 128;
		// INP's buttons (SE_PAD_*), in the protocol's own order.
		constexpr uint32_t PAD_UP = 0x0001, PAD_DOWN = 0x0002, PAD_LEFT = 0x0004, PAD_RIGHT = 0x0008, PAD_A = 0x0010,
			PAD_B = 0x0020, PAD_C = 0x0040, PAD_X = 0x0080, PAD_Y = 0x0100, PAD_Z = 0x0200, PAD_L = 0x0400, PAD_R = 0x0800,
			PAD_START = 0x1000;

		// Yabause 0.9.15's Vdp2 struct (the 288 bytes of the VDP2 section): where the register at hardware offset `hw`
		// (0x000-0x11E, even) lies in it, or -1 for the two reserved words it has no field for (0x00C, 0x0FE). Each field
		// is a 16-bit word in little-endian order, except the eleven 32-bit registers (scroll increments, table
		// addresses), each one u32: the word at the lower hardware offset lies at the higher struct offset.
		int vdp2StructOffset(uint32_t hw);
		// The SATURN pad's two data bytes (ST-169-R1 table 3.10: right, left, down, up, start, A, C, B; then R, X, Y, Z,
		// L in bits 7-3), 0 = pressed, from INP's buttons.
		void padBytes(uint32_t buttons, uint8_t& first, uint8_t& second);
	}

	// One client's protocol over a loaded Session. take() reads whole requests from what the channel received and
	// answers each with a snapshot; runFrame() runs the machine as the client asked (free, a frame step, halted).
	class SeLiveTap
	{
	public:
		explicit SeLiveTap(Session& session);

		// Takes every whole request at the front of `in` (removing it) and appends each one's reply to `out`.
		void take(std::vector<uint8_t>& in, std::vector<uint8_t>& out);
		// The machine runs free, or has frames of a step left: the face's loop calls runFrame().
		bool running() const { return !paused_ && session_.loaded() && session_.fault().empty(); }
		// One frame, as the client asked: true when a frame ended (false when a breakpoint or a watchpoint held it).
		bool runFrame();
		void pause() { paused_ = true; stepLeft_ = 0; }
		// A client came, or went: its breakpoints and tracepoints are its own, and a machine it left paused runs on (as
		// Saturn Explorer's own client sends RUN as it closes, so the emulator never stays frozen after it).
		void connected();
		void disconnected();

		// The reply every verb is answered with, the machine as it stands, appended to `out`.
		void snapshot(std::vector<uint8_t>& out);
		// What the tap tells the client in its log block (and the face writes on its log).
		void log(const std::string& line);
		std::deque<std::string> lines;      // not yet sent
		std::ostream* echo = nullptr;       // where each line is written too, as it is logged
		uint64_t requests = 0;              // requests answered since the start

	private:
		// A tracepoint as the client set it, and how many times its address ran (the repeat policy, v21).
		struct Trace
		{
			uint32_t id = 0, cpu = 0, address = 0, flags = 0;
			uint64_t executions = 0;
			bool spent = false;             // a fire-once one that fired
			std::vector<int> breakpoints;   // the session's, one per SH-2 it traps
		};
		void answer(const char* verb, uint32_t arg, const std::vector<uint8_t>& payload);
		void setBreakpoints(const std::vector<uint8_t>& descs, uint32_t count);
		void setTraces(const std::vector<uint8_t>& descs, uint32_t count);
		void clearPoints();
		void poke(uint32_t address, const uint8_t* bytes, size_t count, const char* what);
		void stepInstructions(uint32_t count);
		void halted(const Stop& stop);
		// A tracepoint's breakpoint held the frame: its event is recorded when its policy says so. False when the stop
		// is not only a tracepoint's (the client's own breakpoint at the same address halts).
		bool traced(const Stop& stop);
		std::vector<uint8_t> read(uint32_t address, uint32_t length, const char* what);

		Session& session_;
		bool paused_ = false;
		int64_t stepLeft_ = 0;          // STP's frames not run yet
		uint32_t stopReason_ = selive::STOP_NONE, stopCpu_ = 0, stopPc_ = 0, stopSeq_ = 0;
		uint32_t pokesApplied_ = 0, pokesDropped_ = 0, restoresDone_ = 0, restoresFailed_ = 0;
		std::vector<int> breakpointIds_, watchpointIds_;
		std::map<uint32_t, Trace> traces_;      // by the client's id
		std::deque<std::vector<uint8_t>> events_;   // 104-byte records not yet sent
		uint64_t eventsDropped_ = 0;
		size_t skip_ = 0;               // payload bytes past a verb's ceiling, read and dropped as they come
		std::map<std::string, bool> refused_;   // the reads refused, logged once each
		uint64_t logRead_ = 0;          // the run's log (log_stream.h) as far as it went into `lines`
	};

	struct SeLiveOptions
	{
		std::string endpoint;           // "" is seLiveDefaultEndpoint()
		int64_t frames = -1;            // ends after that many frames; -1 runs until killed
		bool realtime = true;           // frames at the machine's rate; false: as fast as they run
		bool paused = false;            // held before the first frame until a client says RUN or STP
		std::string frameHashes;        // each frame's line, as chevoz_headless --frame-hashes writes it
	};

	// Serves the protocol on the endpoint, one client at a time, running the session's frames between requests. Says on
	// `log` where it listens and, at the end, the frame and its hashes ("SE-LIVE: end frame <n> picture <hex> state
	// <hex>"). Returns 0, or 2 when the endpoint can't be served.
	int serveSeLive(Session& session, const SeLiveOptions& options, std::ostream& log);
}
}
