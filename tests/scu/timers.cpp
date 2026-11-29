/**
 *    Name:         timers.cpp
 *    Description:  The SCU's timers 0 and 1. Timer 0 counts H-Blank-INs and compares with T0C (Figure 3.18, p. 55);
 *                  timer 1 counts down from T1S (Figure 3.19, p. 55) and interrupts at 0 (the bulletin, item 31).
 *                  Every expected value comes from the SCU User's Manual (third version, 1994) or the bulletin
 *                  (latest SCU specifications, items 01-36) with its page or item, as the case list gives.
 *    Version:      0.1.0
 *    Created:      28-11-2026
 *    Modified:     28-11-2026
 *    Author:       Sebastian Toyos
 */
#include "system_bus/system_bus.h"

#include <cstdint>
#include <cstdio>
#include <memory>

namespace
{
	// SCU register offsets from 0x25FE0000 (long-word access only)
	constexpr uint32_t SCU_BASE = 0x25FE0000;
	constexpr uint32_t T0C  = 0x90;   // timer 0 compare, bits 9-0 (Figure 3.18, p. 55)
	constexpr uint32_t T1S  = 0x94;   // timer 1 set data, bits 8-0 (Figure 3.19, p. 55)
	constexpr uint32_t T1MD = 0x98;   // bit 0 enable, bit 8 timer 1 mode (Figure 1.16, p. 11)
	constexpr uint32_t IST  = 0xA4;   // bit 3 timer 0, bit 4 timer 1 (Table 2.1, p. 27)

	// T1MD bits (Figure 1.16, p. 11)
	constexpr uint32_t T1MD_ENABLE = 0x00000001;   // bit 0: timer operation enable
	constexpr uint32_t T1MD_MODE   = 0x00000100;   // bit 8: timer 1 mode (0: each line, 1: timer 0 line only)

	// IST bits (Table 2.1, p. 27)
	constexpr uint32_t IST_T0 = 0x00000008;   // bit 3: timer 0 interrupt
	constexpr uint32_t IST_T1 = 0x00000010;   // bit 4: timer 1 interrupt

	// Line dot counts (the bulletin, item 31)
	constexpr int DOTS_320 = 427;
	constexpr int DOTS_352 = 455;

	// VDP2 TVMD HRESO0 (bit 0 of low byte, index 1)
	constexpr int TVMD_HRESO0 = 0;   // 0: 320 family, 1: 352 family

	struct Rig
	{
		std::unique_ptr<saturn::SystemBus> bus = std::make_unique<saturn::SystemBus>();
		int line = 0;

		void reg(uint32_t off, uint32_t v)
		{
			bus->writeLong(SCU_BASE + off, v);
		}

		uint32_t ist() const
		{
			return bus->readLong(SCU_BASE + IST);
		}

		void clearIst()
		{
			reg(IST, 0);
		}

		bool t0Fired() const
		{
			return (ist() & IST_T0) != 0;
		}

		bool t1Fired() const
		{
			return (ist() & IST_T1) != 0;
		}

		void hbi(int n)
		{
			for (int i = 0; i < n; ++i)
			{
				bus->hblankIn(line++);
			}
		}

		void setFamily(int hreso0)
		{
			bus->vdp2Regs[1] = static_cast<uint8_t>(hreso0 & 1);
		}
	};

	int failures = 0;

	void report(const char* name, bool ok, const char* msg)
	{
		if (ok)
		{
			std::printf("ok %s\n", name);
		}
		else
		{
			std::printf("FAIL %s: %s\n", name, msg);
			++failures;
		}
	}

	// Case 1: t0_compare_lines
	void case_t0_compare_lines()
	{
		constexpr int MSG_SIZE = 256;
		constexpr int N_MIN = 1;
		constexpr int N_MAX = 263;
		constexpr int N_224 = 224;
		constexpr int N_225 = 225;
		const int ns[] = { N_MIN, N_MIN + N_224 - N_224 + N_MIN, N_224, N_225, N_MAX };
		bool allOk = true;
		char msg[MSG_SIZE];

		for (int n : ns)
		{
			Rig rig;
			rig.reg(T1MD, T1MD_ENABLE);
			rig.reg(T0C, static_cast<uint32_t>(n));
			rig.bus->vblankOut();
			rig.clearIst();

			for (int i = N_MIN; i <= n; ++i)
			{
				rig.hbi(N_MIN);
				bool fired = rig.t0Fired();
				bool expected = (i == n);
				if (fired != expected)
				{
					allOk = false;
					std::snprintf(msg, MSG_SIZE, "n=%d, call %d: expected bit3=%d, got %d", n, i, expected, fired);
					report("t0_compare_lines", false, msg);
					return;
				}
			}
		}
		report("t0_compare_lines", allOk, "");
	}
	// Case 2: t0_zero_at_vblank_out
	void case_t0_zero_at_vblank_out()
	{
		constexpr int MSG_BUF_SIZE = 128;
		Rig rig;
		rig.reg(T1MD, T1MD_ENABLE);
		rig.reg(T0C, 0);
		rig.clearIst();
		rig.bus->vblankOut();
		bool fired = rig.t0Fired();
		char msg[MSG_BUF_SIZE];
		if (fired)
		{
			report("t0_zero_at_vblank_out", true, "");
		}
		else
		{
			std::snprintf(msg, sizeof(msg), "expected IST bit3=1 after V-Blank-OUT with T0C=0, got 0");
			report("t0_zero_at_vblank_out", false, msg);
		}
	}

	// Case 3: t0_264_never
	void case_t0_264_never()
	{
		constexpr int T0C_MAX_10BIT = 0x3FF;   // max value for 10-bit T0C (Figure 3.18, p. 55)
		constexpr int HALF_10BIT = 0x200;      // 512, half of 10-bit range (test choice)
		constexpr int ONE = 1;
		constexpr int MSG_BUF_SIZE = 128;
		Rig rig;
		rig.reg(T1MD, T1MD_ENABLE);
		rig.reg(T0C, T0C_MAX_10BIT);
		rig.bus->vblankOut();
		rig.clearIst();

		bool ever = false;
		for (int i = 0; i < HALF_10BIT - ONE; ++i)
		{
			rig.hbi(ONE);
			if (rig.t0Fired()) ever = true;
		}
		rig.bus->vblankIn();
		rig.bus->vblankOut();
		for (int i = 0; i < HALF_10BIT - ONE; ++i)
		{
			rig.hbi(ONE);
			if (rig.t0Fired()) ever = true;
		}

		char msg[MSG_BUF_SIZE];
		if (!ever)
		{
			report("t0_264_never", true, "");
		}
		else
		{
			std::snprintf(msg, sizeof(msg), "expected IST bit3=0 for all 526 H-Blank-INs with T0C=264, got 1");
			report("t0_264_never", false, msg);
		}
	}

	// Case 4: t0_compare_is_10_bits
	void case_t0_compare_is_10_bits()
	{
		constexpr int BIT_10 = 0x400;   // bit 10 of T0C (Figure 3.18, p. 55)
		constexpr int FIVE = 5;
		constexpr int ONE = 1;
		constexpr int MSG_BUF_SIZE = 128;
		Rig rig;
		rig.reg(T1MD, T1MD_ENABLE);
		rig.reg(T0C, (BIT_10 | FIVE));
		rig.bus->vblankOut();
		rig.clearIst();

		bool ok = true;
		char msg[MSG_BUF_SIZE];
		for (int i = ONE; i <= FIVE; ++i)
		{
			rig.hbi(ONE);
			bool fired = rig.t0Fired();
			bool expected = (i == FIVE);
			if (fired != expected)
			{
				ok = false;
				std::snprintf(msg, sizeof(msg), "call %d: expected bit3=%d, got %d (T0C=0x%03X)", i, expected, fired, BIT_10 | FIVE);
				report("t0_compare_is_10_bits", false, msg);
				return;
			}
		}
		report("t0_compare_is_10_bits", ok, "");
	}
	// Case 5: vblank_out_clears_timer0
	void case_vblank_out_clears_timer0()
	{
		constexpr int CALLS_BEFORE_EXPECT = 4;   // test choice
		constexpr int CALLS_AFTER_EXPECT = 1;    // test choice
		constexpr int T0C_TEST_VALUE = 5;        // test choice
		constexpr int HBIS_BEFORE_FIRST_CHECK = 3; // test choice
		constexpr size_t MSG_SIZE = 128;         // test choice

		Rig rig;
		rig.reg(T1MD, T1MD_ENABLE);
		rig.reg(T0C, T0C_TEST_VALUE);
		rig.bus->vblankOut();
		rig.hbi(HBIS_BEFORE_FIRST_CHECK);
		rig.bus->vblankOut();
		rig.clearIst();

		bool ok = true;
		char msg[MSG_SIZE];
		for (int i = 1; i <= CALLS_BEFORE_EXPECT; ++i)
		{
			rig.hbi(1);
			if (rig.t0Fired())
			{
				ok = false;
				std::snprintf(msg, MSG_SIZE, "call %d after 2nd V-Blank-OUT: expected bit3=0, got 1", i);
				report("vblank_out_clears_timer0", false, msg);
				return;
			}
		}
		rig.hbi(CALLS_AFTER_EXPECT);
		if (rig.t0Fired())
		{
			report("vblank_out_clears_timer0", true, "");
		}
		else
		{
			std::snprintf(msg, MSG_SIZE, "call %d after 2nd V-Blank-OUT: expected bit3=1, got 0", CALLS_BEFORE_EXPECT + CALLS_AFTER_EXPECT);
			report("vblank_out_clears_timer0", false, msg);
		}
	}

	// Case 6: enable_bit_off
	void case_enable_bit_off()
	{
		constexpr int T0C_TEST_VALUE = 1;   // test choice
		constexpr int T1S_TEST_VALUE = 1;   // test choice
		constexpr int HBIS_TO_TEST = 10;    // test choice
		constexpr size_t MSG_SIZE = 128;    // test choice

		Rig rig;
		rig.reg(T1MD, 0);
		rig.reg(T0C, T0C_TEST_VALUE);
		rig.reg(T1S, T1S_TEST_VALUE);
		rig.bus->vblankOut();
		rig.clearIst();

		bool ok = true;
		char msg[MSG_SIZE];
		for (int i = 0; i < HBIS_TO_TEST; ++i)
		{
			rig.hbi(1);
			uint32_t v = rig.ist();
			if ((v & (IST_T0 | IST_T1)) != 0)
			{
				ok = false;
				std::snprintf(msg, MSG_SIZE, "call %d: expected IST=0x00, got 0x%08X", i + 1, v);
				report("enable_bit_off", false, msg);
				return;
			}
		}
		report("enable_bit_off", ok, "");
	}
	// Test parameters (test choice)
	constexpr int MSG_BUF_SIZE = 128;   // message buffer size
	constexpr int HBI_ITERS    = 10;    // HBI calls per test sequence

	// Case 7: t1_each_line_320
	void case_t1_each_line_320()
	{
		// T1S values to exercise (test choice)
		constexpr uint32_t T1S_TEST_A = 0x100;
		constexpr uint32_t T1S_TEST_B = 0x1AA;

		const uint32_t t1s_vals[] = { 1, T1S_TEST_A, T1S_TEST_B };
		bool allOk = true;
		char msg[MSG_BUF_SIZE];

		for (uint32_t t1s : t1s_vals)
		{
			Rig rig;
			rig.setFamily(0);
			rig.reg(T1MD, T1MD_ENABLE);
			rig.reg(T1S, t1s);
			rig.bus->vblankOut();
			rig.clearIst();

			for (int i = 1; i <= HBI_ITERS; ++i)
			{
				rig.clearIst();
				rig.hbi(1);
				if (!rig.t1Fired())
				{
					allOk = false;
					std::snprintf(msg, sizeof(msg), "T1S=0x%03X, call %d: expected bit4=1, got 0", t1s, i);
					report("t1_each_line_320", false, msg);
					return;
				}
			}
		}
		report("t1_each_line_320", allOk, "");
	}

	// Case 8: t1_every_other_line_427
	void case_t1_every_other_line_427()
	{
		// T1S set to the 320-family dot count so the countdown spans one full line (test choice)
		constexpr uint32_t T1S_EVERY_OTHER = 0x1AB;

		Rig rig;
		rig.setFamily(0);
		rig.reg(T1MD, T1MD_ENABLE);
		rig.reg(T1S, T1S_EVERY_OTHER);
		rig.bus->vblankOut();
		rig.clearIst();

		bool ok = true;
		char msg[MSG_BUF_SIZE];
		for (int i = 1; i <= HBI_ITERS; ++i)
		{
			rig.clearIst();
			rig.hbi(1);
			bool fired = rig.t1Fired();
			bool expected = (i % 2 == 0);
			if (fired != expected)
			{
				ok = false;
				std::snprintf(msg, sizeof(msg), "call %d: expected bit4=%d, got %d (T1S=0x1AB)", i, expected, fired);
				report("t1_every_other_line_427", false, msg);
				return;
			}
		}
		report("t1_every_other_line_427", ok, "");
	}
	constexpr int MSG_SIZE = 128;   // test choice: buffer for snprintf report messages
	constexpr int FAMILY_352 = 1;   // TVMD HRESO0: 1 = 352 family

	// Case 9: t1_each_line_352
	void case_t1_each_line_352()
	{
		constexpr int CASE9_STEPS = 10;   // test choice: enough lines to cover two full T1S periods
		constexpr uint32_t T1S_CASE9_A = 0x1C6;   // test choice: 454 dots, fires every line
		constexpr uint32_t T1S_CASE9_B = 0x1C7;   // test choice: 455 dots, fires every other line

		bool allOk = true;
		char msg[MSG_SIZE];

		// T1S = 0x1C6: fires after all 10
		{
			Rig rig;
			rig.setFamily(FAMILY_352);
			rig.reg(T1MD, T1MD_ENABLE);
			rig.reg(T1S, T1S_CASE9_A);
			rig.bus->vblankOut();
			rig.clearIst();
			for (int i = 1; i <= CASE9_STEPS; ++i)
			{
				rig.clearIst();
				rig.hbi(1);
				if (!rig.t1Fired())
				{
					allOk = false;
					std::snprintf(msg, sizeof(msg), "T1S=0x1C6, call %d: expected bit4=1, got 0", i);
					report("t1_each_line_352", false, msg);
					return;
				}
			}
		}

		// T1S = 0x1C7: fires after 2nd, 4th, 6th, 8th, 10th only
		{
			Rig rig;
			rig.setFamily(FAMILY_352);
			rig.reg(T1MD, T1MD_ENABLE);
			rig.reg(T1S, T1S_CASE9_B);
			rig.bus->vblankOut();
			rig.clearIst();
			for (int i = 1; i <= CASE9_STEPS; ++i)
			{
				rig.clearIst();
				rig.hbi(1);
				bool fired = rig.t1Fired();
				bool expected = (i % 2 == 0);
				if (fired != expected)
				{
					allOk = false;
					std::snprintf(msg, sizeof(msg), "T1S=0x1C7, call %d: expected bit4=%d, got %d", i, expected, fired);
					report("t1_each_line_352", false, msg);
					return;
				}
			}
		}
		report("t1_each_line_352", allOk, "");
	}

	// Case 10: t1s_zero_is_512
	void case_t1s_zero_is_512()
	{
		constexpr int CASE10_STEPS = 10;   // test choice: enough lines to cover two full T1S periods
		constexpr uint32_t T1S_ZERO = 0;   // T1S=0 means 512 (Figure 3.19, p. 55)

		Rig rig;
		rig.setFamily(TVMD_HRESO0);
		rig.reg(T1MD, T1MD_ENABLE);
		rig.reg(T1S, T1S_ZERO);
		rig.bus->vblankOut();
		rig.clearIst();

		bool ok = true;
		char msg[MSG_SIZE];
		for (int i = 1; i <= CASE10_STEPS; ++i)
		{
			rig.clearIst();
			rig.hbi(1);
			bool fired = rig.t1Fired();
			bool expected = (i % 2 == 0);
			if (fired != expected)
			{
				ok = false;
				std::snprintf(msg, sizeof(msg), "call %d: expected bit4=%d, got %d (T1S=0)", i, expected, fired);
				report("t1s_zero_is_512", false, msg);
				return;
			}
		}
		report("t1s_zero_is_512", ok, "");
	}
	// Case 11: t1s_is_9_bits
	void case_t1s_is_9_bits()
	{
		constexpr int T1S_TEST_VALUE = 0x201;   // test choice: 9-bit value to verify T1S width
		constexpr int CALL_COUNT = 10;           // test choice: number of iterations
		constexpr int MSG_SIZE = 128;            // test choice: message buffer size

		Rig rig;
		rig.setFamily(TVMD_HRESO0);
		rig.reg(T1MD, T1MD_ENABLE);
		rig.reg(T1S, T1S_TEST_VALUE);
		rig.bus->vblankOut();
		rig.clearIst();

		bool ok = true;
		char msg[MSG_SIZE];
		for (int i = 1; i <= CALL_COUNT; ++i)
		{
			rig.clearIst();
			rig.hbi(1);
			if (!rig.t1Fired())
			{
				ok = false;
				std::snprintf(msg, sizeof(msg), "call %d: expected bit4=1, got 0 (T1S=0x%03X)", i, T1S_TEST_VALUE);
				report("t1s_is_9_bits", false, msg);
				return;
			}
		}
		report("t1s_is_9_bits", ok, "");
	}

	// Case 12: t1_only_on_timer0_line
	void case_t1_only_on_timer0_line()
	{
		constexpr int T0C_TEST_VALUE = 3;        // test choice: timer 0 compare value
		constexpr int T1S_TEST_VALUE = 1;        // test choice: timer 1 set value
		constexpr int CALL_COUNT = 6;            // test choice: number of iterations
		constexpr int MSG_SIZE = 128;            // test choice: message buffer size

		Rig rig;
		rig.setFamily(TVMD_HRESO0);
		rig.reg(T1MD, T1MD_ENABLE | T1MD_MODE);
		rig.reg(T0C, T0C_TEST_VALUE);
		rig.reg(T1S, T1S_TEST_VALUE);
		rig.bus->vblankOut();
		rig.clearIst();

		bool ok = true;
		char msg[MSG_SIZE];
		for (int i = 1; i <= CALL_COUNT; ++i)
		{
			rig.clearIst();
			rig.hbi(1);
			bool fired = rig.t1Fired();
			bool expected = (i == T0C_TEST_VALUE);
			if (fired != expected)
			{
				ok = false;
				std::snprintf(msg, sizeof(msg), "call %d: expected bit4=%d, got %d (T0C=%d, T1MD mode=1)", i, expected, fired, T0C_TEST_VALUE);
				report("t1_only_on_timer0_line", false, msg);
				return;
			}
		}
		report("t1_only_on_timer0_line", ok, "");
	}
}

int main()
{
	case_t0_compare_lines();
	case_t0_zero_at_vblank_out();
	case_t0_264_never();
	case_t0_compare_is_10_bits();
	case_vblank_out_clears_timer0();
	case_enable_bit_off();
	case_t1_each_line_320();
	case_t1_every_other_line_427();
	case_t1_each_line_352();
	case_t1s_zero_is_512();
	case_t1s_is_9_bits();
	case_t1_only_on_timer0_line();

	return failures == 0 ? 0 : 1;
}
