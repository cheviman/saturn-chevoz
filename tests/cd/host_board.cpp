/**
 *    Name:         host_board.cpp
 *    Description:  The CD block's SH-1 board on the native's bus (#179), with host_board.s's test firmware: the host
 *                  writes a command at CR1-CR4 and reads the firmware's answer there, HIRQ's flag and the SCU's
 *                  external interrupt 0 follow (with the mask, and not without it: the control), a sector of a test
 *                  image reaches the host through the data port at 0x25818000 by the board's drive, decoder and DMA,
 *                  the board's state saved mid-read and loaded into another bus ends the read the same, a state
 *                  of another firmware or of the high-level CD block is refused, a bus built on used memory has the same state, CDOFF holds the board (FFFF,
 *                  writes lost) until CDON restarts it, and a data port read of an empty FIFO waits for the word
 *                  DREQ1's unit brings, as the A-bus waits on AWAIT (#308). The expected words are the test image's own bytes and the
 *                  firmware's own protocol (host_board.s), not what the emulator gives.
 *    Version:      0.2.1
 *    Created:      06-12-2026
 *    Modified:     31-12-2026 (0.2.1: #390, a bus on used memory has the same state, and where two states differ), 26-12-2026 (0.2.0: #320, the debugger's reads; 0.1.2: #313, the SCU's DMA and the DMAC at the CD block board), 21-12-2026 (0.1.1: #308, the data port read that waits for DREQ1's word)
 *    Author:       Sebastian Toyos
 */
#include "system_bus/system_bus.h"
#include "sh2/sh2.h"
#include "cd/cd.h"
#include "cd/cd_board.h"
#include "scheduler/scheduler.h"
#include "machine/state_io.h"
#include "cdblock.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <new>
#include <string>
#include <vector>

namespace
{
	// The A-bus registers the host reaches (cache-through), as system_bus.cpp decodes them: HIRQ, its mask, CR1-CR4,
	// and the data port the SCU's DMA reads.
	constexpr uint32_t HIRQ = 0x25890008;
	constexpr uint32_t HIRQ_MASK = 0x2589000C;
	constexpr uint32_t CR[4] = { 0x25890018, 0x2589001C, 0x25890020, 0x25890024 };
	constexpr uint32_t DATA_PORT = 0x25818000;
	// The same as peekByte takes them, past the cache-through bits.
	constexpr uint32_t PEEK_HIRQ = 0x05890008, PEEK_CR1 = 0x05890018, PEEK_DATA_PORT = 0x05818000;
	// SCU IST (SCU User's Manual, 25FE00A4H) and its bit 16, external interrupt 0, the CD block's (_cdUpdateIrq).
	constexpr uint32_t SCU_IST = 0x25FE00A4;
	constexpr uint32_t IST_CD = 1u << saturn::SystemBus::SCU_IST_EXTERNAL_FIRST;
	// What a held block reads (system_bus.h, CD_HELD_READ: the console's FFFF, #103).
	constexpr uint16_t HELD_READ = 0xFFFF;

	// host_board.s's protocol, named as there.
	constexpr uint16_t HIRQ_ANSWER = 0x0001;
	constexpr uint16_t HIRQ_SECTOR = 0x0004;
	constexpr uint16_t CMD_ECHO = 0x0100;
	constexpr uint16_t CMD_READ = 0x0600;
	constexpr size_t SECTOR_WORDS = 1170;

	// The board's ROM (cdblock.h, cdblock_create: 64 KB): the assembled program, padded.
	constexpr size_t FIRMWARE_BYTES = 0x10000;

	// The test image: 2048-byte sectors, each byte the low byte of (LBA * 7 + its offset), so a sector of another LBA
	// or offset differs. Sector 20 is read: frame address 170, 00:02:20 (an LBA is a frame address less 150, 75
	// frames a second).
	constexpr uint32_t IMAGE_SECTORS = 64;
	constexpr uint32_t USER_BYTES = 2048;
	constexpr uint32_t LBA_READ = 20;
	constexpr uint32_t FAD_OFFSET = 150;
	constexpr uint32_t FRAMES_A_SECOND = 75;
	constexpr uint32_t SECONDS_A_MINUTE = 60;
	constexpr uint8_t MODE_1 = 0x01;
	constexpr uint32_t PATTERN_STEP = 7;
	// A raw sector: 12 bytes of sync, the 4-byte header, then the 2048 user bytes (ECMA-130, mode 1).
	constexpr size_t SYNC_BYTES = 12;
	constexpr size_t HEADER_BYTES = 4;

	// Time, in SH-2 cycles at the bus's clock: a scheduler segment's worth at a time, and the bounds a step waits.
	constexpr uint32_t SEGMENTS_A_SECOND = 60 * 263;   // a line's segment in an NTSC field, about
	constexpr double ANSWER_WAIT = 0.002;   // the firmware answers within microseconds: 2 ms is far past it
	constexpr double SECTOR_WAIT = 0.5;     // a seek is 67 ms and a few sectors at double speed (cdblock.h's defaults)

	int failures = 0;
	void check(bool ok, const std::string& what)
	{
		std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
		if(!ok) failures++;
	}

	uint8_t bcd(uint32_t n) { return static_cast<uint8_t>(((n / 10) << 4) | (n % 10)); }

	std::vector<uint8_t> testImage()
	{
		std::vector<uint8_t> image(IMAGE_SECTORS * USER_BYTES);
		for(uint32_t lba = 0; lba < IMAGE_SECTORS; lba++)
			for(uint32_t i = 0; i < USER_BYTES; i++)
				image[lba * USER_BYTES + i] = static_cast<uint8_t>(lba * PATTERN_STEP + i);
		return image;
	}

	struct Bench
	{
		saturn::CdReader reader;
		std::unique_ptr<saturn::SystemBus> bus;
	};

	// The debugger's reads (#231): the CD block's registers and its data port, as peekByte takes them (A-bus
	// addresses). False when a byte is refused.
	bool peekWord(saturn::SystemBus& bus, uint32_t at, uint16_t& word)
	{
		uint8_t high = 0, low = 0;
		const char* why = nullptr;
		if(!bus.peekByte(at, high, why) || !bus.peekByte(at + 1, low, why)) return false;
		word = static_cast<uint16_t>(high << 8 | low);
		return true;
	}

	// SCU registers of level 0 (Table 3.1, p. 40): read, write, count, add, enable and mode; IST bit 11 its end.
	constexpr uint32_t SCU_D0R = 0x25FE0000, SCU_D0W = 0x25FE0004, SCU_D0C = 0x25FE0008, SCU_D0AD = 0x25FE000C;
	constexpr uint32_t SCU_D0EN = 0x25FE0010, SCU_D0MD = 0x25FE0014, SCU_IMS = 0x25FE00A0;
	constexpr uint32_t IST_DMA0 = 1u << 11;
	constexpr uint32_t DMA_DST = 0x06002000;

	// Channel 1 armed as setChannel1, with `words` words of the board's buffer, word n holding 1000H + n, and the
	// transfer toward the host enabled: the FIFO empty, DREQ1's first unit on its way.
	void armChannel1Words(cdblock_board* board, uint32_t words)
	{
		std::vector<uint8_t> bytes;
		for(uint32_t n = 0; n < words; n++) { bytes.push_back(static_cast<uint8_t>((0x1000 + n) >> 8)); bytes.push_back(static_cast<uint8_t>(n)); }
		cdblock_poke(board, 0x09010000, bytes.data(), bytes.size());
		cdblock_bus_write(board, 0x05ffff50, 4, 0x09010000);
		cdblock_bus_write(board, 0x05ffff5a, 2, words);
		cdblock_bus_write(board, 0x05ffff5e, 2, 0x125d);
		cdblock_bus_write(board, 0x05ffff48, 2, 0x0001);
		cdblock_bus_write(board, 0x0a000002, 2, 0x0004);
	}

	bool gotWords(saturn::SystemBus& bus, uint32_t words)
	{
		for(uint32_t n = 0; n < words; n++)
			if(bus.readWord(DMA_DST + 2 * n) != static_cast<uint16_t>(0x1000 + n)) return false;
		return true;
	}

	// Level 0, direct, from the data port into work RAM-H, `words` words: DxRA 0 (the port is one address, the
	// bulletin's item 16) and DxWA 010B (4 bytes). Runs the board and the SCU DMA's events as a frame does, a segment
	// to the next event, and returns the cycle of the end interrupt, -1 if none in a field.
	int64_t scuDmaEnd(Bench& b, uint32_t words, bool inFirst)
	{
		saturn::SystemBus& bus = *b.bus;
		static saturn::Scheduler plan;
		plan = saturn::Scheduler{};
		bus.connectScheduler(&plan);
		if(inFirst) bus.cdBoardRun(bus.clockHz() / SEGMENTS_A_SECOND);
		bus.writeLong(SCU_IMS, 0);
		bus.writeLong(SCU_IST, 0);
		bus.writeLong(SCU_D0R, DATA_PORT);
		bus.writeLong(SCU_D0W, DMA_DST);
		bus.writeLong(SCU_D0C, words * 2);
		bus.writeLong(SCU_D0AD, 0x002);
		bus.writeLong(SCU_D0MD, 0x7);
		bus.writeLong(SCU_D0EN, 0x101);
		const int64_t line = bus.clockHz() / SEGMENTS_A_SECOND;
		int64_t end = -1;
		while(end < 0 && plan.cycle < 263 * line)
		{
			const int64_t segment = std::min(line, plan.nextCycle() - plan.cycle);
			bus.cdBoardRun(segment);
			plan.cycle += std::max<int64_t>(0, segment);
			int ev;
			while((ev = plan.takeExpired()) != -1)
				if(ev == saturn::EV_SCU_DMA) bus.scuDmaEvent();
			if(bus.readLong(SCU_IST) & IST_DMA0) end = plan.cycle;
		}
		bus.connectScheduler(nullptr);
		return end;
	}

	std::vector<uint8_t> stateOf(saturn::SystemBus& bus)
	{
		saturn::StateIo s;
		bus.serialize(s);
		return s.data;
	}

	// A bus built where `fill` was in memory before, as one built on a heap block another object left (#390): every byte
	// of its state is then either the constructor's or `fill`.
	struct BusOnUsedMemory
	{
		void* memory;
		saturn::SystemBus* bus;
		explicit BusOnUsedMemory(uint8_t fill) : memory(::operator new(sizeof(saturn::SystemBus)))
		{
			std::memset(memory, fill, sizeof(saturn::SystemBus));
			bus = new(memory) saturn::SystemBus;   // not SystemBus(), which would be free to zero what it is built on
		}
		~BusOnUsedMemory()
		{
			bus->~SystemBus();
			::operator delete(memory);
		}
		BusOnUsedMemory(const BusOnUsedMemory&) = delete;
		BusOnUsedMemory& operator=(const BusOnUsedMemory&) = delete;
	};

	// Where two buses' states differ: the first offset, the part it falls in (the board's library names its own), the
	// two bytes and how many differ in all. A failure seen once on a CI machine (#390) can't be asked again.
	void whereDiffer(saturn::SystemBus& a, saturn::SystemBus& b)
	{
		std::vector<std::pair<size_t, const char*>> parts;
		saturn::StateIo x, y;
		x.parts = &parts;
		a.serialize(x);
		b.serialize(y);
		const size_t common = std::min(x.data.size(), y.data.size());
		size_t first = common, count = 0;
		for(size_t i = 0; i < common; i++)
			if(x.data[i] != y.data[i]) { if(first == common) first = i; count++; }
		if(first == common && x.data.size() == y.data.size()) return;
		std::printf("  states of %zu and %zu bytes, %zu differ, the first at offset %zu", x.data.size(), y.data.size(), count, first);
		if(first == common) { std::printf("\n"); return; }
		std::printf(": %02x and %02x", x.data[first], y.data[first]);
		const char* name = "before the first part";
		size_t at = 0;
		for(const auto& p : parts)
			if(p.first <= first) { at = p.first; name = p.second; }
		std::printf(", %s + %zu", name, first - at);
		// The library's state is the last the board writes: found by its own bytes, so that its parts are named too.
		saturn::StateIo board;
		a.cdBoard->serialize(board);
		std::vector<uint8_t> library(cdblock_state_size(a.cdBoard->board()));
		cdblock_state_save(a.cdBoard->board(), library.data(), library.size());
		const size_t host = board.data.size() - library.size();
		const size_t from = static_cast<size_t>(std::search(x.data.begin(), x.data.end(), board.data.begin(), board.data.end()) - x.data.begin());
		if(from < x.data.size() && first >= from && first < from + board.data.size())
		{
			size_t into = 0;
			if(first < from + host) std::printf(" (the host side's registers, byte %zu)", first - from);
			else if(const char* part = cdblock_state_part(a.cdBoard->board(), first - from - host, &into))
				std::printf(" (the library's %s + %zu)", part, into);
		}
		std::printf("\n");
	}

	// Whether the two buses' states are the same, with where they differ printed under the check when not.
	void checkSameState(saturn::SystemBus& a, saturn::SystemBus& b, const std::string& what)
	{
		const bool same = stateOf(a) == stateOf(b);
		check(same, what);
		if(!same) whereDiffer(a, b);
	}

	// Channel 1 armed with two words of the board's buffer past the sector's, 1234 5678: SAR1, TCR1 2, CHCR1 (from
	// memory to the FIFO with DACK, source incremented, burst, words, IE, DE: SH7032/SH7034 manual, section 9.2.4) and
	// DMAOR's DME. Nothing moves until the transfer toward the host is enabled.
	void setChannel1(cdblock_board* board)
	{
		const uint8_t bytes[4] = { 0x12, 0x34, 0x56, 0x78 };
		cdblock_poke(board, 0x09010000, bytes, sizeof bytes);
		cdblock_bus_write(board, 0x05ffff50, 4, 0x09010000);
		cdblock_bus_write(board, 0x05ffff5a, 2, 2);
		cdblock_bus_write(board, 0x05ffff5e, 2, 0x125d);
		cdblock_bus_write(board, 0x05ffff48, 2, 0x0001);
	}

	// The same with the transfer enabled (bit 2 of the chip's transfer control): DREQ1, its unit 5 states on.
	void armChannel1(cdblock_board* board)
	{
		setChannel1(board);
		cdblock_bus_write(board, 0x0a000002, 2, 0x0004);
	}

	bool makeBench(Bench& b, const std::vector<uint8_t>& firmware, const std::vector<uint8_t>& image)
	{
		if(!b.reader.loadImage(image.data(), image.size(), "host_board.iso")) return false;
		b.bus = std::make_unique<saturn::SystemBus>();
		std::string error;
		if(!b.bus->useCdBoard(firmware, error)) { std::printf("useCdBoard: %s\n", error.c_str()); return false; }
		return b.bus->mountDisc(&b.reader);
	}

	// Runs the board for `seconds` of the bus's clock, a segment at a time, as advancePeripherals does.
	void run(saturn::SystemBus& bus, double seconds)
	{
		const int64_t segment = bus.clockHz() / SEGMENTS_A_SECOND;
		for(double t = 0; t < seconds; t += 1.0 / SEGMENTS_A_SECOND) bus.cdBoardRun(segment);
	}

	// Runs until HIRQ has `flag`, at most `seconds`. True when it came.
	bool runUntil(saturn::SystemBus& bus, uint16_t flag, double seconds)
	{
		const int64_t segment = bus.clockHz() / SEGMENTS_A_SECOND;
		for(double t = 0; t < seconds; t += 1.0 / SEGMENTS_A_SECOND)
		{
			if(bus.readWord(HIRQ) & flag) return true;
			bus.cdBoardRun(segment);
		}
		return (bus.readWord(HIRQ) & flag) != 0;
	}

	void command(saturn::SystemBus& bus, const uint16_t words[4])
	{
		for(int i = 0; i < 4; i++) bus.writeWord(CR[i], words[i]);
	}

	// The sector's words through the data port: the host reads a word while the board's FIFO has one (the firmware
	// writes them with the CPU, not DREQ1's units, so an empty FIFO has nothing on its way and gives 0: cd_board.cpp),
	// and the board runs between.
	std::vector<uint16_t> readSector(saturn::SystemBus& bus)
	{
		std::vector<uint16_t> words;
		const int64_t segment = bus.clockHz() / SEGMENTS_A_SECOND;
		for(double t = 0; t < SECTOR_WAIT && words.size() < SECTOR_WORDS; t += 1.0 / SEGMENTS_A_SECOND)
		{
			while(words.size() < SECTOR_WORDS && cdblock_host_fifo(bus.cdBoard->board(), nullptr) > 0)
				words.push_back(bus.readWord(DATA_PORT));
			bus.cdBoardRun(segment);
		}
		return words;
	}

	// The words sector LBA_READ must give: its header (minute, second, frame in BCD, mode 1), then the image's bytes,
	// then the rest of a raw sector as the reader builds it (EDC, zeros, ECC), the part this test has no source of
	// its own for.
	std::vector<uint16_t> expectedSector(saturn::CdReader& reader, const std::vector<uint8_t>& image)
	{
		const uint32_t fad = LBA_READ + FAD_OFFSET;
		std::array<uint8_t, 2352> raw = reader.readSectorRaw2352(LBA_READ);
		raw[SYNC_BYTES + 0] = bcd(fad / (FRAMES_A_SECOND * SECONDS_A_MINUTE));
		raw[SYNC_BYTES + 1] = bcd((fad / FRAMES_A_SECOND) % SECONDS_A_MINUTE);
		raw[SYNC_BYTES + 2] = bcd(fad % FRAMES_A_SECOND);
		raw[SYNC_BYTES + 3] = MODE_1;
		for(uint32_t i = 0; i < USER_BYTES; i++) raw[SYNC_BYTES + HEADER_BYTES + i] = image[LBA_READ * USER_BYTES + i];
		std::vector<uint16_t> words;
		for(size_t i = SYNC_BYTES; i + 1 < raw.size(); i += 2) words.push_back(static_cast<uint16_t>(raw[i] << 8 | raw[i + 1]));
		return words;
	}

	void readCommand(uint16_t words[4])
	{
		const uint32_t fad = LBA_READ + FAD_OFFSET;
		words[0] = CMD_READ;
		words[1] = static_cast<uint16_t>(fad);
		words[2] = static_cast<uint16_t>(bcd(fad / (FRAMES_A_SECOND * SECONDS_A_MINUTE)) << 8 | bcd((fad / FRAMES_A_SECOND) % SECONDS_A_MINUTE));
		words[3] = static_cast<uint16_t>(bcd(fad % FRAMES_A_SECOND) << 8 | MODE_1);
	}

	std::vector<uint8_t> readFirmware(const char* path)
	{
		std::ifstream f(path, std::ios::binary);
		std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
		if(bytes.empty() || bytes.size() > FIRMWARE_BYTES) return {};
		bytes.resize(FIRMWARE_BYTES, 0);
		return bytes;
	}
}

int main(int argc, char** argv)
{
	if(argc < 2) { std::printf("usage: test_cd_host_board <host_board.bin>\n"); return 2; }
	const std::vector<uint8_t> firmware = readFirmware(argv[1]);
	if(firmware.empty()) { std::printf("FAIL %s: no firmware of at most 64 KB\n", argv[1]); return 1; }
	const std::vector<uint8_t> image = testImage();
	const uint16_t echo[4] = { CMD_ECHO, 0x1234, 0x5678, 0x9ABC };

	// 0. A bus's state is what its constructor and the run wrote, not what its memory held: parts 6 and 7 compare two
	// buses' states, and the backup RAM, which the constructor gave only the format's signature, made one differ once on
	// a CI machine, where the second bus got the block another had freed (#390). Built over 00 and over A5.
	{
		const BusOnUsedMemory zero(0x00), used(0xA5);
		std::string error;
		check(zero.bus->useCdBoard(firmware, error) && used.bus->useCdBoard(firmware, error), "the boards on the two buses");
		if(!zero.bus->cdBoard || !used.bus->cdBoard) return 1;
		checkSameState(*zero.bus, *used.bus, "a bus on used memory has the state of one on zeroed memory");
	}

	// 1. A command and its answer, HIRQ, and the SCU interrupt with the mask; the control has the mask clear.
	for(const bool masked : { false, true })
	{
		Bench b;
		check(makeBench(b, firmware, image), "the board made and the image mounted");
		if(!b.bus) return 1;
		saturn::SystemBus& bus = *b.bus;
		run(bus, ANSWER_WAIT);   // the firmware sets itself up
		bus.writeWord(HIRQ_MASK, masked ? HIRQ_ANSWER : 0);
		command(bus, echo);
		const bool before = (bus.readWord(HIRQ) & HIRQ_ANSWER) == 0 && (bus.readLong(SCU_IST) & IST_CD) == 0;
		check(before, std::string("before the board runs: no answer, no interrupt") + (masked ? "" : " (control)"));
		run(bus, ANSWER_WAIT);
		check((bus.readWord(HIRQ) & HIRQ_ANSWER) != 0, std::string("HIRQ's flag set by the firmware") + (masked ? "" : " (control)"));
		bool answered = true;
		for(int i = 0; i < 4; i++) answered = answered && bus.readWord(CR[i]) == static_cast<uint16_t>(~echo[i]);
		check(answered, std::string("CR1-CR4 read the firmware's answer, each word inverted") + (masked ? "" : " (control)"));
		const bool irq = (bus.readLong(SCU_IST) & IST_CD) != 0;
		check(irq == masked, masked ? "the SCU's external interrupt 0 with HIRQ's mask set" : "no SCU interrupt with the mask clear (control)");
		// A host write of HIRQ clears the bits written 0.
		bus.writeWord(HIRQ, static_cast<uint16_t>(~HIRQ_ANSWER));
		check((bus.readWord(HIRQ) & HIRQ_ANSWER) == 0, std::string("a host write of 0 clears HIRQ's flag") + (masked ? "" : " (control)"));
	}

	// 2. A sector through the data port, read by the board's drive from the image.
	Bench a;
	if(!makeBench(a, firmware, image)) { check(false, "the bench for the sector"); return 1; }
	const std::vector<uint16_t> expected = expectedSector(a.reader, image);
	uint16_t read[4];
	readCommand(read);
	run(*a.bus, ANSWER_WAIT);
	command(*a.bus, read);
	check(runUntil(*a.bus, HIRQ_ANSWER, ANSWER_WAIT), "the read command answered");
	// 3. The state, saved while the drive seeks, loaded into another bus with the same firmware and image.
	saturn::StateIo saved;
	a.bus->serialize(saved);
	Bench c;
	if(!makeBench(c, firmware, image)) { check(false, "the bench for the state"); return 1; }
	bool loaded = true;
	try { saturn::StateIo in(saved.data); c.bus->serialize(in); }
	catch(const std::exception& e) { loaded = false; std::printf("state: %s\n", e.what()); }
	check(loaded, "the bus's state with the board's loads into a bus with the same firmware");

	check(runUntil(*a.bus, HIRQ_SECTOR, SECTOR_WAIT), "HIRQ's sector flag: the drive read the sector");
	const std::vector<uint16_t> words = readSector(*a.bus);
	check(words.size() == SECTOR_WORDS, "1170 words through the data port (" + std::to_string(words.size()) + ")");
	check(words == expected, "they are frame address 170's header and the image's bytes of LBA 20");
	if(words.size() == SECTOR_WORDS && words != expected)
		for(size_t i = 0; i < words.size(); i++)
			if(words[i] != expected[i]) { std::printf("  first difference at word %zu: %04x, expected %04x\n", i, words[i], expected[i]); break; }

	if(loaded)
	{
		check(runUntil(*c.bus, HIRQ_SECTOR, SECTOR_WAIT), "the loaded bus: HIRQ's sector flag");
		check(readSector(*c.bus) == expected, "the loaded bus: the same sector");
	}

	// The control of the load: a board of another firmware refuses the state (the library names the ROM by its CRC).
	{
		std::vector<uint8_t> other = firmware;
		other[FIRMWARE_BYTES - 1] ^= 1;
		Bench d;
		bool refused = false;
		if(makeBench(d, other, image))
		{
			try { saturn::StateIo in(saved.data); d.bus->serialize(in); }
			catch(const saturn::StateError&) { refused = true; }
		}
		check(refused, "a board of another firmware refuses the state (control)");
		const auto highLevel = std::make_unique<saturn::SystemBus>();   // too big for the stack
		refused = false;
		try { saturn::StateIo in(saved.data); highLevel->serialize(in); }
		catch(const saturn::StateError&) { refused = true; }
		check(refused, "the high-level CD block refuses the board's state");
	}

	// 4. CDOFF holds the board: FFFF, a command lost; CDON restarts the firmware, which answers again.
	{
		Bench b;
		if(!makeBench(b, firmware, image)) { check(false, "the bench for CDOFF"); return 1; }
		saturn::SystemBus& bus = *b.bus;
		run(bus, ANSWER_WAIT);
		bus._cdHold();
		check(bus.readWord(HIRQ) == HELD_READ && bus.readWord(CR[0]) == HELD_READ, "held: HIRQ and CR1 read FFFF");
		command(bus, echo);
		run(bus, ANSWER_WAIT);
		bus._cdRelease();
		check((bus.readWord(HIRQ) & HIRQ_ANSWER) == 0, "a command written while held is lost");
		run(bus, ANSWER_WAIT);
		command(bus, echo);
		run(bus, ANSWER_WAIT);
		check((bus.readWord(HIRQ) & HIRQ_ANSWER) != 0 && bus.readWord(CR[0]) == static_cast<uint16_t>(~echo[0]), "after CDON the firmware answers again");
	}

	// 5. A data port read of an empty FIFO waits, as the A-bus does on AWAIT (srg320's captures show AWAIT low inside a
	// data port read), for the word DREQ1's unit brings; with nothing on its way it gives 0 (the control). Channel 1
	// is armed here, the firmware idling, with two words of the buffer past the sector's.
	{
		Bench b;
		if(!makeBench(b, firmware, image)) { check(false, "the bench for the FIFO's wait"); return 1; }
		saturn::SystemBus& bus = *b.bus;
		run(bus, ANSWER_WAIT);
		cdblock_board* board = bus.cdBoard->board();
		setChannel1(board);
		check(bus.readWord(DATA_PORT) == 0 && cdblock_host_fifo_due(board) == 0, "nothing on its way: an empty FIFO's read gives 0 (control)");
		// The transfer toward the host enabled (bit 2 of the chip's transfer control): DREQ1, its unit 5 states on.
		cdblock_bus_write(board, 0x0a000002, 2, 0x0004);
		check(cdblock_host_fifo(board, nullptr) == 0 && cdblock_host_fifo_due(board) != 0, "the transfer asked: the FIFO empty, a unit on its way");
		uint16_t peeked = 0;
		check(!peekWord(bus, PEEK_DATA_PORT, peeked), "a peek of a word DREQ1's unit has not read yet is refused");
		bus.cdBoardRun(bus.clockHz() / SEGMENTS_A_SECOND);
		check(peekWord(bus, PEEK_DATA_PORT, peeked) && peeked == 0x1234, "the unit ended: the data port's next word, 1234");
		check(peekWord(bus, PEEK_DATA_PORT + 2, peeked) && peeked == 0x5678, "and the word after it, 5678");
		check(peekWord(bus, PEEK_DATA_PORT, peeked) && peeked == 0x1234, "which left 1234 in the FIFO");
		const uint16_t first = bus.readWord(DATA_PORT);
		const uint16_t second = bus.readWord(DATA_PORT);
		check(first == 0x1234 && second == 0x5678, "each read waits for its word: 1234 5678 (" + std::to_string(first) + " " + std::to_string(second) + ")");
	}

	// 6. A debugger reading at every segment changes nothing (#231): two boards given the same commands, one peeked at
	// CR1-CR4, HIRQ and the data port after every segment, end with the same state, byte for byte. The control: a read
	// of CR4 as the program makes it marks the response read, and the state differs.
	{
		Bench seen, unseen;
		if(!makeBench(seen, firmware, image) || !makeBench(unseen, firmware, image)) { check(false, "the benches for the peek"); return 1; }
		run(*seen.bus, ANSWER_WAIT);
		run(*unseen.bus, ANSWER_WAIT);
		command(*seen.bus, echo);
		command(*unseen.bus, echo);
		const int64_t segment = seen.bus->clockHz() / SEGMENTS_A_SECOND;
		bool given = true;
		uint16_t cr4 = 0;
		for(int i = 0; i < 4; i++)
		{
			seen.bus->cdBoardRun(segment);
			unseen.bus->cdBoardRun(segment);
			uint16_t w = 0;
			for(uint32_t at = 0; at < 4; at++) given = peekWord(*seen.bus, PEEK_CR1 + 4 * at, at == 3 ? cr4 : w) && given;
			given = peekWord(*seen.bus, PEEK_HIRQ, w) && peekWord(*seen.bus, PEEK_DATA_PORT, w) && given;
		}
		check(given, "CR1-CR4, HIRQ and the data port are given with the board on");
		checkSameState(*seen.bus, *unseen.bus, "the peeked board's state is the unpeeked one's, byte for byte");
		check(cr4 == static_cast<uint16_t>(~echo[3]), "the peeked CR4 is the firmware's answer");
		check(unseen.bus->readWord(CR[3]) == cr4, "as the program reads it");
		check(stateOf(*seen.bus) != stateOf(*unseen.bus), "a program's read of CR4 changes the state (control)");
	}

	// 7. A host access catches the board up to its own cycle (#313): HIRQ read ANSWER_WAIT into a segment shows the
	// answer the firmware gave meanwhile, and the segment's end runs only what is left: the board ends as one that
	// ran the whole segment at once. The control: before the access, no answer.
	{
		Bench early, whole;
		if(!makeBench(early, firmware, image) || !makeBench(whole, firmware, image)) { check(false, "the benches for the catch up"); return 1; }
		run(*early.bus, ANSWER_WAIT);
		run(*whole.bus, ANSWER_WAIT);
		command(*early.bus, echo);
		command(*whole.bus, echo);
		const int64_t segment = static_cast<int64_t>(early.bus->clockHz() * ANSWER_WAIT) * 2;
		check((early.bus->readWord(HIRQ) & HIRQ_ANSWER) == 0, "before the access: no answer (control)");
		check(early.bus->slotWait(HIRQ, 2, false, segment / 2 * 100) == 0, "a register read is not held");
		check((early.bus->readWord(HIRQ) & HIRQ_ANSWER) != 0, "the access ran the board to its cycle: the answer is there");
		early.bus->cdBoardRun(segment);
		whole.bus->cdBoardRun(segment);
		checkSameState(*early.bus, *whole.bus, "the segment's end then runs what is left: the same state as one run");
	}

	// 8. A read of the empty FIFO costs the SH-2 the board's cycles to the word (#313): MOV.W @R1,R0 (6011H) run from
	// high work RAM with DREQ1's unit to come, against the same with the word already in. The unit takes the bus 5
	// states after its request (#236), 6.7 cycles of the SH-2's 26.8741 MHz at the board's 20 MHz: at least 7 more.
	{
		int64_t cost[2] = { 0, 0 };
		uint16_t got[2] = { 0, 0 };
		for(int waits = 0; waits < 2; waits++)
		{
			Bench b;
			if(!makeBench(b, firmware, image)) { check(false, "the bench for the hold"); return 1; }
			saturn::SystemBus& bus = *b.bus;
			run(bus, ANSWER_WAIT);
			armChannel1(bus.cdBoard->board());
			// The word already in: the board runs past the unit before the SH-2 reads.
			if(!waits) bus.cdBoardRun(bus.clockHz() / SEGMENTS_A_SECOND);
			saturn::Sh2 master(bus, "master");
			bus.cpuMaster = &master;
			constexpr uint32_t CODE = 0x06001000;
			bus.writeWord(CODE, 0x6011);
			master.pc = CODE;
			master.r[1] = static_cast<int32_t>(DATA_PORT | 0x20000000);
			master.busSegmentBegin(nullptr, 0);
			const int64_t before = master.cycles;
			master.step();
			cost[waits] = master.cycles - before;
			got[waits] = static_cast<uint16_t>(master.r[0]);
		}
		check(got[0] == 0x1234 && got[1] == 0x1234, "both read the word, 1234");
		check(cost[1] - cost[0] >= 7, "the read of the empty FIFO costs the SH-2 " + std::to_string(cost[1] - cost[0]) + " more cycles, 7 or more");
	}

	// 9. The SCU's DMA reads the data port at each word's own cycle and waits for DREQ1's unit (#313): from an empty
	// FIFO, one long word ends the board's cycles later than with the words already in (the unit's 5 states after its
	// request, #236, as in 8: 7 SH-2 cycles or more); 64 words arrive whole and in order.
	for(const uint32_t words : { 2u, 64u })
	{
		int64_t end[2] = { -1, -1 };
		bool whole[2] = { false, false };
		for(int waits = 0; waits < 2; waits++)
		{
			Bench b;
			if(!makeBench(b, firmware, image)) { check(false, "the bench for the SCU's DMA"); return 1; }
			run(*b.bus, ANSWER_WAIT);
			armChannel1Words(b.bus->cdBoard->board(), words);
			// Only the FIFO's depth of words can be in before the transfer starts: the control is the 2-word one.
			end[waits] = scuDmaEnd(b, words, !waits && words == 2);
			whole[waits] = gotWords(*b.bus, words);
		}
		const std::string what = "SCU DMA of " + std::to_string(words) + " words";
		check(whole[1], what + " from an empty FIFO: whole and in order");
		if(words == 2)
			check(whole[0] && end[0] >= 0 && end[1] - end[0] >= 7,
				what + " ends " + std::to_string(end[1] - end[0]) + " cycles later than with the words in, 7 or more");
		else
			// A unit a word, its 5 states at least (#236): a long word is not in before 7 SH-2 cycles.
			check(end[1] >= 7 * static_cast<int64_t>(words) / 2, what + " ends at cycle " + std::to_string(end[1]) + ", as the board brings them");
	}

	// 10. The SH-2's DMAC the same, and the SH-2 is held with it (#313): MOV.L R0,@R1 writes CHCR0 (DM 01, SM 00, TS
	// word, AR, DE) with DMAOR's DME set, so the two words move inside the instruction.
	{
		int64_t cost[2] = { 0, 0 };
		bool whole[2] = { false, false };
		for(int waits = 0; waits < 2; waits++)
		{
			Bench b;
			if(!makeBench(b, firmware, image)) { check(false, "the bench for the DMAC"); return 1; }
			saturn::SystemBus& bus = *b.bus;
			run(bus, ANSWER_WAIT);
			armChannel1Words(bus.cdBoard->board(), 2);
			if(!waits) bus.cdBoardRun(bus.clockHz() / SEGMENTS_A_SECOND);
			saturn::Sh2 master(bus, "master");
			bus.cpuMaster = &master;
			constexpr uint32_t CODE = 0x06001000;
			bus.writeWord(CODE, 0x2102);
			master.pc = CODE;
			master.writeLong(0xFFFFFF80, DATA_PORT);   // SAR0
			master.writeLong(0xFFFFFF84, DMA_DST);     // DAR0
			master.writeLong(0xFFFFFF88, 2);           // TCR0
			master.writeLong(0xFFFFFFB0, 1);           // DMAOR: DME
			master.r[0] = 0x4601;
			master.r[1] = static_cast<int32_t>(0xFFFFFF8C);   // CHCR0
			master.busSegmentBegin(nullptr, 0);
			const int64_t before = master.cycles;
			master.step();
			cost[waits] = master.cycles - before;
			whole[waits] = gotWords(bus, 2);
		}
		check(whole[0] && whole[1], "the DMAC's two words arrive in order, waited for or not");
		check(cost[1] - cost[0] >= 7, "the DMAC from the empty FIFO holds the SH-2 " + std::to_string(cost[1] - cost[0]) + " more cycles, 7 or more");
	}

	// 11. The debugging core's reads (#320): the response registers without marking CR4 read, the drive's frame and the
	// last Play command's range, the board's state the same after them; the range kept by a state.
	{
		Bench b;
		if(!makeBench(b, firmware, image)) { check(false, "the bench for the debugger's reads"); return 1; }
		saturn::SystemBus& bus = *b.bus;
		saturn::CdBoard& board = *bus.cdBoard;
		check(board.playStart() == 0x800000 && board.playEnd() == 0x800000, "no Play command yet: no range");
		run(bus, ANSWER_WAIT);
		command(bus, read);
		check(runUntil(bus, HIRQ_SECTOR, SECTOR_WAIT), "a sector read for the drive to be past it");
		saturn::StateIo before;
		bus.serialize(before);
		uint16_t cr[4] = {};
		uint32_t frame = 0;
		check(board.peekResponse(cr) && board.driveFrame(frame), "the response and the drive's frame are read");
		saturn::StateIo after;
		bus.serialize(after);
		check(before.data == after.data, "and the board's state is byte for byte the same");
		const uint32_t fad = LBA_READ + FAD_OFFSET;
		check(frame >= fad && frame <= fad + FRAMES_A_SECOND, "the drive is at the sector read or just past it: " + std::to_string(frame));
		bool same = true;
		for(int i = 0; i < 4; i++) same = same && bus.readWord(CR[i]) == cr[i];   // the host's read, CR4 marked by it
		check(same, "the four words are the ones the host reads");
		const uint16_t play[4] = { 0x1080, 0x00A6, 0x0080, 0x00C8 }, again[4] = { 0x10FF, 0xFFFF, 0x00FF, 0xFFFF };
		command(bus, play);
		check(board.playStart() == 0x8000A6 && board.playEnd() == 0x80016E, "Play FAD A6H, C8H sectors: the range ends at 16EH");
		command(bus, again);
		check(board.playStart() == 0x8000A6 && board.playEnd() == 0x80016E, "FFFFFFH keeps the last range");
		saturn::StateIo kept;
		bus.serialize(kept);
		Bench c;
		if(!makeBench(c, firmware, image)) { check(false, "the bench for the range's state"); return 1; }
		saturn::StateIo in(kept.data);
		c.bus->serialize(in);
		check(c.bus->cdBoard->playStart() == 0x8000A6 && c.bus->cdBoard->playEnd() == 0x80016E, "a state keeps the range");
		bus.cdBoard->reset();
		check(board.playStart() == 0x800000 && board.playEnd() == 0x800000, "a reset forgets it");
	}

	std::printf(failures ? "FAIL %d\n" : "PASS\n", failures);
	return failures ? 1 : 0;
}
