/**
 *    Name:         action_replay.cpp
 *    Description:  The Action Replay cartridge (#295): its ID and DRAM, the AT29C010A flash's erased array, its
 *                  product identification, the per-lane command sequences, the mirror, the unprotected and the
 *                  protected program (DATA polling, the toggle bit), SDP's disable, the boot block lockout, the
 *                  Comms Link, the power on, the debugger's peek, and the same through SystemBus. The flash's expectations are the datasheet's (Atmel AT29C010A,
 *                  0394F-FLASH-02/03), the cartridge's the notes of Charles MacDonald.
 *    Version:      0.1.0
 *    Created:      21-12-2026
 *    Modified:     21-12-2026
 *    Author:       Sebastian Toyos
 */

#include "cart/cart.h"
#include "system_bus/system_bus.h"

#include <cstdint>
#include <cstdio>

namespace
{
	int g_checks = 0;
	int g_failed = 0;

	void check(bool ok, const char* name)
	{
		++g_checks;
		if(ok) printf("PASS %s\n", name);
		else
		{
			printf("FAIL %s\n", name);
			++g_failed;
		}
	}

	// The machine's clock: the SH-2's cycles, 26,874,100 a second in NTSC 320 mode (SMPC manual ST-169-R1, table
	// 1.1, p. 3). The cartridge reads it through its clock; the test moves it by hand.
	int64_t g_now = 0;
	constexpr uint32_t HZ = 26874100;

	int64_t cycles(uint32_t us) { return static_cast<int64_t>(us) * HZ / 1000000; }

	// The datasheet's times (Program Cycle Characteristics, p. 9; the lockout's "PAUSE 20 mS", p. 12).
	constexpr uint32_t T_BYTE_LOAD_US = 150;
	constexpr uint32_t T_WRITE_CYCLE_US = 10000;
	constexpr uint32_t T_LOCKOUT_US = 20000;

	// Charles MacDonald's SH-2 memory map: the flash at 0x22000000, the Comms Link's OUTPUT, STATUS and INPUT, the
	// DRAM at 0x22400000.
	constexpr uint32_t FLASH_BASE = 0x22000000;
	constexpr uint32_t OUTPUT_ADDR = 0x22080001;
	constexpr uint32_t STATUS_ADDR = 0x22100001;
	constexpr uint32_t INPUT_ADDR = 0x22180001;
	constexpr uint32_t DRAM_BASE = 0x22400000;
	constexpr uint32_t ID_ADDR = 0x24FFFFFF;

	// The test's clock in the cartridge, as SystemBus::putCartridge wires the machine's. Each case builds its own
	// cartridge in place: dram points into buf.
	void wire(saturn::Cartridge& cart)
	{
		cart.clock = [] { return saturn::At29c010aTime{ g_now, HZ }; };
	}

	// The bus gives the flash its word address: chip address << 1, chip 0 the high byte (even address), chip 1 the
	// low one.
	void word_write(saturn::Cartridge& cart, uint32_t chipAddress, uint16_t value)
	{
		cart.writeMmio(FLASH_BASE + (chipAddress << 1), value, 2);
	}

	uint16_t word_read(saturn::Cartridge& cart, uint32_t chipAddress)
	{
		return static_cast<uint16_t>(cart.readMmio(FLASH_BASE + (chipAddress << 1), 2));
	}

	// The three-byte command codes' first two words (Software Data Protection and Product Identification, p. 10 and
	// 12): 0xAA at 5555H, 0x55 at 2AAA, the third byte at 5555H.
	void code(saturn::Cartridge& cart, uint8_t third)
	{
		word_write(cart, 0x5555, 0xAAAA);
		word_write(cart, 0x2AAA, 0x5555);
		word_write(cart, 0x5555, static_cast<uint16_t>(third * 0x0101));
	}

	// The six-byte codes (p. 10 and 12): AA to 5555, 55 to 2AAA, 80 to 5555, then AA, 55 and the sixth byte.
	void code_six(saturn::Cartridge& cart, uint8_t sixth)
	{
		code(cart, 0x80);
		code(cart, sixth);
	}

	// Past the byte load period (150 us, p. 2) and the write cycle (10 ms, p. 9).
	void wait_program(saturn::Cartridge& cart)
	{
		g_now += cycles(T_BYTE_LOAD_US) + 1;
		g_now += cycles(T_WRITE_CYCLE_US) + 1;
	}

	// ==================================================================

	void test_id()
	{
		saturn::Cartridge cart(saturn::Cartridge::ACTION_REPLAY);
		wire(cart);
		check(cart.readMmio(ID_ADDR, 1) == 0x5C, "id register");
		check(cart.id == 0x5C, "id field");
	}

	void test_dram()
	{
		saturn::Cartridge cart(saturn::Cartridge::ACTION_REPLAY);
		wire(cart);
		cart.writeMmio(DRAM_BASE, 0x12345678, 4);
		check(cart.readMmio(DRAM_BASE, 4) == 0x12345678, "dram write and read");

		// The last long of the 4 MB the map gives the DRAM (AR_DRAM_START + 0x400000).
		const uint32_t last = DRAM_BASE + 0x400000 - 4;
		cart.writeMmio(last, 0x12345678, 4);
		check(cart.readMmio(last, 4) == 0x12345678, "dram last long");
		check(cart.buf.size() == 0x400000, "dram buffer size");
	}

	void test_erased()
	{
		saturn::Cartridge cart(saturn::Cartridge::ACTION_REPLAY);
		wire(cart);
		check(word_read(cart, 0) == 0xFFFF, "erased first word");
		check(word_read(cart, 0x1FFFF) == 0xFFFF, "erased last word");
	}

	void test_vendor_and_device()
	{
		saturn::Cartridge cart(saturn::Cartridge::ACTION_REPLAY);
		wire(cart);
		code(cart, 0x90);   // Product Identification Entry (p. 12)

		// A1-A15 low, A0 low the manufacturer code, A0 high the device code (Operating Modes note 4, p. 5).
		check(word_read(cart, 0) == 0x1F1F, "manufacturer code");
		check(word_read(cart, 1) == 0xD5D5, "device code");
		// The boot block lockout detection (p. 4): 00002 the lower block, 1FFF2 the upper; FE programmable.
		check(word_read(cart, 2) == 0xFEFE, "lockout detect, lower block");
		check(word_read(cart, 0x1FFF2) == 0xFEFE, "lockout detect, upper block");

		code(cart, 0xF0);   // Product Identification Exit (p. 12)
		check(word_read(cart, 0) == 0xFFFF, "array readable after the exit");
	}

	void test_vendor_twice()
	{
		saturn::Cartridge cart(saturn::Cartridge::ACTION_REPLAY);
		wire(cart);
		code(cart, 0x90);
		check(word_read(cart, 0) == 0x1F1F, "identification read one");
		check(word_read(cart, 0) == 0x1F1F, "identification read two");
		code(cart, 0xF0);
	}

	void test_per_lane()
	{
		saturn::Cartridge cart(saturn::Cartridge::ACTION_REPLAY);
		wire(cart);
		// The codes go to one lane only: byte writes at the even addresses, chip 0.
		cart.writeMmio(FLASH_BASE + (0x5555 << 1), 0xAA, 1);
		cart.writeMmio(FLASH_BASE + (0x2AAA << 1), 0x55, 1);
		cart.writeMmio(FLASH_BASE + (0x5555 << 1), 0x90, 1);

		// Chip 0 in identification mode, chip 1 still reading its erased array.
		check(word_read(cart, 0) == 0x1FFF, "one lane in identification");
	}

	void test_mirror()
	{
		saturn::Cartridge cart(saturn::Cartridge::ACTION_REPLAY);
		wire(cart);
		code(cart, 0x90);
		// The flash repeats every 256 Kbyte (MacDonald): 0x22040000 is 0x22000000 + 0x40000.
		check(cart.readMmio(FLASH_BASE + 0x40000, 2) == 0x1F1F, "flash mirror");
		code(cart, 0xF0);
	}

	void test_unprotected_program()
	{
		saturn::Cartridge cart(saturn::Cartridge::ACTION_REPLAY);
		wire(cart);
		// One sector is 128 bytes (p. 1): chip addresses 0x100-0x17F, so 0x100 and 0x101 are the same one.
		word_write(cart, 0x100, 0x1234);
		word_write(cart, 0x101, 0x5678);

		g_now += cycles(T_BYTE_LOAD_US) + 1;   // past the byte load period: the program cycle runs

		// DATA polling (p. 3): a read in the program cycle gives the complement of the last byte loaded on I/O7.
		// Chip 0 loaded 0x56, chip 1 0x78.
		const uint16_t r1 = word_read(cart, 0x100);
		check((r1 & 0x8000) == ((static_cast<uint16_t>(~0x56 & 0x80) << 8) & 0x8000), "data polling, chip 0");
		check((r1 & 0x0080) == (static_cast<uint16_t>(~0x78 & 0x80)), "data polling, chip 1");

		// The toggle bit (p. 4): successive reads toggle I/O6.
		const uint16_t r2 = word_read(cart, 0x100);
		check(((r1 ^ r2) & 0x4040) == 0x4040, "toggle bit");

		g_now += cycles(T_WRITE_CYCLE_US) + 1;   // past the write cycle

		check(word_read(cart, 0x100) == 0x1234, "programmed word 0");
		check(word_read(cart, 0x101) == 0x5678, "programmed word 1");
		// A byte of the sector that was not loaded stays erased.
		check(word_read(cart, 0x102) == 0xFFFF, "unloaded byte left erased");
	}

	void test_protected_program()
	{
		saturn::Cartridge cart(saturn::Cartridge::ACTION_REPLAY);
		wire(cart);
		code(cart, 0xA0);   // SDP enable / a protected program (p. 10)
		word_write(cart, 0x200, 0xCAFE);
		wait_program(cart);
		check(word_read(cart, 0x200) == 0xCAFE, "protected program");

		// SDP is set now: a write without the code writes nothing (p. 3).
		word_write(cart, 0x200, 0x0000);
		// While its timer runs the chip is in the program cycle: I/O6 toggles between two reads (p. 4).
		const uint16_t a = word_read(cart, 0x200);
		const uint16_t b = word_read(cart, 0x200);
		check(((a ^ b) & 0x4040) == 0x4040, "write without the code, toggle bit");

		g_now += cycles(T_WRITE_CYCLE_US) + 1;
		check(word_read(cart, 0x200) == 0xCAFE, "write without the code, nothing written");
	}

	void test_sdp_disable()
	{
		saturn::Cartridge cart(saturn::Cartridge::ACTION_REPLAY);
		wire(cart);
		code(cart, 0xA0);
		word_write(cart, 0x200, 0xCAFE);
		wait_program(cart);

		// The six-byte disable (p. 10): AAAA at 5555, 5555 at 2AAA, 80 at 5555, and the same three again with 20.
		word_write(cart, 0x5555, 0xAAAA);
		word_write(cart, 0x2AAA, 0x5555);
		word_write(cart, 0x5555, 0x8080);
		word_write(cart, 0x5555, 0xAAAA);
		word_write(cart, 0x2AAA, 0x5555);
		word_write(cart, 0x5555, 0x2020);

		// SDP off: a plain write programs again.
		word_write(cart, 0x280, 0x1111);
		wait_program(cart);
		check(word_read(cart, 0x280) == 0x1111, "program after the disable");

		word_write(cart, 0x300, 0x2222);
		wait_program(cart);
		check(word_read(cart, 0x300) == 0x2222, "second program after the disable");
	}

	void test_lockout()
	{
		saturn::Cartridge cart(saturn::Cartridge::ACTION_REPLAY);
		wire(cart);
		// The six-byte enable (p. 12) and the seventh write, which picks the block: 00 to 00000H the lower.
		code_six(cart, 0x40);
		word_write(cart, 0x00000, 0x0000);
		g_now += cycles(T_LOCKOUT_US) + 1;

		code(cart, 0x90);
		check(word_read(cart, 2) == 0xFFFF, "lower block locked out");
		check(word_read(cart, 0x1FFF2) == 0xFEFE, "upper block still programmable");
		code(cart, 0xF0);

		// The lower boot block is the first 8K bytes (p. 4): chip addresses 0x0000-0x1FFF.
		word_write(cart, 0x10, 0xABCD);
		wait_program(cart);
		check(word_read(cart, 0x10) == 0xFFFF, "lower boot block refuses the program");

		// Outside it the program goes through.
		word_write(cart, 0x4000, 0xABCD);
		wait_program(cart);
		check(word_read(cart, 0x4000) == 0xABCD, "program outside the boot block");
	}

	void test_comms_link()
	{
		saturn::Cartridge cart(saturn::Cartridge::ACTION_REPLAY);
		wire(cart);
		// STATUS's bit 0 clear, the other seven 1 (MacDonald).
		check(cart.readMmio(STATUS_ADDR, 1) == 0xFE, "status, no byte from the PC");
		check(cart.readMmio(INPUT_ADDR, 1) == 0x00, "input, nothing written");

		cart.writeMmio(OUTPUT_ADDR, 0x42, 1);
		check(cart.linkOutput == 0x42, "output latched");

		// The card's flag: the PC wrote a byte the Saturn has not answered.
		cart.linkByteReady = true;
		check(cart.readMmio(STATUS_ADDR, 1) == 0xFF, "status, byte ready");

		// The write of OUTPUT clears it.
		cart.writeMmio(OUTPUT_ADDR, 0x43, 1);
		check(cart.readMmio(STATUS_ADDR, 1) == 0xFE, "status, byte answered");
	}

	// The debugger's peek (#166) puts back what a read changes: the toggle bit, and a program cycle the read's time
	// ended, whose bytes it shows all the same.
	void test_peek()
	{
		saturn::Cartridge cart(saturn::Cartridge::ACTION_REPLAY);
		wire(cart);
		word_write(cart, 0x600, 0x1357);
		g_now += cycles(T_BYTE_LOAD_US) + 1;   // in the program cycle
		const uint8_t p1 = cart.peekByte(FLASH_BASE + (0x600 << 1));
		const uint8_t p2 = cart.peekByte(FLASH_BASE + (0x600 << 1));
		check(p1 == p2, "peek leaves the toggle bit");
		const uint16_t r1 = word_read(cart, 0x600);
		const uint16_t r2 = word_read(cart, 0x600);
		check(((r1 ^ r2) & 0x4040) == 0x4040, "reads still toggle after the peeks");

		g_now += cycles(T_WRITE_CYCLE_US) + 1;   // the cycle is over, but no access has seen it yet
		check(cart.peekByte(FLASH_BASE + (0x600 << 1)) == 0x13, "peek after the cycle shows the byte programmed");
		check(cart.flash[0].mode == saturn::At29c010a::PROGRAM && cart.flash[0].array[0x600] == 0xFF,
			"peek leaves the chip's state and its sector as they were");
		check(word_read(cart, 0x600) == 0x1357, "the read after the peek ends the cycle");
	}

	// Through the bus (#295): SystemBus decodes CS0 and CS1 to the cartridge, the DRAM by its pages, and wires the
	// flash's clock; libjanus's flash_vendor_get and flash_device_get as they reach it, word by word.
	void test_bus()
	{
		saturn::SystemBus* bus = new saturn::SystemBus();
		saturn::Cartridge cart(saturn::Cartridge::ACTION_REPLAY);
		bus->putCartridge(&cart);
		check(static_cast<bool>(cart.clock), "bus wires the clock");

		bus->writeWord(FLASH_BASE + (0x5555 << 1), 0xAAAA);
		bus->writeWord(FLASH_BASE + (0x2AAA << 1), 0x5555);
		bus->writeWord(FLASH_BASE + (0x5555 << 1), 0x9090);
		check(bus->readWord(FLASH_BASE) == 0x1F1F, "bus: flash_vendor_get's word");
		check(bus->readWord(FLASH_BASE + 2) == 0xD5D5, "bus: flash_device_get's word");
		uint8_t peeked = 0;
		const char* why = nullptr;
		// The debugger peeks by the bus's 27-bit address (0x22000003 is 0x02000003 there).
		check(bus->peekByte((FLASH_BASE + 3) & 0x07FFFFFF, peeked, why) && peeked == 0xD5, "bus: the debugger's peek");
		bus->writeWord(FLASH_BASE + (0x5555 << 1), 0xAAAA);
		bus->writeWord(FLASH_BASE + (0x2AAA << 1), 0x5555);
		bus->writeWord(FLASH_BASE + (0x5555 << 1), 0xF0F0);
		check(bus->readWord(FLASH_BASE) == 0xFFFF, "bus: the array after the exit");

		check(bus->readByte(ID_ADDR) == 0x5C, "bus: id register");
		check(bus->readByte(STATUS_ADDR) == 0xFE, "bus: comms link status");
		bus->writeLong(DRAM_BASE + 0x10, 0xDEADBEEF);
		check(bus->readLong(DRAM_BASE + 0x10) == 0xDEADBEEF && cart.buf[0x10] == 0xDE, "bus: dram by its pages");

		bus->putCartridge(nullptr);
		delete bus;
	}

	void test_power_on()
	{
		saturn::Cartridge cart(saturn::Cartridge::ACTION_REPLAY);
		wire(cart);
		word_write(cart, 0x500, 0xBEEF);
		wait_program(cart);

		code(cart, 0x90);
		cart.powerOn();

		// Identification mode doesn't survive the power off (p. 12, note 3).
		check(word_read(cart, 0) == 0xFFFF, "identification mode does not survive power on");
		// The array does (p. 3).
		check(word_read(cart, 0x500) == 0xBEEF, "array survives power on");
	}
}

int main()
{
	test_id();
	test_dram();
	test_erased();
	test_vendor_and_device();
	test_vendor_twice();
	test_per_lane();
	test_mirror();
	test_unprotected_program();
	test_protected_program();
	test_sdp_disable();
	test_lockout();
	test_comms_link();
	test_power_on();
	test_peek();
	test_bus();

	printf("%d checks, %d failed\n", g_checks, g_failed);
	return g_failed ? 1 : 0;
}
