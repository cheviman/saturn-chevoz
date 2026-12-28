/**
 *    Name:         seek.cpp
 *    Description:  A seek of the console's drive (#284): the status and the FAD the CD block reports during it, the time to
 *                  the first sector by the distance, and a Play of the same start while the drive reads (#253). What is
 *                  expected is the console's: cd_seek 0.3.0's two cases (22-12-2026), cd_play 0.1.2's times and cd_replay's
 *                  rule (16-12-2026), US Model 2, Daytona USA's pressed disc. And SCDQ's rate, one a sector period (#331),
 *                  and a Play sent as the one before it ends (#375).
 *    Version:      0.1.2
 *    Created:      22-12-2026
 *    Modified:     28-12-2026
 *    Author:       Sebastian Toyos
 */
#include "system_bus/system_bus.h"
#include "sh2/sh2.h"
#include "cd/cd.h"

#include <cstdint>
#include <cstdio>
#include <memory>
#include <vector>

namespace
{
	constexpr uint32_t CD_CR1_AT = 0x25890018;       // CR1-CR4, four bytes apart
	constexpr uint32_t CD_CR_STEP = 4;
	constexpr uint32_t CD_HIRQ_AT = 0x25890008;      // HIRQ: a 0 written clears a bit
	constexpr uint16_t HIRQ_SCDQ = 0x0400;
	constexpr double SECTORS_PER_MS = 0.15;          // cdTick's unit is a sector at 2x, 1/150 s
	constexpr double TICK_MS = 0.02;                 // under a command's 0.05 sectors (0.33 ms), so times hold to it

	constexpr uint8_t ST_BUSY = 0x00;
	constexpr uint8_t ST_PAUSE = 0x01;
	constexpr uint8_t ST_PLAY = 0x03;
	constexpr uint8_t ST_SEEK = 0x04;
	constexpr uint32_t POS_FAD = 0x800000;           // a Play's position or length given in sectors
	constexpr int32_t AUTH_SATURN = 4;

	constexpr size_t DISC_SECTORS = 3300;            // past F2813's end, FAD 0BB0h
	constexpr size_t SECTOR_BYTES = 2048;
	constexpr char DISC_SIGNATURE[] = "SEGA SEGASATURN ";

	int failures = 0;

	void check(bool ok, const char* name, const char* what, double got, double low, double high)
	{
		if(!ok) failures++;
		std::printf("%s %s: %s %g (want %g to %g)\n", ok ? "PASS" : "FAIL", name, what, got, low, high);
	}

	void within(const char* name, const char* what, double got, double low, double high)
	{
		check(got >= low && got <= high, name, what, got, low, high);
	}

	struct Answer { uint8_t status; uint32_t fad; };

	// A drive paused with its pickup at `pickup`, authenticated, connected to filter 0 and partition 0.
	struct Drive
	{
		std::unique_ptr<saturn::SystemBus> bus = std::make_unique<saturn::SystemBus>();
		saturn::Sh2 master{*bus, "master"};
		double ms = 0;                               // since the last Play was sent

		Drive(saturn::CdReader& reader, uint32_t pickup, bool ode)
		{
			this->bus->cpuMaster = &this->master;
			this->bus->cdDriveOde = ode;
			this->bus->mountDisc(&reader);
			auto& cd = *this->bus->cd;
			cd.phase = "paused";
			cd.playLockPending = false;
			cd.authType = AUTH_SATURN;
			cd.driveConn = 0;
			cd.filters[0].connTrue = 0;
			cd.filters[0].mode = 0;
			this->bus->_cdPositionFrom(POS_FAD | pickup);
			cd.pos.status = ST_PAUSE;
			cd.accum = 0;
		}

		void wait(double untilMs)
		{
			while(this->ms < untilMs) { this->bus->cdTick(TICK_MS * SECTORS_PER_MS); this->ms += TICK_MS; }
		}

		Answer command(uint16_t cr1, uint16_t cr2, uint16_t cr3, uint16_t cr4)
		{
			const uint16_t cr[] = { cr1, cr2, cr3, cr4 };
			for(uint32_t i = 0; i < 4; i++) this->bus->writeWord(CD_CR1_AT + CD_CR_STEP * i, cr[i]);
			while(this->bus->cdCmdPending >= 0) this->wait(this->ms + TICK_MS / 2);
			const uint16_t first = this->bus->readWord(CD_CR1_AT);
			const uint16_t high = this->bus->readWord(CD_CR1_AT + CD_CR_STEP * 2);
			const uint16_t low = this->bus->readWord(CD_CR1_AT + CD_CR_STEP * 3);
			return { static_cast<uint8_t>(first >> 8), (static_cast<uint32_t>(high & 0xFF) << 16) | low };
		}

		Answer play(uint32_t fad, uint32_t count)
		{
			this->ms = 0;
			return this->command(static_cast<uint16_t>(0x1080 | (fad >> 16)), static_cast<uint16_t>(fad),
				static_cast<uint16_t>(0x0080 | (count >> 16)), static_cast<uint16_t>(count));
		}

		Answer status() { return this->command(0, 0, 0, 0); }
		size_t held() const { return this->bus->cd->part[0].size(); }

		// The ms at which partition 0 holds `count` sectors, or -1 past `limitMs`.
		double untilHeld(size_t count, double limitMs)
		{
			while(this->held() < count && this->ms < limitMs) this->wait(this->ms + TICK_MS / 2);
			return this->held() >= count ? this->ms : -1;
		}
	};

	void answer(const char* name, const char* what, Answer got, uint8_t status, uint32_t fad)
	{
		const bool ok = got.status == status && got.fad == fad;
		if(!ok) failures++;
		std::printf("%s %s: %s %02X %06X (want %02X %06X)\n", ok ? "PASS" : "FAIL", name, what, got.status, got.fad, status, fad);
	}

	// cd_seek's cases: the Play's answer and the one right behind it hold the FAD the pickup left, every later one
	// the seek's own; BUSY first, SEEK after it, until the first sector.
	void seek(saturn::CdReader& reader, const char* name, uint32_t from, uint32_t to, uint32_t count, double low, double high)
	{
		Drive d(reader, from, false);
		answer(name, "the Play's answer", d.play(to, count), ST_BUSY, from);
		d.wait(1.0);
		answer(name, "at 1 ms", d.status(), ST_BUSY, to);
		d.wait(10);      // the console's BUSY lasted 11 and 15 ms
		answer(name, "at 10 ms", d.status(), ST_BUSY, to);
		int wrong = 0;
		for(double at = 21; at < low - 5; at += 5)
		{
			d.wait(at);
			const Answer a = d.status();
			if(a.status != ST_SEEK || a.fad != to) wrong++;
		}
		within(name, "answers from 21 ms on that aren't SEEK at the Play's FAD:", wrong, 0, 0);
		within(name, "first sector, ms:", d.untilHeld(1, 1000), low, high);
	}
}

int main()
{
	saturn::CdReader reader;
	std::vector<uint8_t> bytes(DISC_SECTORS * SECTOR_BYTES, 0);
	for(size_t i = 0; i + 1 < sizeof(DISC_SIGNATURE); i++) bytes[i] = static_cast<uint8_t>(DISC_SIGNATURE[i]);
	if(!reader.loadImage(bytes.data(), bytes.size(), "seek.iso")) { std::printf("seek: the disc would not load\n"); return 1; }

	// The times are the console's lowest and highest at that distance, and a drive step (6.7 ms) on each side.
	seek(reader, "B265", 0x0C88, 0x0B7F, 43, 148, 177);
	seek(reader, "F2813", 0x00AD, 0x0BAA, 6, 178, 194);

	{
		// #331: one SCDQ a sector period with a disc in, 6.667 ms (spec/cdblock/interface.md 4.3; the console counted
		// 30 in a pause of 13 fields and 67 in one of 30, cd_seek 0.3.0). 500 ms paused, HIRQ's SCDQ cleared as each
		// is seen: 75. A library that serves its stream on SCDQ takes a sector a period: raised once a field, as before
		// #331 (29 or 30 here), X-Men vs. Street Fighter fell behind its stream and left for the CD player.
		Drive d(reader, 0x0C88, false);
		int raised = 0;
		d.bus->writeWord(CD_HIRQ_AT, static_cast<uint16_t>(~HIRQ_SCDQ));
		while(d.ms < 500)
		{
			d.wait(d.ms + 1);
			if(d.bus->readWord(CD_HIRQ_AT) & HIRQ_SCDQ) { raised++; d.bus->writeWord(CD_HIRQ_AT, static_cast<uint16_t>(~HIRQ_SCDQ)); }
		}
		within("pause", "SCDQs in 500 ms:", raised, 74, 76);
	}
	{
		// #253: the second Play of the same start is answered with the FAD the pickup had reached, seeks back to its
		// start and keeps the sectors already held.
		Drive d(reader, 0x0C88, false);
		d.play(0x0B7F, 19);
		within("again", "4 sectors held, ms:", d.untilHeld(4, 1000), 1, 1000);
		answer("again", "the second Play's answer", d.play(0x0B7F, 15), ST_BUSY, 0x0B7F + 4);
		within("again", "the next sector, ms:", d.untilHeld(5, 1000), 102, 145);
		within("again", "the 5th sector's FAD:", d.bus->_cdFadOfSector(d.bus->cd->part[0][4]), 0x0B7F, 0x0B7F);
		d.wait(d.ms + 300);
		within("again", "sectors held at the end:", static_cast<double>(d.held()), 19, 19);
	}
	{
		// #375: the next piece of a file, a Play from the FAD where the one before it ended. From the pause it takes the
		// console's time at distance 0 (131.1 ms, the median of cd_play 0.1.2's nine, and a drive step on each side), and
		// so it does in the end's report of status 0. Right behind the last sector the drive is still in PLAY and reads
		// on: one step and the sector. //? The console's own time in these two wasn't measured (#377).
		const struct { const char* name; double after; uint8_t status; double low, high; } sent[] = {
			{ "piece, last sector", 0, ST_PLAY, 6, 21 }, { "piece, end's report", 7, ST_BUSY, 124, 138 },
			{ "piece, pause", 30, ST_PAUSE, 124, 138 } };
		for(const auto& s : sent)
		{
			Drive d(reader, 0x0C88, false);
			d.play(0x0B7F, 4);
			within(s.name, "4 sectors held, ms:", d.untilHeld(4, 1000), 1, 1000);
			d.wait(d.ms + s.after);
			within(s.name, "the status the drive is in:", d.bus->cd->pos.status, s.status, s.status);
			d.play(0x0B7F + 4, 4);
			within(s.name, "the next sector, ms:", d.untilHeld(5, 1000), s.low, s.high);
		}
		// The control: a Play 8 sectors ahead while the range goes on is reached by reading on (#284), 53 ms at 2x.
		Drive d(reader, 0x0C88, false);
		d.play(0x0B7F, 40);
		d.untilHeld(4, 1000);
		d.play(0x0B7F + 4 + 8, 4);
		within("ahead", "the next sector, ms:", d.untilHeld(5, 1000), 40, 75);
	}
	{
		// The control: the ODE's seek is one step, so B265's times come out far under the console's.
		Drive d(reader, 0x0C88, true);
		d.play(0x0B7F, 43);
		within("ode", "first sector, ms:", d.untilHeld(1, 1000), 0, 20);
	}
	std::printf("seek: %d failures\n", failures);
	return failures ? 1 : 0;
}
