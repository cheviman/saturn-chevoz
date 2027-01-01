/**
 *    Name:         cart.cpp
 *    Description:  Ported from htmlsaturn (comments kept); the Action Replay's flash and Comms Link (#295) are chevoz's.
 *    Version:      0.7.0
 *    Created:      17-11-2026
 *    Modified:     01-01-2027 (0.7.0: the SAROO's 4 MB RAM cartridge, #228), 31-12-2026 (0.6.0: a cartridge that holds WAIT, #228), 27-12-2026 (#355: 0.5.0: the NetLink), 26-12-2026 (0.4.0: the flash's image, #316, and the Comms Link's PC side, #317), 21-12-2026 (0.3.0: the Action Replay, #295), 29-11-2026
 *    Author:       Sebastian Toyos
 */
#include "sh2/sh2.h"
#include "cart/cart.h"
#include "cd/cd.h"
#include "m68k/m68k.h"
#include "m68k_core/m68k_core.h"
#include "scheduler/scheduler.h"
#include "scsp/scsp.h"
#include "scu/scu.h"
#include "system_bus/system_bus.h"
#include "vdp1/vdp1.h"
#include "vdp1_worker/vdp1_worker.h"
#include "vdp2/vdp2.h"
#include "vdp2_worker/vdp2_worker.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <cctype>
#include <algorithm>
#include <string>
#include <vector>
#include <array>
#include <functional>
#include <sstream>
#include <stdexcept>
#include <memory>
#include <regex>
#include <map>

namespace saturn
{

// ==== chunk cart_00 ====
const CartSpec CART_SPECS[11] =
{
	// --- No cartridge ---
	// Yabause: the Dummy handlers return 0xFF/0xFFFF/0xFFFFFFFF and cartid=0xFF.
	{ "No cartridge", 0xFF, CART_CTG_UNMEASURED, 0, nullptr, 0 },

	// --- Backup RAM cart (external backup memory, for saves) ---
	// The "usable" size is HALF the buffer: the chip is 8-bit on a
	// 16-bit bus, so only the ODD addresses respond (same as the
	// 64 KB internal backup in bus.js, which gives 32 KB usable).
	// The type name goes by the USABLE size; in parentheses, what
	// Yabause calls it (it names it by the chip's Mbit).
	//? The sizes and the IDs of these four rows are not in the hardware manuals Sebas allows (cart.h,
	//? #32): Yabause's and Mednafen's, which agree.
	//? No row's cartridge code (ctg) is in them either: CART_CTG_UNMEASURED, the open emulators' 0 (cart.h, #38).

	// --- Action Replay (#295): Yabause's CART_PAR, index 1 ---
	// Charles MacDonald's "EMS Action Replay Plus notes" (SH-2 memory map of the cart): 256 Kbyte of flash at
	// 0x22000000 (two Atmel AT29C010A-12PC), the Comms Link's three registers, 4 Mbyte of DRAM at 0x22400000, and
	// the ID 0x5C (0x5A on early carts). The DRAM is the buffer, as the 4 MB RAM cart's; the flash is `flash`.
	//? The revised cart's ID, 0x5C, is the row's: the early carts' 0x5A is not offered until one is wanted.
	{ "Action Replay (4 MB DRAM, 256 KB flash)", 0x5C, CART_CTG_UNMEASURED, 0x400000, "dram", 0 },
	{ "Backup RAM 512 KB (4 Mbit)", 0x21, CART_CTG_UNMEASURED, 0x100000, "backup", 0x0FFFFF },
	{ "Backup RAM 1 MB (8 Mbit)", 0x22, CART_CTG_UNMEASURED, 0x200000, "backup", 0x1FFFFF },
	{ "Backup RAM 2 MB (16 Mbit)", 0x23, CART_CTG_UNMEASURED, 0x400000, "backup", 0x3FFFFF },
	{ "Backup RAM 4 MB (32 Mbit)", 0x24, CART_CTG_UNMEASURED, 0x800000, "backup", 0x7FFFFF },

	// --- RAM cart (expansion DRAM) ---
	{ "RAM cart 1 MB (8 Mbit DRAM)", 0x5A, CART_CTG_UNMEASURED, 0x100000, "dram", 0 },
	{ "RAM cart 4 MB (32 Mbit DRAM)", 0x5C, CART_CTG_UNMEASURED, 0x400000, "dram", 0 },

	// --- NetLink modem (#355): Yabause's CART_NETLINK, index 8 ---
	//? What its ID byte reads is in no source: the empty slot's 0xFF.
	{ "NetLink modem", 0xFF, CART_CTG_UNMEASURED, 0, nullptr, 0 },

	// --- ROM cart (KOF'95, Ultraman) ---
	// Yabause sets cartid=0xFF with the comment "I have no idea what the real
	// id is", and Mednafen (rom.c) simply registers no ID handler: so
	// the ID stays at open bus. Both sources agree on 0xFF.
	{ "ROM cart 2 MB (16 Mbit)", 0xFF, CART_CTG_UNMEASURED, 0x200000, "rom", 0 },

	// --- The 4 MB RAM cartridge as a SAROO serves it (#228): ID 5CH and 4 MB, answered by its FPGA (SSMaster.v:490-494
	// at v0.9), late for some reads (saroo_ram.h).
	{ "RAM cart 4 MB, SAROO (holds WAIT)", 0x5C, CART_CTG_UNMEASURED, 0x400000, "dram", 0 }
};

Cartridge::Cartridge(int type)
{
	this->type = type;
	const CartSpec& spec = CART_SPECS[type];
	if(!spec.name) throw std::runtime_error("Cartridge: unknown type " + std::to_string(type));

	this->name = spec.name;
	this->id = spec.id;          // what readId() returns
	this->ctg = spec.ctg;        // what INTBACK reports in OREG8 (#38)
	this->kind = spec.kind ? spec.kind : "";       // "dram" | "backup" | "rom" | null
	this->window = spec.win;       // window mask (backup only)

	// A single buffer per cartridge, with the alias that matches its kind.
	// The three aliases do NOT coexist: a cartridge is of a single kind.
	if(spec.size > 0)
	{
		this->buf.resize(spec.size);
	}
	else
	{
		this->buf.clear();
	}
	this->dram = (spec.kind && strcmp(spec.kind, "dram") == 0) ? this->buf.data() : nullptr;
	this->bupram = (spec.kind && strcmp(spec.kind, "backup") == 0) ? this->buf.data() : nullptr;
	this->rom = (spec.kind && strcmp(spec.kind, "rom") == 0) ? this->buf.data() : nullptr;

	// Set when the backup is written -> the orchestrator persists it.
	// Same contract as bus.backupDirty (see "HOW TO HOOK IT UP").
	this->dirty = false;

	// The Action Replay's two flash chips (#295), and the Comms Link with nothing on its other end.
	if(type == Cartridge::ACTION_REPLAY) this->flash.resize(AR_FLASH_CHIPS);
	if(type == Cartridge::NETLINK) this->netlink = std::make_unique<NetLink>();
	// The SAROO's 4 MB (#228): CS0's reads may be late. Its CS1, the ID, comes straight from the FPGA's logic with no
	// WAIT (SSMaster.v:490-494 at v0.9).
	if(type == Cartridge::RAM_4M_SAROO)
		this->holdsWait = [this](uint32_t a)
		{
			if(a >= CART_CS1_START) return false;
			const At29c010aTime time = this->_now();
			return this->saroo.late(a - CART_CS0_START, time.now, time.hz);
		};
	this->linkInput = 0;
	this->linkOutput = 0;
	this->linkByteReady = false;

	// A blank backup cart comes formatted, just like a newly bought one:
	// otherwise the BIOS sees it as corrupt and asks to format it by hand.
	if(this->bupram) this->formatBackup();
}

Cartridge::~Cartridge()
{
}

std::vector<Cartridge::PageEntry> Cartridge::pages() const
{
	std::vector<PageEntry> result;

	// A cartridge that holds WAIT gives no page: what a read gets depends on the access (#228, readWait).
	if(this->holdsWait) return result;

	// --- 4 MB RAM cart: 4 contiguous MB at 0x02400000-0x027FFFFF ---
	// Yabause DRAM32MBITCs0*: case 0x04..0x07 -> dram[addr & 0x3FFFFF].
	// Mednafen extram.c: ExtRAM_Mask = 0x3FFFFE (the same, word-aligned).
	// The Action Replay's 4 MB of DRAM (#295) sit there too, as MacDonald's notes give them (0x22400000).
	if(this->type == Cartridge::RAM_4M || this->type == Cartridge::ACTION_REPLAY)
	{
		result.push_back({ 0x02400000, 0x02800000, this->dram, 0x3FFFFF, false });
		return result;
	}

	// --- 1 MB RAM cart: it is NOT contiguous. It is TWO 512 KB halves ---
	// This is the detail that breaks everything if you guess: the low half responds
	// at 0x024xxxxx and the HIGH one at 0x026xxxxx. A game that assumes 1 MB in a row
	// starting at 0x02400000 stomps the low half with itself.
	//   Yabause DRAM8MBITCs0*:  case 0x04 -> dram[addr & 0x7FFFF]
	//                           case 0x06 -> dram[0x80000 | (addr & 0x7FFFF)]
	//   Mednafen extram.c:      ExtRAM_Mask = 0x27FFFE  (bit21 picks the half,
	//                           bits 1-18 the offset; bits 19 and 20 are not
	//                           decoded -> each half is mirrored 4 times)
	// We follow Mednafen on the mirrors: Yabause returns open bus at
	// 0x025xxxxx / 0x027xxxxx, but that is a simplification of its own. The real
	// cart does not decode A19/A20, and that is where the mirrors come from (Mednafen maps
	// 512 KB over a 2 MB window, i.e. 4 mirrors).
	// The subarray shares the ArrayBuffer: writing through the page shows up in
	// this.dram and in bufferRaw(). That is why both halves go into the
	// page table without touching the bus.js fast path.
	if(this->type == Cartridge::RAM_1M)
	{
		result.push_back({ 0x02400000, 0x02600000, this->dram, 0x7FFFF, false });
		result.push_back({ 0x02600000, 0x02800000, this->dram + 0x80000, 0x7FFFF, false });
		return result;
	}

	// --- ROM cart: 2 MB mirrored over the 32 MB of CS0, read-only ---
	// Yabause ROM16MBITCs0*: rom[addr & 0x1FFFFF] over pages 0x200-0x3FF.
	// Mednafen rom.c: SS_SetPhysMemMap(0x02000000, 0x03FFFFFF, ROM, 0x200000, false).
	if(this->type == Cartridge::ROM_16M)
	{
		result.push_back({ CART_CS0_START, CART_CS0_END, const_cast<uint8_t*>(this->rom), 0x1FFFFF, true });
		return result;
	}

	// --- Backup cart: the window is mirrored over the 16 MB of CS1 ---
	// Yabause BUP*Cs1*: bupram[addr & 0xFFFFF / 0x1FFFFF / 0x3FFFFF / 0x7FFFFF].
	// Mednafen backup.c: maps 0x04000000-0x04FFFFFF with (A >> 1) & 0x7FFFF.
	// WATCH OUT: the last page of CS1 (0x04FF0000) is left OUT on purpose,
	// because the ID register lives at 0x04FFFFFF and has to win over the
	// RAM (Yabause cs1.c checks the ID BEFORE delegating to the cartridge).
	// That page is resolved by hand by readMmio(): ID or backup, depending on the address.
	if(this->bupram)
	{
		result.push_back({ CART_CS1_START, 0x04FF0000, this->bupram, this->window, false, true });
		return result;
	}

	// No cartridge: not a single page. All of CS0/CS1 falls to the slow path and gives open bus.
	return result;
}

uint32_t Cartridge::readMmio(uint32_t addr, int size)
{
	return this->_read(addr, size);
}

void Cartridge::writeMmio(uint32_t addr, uint32_t val, int size)
{
	this->_write(addr, val, size);
}

// The console's case (cheviman/saturn-fullset#29, sdk/tests/cart_reads 0.2 on a SAROO): with CS0's external wait off,
// the first read after a jump came back with the previous read's lower half in its upper half and its lower half
// right, 00000002 read as 802A0002 after B444802A. So the held cycle doesn't wait and takes the last half-word the
// cartridge gave, and the cycle after, which the cartridge doesn't hold, takes its own. 98 % of the console's wrong
// reads were of that kind.
//? The other 2 %, seen only with the slave reading the disc, aren't modelled: the CD block's reads on the same bus may
//? change what is on the lines, and here only the cartridge's reads do (not the CD block's, nor any write).
//? Only longword reads were measured: a held word takes the last half-word, a held byte its lane of it.
//? The SAROO alone was measured, on CS0: CS1 and any other cartridge that holds WAIT are taken to do the same.
uint32_t Cartridge::readWait(uint32_t addr, int size, bool externalWait)
{
	const uint32_t first = addr & ~1u;
	uint32_t value = 0;
	// A long is read whole and then handed out by cycles: the ID at CS1's end answers a long that no two words give.
	const uint32_t whole = size == 4 ? this->_read(first, 4) : this->_read(first, 2);
	for(int done = 0; done < size; done += 2)
	{
		const uint32_t at = first + static_cast<uint32_t>(done);
		const uint16_t data = static_cast<uint16_t>(size == 4 && done == 0 ? whole >> 16 : whole);
		const bool held = this->holdsWait(at);
		// The SAROO's CS1 isn't its SDRAM: never late, and its output register for CS0 stays as it was
		// (cachebus.v:53-111 at v0.9).
		const bool aside = this->type == Cartridge::RAM_4M_SAROO && at >= CART_CS1_START;
		if((externalWait || !held) && !aside) this->heldData = data;
		value = (value << 16) | (aside ? data : this->heldData);
	}
	if(size == 1) return (addr & 1) ? (value & 0xFF) : (value >> 8);
	return value;
}

uint32_t Cartridge::_read(uint32_t addr, int size)
{
	uint32_t a = addr & 0x07FFFFFF;   // same masking as bus.js (cached mirrors)

	// The Action Replay's flash and Comms Link (#295): byte by byte, each byte the lane it is on.
	if(!this->flash.empty() && a >= CART_CS0_START && a < AR_DRAM_START)
	{
		const At29c010aTime time = this->_now();
		uint32_t v = 0;
		for(int i = 0; i < size; i++) v = (v << 8) | this->_arByteRead(a + i - CART_CS0_START, time);
		return v;
	}

	// ---------------- CS1: backup cart + ID register ----------------
	if(a >= CART_CS1_START && a < CART_CS1_END)
	{
		// The ID wins over whatever is mapped below (Yabause cs1.c).
		uint32_t off = a & 0xFFFFFF;
		if(size == 1 && off == 0xFFFFFF) return this->id;
		if(size == 2 && off == 0xFFFFFE) return (0xFF00 | this->id) & 0xFFFF;
		if(size == 4 && off == 0xFFFFFC) return (0xFF00FF00 | (static_cast<uint32_t>(this->id) << 16) | this->id) & 0xFFFFFFFF;

		if(this->bupram) return this->_readBuf(this->buf, a, this->window, size);
		return this->_busOpen(size);
	}

	// ---------------- CS0: RAM cart / ROM cart ----------------
	if(a >= CART_CS0_START && a < CART_CS0_END)
	{
		if(this->rom) return this->_readBuf(this->buf, a, 0x1FFFFF, size);

		if(this->dram)
		{
			uint32_t o = this->_offsetDram(a);
			if(o == 0xFFFFFFFF) return this->_busOpen(size);   // outside the cart window
			return this->_readBufOffset(this->buf, o, size);
		}
	}

	// Outside the slot, or no cartridge: open bus.
	return this->_busOpen(size);
}
// ==== chunk cart_01 ====
void Cartridge::_write(uint32_t addr, uint32_t val, int size)
{
	const uint32_t a = addr & 0x07FFFFFF;

	if(a >= CART_CS1_START && a < CART_CS1_END)
	{
		// Writing the ID register does nothing (Yabause cs1.c Cs1Write*).
		const uint32_t off = a & 0xFFFFFF;
		if(size == 1 && off == 0xFFFFFF) return;
		if(size == 2 && off == 0xFFFFFE) return;
		if(size == 4 && off == 0xFFFFFC) return;

		if(this->bupram)
		{
			this->_writeBuf(this->buf, a, this->window, val, size);
			this->dirty = true;   // it has to be persisted (same contract as bus.backupDirty)
		}
		return;
	}

	if(!this->flash.empty() && a >= CART_CS0_START && a < AR_DRAM_START)
	{
		const At29c010aTime time = this->_now();
		for(int i = 0; i < size; i++)
			this->_arByteWrite(a + i - CART_CS0_START, static_cast<uint8_t>(val >> ((size - 1 - i) * 8)), time);
		return;
	}

	if(a >= CART_CS0_START && a < CART_CS0_END)
	{
		if(this->rom) return;   // the ROM cart is read-only

		if(this->dram)
		{
			const uint32_t o = this->_offsetDram(a);
			if(o == 0xFFFFFFFF) return;   // outside the window: the write is lost
			this->_writeBufOffset(this->buf, o, val, size);
		}
	}
}

// ==================================================================
//   ACTION REPLAY (#295)
// ==================================================================

At29c010aTime Cartridge::_now() const
{
	if(this->clock) return this->clock();
	return At29c010aTime{ 0, 0 };
}

// The block of CS0's low 4 Mbyte an offset is in: A20-A19 pick the flash or one of the Comms Link's registers.
//? MacDonald's notes give the flash at 0x22000000-0x2203FFFF mirrored every 256 Kbyte and the registers at
//? 0x22080001, 0x22100001 and 0x22180001; the decode that fits them is A20-A19 over 0x22000000-0x221FFFFF, the
//? flash's 256 Kbyte twice in its block. What answers at 0x22200000-0x223FFFFF (A21 high) is not given: open bus.
static uint32_t arBlock(uint32_t offset) { return (offset >> AR_BLOCK_SHIFT) & AR_BLOCK_MASK; }

// The PC writes its next byte once its last one is answered (the flag clear): INPUT takes it and the flag goes to 1.
// MacDonald's notes give the flag's two edges, the PC's write and the Saturn's, not the times between them.
//? STB's and ACK's timings are not in the notes: the PC is taken as one that waits for the ACK and writes at once,
//? the byte there at the Saturn's next read of STATUS or INPUT. So nothing is written over an unanswered byte, which
//? a PC that doesn't wait could do on a card.
void Cartridge::_linkPoll()
{
	if(this->linkByteReady || !this->linkFromPc) return;
	uint8_t byte = 0;
	if(!this->linkFromPc(byte)) return;
	this->linkInput = byte;
	this->linkByteReady = true;
}

uint8_t Cartridge::_arByteRead(uint32_t offset, const At29c010aTime& time)
{
	if(offset >= AR_DECODED_END) return 0xFF;
	const uint32_t block = arBlock(offset);
	if(block == AR_BLOCK_FLASH)
	{
		// Two 8-bit chips that fill 256 Kbyte of the 16-bit bus: one per byte lane, each seeing the bus's word
		// address, its A0 the bus's A1 (libjanus's flash/map.h, FLASH_CHIP_ADDRESS_SHIFT, cheviman/saturn-fullset#892,
		// and sdk/tests/flash's model reason it the same way). The SH-2 is big-endian: the even byte is chip 0.
		//? The wiring of the address lines is not measured on a cartridge.
		return this->flash[offset & 1].read(offset >> 1, time);
	}
	//? Only the register's own address, the odd byte MacDonald's notes give, answers: whether the card decodes
	//? fewer lines (and the register repeats over its block) is not given. Every other byte of a register's block
	//? is open bus.
	if((offset & AR_REGISTER_OFFSET_MASK) != AR_REGISTER_OFFSET) return 0xFF;
	// The PC writes on its own time: what it has sent is looked for at the reads that could see it. INPUT's too,
	// since a program may read it without STATUS first (libjanus's arp_sync_nonblock).
	if(block == AR_BLOCK_STATUS || block == AR_BLOCK_INPUT) this->_linkPoll();
	// STATUS: bit 0 the card's flag, the other seven read 1 (MacDonald's notes, Comms Link details, as libjanus's
	// arp.c and sdk/tests/arp's model have it: ARP_STATUS_BYTE_READY).
	if(block == AR_BLOCK_STATUS) return static_cast<uint8_t>(AR_STATUS_ONES | (this->linkByteReady ? AR_STATUS_BYTE_READY : 0));
	// INPUT: the byte the PC wrote; a read changes nothing (the notes' table of the flags by access).
	if(block == AR_BLOCK_INPUT) return this->linkInput;
	//? OUTPUT is written, not read: what a read of it gives is not in the notes. Open bus.
	return 0xFF;
}

void Cartridge::_arByteWrite(uint32_t offset, uint8_t value, const At29c010aTime& time)
{
	if(offset >= AR_DECODED_END) return;
	const uint32_t block = arBlock(offset);
	if(block == AR_BLOCK_FLASH)
	{
		//? A byte write reaches its lane's chip alone: that the cart gives each chip its own write strobe is not in
		//? the notes. A word write reaches both, as libjanus's command words (0x9090) expect.
		this->flash[offset & 1].write(offset >> 1, value, time);
		return;
	}
	if((offset & AR_REGISTER_OFFSET_MASK) != AR_REGISTER_OFFSET) return;
	// OUTPUT: the card latches the byte and clears its flag (the notes: a Saturn write of the data port clears it).
	if(block == AR_BLOCK_OUTPUT)
	{
		this->linkOutput = value;
		this->linkByteReady = false;
		if(this->linkToPc) this->linkToPc(value);
	}
	//? A write to STATUS or INPUT is in neither of MacDonald's notes: dropped (libjanus's arp.c, #205, writes none).
}

void Cartridge::powerOn()
{
	for(At29c010a& chip : this->flash) chip.powerOn();
	//? What the Comms Link's latches hold at power on is not in the notes: 0, and no byte from the PC.
	this->linkInput = 0;
	this->linkOutput = 0;
	this->linkByteReady = false;
	this->heldData = 0;
	if(this->netlink) this->netlink->reset();
}

std::vector<uint8_t> Cartridge::flashImage() const
{
	std::vector<uint8_t> image(this->flash.empty() ? 0 : AR_FLASH_IMAGE_BYTES);
	// The lane of _arByteRead: the image's byte i is chip i & 1's byte i >> 1.
	for(size_t i = 0; i < image.size(); i++) image[i] = this->flash[i & 1].array[i >> 1];
	return image;
}

void Cartridge::setFlashImage(const std::vector<uint8_t>& image)
{
	if(this->flash.empty() || image.size() != AR_FLASH_IMAGE_BYTES) return;
	for(size_t i = 0; i < image.size(); i++) this->flash[i & 1].array[i >> 1] = image[i];
}

void Cartridge::settleFlash()
{
	const At29c010aTime time = this->_now();
	for(At29c010a& chip : this->flash) chip.settle(time);
}

uint8_t Cartridge::peekByte(uint32_t addr)
{
	// The flash's chip by its peek (a read toggles I/O6 in a program cycle, and may end one); the rest of the slot's
	// reads change nothing.
	const uint32_t a = addr & 0x07FFFFFF;
	if(!this->flash.empty() && a >= CART_CS0_START && a < AR_DRAM_START)
	{
		const uint32_t offset = a - CART_CS0_START;
		if(offset < AR_DECODED_END && arBlock(offset) == AR_BLOCK_FLASH) return this->flash[offset & 1].peek(offset >> 1, this->_now());
	}
	// The debugger's read takes no byte from the PC: the link is set aside for it (#317).
	std::function<bool(uint8_t&)> link;
	link.swap(this->linkFromPc);
	const uint8_t value = static_cast<uint8_t>(this->_read(addr, 1));
	link.swap(this->linkFromPc);
	return value;
}

// Translates a CS0 address to the offset inside the DRAM buffer.
// Returns 0xFFFFFFFF if the address does not fall in the cartridge window.
//ok, 16-07-2026
uint32_t Cartridge::_offsetDram(uint32_t a) const
{
	// Both RAM carts live in the SAME window: 0x02400000-0x027FFFFF.
	if(a < 0x02400000 || a >= 0x02800000) return 0xFFFFFFFF;

	// 4 MB: 4 contiguous MB, no holes.
	if(this->type == Cartridge::RAM_4M || this->type == Cartridge::RAM_4M_SAROO || this->type == Cartridge::ACTION_REPLAY)
		return a & 0x3FFFFF;

	// 1 MB: bit21 picks the 512 KB half; bits 19 and 20 are not decoded
	// (hence the mirrors). Equivalent to Mednafen's ExtRAM_Mask = 0x27FFFE,
	// but compacted into a 1 MB buffer instead of a 4 MB one.
	return ((a & 0x200000) ? 0x80000 : 0) | (a & 0x7FFFF);
}

// ---- big-endian access helpers ----
// They mask byte by byte like bus.js (b[(a + i) & m]), so the slow
// path and the page table give the same result at the end of the buffer too.

uint32_t Cartridge::_readBuf(const std::vector<uint8_t>& buf, uint32_t a, uint32_t mask, int size) const
{
	uint32_t v = 0;
	for(int i = 0; i < size; i++) v = ((v << 8) | buf[(a + i) & mask]) & 0xFFFFFFFF;
	return v;
}

void Cartridge::_writeBuf(std::vector<uint8_t>& buf, uint32_t a, uint32_t mask, uint32_t val, int size)
{
	for(int i = 0; i < size; i++)
		buf[(a + i) & mask] = (val >> ((size - 1 - i) * 8)) & 0xFF;
}

// Variants with the offset already resolved (the 1 MB DRAM cannot be expressed with
// a single mask: the half is picked by bit21).
uint32_t Cartridge::_readBufOffset(const std::vector<uint8_t>& buf, uint32_t o, int size) const
{
	uint32_t v = 0;
	const uint32_t m = buf.size() - 1;
	for(int i = 0; i < size; i++) v = ((v << 8) | buf[(o + i) & m]) & 0xFFFFFFFF;
	return v;
}

void Cartridge::_writeBufOffset(std::vector<uint8_t>& buf, uint32_t o, uint32_t val, int size)
{
	const uint32_t m = buf.size() - 1;
	for(int i = 0; i < size; i++)
		buf[(o + i) & m] = (val >> ((size - 1 - i) * 8)) & 0xFF;
}

// Open bus: with nobody answering, the lines stay high.
// Yabause DummyCs0Read*: 0xFF / 0xFFFF / 0xFFFFFFFF.
uint32_t Cartridge::_busOpen(int size) const
{
	if(size == 1) return 0xFF;
	if(size == 2) return 0xFFFF;
	return 0xFFFFFFFF;
}

// ==================================================================
//   BACKUP: format and persistence
// ==================================================================

// Leaves the backup cart like one freshly formatted by the BIOS: the signature "BackUpRam Format"
// repeated over the whole first block (cart.h has its size for each cartridge) in the ODD bytes, with
// the EVEN ones at 0xFF, and the rest of the area at even=0xFF / odd=0x00. It was ported from
// FormatBackupRam (Yabause memory.c), which repeats it 4 times whatever the cartridge: 64 bytes, the
// internal memory's block and not a cartridge's (#132). sdk/tests/save.py checks it byte for byte
// against the BIOS's own format.
//? That format ran on blankBackup()'s zeros: whether it clears what an already used cartridge holds
//? past the first block is not measured.
//ok, 29-11-2026
void Cartridge::formatBackup()
{
	if(!this->bupram) return;
	auto& b = this->buf;
	const size_t n = b.size();
	const char* f = CART_SIGNATURE_BACKUP;
	const size_t f_len = strlen(f);
	const size_t signature = this->type == BACKUP_4M ? CART_BACKUP_SIGNATURE_BYTES_32MBIT : CART_BACKUP_SIGNATURE_BYTES;

	for(size_t c = 0; c < n / 2; c++)
	{
		b[c * 2]     = 0xFF;                                                             // even: open bus
		b[c * 2 + 1] = c < signature ? static_cast<uint8_t>(f[c % f_len]) : 0x00;        // odd: the signature, then empty
	}

	this->dirty = true;
}

// Leaves the backup cart as nothing has formatted it yet (chevoz_headless --unformatted, #32): the area
// formatBackup() leaves empty, without the signature, so the BIOS finds no format and doing it is its own
// work. The even bytes stay 0xFF, the open bus formatBackup() gives them.
//? What a cart's memory holds before its first format is not in the manuals Sebas allows: 0x00 in the
//? odd bytes, as formatBackup() leaves the area past the signature, until a cartridge on the bench says.
//ok, 22-11-2026
void Cartridge::blankBackup()
{
	if(!this->bupram) return;
	auto& b = this->buf;
	for(size_t i = 0; i < b.size(); i += 2) { b[i] = 0xFF; b[i + 1] = 0x00; }
	this->dirty = false;
}

// Does it have the format signature? (for the UI: "formatted / unformatted")
bool Cartridge::estaFormatted() const
{
	if(!this->bupram) return false;
	const char* f = CART_SIGNATURE_BACKUP;
	const size_t f_len = strlen(f);
	for(size_t c = 0; c < f_len; c++)
		if(this->buf[1 + c * 2] != static_cast<uint8_t>(f[c])) return false;
	return true;
}

// Bytes used in the usable area (the non-zero odd ones). Approximation for the UI,
// same as index.html's countBackupUsed().
size_t Cartridge::backupUsed() const
{
	if(!this->bupram) return 0;
	size_t used = 0;
	for(size_t i = 1; i < this->buf.size(); i += 2) if(this->buf[i] != 0) used++;
	return used;
}

// The orchestrator flushes the buffer to IndexedDB and clears the mark.
void Cartridge::clearDirty() { this->dirty = false; }

// ==================================================================
//   RAW BUFFER ACCESS (export/import to a file, IndexedDB)
// ==================================================================

// The cartridge's buffer as is, to persist or export it. null if there is none.
// It is the LIVE buffer, not a copy: to save it, do .slice() (same as
// index.html's saveBackupSiDirty() with bus.backupRam).
const uint8_t* Cartridge::bufferRaw() const
{
	return this->buf.empty() ? nullptr : this->buf.data();
}

// Loads raw bytes into the cartridge (file import, IndexedDB restore,
// or the KOF'95 / Ultraman ROM). Copies whatever fits and reports if it does not match.
//ok, 16-07-2026
bool Cartridge::loadBuffer(const uint8_t* bytes, size_t n)
{
	if(this->buf.empty() || !bytes || n == 0) return false;
	const size_t copy_n = std::min(n, this->buf.size());
	std::copy_n(bytes, copy_n, this->buf.begin());
	this->dirty = true;
	return copy_n == this->buf.size();   // false = the file was not the expected size
}

// Usable size in bytes: the backup only uses the odd ones, the rest use everything.
size_t Cartridge::utilSize() const
{
	if(this->buf.empty()) return 0;
	return this->bupram ? (this->buf.size() >> 1) : this->buf.size();
}

// ==================================================================
//   GAME DATABASE: which cartridge each disc asks for
// ==================================================================

// Ported from Mednafen's database (mednafen/ss/db.c). The key is the product
// number in the disc header (offset 0x20 of the first sector, which
// cd.js already parses). The ones marked "required" DO NOT BOOT without the cartridge.
//
// It lets the orchestrator pick the cartridge on its own when mounting a disc,
// instead of the user guessing (see "HOW TO HOOK IT UP", patch 5).
//ok, 16-07-2026
int Cartridge::typeForSerial(const std::string& serial)
{
	if(serial.empty()) return Cartridge::NONE;
	std::string s = serial;
	for(char& c : s) c = std::toupper(static_cast<unsigned char>(c));
	// Trim leading and trailing whitespace
	size_t start = s.find_first_not_of(" \t\n\r");
	if(start == std::string::npos) return Cartridge::NONE;
	size_t end = s.find_last_not_of(" \t\n\r");
	s = s.substr(start, end - start + 1);

	static const std::unordered_map<std::string, int> CART_GAMES = {
		// --- 1 MB RAM cart ---
		{"T-1521G",   Cartridge::RAM_1M},   // Astra Superstars (Japan)
		{"T-9904G",   Cartridge::RAM_1M},   // Cotton 2 (Japan)
		{"T-1217G",   Cartridge::RAM_1M},   // Cyberbots (Japan)
		{"GS-9107",   Cartridge::RAM_1M},   // Fighter's History Dynamite (Japan)   [required]
		{"T-20109G",  Cartridge::RAM_1M},   // Friends (Japan)
		{"T-14411G",  Cartridge::RAM_1M},   // Groove on Fight (Japan)              [required]
		{"T-7032H-50",Cartridge::RAM_1M},   // Marvel Super Heroes (Europe)
		{"T-1215G",   Cartridge::RAM_1M},   // Marvel Super Heroes (Japan)
		{"T-3111G",   Cartridge::RAM_1M},   // Metal Slug (Japan)                   [required]
		{"T-22205G",  Cartridge::RAM_1M},   // Noel 3 (Japan)
		{"T-20114G",  Cartridge::RAM_1M},   // Pia Carrot e Youkoso!! 2 (Japan)
		{"T-3105G",   Cartridge::RAM_1M},   // Real Bout Garou Densetsu (Japan)     [required; incompatible with the 4 MB one]
		{"T-99901G",  Cartridge::RAM_1M},   // Real Bout Garou Densetsu Demo        [required; incompatible with the 4 MB one]
		{"T-3119G",   Cartridge::RAM_1M},   // Real Bout Garou Densetsu Special     [required]
		{"T-3116G",   Cartridge::RAM_1M},   // Samurai Spirits - Amakusa Kourin     [required; incompatible with the 4 MB one]
		{"T-3104G",   Cartridge::RAM_1M},   // Samurai Spirits - Zankurou Musouken  [required]
		{"610636008", Cartridge::RAM_1M},   // Tech Saturn 1997.6 (Japan)
		{"T-16509G",  Cartridge::RAM_1M},   // Super Real Mahjong P7 (Japan)
		{"T-16510G",  Cartridge::RAM_1M},   // Super Real Mahjong P7 (Japan)
		{"T-3108G",   Cartridge::RAM_1M},   // The King of Fighters '96 (Japan)     [required]
		{"T-3121G",   Cartridge::RAM_1M},   // The King of Fighters '97 (Japan)     [required]
		{"T-1515G",   Cartridge::RAM_1M},   // Waku Waku 7 (Japan)                  [required]

		// --- 4 MB RAM cart ---
		{"T-1245G",   Cartridge::RAM_4M},   // Dungeons and Dragons Collection      [required: "Shadow over Mystara"]
		{"T-1248G",   Cartridge::RAM_4M},   // Final Fight Revenge (Japan)          [required]
		{"T-1238G",   Cartridge::RAM_4M},   // Marvel Super Heroes vs. Street Fighter [required]
		{"T-1230G",   Cartridge::RAM_4M},   // Pocket Fighter (Japan)
		{"T-1246G",   Cartridge::RAM_4M},   // Street Fighter Zero 3 (Japan)        [required]
		{"T-1229G",   Cartridge::RAM_4M},   // Vampire Savior (Japan)               [required]
		{"T-1226G",   Cartridge::RAM_4M},   // X-Men vs. Street Fighter (Japan)     [required]

		// --- ROM cart (the dump of the cartridge ROM has to be supplied) ---
		{"MK-81088",  Cartridge::ROM_16M},  // The King of Fighters '95 (Europe)    [required]
		{"T-3101G",   Cartridge::ROM_16M},  // The King of Fighters '95 (Japan)     [required]
		{"T-13308G",  Cartridge::ROM_16M},  // Ultraman - Hikari no Kyojin Densetsu [required]

		// --- Backup cart (not required: it only enables/fixes saves) ---
		{"T-16804G",  Cartridge::BACKUP_512K},  // Dezaemon 2 (Japan)      - allows saving
		{"T-26104G",  Cartridge::BACKUP_512K},  // Kouryuu Sangoku Engi (Japan)
		{"GS-9197",   Cartridge::BACKUP_512K},  // Sega Ages - Galaxy Force II - saves replays
		// These TWO hang if a RAM cart is inserted (Mednafen db.c warns about it):
		// mapping them to the backup is precisely the way to make sure no RAM cart is left in.
		{"GS-9123",   Cartridge::BACKUP_512K},  // Die Hard Trilogy (Japan)
		{"T-16103H",  Cartridge::BACKUP_512K}   // Die Hard Trilogy (Europe/USA)
	};

	auto it = CART_GAMES.find(s);
	if(it == CART_GAMES.end()) return Cartridge::NONE;
	return it->second;
}

// Readable name of a type (for the UI and the logs).
const char* Cartridge::nameOfType(int type)
{
	if(type < 0 || type >= 11) {
		static thread_local char buf[64];
		snprintf(buf, sizeof(buf), "unknown (%d)", type);
		return buf;
	}
	return CART_SPECS[type].name;
}

// ID returned by a type, without having to instantiate it.
uint8_t Cartridge::idOfType(int type)
{
	if(type < 0 || type >= 11) return 0xFF;
	return CART_SPECS[type].id;
}

}
