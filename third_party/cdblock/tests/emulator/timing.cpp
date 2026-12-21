// Device timing: the card's data requests and video interrupt, and the transfer FIFO on DMA
// channel 1.
#include "test.h"

namespace
{

const uint8_t card_rom[16] = {};
const cdblock_options timed{CDBLOCK_DEVICE_TIMING, card_rom, sizeof card_rom};

void card_requests()
{
    Program p;
    p.loop();
    for (bool timing : {true, false})
    {
        cdblock_options options = timed;
        if (!timing)
            options.flags = 0;
        Board b(p, &options);
        const uint8_t words[4] = {0x11, 0x11, 0x22, 0x22};
        cdblock_poke(b, 0x09000000, words, 4);
        b.write(0x05ffff0f, 1, 0x0d);       // TIOR1: capture A on falling edges
        b.write(0x05ffff10, 1, 0x01);       // TIER1: IMIEA
        b.write(0x05ffff05, 1, 0x0d);       // TIOR0 likewise, for the audio line
        b.write(0x05ffff60, 4, 0x09000000); // SAR2
        b.write(0x05ffff64, 4, 0x0a10001e); // DAR2: the card's video port
        b.write(0x05ffff6a, 2, 2);          // TCR2
        b.write(0x05ffff6e, 2, 0x1909);     // CHCR2: source incremented, IMIA1, words, DE
        b.write(0x05ffff48, 2, 0x0001);
        CHECK(b.run(3 * CDBLOCK_CARD_PERIOD + 8) == CDBLOCK_EXIT_BUDGET);
        const auto video = b.log(CDBLOCK_LOG_CARD_VIDEO);
        if (timing)
        {
            // Two requests moved the channel's words, a period apart. The third, past its end,
            // stays in TSR1.
            CHECK(video.size() == 2 && video[0].value == 0x1111 && video[1].value == 0x2222);
            CHECK(video[0].instruction == CDBLOCK_CARD_PERIOD &&
                  video[1].instruction == uint64_t(2) * CDBLOCK_CARD_PERIOD);
            CHECK(b.peek(0x05ffff6a, 2) == 0 && (b.peek(0x05ffff6f, 1) & 2));
            CHECK((b.peek(0x05ffff11, 1) & 1) && (b.peek(0x05ffff07, 1) & 1));
        }
        else
        {
            CHECK(video.empty() && b.peek(0x05ffff6a, 2) == 2 && !(b.peek(0x05ffff07, 1) & 1));
        }
    }
}

void card_requests_on_the_clock()
{
    // With the clock the card's requests keep time on it, video and audio each its own, and go on
    // while the CPU sleeps; a run of instructions shorter than a period makes none.
    const cdblock_options options{CDBLOCK_DEVICE_TIMING | CDBLOCK_CLOCK, card_rom, sizeof card_rom};
    Program p;
    for (int i = 0; i < 200; ++i)
        p.nop();
    p.sleep();           // SR.I is 15 after the reset: nothing wakes it
    p.loop();
    Board b(p, &options);
    const uint8_t words[4] = {0x11, 0x11, 0x22, 0x22};
    cdblock_poke(b, 0x09000000, words, 4);
    b.write(0x05ffff0f, 1, 0x0d);       // TIOR1: capture A on falling edges
    b.write(0x05ffff10, 1, 0x01);       // TIER1: IMIEA, which the DMA request needs
    b.write(0x05ffff05, 1, 0x0d);       // TIOR0 likewise, for the audio line
    b.write(0x05ffff60, 4, 0x09000000); // SAR2
    b.write(0x05ffff64, 4, 0x0a10001e); // DAR2: the card's video port
    b.write(0x05ffff6a, 2, 2);          // TCR2
    b.write(0x05ffff6e, 2, 0x1909);     // CHCR2: source incremented, IMIA1, words, DE
    b.write(0x05ffff48, 2, 0x0001);
    CHECK(b.run() == CDBLOCK_EXIT_SLEEP && cdblock_instructions(b) > 3 * CDBLOCK_CARD_PERIOD);
    const uint64_t now = cdblock_clock_cycles(b);
    CHECK(now < CDBLOCK_CARD_VIDEO_CYCLES && b.log(CDBLOCK_LOG_CARD_VIDEO).empty());
    CHECK(cdblock_clock_next(b) == CDBLOCK_CARD_VIDEO_CYCLES - now);
    CHECK(cdblock_clock_advance(b, CDBLOCK_CARD_VIDEO_CYCLES - now - 1) == 0 && b.log(CDBLOCK_LOG_CARD_VIDEO).empty());
    CHECK(cdblock_clock_advance(b, 1) == 0);
    auto video = b.log(CDBLOCK_LOG_CARD_VIDEO);
    CHECK(video.size() == 1 && video[0].value == 0x1111);
    CHECK(cdblock_clock_next(b) == CDBLOCK_CARD_VIDEO_CYCLES);
    CHECK(cdblock_clock_advance(b, CDBLOCK_CARD_VIDEO_CYCLES) == 0);
    video = b.log(CDBLOCK_LOG_CARD_VIDEO);
    CHECK(video.size() == 2 && video[1].value == 0x2222 && b.peek(0x05ffff6a, 2) == 0);
    // The audio line falls at its own period, which the video requests in between do not move.
    CHECK(!(b.peek(0x05ffff07, 1) & 1));
    CHECK(cdblock_clock_advance(b, CDBLOCK_CARD_AUDIO_CYCLES - 1 - cdblock_clock_cycles(b)) == 0 &&
          !(b.peek(0x05ffff07, 1) & 1));
    CHECK(cdblock_clock_advance(b, 1) == 0 && (b.peek(0x05ffff07, 1) & 1));
    // A reset starts both periods again.
    CHECK(cdblock_reset(b) == 0 && cdblock_clock_next(b) == CDBLOCK_CARD_VIDEO_CYCLES);
}

void card_video_interrupt()
{
    Program p;
    p.loop();
    Board b(p, &timed);
    CHECK(b.run(uint64_t(4) * CDBLOCK_CARD_PERIOD) == CDBLOCK_EXIT_BUDGET && !(b.peek(0x05ffff1b, 1) & 2));
    b.write(0x05ffff19, 1, 0x50); // TIOR2: capture B on falling edges
    // Armed by the next period, which starts here, and sent by the one after.
    CHECK(b.run(CDBLOCK_CARD_PERIOD) == CDBLOCK_EXIT_BUDGET && !(b.peek(0x05ffff1b, 1) & 2));
    CHECK(b.run(1) == CDBLOCK_EXIT_BUDGET && (b.peek(0x05ffff1b, 1) & 2));
    // Once per reset.
    b.read(0x05ffff1b, 1);
    b.write(0x05ffff1b, 1, 0xfd);
    CHECK(b.run(uint64_t(8) * CDBLOCK_CARD_PERIOD) == CDBLOCK_EXIT_BUDGET && !(b.peek(0x05ffff1b, 1) & 2));
    cdblock_reset(b);
    b.write(0x05ffff19, 1, 0x50);
    CHECK(b.run(2 * CDBLOCK_CARD_PERIOD + 8) == CDBLOCK_EXIT_BUDGET && (b.peek(0x05ffff1b, 1) & 2));
}

// Channel 1 between the buffer and the data port, single address with DACK, burst, words, DE.
void arm_channel1(Board &b, uint32_t address, uint16_t words, bool from_host)
{
    b.write(from_host ? 0x05ffff54 : 0x05ffff50, 4, address);
    b.write(0x05ffff5a, 2, words);
    b.write(0x05ffff5e, 2, from_host ? 0x435d : 0x125d);
    b.write(0x05ffff48, 2, 0x0001);
}

void fifo_loopback()
{
    // The firmware's startup test of the interface: the FIFO reset (2, then 8), four words sent
    // toward the host, the FIFO reset again with the direction turned (3, then 1), the four words
    // read back.
    Program p;
    p.loop();
    Board b(p, &timed);
    const uint8_t words[8] = {0xaa, 0x55, 0x55, 0xaa, 0x12, 0x34, 0x56, 0x78};
    cdblock_poke(b, 0x09000000, words, sizeof words);
    b.write(0x0a000002, 2, 2);
    b.write(0x0a000002, 2, 8);
    arm_channel1(b, 0x09000000, 4, false);
    b.write(0x0a000002, 2, 4);
    CHECK(b.peek(0x05ffff5a, 2) == 0 && (b.peek(0x05ffff5f, 1) & 2));
    b.write(0x0a000002, 2, 3);
    b.write(0x0a000002, 2, 1);
    // The reset emptied the FIFO and kept its stored words, which the reads give in turn.
    CHECK(cdblock_host_fifo(b, nullptr) == 0 && (b.peek(0x0a000002, 2) & 4));
    CHECK(b.read(0x0a000000, 2) == 0xaa55 && b.read(0x0a000000, 2) == 0x55aa);
    CHECK(b.read(0x0a000000, 2) == 0x1234 && b.read(0x0a000000, 2) == 0x5678);
    // Past them a stored word never written, zero from reset.
    uint32_t value = 1;
    CHECK(cdblock_bus_read(b, 0x0a000000, 2, &value) == 0 && value == 0);
}

void fifo_reset_drops_leftovers()
{
    // A transfer toward the host that the host ends early leaves words in the FIFO. The next
    // transfer's reset (2, then 0) drops them, so the host reads only that transfer's words.
    Program p;
    p.loop();
    Board b(p, &timed);
    uint8_t bytes[20];
    for (unsigned i = 0; i < 20; ++i)
        bytes[i] = uint8_t(i);
    cdblock_poke(b, 0x09001000, bytes, sizeof bytes);
    arm_channel1(b, 0x09001000, 8, false);
    b.write(0x0a000002, 2, 4);
    uint16_t out[4] = {};
    CHECK(cdblock_host_transfer(b, 2, nullptr, out) == 2 && out[1] == 0x0203);
    b.write(0x0a000002, 2, 8); // the transfer's end
    CHECK(cdblock_host_fifo(b, nullptr) == CDBLOCK_FIFO_WORDS);
    b.write(0x0a000002, 2, 2);
    b.write(0x0a000002, 2, 0);
    CHECK(cdblock_host_fifo(b, nullptr) == 0);
    b.read(0x05ffff5e, 2); // CHCR1 read with TE set, so the next write clears it
    arm_channel1(b, 0x09001010, 2, false);
    b.write(0x0a000002, 2, 4);
    CHECK(cdblock_host_transfer(b, 4, nullptr, out) == 2 && out[0] == 0x1011 && out[1] == 0x1213);
}

void fifo_host_transfers()
{
    Program p;
    p.loop();
    {
        Board b(p, &timed);
        uint8_t bytes[16];
        for (unsigned i = 0; i < 16; ++i)
            bytes[i] = uint8_t(i);
        cdblock_poke(b, 0x09001000, bytes, sizeof bytes);
        arm_channel1(b, 0x09001000, 8, false);
        b.write(0x0a000002, 2, 4);
        // The FIFO took six words and the channel waits for room.
        CHECK(b.peek(0x05ffff5a, 2) == 2 && !(b.peek(0x05ffff5f, 1) & 2));
        uint16_t out[10] = {};
        CHECK(cdblock_host_transfer(b, 10, nullptr, out) == 8);
        CHECK(out[0] == 0x0001 && out[7] == 0x0e0f && (b.peek(0x05ffff5f, 1) & 2));
    }
    {
        Board b(p, &timed);
        arm_channel1(b, 0x09002000, 3, true);
        b.write(0x0a000002, 2, 5);
        const uint16_t in[10] = {0x1111, 0x2222, 0x3333, 4, 5, 6, 7, 8, 9, 10};
        CHECK(cdblock_host_transfer(b, 3, in, nullptr) == 3);
        CHECK(b.peek(0x09002000, 4) == 0x11112222 && b.peek(0x09002004, 2) == 0x3333 && (b.peek(0x05ffff5f, 1) & 2));
        // With the channel ended the FIFO fills, and the SH-1 reads what is left by hand.
        CHECK(cdblock_host_transfer(b, 7, in + 3, nullptr) == CDBLOCK_FIFO_WORDS);
        CHECK(b.read(0x0a000000, 2) == 4 && b.read(0x0a000000, 2) == 5);
    }
}

void fifo_level()
{
    Program p;
    p.loop();
    {
        // Toward the host: eight words, six of them in the FIFO once the transfer is enabled.
        Board b(p, &timed);
        uint16_t control = 0xffff;
        CHECK(cdblock_host_fifo(b, &control) == 0 && control == 0);
        arm_channel1(b, 0x09001000, 8, false);
        b.write(0x0a000002, 2, 4);
        // The SH-1 reads bit 2 clear while the FIFO holds words, the host sees the enable.
        CHECK(cdblock_host_fifo(b, &control) == CDBLOCK_FIFO_WORDS && control == 4 && !(b.peek(0x0a000002, 2) & 4));
        // Three read, the channel's last two in: five left, none moved by asking.
        uint16_t out[8] = {};
        CHECK(cdblock_host_transfer(b, 3, nullptr, out) == 3);
        CHECK(cdblock_host_fifo(b, nullptr) == 5 && cdblock_host_fifo(b, nullptr) == 5);
        CHECK(cdblock_host_transfer(b, 8, nullptr, out) == 5 && cdblock_host_fifo(b, &control) == 0 && control == 4);
    }
    {
        // From the host: the channel takes three words, the FIFO keeps the two after them.
        Board b(p, &timed);
        arm_channel1(b, 0x09002000, 3, true);
        b.write(0x0a000002, 2, 5);
        uint16_t control = 0;
        CHECK(cdblock_host_fifo(b, &control) == 0 && control == 5);
        const uint16_t in[5] = {1, 2, 3, 4, 5};
        CHECK(cdblock_host_transfer(b, 5, in, nullptr) == 5 && cdblock_host_fifo(b, nullptr) == 2);
    }
}

void fifo_dual_address()
{
    Program p;
    p.loop();
    {
        // Toward the host: the channel reads the buffer and writes the data port itself.
        Board b(p, &timed);
        const uint8_t bytes[4] = {0x12, 0x34, 0x56, 0x78};
        cdblock_poke(b, 0x09001000, bytes, sizeof bytes);
        b.write(0x05ffff50, 4, 0x09001000); // SAR1
        b.write(0x05ffff54, 4, 0x0a000000); // DAR1: the data port
        b.write(0x05ffff5a, 2, 2);          // TCR1
        b.write(0x05ffff5e, 2, 0x105d);     // CHCR1: source incremented, DREQ1 dual address, burst, words, IE, DE
        b.write(0x05ffff48, 2, 0x0001);
        b.write(0x0a000002, 2, 4);
        uint16_t out[3] = {};
        CHECK(cdblock_host_transfer(b, 3, nullptr, out) == 2 && out[0] == 0x1234 && out[1] == 0x5678);
    }
    {
        // From the host: the channel reads the data port and writes the buffer.
        Board b(p, &timed);
        b.write(0x05ffff50, 4, 0x0a000000); // SAR1: the data port
        b.write(0x05ffff54, 4, 0x09002000); // DAR1
        b.write(0x05ffff5a, 2, 2);
        b.write(0x05ffff5e, 2, 0x405d); // CHCR1: destination incremented, DREQ1 dual address
        b.write(0x05ffff48, 2, 0x0001);
        b.write(0x0a000002, 2, 5);
        const uint16_t in[2] = {0xaaaa, 0xbbbb};
        CHECK(cdblock_host_transfer(b, 2, in, nullptr) == 2);
        CHECK(b.peek(0x09002000, 4) == 0xaaaabbbb && (b.peek(0x05ffff5f, 1) & 2));
    }
}

void fifo_units_on_the_clock()
{
    // With the clock a DREQ1 request's unit takes the bus 5 states after it, as on a console
    // SDACK1 comes 13 samples at 40 MHz after SDREQ1 (srg320's captures, "Data transfer to the
    // host"; the 5 are the least of DREQ0's, Sh7034::dreq_states). While the request holds, the
    // next unit follows on the bus, and a word toward the host enters the FIFO as its unit ends.
    // Without the 5 states the FIFO's words and the channel's count move at the request.
    const cdblock_options options{CDBLOCK_DEVICE_TIMING | CDBLOCK_CLOCK, nullptr, 0};
    Program p;
    p.loop();
    const auto to = [](const Board &x, uint64_t cycle) {
        CHECK(cycle >= cdblock_clock_cycles(x) && cdblock_clock_advance(x, cycle - cdblock_clock_cycles(x)) == 0);
    };
    const auto count = [](const Board &x) { return x.peek(0x05ffff5a, 2); };
    const auto held = [](const Board &x) { return cdblock_host_fifo(x, nullptr); };
    {
        // Toward the host: eight words, six of them in the FIFO from the transfer's request.
        Board b(p, &options);
        uint8_t bytes[16];
        for (unsigned i = 0; i < 16; ++i)
            bytes[i] = uint8_t(i);
        cdblock_poke(b, 0x09001000, bytes, sizeof bytes);
        arm_channel1(b, 0x09001000, 8, false);
        const uint64_t request = cdblock_clock_cycles(b);
        b.write(0x0a000002, 2, 4);
        CHECK(cdblock_host_fifo_due(b) == request + 5);
        to(b, request + 4);
        CHECK(count(b) == 8 && held(b) == 0);
        // The first unit on the bus: the count moved, its word not in until the unit ends.
        to(b, request + 5);
        CHECK(count(b) == 7 && held(b) == 0 && cdblock_host_fifo_due(b) > request + 5);
        // Each word in as its unit ends, the next unit on the bus then, until the FIFO is full.
        for (size_t in = 0; in < CDBLOCK_FIFO_WORDS; ++in)
        {
            const uint64_t end = cdblock_host_fifo_due(b);
            CHECK(end > cdblock_clock_cycles(b));
            if (end <= cdblock_clock_cycles(b))
                break;
            to(b, end - 1);
            CHECK(held(b) == in && count(b) == 7 - std::min<size_t>(in, 5));
            to(b, end);
            CHECK(held(b) == in + 1 && count(b) == 7 - std::min<size_t>(in + 1, 5));
        }
        CHECK(count(b) == 2 && cdblock_host_fifo_due(b) == 0);
        // Two words read make room: the next request's unit 5 states after the reads, and with it
        // held the channel's last unit after it, which ends the count with its interrupt enabled and
        // so is a sleeping CPU's next event.
        uint16_t out[8] = {};
        CHECK(cdblock_host_transfer(b, 2, nullptr, out) == 2 && out[0] == 0x0001 && out[1] == 0x0203);
        const uint64_t read = cdblock_clock_cycles(b);
        CHECK(held(b) == 4 && cdblock_host_fifo_due(b) == read + 5);
        to(b, read + 4);
        CHECK(count(b) == 2);
        to(b, read + 5);
        const uint64_t last = cdblock_host_fifo_due(b);
        CHECK(count(b) == 1 && last > read + 5 && cdblock_clock_next(b) == last - cdblock_clock_cycles(b));
        for (uint64_t due; (due = cdblock_host_fifo_due(b)) > cdblock_clock_cycles(b);)
            to(b, due);
        CHECK(count(b) == 0 && (b.peek(0x05ffff5f, 1) & 2) && held(b) == 6);
        CHECK(cdblock_host_transfer(b, 8, nullptr, out) == 6 && out[0] == 0x0405 && out[5] == 0x0e0f);
    }
    {
        // A word read while the sixth word's unit is on the bus: that word counts in the FIFO, the
        // request's unit comes 5 states after the read, after it, and no word is lost.
        Board b(p, &options);
        uint8_t bytes[16];
        for (unsigned i = 0; i < 16; ++i)
            bytes[i] = uint8_t(i);
        cdblock_poke(b, 0x09001000, bytes, sizeof bytes);
        arm_channel1(b, 0x09001000, 8, false);
        b.write(0x0a000002, 2, 4);
        to(b, cdblock_host_fifo_due(b));
        for (int in = 0; in < 5; ++in)
            to(b, cdblock_host_fifo_due(b));
        CHECK(held(b) == 5 && count(b) == 2);
        uint16_t out[8] = {};
        CHECK(cdblock_host_transfer(b, 1, nullptr, out) == 1 && out[0] == 0x0001);
        const uint64_t read = cdblock_clock_cycles(b), sixth = cdblock_host_fifo_due(b);
        CHECK(sixth > read && sixth < read + 5);
        to(b, sixth);
        CHECK(held(b) == 5 && cdblock_host_fifo_due(b) == read + 5);
        for (uint64_t due; (due = cdblock_host_fifo_due(b)) > cdblock_clock_cycles(b);)
            to(b, due);
        CHECK(count(b) == 1 && held(b) == 6);
        CHECK(cdblock_host_transfer(b, 8, nullptr, out) == 6 && out[0] == 0x0203 && out[4] == 0x0a0b &&
              out[5] == 0x0c0d);
    }
    {
        // From the host: the words stay in the FIFO until their units take them.
        Board b(p, &options);
        arm_channel1(b, 0x09002000, 3, true);
        b.write(0x0a000002, 2, 5);
        CHECK(cdblock_host_fifo_due(b) == 0);
        const uint16_t in[3] = {0x1111, 0x2222, 0x3333};
        const uint64_t request = cdblock_clock_cycles(b);
        CHECK(cdblock_host_transfer(b, 3, in, nullptr) == 3 && held(b) == 3);
        CHECK(cdblock_host_fifo_due(b) == request + 5);
        to(b, request + 4);
        CHECK(count(b) == 3 && held(b) == 3);
        to(b, request + 5);
        CHECK(count(b) == 2 && held(b) == 2 && b.peek(0x09002000, 2) == 0x1111);
        for (uint64_t due; (due = cdblock_host_fifo_due(b)) > cdblock_clock_cycles(b);)
            to(b, due);
        CHECK(held(b) == 0 && b.peek(0x09002000, 4) == 0x11112222 && b.peek(0x09002004, 2) == 0x3333);
        CHECK(b.peek(0x05ffff5f, 1) & 2);
    }
}

}

const std::vector<Test> timing_tests = {
    {"card data requests on their own", card_requests},
    {"card data requests on the clock", card_requests_on_the_clock},
    {"card video interrupt once per reset", card_video_interrupt},
    {"FIFO read back by the SH-1", fifo_loopback},
    {"FIFO reset drops a transfer's leftover words", fifo_reset_drops_leftovers},
    {"host transfers through the FIFO", fifo_host_transfers},
    {"FIFO level for the host", fifo_level},
    {"FIFO on DMA channel 1 in dual address mode", fifo_dual_address},
    {"FIFO's DREQ1 units on the clock", fifo_units_on_the_clock},
};
