/**
 *    Name:         cd_board.h
 *    Description:  The CD block run low level (#179): LysergicWarp's SH-1 board (third_party/cdblock, #178) with a
 *                  firmware file, beside the high-level CD block of system_bus.cpp, which stays the default. This is
 *                  the board's place in the native: the host side of its interface chip as the A-bus reaches it,
 *                  its clock on the native's, its drive fed by the disc image (CdReader), its CD-DA out, and its
 *                  part of the save state.
 *    Version:      0.1.3
 *    Created:      06-12-2026
 *    Modified:     27-12-2026 (0.1.3: #354, the drive takes the console's times), 26-12-2026 (0.1.2: #313, the SCU's DMA and the DMAC at the CD block board), 21-12-2026 (0.1.1: #308, a data port access waits for the FIFO as AWAIT holds the A-bus)
 *    Author:       Sebastian Toyos
 */

#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

struct cdblock_board;
struct cdblock_seek;

namespace saturn
{

class CdReader;
class StateIo;

// The board's SH-1 clock. 20 MHz is the clock the library's disc drive counts its defaults in (cdblock.h,
// cdblock_drive_config: a sector at single speed is 266667 cycles, "1/75 s of a 20 MHz clock"), and the SCI rates of
// the SH7034's manual it quotes are at 20 MHz (REJ09B0272, Table 13.4).
//? The CD block's own crystal was not measured: srg320's captures sample the board at 40 MHz and show the CD word
//? clock, not the SH-1's (docs/srg320-captures.md on claude/charming-nightingale-b3cb78).
static constexpr uint64_t CD_BOARD_SH1_HZ = 20000000;

class CdBoard
{
public:
	// The firmware is the SH-1's 64 KB ROM image (cdblock_create). Null, with the reason in `error`, when the library
	// refuses it.
	static std::unique_ptr<CdBoard> create(const std::vector<uint8_t>& firmware, std::string& error);
	~CdBoard();
	CdBoard(const CdBoard&) = delete;
	CdBoard& operator=(const CdBoard&) = delete;

	// --- The host side: one 16-bit A-bus cycle of a register, `reg` the offset system_bus.cpp's _cdRegister gives
	// (0x00 the data register, 0x08 HIRQ, 0x0C HIRQ's mask, 0x18-0x24 CR1-CR4). ---
	uint16_t readRegister(uint32_t reg);
	// `strobe` false holds back the command a write to CR4 sends: the first half of a longword (_mmioWrite).
	void writeRegister(uint32_t reg, uint16_t value, bool strobe);
	// What a byte write merges with: the register as the host last wrote it (HIRQ: the flags).
	uint16_t heldRegister(uint32_t reg) const;
	// A register as a read would give it, with no effect (#231): CR4 stays unread and the data port keeps its word.
	// `ahead` is the data port's word past the next one. False when that word has not been read off the board's memory
	// yet, a read of it would wait for it.
	bool peekRegister(uint32_t reg, size_t ahead, uint16_t& out) const;
	// --- For the debugging core (#320): reads that change nothing. ---
	// CR1-CR4 as the SH-1 left them, CR4 not marked read; false when the library refuses.
	bool peekResponse(uint16_t (&cr)[4]) const;
	// The frame address the drive's pickup is at; false without the disc drive.
	bool driveFrame(uint32_t& fad) const;
	// The last Play Disc command's range, as its words give it: a FAD with bit 23 set (the end then the FAD past the
	// last), or a track and index without it; 800000H before any.
	uint32_t playStart() const { return this->lastPlayStart; }
	uint32_t playEnd() const { return this->lastPlayEnd; }

	// The host's interrupt flags and their mask: the CD block's interrupt is SCU external 0 while (flags & mask).
	uint16_t hirq() const;
	uint16_t hirqMask() const { return this->mask; }

	// --- Time: the board's share of `cycles` of a clock of `hz`, run now. False once the board has failed (its
	// error in failure()). Cycles a host access already ran the board over (access) are not run again. ---
	bool advance(uint64_t cycles, uint64_t hz);
	// A host access at `offset` cycles of `hz` into the segment running (#313): the board runs to that cycle first,
	// and a data port access of `words` words the FIFO can't serve (`write`: full, else empty) runs it on to the
	// units that serve it. The cycle of the segment at which it is served when the access waited for it, so the
	// host is held until then; -1 when it did not wait. A host that waits no further than `limit` cycles into the
	// segment (the SCU's DMA, which is brought that far) gets PENDING when the unit that serves it ends past it.
	static constexpr int64_t PENDING = -2;
	int64_t access(uint64_t offset, uint64_t hz, bool dataPort, bool write, size_t words, uint64_t limit = UINT64_MAX);
	// True when the SH-1 wrote HIRQ since the last call: system_bus.cpp raises the interrupt then, as _cdIrq does.
	bool takeFlagWrites();
	const std::string& failure() const { return this->failed; }

	// --- SMPC: CDOFF holds the board in reset, CDON lets it run from its reset vector; the reset button resets it.
	void hold();
	void release();
	void reset();
	bool held() const { return this->holding; }

	// --- The drive: a disc in, or none. The reader stays the caller's and must outlive the board or the next mount.
	void mount(CdReader* reader);
	// No disc with the tray closed, for a board that has not run yet.
	void emptyTray();
	void eject();
	// CD-DA: each audio sector the drive plays, 2352 bytes of 16-bit little-endian stereo samples (cdblock.h,
	// cdblock_audio_sink), as the high-level CD block hands its sectors to ScspEngine::receiveCdda.
	std::function<void(const uint8_t*)> audioOut;

	// The bus's --drive ode (system_bus.h, cdDriveOde), read as the drive takes each seek's time; null is the
	// console's drive.
	const bool* driveOde = nullptr;

	// --- The save state: the board's bytes (cdblock_state_save) and this side's registers.
	void serialize(StateIo& s);

	// The library's board, for the tests.
	cdblock_board* board() { return this->b; }

private:
	CdBoard() = default;
	cdblock_board* b = nullptr;
	CdReader* reader = nullptr;
	// HIRQ's mask is the host side's: the library keeps the flags, and no mask (cdblock.h, Host interface).
	uint16_t mask = 0;
	// CR1-CR3 as the host writes them, sent with CR4's write: the library takes the four words at once
	// (cdblock_host_command).
	std::array<uint16_t, 4> command = {};
	// The range of the last Play Disc command sent (#320): the firmware keeps its own, which no register gives.
	uint32_t lastPlayStart = 0x800000, lastPlayEnd = 0x800000;
	void notePlay();
	// The other host registers, by register number (_cdRegister's offset / 4).
	std::array<uint16_t, 16> other = {};
	// The board's clock: the cycle a run reaches next (an instruction can end past it), and the remainder of the
	// conversion from the native's cycles.
	uint64_t due = 0;
	uint64_t remainder = 0;
	// The cycles of the native's clock past the segment's start the board already ran for a host access (#313).
	uint64_t ahead = 0;
	bool holding = false;
	std::string failed;

	void fail();
	void setDisc();
	// The board run to `cycle` of its clock. False once it has failed.
	bool runTo(uint64_t cycle);
	// `cycles` of a clock of `hz` run now.
	bool run(uint64_t cycles, uint64_t hz);
	// A data port access held as AWAIT holds the A-bus: the board runs while DREQ1's units are on their way and the
	// FIFO can't serve the access of `words` words, empty for a read (write false), full for a write, and no further
	// than the board's cycle `until`. 1 when the board ran for it, 0 when it did not, -1 when the next unit ends past
	// `until`.
	int awaitFifo(bool write, size_t words, uint64_t until = UINT64_MAX);
	static int sectorProvider(void* user, uint32_t frameAddress, uint8_t* raw);
	static int subcodeProvider(void* user, uint32_t frameAddress, uint8_t symbols[96]);
	// The board's drive takes the console's times (#354, cd_drive_times.h).
	static uint64_t seekProvider(void* user, const cdblock_seek* seek);
	static int audioSink(void* user, uint32_t frameAddress, const uint8_t* raw, int speed);
};

}
