/**
 *    Name:         board_disc.cpp
 *    Description:  Our CD block firmware's image (#180) on the SH-1 board reading a disc: the disc check (E0, E1), a
 *                  play into the buffer through a filter, the file system (70-75), seek, scan, the tray and the Q.
 *                  The disc is an ISO 9660 image made here, with no Saturn header (the check ends with 2, which
 *                  lets sectors through), and then the same with one (3, which does not: auth.md).
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */
#include "board_host.h"

#include <cstring>

namespace
{
	constexpr uint16_t CMOK = 0x0001, DRDY = 0x0002, CSCT = 0x0004, PEND = 0x0010, DCHG = 0x0020, EHST = 0x0080,
	                   EFLS = 0x0200;
	constexpr uint32_t SECTORS = 64, ROOT_LBA = 20, FILE_LBA = 24, FILE_BYTES = 5000;

	void both32(uint8_t* p, uint32_t v)
	{
		for(int i = 0; i < 4; i++) { p[i] = static_cast<uint8_t>(v >> (8 * i)); p[7 - i] = p[i]; }
	}

	// One ISO 9660 record; returns its length.
	size_t record(uint8_t* p, uint32_t lba, uint32_t bytes, uint8_t flags, const std::string& name)
	{
		const size_t length = 33 + name.size() + (name.size() % 2 ? 0 : 1);
		std::memset(p, 0, length);
		p[0] = static_cast<uint8_t>(length);
		both32(p + 2, lba);
		both32(p + 10, bytes);
		p[25] = flags;
		p[32] = static_cast<uint8_t>(name.size());
		std::memcpy(p + 33, name.data(), name.size());
		return length;
	}

	std::vector<uint8_t> make_image(bool saturn)
	{
		std::vector<uint8_t> image(SECTORS * 2048, 0);
		for(size_t i = 2 * 2048; i < image.size(); i++) image[i] = static_cast<uint8_t>(i / 2048 + i);
		if(saturn) std::memcpy(image.data(), "SEGA SEGASATURN ", 16);
		uint8_t* pvd = image.data() + 16 * 2048;
		std::memset(pvd, 0, 2048);
		std::memcpy(pvd, "\001CD001\001", 7);
		record(pvd + 156, ROOT_LBA, 2048, 2, std::string(1, '\0'));
		uint8_t* root = image.data() + ROOT_LBA * 2048;
		std::memset(root, 0, 2048);
		size_t at = record(root, ROOT_LBA, 2048, 2, std::string(1, '\0'));
		at += record(root + at, ROOT_LBA, 2048, 2, std::string(1, '\1'));
		record(root + at, FILE_LBA, FILE_BYTES, 0, "A.BIN;1");
		return image;
	}

	struct Disc : Host
	{
		bool load(const std::vector<uint8_t>& firmware, const std::vector<uint8_t>& image)
		{
			std::string error;
			const bool ok = reader.loadImage(image.data(), image.size(), "board_disc.iso")
			                && bus->useCdBoard(firmware, error) && bus->mountDisc(&reader);
			if(!ok) std::printf("FAIL the board, the image or the firmware: %s\n", error.c_str());
			return ok;
		}

		uint16_t status()
		{
			return static_cast<uint16_t>(command({ 0, 0, 0, 0 })[0] >> 8);
		}

		// The status once the drive's reports have settled on one of them.
		bool settles(uint16_t want, double seconds)
		{
			uint16_t got = 0xffff;
			for(double t = 0; t < seconds; t += 0.05)
			{
				run(0.05);
				got = status();
				if(got == want) return true;
			}
			std::printf("status %02X, want %02X, report %s\n", got, want, show(answer()).c_str());
			return false;
		}

		void paused()
		{
			check(until(0x0be1, BOOT_WAIT), "the signature's flags");
			check(settles(0x01, DRIVE_WAIT), "paused after the startup");
		}

		uint16_t disc_check()
		{
			command({ 0xe000, 0, 0, 0 });
			check(until(EFLS, DRIVE_WAIT), "EFLS for E0");
			return command({ 0xe100, 0, 0, 0 })[1];
		}

		// The words of a transfer the command opens, then 06.
		std::vector<uint16_t> fetch(const Words& w, size_t count)
		{
			command(w, DRDY);
			const std::vector<uint16_t> words = read(count);
			command({ 0x0600, 0, 0, 0 });
			return words;
		}

		bool same(const std::vector<uint16_t>& words, const std::vector<uint8_t>& image, uint32_t lba, uint32_t bytes)
		{
			for(uint32_t i = 0; i < bytes / 2; i++)
				if(words[i] != (image[lba * 2048 + 2 * i] << 8 | image[lba * 2048 + 2 * i + 1])) return false;
			return true;
		}
	};
}

int main(int argc, char** argv)
{
	if(argc < 2) { std::printf("usage: test_cdfw_board_disc <cdblock_fw.bin>\n"); return 2; }
	std::ifstream file(argv[1], std::ios::binary);
	const std::vector<uint8_t> firmware((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
	const std::vector<uint8_t> plain = make_image(false), headed = make_image(true);

	{
		Disc h;
		if(!h.load(firmware, plain)) return 1;
		h.paused();
		check(h.command({ 0xe100, 0, 0, 0 })[1] == 0, "no result before a check");
		check(h.disc_check() == 2, "a disc with no Saturn header: 2");
		check(h.settles(0x01, DRIVE_WAIT), "paused after the check");

		// Four sectors from 00:02:02 into partition 0.
		h.command({ 0x3000, 0, 0x0000, 0 }, 0x0040);
		h.command({ 0x1080, 0x0098, 0x0080, 0x0004 });
		check(h.until(PEND, DRIVE_WAIT), "PEND at the play's end");
		check(h.bus->readWord(HIRQ) & CSCT, "CSCT for the sectors");
		check(h.settles(0x01, DRIVE_WAIT), "paused at the end");
		h.expect("51 after the play", h.command({ 0x5100, 0, 0x0000, 0 }), { 0x0100, 0, 0, 4 });
		h.expect("32", h.command({ 0x3200, 0, 0, 0 }), { 0x0100, 0, 0, 0 });
		for(uint16_t i = 0; i < 4; i++)
			check(h.same(h.fetch({ 0x6100, i, 0x0000, 1 }, 1024), plain, 2 + i, 2048),
			      "sector " + std::to_string(i) + " is the image's");

		// Sixteen sectors in one 63, read as fast as the port gives them: DMA channel 1's end interrupt arms each
		// next one while the FIFO holds the last words (#180).
		h.command({ 0x6200, 0, 0x0000, 0xffff }, EHST);
		h.command({ 0x1080, 0x0098, 0x0080, 0x0010 });
		check(h.until(PEND, DRIVE_WAIT), "PEND at the second play's end");
		check(h.settles(0x01, DRIVE_WAIT), "paused at the second end");
		h.command({ 0x6300, 0, 0x0000, 0x0010 }, DRDY);
		const std::vector<uint16_t> all = h.read(16 * 1024);
		check(h.same(all, plain, 2, 16 * 2048), "63: sixteen sectors, every word in order");
		const Words ended = h.command({ 0x0600, 0, 0, 0 });
		check((ended[0] & 0xff) == 0 && ended[1] == 0x4000, "06 reports their 0x4000 words: " + show(ended));

		// The root, its file and the file's sectors.
		h.command({ 0x7000, 0, 0x00ff, 0xffff });
		check(h.until(EFLS, DRIVE_WAIT), "EFLS for the root");
		const Words scope = h.command({ 0x7200, 0, 0, 0 });
		check(scope[1] == 1 && scope[2] == 0x0100 && scope[3] == 2, "72: one file from ID 2, the last: " + show(scope));
		const std::vector<uint16_t> info = h.fetch({ 0x7300, 0, 0x0000, 2 }, 6);
		check(info[0] == 0 && info[1] == FILE_LBA + 150 && info[2] == 0 && info[3] == FILE_BYTES && info[5] == 0,
		      "73: the file's frame and length");
		h.command({ 0x7400, 0, 0x0100, 2 });
		check(h.until(EFLS, DRIVE_WAIT), "EFLS for the file");
		check(h.command({ 0x5100, 0, 0x0100, 0 })[3] == 3, "three sectors of the file in partition 1");
		for(uint16_t i = 0; i < 3; i++)
			check(h.same(h.fetch({ 0x6100, i, 0x0100, 1 }, 1024), plain, FILE_LBA + i, 2048),
			      "file sector " + std::to_string(i) + " is the image's");

		// Seek, then the Q there.
		h.command({ 0x1180, 0x00b0, 0, 0 });
		check(h.settles(0x01, DRIVE_WAIT), "paused after a seek");
		const std::vector<uint16_t> q = h.fetch({ 0x2000, 0, 0, 0 }, 5);
		check(q[0] == 0x4101 && q[1] == 0x0100 && q[4] == 0x00b0, "20: the Q at the frame sought");
		h.command({ 0x1200, 0, 0, 0 });
		check(h.until(PEND, DRIVE_WAIT), "PEND at the scan's end");
		check(h.settles(0x01, DRIVE_WAIT), "paused after the scan");

		h.command({ 0x0500, 0, 0, 0 });
		check(h.until(DCHG | EFLS, DRIVE_WAIT), "DCHG and EFLS for the tray");
		check(h.settles(0x06, DRIVE_WAIT), "tray open");
		check((h.command({ 0xe100, 0, 0, 0 })[1] & 0xff) == 0, "no result with the tray open");
		h.expect("72 with no table", h.command({ 0x7200, 0, 0, 0 }), { 0xffff, 0xffff, 0xffff, 0xffff });
		check(h.bus->cdBoard && h.bus->cdBoard->failure().empty(), "the board has not failed");
	}
	{
		Disc h;
		if(!h.load(firmware, headed)) return 1;
		h.paused();
		check(h.disc_check() == 3, "a Saturn header and no ring to read: 3");
		check(h.settles(0x01, DRIVE_WAIT), "paused after the check");
		h.command({ 0x3000, 0, 0x0000, 0 }, 0x0040);
		h.command({ 0x1080, 0x0098, 0x0080, 0x0004 });
		check(h.until(PEND, DRIVE_WAIT), "PEND at the play's end");
		check(h.command({ 0x3100, 0, 0, 0 })[2] == 0xff00, "31: the connection cleared by the dropped sectors");
		check(h.command({ 0x5100, 0, 0x0000, 0 })[3] == 0, "nothing in the partition");
	}
	std::printf("%s: %d failures\n", failures ? "FAIL" : "PASS", failures);
	return failures ? 1 : 0;
}
