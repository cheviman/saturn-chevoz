/**
 *    Name:         debugger.h
 *    Description:  The debugging core (#11): the calls of the debugging contract (docs/debug-contract.md, #6) that
 *                  every face makes, the MCP first and then Saturn Explorer's tap (#152) and the window's development
 *                  layer (#266): load, run, pause, resume, step a frame, read and write memory, the SH-2s' registers
 *                  and the screenshot.
 *    Version:      0.1.0
 *    Created:      04-12-2026
 *    Modified:     09-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "machine/machine.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

// Two parts. The free calls observe (and write) the machine as it stands between two frames, whoever runs its loop:
// the window's core thread can make them as well as a Session. Session is for a face with no loop of its own: it
// loads and powers on the machine and runs its frames.
//
// Observing never changes the machine (the contract, section 1). Memory is read from the chips' stores, not through
// the bus: a read the SH-2 makes can move a chip (the CD block's data port, a flag a read arms) and charge waits.
// A register is read as a program would read it at this point (#449): computed bits (VDP2's TVSTAT among them) are
// made, and what that read consumes or clears is put back after (SystemBus::peekByte). The SH-2s' cache arrays and
// on-chip modules are each CPU's own (the `cpu` argument; Sh2::peekByte), and the CD block's registers are served
// with the same rule. What has no read without effect is refused with the reason, never made up: the CD block board's
// (#465) data port and CR4.
// Work RAM is read as the memory holds it: a line an SH-2's cache still has from before a DMA is not shown.
namespace saturn
{
namespace debug
{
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

	// The ring of PCs each SH-2 keeps in a Session (Sh2::histPc, 16 of them), oldest first: how it got where it is.
	// Zeros until that many instructions ran.
	constexpr size_t PC_HISTORY = 16;
	std::array<uint32_t, PC_HISTORY> pcHistory(Cpu cpu);

	struct Screenshot
	{
		int width = 0, height = 0;
		bool displayOff = false;        // TVMD's DISP 0: the frame is the blanking's colour (#249)
		std::vector<uint8_t> png;       // the bytes --png writes for this frame
	};
	// The frame composed from the chips as they stand, as the headless's --png composes it. Composing writes into the
	// chips' output buffers, so the machine is saved and put back around it (saveState, loadState). Throws DebugError.
	Screenshot screenshot();

	struct LoadOptions
	{
		std::string bios;       // the BIOS file
		// What to run: a game folder, a disc folder, .cue, .chd or a loose image; or a program just built, an ELF or a
		// bare binary with `address` (#448), put on a disc of its own (debug/program.h). "" leaves the tray empty.
		std::string disc;
		std::string ip;         // a program's IP.BIN, when none is beside it
		bool hasAddress = false;    // `disc` is a bare binary
		uint32_t address = 0;       // where it is loaded and starts
		std::string cart;       // --cart's names (machine::CART_OPTIONS); "" is the one the disc asks for
	};

	struct DiscInfo
	{
		std::string title, product;     // IP.BIN's; "" without a disc
		std::string cartridge;          // the cartridge in the slot; "" when empty
	};

	// The machine run by calls. One per process, as the machine (machine.h).
	class Session
	{
	public:
		// Powers on (again, #332) with this BIOS and disc or program, as chevoz_headless does, paused before the first
		// frame. A program's disc is made in memory: the BIOS reads and starts it as any disc.
		// Throws DebugError; the session is then not loaded.
		DiscInfo load(const LoadOptions& options);
		bool loaded() const { return loaded_; }
		bool paused() const { return paused_; }
		// Frames run since the power-on.
		int64_t frame() const;
		void pause();
		void resume();
		// Runs `frames` frames now and leaves the session paused. Step a frame is run(1). Throws DebugError.
		void run(int64_t frames);
		// For the face's loop between its own messages: runs one frame when loaded and not paused. True when it ran.
		// Throws DebugError.
		bool advance();
		// Why the machine can't run on, "" while it can: a chip threw in a frame. Only a load clears it.
		const std::string& fault() const { return fault_; }
		const DiscInfo& disc() const { return disc_; }

	private:
		void requireLoaded() const;
		void oneFrame();

		bool loaded_ = false;
		bool paused_ = true;
		std::string fault_;
		DiscInfo disc_;
	};
}
}
