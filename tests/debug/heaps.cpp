/**
 *    Name:         heaps.cpp
 *    Description:  The heap reader (#263, debug/heaps.h) on a synthetic boot ROM, with no SDK: a heap laid out by
 *                  hand in work RAM as mm/mm_layout.h says, and two allocations made by the ROM's code, one returned
 *                  in R0 and one through posix_memalign's argument. The figures are the arithmetic of the sizes laid
 *                  out; each block's caller is the function the call is in. Controls: an entry whose code is not in
 *                  memory names no caller, a program not in memory has no heap, and the machine's state after the
 *                  frames is the one of a run with no reader.
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */
#include "debug/debugger.h"
#include "debug/heaps.h"
#include "machine/machine.h"

#include "mm_layout.h"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

namespace
{
	using namespace saturn::debug;

	constexpr size_t ROM_BYTES = 0x80000;
	constexpr uint32_t MAIN_AT = 0x100;
	constexpr uint32_t MALLOC_AT = 0x200;
	constexpr uint32_t POSIX_AT = 0x240;
	constexpr uint32_t HANDLE_AT = 0x06070000;
	constexpr uint32_t OUT_AT = 0x06070010;
	constexpr uint32_t CONTROL_AT = 0x06080000;
	// Sound RAM, cache-through (SCU User's Manual, figure 1.3, p. 4).
	constexpr uint32_t SOUND_AT = 0x25A00000;

	// The blocks laid out: two in use and a free one.
	constexpr uint32_t SIZE_A = 1000, SIZE_B = 2000, SIZE_FREE = 500;
	constexpr uint32_t BLOCK_A = CONTROL_AT + MM_LAYOUT_TLSF_CONTROL_SIZE + MM_LAYOUT_WORD;
	constexpr uint32_t BLOCK_B = BLOCK_A + SIZE_A + MM_LAYOUT_WORD;
	constexpr uint32_t BLOCK_FREE = BLOCK_B + SIZE_B + MM_LAYOUT_WORD;

	int failures = 0;
	void check(bool ok, const std::string& what)
	{
		std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
		if(!ok) failures++;
	}

	void putWord(std::vector<uint8_t>& rom, uint32_t at, uint16_t v)
	{
		rom[at] = static_cast<uint8_t>(v >> 8); rom[at + 1] = static_cast<uint8_t>(v);
	}
	void putLong(std::vector<uint8_t>& rom, uint32_t at, uint32_t v)
	{
		putWord(rom, at, static_cast<uint16_t>(v >> 16)); putWord(rom, at + 2, static_cast<uint16_t>(v));
	}
	// MOV.L @(disp,PC),Rn from the instruction at `at` to the literal at `literal`.
	uint16_t movlPc(int n, uint32_t at, uint32_t literal)
	{
		return static_cast<uint16_t>(0xD000 | (n << 8) | ((literal - ((at & ~3u) + 4)) / 4));
	}

	std::vector<uint8_t> makeRom()
	{
		std::vector<uint8_t> rom(ROM_BYTES, 0);
		putLong(rom, 0, MAIN_AT);
		putLong(rom, 4, 0x06100000);

		// main: r1 = malloc; jsr; r4 = &out; r1 = posix_memalign; jsr; then forever.
		const uint32_t pool = MAIN_AT + 0x40;
		uint32_t at = MAIN_AT;
		auto emit = [&](uint16_t op) { putWord(rom, at, op); at += 2; };
		emit(movlPc(1, at, pool));
		emit(0x410B);                       // JSR @R1
		emit(0x0009);
		emit(movlPc(4, at, pool + 8));
		emit(movlPc(1, at, pool + 4));
		emit(0x410B);
		emit(0x0009);
		emit(movlPc(2, at, pool + 12));
		emit(0x2221);                       // MOV.W R2,@R2: two bytes of sound RAM
		emit(0xAFFE);                       // BRA here
		emit(0x0009);
		putLong(rom, pool, MALLOC_AT);
		putLong(rom, pool + 4, POSIX_AT);
		putLong(rom, pool + 8, OUT_AT);
		putLong(rom, pool + 12, SOUND_AT);

		// malloc: MOV.L =BLOCK_A,R0; RTS.
		putWord(rom, MALLOC_AT, movlPc(0, MALLOC_AT, MALLOC_AT + 0x20));
		putWord(rom, MALLOC_AT + 2, 0x000B);
		putWord(rom, MALLOC_AT + 4, 0x0009);
		putLong(rom, MALLOC_AT + 0x20, BLOCK_A);

		// posix_memalign: *R4 = BLOCK_B; R0 = 0; RTS.
		putWord(rom, POSIX_AT, movlPc(1, POSIX_AT, POSIX_AT + 0x20));
		putWord(rom, POSIX_AT + 2, 0x2412);   // MOV.L R1,@R4
		putWord(rom, POSIX_AT + 4, 0xE000);   // MOV #0,R0
		putWord(rom, POSIX_AT + 6, 0x000B);
		putWord(rom, POSIX_AT + 8, 0x0009);
		putLong(rom, POSIX_AT + 0x20, BLOCK_B);
		return rom;
	}

	void writeLong(uint32_t address, uint32_t value)
	{
		writeMemory(address, { static_cast<uint8_t>(value >> 24), static_cast<uint8_t>(value >> 16),
			static_cast<uint8_t>(value >> 8), static_cast<uint8_t>(value) });
	}

	void layOut()
	{
		writeLong(HANDLE_AT, CONTROL_AT);
		writeLong(BLOCK_A - MM_LAYOUT_WORD, SIZE_A);
		writeLong(BLOCK_B - MM_LAYOUT_WORD, SIZE_B);
		writeLong(BLOCK_FREE - MM_LAYOUT_WORD, SIZE_FREE | MM_LAYOUT_BLOCK_FREE_BIT);
		writeLong(BLOCK_FREE + SIZE_FREE, MM_LAYOUT_BLOCK_PREV_FREE_BIT);
	}

	HeapLayout layoutOf(const std::vector<uint8_t>& rom)
	{
		HeapLayout layout;
		layout.handleAt[0] = HANDLE_AT;
		const struct { const char* name; uint32_t at; int out; } entries[] = { { "malloc", MALLOC_AT, -1 }, { "posix_memalign", POSIX_AT, 0 } };
		for(const auto& e : entries)
		{
			HeapLayout::Allocator a;
			a.name = e.name;
			a.address = e.at;
			a.outArg = e.out;
			a.code.assign(rom.begin() + e.at, rom.begin() + e.at + 8);
			layout.allocators.push_back(a);
		}
		layout.functions.push_back({ MAIN_AT, 0x40, "_main" });
		return layout;
	}

	struct Run
	{
		HeapReading reading;
		std::vector<LiveBlock> live;
		uint32_t state = 0;
		std::string json;
		int64_t soundRam = -1;
	};

	// `layout` empty: no reader watches.
	Run run(Session& s, const LoadOptions& options, const HeapLayout* layout, bool sound = false)
	{
		s.load(options);
		layOut();
		std::unique_ptr<HeapTracker> tracker;
		if(layout) tracker = std::make_unique<HeapTracker>(*layout);
		if(sound) tracker->watchSoundRam();
		Run out;
		for(int f = 1; f <= 3; f++)
		{
			s.run(1);
			if(tracker) out.soundRam = tracker->sample(f).soundRam;
		}
		if(tracker)
		{
			out.reading = readHeap(*layout, 0);
			out.live = tracker->live();
			out.json = tracker->json();
		}
		out.state = frameHash().state;
		return out;
	}
}

int main(int argc, char* argv[])
{
	if(argc < 2)
	{
		std::printf("usage: heaps <workdir>\n");
		return 1;
	}
	const std::string work = argv[1];
	std::filesystem::create_directories(work);
	const std::vector<uint8_t> rom = makeRom();
	{
		std::ofstream f(work + "/heaps-rom.bin", std::ios::binary);
		f.write(reinterpret_cast<const char*>(rom.data()), static_cast<std::streamsize>(rom.size()));
		if(!f) { std::printf("cannot write the ROM\n"); return 1; }
	}
	LoadOptions options;
	options.bios = work + "/heaps-rom.bin";

	Session s;
	const Run plain = run(s, options, nullptr);
	const HeapLayout layout = layoutOf(rom);
	const Run watched = run(s, options, &layout);
	const Run heard = run(s, options, &layout, true);
	check(heard.soundRam == 2, "sound RAM's two bytes written are counted: " + std::to_string(heard.soundRam));
	check(watched.soundRam == -1, "control: not asked, there is no figure");
	check(heard.state == plain.state, "recording sound RAM's writes changes nothing");

	const HeapReading& r = watched.reading;
	check(r.present, "the heap is read");
	check(r.used == SIZE_A + SIZE_B && r.usedBlocks == 2, "used bytes and blocks are the two in use: " + std::to_string(r.used));
	check(r.free == SIZE_FREE && r.largestFree == SIZE_FREE && r.freeBlocks == 1, "the free block is the free bytes and the largest");
	check(watched.live.size() == 2, "two blocks in use, listed");
	if(watched.live.size() == 2)
	{
		check(watched.live[0].address == BLOCK_A && watched.live[0].size == SIZE_A && watched.live[0].caller == "main"
			&& watched.live[0].frame == 1, "malloc's block: its caller main, in frame 1: " + watched.live[0].caller);
		check(watched.live[1].address == BLOCK_B && watched.live[1].size == SIZE_B && watched.live[1].caller == "main",
			"posix_memalign's block, through its argument: its caller main: " + watched.live[1].caller);
	}
	check(watched.json.find("\"used\":3000") != std::string::npos && watched.json.find("\"caller\":\"main\"") != std::string::npos,
		"the record has the figures and the callers");
	check(watched.state == plain.state, "the machine after the frames is the run without the reader's");

	// Control: the entry is not there as the ELF has it, so nothing is an allocation.
	HeapLayout other = layout;
	other.allocators[0].code[0] ^= 0xFF;
	const Run wrong = run(s, options, &other);
	check(wrong.live.size() == 2 && wrong.live[0].caller.empty(), "control: a function that is not the ELF's names no caller");
	// Control: no function of the ELF in memory, so no heap is read.
	other.allocators[1].code[0] ^= 0xFF;
	check(!readHeap(other, 0).present, "control: a program that is not in memory has no heap");

	std::printf("%s\n", failures ? "FAILED" : "passed");
	return failures ? 1 : 0;
}
