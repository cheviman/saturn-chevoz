/**
 *    Name:         at29c010a.cpp
 *    Description:  One Atmel AT29C010A flash chip, from its datasheet (Atmel 0394F-FLASH-02/03): the command state
 *                  machine, the sector program and its cycle, product identification and the boot block lockout
 *                  (#295). The facts and their pages are at29c010a.h's.
 *    Version:      0.1.0
 *    Created:      21-12-2026
 *    Modified:     21-12-2026
 *    Author:       Sebastian Toyos
 */

#include "cart/at29c010a.h"
#include "machine/state_io.h"

#include <algorithm>

namespace saturn
{

// A new chip's array.
//? What a cartridge's chips hold before anything is written is not in the datasheet: 0xFF, the erased byte, until
//? a cartridge on the bench (or its image, loaded over this) says.
static constexpr uint8_t AT29C010A_BLANK = 0xFF;

//ok, 21-12-2026
At29c010a::At29c010a()
	: array(AT29C010A_SIZE, AT29C010A_BLANK), sdp(false), lockoutLow(false), lockoutHigh(false)
{
	this->powerOn();
}

//ok, 21-12-2026
void At29c010a::powerOn()
{
	this->mode = READ;
	this->step = 0;
	this->sdpAfterProgram = false;
	this->sdpOffAfterProgram = false;
	this->lockoutPending = false;
	this->programWrites = false;
	this->sector = 0;
	this->latch.fill(AT29C010A_BLANK);
	this->loaded.fill(0);
	this->lastData = 0;
	//? I/O6's first state in a program cycle: "Beginning and ending state of I/O6 will vary" (Toggle Bit Waveforms,
	//? note 2, p. 11). 0 here.
	this->toggle = 0;
	this->loadEnd = 0;
	this->programEnd = 0;
	//? A program cycle the power cut: what its sector holds then is not in the datasheet. The model drops it.
}

int64_t At29c010a::_cycles(uint32_t us, uint32_t hz)
{
	return static_cast<int64_t>(us) * hz / 1000000;
}

// The two boot blocks once locked out can't be programmed (p. 4).
bool At29c010a::_locked(uint32_t sectorAddress) const
{
	if(this->lockoutLow && sectorAddress < AT29C010A_BOOT_BLOCK_BYTES) return true;
	if(this->lockoutHigh && sectorAddress >= AT29C010A_BOOT_BLOCK_HIGH_START) return true;
	return false;
}

// The end of the program cycle: the chip erases the sector and programs the latched bytes (p. 2).
void At29c010a::_commit()
{
	if(this->programWrites && !this->_locked(this->sector))
	{
		const bool any = std::any_of(this->loaded.begin(), this->loaded.end(), [](uint8_t b) { return b != 0; });
		//? "The data in any byte that is not loaded during the programming of its sector will be indeterminate"
		//? (p. 2): the model leaves them erased, 0xFF. A load period that ended with no byte loaded leaves the
		//? sector as it was: the datasheet doesn't say the chip erases it then.
		if(any)
			for(uint32_t i = 0; i < AT29C010A_SECTOR_BYTES; i++)
				this->array[this->sector + i] = this->loaded[i] ? this->latch[i] : AT29C010A_BLANK;
	}
	// The protection's state changes at the end of the program cycle (p. 10, notes 2 and 3).
	if(this->sdpAfterProgram) this->sdp = true;
	if(this->sdpOffAfterProgram) this->sdp = false;
	this->sdpAfterProgram = false;
	this->sdpOffAfterProgram = false;
	this->programWrites = false;
	this->loaded.fill(0);
	this->mode = READ;
}

// Nothing the chip does between accesses can be seen without one (it has no interrupt line), so the times are
// brought up to date at each access.
void At29c010a::_advance(const At29c010aTime& time)
{
	if(this->mode == LOAD && time.now >= this->loadEnd)
	{
		// The load period ended: the program cycle starts then (p. 2).
		this->mode = PROGRAM;
		this->programEnd = this->loadEnd + At29c010a::_cycles(AT29C010A_WRITE_CYCLE_US, time.hz);
	}
	if(this->mode == PROGRAM && time.now >= this->programEnd) this->_commit();
}

// A load period: after A0's code, or (SDP disabled) the first byte of an unprotected program (p. 2-3).
void At29c010a::_startLoad(uint32_t address, uint8_t data, const At29c010aTime& time)
{
	this->mode = LOAD;
	this->programWrites = true;
	this->loaded.fill(0);
	this->latch.fill(AT29C010A_BLANK);
	this->sector = address & AT29C010A_SECTOR_MASK;
	this->loadEnd = time.now + At29c010a::_cycles(AT29C010A_BYTE_LOAD_US, time.hz);
	(void)data;
}

uint8_t At29c010a::read(uint32_t address, const At29c010aTime& time)
{
	this->_advance(time);
	const uint32_t a = address & AT29C010A_ADDRESS_MASK;

	if(this->mode == PROGRAM)
	{
		// DATA polling (p. 3): I/O7 the complement of the last byte loaded; the toggle bit (p. 4): I/O6 toggles.
		//? DATA polling is given for a read of the last byte loaded's address, the toggle bit for any address
		//? that doesn't vary (p. 11, note 3): the model gives both at every address. The other six bits are in
		//? no sentence of the datasheet: the last byte loaded's.
		const uint8_t value = static_cast<uint8_t>((this->lastData & ~(AT29C010A_DATA_POLLING_BIT | AT29C010A_TOGGLE_BIT))
			| (~this->lastData & AT29C010A_DATA_POLLING_BIT) | this->toggle);
		this->toggle ^= AT29C010A_TOGGLE_BIT;
		return value;
	}

	if(this->mode == ID)
	{
		if((a & AT29C010A_ID_ADDRESS_MASK) == 0) return (a & 1) ? AT29C010A_DEVICE_CODE : AT29C010A_MANUFACTURER_CODE;
		if(a == AT29C010A_LOCKOUT_LOW_DETECT) return this->lockoutLow ? AT29C010A_LOCKOUT_SET : AT29C010A_LOCKOUT_OPEN;
		if(a == AT29C010A_LOCKOUT_HIGH_DETECT) return this->lockoutHigh ? AT29C010A_LOCKOUT_SET : AT29C010A_LOCKOUT_OPEN;
		//? The datasheet gives no other address in identification mode: the array's byte.
		return this->array[a];
	}

	//? A read in the load period (OE low between byte loads) is in no sentence of the datasheet: the array's byte,
	//? and the load period goes on.
	return this->array[a];
}

uint8_t At29c010a::peek(uint32_t address, const At29c010aTime& time)
{
	// A read changes the chip's state and, when it ends a program cycle, its sector's 128 bytes alone (_commit): those
	// and the state are kept aside (the array out of the copy, so the copy is small) and put back.
	const uint32_t sectorAt = this->sector;
	std::array<uint8_t, AT29C010A_SECTOR_BYTES> sectorBytes;
	std::copy_n(this->array.begin() + sectorAt, AT29C010A_SECTOR_BYTES, sectorBytes.begin());
	std::vector<uint8_t> keep = std::move(this->array);
	const At29c010a before = *this;
	this->array = std::move(keep);

	const uint8_t value = this->read(address, time);

	keep = std::move(this->array);
	*this = before;
	this->array = std::move(keep);
	std::copy_n(sectorBytes.begin(), AT29C010A_SECTOR_BYTES, this->array.begin() + sectorAt);
	return value;
}

void At29c010a::write(uint32_t address, uint8_t data, const At29c010aTime& time)
{
	this->_advance(time);
	const uint32_t a = address & AT29C010A_ADDRESS_MASK;
	const uint32_t c = a & AT29C010A_COMMAND_ADDRESS_MASK;

	//? A write in the program cycle: the datasheet starts the next access once the cycle's end is detected
	//? (p. 2, p. 3), and says nothing of one sooner. Dropped.
	if(this->mode == PROGRAM) return;

	if(this->mode == LOAD)
	{
		// A byte load (p. 2-3): the byte at A0-A6 of the sector A7-A16 give, each byte within tBLC of the last.
		//? Every byte load must carry the same sector (p. 9, note 1); one that doesn't is not described: the sector
		//? latched is the last byte's, as the address is latched at each byte load.
		this->sector = a & AT29C010A_SECTOR_MASK;
		this->latch[a & (AT29C010A_SECTOR_BYTES - 1)] = data;
		this->loaded[a & (AT29C010A_SECTOR_BYTES - 1)] = 1;
		this->lastData = data;
		this->loadEnd = time.now + At29c010a::_cycles(AT29C010A_BYTE_LOAD_US, time.hz);
		return;
	}

	// The lockout's seventh write (p. 12): 00 to 00000H locks the lower block, FF to 1FFFFH the higher; then the
	// "PAUSE 20 mS", which the model spends in the program cycle with no sector to write.
	if(this->lockoutPending)
	{
		this->lockoutPending = false;
		const bool low = a == AT29C010A_LOCKOUT_LOW_ADDRESS && data == AT29C010A_LOCKOUT_LOW_DATA;
		const bool high = a == AT29C010A_LOCKOUT_HIGH_ADDRESS && data == AT29C010A_LOCKOUT_HIGH_DATA;
		if(low || high)
		{
			if(low) this->lockoutLow = true;
			if(high) this->lockoutHigh = true;
			this->mode = PROGRAM;
			this->programWrites = false;
			this->lastData = data;
			this->programEnd = time.now + At29c010a::_cycles(AT29C010A_LOCKOUT_US, time.hz);
			return;
		}
		//? Any other seventh write is not in the datasheet: the lockout is dropped and the write taken as a new one.
	}

	// The command codes (p. 10 and 12): AA to 5555, 55 to 2AAA, then the third byte to 5555; 80's codes go on with
	// AA to 5555, 55 to 2AAA and their sixth byte to 5555.
	switch(this->step)
	{
		case 0: case 3:
			if(c == AT29C010A_ADDRESS_5555 && data == AT29C010A_DATA_AA) { this->step++; return; }
			break;
		case 1: case 4:
			if(c == AT29C010A_ADDRESS_2AAA && data == AT29C010A_DATA_55) { this->step++; return; }
			break;
		case 2:
			if(c != AT29C010A_ADDRESS_5555) break;
			if(data == AT29C010A_CMD_PROGRAM)
			{
				// Software Data Protection Enable, and a protected program: the load period follows, and the
				// protection is on at the end of its program cycle (p. 10, note 2).
				//? From identification mode the datasheet gives no A0: the chip leaves it for the load here.
				this->step = 0;
				this->_startLoad(a, data, time);
				this->sdpAfterProgram = true;
				return;
			}
			if(data == AT29C010A_CMD_ID_ENTRY) { this->step = 0; this->mode = ID; return; }
			if(data == AT29C010A_CMD_ID_EXIT) { this->step = 0; this->mode = READ; return; }
			if(data == AT29C010A_CMD_SIX_BYTE) { this->step = 3; return; }
			break;
		case 5:
			if(c != AT29C010A_ADDRESS_5555) break;
			if(data == AT29C010A_CMD_SDP_DISABLE)
			{
				// Software Data Protection Disable: the load period follows, the protection off at the end of
				// its program cycle (p. 10, note 3).
				this->step = 0;
				this->_startLoad(a, data, time);
				this->sdpOffAfterProgram = true;
				return;
			}
			if(data == AT29C010A_CMD_LOCKOUT) { this->step = 0; this->lockoutPending = true; return; }
			//? 10 to 5555, the chip erase of the "Software Chip Erase application note" (OPTIONAL CHIP ERASE MODE,
			//? p. 4), is not in the datasheet: not modelled, it falls to a write out of a code.
			break;
		default:
			break;
	}

	// A write out of a code. The bytes of the broken code are dropped.
	//? The datasheet doesn't say what a chip does with the first bytes of a code that doesn't go on (with SDP
	//? disabled they could be byte loads of an unprotected program): dropped here.
	this->step = 0;
	if(c == AT29C010A_ADDRESS_5555 && data == AT29C010A_DATA_AA) { this->step = 1; return; }

	//? A write in identification mode out of a code is not in the datasheet: dropped.
	if(this->mode == ID) return;

	if(this->sdp)
	{
		// SDP enabled: the write starts the internal write timers and writes nothing; reads poll for tWC (p. 3).
		this->mode = PROGRAM;
		this->programWrites = false;
		this->lastData = data;
		this->programEnd = time.now + At29c010a::_cycles(AT29C010A_WRITE_CYCLE_US, time.hz);
		return;
	}

	// SDP disabled: an unprotected program, this byte its first byte load (p. 2).
	this->_startLoad(a, data, time);
	this->write(a, data, time);
}

void At29c010a::serialize(StateIo& s)
{
	s.tag("AT29C010A");
	s.ioFixed(this->array, "flash chip's array");
	s.io(this->sdp);
	s.io(this->lockoutLow);
	s.io(this->lockoutHigh);
	uint8_t m = this->mode;
	s.ioIndex(m, PROGRAM + 1, "flash chip's mode");
	this->mode = static_cast<Mode>(m);
	s.ioIndex(this->step, 6, "flash chip's command step");
	s.io(this->sdpAfterProgram);
	s.io(this->sdpOffAfterProgram);
	s.io(this->lockoutPending);
	s.io(this->programWrites);
	s.io(this->sector);
	s.require((this->sector & ~AT29C010A_SECTOR_MASK) == 0, "flash chip's sector");
	s.io(this->latch);
	s.io(this->loaded);
	s.io(this->lastData);
	s.io(this->toggle);
	s.io(this->loadEnd);
	s.io(this->programEnd);
}

} // namespace saturn
