/**
 *    Name:         cd_board.cpp
 *    Description:  The CD block run low level (#179): see cd_board.h.
 *    Version:      0.1.3
 *    Created:      06-12-2026
 *    Modified:     27-12-2026 (0.1.3: #354, the drive takes the console's times), 26-12-2026 (0.1.2: #313, the SCU's DMA and the DMAC at the CD block board), 21-12-2026 (0.1.1: #308, a data port access waits for the FIFO as AWAIT holds the A-bus)
 *    Author:       Sebastian Toyos
 */

#include "cd/cd_board.h"
#include "cd/cd.h"
#include "cd/cd_drive_times.h"
#include "machine/state_io.h"
#include "cdblock.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

namespace saturn
{

namespace
{
	// cdblock.h, cdblock_create: "The ROM is 64 KB".
	static constexpr size_t FIRMWARE_BYTES = 0x10000;

	// system_bus.cpp, _cdRegister: A5-A2 pick one of sixteen 16-bit registers, so the register number is reg >> 2.
	static constexpr uint32_t REG_DATA = 0x00;
	// Transfer control (board.md 4.4).
	static constexpr uint16_t CONTROL_FROM_HOST = 0x0001;
	static constexpr uint16_t CONTROL_ENABLE = 0x0004;
	// awaitFifo's step and bound in SH-1 cycles: 1 us and 100 us.
	static constexpr uint64_t AWAIT_STEP = 20;
	static constexpr uint64_t AWAIT_LIMIT = 2000;
	static constexpr uint32_t REG_HIRQ = 0x08;
	static constexpr uint32_t REG_HIRQ_MASK = 0x0C;
	static constexpr uint32_t REG_CR1 = 0x18;
	static constexpr uint32_t REG_CR4 = 0x24;
	static constexpr uint32_t REG_CR_STRIDE = 4;
	static constexpr uint32_t REG_INDEX_SHIFT = 2;

	// A frame address is an LBA + 150: CdReader::readSectorRaw2352 writes the header so.
	static constexpr uint32_t FRAME_ADDRESS_FIRST = 150;

	// The track's control/ADR byte: bit 6 set for data (cdblock.h, cdblock_track), ADR 1. system_bus.cpp,
	// _cdBuildToc gives control 4 to data tracks and 0 to audio, ADR 1.
	static constexpr uint8_t CONTROL_DATA = 0x41;
	static constexpr uint8_t CONTROL_AUDIO = 0x01;

	// The one log kind the board keeps: the SH-1's writes to HIRQ (cdblock.h, CDBLOCK_LOG_HOST_FLAGS).
	static constexpr uint32_t HOST_FLAGS_KIND = 1u << CDBLOCK_LOG_HOST_FLAGS;

	// The clock so the board runs on cycles and the disc drive works (cdblock.h: the disc drive "needs
	// CDBLOCK_CLOCK"); device timing so the host reads and writes the data port through the FIFO (cdblock.h, Host
	// interface).
	static constexpr uint32_t BOARD_FLAGS = CDBLOCK_CLOCK | CDBLOCK_DEVICE_TIMING;
}

std::unique_ptr<CdBoard> CdBoard::create(const std::vector<uint8_t>& firmware, std::string& error)
{
	if (firmware.size() != FIRMWARE_BYTES)
	{
		error = "the firmware is " + std::to_string(firmware.size()) + " bytes, the board's ROM is 65536";
		return nullptr;
	}

	cdblock_options options = {};
	options.flags = BOARD_FLAGS;
	options.card_rom = nullptr;
	options.card_rom_size = 0;

	cdblock_board* made = cdblock_create(firmware.data(), firmware.size(), &options);
	if (!made)
	{
		error = cdblock_last_error(nullptr);
		return nullptr;
	}

	std::unique_ptr<CdBoard> board(new CdBoard());
	board->b = made;
	cdblock_log_kinds(made, HOST_FLAGS_KIND);
	cdblock_drive_select_disc(made, nullptr);
	cdblock_drive_disc_seek_provider(made, &CdBoard::seekProvider, board.get());
	cdblock_set_audio_sink(made, &CdBoard::audioSink, board.get());
	return board;
}

CdBoard::~CdBoard()
{
	if (this->b)
	{
		cdblock_destroy(this->b);
	}
}

void CdBoard::fail()
{
	if (!this->failed.empty())
	{
		return;
	}
	const char* why = cdblock_last_error(this->b);
	this->failed = why ? why : "the board failed";
}

uint16_t CdBoard::hirq() const
{
	return cdblock_host_flags(this->b);
}

uint16_t CdBoard::readRegister(uint32_t reg)
{
	if (reg == REG_DATA)
	{
		// An empty FIFO with a word on its way holds the read on AWAIT until the word is in (srg320's captures show
		// AWAIT low inside a data port read). With nothing on its way the read gives 0 and takes nothing.
		uint16_t word = 0;
		awaitFifo(false, 1);
		cdblock_host_transfer(this->b, 1, nullptr, &word);
		return word;
	}
	if (reg == REG_HIRQ)
	{
		return hirq();
	}
	if (reg == REG_HIRQ_MASK)
	{
		return this->mask;
	}
	if (reg >= REG_CR1 && reg <= REG_CR4 && (reg - REG_CR1) % REG_CR_STRIDE == 0)
	{
		// The SH-1's response latches; reading CR4 marks the response read (cdblock.h, Host interface).
		uint16_t v = 0;
		cdblock_host_response_word(this->b, (reg - REG_CR1) / REG_CR_STRIDE, &v);
		return v;
	}
	//? The interface chip's other host registers are not in the library: plain storage here.
	return this->other[reg >> REG_INDEX_SHIFT];
}

bool CdBoard::peekRegister(uint32_t reg, size_t ahead, uint16_t& out) const
{
	if (reg == REG_DATA)
	{
		return cdblock_host_peek_fifo(this->b, ahead, &out) == 1;
	}
	if (reg >= REG_CR1 && reg <= REG_CR4 && (reg - REG_CR1) % REG_CR_STRIDE == 0)
	{
		out = 0;
		cdblock_host_peek_response_word(this->b, (reg - REG_CR1) / REG_CR_STRIDE, &out);
		return true;
	}
	// The rest read with no effect.
	out = reg == REG_HIRQ ? hirq() : reg == REG_HIRQ_MASK ? this->mask : this->other[reg >> REG_INDEX_SHIFT];
	return true;
}

void CdBoard::writeRegister(uint32_t reg, uint16_t value, bool strobe)
{
	if (reg == REG_DATA)
	{
		// A full FIFO that DREQ1's units are emptying holds the write on AWAIT as well; one that nothing empties
		// drops the word.
		awaitFifo(true, 1);
		cdblock_host_transfer(this->b, 1, &value, nullptr);
		return;
	}
	if (reg == REG_HIRQ)
	{
		// A write clears the bits written 0 and keeps the rest, as the high-level CD block's _cdWriteReg does (the
		// BIOS writes FFBE to clear CMOK and ESEL).
		cdblock_host_clear_flags(this->b, value);
		return;
	}
	if (reg == REG_HIRQ_MASK)
	{
		this->mask = value;
		return;
	}
	if (reg >= REG_CR1 && reg <= REG_CR4 && (reg - REG_CR1) % REG_CR_STRIDE == 0)
	{
		const uint32_t index = (reg - REG_CR1) / REG_CR_STRIDE;
		this->command[index] = value;
		if (reg == REG_CR4 && strobe)
		{
			//? The library takes the four words at once, so the SH-1 can't see CR1-CR3 before CR4's write.
			cdblock_host_command(this->b, this->command.data());
			notePlay();
		}
		return;
	}
	this->other[reg >> REG_INDEX_SHIFT] = value;
}

// Play Disc (10H): the start in CR1's low byte and CR2, the end in CR3's low byte and CR4, bit 23 a FAD and FFFFFFH
// "as the last time"; with both FADs the end is a count of sectors (system_bus.cpp's command 10H).
void CdBoard::notePlay()
{
	if ((this->command[0] >> 8) != 0x10)
	{
		return;
	}
	uint32_t start = static_cast<uint32_t>(this->command[0] & 0xFF) << 16 | this->command[1];
	uint32_t end = static_cast<uint32_t>(this->command[2] & 0xFF) << 16 | this->command[3];
	if (start == 0xFFFFFF)
	{
		start = this->lastPlayStart;
	}
	if (end == 0xFFFFFF)
	{
		end = this->lastPlayEnd;
	}
	else if ((start & 0x800000) && (end & 0x800000))
	{
		end = 0x800000 | ((start + end) & 0x7FFFFF);
	}
	this->lastPlayStart = start;
	this->lastPlayEnd = end;
}

bool CdBoard::peekResponse(uint16_t (&cr)[4]) const
{
	for (unsigned i = 0; i < 4; i++)
	{
		if (cdblock_host_peek_response_word(this->b, i, &cr[i]) != 0)
		{
			return false;
		}
	}
	return true;
}

bool CdBoard::driveFrame(uint32_t& fad) const
{
	return cdblock_drive_disc_position(this->b, &fad) == 0;
}

uint16_t CdBoard::heldRegister(uint32_t reg) const
{
	if (reg == REG_HIRQ)
	{
		return hirq();
	}
	if (reg == REG_HIRQ_MASK)
	{
		return this->mask;
	}
	if (reg >= REG_CR1 && reg <= REG_CR4 && (reg - REG_CR1) % REG_CR_STRIDE == 0)
	{
		return this->command[(reg - REG_CR1) / REG_CR_STRIDE];
	}
	if (reg == REG_DATA)
	{
		return 0;
	}
	return this->other[reg >> REG_INDEX_SHIFT];
}

bool CdBoard::advance(uint64_t cycles, uint64_t hz)
{
	if (!this->failed.empty())
	{
		return false;
	}
	if (this->holding || hz == 0)
	{
		return true;
	}

	const uint64_t give = cycles > this->ahead ? cycles - this->ahead : 0;
	this->ahead = this->ahead > cycles ? this->ahead - cycles : 0;
	return run(give, hz);
}

bool CdBoard::run(uint64_t cycles, uint64_t hz)
{
	this->remainder += cycles * CD_BOARD_SH1_HZ;
	const uint64_t share = this->remainder / hz;
	this->remainder %= hz;
	this->due += share;

	// The board runs its share of each scheduler segment at once, or up to a host access's cycle (access); a run ends
	// at an instruction's end, so `due` keeps the overshoot for the next one.
	return runTo(this->due);
}

// An SLEEPing SH-1 skips to its next event (cdblock_clock_next, 0 when none).
bool CdBoard::runTo(uint64_t cycle)
{
	for (uint64_t now = cdblock_clock_cycles(this->b); now < cycle; now = cdblock_clock_cycles(this->b))
	{
		const int exit = cdblock_run_cycles(this->b, cycle - now, nullptr);
		if (exit == CDBLOCK_EXIT_SLEEP)
		{
			const uint64_t next = cdblock_clock_next(this->b);
			const uint64_t left = cycle - now;
			cdblock_clock_advance(this->b, next == 0 ? left : std::min(next, left));
			continue;
		}
		if (exit == CDBLOCK_EXIT_ERROR)
		{
			fail();
			return false;
		}
	}
	return true;
}

// The board runs, its SH-1 with it, to each change of the FIFO DREQ1's units make (cdblock_host_fifo_due) until the
// access can be served, nothing more is on its way or the next change is past `until`. While the transfer is open
// (transfer control bit 2, the firmware's enable) something is: between two sectors channel 1 is stopped until its end
// interrupt has armed it for the next, and the chip holds AWAIT longer while it has no word to give
// (spec/cdblock/board.md 4.6), so the board runs on until the firmware brings the next word. The cycles run past `due`
// are the board's ahead of the next run, which runs that much less.
//? How long AWAIT can hold a data port access is not measured: AWAIT_LIMIT is a bound for firmware that never arms
//? the channel again, not a figure of the chip.
int CdBoard::awaitFifo(bool write, size_t words, uint64_t until)
{
	int ran = 0;
	if (!this->failed.empty() || this->holding)
	{
		return ran;
	}
	const uint64_t from = cdblock_clock_cycles(this->b);
	for (;;)
	{
		uint16_t control = 0;
		const size_t held = cdblock_host_fifo(this->b, &control);
		if (write ? held + words <= CDBLOCK_FIFO_WORDS : held >= words)
		{
			return ran;
		}
		uint64_t at = cdblock_host_fifo_due(this->b);
		if (at == 0)
		{
			const uint64_t now = cdblock_clock_cycles(this->b);
			const bool open = (control & CONTROL_ENABLE) != 0 && ((control & CONTROL_FROM_HOST) != 0) == write;
			if (!open || now - from >= AWAIT_LIMIT)
			{
				return ran;
			}
			at = now + AWAIT_STEP;
		}
		if (at > until)
		{
			return -1;
		}
		if (!runTo(at))
		{
			return ran;
		}
		ran = 1;
	}
}

//? A CPU that reaches the board at a cycle it has already run past (the slave, whose part of a segment comes after the
//? master's) sees it as it stands there: the board does not run back.
int64_t CdBoard::access(uint64_t offset, uint64_t hz, bool dataPort, bool write, size_t words, uint64_t limit)
{
	if (!this->failed.empty() || this->holding || hz == 0)
	{
		return -1;
	}
	if (offset > this->ahead)
	{
		if (!run(offset - this->ahead, hz))
		{
			return -1;
		}
		this->ahead = offset;
	}
	if (!dataPort)
	{
		return -1;
	}
	// The board's cycle at `limit`: the one it stands at when a run or a wait already took it past.
	uint64_t until = UINT64_MAX;
	if (limit != UINT64_MAX)
	{
		until = limit > this->ahead ? this->due + (this->remainder + (limit - this->ahead) * CD_BOARD_SH1_HZ) / hz
			: cdblock_clock_cycles(this->b);
	}
	const int waited = awaitFifo(write, words, until);
	if (waited < 0)
	{
		return PENDING;
	}
	if (waited == 0)
	{
		return -1;
	}
	// The board stands at the unit that served the access: the native's clock is taken up to it.
	const uint64_t now = cdblock_clock_cycles(this->b);
	if (now > this->due)
	{
		const uint64_t more = ((now - this->due) * hz + CD_BOARD_SH1_HZ - 1) / CD_BOARD_SH1_HZ;
		run(more, hz);
		this->ahead += more;
	}
	return static_cast<int64_t>(this->ahead);
}

bool CdBoard::takeFlagWrites()
{
	const bool any = cdblock_log_count(this->b) != 0;
	if (any)
	{
		cdblock_clear_log(this->b);
	}
	return any;
}

void CdBoard::hold()
{
	// CDOFF holds the SH-1 in reset: it runs nothing, and the host reads what system_bus.cpp gives a held block.
	this->holding = true;
}

void CdBoard::release()
{
	this->holding = false;
	this->lastPlayStart = this->lastPlayEnd = 0x800000;
	if (cdblock_reset(this->b) != 0)
	{
		fail();
	}
	this->due = cdblock_clock_cycles(this->b);
	this->remainder = 0;
	this->ahead = 0;
}

void CdBoard::reset()
{
	this->lastPlayStart = this->lastPlayEnd = 0x800000;
	// The clock counts from reset (cdblock.h: cdblock_clock_cycles "cycles since reset"), so due restarts from it.
	if (cdblock_reset(this->b) != 0)
	{
		fail();
	}
	this->due = cdblock_clock_cycles(this->b);
	this->remainder = 0;
	this->ahead = 0;
}

void CdBoard::setDisc()
{
	std::vector<cdblock_track> tracks;
	uint32_t leadOut = FRAME_ADDRESS_FIRST;
	for (const CdReader::Track& t : this->reader->tracks)
	{
		cdblock_track e;
		e.start = t.lbaStart + FRAME_ADDRESS_FIRST;
		e.control = t.type == "audio" ? CONTROL_AUDIO : CONTROL_DATA;
		tracks.push_back(e);
		leadOut = std::max(leadOut, t.lbaEnd + 1 + FRAME_ADDRESS_FIRST);
	}
	if (cdblock_drive_disc_tracks(this->b, tracks.data(), tracks.size(), leadOut) != 0)
	{
		fail();
	}
	// The sectors come from the image as the drive reads them (the provider), not copied into the board, so the
	// state holds no disc (cdblock.h, state).
	cdblock_drive_disc_sector_provider(this->b, &CdBoard::sectorProvider, this);
	cdblock_drive_disc_subcode_provider(this->b, &CdBoard::subcodeProvider, this);
}

void CdBoard::mount(CdReader* r)
{
	this->reader = r;
	if (!r)
	{
		eject();
		return;
	}

	// The drive starts with its tray closed and a disc in (cdblock.h): before the board's first cycle the disc is
	// the one in it at power on.
	if (cdblock_clock_cycles(this->b) == 0 && !this->holding)
	{
		setDisc();
		return;
	}

	// A disc changed while running: the lid opens, the disc goes in, the lid closes, which starts the drive as at
	// power on (cdblock.h, tray and disc).
	cdblock_drive_disc_tray(this->b, 1);
	cdblock_drive_disc_present(this->b, 0);
	cdblock_drive_disc_present(this->b, 1);
	setDisc();
	cdblock_drive_disc_tray(this->b, 0);
}

void CdBoard::emptyTray()
{
	cdblock_drive_disc_sector_provider(this->b, nullptr, nullptr);
	cdblock_drive_disc_subcode_provider(this->b, nullptr, nullptr);
	// Out with the lid open, then closed on nothing: the drive looks for a disc and reports none.
	cdblock_drive_disc_tray(this->b, 1);
	cdblock_drive_disc_present(this->b, 0);
	cdblock_drive_disc_tray(this->b, 0);
	this->reader = nullptr;
}

void CdBoard::eject()
{
	cdblock_drive_disc_sector_provider(this->b, nullptr, nullptr);
	cdblock_drive_disc_tray(this->b, 1);
	cdblock_drive_disc_present(this->b, 0);
	this->reader = nullptr;
	//? The lid stays open until a disc is mounted: the native's ejectDisc has no lid of its own.
}

// The console's drive's times for the board's (#354). CD_SEEK_CONSOLE_US is from a Play to its first sector, by the
// distance, which both blocks count in whole sector periods (_cdSeekConsoleSteps): the high-level one gives the first
// sector one period after the count. Here the drive's part of it is that count less two periods: the link frame that
// carries the command to the drive, which is under way or next as the host writes it, and the period the sector's
// words take to come in. While it reads, a target ahead is reached by reading on to it when that is sooner, as the
// high-level block does (_cdSeekSteps).
//? A seek by track, and a Seek with no sector after it, take the figure of their distance: only Plays by FAD were
//? measured. A ring seek cut short leaves the pickup where it started, as any seek (cdblock.h): the console wasn't
//? measured, nor where it leaves the pickup after the check.
//? With these times Virtua Fighter 2 (Japan) does not boot on our firmware: a Play from a pause, 290 sectors ahead,
//? is read past its end with no Pause (08H) ever sent to the drive, and the block stays BUSY. It boots with that seek
//? one sector period shorter or longer, so it is a race that the time exposes, not a figure to tune here (#354).
//? Not modelled: the longer first Play after the spin-up (CD_PLAY_LOCK_CONSOLE_MS), and a seek from stopped or from a
//? TOC read, which keep the library's seek_cycles.
uint64_t CdBoard::seekProvider(void* user, const cdblock_seek* seek)
{
	const CdBoard* self = static_cast<const CdBoard*>(user);
	// The ODE: one step and no wait, as the high-level block (CD_SEEK_ODE_STEPS). 1 is the drive's next sector period.
	if (self->driveOde && *self->driveOde)
	{
		return 1;
	}
	constexpr uint64_t CYCLES_A_US = CD_BOARD_SH1_HZ / 1000000;
	// The check's ring lies past the lead-out, and the console's wait is for the whole check: no distance's figure.
	//? How the console's 4.59 s are split between the ring's seek and the rest wasn't measured: all on the ring seek.
	if (seek->ring)
	{
		return CD_AUTH_WAIT_CONSOLE_MS * 1000ULL * CYCLES_A_US;
	}
	if (!seek->located)
	{
		return 0;
	}
	const uint32_t distance = seek->to >= seek->from ? seek->to - seek->from : seek->from - seek->to;
	uint64_t periods = cdSeekConsoleUs(distance) * CYCLES_A_US / seek->sector_cycles;
	if (seek->reading && seek->to >= seek->from)
	{
		periods = std::min<uint64_t>(periods, distance);
	}
	return periods > 2 ? (periods - 2) * seek->sector_cycles : 1;
}

int CdBoard::sectorProvider(void* user, uint32_t frameAddress, uint8_t* raw)
{
	CdBoard* self = static_cast<CdBoard*>(user);
	if (!self->reader || frameAddress < FRAME_ADDRESS_FIRST)
	{
		return 0;
	}
	const uint32_t lba = frameAddress - FRAME_ADDRESS_FIRST;
	if (!self->reader->trackOf(lba))
	{
		// Outside the image's tracks the drive keeps what it would read there (cdblock.h, sector provider).
		return 0;
	}
	const auto sector = self->reader->readSectorRaw2352(lba);
	std::memcpy(raw, sector.data(), sector.size());
	return 0;
}

// The disc's images have no subcode, and the Q the drive builds from the tracks has no pregap: in an INDEX 00 span
// of the image, the Q is written here, as the high-level block's (system_bus.cpp, play.md 0x20): the next track's,
// index 0, the relative time counting down to 0 at the last frame before its start. Elsewhere it is left as given,
// and the drive builds it.
int CdBoard::subcodeProvider(void* user, uint32_t frameAddress, uint8_t symbols[96])
{
	CdBoard* self = static_cast<CdBoard*>(user);
	if (!self->reader || frameAddress < FRAME_ADDRESS_FIRST)
	{
		return 0;
	}
	const uint32_t lba = frameAddress - FRAME_ADDRESS_FIRST;
	for (const CdReader::Track& t : self->reader->tracks)
	{
		if (lba < t.lbaPregap || lba >= t.lbaStart || t.number > 99)
		{
			continue;
		}
		const auto bcd = [](uint32_t v) { return static_cast<uint8_t>(v / 10 << 4 | v % 10); };
		const uint32_t relative = t.lbaStart - lba - 1;
		uint8_t q[12] = {
			t.type == "audio" ? CONTROL_AUDIO : CONTROL_DATA, bcd(t.number), 0,
			bcd(relative / 4500), bcd(relative / 75 % 60), bcd(relative % 75), 0,
			bcd(frameAddress / 4500), bcd(frameAddress / 75 % 60), bcd(frameAddress % 75), 0, 0 };
		// The Q's CRC (IEC 60908): x^16 + x^12 + x^5 + 1, stored inverted.
		uint16_t crc = 0;
		for (int i = 0; i < 10; i++)
		{
			crc = static_cast<uint16_t>(crc ^ q[i] << 8);
			for (int bit = 0; bit < 8; bit++)
			{
				crc = static_cast<uint16_t>(crc & 0x8000 ? crc << 1 ^ 0x1021 : crc << 1);
			}
		}
		q[10] = static_cast<uint8_t>(~crc >> 8);
		q[11] = static_cast<uint8_t>(~crc);
		for (int i = 0; i < 96; i++)
		{
			symbols[i] = static_cast<uint8_t>((q[i / 8] >> (7 - i % 8) & 1) << 6);   // Q is a symbol's bit 6
		}
		return 0;
	}
	return 0;
}

int CdBoard::audioSink(void* user, uint32_t, const uint8_t* raw, int)
{
	CdBoard* self = static_cast<CdBoard*>(user);
	if (self->audioOut)
	{
		self->audioOut(raw);
	}
	//? The speed is not passed on: ScspEngine::receiveCdda takes each sector as it comes, so at double speed twice as
	//? many a second reach it.
	return 0;
}

void CdBoard::serialize(StateIo& s)
{
	s.tag("cd board");
	s.io(this->mask);
	s.io(this->command);
	s.io(this->lastPlayStart);
	s.io(this->lastPlayEnd);
	s.io(this->other);
	s.io(this->due);
	s.io(this->remainder);
	s.io(this->ahead);
	s.io(this->holding);
	s.io(this->failed);

	// The providers, the audio sink and the firmware are not in it (cdblock.h): they are this side's, set again by
	// mount; a state saved from another firmware is refused by the library (it names the ROM by its CRC-32).
	std::vector<uint8_t> bytes;
	if (!s.loading)
	{
		bytes.resize(cdblock_state_size(this->b));
		if (cdblock_state_save(this->b, bytes.data(), bytes.size()) != 0)
		{
			throw StateError(std::string("the CD block board's state: ") + cdblock_last_error(this->b));
		}
	}
	s.io(bytes);
	if (s.loading && cdblock_state_load(this->b, bytes.data(), bytes.size()) != 0)
	{
		throw StateError(std::string("the CD block board's state: ") + cdblock_last_error(this->b));
	}
}

}