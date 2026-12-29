/**
 *    Name:         heaps.cpp
 *    Description:  debug/heaps.h (#263): Janus's heaps read by mm/mm_layout.h, and each block's caller.
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */
#include "debug/heaps.h"

#include "debug/debugger.h"
#include "debug/symbols.h"
#include "debug/video.h"
#include "machine/json.h"
#include "system_bus/write_record.h"

#include "mm_layout.h"

#include <cstddef>
#include <algorithm>
#include <cstdio>

namespace saturn
{
namespace debug
{
	namespace
	{
		// The bus's address of an SH-2 address: the cached and the cache-through one are the same bytes.
		constexpr uint32_t BUS_MASK = 0x07FFFFFF;
		// The bytes of an allocator compared with the ELF's.
		constexpr size_t CODE_CHECKED = 16;
		// No heap has more blocks: 32 Mbit of cartridge and both work RAMs in blocks of 16 bytes are fewer.
		constexpr size_t BLOCKS_MAX = 1 << 20;
		// Allocators entered and not yet left, per SH-2: nested calls and interrupts that allocate. More than this is
		// entries whose return never came (a longjmp); the oldest goes.
		constexpr size_t PENDING_MAX = 64;

		// One byte as the memory holds it, from the bus's own page: no access is made.
		bool peek(uint32_t address, uint8_t& byte)
		{
			const uint32_t at = address & BUS_MASK;
			const Page& page = machine::bus.pages[at >> 16];
			if(!page.buf) return false;
			byte = page.buf[at & page.mask];
			return true;
		}

		bool peek32(uint32_t address, uint32_t& word)
		{
			word = 0;
			for(uint32_t i = 0; i < 4; i++)
			{
				uint8_t byte = 0;
				if(!peek(address + i, byte)) return false;
				word = (word << 8) | byte;
			}
			return true;
		}

		bool holds(uint32_t address, const std::vector<uint8_t>& code)
		{
			if(code.empty()) return false;
			for(size_t i = 0; i < code.size(); i++)
			{
				uint8_t byte = 0;
				if(!peek(address + static_cast<uint32_t>(i), byte) || byte != code[i]) return false;
			}
			return true;
		}

		// Whether the program is in memory: one of its allocators is there as the ELF has it.
		bool programThere(const HeapLayout& layout)
		{
			for(const HeapLayout::Allocator& a : layout.allocators)
				if(holds(a.address, a.code)) return true;
			return false;
		}

		const char* const VIDEO_MEMORIES[3] = { "vdp1-vram", "vdp2-vram", "cram" };
		const char* const VIDEO_NAMES[3] = { "vdp1Vram", "vdp2Vram", "cram" };

		// The bytes of a memory in its map's ranges: in address order, and two readers of a byte give two ranges.
		int64_t bytesRead(const std::vector<VramRegion>& regions)
		{
			int64_t bytes = 0;
			uint32_t reached = 0;
			for(const VramRegion& r : regions)
			{
				const uint32_t from = std::max(r.start, reached);
				if(r.end > from) bytes += r.end - from;
				reached = std::max(reached, r.end);
			}
			return bytes;
		}

		bool findSymbol(const Symbols& symbols, const char* name, Symbols::Symbol& out)
		{
			try { out = symbols.symbol(name); return true; }
			catch(const DebugError&) { return false; }
		}
	}

	const char* heapName(int heap)
	{
		static const char* const names[HEAPS] = { "high", "low", "cart" };
		return heap >= 0 && heap < HEAPS ? names[heap] : "?";
	}

	HeapLayout heapLayout(const Symbols& symbols)
	{
		const std::string file = symbols.file().u8string();
		Symbols::Symbol symbol;
		if(!findSymbol(symbols, MM_LAYOUT_VERSION_SYMBOL, symbol))
			throw DebugError(file + ": no " MM_LAYOUT_VERSION_SYMBOL ": built with a Janus before the heaps' layout was a contract (mm/mm_layout.h)");
		if(symbol.address != MM_LAYOUT_VERSION)
			throw DebugError(file + ": its heaps' layout is version " + std::to_string(symbol.address) + ", this chevoz reads version "
				+ std::to_string(MM_LAYOUT_VERSION));

		HeapLayout layout;
		const char* const handles[HEAPS] = { MM_LAYOUT_SYMBOL_USER, MM_LAYOUT_SYMBOL_LWRAM, MM_LAYOUT_SYMBOL_DRAM_CART };
		bool any = false;
		for(int heap = 0; heap < HEAPS; heap++)
			if(findSymbol(symbols, handles[heap], symbol))
			{
				layout.handleAt[heap] = symbol.address;
				any = true;
			}
		if(!any) throw DebugError(file + ": no heap: the program allocates from none of Janus's");

		const struct { const char* name; int outArg; } names[] = {
#define CHEVOZ_ALLOCATOR(name, out) { name, out },
			MM_LAYOUT_ALLOCATORS(CHEVOZ_ALLOCATOR)
#undef CHEVOZ_ALLOCATOR
		};
		for(const auto& n : names)
			if(findSymbol(symbols, n.name, symbol))
			{
				HeapLayout::Allocator a;
				a.name = n.name;
				a.address = symbol.address;
				a.outArg = n.outArg;
				a.code = symbols.loadedBytes(symbol.address, CODE_CHECKED);
				if(!a.code.empty()) layout.allocators.push_back(std::move(a));
			}
		if(layout.allocators.empty()) throw DebugError(file + ": no allocator's code in its loadable segments");

		for(const Symbols::Symbol& f : symbols.functions())
			layout.functions.push_back(HeapLayout::Function{ f.address, f.size, f.name });
		return layout;
	}

	HeapReading readHeap(const HeapLayout& layout, int heap)
	{
		HeapReading out;
		if(heap < 0 || heap >= HEAPS || !layout.handleAt[heap] || !programThere(layout)) return out;
		uint32_t control = 0;
		if(!peek32(layout.handleAt[heap], control) || control == 0 || (control & 3)) return out;

		uint32_t at = control + static_cast<uint32_t>(MM_LAYOUT_TLSF_CONTROL_SIZE);
		for(size_t n = 0; n < BLOCKS_MAX; n++)
		{
			uint32_t word = 0;
			if(!peek32(at, word)) return HeapReading();
			const uint32_t size = word & ~static_cast<uint32_t>(MM_LAYOUT_BLOCK_FLAG_BITS);
			if(size == 0)
			{
				out.present = !out.blocks.empty();
				return out;
			}
			HeapBlock block;
			block.address = at + MM_LAYOUT_WORD;
			block.size = size;
			block.used = (word & MM_LAYOUT_BLOCK_FREE_BIT) == 0;
			// The next size word, past this block's bytes; a size that goes past the bus is no heap.
			if(size > BUS_MASK) return HeapReading();
			at += MM_LAYOUT_WORD + size;
			if(block.used)
			{
				out.used += size;
				out.usedBlocks++;
			}
			else
			{
				out.free += size;
				out.freeBlocks++;
				out.largestFree = std::max<uint64_t>(out.largestFree, size);
			}
			out.blocks.push_back(block);
		}
		return HeapReading();
	}

	namespace
	{
		std::vector<HeapTracker*> watching;
		// The machine has one observer: this one hands each instruction to every tracker.
		struct Each : machine::FrameHooks
		{
			void sh2Before(Sh2& c) override { for(HeapTracker* t : watching) t->sh2Before(c); }
			void sh2After(Sh2&, bool) override {}
			void lineBegun(int32_t) override {}
		} each;
		std::weak_ptr<WriteRecord> shared;
	}

	HeapTracker::HeapTracker(HeapLayout layout) : layout_(std::move(layout))
	{
		std::sort(layout_.functions.begin(), layout_.functions.end(),
			[](const HeapLayout::Function& a, const HeapLayout::Function& b) { return a.address < b.address; });
		watching.push_back(this);
		machine::frameObserver = &each;
	}

	HeapTracker::~HeapTracker()
	{
		watching.erase(std::remove(watching.begin(), watching.end(), this), watching.end());
		if(watching.empty()) machine::frameObserver = nullptr;
		if(record_ && record_.use_count() == 1 && machine::bus.writeRecord == record_.get()) machine::bus.recordWrites(nullptr);
	}

	void HeapTracker::watchSoundRam()
	{
		if(!record_) record_ = shared.lock();
		if(!record_)
		{
			record_ = std::make_shared<WriteRecord>();
			shared = record_;
		}
		if(!machine::bus.writeRecord) machine::bus.recordWrites(record_.get());
	}

	std::string HeapTracker::functionAt(uint32_t pc) const
	{
		const uint32_t at = pc & BUS_MASK;
		auto after = std::upper_bound(layout_.functions.begin(), layout_.functions.end(), at,
			[](uint32_t a, const HeapLayout::Function& f) { return a < (f.address & BUS_MASK); });
		if(after == layout_.functions.begin()) return "";
		const HeapLayout::Function& f = *std::prev(after);
		// A function with no size (assembly) reaches to the next one.
		if(f.size && at >= (f.address & BUS_MASK) + f.size) return "";
		return !f.name.empty() && f.name[0] == '_' ? f.name.substr(1) : f.name;
	}

	void HeapTracker::sh2Before(Sh2& c)
	{
		std::vector<Pending>& pending = pending_[c.slave ? 1 : 0];
		const uint32_t pc = static_cast<uint32_t>(c.pc) & BUS_MASK;

		// A return: where an entry's PR pointed, with the stack back where it was.
		if(!pending.empty())
		{
			const uint32_t sp = static_cast<uint32_t>(c.r[15]);
			Pending found;
			bool returned = false;
			for(size_t i = pending.size(); i-- > 0; )
				if((pending[i].returnPc & BUS_MASK) == pc && pending[i].sp == sp)
				{
					// The outermost of the calls that share a return (tail calls) is the one that counts for its argument.
					found = pending[i];
					returned = true;
					pending.erase(pending.begin() + static_cast<std::ptrdiff_t>(i));
				}
			if(returned)
			{
				uint32_t block = static_cast<uint32_t>(c.r[0]);
				if(found.out && (block != 0 || !peek32(found.outAt, block))) block = 0;   // posix_memalign: 0 is success
				// PR is past the call's delay slot: two instructions back is the call.
				if(block != 0) asked_[block & BUS_MASK] = Asked{ machine::framesEmulated + 1, found.returnPc - 4 };
			}
		}

		for(const HeapLayout::Allocator& a : layout_.allocators)
			if((a.address & BUS_MASK) == pc)
			{
				if(!holds(a.address, a.code)) break;
				if(pending.size() >= PENDING_MAX) pending.erase(pending.begin());
				Pending p;
				p.returnPc = static_cast<uint32_t>(c.pr);
				p.sp = static_cast<uint32_t>(c.r[15]);
				p.out = a.outArg >= 0;
				if(p.out) p.outAt = static_cast<uint32_t>(c.r[4 + a.outArg]);
				pending.push_back(p);
				break;
			}
	}

	const HeapTracker::Frame& HeapTracker::sample(int64_t frame, bool video)
	{
		Frame f;
		f.frame = frame;
		for(int heap = 0; heap < HEAPS; heap++)
		{
			const HeapReading r = readHeap(layout_, heap);
			f.present[heap] = r.present;
			f.used[heap] = r.used;
			f.free[heap] = r.free;
			f.largestFree[heap] = r.largestFree;
			f.usedBlocks[heap] = r.usedBlocks;
			f.freeBlocks[heap] = r.freeBlocks;
		}
		if(video)
			for(int m = 0; m < 3; m++)
				f.video[m] = bytesRead(vramMap(VIDEO_MEMORIES[m]));
		if(record_ && !machine::bus.writeRecord) machine::bus.recordWrites(record_.get());    // a load took it off
		if(machine::bus.writeRecord)
		{
			const std::vector<WriteRecord::Writer>& bytes = machine::bus.writeRecord->of(WriteRecord::SOUND_RAM);
			f.soundRam = static_cast<int64_t>(std::count_if(bytes.begin(), bytes.end(),
				[](const WriteRecord::Writer& w) { return w.who != Initiator::NONE; }));
		}
		if(!frames_.empty() && frames_.back().frame == frame) frames_.back() = f;
		else frames_.push_back(f);
		return frames_.back();
	}

	std::vector<LiveBlock> HeapTracker::live() const
	{
		std::vector<LiveBlock> out;
		for(int heap = 0; heap < HEAPS; heap++)
			for(const HeapBlock& b : readHeap(layout_, heap).blocks)
			{
				if(!b.used) continue;
				LiveBlock l;
				l.heap = heap;
				l.address = b.address;
				l.size = b.size;
				const auto asked = asked_.find(b.address & BUS_MASK);
				if(asked != asked_.end())
				{
					l.frame = asked->second.frame;
					l.pc = asked->second.pc;
					l.caller = functionAt(asked->second.pc);
				}
				out.push_back(std::move(l));
			}
		return out;
	}

	std::string HeapTracker::json(size_t from) const
	{
		// The frames' lines are written as they are and not as a tree of Json: a long run has thousands.
		std::string out = "{\"version\":1,\"frames\":[";
		for(size_t i = from; i < frames_.size(); i++)
		{
			const Frame& f = frames_[i];
			out += i > from ? ",\n" : "\n";
			out += "{\"frame\":" + std::to_string(f.frame);
			for(int heap = 0; heap < HEAPS; heap++)
			{
				out += std::string(",\"") + heapName(heap) + "\":";
				if(!f.present[heap]) { out += "null"; continue; }
				out += "{\"used\":" + std::to_string(f.used[heap]) + ",\"free\":" + std::to_string(f.free[heap])
					+ ",\"largestFree\":" + std::to_string(f.largestFree[heap]) + ",\"usedBlocks\":" + std::to_string(f.usedBlocks[heap])
					+ ",\"freeBlocks\":" + std::to_string(f.freeBlocks[heap]) + "}";
			}
			for(int m = 0; m < 3; m++)
				if(f.video[m] >= 0) out += std::string(",\"") + VIDEO_NAMES[m] + "\":" + std::to_string(f.video[m]);
			if(f.soundRam >= 0) out += ",\"soundRam\":" + std::to_string(f.soundRam);
			out += "}";
		}
		out += "\n],\"live\":[";
		const std::vector<LiveBlock> blocks = live();
		for(size_t i = 0; i < blocks.size(); i++)
		{
			const LiveBlock& b = blocks[i];
			char address[16];
			std::snprintf(address, sizeof address, "%08X", b.address);
			out += i ? ",\n" : "\n";
			out += std::string("{\"heap\":\"") + heapName(b.heap) + "\",\"address\":\"" + address + "\",\"size\":"
				+ std::to_string(b.size) + ",\"frame\":" + std::to_string(b.frame) + ",\"caller\":"
				+ saturn::writeJson(saturn::jsonString(b.caller));
			if(b.pc)
			{
				std::snprintf(address, sizeof address, "%08X", b.pc);
				out += std::string(",\"pc\":\"") + address + "\"";
			}
			out += "}";
		}
		out += "\n]}\n";
		return out;
	}
}
}
