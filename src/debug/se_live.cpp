/**
 *    Name:         se_live.cpp
 *    Description:  Saturn Explorer's live tap (#34): its protocol (version 25) over a debug::Session, and the loop that
 *                  serves it on se_live_channel's stream. se_live.h says what is served and what is left out.
 *    Version:      0.2.1
 *    Created:      21-12-2026
 *    Modified:     27-12-2026 (0.2.1: arguments and paths as UTF-8, #356), 26-12-2026 (0.2.0: #319, the v14 voices)
 *    Author:       Sebastian Toyos
 */

#include "debug/se_live.h"
#include "machine/host_text.h"
#include "debug/log_stream.h"
#include "debug/se_live_channel.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <thread>

namespace saturn
{
namespace debug
{
	namespace
	{
		// The bus addresses the sections are read from (SCU User's Manual, Figure 1.3, p. 4; the debugging core's
		// memoryMap).
		constexpr uint32_t WRAM_LOW_AT = 0x00200000, WRAM_HIGH_AT = 0x06000000;
		constexpr uint32_t SOUND_RAM_AT = 0x05A00000;
		constexpr uint32_t VDP1_VRAM_AT = 0x05C00000, VDP1_FB_AT = 0x05C80000, VDP1_REGS_AT = 0x05D00000;
		constexpr uint32_t VDP2_VRAM_AT = 0x05E00000, CRAM_AT = 0x05F00000, VDP2_REGS_AT = 0x05F80000;
		// VDP2's register file, 000H-11FH (ST-058-R2's register map: COBB at 11EH is the last).
		constexpr uint32_t VDP2_REGS_BYTES = 0x120;
		// RAMCTL (00EH), CRMD in bits 13-12: color RAM mode 2 holds 32-bit entries (ST-058-R2, RAMCTL).
		constexpr uint32_t VDP2_RAMCTL = 0x00E;
		constexpr unsigned CRMD_SHIFT = 12, CRMD_MASK = 3, CRMD_RGB888 = 2;
		// TVSTAT (004H) bit 0, PAL: 1 on a PAL machine (ST-058-R2, TVSTAT).
		constexpr uint32_t VDP2_TVSTAT = 0x004;
		// The 32-bit VDP2 registers whose two words Yabause keeps as one u32 (ST-058-R2's register map: the coordinate
		// increments ZMXIN/ZMYIN of NBG0 and NBG1, VCSTA, LSTA0, LSTA1, LCTA, RPTA, LWTA0, LWTA1), by their first word.
		constexpr uint32_t VDP2_LONGS[] = { 0x078, 0x07C, 0x088, 0x08C, 0x09C, 0x0A0, 0x0A4, 0x0A8, 0x0BC, 0x0D8, 0x0DC };
		// The two reserved words Yabause's struct has no field for.
		constexpr uint32_t VDP2_RESERVED_A = 0x00C, VDP2_RESERVED_B = 0x0FE;
		// The SH-2s' registers in Yabause's sh2regs_struct order: R0-R15, SR, GBR, VBR, MACH, MACL, PR, PC.
		constexpr int SH2_WORDS = 23;
		// A breakpoint descriptor's flags (SE_LIVE_BP_*): kind in bits 1-0 (0 execution, 1 read, 2 write, 3 both),
		// bit 2 the slave (watchpoints only), bit 3 enabled.
		constexpr uint32_t BP_KIND_MASK = 3, BP_SLAVE = 4, BP_ENABLED = 8;
		// A tracepoint descriptor's flags (SE_LIVE_TP_*): bit 0 enabled, bit 2 fire once, bit 3 guarded (every
		// execution forwarded: the client evaluates the condition), bits 7-4 the re-arm token, bits 31-8 every Nth.
		constexpr uint32_t TP_ENABLED = 1, TP_ONCE = 4, TP_GUARDED = 8;
		constexpr unsigned TP_EVERY_SHIFT = 8;
		// What the tap holds of what the client has not fetched yet.
		constexpr size_t EVENTS_HELD = 4096, LINES_HELD = 1024;
		// The frame rates the realtime pacing keeps, NTSC and PAL. Pacing is the host's, not the machine's: the frames
		// are the same at any speed.
		//? The exact field rates follow the dot clock (ST-058-R2); 59.94 and 50 are the nominal ones.
		constexpr double NTSC_HZ = 59.94, PAL_HZ = 50.0;
		// While paused, how long the loop waits for a request before it looks for a new client again.
		constexpr int PAUSED_WAIT_MS = 5;

		void put32(std::vector<uint8_t>& o, uint32_t v)
		{
			for(int i = 0; i < 4; i++) o.push_back(static_cast<uint8_t>(v >> (8 * i)));
		}

		void set32(uint8_t* p, uint32_t v)
		{
			for(int i = 0; i < 4; i++) p[i] = static_cast<uint8_t>(v >> (8 * i));
		}

		uint32_t get32(const uint8_t* p)
		{
			return static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16 |
				static_cast<uint32_t>(p[3]) << 24;
		}

		// An SH-2's cached and cache-through addresses of a byte are one, as the core compares a breakpoint's (SH7604
		// manual, table 7.3: area 001 is area 000 without the cache).
		constexpr uint32_t CACHE_THROUGH = 0x20000000;

		bool is(const char* verb, const char* name) { return std::memcmp(verb, name, 4) == 0; }

		// Each 16-bit word's two bytes exchanged: Yabause's host order for work RAM and CRAM, which the client turns back.
		void swapWords(std::vector<uint8_t>& b, size_t width)
		{
			uint8_t* p = b.data();
			const size_t n = b.size() - b.size() % width;
			if(width == 2)
				for(size_t i = 0; i < n; i += 2) std::swap(p[i], p[i + 1]);
			else
				for(size_t i = 0; i < n; i += 4) { std::swap(p[i], p[i + 3]); std::swap(p[i + 1], p[i + 2]); }
		}

		std::string hex8(uint32_t v)
		{
			char s[9];
			std::snprintf(s, sizeof(s), "%08X", v);
			return s;
		}
	}

	int selive::vdp2StructOffset(uint32_t hw)
	{
		if(hw == VDP2_RESERVED_A || hw == VDP2_RESERVED_B || hw >= VDP2_REGS_BYTES || (hw & 1)) return -1;
		// Before the first reserved word, the struct is the register file; past it, two bytes behind, until the 32-bit
		// registers, whose u32 alignment takes those two bytes back (the struct's 076H is padding); past the second
		// reserved word, two bytes behind again.
		int at = static_cast<int>(hw);
		if((hw > VDP2_RESERVED_A && hw < VDP2_LONGS[0]) || hw > VDP2_RESERVED_B) at -= 2;
		for(uint32_t first : VDP2_LONGS)
		{
			if(hw == first) return at + 2;
			if(hw == first + 2) return at - 2;
		}
		return at;
	}

	void selive::padBytes(uint32_t buttons, uint8_t& first, uint8_t& second)
	{
		struct Bit { uint32_t pad; bool second; int bit; };
		constexpr Bit BITS[] = {
			{ PAD_RIGHT, false, 7 }, { PAD_LEFT, false, 6 }, { PAD_DOWN, false, 5 }, { PAD_UP, false, 4 },
			{ PAD_START, false, 3 }, { PAD_A, false, 2 }, { PAD_C, false, 1 }, { PAD_B, false, 0 },
			{ PAD_R, true, 7 }, { PAD_X, true, 6 }, { PAD_Y, true, 5 }, { PAD_Z, true, 4 }, { PAD_L, true, 3 },
		};
		first = 0xFF;
		second = 0xFF;
		for(const Bit& b : BITS)
			if(buttons & b.pad) (b.second ? second : first) &= static_cast<uint8_t>(~(1u << b.bit));
	}

	SeLiveTap::SeLiveTap(Session& session) : session_(session) {}

	void SeLiveTap::log(const std::string& line)
	{
		if(echo) *echo << "SE-LIVE: " << line << std::endl;
		lines.push_back(line);
		while(lines.size() > LINES_HELD) lines.pop_front();
	}

	std::vector<uint8_t> SeLiveTap::read(uint32_t address, uint32_t length, const char* what)
	{
		try { return readMemory(address, length); }
		catch(const DebugError& e)
		{
			// Unavailable: an empty section, which the client takes as such. Said once.
			if(!refused_[what]) { refused_[what] = true; log(std::string("chevoz: ") + what + " not served: " + e.what()); }
			return {};
		}
	}

	void SeLiveTap::connected()
	{
		skip_ = 0;
		refused_.clear();
		log("chevoz: Saturn Explorer live protocol v" + std::to_string(selive::VERSION) + " (debugging contract, #34)");
	}

	void SeLiveTap::disconnected()
	{
		clearPoints();
		events_.clear();
		lines.clear();
		skip_ = 0;
		if(paused_ && session_.loaded()) { paused_ = false; stepLeft_ = 0; stopReason_ = selive::STOP_NONE; }
	}

	void SeLiveTap::clearPoints()
	{
		for(int id : breakpointIds_) session_.removeBreakpoint(id);
		for(int id : watchpointIds_) session_.removeWatchpoint(id);
		breakpointIds_.clear();
		watchpointIds_.clear();
		for(auto& t : traces_)
			for(int id : t.second.breakpoints) session_.removeBreakpoint(id);
		traces_.clear();
	}

	void SeLiveTap::take(std::vector<uint8_t>& in, std::vector<uint8_t>& out)
	{
		size_t at = 0;
		for(;;)
		{
			// A payload past its verb's ceiling: what is over it is read and dropped as it comes.
			if(skip_ > 0)
			{
				const size_t n = std::min(skip_, in.size() - at);
				at += n;
				skip_ -= n;
				if(skip_ > 0) break;
			}
			if(in.size() - at < selive::REQUEST_BYTES) break;
			const char* verb = reinterpret_cast<const char*>(in.data() + at);
			const uint32_t arg = get32(in.data() + at + 4);
			// The payload each verb carries (SeLiveProtocol.h's verbs), and the part of it acted on.
			uint64_t carried = 0, kept = 0;
			if(is(verb, "BKP\n")) { carried = uint64_t(arg) * selive::BREAKPOINT_DESC_BYTES; kept = uint64_t(std::min(arg, selive::BREAKPOINTS_MOST)) * selive::BREAKPOINT_DESC_BYTES; }
			else if(is(verb, "TRC\n")) { carried = uint64_t(arg) * selive::TRACE_DESC_BYTES; kept = uint64_t(std::min(arg, selive::TRACES_MOST)) * selive::TRACE_DESC_BYTES; }
			else if(is(verb, "WRM\n") || is(verb, "WRS\n")) { carried = 4 + uint64_t(arg); kept = arg <= selive::POKE_MOST ? carried : 0; }
			else if(is(verb, "LST\n")) { carried = arg; kept = 0; }    // refused: nothing of it is kept
			if(in.size() - at - selive::REQUEST_BYTES < kept) break;     // the rest of it hasn't come yet
			char verbCopy[4];
			std::memcpy(verbCopy, verb, 4);
			const std::vector<uint8_t> payload(in.begin() + at + selive::REQUEST_BYTES, in.begin() + at + selive::REQUEST_BYTES + kept);
			at += selive::REQUEST_BYTES + kept;
			skip_ = static_cast<size_t>(carried - kept);
			if(carried > kept && kept != 0)
				log(std::string("chevoz: ") + std::string(verbCopy, 3) + " past the protocol's ceiling: the rest dropped");
			if(carried > kept && kept == 0 && !is(verbCopy, "LST\n"))
				log(std::string("chevoz: ") + std::string(verbCopy, 3) + " of " + std::to_string(arg) + " bytes past the protocol's ceiling: dropped");
			answer(verbCopy, arg, payload);
			requests++;
			snapshot(out);
		}
		in.erase(in.begin(), in.begin() + at);
	}

	void SeLiveTap::answer(const char* verb, uint32_t arg, const std::vector<uint8_t>& payload)
	{
		if(is(verb, "PAU\n")) { pause(); return; }
		if(is(verb, "RUN\n"))
		{
			paused_ = false;
			stepLeft_ = 0;
			stopReason_ = selive::STOP_NONE;    // a resume clears the stop; its cpu, pc and number stay
			return;
		}
		if(is(verb, "STP\n"))
		{
			// n frames, then paused. A frame held by a stop is the first of them: it runs to its end.
			if(arg == 0) return;
			paused_ = false;
			stepLeft_ = arg;
			stopReason_ = selive::STOP_NONE;
			return;
		}
		if(is(verb, "IST\n")) { stepInstructions(arg == 0 ? 1 : arg); return; }
		if(is(verb, "BKP\n")) { setBreakpoints(payload, static_cast<uint32_t>(payload.size() / selive::BREAKPOINT_DESC_BYTES)); return; }
		if(is(verb, "TRC\n")) { setTraces(payload, static_cast<uint32_t>(payload.size() / selive::TRACE_DESC_BYTES)); return; }
		if(is(verb, "WRM\n"))
		{
			if(payload.size() < 4) { pokesDropped_++; return; }
			poke(get32(payload.data()), payload.data() + 4, payload.size() - 4, "WRM");
			return;
		}
		if(is(verb, "WRS\n"))
		{
			if(payload.size() < 4) { pokesDropped_++; return; }
			const uint32_t offset = get32(payload.data());
			const size_t count = payload.size() - 4;
			if(offset >= selive::SOUND_RAM_BYTES || count > selive::SOUND_RAM_BYTES - offset)
			{
				pokesDropped_++;
				log("chevoz: WRS at " + hex8(offset) + " past sound RAM: dropped");
				return;
			}
			poke(SOUND_RAM_AT + offset, payload.data() + 4, count, "WRS");
			return;
		}
		if(is(verb, "INP\n"))
		{
			// arg: port in the high 16 bits (0 and 1 are the SMPC's ports 1 and 2), the SE_PAD_* buttons in the low.
			const uint32_t port = arg >> 16;
			if(port > 1) { log("chevoz: INP port " + std::to_string(port) + ": only ports 0 and 1"); return; }
			Controller c;
			c.kind = CONTROLLER_PAD;
			selive::padBytes(arg & 0xFFFF, c.a, c.b);
			try { session_.setInput(static_cast<int>(port), c); }
			catch(const DebugError& e) { log(std::string("chevoz: INP: ") + e.what()); }
			return;
		}
		if(is(verb, "LST\n") || is(verb, "ELS\n"))
		{
			// Every accepted load ends in done or failed (control block +24, +28): a load this tap can't make is failed.
			//? A rewind (LST) would load a state the client rebuilt from the savestate stream (v16), which this tap does
			//? not send; the emulator's own slots (ELS) are the window's, which the headless has none of.
			restoresFailed_++;
			log(std::string("chevoz: ") + std::string(verb, 3) + " refused: no rewind stream and no save slots here");
			return;
		}
		if(is(verb, "ESV\n")) { log("chevoz: ESV refused: no save slots here"); return; }
		// GET, REW (nothing is captured: the capability bit is clear) and a verb this version doesn't know: a snapshot.
		//? GET's argument is the client's last frame, for a ring of frames served gap-free; this tap keeps no ring and
		//? serves the frame as it stands, as the protocol allows for a client that has caught up.
		(void)arg;
	}

	void SeLiveTap::poke(uint32_t address, const uint8_t* bytes, size_t count, const char* what)
	{
		try
		{
			writeMemory(address, std::vector<uint8_t>(bytes, bytes + count));
			pokesApplied_++;
		}
		catch(const DebugError& e)
		{
			pokesDropped_++;
			log(std::string("chevoz: ") + what + " " + hex8(address) + ": " + e.what());
		}
	}

	void SeLiveTap::setBreakpoints(const std::vector<uint8_t>& descs, uint32_t count)
	{
		// The client sends its whole set: the one before is replaced.
		for(int id : breakpointIds_) session_.removeBreakpoint(id);
		for(int id : watchpointIds_) session_.removeWatchpoint(id);
		breakpointIds_.clear();
		watchpointIds_.clear();
		for(uint32_t i = 0; i < count; i++)
		{
			const uint8_t* d = descs.data() + i * selive::BREAKPOINT_DESC_BYTES;
			const uint32_t address = get32(d), size = get32(d + 4), flags = get32(d + 8);
			if(!(flags & BP_ENABLED)) continue;
			const uint32_t kind = flags & BP_KIND_MASK;
			if(kind == 0)
			{
				// An execution breakpoint stops whichever SH-2 reaches the address; the descriptor's CPU bit is reserved.
				breakpointIds_.push_back(session_.addBreakpoint(Processor::Master, address));
				breakpointIds_.push_back(session_.addBreakpoint(Processor::Slave, address));
				continue;
			}
			const Access access = kind == 1 ? Access::Read : kind == 2 ? Access::Write : Access::Any;
			const Processor p = (flags & BP_SLAVE) ? Processor::Slave : Processor::Master;
			watchpointIds_.push_back(session_.addWatchpoint(address, size == 0 ? 1 : size, access, 1u << static_cast<int>(p)));
		}
	}

	void SeLiveTap::setTraces(const std::vector<uint8_t>& descs, uint32_t count)
	{
		// The whole set again, latest wins. A tracepoint whose flags did not change keeps its count and whether it has
		// fired (a fire-once one stays spent until the client changes its re-arm token).
		std::map<uint32_t, Trace> next;
		for(uint32_t i = 0; i < count; i++)
		{
			const uint8_t* d = descs.data() + i * selive::TRACE_DESC_BYTES;
			Trace t;
			t.id = get32(d);
			t.cpu = get32(d + 4);
			t.address = get32(d + 8);
			t.flags = get32(d + 12);
			const auto was = traces_.find(t.id);
			if(was != traces_.end() && was->second.flags == t.flags && was->second.address == t.address && was->second.cpu == t.cpu)
			{
				t.executions = was->second.executions;
				t.spent = was->second.spent;
			}
			next[t.id] = t;
		}
		for(auto& t : traces_)
			for(int id : t.second.breakpoints) session_.removeBreakpoint(id);
		traces_ = std::move(next);
		for(auto& entry : traces_)
		{
			Trace& t = entry.second;
			if(!(t.flags & TP_ENABLED) || t.spent) continue;
			//? The descriptor names a CPU (0 master, 1 slave); the header says no more. It is the SH-2 trapped; any
			//? other value traps both.
			if(t.cpu != 1) t.breakpoints.push_back(session_.addBreakpoint(Processor::Master, t.address));
			if(t.cpu != 0) t.breakpoints.push_back(session_.addBreakpoint(Processor::Slave, t.address));
		}
	}

	bool SeLiveTap::traced(const Stop& stop)
	{
		if(stop.kind != StopKind::Breakpoint) return false;
		Trace* hit = nullptr;
		for(auto& entry : traces_)
			for(int id : entry.second.breakpoints)
				if(id == stop.id) hit = &entry.second;
		if(!hit) return false;
		// The client's own breakpoint at the same address and processor halts too: the core names one of the two.
		const bool alsoUsers = std::any_of(session_.breakpoints().begin(), session_.breakpoints().end(), [&](const Breakpoint& b) {
			return b.processor == stop.processor && (b.address & ~CACHE_THROUGH) == (stop.pc & ~CACHE_THROUGH) &&
				std::find(breakpointIds_.begin(), breakpointIds_.end(), b.id) != breakpointIds_.end();
		});
		Trace& t = *hit;
		t.executions++;
		bool fire = true;
		const uint32_t every = t.flags >> TP_EVERY_SHIFT;
		if(!(t.flags & TP_GUARDED))
		{
			if(t.flags & TP_ONCE) { t.spent = true; for(int id : t.breakpoints) session_.removeBreakpoint(id); t.breakpoints.clear(); }
			else if(every > 1) fire = t.executions % every == 0;
		}
		if(fire)
		{
			std::vector<uint8_t> ev(selive::EVENT_BYTES, 0);
			const bool slave = stop.processor == Processor::Slave;
			set32(ev.data(), t.id);
			set32(ev.data() + 4, slave ? 1 : 0);
			set32(ev.data() + 8, static_cast<uint32_t>(session_.frame()));
			// The registers in the client's se_sh2_regs order: R0-R15, PC, PR, SR, GBR, VBR, MACH, MACL.
			const Registers r = readRegisters(slave ? Cpu::Slave : Cpu::Master);
			const uint32_t regs[] = { r.r[0], r.r[1], r.r[2], r.r[3], r.r[4], r.r[5], r.r[6], r.r[7], r.r[8], r.r[9], r.r[10],
				r.r[11], r.r[12], r.r[13], r.r[14], r.r[15], r.pc, r.pr, r.sr, r.gbr, r.vbr, r.mach, r.macl };
			for(int i = 0; i < 23; i++) set32(ev.data() + 12 + 4 * i, regs[i]);
			events_.push_back(std::move(ev));
			if(events_.size() > EVENTS_HELD)
			{
				events_.pop_front();
				if(eventsDropped_++ == 0) log("chevoz: tracepoint events not fetched: the oldest dropped");
			}
		}
		return !alsoUsers;
	}

	void SeLiveTap::halted(const Stop& stop)
	{
		paused_ = true;
		stepLeft_ = 0;
		if(stop.kind == StopKind::Fault)
		{
			stopReason_ = selive::STOP_NONE;
			log("chevoz: the machine can't run on: " + session_.fault());
			return;
		}
		// A watchpoint met by an SH-2 instruction is reported as an execution breakpoint's stop, as the protocol says.
		//? The protocol names the PC of the accessing instruction; the core holds the SH-2 after it, with its PC past it.
		stopReason_ = stop.kind == StopKind::Step ? selive::STOP_STEP : selive::STOP_EXEC_BP;
		stopCpu_ = stop.processor == Processor::Slave ? 1 : 0;
		stopPc_ = stop.pc;
		stopSeq_ = (stopSeq_ + 1) & 0x0FFFFFFF;     // 28 bits, wrapping; 0 is "no halt yet"
		if(stopSeq_ == 0) stopSeq_ = 1;
	}

	bool SeLiveTap::runFrame()
	{
		Stop stop;
		try
		{
			stop = session_.run(1);
			while(traced(stop)) stop = session_.run(1);
		}
		catch(const DebugError& e)
		{
			log(std::string("chevoz: ") + e.what());
			paused_ = true;
			return false;
		}
		if(stop.kind == StopKind::Frames)
		{
			if(stepLeft_ > 0 && --stepLeft_ == 0) paused_ = true;
			return true;
		}
		halted(stop);
		return false;
	}

	void SeLiveTap::stepInstructions(uint32_t count)
	{
		// The halted SH-2's, the master's when nothing halted it.
		const Processor p = stopCpu_ == 1 && stopReason_ != selive::STOP_NONE ? Processor::Slave : Processor::Master;
		paused_ = true;
		stepLeft_ = 0;
		Stop stop;
		try
		{
			for(uint32_t i = 0; i < count; i++)
			{
				stop = session_.step(p);
				while(traced(stop)) stop = session_.step(p);
				if(stop.kind != StopKind::Step) break;
			}
		}
		catch(const DebugError& e) { log(std::string("chevoz: IST: ") + e.what()); return; }
		if(stop.kind == StopKind::Limit) { log("chevoz: IST: the SH-2 ran no instruction (asleep, held or off)"); return; }
		halted(stop);
	}

	void SeLiveTap::snapshot(std::vector<uint8_t>& o)
	{
		std::vector<uint8_t> vdp1Vram = read(VDP1_VRAM_AT, selive::VRAM_BYTES, "VDP1 VRAM");
		std::vector<uint8_t> vdp2Vram = read(VDP2_VRAM_AT, selive::VRAM_BYTES, "VDP2 VRAM");
		std::vector<uint8_t> cram = read(CRAM_AT, selive::CRAM_BYTES, "CRAM");
		const std::vector<uint8_t> vdp2Regs = read(VDP2_REGS_AT, VDP2_REGS_BYTES, "VDP2 registers");
		std::vector<uint8_t> vdp2Struct;
		if(vdp2Regs.size() == VDP2_REGS_BYTES)
		{
			vdp2Struct.assign(selive::VDP2_STRUCT_BYTES, 0);
			for(uint32_t hw = 0; hw < VDP2_REGS_BYTES; hw += 2)
			{
				const int at = selive::vdp2StructOffset(hw);
				if(at < 0) continue;
				vdp2Struct[at] = vdp2Regs[hw + 1];      // little-endian: the low byte first
				vdp2Struct[at + 1] = vdp2Regs[hw];
			}
			// CRAM in Yabause's host order, by the entry RAMCTL's CRMD gives it (the client turns it back by the same).
			const unsigned crmd = (static_cast<unsigned>(vdp2Regs[VDP2_RAMCTL]) << 8 | vdp2Regs[VDP2_RAMCTL + 1]) >> CRMD_SHIFT & CRMD_MASK;
			swapWords(cram, crmd == CRMD_RGB888 ? 4 : 2);
		}
		else cram.clear();      // its byte order can't be told without RAMCTL
		const std::vector<uint8_t> vdp1Regs = read(VDP1_REGS_AT, selive::VDP1_REGS_BYTES, "VDP1 registers");
		std::vector<uint8_t> wramLow = read(WRAM_LOW_AT, selive::WRAM_BYTES, "work RAM low");
		std::vector<uint8_t> wramHigh = read(WRAM_HIGH_AT, selive::WRAM_BYTES, "work RAM high");
		swapWords(wramLow, 2);
		swapWords(wramHigh, 2);
		// The frame buffer the bus has at 05C80000H: the one VDP1 draws into.
		//? Yabause's tap sends the one displayed (VIDSoft's front bank); the contract reads the bus's.
		const std::vector<uint8_t> vdp1Fb = read(VDP1_FB_AT, selive::VDP1_FB_BYTES, "VDP1 frame buffer");

		std::vector<uint8_t> control(selive::CONTROL_BYTES, 0);
		const uint64_t frame = static_cast<uint64_t>(session_.frame() < 0 ? 0 : session_.frame());
		const bool paused = paused_ || !running();
		set32(&control[0], paused ? 1 : 0);
		set32(&control[4], static_cast<uint32_t>(frame));
		set32(&control[8], static_cast<uint32_t>(frame >> 32));
		set32(&control[12], paused ? stopReason_ : selive::STOP_NONE);
		set32(&control[16], stopCpu_);
		set32(&control[20], stopPc_);
		set32(&control[24], restoresDone_);
		set32(&control[28], restoresFailed_);
		set32(&control[32], static_cast<uint32_t>(frame));     // latest_frame: the frame served is always the latest
		set32(&control[36], static_cast<uint32_t>(std::min<int64_t>(stepLeft_, 0xFFFFFFFF)));
		set32(&control[40], stopSeq_);
		set32(&control[44], pokesApplied_);
		set32(&control[48], pokesDropped_);
		set32(&control[52], selive::CAP_FRAME_GATE | selive::CAP_EXEC_BP | selive::CAP_MEM_WATCH | selive::CAP_INSN_STEP | selive::CAP_TRACEPOINTS);

		std::vector<uint8_t> sh2;
		for(Cpu c : { Cpu::Master, Cpu::Slave })
		{
			const Registers r = readRegisters(c);
			const uint32_t words[SH2_WORDS] = { r.r[0], r.r[1], r.r[2], r.r[3], r.r[4], r.r[5], r.r[6], r.r[7], r.r[8], r.r[9],
				r.r[10], r.r[11], r.r[12], r.r[13], r.r[14], r.r[15], r.sr, r.gbr, r.vbr, r.mach, r.macl, r.pr, r.pc };
			for(uint32_t w : words) put32(sh2, w);
		}

		o.reserve(o.size() + selive::HEADER_BYTES + 2 * selive::VRAM_BYTES + 2 * selive::WRAM_BYTES + selive::VDP1_FB_BYTES + selive::SOUND_RAM_BYTES + 0x4000);
		o.push_back('S');
		o.push_back('E');
		o.push_back('X');
		o.push_back('P');
		put32(o, selive::VERSION);
		const std::vector<uint8_t>* sections[] = { &vdp1Vram, &vdp2Vram, &cram, &vdp2Struct, &vdp1Regs, &wramLow, &wramHigh, &vdp1Fb, &control, &sh2 };
		for(const auto* s : sections) put32(o, static_cast<uint32_t>(s->size()));
		for(const auto* s : sections) o.insert(o.end(), s->begin(), s->end());

		// v8: tracepoint events, at most 64 a reply; the rest wait for the next.
		const uint32_t events = static_cast<uint32_t>(std::min<size_t>(events_.size(), selive::EVENTS_MOST));
		put32(o, events);
		for(uint32_t i = 0; i < events; i++)
		{
			o.insert(o.end(), events_.front().begin(), events_.front().end());
			events_.pop_front();
		}
		// v9: the shadow call stacks, master then slave: none recorded.
		put32(o, 0);
		put32(o, 0);
		// v10: the host keyboard's bindings: none (a negative scancode is an unbound button).
		for(uint32_t i = 0; i < selive::KEYMAP_ENTRIES; i++) put32(o, 0xFFFFFFFFu);
		// v11: log lines, NUL-padded: the tap's own and the run's (#92).
		for(const LogLine& line : runLog().linesAfter(logRead_))
		{
			logRead_ = line.number;
			lines.push_back(line.text);
		}
		while(lines.size() > LINES_HELD) lines.pop_front();
		const uint32_t count = static_cast<uint32_t>(std::min<size_t>(lines.size(), selive::LOG_LINES_MOST));
		put32(o, count);
		for(uint32_t i = 0; i < count; i++)
		{
			char record[selive::LOG_LINE_BYTES] = {};
			std::memcpy(record, lines.front().data(), std::min<size_t>(lines.front().size(), selive::LOG_LINE_BYTES - 1));
			o.insert(o.end(), record, record + selive::LOG_LINE_BYTES);
			lines.pop_front();
		}
		// v13: sound RAM, as the 68000 addresses it (byte-addressed: no swap).
		const std::vector<uint8_t> sound = read(SOUND_RAM_AT, selive::SOUND_RAM_BYTES, "sound RAM");
		put32(o, static_cast<uint32_t>(sound.size()));
		o.insert(o.end(), sound.begin(), sound.end());
		// v14: the SCSP's slots (#319).
		put32(o, selive::SLOT_BYTES * static_cast<uint32_t>(SOUND_SLOTS));
		for(const SoundSlot& s : soundSlots())
		{
			for(int v : { s.keyOn ? 1 : 0, s.sounding ? 1 : 0, s.phase, s.pcm8 ? 1 : 0, s.loop, s.octave, s.totalLevel,
					s.directLevel, s.directPan, s.effectLevel, s.effectPan, s.attackRate, s.decay1Rate, s.decay2Rate,
					s.releaseRate, s.decayLevel })
				o.push_back(static_cast<uint8_t>(v));
			o.push_back(static_cast<uint8_t>(s.level));
			o.push_back(static_cast<uint8_t>(s.level >> 8));
			o.push_back(static_cast<uint8_t>(s.fns));
			o.push_back(static_cast<uint8_t>(s.fns >> 8));
			for(uint32_t v : { s.start, s.loopStart, s.loopEnd, s.position }) put32(o, v);
		}
		// v15: the CD block's drive (#320): current FAD, the play range's start and end FADs, and SeTypes.h's status
		// (0 idle, 1 seek, 2 read, 3 play, 4 pause, 5 scan). A range given by track and index has no FAD here: 0.
		const CdDrive drive = cdDrive();
		put32(o, drive.present ? selive::CD_BYTES : 0);
		if(drive.present)
		{
			const auto fad = [](uint32_t v) { return (v & 0x800000) ? v & 0x7FFFFF : 0u; };
			uint32_t status = selive::CD_IDLE;
			switch(drive.status)
			{
				case 0: case 4: case 8: status = selive::CD_SEEK; break;    // BUSY, SEEK, RETRY
				case 1: status = selive::CD_PAUSE; break;
				case 3: status = drive.audio ? selive::CD_PLAY : selive::CD_READ; break;
				case 5: status = selive::CD_SCAN; break;
				default: break;
			}
			put32(o, drive.fad == 0xFFFFFF ? 0 : drive.fad);
			put32(o, fad(drive.playStart));
			put32(o, fad(drive.playEnd));
			put32(o, status);     // the status byte and three reserved
		}
		// v16 savestate blocks, v17 save slots: none (se_live.h).
		for(int i = 0; i < 2; i++) put32(o, 0);
	}

	int serveSeLive(Session& session, const SeLiveOptions& options, std::ostream& log)
	{
		const std::string endpoint = options.endpoint.empty() ? seLiveDefaultEndpoint() : options.endpoint;
		SeLiveChannel channel;
		if(!channel.listen(endpoint)) { log << "SE-LIVE: " << channel.error() << std::endl; return 2; }
		log << "SE-LIVE: serving Saturn Explorer's live protocol v" << selive::VERSION << " on " << endpoint << std::endl;

		std::ofstream hashes;
		if(!options.frameHashes.empty())
		{
			hashes.open(pathFromUtf8(options.frameHashes), std::ios::binary | std::ios::trunc);
			if(!hashes) { log << "SE-LIVE: can't write " << options.frameHashes << std::endl; return 2; }
		}
		SeLiveTap tap(session);
		tap.echo = &log;
		if(options.paused) tap.pause();
		std::vector<uint8_t> in, out;
		int64_t ran = 0;
		using Clock = std::chrono::steady_clock;
		Clock::time_point due = Clock::now();
		for(;;)
		{
			if(!channel.connected())
			{
				if(channel.accept(tap.running() ? 0 : PAUSED_WAIT_MS))
				{
					in.clear();
					tap.connected();
					log << "SE-LIVE: client connected" << std::endl;
				}
			}
			if(channel.connected())
			{
				const int got = channel.receive(in, tap.running() ? 0 : PAUSED_WAIT_MS);
				if(got < 0)
				{
					tap.disconnected();
					log << "SE-LIVE: client gone (" << channel.error() << "); " << tap.requests << " requests answered" << std::endl;
				}
				else if(!in.empty())
				{
					out.clear();
					tap.take(in, out);
					if(!out.empty() && !channel.send(out.data(), out.size()))
					{
						tap.disconnected();
						log << "SE-LIVE: client gone (" << channel.error() << ")" << std::endl;
					}
				}
			}
			if(!tap.running()) continue;
			if(options.realtime)
			{
				const Clock::time_point now = Clock::now();
				if(now < due)
				{
					std::this_thread::sleep_for(std::min<Clock::duration>(due - now, std::chrono::milliseconds(1)));
					continue;
				}
				uint8_t tvstat[2] = { 0, 0 };
				try
				{
					const std::vector<uint8_t> t = readMemory(VDP2_REGS_AT + VDP2_TVSTAT, 2);
					tvstat[1] = t[1];
				}
				catch(const DebugError&) {}
				const double hz = (tvstat[1] & 1) ? PAL_HZ : NTSC_HZ;
				due += std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.0 / hz));
				// A host that fell behind doesn't run the missed frames in a burst.
				if(now - due > std::chrono::milliseconds(100)) due = now;
			}
			if(!tap.runFrame()) continue;
			ran++;
			if(hashes.is_open())
			{
				// --frame-hashes' line, and the whole state's hash after it.
				const FrameHash h = frameHash();
				char line[96];
				std::snprintf(line, sizeof(line), "%lld %08x %dx%d %08x\n", static_cast<long long>(h.frame), h.picture, h.width, h.height, h.state);
				hashes << line;
				hashes.flush();
			}
			if(options.frames >= 0 && ran >= options.frames) break;
		}
		const FrameHash h = frameHash();
		char line[96];
		std::snprintf(line, sizeof(line), "picture %08x state %08x", h.picture, h.state);
		log << "SE-LIVE: end frame " << h.frame << " " << line << "; " << tap.requests << " requests answered" << std::endl;
		return 0;
	}
}
}
