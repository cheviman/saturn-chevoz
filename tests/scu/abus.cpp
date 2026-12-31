/**
 *    Name:         abus.cpp
 *    Description:  The SCU's A-bus settings and a cartridge that holds WAIT (#228): ASR0's fields for CS0 and CS1 (SCU
 *                  User's Manual, Figure 1.20, p. 13), and the reads of a cartridge that answers late, with the external
 *                  wait effective (the right data) and not (the last half-word it gave, in the half it was late for),
 *                  with the console's own words (cheviman/saturn-fullset#29, cart_reads 0.2). No cartridge the machine
 *                  makes holds WAIT: this test's is a 4 MB RAM cartridge given the SAROO's 8-byte line
 *                  (tpunix/SAROO FPGA/cachebus.v), late on the first half-word of a line it doesn't hold.
 *                  Its control is the source before #228, which has no such cartridge: the right data in both, so the
 *                  "without the external wait" rows fail.
 *    Version:      0.1.0
 *    Created:      31-12-2026
 *    Modified:     31-12-2026
 *    Author:       Sebastian Toyos
 */
#include "system_bus/system_bus.h"
#include "cart/cart.h"
#if __has_include("scu/abus.h")
#include "scu/abus.h"
#define HAS_ABUS_DECODE 1
#endif

#include <cstdint>
#include <cstdio>
#include <memory>
#include <type_traits>
#include <utility>

namespace
{
	// ASR0 and the three values the console's run used (sdk/tests/cart_reads): libyaul's, the same with A0EWT, the
	// SAROO firmware's. CS0 is the upper half, CS1 the lower.
	constexpr uint32_t ASR0 = 0x25FE00B0;
	constexpr uint32_t ASR0_WAIT_OFF = 0x23301FF0;
	constexpr uint32_t ASR0_WAIT_ON = 0x33301FF0;
	constexpr uint32_t ASR0_SAROO = 0x38803880;
	// ASR0_WAIT_ON with A1EWT (bit 12) off: CS1's own bit
	constexpr uint32_t ASR0_CS1_WAIT_OFF = 0x33300FF0;

	// The console's crash: the walk's words over perf_meter's heap (cache-through), and the last size word
	constexpr uint32_t HEAP_WORD = 0x22400C74;
	constexpr uint32_t HEAP_WORD_2 = 0x2240E0AC;
	constexpr uint32_t LAST_SIZE = 0x227FFFFC;
	constexpr uint32_t HEAP_VALUE = 0xB444802A;
	constexpr uint32_t HEAP_VALUE_2 = 0x9BA9BE71;
	constexpr uint32_t LAST_VALUE = 0x00000002;
	// What the console read without the external wait after each of them: its lower half above the word's own
	constexpr uint32_t LAST_AFTER_HEAP = 0x802A0002;
	constexpr uint32_t LAST_AFTER_HEAP_2 = 0xBE710002;
	// A CS1 address with nothing but open bus on a RAM cartridge (cart.cpp), in a line of its own
	constexpr uint32_t CS1_OPEN = 0x24000000;
	constexpr uint16_t OPEN_WORD = 0xFFFF;

	// The SAROO's line (cachebus.v): 8 bytes, the one it read last
	constexpr uint32_t LINE_BYTES = 8;
	constexpr uint32_t NO_LINE = 0xFFFFFFFF;

	struct Line
	{
		uint32_t held = NO_LINE;
		bool late(uint32_t addr)
		{
			const uint32_t line = addr & ~(LINE_BYTES - 1);
			const bool miss = line != held;
			held = line;
			return miss;
		}
	};

	// The source before #228 has no holdsWait: the cartridge then holds nothing, which is the control, and this file
	// still compiles against it.
	template<class Cart, class = void>
	struct CanHold : std::false_type {};
	template<class Cart>
	struct CanHold<Cart, std::void_t<decltype(std::declval<Cart&>().holdsWait)>> : std::true_type {};

	template<class Cart>
	void giveLine(Cart& cart, Line& line)
	{
		if constexpr (CanHold<Cart>::value)
			cart.holdsWait = [&line](uint32_t a) { return line.late(a); };
	}

	int failures = 0;
	int checks = 0;

	void check(const char* what, uint32_t got, uint32_t want)
	{
		checks++;
		if(got == want) return;
		failures++;
		std::printf("FAIL %s: %08X, want %08X\n", what, got, want);
	}

	struct Rig
	{
		saturn::Cartridge cart{ saturn::Cartridge::RAM_4M };
		Line line;
		std::unique_ptr<saturn::SystemBus> bus = std::make_unique<saturn::SystemBus>();

		explicit Rig(bool late)
		{
			if(late) giveLine(cart, line);
			bus->putCartridge(&cart);
			bus->writeLong(HEAP_WORD, HEAP_VALUE);
			bus->writeLong(HEAP_WORD_2, HEAP_VALUE_2);
			bus->writeLong(LAST_SIZE, LAST_VALUE);
		}

		void settings(uint32_t asr0) { bus->writeLong(ASR0, asr0); }

		// The walk's read of the last size word after a far one, then the same word again (the console's guard and
		// block_next): the first after a jump is the late one.
		void walk(const char* name, uint32_t asr0, uint32_t far, uint32_t first)
		{
			settings(asr0);
			bus->readLong(far);
			check(name, bus->readLong(LAST_SIZE), first);
			check(name, bus->readLong(LAST_SIZE), LAST_VALUE);
		}
	};

#ifdef HAS_ABUS_DECODE
	void space(const char* what, uint32_t asr0, bool cs1, bool externalWait, uint32_t burst, uint32_t normal,
		uint32_t length, bool bus8)
	{
		const saturn::ScuAbusSpace s = saturn::scuAbusSpace(asr0, cs1);
		check(what, s.externalWait, externalWait);
		check(what, s.burstWait, burst);
		check(what, s.normalWait, normal);
		check(what, static_cast<uint32_t>(s.burstLength), length);
		check(what, s.bus8, bus8);
	}
#endif
}

int main()
{
#ifdef HAS_ABUS_DECODE
	// The fields by Figure 1.20's bits, read off the three values by hand
	space("23301FF0 CS0", ASR0_WAIT_OFF, false, false, 3, 3, 0, false);
	space("23301FF0 CS1", ASR0_WAIT_OFF, true, true, 15, 15, 0, false);
	space("33301FF0 CS0", ASR0_WAIT_ON, false, true, 3, 3, 0, false);
	space("38803880 CS0", ASR0_SAROO, false, true, 8, 8, 0, false);
	space("38803880 CS1", ASR0_SAROO, true, true, 8, 8, 0, false);
	space("000D0000 CS0", 0x000D0000, false, false, 0, 0, 3, true);
	space("00000004 CS1", 0x00000004, true, false, 0, 0, 1, false);
#endif

	// A read of the register gives what was written, as before
	{
		Rig r(true);
		for(uint32_t v : { ASR0_WAIT_OFF, ASR0_WAIT_ON, ASR0_SAROO })
		{
			r.settings(v);
			check("ASR0 read back", r.bus->readLong(ASR0), v);
		}
	}

	// The console's reads, under its three settings
	{
		Rig r(true);
		r.walk("without the external wait", ASR0_WAIT_OFF, HEAP_WORD, LAST_AFTER_HEAP);
		r.walk("without the external wait, the second word", ASR0_WAIT_OFF, HEAP_WORD_2, LAST_AFTER_HEAP_2);
		r.walk("with the external wait", ASR0_WAIT_ON, HEAP_WORD, LAST_VALUE);
		r.walk("with the external wait, the second word", ASR0_WAIT_ON, HEAP_WORD_2, LAST_VALUE);
		r.walk("with the SAROO's value", ASR0_SAROO, HEAP_WORD, LAST_VALUE);
		r.walk("with the SAROO's value, the second word", ASR0_SAROO, HEAP_WORD_2, LAST_VALUE);
	}

	// A held word takes the last half-word and a held byte its lane (not measured: longwords were)
	{
		Rig r(true);
		r.settings(ASR0_WAIT_OFF);
		r.bus->readLong(HEAP_WORD);
		check("a held word, without the external wait", r.bus->readWord(LAST_SIZE), 0x802A);
		r.bus->readLong(HEAP_WORD);
		check("a held byte, without the external wait", r.bus->readByte(LAST_SIZE + 3), 0x2A);
		r.settings(ASR0_WAIT_ON);
		r.bus->readLong(HEAP_WORD);
		check("a held word, with the external wait", r.bus->readWord(LAST_SIZE), 0x0000);
		r.bus->readLong(HEAP_WORD);
		check("a held byte, with the external wait", r.bus->readByte(LAST_SIZE + 3), 0x02);
	}

	// CS1 takes its own bit, A1EWT, whatever A0EWT says
	{
		Rig r(true);
		r.settings(ASR0_CS1_WAIT_OFF);
		r.bus->readLong(HEAP_WORD);
		check("CS1 without its external wait", r.bus->readWord(CS1_OPEN), 0x802A);
		r.settings(ASR0_WAIT_ON);
		r.bus->readLong(HEAP_WORD);
		check("CS1 with its external wait", r.bus->readWord(CS1_OPEN), OPEN_WORD);
	}

	// A cartridge that never holds WAIT, as every one the machine makes: the right data without the external wait
	{
		Rig r(false);
		r.walk("a cartridge that holds no WAIT", ASR0_WAIT_OFF, HEAP_WORD, LAST_VALUE);
	}

	std::printf("%d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}
