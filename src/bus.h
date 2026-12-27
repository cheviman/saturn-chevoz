/**
 *    Name:         bus.h
 *    Description:  What a CPU sees of the rest of the machine: byte, word and long accesses, and
 *                  an optional page table for the fast paths (a null page means MMIO), and what an SH-2 waits on each
 *                  page (#23), and what a chip that grants its accesses by slots adds to that (#76), and the
 *                  acknowledge of an external interrupt the SH-2 takes (#107), and who makes an access (#328).
 *    Version:      0.1.8
 *    Created:      16-11-2026
 *    Modified:     26-12-2026 (0.1.8: #313, the SCU's DMA and the DMAC at the CD block board), 22-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include <cstdint>

namespace saturn
{

class Sh2;

// Who makes an access to the machine's memory (#328): a CPU (an SH-2's DMAC goes with it), a level of the SCU's DMA or
// the SCU DSP's own. NONE: something else, or nobody said.
enum class Initiator : uint8_t { NONE, MASTER, SLAVE, M68K, SCU_DMA, SCU_DSP };

// A 64 KB page of plain memory. As in htmlsaturn's bus.js: the page table covers the space up to
// 0x07FFFFFF in 2048 pages, and a page without an entry is MMIO, which always goes through the
// access functions.
struct Page
{
	uint8_t* buf;
	uint32_t mask;
	bool ro;
	bool backup;
	bool cram;
};

// What an SH-2's access to a page costs past its instruction's own state (#23), in hundredths of a cycle, by size
// (byte, word, longword: index size >> 1), for an access that reaches the bus: through the cache-through partition,
// or with the cache off. What each area costs is the console's measurement (sdk/tests/bus_timing), in
// system_bus.cpp; docs/decisions.md has the model.
struct BusWaits
{
	uint16_t read[3];	// a read's cycles past its state; the bus is the CPU's meanwhile
	uint16_t write[3];	// a write's cycles past its state with the bus free: the CPU goes on while it finishes
	uint16_t hold[3];	// the cycles the bus stays busy from a write's start: an access before then waits
	uint16_t fetch;		// an instruction fetch's cycles past its state, with the cache off
	uint16_t fill;		// a cache miss's line fill, an instruction's or a load's, past what a hit costs
	bool slots = false;	// the chip grants the access by its own slots: Bus::slotWait says what it adds (#76)
	bool board = false;	// the CD block's board (#313): its accesses run it, a CPU's and its DMAC's waiting for it
	bool sdram = false;	// a write leaves the SH-2's write buffer as the bus starts it and the refresh is apart (#125)
};

class Bus
{
public:
	virtual ~Bus() = default;

	// The alerts' conditions met inside the machine (#92, debug/event_watch.h), null without a watch: the kind, the
	// address it is about (0 for none), its bytes and what happened, a static string. It only reads. "dma-write"
	// (a DMA into VDP1 VRAM) and "register-write" (a VDP1 or VDP2 register) are no alerts of their own.
	static inline void (*alertHook)(const char* kind, uint32_t a, uint32_t size, const char* what) = nullptr;

	virtual uint8_t readByte(uint32_t addr) = 0;
	virtual uint16_t readWord(uint32_t addr) = 0;
	virtual uint32_t readLong(uint32_t addr) = 0;
	virtual void writeByte(uint32_t addr, uint8_t value) = 0;
	virtual void writeWord(uint32_t addr, uint16_t value) = 0;
	virtual void writeLong(uint32_t addr, uint32_t value) = 0;

	// nullptr when the bus has no page table (the tests' flat RAM, for instance).
	const Page* pages = nullptr;

	// What an SH-2's access to each 64 KB page costs past its instruction's state (#23), by page as `pages` is;
	// nullptr when the bus charges nothing (the tests' flat RAM).
	const BusWaits* waits = nullptr;

	// The refresh the master SH-2's bus state controller runs (#125): one every refreshEvery on the system clock, which
	// takes the external bus for refreshTakes, both in hundredths of a cycle. 0: none (MCR's RFSH off, no refresh timer
	// clock, or a bus no master has set).
	int64_t refreshEvery = 0;
	int64_t refreshTakes = 0;

	// What an access to a page whose BusWaits::slots is set waits past its figure for the chip to grant it (#76),
	// in hundredths of a cycle. when: the access's start on the system clock, in hundredths of a cycle. A bus with
	// no such chip adds nothing.
	virtual uint32_t slotWait(uint32_t addr, uint32_t size, bool write, int64_t when)
	{
		(void)addr; (void)size; (void)write; (void)when;
		return 0;
	}

	// The SH-2 `cpu` has taken an external interrupt (its IRL lines) and fetched `vector` from the chip that asked:
	// that chip's acknowledge (#107). A bus with no such chip does nothing.
	virtual void externalInterruptTaken(const Sh2& cpu, int32_t vector)
	{
		(void)cpu; (void)vector;
	}
};

}
