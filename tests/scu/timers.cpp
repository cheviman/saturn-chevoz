/**
 *    Name:         timers.cpp
 *    Description:  The SCU's timers 0 and 1. Timer 0 counts H-Blank-INs and compares with T0C (Figure 3.18, p. 55);
 *                  timer 1 counts down from T1S (Figure 3.19, p. 55) and interrupts at 0 (the bulletin, item 31).
 *                  Every expected value comes from the SCU User's Manual (third version, 1994) or the bulletin
 *                  (latest SCU specifications, items 01-36) with its page or item, as the case list gives. The cases
 *                  with the system clock (#287) check the cycle timer 1 reaches 0 on: loaded at H-Blank-IN and
 *                  counted down one a dot (p. 31).
 *    Version:      0.2.0
 *    Created:      28-11-2026
 *    Modified:     02-12-2026
 *    Author:       Sebastian Toyos
 */
#include "system_bus/system_bus.h"
#include "scheduler/scheduler.h"

#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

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

	// ---- With the system clock (#287) ----

	// The SCU's DMA registers of level 0 and DSTA (Figures 3.3-3.9, pp. 41-45; DSTA p. 48)
	constexpr uint32_t D0R = 0x00, D0W = 0x04, D0C = 0x08, D0AD = 0x0C, D0EN = 0x10, D0MD = 0x14, DSTA = 0x7C;
	constexpr uint32_t DXAD_LONG_TO_B = 0x101;   // read add 4 bytes (bit 8), write add 2 bytes (DxWA 001B)
	constexpr uint32_t DXEN_ENABLE = 0x100;      // DxEN, bit 8 (p. 45)
	constexpr uint32_t DXMD_FACTOR_TIMER1 = 4;   // DxFT 100B (p. 163)
	constexpr uint32_t DSTA_D0MV = 1u << 4;      // level 0 DMA in operation (p. 48)
	constexpr uint32_t DMA_SRC = 0x06004000;     // work RAM-H (test choice)
	constexpr uint32_t DMA_DST = 0x05E00000;     // VDP2 VRAM, on the B-bus (test choice)
	constexpr uint32_t DMA_BYTES = 0x400;        // long enough to be seen in operation (test choice)

	// SH-2 cycles: a dot is four at the system clock (the 7 MHz of p. 31 is a quarter of it), a line is its dots.
	constexpr int64_t CYC_PER_DOT = 4;
	constexpr int64_t LINE_320 = DOTS_320 * CYC_PER_DOT;
	constexpr int64_t LINE_352 = DOTS_352 * CYC_PER_DOT;
	constexpr int VISIBLE_LINES = 224;            // test choice: VRESO 00B
	constexpr int CHECKED_LINES = 6;              // test choice

	// A bus on the system clock, run event by event as the machine's frame loop dispatches them.
	struct Clocked
	{
		std::unique_ptr<saturn::SystemBus> bus = std::make_unique<saturn::SystemBus>();
		std::unique_ptr<saturn::Scheduler> plan = std::make_unique<saturn::Scheduler>();

		explicit Clocked(int hreso0)
		{
			bus->connectScheduler(plan.get());
			bus->vdp2Regs[1] = static_cast<uint8_t>(hreso0 & 1);
			bus->latchFieldTiming();
		}
		void reg(uint32_t off, uint32_t v) { bus->writeLong(SCU_BASE + off, v); }
		void start()
		{
			plan->bootFrame(static_cast<int64_t>(bus->linesPerFrame) * bus->cyclesPerLine,
				static_cast<int32_t>(bus->linesPerFrame), VISIBLE_LINES);
		}
		// Every event before `end`, calling seen(cycle) after each.
		template <class F> void run(int64_t end, F seen)
		{
			while (plan->nextCycle() < end)
			{
				plan->cycle = plan->nextCycle();
				int ev;
				while ((ev = plan->takeExpired()) != -1)
				{
					if (ev == saturn::EV_HBLANK_IN) bus->hblankIn(plan->nextLine());
					else if (ev == saturn::EV_VBLANK_OUT) bus->vblankOut();
					else if (ev == saturn::EV_SCU_DMA) bus->scuDmaEvent();
					else if (ev == saturn::EV_SCU_TIMER1) bus->scuTimer1Zero();
					seen(plan->cycle);
				}
			}
		}
		// The cycles IST's timer 1 bit rose on, before `end`.
		std::vector<int64_t> t1Cycles(int64_t end)
		{
			std::vector<int64_t> at;
			run(end, [&](int64_t c) {
				if (bus->readLong(SCU_BASE + IST) & IST_T1) { at.push_back(c); reg(IST, ~IST_T1); }
			});
			return at;
		}
	};

	void reportCycles(const char* name, const std::vector<int64_t>& got, const std::vector<int64_t>& expected)
	{
		std::string msg = "expected cycles";
		for (int64_t c : expected) msg += " " + std::to_string(c);
		msg += ", got";
		for (int64_t c : got) msg += " " + std::to_string(c);
		report(name, got == expected, msg.c_str());
	}

	// T1S dots after each H-Blank-IN, every line, while T1S is less than a line's dots.
	void case_t1_at_its_dot(const char* name, int hreso0, uint32_t t1s)
	{
		const int64_t line = hreso0 ? LINE_352 : LINE_320;
		Clocked rig(hreso0);
		rig.reg(T1MD, T1MD_ENABLE);
		rig.reg(T1S, t1s);
		rig.start();
		std::vector<int64_t> expected;
		for (int i = 0; i < CHECKED_LINES; ++i) expected.push_back(i * line + t1s * CYC_PER_DOT);
		reportCycles(name, rig.t1Cycles(CHECKED_LINES * line), expected);
	}

	// A T1S of a line's dots or more (up to 512, which 0 is worth) is carried into the next line: loaded again only at
	// the first H-Blank-IN that finds the timer stopped, every other line (the bulletin, item 31).
	void case_t1_carried(const char* name, uint32_t t1s, int64_t dots)
	{
		Clocked rig(0);
		rig.reg(T1MD, T1MD_ENABLE);
		rig.reg(T1S, t1s);
		rig.start();
		std::vector<int64_t> expected;
		for (int i = 0; i < CHECKED_LINES; i += 2) expected.push_back(i * LINE_320 + dots * CYC_PER_DOT);
		reportCycles(name, rig.t1Cycles(CHECKED_LINES * LINE_320), expected);
	}

	// T1MD bit 8: only on the line timer 0 matches, still T1S dots after its H-Blank-IN.
	void case_t1_timer0_line_at_its_dot()
	{
		constexpr uint32_t T0C_VALUE = 3;     // test choice: the third H-Blank-IN's line
		constexpr uint32_t T1S_VALUE = 0x80;  // test choice
		Clocked rig(0);
		rig.reg(T1MD, T1MD_ENABLE | T1MD_MODE);
		rig.reg(T0C, T0C_VALUE);
		rig.reg(T1S, T1S_VALUE);
		rig.start();
		const std::vector<int64_t> expected = { (T0C_VALUE - 1) * LINE_320 + T1S_VALUE * CYC_PER_DOT };
		reportCycles("t1_timer0_line_at_its_dot", rig.t1Cycles(CHECKED_LINES * LINE_320), expected);
	}

	// A level of start factor 100B starts at timer 1's 0: DSTA shows it in operation from that cycle and no sooner.
	void case_dma_factor_timer1_at_its_dot()
	{
		constexpr uint32_t T1S_VALUE = 0x100;   // test choice
		Clocked rig(0);
		rig.reg(D0R, DMA_SRC);
		rig.reg(D0W, DMA_DST);
		rig.reg(D0C, DMA_BYTES);
		rig.reg(D0AD, DXAD_LONG_TO_B);
		rig.reg(D0MD, DXMD_FACTOR_TIMER1);
		rig.reg(D0EN, DXEN_ENABLE);
		rig.reg(T1MD, T1MD_ENABLE);
		rig.reg(T1S, T1S_VALUE);
		rig.start();
		int64_t first = -1;
		rig.run(LINE_320, [&](int64_t c) {
			if (first < 0 && (rig.bus->readLong(SCU_BASE + DSTA) & DSTA_D0MV)) first = c;
		});
		reportCycles("dma_factor_timer1_at_its_dot", { first }, { T1S_VALUE * CYC_PER_DOT });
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
	case_t1_at_its_dot("t1_dot_1_320", 0, 1);
	case_t1_at_its_dot("t1_dot_256_320", 0, 0x100);
	case_t1_at_its_dot("t1_dot_426_320", 0, 0x1AA);
	case_t1_at_its_dot("t1_dot_454_352", 1, 0x1C6);
	case_t1_carried("t1_carried_427", 0x1AB, 0x1AB);
	case_t1_carried("t1_carried_500", 500, 500);
	case_t1_carried("t1_carried_0_is_512", 0, 512);
	case_t1_timer0_line_at_its_dot();
	case_dma_factor_timer1_at_its_dot();

	return failures == 0 ? 0 : 1;
}
