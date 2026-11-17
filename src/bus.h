/**
 *    Name:         bus.h
 *    Description:  What a CPU sees of the rest of the machine: byte, word and long accesses, and
 *                  an optional page table for the fast paths (a null page means MMIO).
 *    Version:      0.1.0
 *    Created:      16-11-2026
 *    Modified:     16-11-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include <cstdint>

namespace saturn
{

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

class Bus
{
public:
	virtual ~Bus() = default;

	virtual uint8_t readByte(uint32_t addr) = 0;
	virtual uint16_t readWord(uint32_t addr) = 0;
	virtual uint32_t readLong(uint32_t addr) = 0;
	virtual void writeByte(uint32_t addr, uint8_t value) = 0;
	virtual void writeWord(uint32_t addr, uint16_t value) = 0;
	virtual void writeLong(uint32_t addr, uint32_t value) = 0;

	// nullptr when the bus has no page table (the tests' flat RAM, for instance).
	const Page* pages = nullptr;
};

}
