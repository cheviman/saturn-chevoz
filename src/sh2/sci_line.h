/**
 *    Name:         sci_line.h
 *    Description:  What goes over the SCI's lines (#348): a character as its bits and their time, the format a
 *                  receiver or a transmitter has set (SH7604 hardware manual, section 13), and what drives an SH-2's
 *                  RxD from outside (Sh2::sciIn): a file, a TCP port, another emulator (debug/sci_serial.h).
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include <cstdint>

namespace saturn
{

// One character on a line, which is at mark (1) outside it (13.3.2, figure 13.2). Bit k of `bits` is on the line
// from start + k * bit to start + (k + 1) * bit cycles of the receiving CPU's counter. Asynchronous: the start bit
// (0), the data LSB first, the parity or multiprocessor bit, the stop bits. Clocked synchronous (13.3.4, figure
// 13.14): the eight data bits alone, each with its pulse of SCK.
struct SciChar
{
	int64_t start = 0;
	int64_t bit = 1;
	uint16_t bits = 0;
	uint8_t count = 0;

	int64_t end() const { return this->start + this->bit * this->count; }
	// The line's level at cycle t.
	bool level(int64_t t) const
	{
		if(t < this->start || t >= this->end()) return true;
		return (this->bits >> ((t - this->start) / this->bit)) & 1;
	}
};

// The character format SMR sets (13.2.5, tables 13.9 and 13.11) and the bit time BRR and CKS set (13.2.8).
struct SciFormat
{
	enum Parity : uint8_t { NONE, EVEN, ODD, MARK, SPACE };   // MARK and SPACE: a ninth bit of 1 or 0, for a sender
	bool clocked = false;    // C/A
	bool multi = false;      // MP, asynchronous only: the multiprocessor bit in the parity's place
	uint8_t data = 8;        // 7 or 8
	Parity parity = NONE;
	uint8_t stop = 1;        // 1 or 2
	int64_t bit = 1;         // CPU cycles

	// The bits of a character from its start bit to its first stop bit: what a receiver reads (the second stop bit
	// is not checked, 13.2.7, FER).
	int checked() const { return this->clocked ? 8 : 1 + this->data + (this->multi || this->parity != NONE ? 1 : 0) + 1; }

	// A character that starts at `start`, sent in this format. `mpb`: the multiprocessor bit, with multi.
	SciChar make(uint8_t value, bool mpb, int64_t start) const
	{
		SciChar c;
		c.start = start;
		c.bit = this->bit;
		if(this->clocked) { c.bits = value; c.count = 8; return c; }
		unsigned at = 1;   // bit 0 is the start bit, 0
		uint32_t bits = static_cast<uint32_t>(value & (this->data == 7 ? 0x7F : 0xFF)) << at;
		at += this->data;
		if(this->multi) { bits |= (mpb ? 1u : 0u) << at; at++; }
		else if(this->parity != NONE)
		{
			unsigned ones = 0;
			for(unsigned i = 0; i < this->data; i++) ones += (value >> i) & 1;
			// Even parity: the ones of the data and the parity bit add to an even number (13.2.5, O/E).
			const bool p = this->parity == MARK || (this->parity == EVEN && (ones & 1)) || (this->parity == ODD && !(ones & 1));
			bits |= (p ? 1u : 0u) << at;
			at++;
		}
		for(unsigned i = 0; i < this->stop; i++) bits |= 1u << (at + i);
		c.bits = static_cast<uint16_t>(bits);
		c.count = static_cast<uint8_t>(at + this->stop);
		return c;
	}
};

// Drives one SH-2's RxD. The receiver asks for what is on the line from a cycle on; nothing is taken from it, so a
// character that passes while the receiver is off or has an error is lost, as on the chip.
class SciLineIn
{
public:
	virtual ~SciLineIn() = default;
	// The first character whose end is past cycle `after`, false when the line stays at mark. `own` is the
	// receiver's format: what a sender set up to match it sends.
	virtual bool next(int64_t after, const SciFormat& own, SciChar& out) = 0;
};

}
