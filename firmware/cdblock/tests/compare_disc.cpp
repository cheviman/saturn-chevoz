/**
 *    Name:         compare_disc.cpp
 *    Description:  Play, the file system and the disc check (#180): the same host steps given to the high-level CD block
 *                  and to our firmware's image on the SH-1 board (the emulated interface chip and drive), each on its own
 *                  console with the same disc. After each step the answer, the HIRQ flags and the words read agree.
 *                  Times aren't compared: each side is waited for. The disc is one data track, with and without a Saturn
 *                  header.
 *    Version:      0.1.1
 *    Created:      26-12-2026
 *    Modified:     31-12-2026
 *    Author:       Sebastian Toyos
 */
#include "board_host.h"

#include "iso.h"

namespace
{
	// The flags a step is compared on: CSCT, SCDQ and CMOK's company that each side raises at its own time are left out.
	constexpr uint16_t COMPARED = 0x0001 | 0x0002 | 0x0010 | 0x0020 | 0x0040 | 0x0080 | 0x0100 | 0x0200;
	constexpr uint16_t EFLS_FLAG = 0x0200;
	constexpr double STEP_WAIT = 20.0;

	struct Both
	{
		Host high, ours;
		bool load(const std::vector<uint8_t>& firmware, const std::vector<uint8_t>& image)
		{
			std::string error;
			high.high = true;
			for(Host* h : { &high, &ours })
				if(!h->reader.loadImage(image.data(), image.size(), "compare_disc.iso")) return false;
			const bool ok = ours.bus->useCdBoard(firmware, error) && ours.bus->mountDisc(&ours.reader)
			                && high.bus->mountDisc(&high.reader);
			if(!ok) std::printf("FAIL the board, the image or the firmware: %s\n", error.c_str());
			return ok;
		}

		// The status as the periodic reports give it: no command, which would clear the flags.
		static uint16_t status(Host& h) { return static_cast<uint16_t>(h.answer()[0] >> 8 & 0x0f); }

		static bool settle(Host& h, uint16_t want)
		{
			for(double t = 0; t < STEP_WAIT; t += 0.05)
			{
				h.run(0.05);
				if(status(h) == want) return true;
			}
			return false;
		}

		void boot()
		{
			for(Host* h : { &high, &ours })
			{
				h->run(1.0);
				check(settle(*h, 1), h->high ? "the high-level block pauses" : "our firmware pauses");
			}
		}

		// The command on both; then `wait` flags, then `then` as the drive's status (-1 none); the answer (without the
		// periodic bit) and the compared flags agree. Returns ours.
		Words same(const std::string& name, const Words& w, uint16_t wait = 0, int then = -1)
		{
			Words a[2];
			uint16_t flags[2];
			int i = 0;
			for(Host* h : { &high, &ours })
			{
				a[i] = h->command(w);
				if(wait) check(h->until(wait, STEP_WAIT), name + (h->high ? ": the high-level block's flags" : ": our flags"));
				if(then >= 0) check(settle(*h, static_cast<uint16_t>(then)), name + (h->high ? ": the high-level block" : ": ours") + " settles");
				h->run(0.05);
				flags[i] = static_cast<uint16_t>(h->bus->readWord(HIRQ) & COMPARED);
				// Without the periodic bit; nor CR1's bit 7, which the high-level block clears at a data play's pause and
				// ours keeps, as spec/cdblock says (conformance_known.txt, play#16).
				a[i][0] &= 0xdf7f;
				i++;
			}
			check(a[0] == a[1], name + ": answers: high level " + show(a[0]) + ", ours " + show(a[1]));
			char text[64];
			std::snprintf(text, sizeof text, "high level %04X, ours %04X", flags[0], flags[1]);
			check(flags[0] == flags[1], name + ": flags: " + text);
			return a[1];
		}

		// A transfer's words, then 06.
		void data(const std::string& name, const Words& w, size_t count)
		{
			same(name, w, 0x0002);
			const std::vector<uint16_t> a = high.read(count), b = ours.read(count);
			size_t at = 0;
			while(at < count && a[at] == b[at]) at++;
			check(at == count, name + ": the words differ from word " + std::to_string(at) + " of " + std::to_string(count));
			same(name + ", 06", { 0x0600, 0, 0, 0 });
		}
	};

	void run(const std::vector<uint8_t>& firmware, bool saturn)
	{
		const std::vector<uint8_t> image = make_image(saturn);
		const std::string disc = saturn ? "with a header: " : "no header: ";
		Both b;
		if(!b.load(firmware, image)) { failures++; return; }
		b.boot();

		b.same(disc + "E1 before a check", { 0xe100, 0, 0, 0 });
		b.same(disc + "E0", { 0xe000, 0, 0, 0 }, EFLS_FLAG, 1);
		b.same(disc + "E1", { 0xe100, 0, 0, 0 });

		b.same(disc + "30", { 0x3000, 0, 0x0000, 0 }, 0x0040);
		b.same(disc + "10, four sectors", { 0x1080, 0x0098, 0x0080, 0x0004 }, 0x0010, 1);
		b.same(disc + "00 at the play's end", { 0x0000, 0, 0, 0 });
		b.same(disc + "51", { 0x5100, 0, 0x0000, 0 });
		for(uint16_t i = 0; i < 4; i++) b.data(disc + "61 sector " + std::to_string(i), { 0x6100, i, 0x0000, 1 }, 1024);
		b.same(disc + "62", { 0x6200, 0, 0x0000, 0xffff }, 0x0080);

		b.same(disc + "70 root", { 0x7000, 0, 0x00ff, 0xffff }, EFLS_FLAG, 1);
		b.same(disc + "72", { 0x7200, 0, 0, 0 });
		b.data(disc + "73 the file", { 0x7300, 0, 0x0000, 2 }, 6);
		b.data(disc + "73 the table", { 0x7300, 0, 0x00ff, 0xffff }, 6);
		b.same(disc + "73 past the table", { 0x7300, 0, 0x0000, 9 });
		b.same(disc + "71", { 0x7100, 0, 0x0000, 2 }, EFLS_FLAG);
		b.same(disc + "70 on a file", { 0x7000, 0, 0x0000, 2 });
		b.same(disc + "74", { 0x7400, 0, 0x0100, 2 }, EFLS_FLAG, 1);
		b.same(disc + "51 of the file", { 0x5100, 0, 0x0100, 0 });
		for(uint16_t i = 0; i < 3; i++) b.data(disc + "file sector " + std::to_string(i), { 0x6100, i, 0x0100, 1 }, 1024);
		b.same(disc + "75 with nothing to abort", { 0x7500, 0, 0, 0 }, EFLS_FLAG, 1);

		b.same(disc + "11 seek", { 0x1180, 0x00b0, 0, 0 }, 0, 1);
		b.data(disc + "20 the Q", { 0x2000, 0, 0, 0 }, 5);
		// //? 11 ffffff already paused outside the range: ours sets PEND again, the high-level block does not; play.md
		// section 9 does not say whether a pause lands then, so it is not compared.
		b.same(disc + "11 stop", { 0x1100, 0x0000, 0, 0 }, 0, 2);
		b.same(disc + "11 back", { 0x1180, 0x0096, 0, 0 }, 0, 1);
		b.same(disc + "10 again", { 0x1080, 0x0098, 0x0080, 0x0004 }, 0x0010, 1);
		b.same(disc + "12 scan forward", { 0x1200, 0, 0, 0 }, 0x0010, 1);
		b.same(disc + "05 tray", { 0x0500, 0, 0, 0 }, 0x0020 | EFLS_FLAG, 6);
		b.same(disc + "E1 with the tray open", { 0xe100, 0, 0, 0 });
		b.same(disc + "72 with the tray open", { 0x7200, 0, 0, 0 });
		check(b.ours.bus->cdBoard->failure().empty(), disc + "the board has not failed");
	}
}

int main(int argc, char** argv)
{
	if(argc < 2) { std::printf("usage: test_cdfw_compare_disc <cdblock_fw.bin>\n"); return 2; }
	std::ifstream file(argv[1], std::ios::binary);
	const std::vector<uint8_t> firmware((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
	run(firmware, false);
	run(firmware, true);
	std::printf("%s: %d failures\n", failures ? "FAIL" : "PASS", failures);
	return failures ? 1 : 0;
}
