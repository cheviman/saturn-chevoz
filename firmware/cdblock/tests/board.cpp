/**
 *    Name:         board.cpp
 *    Description:  Our CD block firmware's image (#180) on the SH-1 board in the native (#179): the host reads the
 *                  signature, the drive's startup ends paused on track 1, commands are answered, and the TOC and a
 *                  sector put by the host come back through the data port, on the board's DMA and FIFO. The expected
 *                  words are spec/cdblock's (interface.md, play.md, buffer.md).
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */
#include "board_host.h"

int main(int argc, char** argv)
{
	if(argc < 2) { std::printf("usage: test_cdfw_board <cdblock_fw.bin>\n"); return 2; }
	std::ifstream file(argv[1], std::ios::binary);
	const std::vector<uint8_t> firmware((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
	const std::vector<uint8_t> image(IMAGE_SECTORS * 2048, 0x5a);
	Host h;
	std::string error;
	if(firmware.empty() || !h.reader.loadImage(image.data(), image.size(), "board.iso")
	   || !h.bus->useCdBoard(firmware, error) || !h.bus->mountDisc(&h.reader))
	{
		std::printf("FAIL the board, the image or the firmware: %s\n", error.c_str());
		return 1;
	}

	// The signature, with its flags (interface.md section 5).
	check(h.until(0x0be1, BOOT_WAIT), "HIRQ 0BE1");
	h.run(0.0001);
	h.expect("the signature", h.answer(), { 0x0043, 0x4442, 0x4c4f, 0x434b });

	// Reading CR4 lets the periodic report replace it: paused on track 1 once the TOC is read and the start sought.
	const Words paused = { 0x2100, 0x4101, 0x0100, 0x0096 };
	Words w = {};
	for(double t = 0; t < DRIVE_WAIT && w != paused; t += 0.01) { h.run(0.01); w = h.answer(); }
	h.expect("the periodic report, paused", w, paused);
	h.bus->writeWord(HIRQ, static_cast<uint16_t>(~0x0400));
	check(h.until(0x0400, 0.05), "SCDQ at the next report");

	h.expect("00", h.command({ 0x0000, 0, 0, 0 }), { 0x0100, 0x4101, 0x0100, 0x0096 });
	// 01: no card, version 1; the drive information is the lead-in reports' byte 7, 0 with the board's drive.
	h.expect("01", h.command({ 0x0100, 0, 0, 0 }), { 0x0100, 0x0001, 0x0000, 0x0000 });
	h.expect("07 rejected", h.command({ 0x0700, 0, 0, 0 }), { 0xff00, 0x4101, 0x0100, 0x0096 });

	// The TOC of one data track from 150 (play.md, 0x02's table), lead-out after the image's sectors.
	h.expect("02", h.command({ 0x0200, 0, 0, 0 }, 0x0003), { 0x4100, 0x00cc, 0, 0 });
	const std::vector<uint16_t> toc = h.read(204);
	check(toc[0] == 0x4100 && toc[1] == 0x0096, "track 1 at 150");
	check(toc[2] == 0xffff && toc[197] == 0xffff, "no track 2 or 99");
	check(toc[198] == 0x4101 && toc[200] == 0x4101, "first and last track 1");
	check(toc[202] == 0x4100 && toc[203] == 150 + IMAGE_SECTORS, "the lead-out");
	h.expect("06 after the TOC", h.command({ 0x0600, 0, 0, 0 }), { 0x0100, 0x00cc, 0, 0 });

	// A sector put and got back: the channel from the host, then to it, with the FIFO.
	h.expect("64", h.command({ 0x6400, 0, 0x0000, 1 }, 0x0003), { 0x4100, 0x4101, 0x0100, 0x0096 });
	std::vector<uint16_t> data(1024);
	for(size_t i = 0; i < data.size(); i++) data[i] = static_cast<uint16_t>(i * 257 + 1);
	for(uint16_t word : data) h.bus->writeWord(DATA_PORT, word);
	h.run(0.001);
	h.expect("06 after the put", h.command({ 0x0600, 0, 0, 0 }, 0x0081), { 0x0100, 0x0400, 0, 0 });
	h.expect("51", h.command({ 0x5100, 0, 0x0000, 0 }), { 0x0100, 0, 0, 1 });
	h.expect("61", h.command({ 0x6100, 0, 0x0000, 1 }, 0x0003), { 0x4100, 0x4101, 0x0100, 0x0096 });
	const std::vector<uint16_t> got = h.read(1024);
	check(got == data, "the sector comes back as it went");
	h.expect("06 after the get", h.command({ 0x0600, 0, 0, 0 }, 0x0081), { 0x0100, 0x0400, 0, 0 });

	h.expect("04 reset", h.command({ 0x0401, 0xffff, 0, 0xffff }, 0x0bc1), { 0x0000, 0x4101, 0x0100, 0x0096 });
	h.run(0.2);   // the drive's pause after the reset: the status reads 0 until it reports it
	h.expect("50", h.command({ 0x5000, 0, 0, 0 }), { 0x0100, 200, 0x1800, 200 });
	h.expect("ff", h.command({ 0xff00, 0, 0x1234, 0x5678 }), { 0x1234, 0x5678, 0x1234, 0x5678 });
	check(h.bus->cdBoard && h.bus->cdBoard->failure().empty(), "the board has not failed: "
	      + (h.bus->cdBoard ? h.bus->cdBoard->failure() : std::string("none")));

	std::printf("%s: %d failures\n", failures ? "FAIL" : "PASS", failures);
	return failures ? 1 : 0;
}
