/**
 *    Name:         readback.cpp
 *    Description:  The SCSP's write-only bits read 0 (#291): ST-077-R2 p. 35 states that reading a write-only
 *                  register or bit returns 0B. Each write-only field is written with its bits set and
 *                  read back as 0, through scspRead as the 68000 reaches it and through the SH-2's bus (25B00000H);
 *                  the readable fields beside them are the control and read back what was written. The expected values
 *                  come from the manual's (R)/(W) marks, not from the emulator. The local worker drafted the cases
 *                  from a spec and compacted them; they were read and fixed here. The console run #291 asks for
 *                  (the same reads on the console, from both CPUs) is not made.
 *    Version:      0.1.0
 *    Created:      02-12-2026
 *    Modified:     02-12-2026
 *    Author:       Sebastian Toyos
 */
#include "scsp_harness.h"

using namespace scsp_test;

namespace readback_cases {

static constexpr uint32_t SCSP_SH2_BASE = 0x25B00000;

// Register offsets
static constexpr int REG_DAC18B_MVOL = 0x400;
static constexpr int REG_RBL_RBP = 0x402;
static constexpr int REG_MOBUF = 0x406;
static constexpr int REG_MSLC = 0x408;
static constexpr int REG_DMEA = 0x412;
static constexpr int REG_DMEA_DRGA = 0x414;
static constexpr int REG_DTLG = 0x416;
static constexpr int REG_TIMER_A = 0x418;
static constexpr int REG_TIMER_B = 0x41A;
static constexpr int REG_TIMER_C = 0x41C;
static constexpr int REG_SCIEB = 0x41E;
static constexpr int REG_SCIRE = 0x422;
static constexpr int REG_SCILV0 = 0x424;
static constexpr int REG_SCILV1 = 0x426;
static constexpr int REG_SCILV2 = 0x428;
static constexpr int REG_MCIEB = 0x42A;
static constexpr int REG_MCIRE = 0x42E;
static constexpr int REG_TIMA_BYTE = REG_TIMER_A + 1;

// Slot 3 offsets (3 * 0x20)
static constexpr int SLOT3_BASE = 0x060;
static constexpr int SLOT3_SA_LOW = 0x062;

// Write values
static constexpr uint16_t VAL_DAC18B_MVOL = 0x010F;
static constexpr uint16_t VAL_MEM4MB = 0x0200;
static constexpr uint16_t VAL_RBL_RBP = 0x01FF;
static constexpr uint16_t VAL_MOBUF = 0x00A5;
static constexpr uint16_t VAL_MSLC = 0xF800;
static constexpr uint16_t VAL_DMEA = 0xFFFE;
static constexpr uint16_t VAL_DTLG = 0x0FFE;
static constexpr uint16_t VAL_DGATE_DDIR = 0x6000;
static constexpr uint16_t VAL_TIMERS = 0x07FF;
static constexpr uint16_t VAL_SCIEB = 0x07FF;
static constexpr uint16_t VAL_SCILV = 0x00FF;
static constexpr uint16_t VAL_MCIEB = 0x0040;
static constexpr uint16_t VAL_MCIRE = 0x07FF;
static constexpr uint16_t VAL_KYONB_EX = 0x1800; // 0x1000 | 0x0800
static constexpr uint16_t VAL_SA_LOW = 0x1234;
static constexpr uint16_t VAL_TIMA_BYTE = 0x00C3;
static constexpr uint16_t VAL_CLEAR = 0x0000;

// Check masks
static constexpr uint16_t MASK_DAC18B_MVOL = 0x010F;
static constexpr uint16_t MASK_MEM4MB = 0x0200;
static constexpr uint16_t MASK_RBL_RBP = 0x01FF;
static constexpr uint16_t MASK_MOBUF = 0x00FF;
static constexpr uint16_t MASK_MSLC = 0xF800;
static constexpr uint16_t MASK_DMEA = 0xFFFE;
static constexpr uint16_t MASK_DTLG = 0x0FFE;
static constexpr uint16_t MASK_DGATE_DDIR = 0x6000;
static constexpr uint16_t MASK_TIMERS = 0x07FF;
static constexpr uint16_t MASK_SCIEB = 0x07FF;
static constexpr uint16_t MASK_SCILV = 0x00FF;
static constexpr uint16_t MASK_MCIEB = 0x07FF;
static constexpr uint16_t MASK_MCIRE = 0x07FF;
static constexpr uint16_t MASK_SCIRE = 0x07FF;
static constexpr uint16_t MASK_KYONEX = 0x1000;
static constexpr uint16_t MASK_KYONB = 0x0800;
static constexpr uint16_t MASK_SA_LOW = 0xFFFF;

// Expected values
static constexpr uint16_t EXP_ZERO = 0x0000;
static constexpr uint16_t EXP_MEM4MB = 0x0200;
static constexpr uint16_t EXP_DGATE_DDIR = 0x6000;
static constexpr uint16_t EXP_SCIEB = 0x07FF;
static constexpr uint16_t EXP_MCIEB = 0x0040;
static constexpr uint16_t EXP_KYONB = 0x0800;
static constexpr uint16_t EXP_SA_LOW = 0x1234;

static uint16_t read68k(SystemBus* b, int off)
{
	return static_cast<uint16_t>(b->scspRead(off, 2));
}

static uint16_t readSh2(SystemBus* b, int off)
{
	return static_cast<uint16_t>(b->readWord(SCSP_SH2_BASE + off));
}

static void write16(SystemBus* b, int off, uint16_t v)
{
	b->scspWrite(off, v, 2);
}

static void checkBoth(const char* name, SystemBus* b, int off, uint16_t mask, uint16_t expected)
{
	const uint16_t v68k = read68k(b, off);
	const uint16_t vsh2 = readSh2(b, off);
	const bool ok68k = (v68k & mask) == expected;
	const bool oksh2 = (vsh2 & mask) == expected;
	char got68k[64], gotsh2[64], exp[64];
	std::snprintf(got68k, sizeof(got68k), "%04X", v68k & mask);
	std::snprintf(gotsh2, sizeof(gotsh2), "%04X", vsh2 & mask);
	std::snprintf(exp, sizeof(exp), "%04X", expected);
	std::string n68k = std::string(name) + "_68k";
	std::string nsh2 = std::string(name) + "_sh2";
	report(n68k.c_str(), ok68k, got68k, exp);
	report(nsh2.c_str(), oksh2, gotsh2, exp);
}

// p88: DAC18B and MVOL are write-only, read back as 0
static void run_write_only_dac18b_mvol_p88()
{
	Rig r;
	SystemBus* b = r.bus.get();
	write16(b, REG_DAC18B_MVOL, VAL_DAC18B_MVOL);
	checkBoth("write_only_dac18b_mvol_p88", b, REG_DAC18B_MVOL, MASK_DAC18B_MVOL, EXP_ZERO);
}

// p29: MEM4MB bit is readable, reads back the written value
static void run_readable_mem4mb_p29()
{
	Rig r;
	SystemBus* b = r.bus.get();
	write16(b, REG_DAC18B_MVOL, VAL_MEM4MB);
	checkBoth("readable_mem4mb_p29", b, REG_DAC18B_MVOL, MASK_MEM4MB, EXP_MEM4MB);
}

// p103: RBL and RBP are write-only, read back as 0
static void run_write_only_rbl_rbp_p103()
{
	Rig r;
	SystemBus* b = r.bus.get();
	write16(b, REG_RBL_RBP, VAL_RBL_RBP);
	checkBoth("write_only_rbl_rbp_p103", b, REG_RBL_RBP, MASK_RBL_RBP, EXP_ZERO);
}

// p92: MOBUF is write-only, read back as 0
static void run_write_only_mobuf_p92()
{
	Rig r;
	SystemBus* b = r.bus.get();
	write16(b, REG_MOBUF, VAL_MOBUF);
	checkBoth("write_only_mobuf_p92", b, REG_MOBUF, MASK_MOBUF, EXP_ZERO);
}

// p89: MSLC is write-only, read back as 0
static void run_write_only_mslc_p89()
{
	Rig r;
	SystemBus* b = r.bus.get();
	write16(b, REG_MSLC, VAL_MSLC);
	checkBoth("write_only_mslc_p89", b, REG_MSLC, MASK_MSLC, EXP_ZERO);
}

// p102: DMEA is write-only, read back as 0
static void run_write_only_dmea_p102()
{
	Rig r;
	SystemBus* b = r.bus.get();
	write16(b, REG_DMEA, VAL_DMEA);
	checkBoth("write_only_dmea_p102", b, REG_DMEA, MASK_DMEA, EXP_ZERO);
}

// p102: DRGA is write-only, read back as 0
static void run_write_only_dmea_drga_p102()
{
	Rig r;
	SystemBus* b = r.bus.get();
	write16(b, REG_DMEA_DRGA, VAL_DMEA);
	checkBoth("write_only_dmea_drga_p102", b, REG_DMEA_DRGA, MASK_DMEA, EXP_ZERO);
}

// p102: DTLG is write-only, read back as 0
static void run_write_only_dtlg_p102()
{
	Rig r;
	SystemBus* b = r.bus.get();
	write16(b, REG_DTLG, VAL_DTLG);
	checkBoth("write_only_dtlg_p102", b, REG_DTLG, MASK_DTLG, EXP_ZERO);
}

// p101: DGATE and DDIR are readable, read back the written value
static void run_readable_dgate_ddir_p101()
{
	Rig r;
	SystemBus* b = r.bus.get();
	write16(b, REG_DTLG, VAL_DGATE_DDIR);
	checkBoth("readable_dgate_ddir_p101", b, REG_DTLG, MASK_DGATE_DDIR, EXP_DGATE_DDIR);
}

// p92-93: Timer A, B, C are write-only, read back as 0
static void run_write_only_timers_p92()
{
	static constexpr int TIMERS[3] = { REG_TIMER_A, REG_TIMER_B, REG_TIMER_C };
	static constexpr const char* NAMES[3] = { "write_only_timer_a_p92", "write_only_timer_b_p92", "write_only_timer_c_p93" };
	for(int i = 0; i < 3; i++)
	{
		Rig r;
		SystemBus* b = r.bus.get();
		write16(b, TIMERS[i], VAL_TIMERS);
		checkBoth(NAMES[i], b, TIMERS[i], MASK_TIMERS, EXP_ZERO);
	}
}

// p96: SCIEB is readable, reads back the written value
static void run_readable_scieb_p96()
{
	Rig r;
	SystemBus* b = r.bus.get();
	write16(b, REG_SCIEB, VAL_SCIEB);
	checkBoth("readable_scieb_p96", b, REG_SCIEB, MASK_SCIEB, EXP_SCIEB);
}

// p96: SCIRE is write-only, read back as 0
static void run_write_only_scire_p96()
{
	Rig r;
	SystemBus* b = r.bus.get();
	write16(b, REG_SCIRE, VAL_SCIEB);
	checkBoth("write_only_scire_p96", b, REG_SCIRE, MASK_SCIRE, EXP_ZERO);
}

// p99: SCILV0, 1, 2 are write-only, read back as 0
static void run_write_only_scilv_p99()
{
	static constexpr int SCILVS[3] = { REG_SCILV0, REG_SCILV1, REG_SCILV2 };
	static constexpr const char* NAMES[3] = { "write_only_scilv0_p99", "write_only_scilv1_p99", "write_only_scilv2_p99" };
	for(int i = 0; i < 3; i++)
	{
		Rig r;
		SystemBus* b = r.bus.get();
		write16(b, SCILVS[i], VAL_SCILV);
		checkBoth(NAMES[i], b, SCILVS[i], MASK_SCILV, EXP_ZERO);
	}
}

// p97: MCIEB is readable, reads back the written value
static void run_readable_mcieb_p97()
{
	Rig r;
	SystemBus* b = r.bus.get();
	write16(b, REG_MCIEB, VAL_MCIEB);
	checkBoth("readable_mcieb_p97", b, REG_MCIEB, MASK_MCIEB, EXP_MCIEB);
}

// p97: MCIRE is write-only, read back as 0
static void run_write_only_mcire_p97()
{
	Rig r;
	SystemBus* b = r.bus.get();
	write16(b, REG_MCIRE, VAL_MCIRE);
	checkBoth("write_only_mcire_p97", b, REG_MCIRE, MASK_MCIRE, EXP_ZERO);
}

// p35: KYONEX is write-only, read back as 0
static void run_write_only_kyonex_p35()
{
	Rig r;
	SystemBus* b = r.bus.get();
	write16(b, SLOT3_BASE, VAL_CLEAR);
	write16(b, SLOT3_BASE, VAL_KYONB_EX);
	checkBoth("write_only_kyonex_p35", b, SLOT3_BASE, MASK_KYONEX, EXP_ZERO);
}

// p35: KYONB is readable, reads back the written value
static void run_readable_kyonb_p35()
{
	Rig r;
	SystemBus* b = r.bus.get();
	write16(b, SLOT3_BASE, VAL_CLEAR);
	write16(b, SLOT3_BASE, VAL_KYONB_EX);
	checkBoth("readable_kyonb_p35", b, SLOT3_BASE, MASK_KYONB, EXP_KYONB);
}

// p35: SA is readable, reads back the written value
static void run_readable_sa_p35()
{
	Rig r;
	SystemBus* b = r.bus.get();
	write16(b, SLOT3_SA_LOW, VAL_SA_LOW);
	checkBoth("readable_sa_p35", b, SLOT3_SA_LOW, MASK_SA_LOW, EXP_SA_LOW);
}

// p94: Byte read of Timer A low byte is write-only, reads 0
static void run_byte_read_tima_p94()
{
	Rig r;
	SystemBus* b = r.bus.get();
	write16(b, REG_TIMER_A, VAL_TIMA_BYTE);
	const uint8_t v68k = static_cast<uint8_t>(b->scspRead(REG_TIMA_BYTE, 1));
	const uint8_t vsh2 = static_cast<uint8_t>(b->readByte(SCSP_SH2_BASE + REG_TIMA_BYTE));
	const bool ok68k = v68k == EXP_ZERO;
	const bool oksh2 = vsh2 == EXP_ZERO;
	char got68k[64], gotsh2[64], exp[64];
	std::snprintf(got68k, sizeof(got68k), "%02X", v68k);
	std::snprintf(gotsh2, sizeof(gotsh2), "%02X", vsh2);
	std::snprintf(exp, sizeof(exp), "%02X", EXP_ZERO);
	report("byte_read_tima_p94_68k", ok68k, got68k, exp);
	report("byte_read_tima_p94_sh2", oksh2, gotsh2, exp);
}

static void run_readback()
{
	run_write_only_dac18b_mvol_p88();
	run_readable_mem4mb_p29();
	run_write_only_rbl_rbp_p103();
	run_write_only_mobuf_p92();
	run_write_only_mslc_p89();
	run_write_only_dmea_p102();
	run_write_only_dmea_drga_p102();
	run_write_only_dtlg_p102();
	run_readable_dgate_ddir_p101();
	run_write_only_timers_p92();
	run_readable_scieb_p96();
	run_write_only_scire_p96();
	run_write_only_scilv_p99();
	run_readable_mcieb_p97();
	run_write_only_mcire_p97();
	run_write_only_kyonex_p35();
	run_readable_kyonb_p35();
	run_readable_sa_p35();
	run_byte_read_tima_p94();
}

} // namespace readback_cases

int main()
{
	readback_cases::run_readback();
	return finish();
}