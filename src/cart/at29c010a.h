/**
 *    Name:         at29c010a.h
 *    Description:  One Atmel AT29C010A (128K x 8 flash, datasheet Atmel 0394F-FLASH-02/03): its array, its command
 *                  state machine (software data protection, the 128-byte sector program, software product
 *                  identification, the boot block lockout) and its program cycle (DATA polling, the toggle bit),
 *                  written from the datasheet. The Action Replay cartridge carries two, one per byte lane (#295).
 *    Version:      0.1.0
 *    Created:      21-12-2026
 *    Modified:     21-12-2026
 *    Author:       Sebastian Toyos
 */

#pragma once

#include <array>
#include <cstdint>
#include <vector>

namespace saturn
{

class StateIo;   // machine/state_io.h

// The chip's facts, each from datasheet 0394F-FLASH-02/03 (the revision saturn-fullset's sdk/tests/flash and
// libjanus's flash.h cite, cheviman/saturn-fullset#892 and #897).
static constexpr uint32_t AT29C010A_SIZE = 0x20000;            // 131,072 words by 8 bits (Description, p. 1)
static constexpr uint32_t AT29C010A_ADDRESS_MASK = AT29C010A_SIZE - 1;   // A0-A16 (Pin Configurations, p. 1)
static constexpr uint32_t AT29C010A_SECTOR_BYTES = 128;        // 1024 sectors of 128 bytes (Features, p. 1)
static constexpr uint32_t AT29C010A_SECTOR_MASK = 0x1FF80;     // A7-A16 give the sector, A0-A6 the byte (PROGRAM, p. 2-3)

// The command sequences' addresses are A14-A0 (Software Data Protection's and Product Identification's note 1,
// p. 10 and 12): A15 and A16 are not compared.
static constexpr uint32_t AT29C010A_COMMAND_ADDRESS_MASK = 0x7FFF;
static constexpr uint32_t AT29C010A_ADDRESS_5555 = 0x5555;
static constexpr uint32_t AT29C010A_ADDRESS_2AAA = 0x2AAA;
static constexpr uint8_t AT29C010A_DATA_AA = 0xAA;
static constexpr uint8_t AT29C010A_DATA_55 = 0x55;

// The third byte of the three-byte codes (p. 10 and 12) and the sixth of the six-byte ones (p. 10 and 12).
static constexpr uint8_t AT29C010A_CMD_PROGRAM = 0xA0;         // SDP enable / a protected program (p. 10)
static constexpr uint8_t AT29C010A_CMD_ID_ENTRY = 0x90;        // Software Product Identification Entry (p. 12)
static constexpr uint8_t AT29C010A_CMD_ID_EXIT = 0xF0;         // Software Product Identification Exit (p. 12)
static constexpr uint8_t AT29C010A_CMD_SIX_BYTE = 0x80;        // the third byte of every six-byte code (p. 10, 12)
static constexpr uint8_t AT29C010A_CMD_SDP_DISABLE = 0x20;     // Software Data Protection Disable (p. 10)
static constexpr uint8_t AT29C010A_CMD_LOCKOUT = 0x40;         // Boot Block Lockout Feature Enable (p. 12)
// The lockout's seventh write picks the block: 00 to 00000H the lower, FF to 1FFFFH the higher (p. 12, notes 2-3).
static constexpr uint8_t AT29C010A_LOCKOUT_LOW_DATA = 0x00;
static constexpr uint32_t AT29C010A_LOCKOUT_LOW_ADDRESS = 0x00000;
static constexpr uint8_t AT29C010A_LOCKOUT_HIGH_DATA = 0xFF;
static constexpr uint32_t AT29C010A_LOCKOUT_HIGH_ADDRESS = 0x1FFFF;

// The two boot blocks: the first and the last 8K bytes (BOOT BLOCK PROGRAMMING LOCKOUT, p. 4).
static constexpr uint32_t AT29C010A_BOOT_BLOCK_BYTES = 0x2000;
static constexpr uint32_t AT29C010A_BOOT_BLOCK_HIGH_START = AT29C010A_SIZE - AT29C010A_BOOT_BLOCK_BYTES;

// Product identification (Operating Modes note 4, p. 5; Product Identification Entry notes 2 and 5, p. 12):
// A1-A15 low, A0 low the manufacturer code, A0 high the device code. p. 5's table says A1-A16: A16 is taken low too.
static constexpr uint8_t AT29C010A_MANUFACTURER_CODE = 0x1F;
static constexpr uint8_t AT29C010A_DEVICE_CODE = 0xD5;
static constexpr uint32_t AT29C010A_ID_ADDRESS_MASK = AT29C010A_ADDRESS_MASK & ~1u;
// Boot block lockout detection in identification mode (p. 4): 00002 the lower block, 1FFF2 the upper; FE
// programmable, FF locked out.
static constexpr uint32_t AT29C010A_LOCKOUT_LOW_DETECT = 0x00002;
static constexpr uint32_t AT29C010A_LOCKOUT_HIGH_DETECT = 0x1FFF2;
static constexpr uint8_t AT29C010A_LOCKOUT_OPEN = 0xFE;
static constexpr uint8_t AT29C010A_LOCKOUT_SET = 0xFF;

// DATA polling (p. 3): a read in the program cycle gives the complement of the last byte loaded on I/O7. The
// toggle bit (p. 4): successive reads in it toggle I/O6.
static constexpr uint8_t AT29C010A_DATA_POLLING_BIT = 0x80;
static constexpr uint8_t AT29C010A_TOGGLE_BIT = 0x40;

// The times, in microseconds.
// tBLC (PROGRAM, p. 2): each byte load must start within 150 us of the previous one's end, or the load period
// ends and the program cycle starts.
//? The datasheet gives 150 us as the limit a programmer must keep, not the moment the chip's own timer ends the
//? load: the model ends it 150 us after the last byte load, exactly.
static constexpr uint32_t AT29C010A_BYTE_LOAD_US = 150;
// tWC, the write cycle (Program Cycle Characteristics, p. 9: 10 ms max; Features, p. 1: "Fast Sector Program Cycle
// Time - 10 ms").
//? The chip's own cycle is anywhere up to the maximum: the model takes the maximum, the latest the datasheet allows.
static constexpr uint32_t AT29C010A_WRITE_CYCLE_US = 10000;
// The lockout's "PAUSE 20 mS" (p. 12): the model holds the chip in its program cycle that long.
static constexpr uint32_t AT29C010A_LOCKOUT_US = 20000;

// The chip's clock: the machine's, in cycles, and the cycles of a second at the clock in force (the cartridge is
// given them by the bus; the ctest by its own clock).
struct At29c010aTime
{
	int64_t now;
	uint32_t hz;
};

class At29c010a
{
public:
	At29c010a();

	// The array (nonvolatile, kept by the cartridge's image) and the chip's nonvolatile settings.
	std::vector<uint8_t> array;
	bool sdp;           // software data protection enabled: as shipped, disabled (SOFTWARE DATA PROTECTION, p. 3)
	bool lockoutLow;    // the lower boot block locked out (p. 4)
	bool lockoutHigh;   // the upper boot block locked out (p. 4)

	// The chip's state between accesses.
	enum Mode : uint8_t { READ, ID, LOAD, PROGRAM };
	Mode mode;
	uint8_t step;               // how far into a command code the writes are: 0 none, 1-5 the bytes matched
	bool sdpAfterProgram;       // the program cycle ends with SDP enabled (p. 10, note 2)
	bool sdpOffAfterProgram;    // the program cycle ends with SDP disabled (p. 10, note 3)
	bool lockoutPending;        // the lockout's six bytes seen: its seventh write picks the block (p. 12)
	bool programWrites;         // the program cycle writes the latched sector (false: SDP's write timers alone, p. 3)
	uint32_t sector;            // the sector's address, A7-A16 of the last byte loaded
	std::array<uint8_t, AT29C010A_SECTOR_BYTES> latch;      // the sector's latched bytes (p. 2)
	std::array<uint8_t, AT29C010A_SECTOR_BYTES> loaded;     // 1 where a byte was loaded
	uint8_t lastData;           // the last byte loaded, DATA polling's (p. 3)
	uint8_t toggle;             // I/O6 in the program cycle (p. 4)
	int64_t loadEnd;            // the cycle the load period ends at, unless another byte is loaded first
	int64_t programEnd;         // the cycle the program cycle ends at

	// Power off and on: the array, SDP and the lockouts stay (p. 3: "Power transitions will not reset the software
	// data protection feature"); identification mode doesn't (p. 12, note 3).
	void powerOn();

	// A read and a write of one byte at the chip's address (A0-A16).
	uint8_t read(uint32_t address, const At29c010aTime& time);
	void write(uint32_t address, uint8_t data, const At29c010aTime& time);
	// The byte read() would give now, with everything the read changes put back: the toggle bit, and a program cycle
	// the read's time ended (its sector and the chip's state). The debugger's (#166).
	uint8_t peek(uint32_t address, const At29c010aTime& time);
	// Ends the load period and the program cycle whose time has passed, with no access: the array as the chip holds it
	// at that time (the flash's image at the end of a run, #316). A cycle still running is left out.
	void settle(const At29c010aTime& time) { this->_advance(time); }

	// The save state's walk (#91).
	void serialize(StateIo& s);

private:
	// What the time since the last access ended: the load period, then the program cycle.
	void _advance(const At29c010aTime& time);
	void _startLoad(uint32_t address, uint8_t data, const At29c010aTime& time);
	void _commit();
	bool _locked(uint32_t sectorAddress) const;
	static int64_t _cycles(uint32_t us, uint32_t hz);
};

} // namespace saturn
