/**
 *    Name:         cart.h
 *    Description:  Sega Saturn A-bus cartridge emulation (DRAM, Backup RAM, ROM); a line-for-line port of htmlsaturn's cart.js.
 *    Version:      0.7.0
 *    Created:      16-11-2026
 *    Modified:     01-01-2027 (0.7.0: the SAROO's 4 MB RAM cartridge, #228), 31-12-2026 (0.6.0: a cartridge that holds WAIT, #228), 27-12-2026 (#355: 0.5.0: the NetLink), 26-12-2026 (0.4.0: the flash's image, #316, and the Comms Link's PC side, #317), 21-12-2026 (0.3.0: the Action Replay, #295), 23-11-2026
 *    Author:       Sebastian Toyos
 */

#pragma once

#include <cstdint>
#include <cstddef>
#include <vector>
#include <string>
#include <array>
#include <functional>
#include <memory>

#include "cart/at29c010a.h"
#include "cart/netlink.h"
#include "cart/saroo_ram.h"

namespace saturn {

class StateIo;   // machine/state_io.h: the save state's walk (#91)

// ===================== A-bus map =====================
// The cartridge slot hangs off two A-bus chip-selects. The ranges come
// from Yabause memory.c (MappedMemoryInit), which fills the handler table like this:
//   FillMemoryArea(sh2, 0x200, 0x3FF, CartridgeArea->Cs0*)  -> CS0
//   FillMemoryArea(sh2, 0x400, 0x4FF, Cs1*)                 -> CS1
// The indices are 64 KB pages (addr >> 16), same as the bus.js table.
static constexpr uint32_t CART_CS0_START = 0x02000000;   // CS0: 32 MB. The DRAM and the ROM cart live here.
static constexpr uint32_t CART_CS0_END = 0x04000000;
static constexpr uint32_t CART_CS1_START = 0x04000000;   // CS1: 16 MB. The backup cart and the ID live here.
static constexpr uint32_t CART_CS1_END = 0x05000000;

// Cartridge ID register: it is the LAST byte of CS1 (Yabause cs1.c).
// The BIOS and the games read it to know which cartridge is inserted; if the ID is not
// the one they expect, they do not detect the cartridge and do not boot.
// Mednafen confirms it from the other side (extram.c / backup.c):
//   if((A & ~1) == 0x04FFFFFE) *DB = Cart_ID;
static constexpr uint32_t CART_ADDR_ID = 0x04FFFFFF;

// Signature the BIOS expects at the start of a formatted backup memory.
// It goes in the ODD bytes; the even ones are open bus (0xFF).
static constexpr const char* CART_SIGNATURE_BACKUP = "BackUpRam Format";

// Bytes of memory (odd bytes of the buffer) the signature fills, over and over: the whole first block. Measured on
// what the US BIOS 1.01a's own format leaves in each backup cartridge started with --unformatted, and equal to the
// block size its status call gives (sdk/tests/save.py's format cases, 29-11-2026, #132): 512 in the 4, 8 and 16 Mbit
// cartridges, 1,024 in the 32 Mbit one.
//? Not compared with a cartridge formatted on a console.
static constexpr size_t CART_BACKUP_SIGNATURE_BYTES = 512;
static constexpr size_t CART_BACKUP_SIGNATURE_BYTES_32MBIT = 1024;

// ===================== Type table =====================
// One row per cartridge type:
//   id     value returned by the ID register (0x04FFFFFF). CRITICAL.
//   size   size of the buffer to allocate, in bytes.
//   kind   "dram" (CS0) | "backup" (CS1) | "rom" (CS0, read-only) | null.
//   win    address window mask (backup only).
//
// The IDs are verified in BOTH sources and they match:
//   Yabause cs0.c CartInit:  DRAM8MBIT=0x5A  DRAM32MBIT=0x5C
//                            BACKUPRAM 4/8/16/32 Mbit = 0x21/0x22/0x23/0x24
//                            CART_NONE (default) = 0xFF
//   Mednafen extram.c:       R4MiB ? 0x5C : 0x5A
//   Mednafen backup.c:       0x21
//
// What the hardware manuals say (#32): the slot is the SCU's A-bus CS0 (32 Mbyte at 0x02000000) and
// CS1 (16 Mbyte at 0x04000000) regions (SCU User's Manual, third version, Figure 1.3 "SCU Mapping",
// p. 4), and the SMPC reports a two-bit cartridge code, CTG1 and CTG0, in bits 1-0 of OREG8 with bits
// 7-2 at 0 (SMPC User's Manual ST-169-R1, INTBACK's result, p. 39).
//? Neither manual gives the backup carts' sizes or the byte the ID register returns: the rows' size
//? and id are Yabause's and Mednafen's, which agree, until a cartridge on the bench says.

// OREG8's cartridge code (#38): INTBACK's status gives only CTG1 and CTG0, in bits 1-0, with bits 7-2 at
// 0 (ST-169-R1, OREG8 20100031H, p. 39; Technical Bulletin's INTBACK table says the same). It is not the ID
// register's byte: that one is read on the A-bus, at CART_ADDR_ID.
static constexpr uint8_t CART_CTG_MASK = 0x03;
//? Which code each cartridge gives, and the slot's code with nothing in it, are in no manual Sebas allows:
//? p. 39 names the two bits and nothing more. Every row, the empty slot's included, carries 0, which is what
//? Ymir (smpc.cpp, "TODO: read cartridge code from cartridge"), Mednafen (smpc.cpp, "TODO FIXME: Cartridge
//? code?") and Yabause (smpc.c, "FIXME : random value") report for any cartridge. A console with each
//? cartridge in the slot is what settles it; the SAROO sits in that slot itself, so the empty slot needs
//? another way to boot a disc. Measured so far: the SAROO cartridge reads 01 in OREG8 (sdk/tests/cdres, 04-12-2026,
//? #152); the native has no SAROO row yet (cheviman/saroo-clone#3-cheviman/saroo-clone#6).
static constexpr uint8_t CART_CTG_UNMEASURED = 0x00;

// ===================== The Action Replay (#295) =====================
// Charles MacDonald's "EMS Action Replay Plus notes" (SH-2 memory map of the cart; the Comms Link details): the
// flash at 0x22000000-0x2203FFFF mirrored every 256 Kbyte, the Comms Link's OUTPUT at 0x22080001, STATUS at
// 0x22100001 and INPUT at 0x22180001, the DRAM at 0x22400000. The offsets are from CS0's start.
static constexpr size_t AR_FLASH_CHIPS = 2;                   // two AT29C010A-12PC, one per byte lane
// The flash's image (--cart-flash, #316): both chips interleaved as the bus sees them, the even byte chip 0.
//? A dump of a cartridge is what says its file's byte order: none has been compared. The bus's is taken.
static constexpr size_t AR_FLASH_IMAGE_BYTES = AR_FLASH_CHIPS * AT29C010A_SIZE;
static constexpr uint32_t AR_DRAM_START = 0x02400000;
static constexpr uint32_t AR_DECODED_END = 0x00200000;        // A21 high: nothing the notes give (cart.cpp's arBlock)
static constexpr uint32_t AR_BLOCK_SHIFT = 19;                // A20-A19 pick the block
static constexpr uint32_t AR_BLOCK_MASK = 3;
static constexpr uint32_t AR_BLOCK_FLASH = 0;
static constexpr uint32_t AR_BLOCK_OUTPUT = 1;                // 0x22080001
static constexpr uint32_t AR_BLOCK_STATUS = 2;                // 0x22100001
static constexpr uint32_t AR_BLOCK_INPUT = 3;                 // 0x22180001
static constexpr uint32_t AR_REGISTER_OFFSET_MASK = 0x7FFFF;  // a register's address inside its block
static constexpr uint32_t AR_REGISTER_OFFSET = 1;
static constexpr uint8_t AR_STATUS_BYTE_READY = 0x01;         // STATUS's bit 0, the card's flag
static constexpr uint8_t AR_STATUS_ONES = 0xFE;               // STATUS's other seven bits read 1

struct CartSpec {
    const char* name;
    uint8_t id;
    uint8_t ctg;      // the cartridge code INTBACK reports in OREG8's bits 1-0 (CART_CTG_MASK, #38)
    size_t size;
    const char* kind; // "dram" | "backup" | "rom" | nullptr
    uint32_t win;
};

// The table is defined in cart.cpp to allow for string literals and static initialization.
extern const CartSpec CART_SPECS[11];

class Cartridge
{
public:
	// The save state's walk (#91): every member that changes while the machine runs, saved and loaded in one order.
	void serialize(StateIo& s);
    // ---- Types. The values are Yabause's (cs0.h) on purpose, so that
    //      a save state or a log can be compared against that source. ----
    static constexpr int NONE     = 0;   // CART_NONE
    static constexpr int ACTION_REPLAY = 1;   // CART_PAR (#295)
    static constexpr int BACKUP_512K = 2;   // CART_BACKUPRAM4MBIT   (4 Mbit  -> 512 KB usable)
    static constexpr int BACKUP_1M   = 3;   // CART_BACKUPRAM8MBIT   (8 Mbit  -> 1 MB usable)
    static constexpr int BACKUP_2M   = 4;   // CART_BACKUPRAM16MBIT  (16 Mbit -> 2 MB usable)
    static constexpr int BACKUP_4M   = 5;   // CART_BACKUPRAM32MBIT  (32 Mbit -> 4 MB usable)
    static constexpr int RAM_1M      = 6;   // CART_DRAM8MBIT
    static constexpr int RAM_4M      = 7;   // CART_DRAM32MBIT
    static constexpr int NETLINK     = 8;   // CART_NETLINK (#355)
    static constexpr int ROM_16M     = 9;   // CART_ROM16MBIT
    // Not one of Yabause's: the 4 MB RAM cartridge as a SAROO serves it, which holds WAIT (#228, saroo_ram.h).
    static constexpr int RAM_4M_SAROO = 10;

    // type: one of the constants above. Without an argument -> no cartridge.
    //ok, 16-07-2026
    explicit Cartridge(int type = NONE);
    ~Cartridge();

    // ==================================================================
    //   PAGE TABLE (the fast path)
    // ==================================================================

    // Returns the cartridge's memory ranges in the format eaten by bus.js's
    // _buildPages(): 64 KB pages with {buf, mask, ro}, where
    // byte(a) = buf[a & mask]. bus.js installs them as is (see "HOW TO HOOK IT UP").
    //
    // Everything this table does NOT cover (open bus, the ID register, the tail
    // of the backup) falls to the slow path: _mmioRead/_mmioWrite -> readMmio().
    // The two paths must ALWAYS give the same result; cart.test.mjs verifies it.
    //ok, 16-07-2026
    struct PageEntry {
        uint32_t start;
        uint32_t end;
        uint8_t* buf;
        uint32_t mask;
        bool ro;
        bool backup = false; // backup RAM (bytes at odd addresses)
    };
    std::vector<PageEntry> pages() const;

    // ==================================================================
    //   MMIO (the slow path)
    // ==================================================================

    // Entry point for bus MMIO reads, delegating to _read.
    uint32_t readMmio(uint32_t addr, int size);
    // The byte a program's read would give now, with what the read changes put back (the debugger's, #166).
    uint8_t peekByte(uint32_t addr);
    // Entry point for bus MMIO writes, delegating to _write.
    void writeMmio(uint32_t addr, uint32_t val, int size);

    // ==================================================================
    //   WAIT (#228)
    // ==================================================================

    // Whether the cartridge's data is late on the 16-bit read cycle at this address: it holds the A-bus's WAIT low past
    // where the SCU takes the data when it doesn't listen. Asked once for each cycle, in order: a longword is two. The
    // timing is the holder's. Set by RAM_4M_SAROO (saroo_ram.h) and by a test, before putCartridge; empty in every
    // other cartridge. With it set no page is given, so that every read passes here.
    std::function<bool(uint32_t)> holdsWait;
    // A read of a cartridge with holdsWait, under the SCU's external wait of its space (scu/abus.h). With it effective
    // the SCU waits and the read gets the data; without it the SCU takes what is on the data lines meanwhile.
    uint32_t readWait(uint32_t addr, int size, bool externalWait);

    // ==================================================================
    //   Core Read/Write
    // ==================================================================

    uint32_t _read(uint32_t addr, int size);
    void _write(uint32_t addr, uint32_t val, int size);

    // ==================================================================
    //   Helpers
    // ==================================================================

    uint32_t _offsetDram(uint32_t a) const;
    uint32_t _readBuf(const std::vector<uint8_t>& buf, uint32_t a, uint32_t mask, int size) const;
    void _writeBuf(std::vector<uint8_t>& buf, uint32_t a, uint32_t mask, uint32_t val, int size);
    uint32_t _readBufOffset(const std::vector<uint8_t>& buf, uint32_t o, int size) const;
    void _writeBufOffset(std::vector<uint8_t>& buf, uint32_t o, uint32_t val, int size);
    uint32_t _busOpen(int size) const;

    // ==================================================================
    //   Backup RAM Management
    // ==================================================================

    void formatBackup();
    // Leaves the backup cart as nothing has formatted it yet, so formatting it is the BIOS's own work
    // (chevoz_headless --unformatted, #32).
    void blankBackup();
    bool estaFormatted() const;
    size_t backupUsed() const;

    // ==================================================================
    //   Persistence / State
    // ==================================================================

    // Sets the dirty flag to false after the buffer has been flushed to persistence.
    void clearDirty();
    // Returns a direct reference (live pointer) to the internal cartridge buffer this.buf, or null if none exists.
    const uint8_t* bufferRaw() const;
    // Copies raw bytes into the cartridge buffer up to its capacity, sets the dirty flag, and returns a boolean indicating if the input size matched the buffer size exactly.
    bool loadBuffer(const uint8_t* bytes, size_t n);
    // Returns the usable size of the cartridge buffer in bytes, accounting for the fact that backup RAM cartridges only utilize half the physical memory (odd bytes).
    size_t utilSize() const;

    // ==================================================================
    //   Static Utilities
    // ==================================================================

    // Static method that maps a disc product number (serial) to the corresponding cartridge type constant using the CART_GAMES database, returning Cartridge::NONE if not found.
    static int typeForSerial(const std::string& serial);
    // Static method that returns the human-readable name string for a given cartridge type constant.
    static const char* nameOfType(int type);
    // Static method that returns the hardware ID byte associated with a given cartridge type constant.
    static uint8_t idOfType(int type);

    // ==================================================================
    //   Public State (Debugger Access)
    // ==================================================================

    int type;              // Cartridge type identifier (constant enum value).
    std::string name;      // Human-readable name of the cartridge type.
    uint8_t id;            // Value returned by the ID register (0x04FFFFFF).
    uint8_t ctg;           // Cartridge code the SMPC reports in OREG8 (CART_CTG_MASK, #38).
    std::string kind;      // Cartridge category: "dram", "backup", "rom", or empty string (null).
    uint32_t window;       // Address window mask for backup RAM.
    
    std::vector<uint8_t> buf; // Main memory buffer for the cartridge.
    uint8_t* dram;       // Alias for buf if kind is "dram". (Raw pointer for debugger convenience, points to buf.data())
    uint8_t* bupram;     // Alias for buf if kind is "backup".
    const uint8_t* rom;  // Alias for buf if kind is "rom".
    
    bool dirty;          // Flag indicating backup RAM has been modified and needs persistence.

    // The last half-word this cartridge gave a read (#228): what stays on the data lines while it holds WAIT.
    //? 0 before the first read: not measured.
    uint16_t heldData = 0;
    // RAM_4M_SAROO's line and timing (#228); unused by the others.
    SarooRam saroo;

    // ==================================================================
    //   Action Replay (#295)
    // ==================================================================

    // Its two flash chips, one per byte lane: [0] the even byte (bits 15-8), [1] the odd one. Empty in the
    // other cartridges.
    std::vector<At29c010a> flash;
    // The Comms Link's latches: the byte the PC wrote, the byte the Saturn wrote, and the card's flag (STATUS's
    // bit 0: the PC wrote a byte the Saturn has not answered).
    uint8_t linkInput;
    uint8_t linkOutput;
    bool linkByteReady;
    // The PC side (#317), empty with nothing on the card's other end: linkFromPc gives the next byte the PC writes,
    // false while it has none; linkToPc takes each byte the Saturn writes to OUTPUT. The host's wiring, as clock.
    std::function<bool(uint8_t&)> linkFromPc;
    std::function<void(uint8_t)> linkToPc;
    // The NetLink modem (#355, netlink.h); null in the other cartridges. The bus reaches it at its own address in the
    // A-bus's CS2, not in the slot's CS0 and CS1, which this cartridge leaves open.
    std::unique_ptr<NetLink> netlink;
    // The machine's clock, for the flash's times: SystemBus::putCartridge wires it. Without it the time stands at 0.
    std::function<At29c010aTime()> clock;
    // Power on (machine::powerOn): the flash keeps its array and its nonvolatile settings, not its mode.
    void powerOn();
    // The flash's array as its image (AR_FLASH_IMAGE_BYTES bytes; empty without the chips), and an image put into the
    // chips (that many bytes). SDP and the boot block lockouts are not part of it.
    //? A cartridge keeps those too, and a dump of its array doesn't hold them: each run starts with both off.
    std::vector<uint8_t> flashImage() const;
    void setFlashImage(const std::vector<uint8_t>& image);
    // Ends the flash's program cycles whose time has passed by the machine's clock. One still running is lost, as
    // at29c010a.cpp's powerOn drops it.
    void settleFlash();

private:
    // The PC's next write, taken into the card when the Saturn has answered the one before.
    void _linkPoll();
    uint8_t _arByteRead(uint32_t offset, const At29c010aTime& time);
    void _arByteWrite(uint32_t offset, uint8_t value, const At29c010aTime& time);
    At29c010aTime _now() const;
public:

};

} // namespace saturn