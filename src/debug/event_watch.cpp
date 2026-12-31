/**
 *    Name:         event_watch.cpp
 *    Description:  debug/event_watch.h (#8). A stuck wait is an instruction that, frame after frame, reads one address
 *                  that always gives the same value, in passes that are all alike: the CPU's registers the same at each
 *                  read and, between two reads, the same accesses and the same values written. So a loop that counts
 *                  (in a register or in memory), walks an array or sees its value change is not one.
 *                  //? A value is read from the memory as it stands, not through the SH-2's cache: a loop that reads a
 *                  //? stale cached line of an address another master writes is seen as changing, and isn't reported.
 *                  //? The 68000's and the SCU DSP's waits aren't looked at.
 *    Version:      0.1.1
 *    Created:      26-12-2026
 *    Modified:     31-12-2026 (0.1.1: the context a model is given, #8), 26-12-2026
 *    Author:       Sebastian Toyos
 */
#include "debug/event_watch.h"

#include "debug/debugger.h"
#include "debug/sh2_disasm.h"
#include "m68k/m68k.h"
#include "m68k_core/m68k_core.h"
#include "machine/machine.h"
#include "sh2/sh2.h"
#include "system_bus/system_bus.h"
#include "vdp1/vdp1.h"

#include <algorithm>
#include <cstdio>

namespace saturn
{
namespace debug
{
	namespace
	{
		using namespace saturn::machine;

		constexpr uint32_t BUS_MASK = 0x07FFFFFF;
		constexpr uint32_t ONCHIP_AT = 0xFFFFFE00;
		constexpr uint32_t CODE_AROUND = 8;     // instructions before and after the PC in a context
		// A read is the same pass of a loop as the one before when a frame has at least this many: the first has
		// nothing to compare with, the second no pass before it.
		constexpr uint32_t READS_LEAST = 3;
		// The FRT's control/status register and its input capture flag (SH7604 hardware manual 11.2, FTCSR).
		constexpr uint32_t FTCSR = 0xFFFFFE11;
		constexpr uint32_t FTCSR_ICF = 0x80;

		EventWatch* active = nullptr;

		std::string hex(uint32_t v, int digits = 8)
		{
			char text[9];
			std::snprintf(text, sizeof text, "%0*X", digits, v);
			return text;
		}

		// VDP2's registers (ST-058-R2 2): TVMD, BGON, VRSIZE, the line screen's and the back screen's tables (LCTA,
		// BKTA, ch. 7) and the rotation parameters' (RPTA, ch. 6); LNCLEN says whether the line screen shows.
		constexpr uint32_t TVMD_AT = 0x00, VRSIZE_AT = 0x06, BGON_AT = 0x20, LNCLEN_AT = 0xE8, LCTA_AT = 0xA8, BKTA_AT = 0xAC,
			RPTA_AT = 0xBC;
		constexpr uint32_t VRAM_4MBIT = 0x80000;
		constexpr uint32_t SOUND_RAM_BYTES_ = 0x80000;
		constexpr int VDP1_TABLES = 0x80000 / 0x20;

		uint16_t wordAt(const std::vector<uint8_t>& bytes, uint32_t at)
		{
			return static_cast<uint16_t>(bytes[at] << 8 | bytes[at + 1]);
		}

		uint64_t mix(uint64_t v)
		{
			v ^= v >> 30; v *= 0xBF58476D1CE4E5B9ull;
			v ^= v >> 27; v *= 0x94D049BB133111EBull;
			return v ^ (v >> 31);
		}

		struct RegisterName { const char* region; uint32_t at, width; const char* name; const char* what = nullptr; };
		// What the bits a program waits on say, for a model that would otherwise make them up (#8: asked about EDSR with
		// none of this it named a draw start register at an address that isn't one).
		constexpr const char* SF_SAYS = "bit 0 is 1 while the SMPC carries out a command: the program sets it before the "
			"command and the SMPC clears it at the end";                                     // ST-169-R1, SF
		constexpr const char* EDSR_SAYS = "the drawing's end status: bit 1 CEF is set once the draw end command of this "
			"frame's list has been fetched, bit 0 BEF says the same of the frame before";      // ST-013-R3 4.6
		constexpr const char* TVSTAT_SAYS = "the screen's status: bit 3 VBLANK is 1 in the vertical retrace, bit 2 HBLANK "
			"in the horizontal one, bit 1 ODD in an odd field";                               // ST-058-R2, TVSTAT
		constexpr const char* HIRQ_SAYS = "the CD block's flags: bit 0 CMOK (it takes a command), 1 DRDY (data to transfer), "
			"2 CSCT (a sector read), 3 BFUL (buffers full), 4 PEND (play ended), 5 DCHG (disc changed), 6 ESEL (selector done), "
			"7 EHST (host transfer done), 8 ECPY (copy done), 9 EFLS (file system done)";   // system_bus.h's CD_HIRQ_*
		constexpr const char* FTCSR_SAYS = "the free-running timer's status: bit 7 ICF input capture (a write to this SH-2's "
			"input capture area sets it, which is how one SH-2 signals the other), bit 3 OCFA and bit 2 OCFB compare match, "
			"bit 1 OVF overflow";                                                   // SH7604 hardware manual 11.2.5
		constexpr const char* CHCR_SAYS = "a DMA channel of the SH-2: bit 1 TE is set when its transfer has ended, "
			"bit 0 DE enables it";                                                  // SH7604 hardware manual 9.2.4
		// A wait on memory: what can end it (the second half is the //? at the top of this file).
		constexpr const char* MEMORY_SAYS = "It is memory, not a chip's register: its value changes only when a processor or "
			"a DMA writes it (an interrupt handler, the other SH-2); a read through an SH-2's cache can go on giving the old "
			"value after another of them wrote it.";
		// Offsets within each chip's registers: ST-169-R1 (SMPC), ST-013-R3 4 (VDP1), ST-058-R2 2 (VDP2), the SCU
		// User's Manual 3 (SCU), ST-077-R2 (SCSP), the SH7604 hardware manual (the on-chip modules, at their address)
		// and system_bus.h's CD_REG_* (the CD block).
		constexpr RegisterName REGISTERS[] = {
			{ "smpc-regs", 0x1F, 1, "COMREG" }, { "smpc-regs", 0x61, 1, "SR" }, { "smpc-regs", 0x63, 1, "SF", SF_SAYS },
			{ "smpc-regs", 0x75, 1, "PDR1" }, { "smpc-regs", 0x77, 1, "PDR2" },
			{ "vdp1-regs", 0x00, 2, "TVMR" }, { "vdp1-regs", 0x02, 2, "FBCR" }, { "vdp1-regs", 0x04, 2, "PTMR" },
			{ "vdp1-regs", 0x10, 2, "EDSR", EDSR_SAYS }, { "vdp1-regs", 0x12, 2, "LOPR" }, { "vdp1-regs", 0x14, 2, "COPR" },
			{ "vdp1-regs", 0x16, 2, "MODR" },
			{ "vdp2-regs", 0x00, 2, "TVMD" }, { "vdp2-regs", 0x02, 2, "EXTEN" }, { "vdp2-regs", 0x04, 2, "TVSTAT", TVSTAT_SAYS },
			{ "vdp2-regs", 0x06, 2, "VRSIZE" }, { "vdp2-regs", 0x08, 2, "HCNT" }, { "vdp2-regs", 0x0A, 2, "VCNT" },
			{ "scu-regs", 0x7C, 4, "DSTA" }, { "scu-regs", 0x80, 4, "PPAF" }, { "scu-regs", 0x90, 4, "T0C" },
			{ "scu-regs", 0xA0, 4, "IMS" }, { "scu-regs", 0xA4, 4, "IST" },
			{ "scsp-regs", 0x404, 2, "MIDI in" }, { "scsp-regs", 0x408, 2, "MSLC/CA" }, { "scsp-regs", 0x416, 2, "DMA control" },
			{ "scsp-regs", 0x418, 2, "TIMA" }, { "scsp-regs", 0x420, 2, "SCIPD" }, { "scsp-regs", 0x42C, 2, "MCIPD" },
			{ "cd-regs", 0x08, 2, "HIRQ", HIRQ_SAYS }, { "cd-regs", 0x0C, 2, "HIRQ mask" }, { "cd-regs", 0x18, 2, "CR1" },
			{ "cd-regs", 0x1C, 2, "CR2" }, { "cd-regs", 0x20, 2, "CR3" }, { "cd-regs", 0x24, 2, "CR4" },
			{ "sh2-onchip", 0xFFFFFE04, 1, "SCI SSR" }, { "sh2-onchip", 0xFFFFFE11, 1, "FRT FTCSR", FTCSR_SAYS },
			{ "sh2-onchip", 0xFFFFFE80, 1, "WDT WTCSR" }, { "sh2-onchip", 0xFFFFFF8C, 4, "DMAC CHCR0", CHCR_SAYS },
			{ "sh2-onchip", 0xFFFFFF9C, 4, "DMAC CHCR1", CHCR_SAYS }, { "sh2-onchip", 0xFFFFFF08, 4, "DIVU DVCR" },
		};

		struct ChipName { const char* region; const char* chip; };
		constexpr ChipName CHIPS[] = {
			{ "bios", "BIOS ROM" }, { "smpc-regs", "SMPC" }, { "backup", "backup RAM" }, { "wram-low", "work RAM low" },
			{ "sound-ram", "sound RAM" }, { "scsp-regs", "SCSP" }, { "vdp1-vram", "VDP1 VRAM" },
			{ "vdp1-framebuffer", "VDP1 framebuffer" }, { "vdp1-regs", "VDP1" }, { "vdp2-vram", "VDP2 VRAM" },
			{ "cram", "VDP2 colour RAM" }, { "vdp2-regs", "VDP2" }, { "scu-regs", "SCU" }, { "wram-high", "work RAM high" },
			{ "cd-data", "CD block" }, { "cd-regs", "CD block" }, { "sh2-address-array", "SH-2 cache" },
			{ "sh2-data-array", "SH-2 cache" }, { "sh2-onchip", "SH-2 on-chip" },
		};

		// `size` bytes at an SH-2's address, big-endian, with nothing changed (SystemBus::peekByte and the stores).
		// False where there is no such read. No walk of a VDP1 drawing and no state saved: this is asked mid-frame.
		bool peek(Sh2& c, uint32_t address, uint32_t size, uint32_t& out)
		{
			out = 0;
			uint8_t temp = c.frt.temp;
			for(uint32_t i = 0; i < size; i++)
			{
				const uint32_t a = address + i;
				uint8_t byte = 0;
				const uint32_t area = a >> 29, at = a & BUS_MASK;
				if(a >= ONCHIP_AT || area == 3 || area == 6)
				{
					if(!c.peekable(a)) return false;
					byte = c.peekByte(a, temp);
				}
				else if(area > 1) return false;
				else if(at >= 0x06000000) byte = bus.wramHigh[at % bus.wramHigh.size()];
				else if(at >= 0x00200000 && at < 0x00400000) byte = bus.wramLow[at % bus.wramLow.size()];
				else if(at < 0x00080000) byte = bus.bootRom[at % bus.bootRom.size()];
				else if(at >= 0x05A00000 && at < 0x05B00000) byte = bus.soundRam[at % bus.soundRam.size()];
				else if(at >= 0x05C00000 && at < 0x05C80000) byte = bus.vdp1Vram[at % bus.vdp1Vram.size()];
				else if(at >= 0x05E00000 && at < 0x05F00000) byte = bus.vdp2Vram[at % bus.vdp2Vram.size()];
				else if(at >= 0x05F00000 && at < 0x05F80000) byte = bus.cram[at % bus.cram.size()];
				else
				{
					const char* why = nullptr;
					if(!bus.peekByte(at, byte, why)) return false;
				}
				out = (out << 8) | byte;
			}
			return true;
		}

		// Is the instruction at `pc` a PC-relative load of `address` (a literal, which never changes)?
		bool literalLoad(Sh2& c, uint32_t pc, uint32_t address)
		{
			uint32_t op = 0;
			if(!peek(c, pc, 2, op)) return false;
			const Sh2Code code = sh2Disassemble(static_cast<uint16_t>(op), pc);
			return code.literal && code.address == address;
		}

		void registersText(std::string& out, const char* name, const Sh2& c)
		{
			// The mask said apart: a model read SR=000000F1 as the M bit.
			out += std::string(name) + ": PC=" + hex(c.pc) + " PR=" + hex(c.pr) + " SR=" + hex(c.sr) + " (interrupt mask " +
				std::to_string((c.sr >> 4) & 15) + ") GBR=" + hex(c.gbr) + " VBR=" + hex(c.vbr) + (c.halted ? " halted" : "") + (c.sleeping ? " sleeping" : "") + "\n";
			for(int i = 0; i < 16; i++)
				out += (i % 8 == 0 ? std::string(" R") + std::to_string(i) + ": " : std::string(" ")) +
					hex(static_cast<uint32_t>(c.r[i])) + (i % 8 == 7 ? "\n" : "");
		}
	}

	std::string AddressName::text() const
	{
		return (chip.empty() ? std::string("unmapped") : chip) + (name.empty() ? "" : " " + name) + " (" + hex(address) + ")";
	}

	const std::vector<std::string>& alertKinds()
	{
		static const std::vector<std::string> kinds = { "stuck-wait", "illegal-opcode", "unknown-write", "address-error", "watchdog-reset",
			"vdp1-bad-command", "vdp1-overload", "dma-vdp1-list", "vram-out-of-range", "scu-dsp-undefined", "dma-bad-transfer",
			"rom-write", "sound-ram-overrun", "cd-command-overlap", "cd-buffer-full", "unknown-command", "cpu-halted-or-asleep",
			"68k-dead", "pulse" };
		return kinds;
	}

	const char* alertModeName(AlertMode mode)
	{
		return mode == AlertMode::Off ? "off" : mode == AlertMode::Log ? "log" : "stop";
	}

	bool parseAlertMode(const std::string& text, AlertMode& mode)
	{
		for(AlertMode m : { AlertMode::Off, AlertMode::Log, AlertMode::Stop })
			if(text == alertModeName(m)) { mode = m; return true; }
		return false;
	}

	AddressName nameAddress(uint32_t address)
	{
		AddressName out;
		out.address = address;
		const uint32_t area = address >> 29;
		const bool onBus = address < ONCHIP_AT && area <= 1;
		const uint32_t at = onBus ? address & BUS_MASK : address;
		for(const Region& r : memoryMap())
		{
			if(at < r.start || at - r.start >= r.size || r.perCpu == onBus) continue;
			for(const ChipName& c : CHIPS)
				if(std::string(c.region) == r.name) out.chip = c.chip;
			out.registers = r.registers;
			uint32_t offset = r.perCpu ? at : (at - r.start) % (r.store ? r.store : 1);
			// The CD block's registers repeat every 40H; the SCSP's are decoded on the low 12 bits (scspWrite).
			if(std::string(r.name) == "scsp-regs") offset = at & 0xFFF;
			for(const RegisterName& n : REGISTERS)
				if(std::string(n.region) == r.name && offset >= n.at && offset < n.at + n.width)
				{
					out.name = n.name;
					out.what = n.what ? n.what : "";
				}
			break;
		}
		return out;
	}

	EventWatch::EventWatch(const Options& options) : options_(options)
	{
		if(options_.waitFrames < 1) throw DebugError("a stuck wait is of one frame at least");
		active = this;
		Sh2::illegalHook = +[](Sh2& c, uint16_t op, uint32_t address, uint32_t vector) {
			if(active) active->illegal(c, op, address, vector);
		};
		SystemBus::unknownWriteHook = +[](uint32_t address, int size) { if(active) active->unknownWrite(address, size); };
		Sh2::addressErrorHook = +[](Sh2& c, uint32_t address, uint32_t size) { if(active) active->addressError(c, address, size); };
		Sh2::watchdogHook = +[](Sh2& c) { if(active) active->watchdogReset(c); };
		SystemBus::alertHook = +[](const char* kind, uint32_t a, uint32_t size, const char* what) {
			if(active) active->machine(kind, a, size, what);
		};
		M68kCore::illegalHook = +[](uint32_t pc, uint16_t op) { if(active) active->illegal68k(pc, op); };
	}

	EventWatch::~EventWatch()
	{
		if(active != this) return;
		active = nullptr;
		Sh2::illegalHook = nullptr;
		SystemBus::unknownWriteHook = nullptr;
		Sh2::addressErrorHook = nullptr;
		Sh2::watchdogHook = nullptr;
		SystemBus::alertHook = nullptr;
		M68kCore::illegalHook = nullptr;
		Sh2::accessHook = nullptr;
	}

	void EventWatch::hookAccesses()
	{
		Sh2::accessHook = +[](Sh2& c, uint32_t a, uint32_t size, bool write, uint32_t value) {
			if(active) active->access(c, a, size, write, value);
		};
	}

	void EventWatch::access(Sh2& c, uint32_t address, uint32_t size, bool write, uint32_t value)
	{
		if(muted_) return;
		const int i = c.slave ? 1 : 0;
		Cpu& cpuSeen = cpus_[i];
		const uint32_t at = c.pc - 2;       // the PC is past the instruction that runs
		if(options_.context)
		{
			Access& a = recent_[recentCount_++ % RECENT];
			a.pc = at; a.address = address; a.value = value; a.cpu = static_cast<uint8_t>(i);
			a.size = static_cast<uint8_t>(size); a.write = write;
		}
		if(!write)
		{
			const int64_t now = frame_ + 1;
			Poll& p = cpuSeen.polls[(static_cast<uint64_t>(at) << 32) | address];
			if(p.frame != now)
			{
				// Not read in the frame before: its wait starts again.
				if(p.frame != now - 1) p = Poll();
				p.frame = now;
				p.reads = p.pairs = p.same = 0;
				p.changed = false;
			}
			p.size = size;
			p.reads++;
			if(p.reads >= 2 && !p.literal && !p.changed)
			{
				uint64_t pass = mix(cpuSeen.sum - p.sum) ^ mix(cpuSeen.count - p.count);
				for(int r = 0; r < 16; r++) pass = mix(pass ^ static_cast<uint32_t>(c.r[r]));
				pass = mix(pass ^ (static_cast<uint64_t>(c.pr) << 32 | c.sr));
				pass = mix(pass ^ (static_cast<uint64_t>(static_cast<uint32_t>(c.mach)) << 32 | static_cast<uint32_t>(c.macl)));
				if(p.reads >= 3)
				{
					p.pairs++;
					if(pass == p.last) { p.same++; p.signature = pass; }
				}
				p.last = pass;
				uint32_t v = 0;
				if(!peek(c, address, size, v)) p.changed = true;
				else if(!p.seen)
				{
					p.seen = true;
					p.value = v;
					p.literal = literalLoad(c, at, address);
				}
				else if(v != p.value) { p.changed = true; p.value = v; }
			}
			p.sum = cpuSeen.sum;
			p.count = cpuSeen.count;
		}
		cpuSeen.sum += mix((static_cast<uint64_t>(address) << 32 | (write ? value : 0)) + (write ? 1 : 0));
		cpuSeen.count++;
	}

	void EventWatch::illegal(Sh2& c, uint16_t opcode, uint32_t address, uint32_t vector)
	{
		if(muted_) return;
		Event e;
		e.kind = "illegal-opcode";
		e.cpu = c.slave ? "slave" : "master";
		e.pc = address;
		e.value = opcode;
		e.summary = e.cpu + ": undefined code " + hex(opcode, 4) + " at PC " + hex(address) + " (vector " + std::to_string(vector) + ")";
		raise(std::move(e), &c);
	}

	void EventWatch::unknownWrite(uint32_t address, int size)
	{
		if(muted_) return;
		Sh2* c = bus.initiator == Initiator::MASTER ? machine::cpu.get()
			: bus.initiator == Initiator::SLAVE ? machine::cpuSlave.get() : nullptr;
		Event e;
		e.kind = "unknown-write";
		e.cpu = c ? (c->slave ? "slave" : "master") : "dma";
		e.address = address;
		e.size = static_cast<uint32_t>(size);
		e.pc = c ? c->pc - 2 : 0;
		const AddressName name = nameAddress(address);
		e.chip = name.chip;
		e.reg = name.name;
		e.summary = e.cpu + ": a write of " + std::to_string(size) + " byte(s) that no device takes, at " + name.text() +
			(c ? ", PC " + hex(e.pc) : "");
		raise(std::move(e), c);
	}

	void EventWatch::addressError(Sh2& c, uint32_t address, uint32_t size)
	{
		if(muted_) return;
		Event e;
		e.kind = "address-error";
		e.cpu = c.slave ? "slave" : "master";
		e.pc = c.pc - 2;
		e.address = address;
		e.size = size;
		const AddressName name = nameAddress(address);
		e.chip = name.chip;
		e.reg = name.name;
		e.summary = e.cpu + ": address error, " + std::to_string(size) + " byte(s) at " + name.text() + ", PC " + hex(e.pc);
		raise(std::move(e), &c);
	}

	void EventWatch::watchdogReset(Sh2& c)
	{
		if(muted_) return;
		Event e;
		e.kind = "watchdog-reset";
		e.cpu = c.slave ? "slave" : "master";
		e.pc = c.pc;
		e.summary = e.cpu + ": the watchdog overflowed with RSTE set and resets the SH-2, PC " + hex(c.pc);
		raise(std::move(e), &c);
	}

	AlertMode EventWatch::mode(const std::string& kind) const
	{
		const auto at = options_.modes.find(kind);
		if(at != options_.modes.end()) return at->second;
		// A program pulses a register on purpose (Sonic 3D Blast's PRINB, 5 to 0 to 5): off until asked for.
		return kind == "pulse" ? AlertMode::Off : AlertMode::Log;
	}

	void EventWatch::illegal68k(uint32_t pc, uint16_t opcode)
	{
		if(muted_) return;
		Event e;
		e.kind = "illegal-opcode";
		e.cpu = "68000";
		e.pc = pc;
		e.value = opcode;
		e.summary = "68000: undefined code " + hex(opcode, 4) + " at PC " + hex(pc);
		raise(std::move(e), nullptr);
	}

	void EventWatch::machine(const char* kind, uint32_t address, uint32_t size, const char* what)
	{
		if(muted_) return;
		const std::string name = kind;
		if(name == "register-write") { pulse(address, size); return; }
		if(name == "dma-write") { dmaOverList(address, size, what); return; }
		Event e;
		e.kind = name;
		e.address = address;
		e.size = size;
		// Who did it: the device for what is its own doing, else whoever had the bus.
		Sh2* c = nullptr;
		if(name.rfind("vdp1-", 0) == 0) e.cpu = "vdp1";
		else if(name == "cd-buffer-full") e.cpu = "cd";
		else if(name == "scu-dsp-undefined") e.cpu = "scu-dsp";
		else if(name == "sound-ram-overrun") e.cpu = "sound";
		else
		{
			c = bus.initiator == Initiator::MASTER ? machine::cpu.get()
				: bus.initiator == Initiator::SLAVE ? machine::cpuSlave.get() : nullptr;
			e.cpu = c ? (c->slave ? "slave" : "master") : "dma";
			e.pc = c ? c->pc - 2 : 0;
		}
		e.summary = e.cpu + ": " + what;
		if(name == "sound-ram-overrun") e.summary += ", at " + hex(address) + " of sound's own";
		else if(address)
		{
			const AddressName at = nameAddress(address);
			e.chip = at.chip;
			e.reg = at.name;
			e.summary += ", at " + at.text();
		}
		if(c) e.summary += ", PC " + hex(e.pc);
		if(raisedOf_[name] >= EVENTS_OF_A_KIND) return;
		const int before = raised_;
		raise(std::move(e), c);
		if(raised_ != before) raisedOf_[name]++;
	}

	// A VDP register written and put back within one frame.
	void EventWatch::pulse(uint32_t address, uint32_t size)
	{
		if(mode("pulse") == AlertMode::Off) return;
		const bool vdp2 = address >= 0x05F80000;
		const uint32_t base = vdp2 ? 0x05F80000 : 0x05D00000;
		const std::vector<uint8_t>& now = vdp2 ? bus.vdp2Regs : bus.vdp1Regs;
		const std::vector<uint8_t>& before = held_[vdp2];
		if(before.size() != now.size()) return;   // the first frame: nothing to go back to
		for(uint32_t at = (address - base) & ~1u; at < address - base + size && at + 1 < now.size(); at += 2)
		{
			if(wordAt(now, at) != wordAt(before, at)) { written_[base + at] = true; continue; }
			const auto changed = written_.find(base + at);
			if(changed == written_.end() || !changed->second) continue;
			changed->second = false;
			Sh2* c = bus.initiator == Initiator::SLAVE ? machine::cpuSlave.get() : machine::cpu.get();
			Event e;
			e.kind = "pulse";
			e.cpu = c && c->slave ? "slave" : "master";
			e.pc = c ? c->pc - 2 : 0;
			e.address = base + at;
			const AddressName named = nameAddress(e.address);
			e.chip = named.chip;
			e.reg = named.name;
			e.summary = e.cpu + ": " + named.text() + " written and put back within a frame, PC " + hex(e.pc);
			raise(std::move(e), c);
		}
	}

	// A DMA into the tables a drawing in progress has still to read: the list followed from where the walk is, by
	// CMDCTRL's jumps (ST-013-R3 3), to its end.
	//? Only the command tables: not the characters and Gouraud tables they name.
	void EventWatch::dmaOverList(uint32_t address, uint32_t size, const char* by)
	{
		if(mode("dma-vdp1-list") == AlertMode::Off || !vdp1 || !vdp1->_activeDraw || size == 0) return;
		const std::vector<uint8_t>& vram = bus.vdp1Vram;
		const uint32_t first = address - 0x05C00000, end = first + size;
		uint32_t at = vdp1->_drawAddr & 0x7FFFF;
		int32_t back = vdp1->_drawReturn;
		for(int n = 0; n < VDP1_TABLES && at + 0x20 <= vram.size(); n++)
		{
			const uint16_t ctrl = wordAt(vram, at);
			if(first < at + 0x20 && end > at)
			{
				Event e;
				e.kind = "dma-vdp1-list";
				e.cpu = "dma";
				e.address = 0x05C00000 + at;
				e.size = size;
				e.summary = std::string("a ") + by + " writes " + std::to_string(size) + " bytes at " + nameAddress(address).text() +
					" over a VDP1 command table the drawing in progress has still to read, " + hex(0x05C00000 + at);
				e.chip = "VDP1 VRAM";
				raise(std::move(e), nullptr);
				return;
			}
			if(ctrl & 0x8000) return;
			const uint32_t link = (wordAt(vram, at + 2) * 8u) & 0x7FFFF;
			switch((ctrl >> 12) & 3)
			{
				case 0: at += 0x20; break;
				case 1: at = link; break;
				case 2: if(back < 0) back = static_cast<int32_t>(at + 0x20); at = link; break;
				default: if(back >= 0) { at = static_cast<uint32_t>(back); back = -1; } else at += 0x20; break;
			}
		}
	}

	void EventWatch::frameState()
	{
		const auto raiseFor = [this](const char* kind, const char* cpu, Sh2* c, uint32_t address, const std::string& what)
		{
			Event e;
			e.kind = kind;
			e.cpu = cpu;
			e.pc = c ? c->pc : 0;
			e.address = address;
			e.summary = std::string(cpu) + ": " + what;
			raise(std::move(e), c);
		};
		// An SH-2 stopped for good, or asleep for the stuck wait's frames with not one access: no interrupt came.
		for(int i = 0; i < 2; i++)
		{
			Sh2* c = i ? machine::cpuSlave.get() : machine::cpu.get();
			if(!c || (i && !bus.smpcSlaveOn)) continue;
			Cpu& seen = cpus_[i];
			seen.asleep = c->sleeping && seen.count == seen.countAtFrame ? seen.asleep + 1 : 0;
			seen.countAtFrame = seen.count;
			const char* who = i ? "slave" : "master";
			if(c->halted) raiseFor("cpu-halted-or-asleep", who, c, 0, "the SH-2 is halted, PC " + hex(c->pc));
			else if(seen.asleep == options_.waitFrames)
				raiseFor("cpu-halted-or-asleep", who, c, 0, "asleep for " + std::to_string(options_.waitFrames) + " frames with no interrupt, PC " + hex(c->pc));
		}
		// The sound 68000 stopped or run off its RAM.
		if(bus.smpcSoundOn && machine::m68k && machine::m68k->cpu)
		{
			const uint32_t pc = machine::m68k->cpu->regs.pc & 0xFFFFFF;
			if(machine::m68k->halted) raiseFor("68k-dead", "68000", nullptr, 0, "halted by a double bus fault, PC " + hex(pc));
			else if(pc >= SOUND_RAM_BYTES_) raiseFor("68k-dead", "68000", nullptr, 0, "runs outside sound RAM, PC " + hex(pc));
		}
		else if(machine::m68kDied) raiseFor("68k-dead", "68000", nullptr, 0, "the emulator's 68000 failed and was let go");
		// The tables the VDP2 reads by an address of their own, past a 4 Mbit VRAM (VRSIZE's bit 15 at 0): with the
		// display on. Planes, characters and coefficients get theirs from data, fetch by fetch, and aren't looked at.
		const std::vector<uint8_t>& regs = bus.vdp2Regs;
		if((wordAt(regs, TVMD_AT) & 0x8000) && !(wordAt(regs, VRSIZE_AT) & 0x8000))
		{
			const auto table = [&](uint32_t reg, const char* what)
			{
				const uint32_t at = ((wordAt(regs, reg) & 7u) << 16 | wordAt(regs, reg + 2)) * 2u;
				if(at >= VRAM_4MBIT) raiseFor("vram-out-of-range", "vdp2", nullptr, 0x05E00000 + at,
					std::string(what) + " starts past the 4 Mbit VRAM, at " + hex(0x05E00000 + at));
			};
			table(BKTA_AT, "the back screen's table");
			if(wordAt(regs, LNCLEN_AT)) table(LCTA_AT, "the line screen's table");
			if(wordAt(regs, BGON_AT) & 0x0030) table(RPTA_AT, "the rotation parameters' table");
		}
		held_[0] = bus.vdp1Regs;
		held_[1] = bus.vdp2Regs;
		written_.clear();
	}

	void EventWatch::breakpoint(Sh2& c, int id)
	{
		if(muted_) return;
		Event e;
		e.kind = "breakpoint";
		e.cpu = c.slave ? "slave" : "master";
		e.pc = c.pc;
		e.summary = e.cpu + ": breakpoint " + std::to_string(id) + " at PC " + hex(c.pc);
		raise(std::move(e), &c);
		deliver();
	}

	// One event for each kind, CPU, PC and address of a power-on.
	void EventWatch::raise(Event event, Sh2* c)
	{
		if(mode(event.kind) == AlertMode::Off) return;
		if(events_.size() + pending_.size() >= EVENTS_MOST) return;
		if(!told_.emplace(event.kind, c ? c->slave : 2, event.pc, event.address).second) return;
		event.number = ++raised_;
		event.frame = frame_ + 1;
		if(options_.context || mode(event.kind) == AlertMode::Stop) gather(event, c);
		pending_.push_back(std::move(event));
	}

	void EventWatch::gather(Event& event, Sh2* c)
	{
		std::string out = "Sega Saturn emulator event: " + event.kind + "\nframe " + std::to_string(event.frame) + ", " +
			event.summary + "\n";
		if(event.kind == "stuck-wait")
		{
			const AddressName name = nameAddress(event.address);
			if(!name.what.empty())
			{
				// The bits worked out: told that SF's bit 0 is 1 while a command runs, a model said it was 1 of a 00 read.
				std::string set;
				for(int bit = static_cast<int>(event.size * 8) - 1; bit >= 0; bit--)
					if(event.value >> bit & 1) set += (set.empty() ? "" : ", ") + std::to_string(bit);
				out += name.chip + " " + name.name + ": " + name.what + ".\nBits that are 1 in the value read, " +
					hex(event.value, event.size * 2) + ": " + (set.empty() ? "none" : set) + ".\n";
			}
			else if(name.chip.rfind("work RAM", 0) == 0) out += std::string(MEMORY_SAYS) + "\n";
		}
		out += "\nRegisters:\n";
		if(machine::cpu) registersText(out, "master SH-2", *machine::cpu);
		// A slave that is off keeps its reset registers, which a model takes for a slave that hung.
		if(machine::cpuSlave)
		{
			if(bus.smpcSlaveOn) registersText(out, "slave SH-2", *machine::cpuSlave);
			else out += "slave SH-2: off\n";
		}
		if(c)
		{
			out += std::string("\nLast PCs of the ") + event.cpu + ", oldest first:";
			for(uint32_t pc : pcHistory(c->slave ? debug::Cpu::Slave : debug::Cpu::Master)) out += " " + hex(pc);
			out += "\n";
			if(options_.code)
			{
				out += "\nInstructions around PC " + hex(event.pc) + " (address, code, instruction):\n";
				for(uint32_t at = event.pc - CODE_AROUND * 2; at != event.pc + (CODE_AROUND + 1) * 2; at += 2)
				{
					uint32_t op = 0;
					if(peek(*c, at, 2, op))
						out += std::string(at == event.pc ? "> " : "  ") + hex(at) + " " + hex(op, 4) + " " +
							sh2Disassemble(static_cast<uint16_t>(op), at).text + "\n";
				}
			}
		}
		// The ring's size said, and its repeats folded: a model took its 64 entries for all the reads of 300 frames.
		const size_t held = static_cast<size_t>(std::min<uint64_t>(recentCount_, RECENT));
		if(!held) out += "\nThe SH-2s' data accesses were not recorded.\n";
		else
		{
			out += "\nLast data accesses of the SH-2s kept, " + std::to_string(held) + ", oldest first (older ones are not kept, so "
				"their number says nothing of how often; cpu, PC, read or write, bytes, chip, register, address, value written; "
				"xN: N in a row):\n";
			std::string line;
			int times = 0;
			const auto flush = [&out, &line, &times] {
				if(times) out += line + (times > 1 ? " x" + std::to_string(times) : std::string()) + "\n";
			};
			for(size_t k = 0; k < held; k++)
			{
				const Access& a = recent_[(recentCount_ - held + k) % RECENT];
				std::string next = std::string(a.cpu ? "slave " : "master ") + hex(a.pc) + (a.write ? " W " : " R ") + std::to_string(a.size) +
					" " + nameAddress(a.address).text() + (a.write ? " = " + hex(a.value, a.size * 2) : "");
				if(times && next == line) { times++; continue; }
				flush();
				line = std::move(next);
				times = 1;
			}
			flush();
		}
		if(!options_.code) out += "\nThe program's instructions are not included.\n";
		event.context = std::move(out);
	}

	void EventWatch::deliver()
	{
		std::vector<Event> due;
		due.swap(pending_);
		for(Event& e : due)
		{
			if(options_.screenshot || mode(e.kind) == AlertMode::Stop)
			{
				// Composed with the composing thread's frame done; refused inside a held frame, and then there is none.
				try
				{
					std::string error;
					if(finishFrames(error)) e.png = screenshot().png;
				}
				catch(const std::exception&) {}
			}
			events_.push_back(e);
			if(mode(e.kind) == AlertMode::Stop) stopDue_ = e.number;
			if(onEvent) onEvent(events_.back());
		}
	}

	void EventWatch::frameEnd(int64_t frame)
	{
		if(muted_) return;
		// A state loaded or a step back: the frames don't follow, and no wait goes over the gap.
		if(frame != frame_ + 1) for(Cpu& c : cpus_) c.polls.clear();
		const int64_t now = frame_ + 1;
		for(int i = 0; i < 2; i++)
		{
			Cpu& seen = cpus_[i];
			struct Found { uint32_t pc, address, size, value; };
			std::vector<Found> found;
			// What isn't read in a frame goes, so the table is bounded by a frame's reads.
			for(auto it = seen.polls.begin(); it != seen.polls.end();)
			{
				Poll& p = it->second;
				if(p.frame != now) { it = seen.polls.erase(it); continue; }
				const bool still = p.reads >= READS_LEAST && !p.literal && !p.changed && p.same * 2 > p.pairs;
				if(!still) p.still = 0;
				else
				{
					p.still = p.signature == p.held ? p.still + 1 : 1;
					p.held = p.signature;
				}
				if(p.still == options_.waitFrames)
					found.push_back({ static_cast<uint32_t>(it->first >> 32), static_cast<uint32_t>(it->first), p.size, p.value });
				++it;
			}
			Sh2* c = i ? machine::cpuSlave.get() : machine::cpu.get();
			if(found.empty() || !c) continue;
			// The slave SH-2 reading its own FTCSR with ICF clear waits for work: a word write to the slave's input capture
			// area sets it (system_bus.cpp, _mmioWriteDevice), and programs park the slave there on purpose. The interrupt
			// mask changes nothing: the loop reads the flag. The whole loop is left out, whatever else it reads.
			if(i && std::any_of(found.begin(), found.end(), [](const Found& f) {
				return f.address == FTCSR && f.size == 1 && !(f.value & FTCSR_ICF); })) continue;
			// One event for the loop: a register before memory, then the lowest address; the rest are listed with it.
			std::sort(found.begin(), found.end(), [](const Found& a, const Found& b) {
				const bool ra = nameAddress(a.address).registers, rb = nameAddress(b.address).registers;
				if(ra != rb) return ra;
				return a.address != b.address ? a.address < b.address : a.pc < b.pc;
			});
			const Found& f = found.front();
			const AddressName name = nameAddress(f.address);
			Event e;
			e.kind = "stuck-wait";
			e.cpu = i ? "slave" : "master";
			e.pc = f.pc;
			e.address = f.address;
			e.size = f.size;
			e.value = f.value;
			e.chip = name.chip;
			e.reg = name.name;
			e.summary = e.cpu + " waits on " + name.text() + ": it has read " + hex(e.value, e.size * 2) + " at PC " + hex(f.pc) +
				" for " + std::to_string(options_.waitFrames) + " frames";
			std::string also;
			for(size_t k = 1; k < found.size() && k < 4; k++) also += (also.empty() ? "" : ", ") + nameAddress(found[k].address).text();
			if(!also.empty()) e.summary += "; the same loop reads " + also;
			const int64_t before = frame_;
			frame_ = frame - 1;       // raise() names the frame that just ran
			raise(std::move(e), c);
			frame_ = before;
		}
		frame_ = frame - 1;       // raise() names the frame that just ran
		frameState();
		frame_ = frame;
		deliver();
	}

	void EventWatch::mute(bool muted)
	{
		if(muted == muted_) return;
		muted_ = muted;
		if(muted) for(Cpu& c : cpus_) c.polls.clear();
	}

	void EventWatch::reset()
	{
		for(Cpu& c : cpus_) c = Cpu();
		recentCount_ = 0;
		frame_ = 0;
		raised_ = 0;
		stopDue_ = 0;
		told_.clear();
		written_.clear();
		raisedOf_.clear();
		for(std::vector<uint8_t>& regs : held_) regs.clear();
		events_.clear();
		pending_.clear();
	}
}
}
