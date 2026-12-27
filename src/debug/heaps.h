/**
 *    Name:         heaps.h
 *    Description:  A program's heaps, seen from outside it (#263): read by its ELF's symbols and the allocator's
 *                  layout, which Janus states in mm/mm_layout.h, and each live block's caller, taken where the
 *                  SH-2 enters and leaves an allocator. Nothing is written and no bus access is made, so a run with
 *                  the reader is the run without it.
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "machine/machine.h"

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace saturn
{
class WriteRecord;

namespace debug
{
	class Symbols;

	// mm_stats_type_t's heaps but Janus's own, which has no blocks since cheviman/saturn-fullset#1025: high work
	// RAM's (malloc), low work RAM's and the RAM cartridge's.
	constexpr int HEAPS = 3;
	const char* heapName(int heap);      // "high", "low", "cart"

	// Where the reader looks: taken from the ELF (heapLayout), or given by a test.
	struct HeapLayout
	{
		struct Allocator
		{
			std::string name;
			uint32_t address = 0;
			int outArg = -1;                 // the argument that receives the block; -1: the function returns it
			// The function's first bytes as the ELF has them: an entry counts only when the machine holds them, so
			// what ran there before the program was loaded (the BIOS uses high work RAM) is not an allocation.
			std::vector<uint8_t> code;
		};
		struct Function
		{
			uint32_t address = 0;
			uint32_t size = 0;
			std::string name;
		};
		std::array<uint32_t, HEAPS> handleAt{};    // each heap's tlsf_t variable; 0: the program doesn't have it
		std::vector<Allocator> allocators;
		std::vector<Function> functions;           // by address, to name a caller
	};

	// The ELF's heaps. Throws DebugError: no __mm_layout_version (an ELF of a Janus before the contract), another
	// version than the one chevoz was built with, or no heap at all.
	HeapLayout heapLayout(const Symbols& symbols);

	struct HeapBlock
	{
		uint32_t address = 0;    // what the allocation returned
		uint32_t size = 0;       // TLSF's block size, mm_stats' size
		bool used = false;
	};
	struct HeapReading
	{
		bool present = false;    // the heap is made and its blocks end as a heap's do
		uint64_t used = 0, free = 0, largestFree = 0;
		uint32_t usedBlocks = 0, freeBlocks = 0;
		std::vector<HeapBlock> blocks;
	};
	// The heap as the memory holds it now. Changes nothing. Not present: not the program's ELF in memory, the heap
	// not made, or a chain of blocks that leaves memory.
	HeapReading readHeap(const HeapLayout& layout, int heap);

	struct LiveBlock
	{
		int heap = 0;
		uint32_t address = 0, size = 0;
		int64_t frame = 0;       // the frame it was asked in; 0: before the reader was watching
		uint32_t pc = 0;         // the caller's instruction; 0 when not seen
		std::string caller;      // the function it is in; "" when not seen
	};

	// Watches a run: each allocator's entry and return through machine::frameObserver (who asked for what), and each
	// frame's figures (sample). Several may watch (the window's panel and its MCP).
	class HeapTracker : public machine::FrameHooks
	{
	public:
		explicit HeapTracker(HeapLayout layout);
		~HeapTracker() override;
		HeapTracker(const HeapTracker&) = delete;
		HeapTracker& operator=(const HeapTracker&) = delete;

		// Puts a write record on the bus when it has none, for Frame::soundRam: from here on, and gone with the last
		// tracker that asked. It only observes the bus's writes.
		void watchSoundRam();

		void sh2Before(Sh2& c) override;
		void sh2After(Sh2&, bool) override {}
		void lineBegun(int32_t) override {}

		struct Frame
		{
			int64_t frame = 0;
			std::array<bool, HEAPS> present{};
			std::array<uint64_t, HEAPS> used{}, free{}, largestFree{};
			std::array<uint32_t, HEAPS> usedBlocks{}, freeBlocks{};
			// The bytes of VDP1 VRAM, VDP2 VRAM and colour RAM the chips read, by debug::vramMap (#262); -1: not asked.
			std::array<int64_t, 3> video{ -1, -1, -1 };
			// The bytes of sound RAM written since the bus's write record began (#321), by either 68000, SH-2 or DMA:
			// what is in use, as far as anyone can see from outside the program. -1: no record.
			//? What the SCSP's DSP writes in its ring is not recorded (system_bus/write_record.h).
			int64_t soundRam = -1;
		};
		// After a frame has ended: its figures, kept in frames(); the same frame again takes the last row's place.
		// `video`: the video memories too, which saves and restores the machine for each (debug/video.h).
		const Frame& sample(int64_t frame, bool video = false);
		const std::vector<Frame>& frames() const { return frames_; }
		// Drops the rows: for a reader that takes them as they come and runs for as long as the game does.
		void forgetFrames() { frames_.clear(); }
		// The blocks in use now, each with its caller.
		std::vector<LiveBlock> live() const;
		// The run's record: the frames' figures from `from` on and the live blocks, as JSON.
		std::string json(size_t from = 0) const;
		const HeapLayout& layout() const { return layout_; }

	private:
		struct Pending
		{
			uint32_t returnPc = 0, sp = 0, outAt = 0;
			bool out = false;
		};
		struct Asked
		{
			int64_t frame = 0;
			uint32_t pc = 0;
		};
		std::string functionAt(uint32_t pc) const;

		HeapLayout layout_;
		std::vector<Pending> pending_[2];          // master, slave
		std::map<uint32_t, Asked> asked_;          // by the block's address
		std::vector<Frame> frames_;
		std::shared_ptr<WriteRecord> record_;      // the trackers', shared; null: not asked
	};
}
}
