/**
 *    Name:         compare.cpp
 *    Description:  Our CD block firmware's logic (#180, with fake_hal.c's interface chip, FIFO, DMA and drive link)
 *                  beside the high-level CD block, command by command: CR1-CR4, the HIRQ bits, the words moved and
 *                  what the sectors hold after. Both get the same disc (one data track at frame 150) and the same
 *                  sectors, put by the host. Where spec/cdblock says the high-level one differs from the console's
 *                  firmware, the case gives the specification's words (fw() instead of same()), with the item of
 *                  spec/cdblock/native.md or the section it comes from.
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     27-12-2026
 *    Author:       Sebastian Toyos
 */
#include "system_bus/system_bus.h"
#include "cd/cd.h"

extern "C"
{
#include "../cdfw.h"
#include "fake_hal.h"
}

#include <array>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace
{
	constexpr uint32_t HIRQ = 0x25890008;
	constexpr uint32_t CR1 = 0x25890018, CR_STEP = 4;
	constexpr uint32_t DATA_PORT = 0x25818000;
	constexpr uint32_t IMAGE_SECTORS = 64;
	constexpr uint32_t START = 150;   // track 1's frame address
	// HIRQ bits the two raise at their own times: the periodic report's (SCDQ) and a drive sector's (CSCT).
	constexpr uint16_t UNTIMED = HIRQ_SCDQ | 0x0004;
	constexpr int TURNS = 100000;   // bound of any wait

	int failures = 0, checks = 0;
	void check(bool ok, const std::string& what)
	{
		checks++;
		if(!ok) failures++;
		if(!ok) std::printf("FAIL %s\n", what.c_str());
	}

	using Words = std::array<uint16_t, 4>;
	struct Result { Words cr; uint16_t hirq; };

	std::string show(const Result& r)
	{
		char text[64];
		std::snprintf(text, sizeof text, "%04X %04X %04X %04X hirq %04X", r.cr[0], r.cr[1], r.cr[2], r.cr[3], r.hirq);
		return text;
	}

	struct Sides
	{
		saturn::CdReader reader;
		std::unique_ptr<saturn::SystemBus> bus = std::make_unique<saturn::SystemBus>();

		// --- the firmware ---
		void idle()
		{
			for(int i = 0; i < TURNS && (fake_command_waiting() || cdfw_busy()); i++) cdfw_step();
		}

		Result firmware(const Words& cr)
		{
			fake_hirq_clear(0);
			fake_command(cr.data());
			cdfw_step();
			idle();
			Result r;
			fake_response(r.cr.data());
			r.hirq = static_cast<uint16_t>(fake_hirq() & ~UNTIMED);
			return r;
		}

		// --- the high-level CD block ---
		Result high(const Words& cr)
		{
			bus->writeWord(HIRQ, 0);
			for(uint32_t i = 0; i < 4; i++) bus->writeWord(CR1 + CR_STEP * i, cr[i]);
			for(int i = 0; i < TURNS && bus->cdCmdPending >= 0; i++) bus->cdTick(0.01);
			// Its DRDY, ESEL, EHST and copies come after CMOK, as the firmware's idle() lets them on this side.
			for(int i = 0; i < TURNS && bus->cdPending(); i++) bus->cdTick(0.01);
			if(bus->cdPending()) check(false, "the high-level block still has a flag or a copy to come after its command");
			Result r;
			for(uint32_t i = 0; i < 4; i++) r.cr[i] = bus->readWord(CR1 + CR_STEP * i);
			// Its CR1 carries the CD-ROM flag in bit 7 of the low byte, which the firmware's report reads 0 after a
			// pause (native.md, "The report", item 8).
			if((r.cr[1] >> 8) == 0x41 && (r.cr[0] & 0xff) == 0x80) r.cr[0] &= 0xff00;
			r.hirq = static_cast<uint16_t>(bus->readWord(HIRQ) & ~UNTIMED);
			return r;
		}

		// A command taken at once, without waiting for the work behind the one before.
		Words now(const Words& cr)
		{
			fake_command(cr.data());
			cdfw_step();
			Words out;
			fake_response(out.data());
			return out;
		}

		// Both sides give the same answer and flags.
		Result same(const std::string& name, const Words& cr)
		{
			const Result a = firmware(cr), b = high(cr);
			check(a.cr == b.cr && a.hirq == b.hirq, name + ": firmware " + show(a) + ", high level " + show(b));
			return a;
		}

		// The firmware answers as spec/cdblock says; the high-level block is run too, to keep its state in step.
		Result fw(const std::string& name, const Words& cr, const Words& want, uint16_t flags)
		{
			const Result a = firmware(cr);
			high(cr);
			const Result w = { want, flags };
			check(a.cr == w.cr && a.hirq == w.hirq, name + ": firmware " + show(a) + ", spec " + show(w));
			return a;
		}

		// HIRQ after the command's later work (EHST after 06, say) is in the Result of the command that raised it,
		// as both do it before the next is taken.

		// --- data ---
		std::vector<uint16_t> firmwareRead(size_t count)
		{
			std::vector<uint16_t> words;
			while(words.size() < count) { words.push_back(fake_read_word()); idle(); }
			return words;
		}

		std::vector<uint16_t> highRead(size_t count)
		{
			std::vector<uint16_t> words;
			while(words.size() < count) words.push_back(bus->readWord(DATA_PORT));
			return words;
		}

		void read(const std::string& name, size_t count)
		{
			const auto a = firmwareRead(count), b = highRead(count);
			size_t at = 0;
			while(at < count && a[at] == b[at]) at++;
			check(at == count, name + ": the words differ from word " + std::to_string(at) + " of " + std::to_string(count));
		}

		void write(const std::vector<uint16_t>& words)
		{
			for(uint16_t w : words) { fake_write_word(w); idle(); }
			for(uint16_t w : words) bus->writeWord(DATA_PORT, w);
		}

		// The drive's link: one frame, taken by the firmware.
		void frame(const std::array<uint8_t, 11>& report)
		{
			fake_frame(report.data());
			for(int i = 0; i < TURNS && !fake_frame_over(); i++) cdfw_step();
			cdfw_step();
		}
	};

	uint8_t bcd(uint32_t n) { return static_cast<uint8_t>(((n / 10) << 4) | (n % 10)); }

	std::array<uint8_t, 11> report(uint8_t status, uint8_t ctrl, uint8_t track, uint8_t point, uint32_t fad)
	{
		return { status, ctrl, track, point, 0, 0, 0, 0, bcd(fad / 4500), bcd((fad / 75) % 60), bcd(fad % 75) };
	}

	// A raw sector the host puts at length 3: sync, header (MSF of fad, mode), subheader twice, then bytes that
	// tell the sector apart.
	std::vector<uint16_t> sector(uint32_t fad, uint8_t mode, uint8_t file, uint8_t channel, uint8_t submode)
	{
		std::vector<uint8_t> b(2352);
		for(size_t i = 0; i < b.size(); i++) b[i] = static_cast<uint8_t>(fad * 31 + i);
		for(int i = 0; i < 12; i++) b[i] = (i == 0 || i == 11) ? 0 : 0xff;
		b[12] = bcd(fad / 4500);
		b[13] = bcd((fad / 75) % 60);
		b[14] = bcd(fad % 75);
		b[15] = mode;
		for(int i = 0; i < 2; i++) { b[16 + 4 * i] = file; b[17 + 4 * i] = channel; b[18 + 4 * i] = submode; b[19 + 4 * i] = 0; }
		std::vector<uint16_t> words;
		for(size_t i = 0; i < b.size(); i += 2) words.push_back(static_cast<uint16_t>(b[i] << 8 | b[i + 1]));
		return words;
	}

	Words c(uint16_t a, uint16_t b = 0, uint16_t d = 0, uint16_t e = 0) { return { a, b, d, e }; }

	// Every slot is in the free list or in one partition, once, and the counts say so.
	bool buffer_whole()
	{
		std::vector<int> seen(SECTORS, 0);
		int free_n = 0, filed = 0;
		for(uint8_t slot = cdfw.free_head; slot != NONE && free_n <= SECTORS; slot = cdfw.next[slot])
		{
			if(slot >= SECTORS) return false;
			seen[slot]++;
			free_n++;
		}
		for(int part = 0; part < PARTITIONS; part++)
		{
			int n = 0;
			for(uint8_t slot = cdfw.head[part]; slot != NONE && n <= SECTORS; slot = cdfw.next[slot])
			{
				if(slot >= SECTORS) return false;
				seen[slot]++;
				n++;
			}
			if(n != cdfw.count[part]) return false;
			filed += n;
		}
		for(int one : seen)
			if(one != 1) return false;
		return free_n == cdfw.free_count && filed == cdfw.filed;
	}

	// Numbers out of range, from the lead-in and from the host: none may be taken, or reach past a table.
	void out_of_range(Sides& s)
	{
		const auto boot = [&]()
		{
			fake_reset();
			cdfw_boot();
			s.frame(report(0x46, 0x41, 1, 1, START));
			s.frame(report(0x46, 0x41, 1, 1, START));
		};
		const auto entry = [&](uint8_t point, uint8_t number)
		{
			std::array<uint8_t, 11> r = report(0x04, 0x41, 0, point, START);
			r[8] = number;
			s.frame(r);
		};

		// A0 and A1 carry a track number in BCD, 01 to 99 (drive.md, "Reading the TOC"): anything else is ignored.
		for(int bad : { 0x00, 0x0a, 0x1a, 0xa0, 0xd0, 0xff })
		{
			boot();
			entry(0xa0, static_cast<uint8_t>(bad));
			entry(0xa1, static_cast<uint8_t>(bad));
			entry(0xa2, 0x00);
			check(cdfw.drive.first_track == 0 && cdfw.drive.last_track == 0,
			      "A0 and A1 of " + std::to_string(bad) + " are not stored");
			check(s.firmware(c(0x0200)).cr[0] == 0x80ff, "no TOC from A0 and A1 of " + std::to_string(bad));
		}
		// A bad entry after a good one changes nothing: the TOC completes, with track 1 first and last.
		boot();
		entry(0xa0, 0x01);
		entry(0xa1, 0x01);
		entry(0xa0, 0xd0);
		entry(0xa1, 0xff);
		entry(0x1a, 0x00);   // a track point that is not BCD
		entry(0xa2, 0x00);
		s.frame(report(0x04, 0x41, 0, 0x01, START));
		check(cdfw.drive.disc_known && cdfw.drive.first_track == 1 && cdfw.drive.last_track == 1,
		      "bad entries after good ones are ignored");

		for(int i = 0; i < 3; i++) s.frame(report(0x46, 0x41, 1, 1, START));   // the seek to the start settles

		// The host's filter, partition, position, count and session numbers (buffer.md, "The commands").
		s.firmware(c(0x48fc));
		s.firmware(c(0x6000, 0x0000));
		s.firmware(c(0x6400, 0, 0x0000, 2));
		s.firmware(c(0x0600));
		const auto status = [&](const Words& cr) { return s.firmware(cr).cr[0] >> 8; };
		for(int n : { 24, 128, 255 })
			for(int code : { 0x40, 0x41, 0x42, 0x43, 0x44, 0x45, 0x47, 0x51, 0x52, 0x54, 0x55, 0x61, 0x62, 0x63, 0x64, 0x65, 0x66 })
			{
				const bool byFirst = code == 0x65 || code == 0x66;   // their source partition; the filter in CR1
				check(status(c(static_cast<uint16_t>(code << 8), 0, static_cast<uint16_t>(n << 8), 1)) == 0xff,
				      "code " + std::to_string(code) + " with number " + std::to_string(n) + " is rejected");
				if(byFirst)
					check(status(c(static_cast<uint16_t>(code << 8 | n), 0, 0x0000, 1)) == 0xff,
					      "copy or move into filter " + std::to_string(n) + " is rejected");
			}
		check(status(c(0x3000, 0, 0x1800)) == 0xff, "30 to filter 24 is rejected");
		check(status(c(0x4601, 0xfe00, 0x0000)) == 0xff, "46 to partition 254 is rejected");
		check(status(c(0x4602, 0x00fe, 0x0000)) == 0xff, "46 to filter 254 is rejected");
		check(status(c(0x4800, 0, 0xff00)) == 0xff, "48 of partition 255 is rejected");
		for(int pos : { 2, 200, 0x100, 0x8000, 0xfffe })
			for(int code : { 0x52, 0x54, 0x55, 0x61, 0x62, 0x63, 0x65, 0x66 })
				check(status(c(static_cast<uint16_t>(code << 8), static_cast<uint16_t>(pos), 0x0000, 1)) == 0x81,
				      "code " + std::to_string(code) + " at position " + std::to_string(pos) + " waits");
		for(int count : { 0, 3, 201, 0x100, 0x102, 0xfffe })
			for(int code : { 0x52, 0x61, 0x62, 0x63, 0x65, 0x66 })
				check(status(c(static_cast<uint16_t>(code << 8), 0, 0x0000, static_cast<uint16_t>(count))) == 0x81,
				      "code " + std::to_string(code) + " of " + std::to_string(count) + " sectors waits");
		for(int count : { 0, 199, 201, 0x101, 0xffff })
			check(status(c(0x6400, 0, 0x0000, static_cast<uint16_t>(count))) == 0x81,
			      "a put of " + std::to_string(count) + " sectors waits");
		check(s.firmware(c(0x03ff)).cr == c(0x0100, 0x0000, 0xffff, 0xffff), "03 of session 255");
		check(buffer_whole(), "the buffer's lists after the out-of-range numbers");

		// A TOC read again is not held until it is whole: 02 and 03 wait (play.md, 0x02 and 0x03). The tray opens,
		// then closes on a disc.
		s.frame(report(0x80, 0, 0, 0, 0));
		check(!cdfw.drive.disc_known, "no disc is known with the tray open");
		check(s.firmware(c(0x0300)).cr == c(0x0600, 0x0000, 0xffff, 0xffff), "03 with the tray open");
		s.frame(report(0x46, 0x41, 1, 1, START));
		check(cdfw.drive.toc_reading && !cdfw.drive.disc_known, "the TOC is read again, and no disc is known yet");
		for(int code : { 0x0200, 0x0300, 0x0301 })
		{
			const Words got = s.firmware(c(static_cast<uint16_t>(code))).cr;
			check(got == c(0x80ff, 0xffff, 0xffff, 0xffff), "command " + std::to_string(code) + " waits while the TOC is read again");
		}
		// "No disc" from a drive that held one and paused on it is fatal (drive.md section 3).
		boot();
		entry(0xa0, 0x01);
		entry(0xa1, 0x01);
		entry(0xa2, 0x00);
		s.frame(report(0x04, 0x41, 0, 0x01, START));
		for(int i = 0; i < 4; i++) s.frame(report(0x46, 0x41, 1, 1, START));
		check(cdfw.report.status == ST_PAUSE, "paused after the startup's seek");
		s.frame(report(0x83, 0, 0, 0, 0));
		check(cdfw.report.status == ST_FATAL, "no disc under a pause is fatal");
	}
}

int main()
{
	Sides s;
	const std::vector<uint8_t> image(IMAGE_SECTORS * 2048, 0);
	if(!s.reader.loadImage(image.data(), image.size(), "compare.iso") || !s.bus->mountDisc(&s.reader))
	{
		std::printf("FAIL the test image did not mount\n");
		return 1;
	}
	// The high-level block paused on the disc's start, as after its startup.
	{
		auto& cd = *s.bus->cd;
		cd.phase = "paused";
		cd.pos.status = 0x01;
		s.bus->_cdPositionFrom(0x800000 | START);
	}

	fake_reset();
	cdfw_boot();
	{
		Result r;
		fake_response(r.cr.data());
		check(r.cr == Words{ 0x0043, 0x4442, 0x4c4f, 0x434b }, "the signature: " + show({ r.cr, 0 }));
		check(fake_hirq() == HIRQ_BOOT, "HIRQ at the signature");
	}

	// Before the drive's first report (interface.md section 5).
	Result r = s.firmware(c(0x0000));
	check(r.cr == Words{ 0x00ff, 0xffff, 0xffff, 0xffff }, "00 before the first report: " + show(r));
	r = s.firmware(c(0x0100));
	check(r.cr == Words{ 0x0000, 0x0001, 0x0000, 0xff00 }, "01 before the first report: " + show(r));
	r = s.firmware(c(0x0200));
	check(r.cr == Words{ 0x80ff, 0xffff, 0xffff, 0xffff }, "02 before the TOC waits: " + show(r));
	r = s.firmware(c(0x0300));
	check(r.cr == Words{ 0x80ff, 0xffff, 0xffff, 0xffff }, "03 before the TOC waits: " + show(r));

	// The drive's startup (drive.md section 5): paused, then the TOC read and the seek to the start.
	const uint32_t leadOut = START + IMAGE_SECTORS;
	s.frame(report(0x46, 0x41, 1, 1, START));
	s.frame(report(0x46, 0x41, 1, 1, START));   // carries 03: its report is not looked at
	check(fake_sent()[0] == 0x03 && fake_sent()[1] == 1 && fake_sent()[10] == 2, "the TOC command goes out: 03, session 1");
	s.frame(report(0x04, 0x41, 0, 0xa0, 1 * 4500));
	s.frame(report(0x04, 0x41, 0, 0xa1, 1 * 4500));
	s.frame(report(0x04, 0x41, 0, 0xa2, leadOut));
	s.frame(report(0x04, 0x41, 0, 0x01, START));
	s.frame(report(0x22, 0, 0, 0, 0));
	check(fake_sent()[0] == 0x09 && fake_sent()[3] == START && fake_sent()[10] == 2, "the seek to the start: 09 to 150");
	r = s.firmware(c(0x0000));
	check(r.cr == Words{ 0x0000, 0x4101, 0x0100, 0x0096 }, "busy with the target while it seeks: " + show(r));
	s.frame(report(0x46, 0x41, 1, 1, START));
	s.frame(report(0x46, 0x41, 1, 1, START));

	s.same("00 paused", c(0x0000));
	// native.md, "01 Get Hardware Info" (item 9): the native answers an MPEG card.
	s.fw("01", c(0x0100), c(0x0100, 0x0001, 0x0000, 0x0000), HIRQ_CMOK);
	s.same("03 whole disc", c(0x0300));
	s.same("03 session 1", c(0x0301));
	s.same("03 session 2", c(0x0302));

	// 02: the TOC, the transfer's WAITs, 06.
	s.same("02", c(0x0200));
	s.fw("02 again while open", c(0x0200), c(0x8100, 0x4101, 0x0100, 0x0096), HIRQ_CMOK);
	s.read("TOC", 204);
	s.same("06 after the TOC", c(0x0600));
	// Nothing open: 06 answers ffffff.
	s.same("06 with nothing open", c(0x0600));

	// Rejected codes (interface.md 6.1), and FF (native.md item 17: the native has none).
	for(int code : { 0x07, 0x13, 0x33, 0x57, 0x76, 0x80, 0x90, 0xb0, 0xe3, 0xfe })
		s.same("rejected " + std::to_string(code), c(static_cast<uint16_t>(code << 8)));
	s.fw("ff subcode 0", c(0xff00, 0, 0x1234, 0x5678), c(0x1234, 0x5678, 0x1234, 0x5678), HIRQ_CMOK);
	s.fw("ff subcode 1", c(0xff01), c(0x0000, 0x00f0, 0x0000, 0x0000), HIRQ_CMOK);

	// Filters and the connection.
	s.same("31 at start", c(0x3100));
	s.same("32 at start", c(0x3200));
	s.same("41 at start", c(0x4100, 0, 0x0300));
	s.same("47 at start", c(0x4700, 0, 0x0300));
	s.same("30 filter 3", c(0x3000, 0, 0x0300));
	s.same("31", c(0x3100));
	s.same("30 none", c(0x3000, 0, 0xff00));
	s.same("40", c(0x4001, 0x2345, 0x0506, 0x789a));
	s.same("41", c(0x4100, 0, 0x0500));
	s.same("42", c(0x4207, 0x1122, 0x0533, 0x4455));
	s.same("43", c(0x4300, 0, 0x0500));
	s.same("44", c(0x445f, 0, 0x0500));
	s.same("45", c(0x4500, 0, 0x0500));
	s.same("44 initialize", c(0x4481, 0, 0x0500));
	s.same("45 after it", c(0x4500, 0, 0x0500));
	s.same("41 after it", c(0x4100, 0, 0x0500));
	s.same("46", c(0x4603, 0x0908, 0x0200));
	s.same("47", c(0x4700, 0, 0x0200));
	for(int code : { 0x40, 0x41, 0x42, 0x43, 0x44, 0x45, 0x47, 0x51 })
		s.same("filter 24 " + std::to_string(code), c(static_cast<uint16_t>(code << 8), 0, 0x1800));
	s.same("30 filter 24", c(0x3000, 0, 0x1800));
	s.same("46 partition 24", c(0x4601, 0x1800, 0x0000));
	s.same("48 partition 24", c(0x4800, 0, 0x1800));
	s.same("60 length 4", c(0x6004, 0x0000));
	s.same("48 everything", c(0x48fc));
	s.same("50 empty", c(0x5000));

	// Sectors by put, at length 3 so the header and subheader are the host's.
	s.same("60 length 3", c(0x6003, 0x0300));
	s.same("64 three sectors", c(0x6400, 0, 0x0000, 3));
	s.same("61 while a put is open", c(0x6100, 0, 0x0000, 1));
	std::vector<uint16_t> put;
	for(const auto& one : { sector(1000, 2, 1, 2, 0x08), sector(1001, 2, 1, 3, 0x28), sector(1002, 1, 0, 0, 0) })
		put.insert(put.end(), one.begin(), one.end());
	s.write(put);
	s.same("06 after the put", c(0x0600));
	s.same("50 with three", c(0x5000));
	s.same("51", c(0x5100, 0, 0x0000));
	for(uint16_t pos = 0; pos < 3; pos++) s.same("54 position " + std::to_string(pos), c(0x5400, pos, 0x0000));
	s.same("54 last", c(0x5400, 0xffff, 0x0000));
	// native.md, "Commands" item 10: 54 and 55 past the end answer WAIT; the native rejects.
	s.fw("54 past the end", c(0x5400, 3, 0x0000), c(0x8100, 0x4101, 0x0100, 0x0096), HIRQ_CMOK);
	s.same("55", c(0x5500, 0, 0x0000, 1001));
	s.same("56", c(0x5600));
	s.same("55 none at or below", c(0x5500, 0, 0x0000, 500));
	s.same("56 none", c(0x5600));
	for(uint16_t length = 0; length < 4; length++)
	{
		s.same("60 length " + std::to_string(length), c(static_cast<uint16_t>(0x6000 | length), 0xff00));
		s.same("52 all", c(0x5200, 0, 0x0000, 0xffff));
		s.same("53", c(0x5300));
		s.same("61 all", c(0x6100, 0, 0x0000, 0xffff));
		const size_t words = s.bus->cd ? (length == 0 ? 0x400 + 0x48a + 0x400 : 3 * (length == 1 ? 0x490 : length == 2 ? 0x492 : 0x498)) : 0;
		s.read("61 at length " + std::to_string(length), words);
		s.same("06 after all", c(0x0600));
	}
	// interface.md, 0x06: the count is what the interface took, six words ahead of the host (native.md item 15).
	s.same("61 one", c(0x6100, 0, 0x0000, 1));
	s.read("61 one, 100 words", 100);
	s.fw("06 after 100 words", c(0x0600), c(0x0100, 106, 0, 0), HIRQ_CMOK | HIRQ_EHST);

	// Copy, move, delete. The filter the copies enter at (filter 4) takes file 1 to partition 6.
	s.same("46 filter 4", c(0x4601, 0x06ff, 0x0400));
	s.same("42 filter 4", c(0x4200, 0x0000, 0x0401, 0x0000));
	s.same("44 filter 4", c(0x4401, 0, 0x0400));
	// ECPY comes when the copy ends (buffer.md, 0x65); both have ended when the answer is compared.
	s.same("65", c(0x6504, 0, 0x0000, 0xffff));
	s.same("67", c(0x6700));
	s.same("51 source", c(0x5100, 0, 0x0000));
	s.same("51 copies", c(0x5100, 0, 0x0600));
	s.same("66", c(0x6604, 0, 0x0000, 2));
	s.same("51 source after the move", c(0x5100, 0, 0x0000));
	s.same("51 destination after the move", c(0x5100, 0, 0x0600));
	s.same("62", c(0x6200, 1, 0x0600, 2));
	s.same("51 after 62", c(0x5100, 0, 0x0600));
	s.same("54 after 62", c(0x5400, 1, 0x0600));
	s.same("62 empty", c(0x6200, 0, 0x0900, 1));
	s.same("63", c(0x6300, 0, 0x0600, 1));
	s.same("51 during 63", c(0x5100, 0, 0x0600));
	s.read("63", 0x498);
	s.same("06 after 63", c(0x0600));
	s.same("50 after 63", c(0x5000));
	s.same("48 one partition", c(0x4800, 0, 0x0600));
	s.same("48 all", c(0x4804));
	s.same("50 empty again", c(0x5000));
	s.same("64 none", c(0x6400, 0, 0x0000, 0));
	s.same("64 too many", c(0x6400, 0, 0x0000, 201));

	// The full buffer: 200 sectors, BFUL (buffer.md, "The buffer"). Short puts file every slot taken.
	s.same("64 all", c(0x6400, 0, 0x0000, 200));
	s.write(std::vector<uint16_t>(6, 0));
	s.same("06 after six words", c(0x0600));
	s.same("50 full", c(0x5000));
	s.same("64 into a full buffer", c(0x6400, 0, 0x0000, 1));
	s.same("66 in a full buffer", c(0x6601, 0, 0x0000, 1));
	s.same("51 moved", c(0x5100, 0, 0x0100));

	// What a filter tests and where the sectors go (buffer.md): each case copies partition 1's three sectors through
	// filter 7, whose false output is filter 8, and counts the partitions 7 and 8 take them to.
	s.same("48 before the routing", c(0x48fc));
	s.same("60 length 3 again", c(0x6003, 0x0300));
	s.same("64 to filter 1", c(0x6400, 0, 0x0100, 3));
	std::vector<uint16_t> three;
	for(const auto& one : { sector(2000, 2, 1, 2, 0x08), sector(2001, 2, 1, 3, 0x28), sector(2002, 1, 1, 2, 0x08) })
		three.insert(three.end(), one.begin(), one.end());
	s.write(three);
	s.same("06 after filling partition 1", c(0x0600));
	// filter 7: file 1, channel 2, submode mask and value 08; range of one frame at 2001.
	s.same("42 filter 7", c(0x4202, 0xff00, 0x0701, 0x0800));
	s.same("40 filter 7", c(0x4000, 2001, 0x0700, 1));
	for(int mode : { 0x00, 0x01, 0x02, 0x03, 0x04, 0x11, 0x12, 0x13, 0x10, 0x20, 0x40, 0x50, 0x51, 0x43 })
	{
		const std::string name = "mode " + std::to_string(mode);
		s.same(name + " 44", c(static_cast<uint16_t>(0x4400 | mode), 0, 0x0700));
		s.same(name + " 46 false output", c(0x4602, 0x0008, 0x0700));
		s.same(name + " 65", c(0x6507, 0, 0x0100, 0xffff));
		s.same(name + " 51 taken", c(0x5100, 0, 0x0700));
		s.same(name + " 51 refused", c(0x5100, 0, 0x0800));
		s.same(name + " 48 partition 7", c(0x4800, 0, 0x0700));
		s.same(name + " 48 partition 8", c(0x4800, 0, 0x0800));
	}

	// The firmware's own order (buffer.md), which the high-level block does not have (native.md, "Commands" 7, 12,
	// 13, 15 and 18): the firmware alone.
	{
		const Words paused = c(0x0100, 0x4101, 0x0100, 0x0096), wait = c(0x8100, 0x4101, 0x0100, 0x0096);
		s.firmware(c(0x48fc));
		s.firmware(c(0x6000, 0x0000));   // 1024 words a sector
		s.firmware(c(0x6400, 0, 0x0000, 4));
		for(int i = 0; i < 6; i++) { fake_write_word(0); s.idle(); }
		s.firmware(c(0x0600));
		check(s.now(c(0x4400, 0, 0x0100)) == paused, "a setting is answered before it is carried out");
		check(s.now(c(0x4400, 0, 0x0100)) == wait, "a second setting before the first is carried out waits");
		s.idle();
		s.now(c(0x6501, 0, 0x0000, 0xffff));
		check(s.now(c(0x6700)) == c(0x01ff, 0, 0, 0), "67 is ff while a copy runs");
		check(s.now(c(0x6601, 0, 0x0000, 1)) == wait, "66 waits while a copy runs");
		s.idle();
		check(s.now(c(0x6700)) == c(0x0100, 0, 0, 0), "67 is 0 after a whole copy");
		// A copy cut short by 48 bit 3.
		fake_hirq_clear(0);
		s.now(c(0x6502, 0, 0x0000, 0xffff));
		s.now(c(0x4808));
		s.idle();
		check(s.now(c(0x6700)) == c(0x0101, 0, 0, 0), "67 is 1 after a copy cut short");
		check((fake_hirq() & HIRQ_ECPY) != 0, "ECPY when a copy is cut short");
		// 62 past the next sector of an open get of four: it ends after that one, and 06 answers ffffff.
		s.firmware(c(0x48fc));
		s.firmware(c(0x6400, 0, 0x0000, 4));
		fake_write_word(0);
		s.firmware(c(0x0600));
		s.firmware(c(0x6100, 0, 0x0000, 4));
		s.firmwareRead(1024);
		s.firmware(c(0x6200, 3, 0x0000, 1));
		s.firmwareRead(2 * 1024);
		check(fake_read_word() == 0, "nothing after the next sector");
		check(s.firmware(c(0x0600)).cr == c(0x01ff, 0xffff, 0, 0), "06 answers ffffff after it");
		// The same from the next sector on: the get goes on.
		s.firmware(c(0x48fc));
		s.firmware(c(0x6400, 0, 0x0000, 3));
		fake_write_word(0);
		s.firmware(c(0x0600));
		s.firmware(c(0x6100, 0, 0x0000, 3));
		s.firmwareRead(1024);
		s.firmware(c(0x6200, 2, 0x0000, 1));
		s.firmwareRead(2 * 1024);
		check(s.firmware(c(0x0600)).cr == c(0x0100, 0x0c00, 0, 0), "a get whose sectors are deleted goes on: 0xc00 words");
	}

	s.fw("48 for the reset", c(0x48fc), c(0x0100, 0x4101, 0x0100, 0x0096), HIRQ_CMOK | HIRQ_ESEL);
	// 04 with the reset bit: settings and buffer back to the start (interface.md, 0x04); native.md items 10-13.
	s.fw("04 reset", c(0x0401, 0xffff, 0, 0xffff), c(0x0000, 0x4101, 0x0100, 0x0096), HIRQ_CMOK | HIRQ_INIT_RESET);
	s.bus->cd->pos.status = 0x01;   // the native's 04 sets BUSY and pauses on its own time
	for(int i = 0; i < 4; i++) s.frame(report(0x46, 0x41, 1, 1, START));   // and so does ours: the drive's pause
	s.same("50 after the reset", c(0x5000));
	s.same("31 after the reset", c(0x3100));

	out_of_range(s);

	std::printf("%s: %d of %d checks\n", failures ? "FAIL" : "PASS", checks - failures, checks);
	return failures ? 1 : 0;
}
