/**
 *    Name:         readback.cpp
 *    Description:  The SCSP's write-only bits read 0 (#114): ST-077-R2 p. 35 says a write-only register or bit
 *                  returns 0B when read. Each write-only field is written with its bits set and read back as 0,
 *                  through scspRead as the 68000 reaches it and through the SH-2's bus (25B00000H); the readable
 *                  fields beside them are the control and read back what was written. The expected values come from
 *                  the manual's (R)/(W) marks, not from the emulator. The local worker drafted the cases from a spec
 *                  and compacted them; they were read and fixed here.
 *                  0.2.0: the console's answer (scsp_readback 0.2.0, 06-12-2026, both CPUs): run_console_table checks
 *                  every word of $400-$42E against the photo; MEM4MB and MCIEB, readable by the manual's text, read 0
 *                  on the console and their cases now say so.
 *                  0.3.0: $408's CA as sound_ca 0.1.0 read it on the console (08-12-2026, cheviman/saturn-fullset#403, #203): a slot keyed
 *                  off reads CA 0 once its release has ended, and 0 again right after its next key on.
 *                  0.4.0: the DSP's TEMP, MEMS and MIXS from the CPUs (#337, ST-077-R2 p. 33 and 107), and CA right after
 *                  MSLC changes (#332, sound_ca 0.2.0 on the console).
 *    Version:      0.4.0
 *    Created:      02-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */
#include "scsp_harness.h"
#include "m68k/m68k.h"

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
static constexpr uint16_t EXP_DGATE_DDIR = 0x6000;
static constexpr uint16_t EXP_SCIEB = 0x07FF;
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

// p29: MEM4MB has no mark in Table 4.4; the console reads it 0 (scsp_readback 0.2.0, $400 written with it read 0000)
static void run_write_only_mem4mb_console()
{
	Rig r;
	SystemBus* b = r.bus.get();
	write16(b, REG_DAC18B_MVOL, VAL_MEM4MB);
	checkBoth("write_only_mem4mb_console", b, REG_DAC18B_MVOL, MASK_MEM4MB, EXP_ZERO);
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

// p97: MCIEB is (R) in its text and W in Figure 4.63; the console reads it 0 (scsp_readback 0.2.0: FFFF read 0000)
static void run_write_only_mcieb_console()
{
	Rig r;
	SystemBus* b = r.bus.get();
	write16(b, REG_MCIEB, VAL_MCIEB);
	checkBoth("write_only_mcieb_console", b, REG_MCIEB, MASK_MCIEB, EXP_ZERO);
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

// THE CONSOLE'S TABLE (#114): sdk/tests/scsp_readback 0.2.0 on a US console (06-12-2026, SAROO folder
// 291b-scsprb 44f99b1) wrote each word of $400-$42E with FFFF and then 0000 and read it back after each, from the
// master SH-2 (the 68000 stopped) and from the 68000; both CPUs read every word alike. $416 was written EFFF, so the
// DMA never starts. $410 is the SH-2's alone: the 68000's write of FFFF there stopped the console (#114's comment).
// A word whose value is the chip's live state ($408's CA and envelope, SCIPD and MCIPD's pending bits) is checked only
// in the bits the console read 0 in both patterns.
static constexpr int CONSOLE_FIRST = 0x400;
static constexpr int CONSOLE_WORDS = 24;
static constexpr uint16_t CONSOLE_ONES = 0xFFFF;
static constexpr uint16_t CONSOLE_DEXE = 0x1000;
static constexpr uint16_t CONSOLE_ALL = 0xFFFF;

struct ConsoleRow {
	uint16_t careOnes;	// the bits compared after FFFF
	uint16_t readOnes;	// what the console read there
	uint16_t careZeros;	// the bits compared after 0000
	uint16_t readZeros;
};

static constexpr ConsoleRow CONSOLE_ROWS[CONSOLE_WORDS] = {
	{ CONSOLE_ALL, 0x0000, CONSOLE_ALL, 0x0000 },	// $400 (VER read 0 too)
	{ CONSOLE_ALL, 0x0000, CONSOLE_ALL, 0x0000 },	// $402
	{ CONSOLE_ALL, 0x0900, CONSOLE_ALL, 0x0900 },	// $404: MOEMP and MIEMP, the FIFOs empty
	{ CONSOLE_ALL, 0x0000, CONSOLE_ALL, 0x0000 },	// $406
	{ 0xF800,      0x0000, 0xF800,      0x0000 },	// $408: read 007F both times, CA and the envelope live
	{ CONSOLE_ALL, 0x0000, CONSOLE_ALL, 0x0000 },	// $40A
	{ CONSOLE_ALL, 0x0000, CONSOLE_ALL, 0x0000 },	// $40C
	{ CONSOLE_ALL, 0x0000, CONSOLE_ALL, 0x0000 },	// $40E
	{ CONSOLE_ALL, 0x0000, CONSOLE_ALL, 0x0000 },	// $410 (the SH-2's read)
	{ CONSOLE_ALL, 0x0000, CONSOLE_ALL, 0x0000 },	// $412
	{ CONSOLE_ALL, 0x0000, CONSOLE_ALL, 0x0000 },	// $414
	{ CONSOLE_ALL, 0x6000, CONSOLE_ALL, 0x0000 },	// $416: DGATE and DDIR
	{ CONSOLE_ALL, 0x0000, CONSOLE_ALL, 0x0000 },	// $418
	{ CONSOLE_ALL, 0x0000, CONSOLE_ALL, 0x0000 },	// $41A
	{ CONSOLE_ALL, 0x0000, CONSOLE_ALL, 0x0000 },	// $41C
	{ CONSOLE_ALL, 0x07FF, CONSOLE_ALL, 0x0000 },	// $41E: SCIEB
	{ 0xF800,      0x0000, 0xF800,      0x0000 },	// $420: SCIPD, read 07E0 both times
	{ CONSOLE_ALL, 0x0000, CONSOLE_ALL, 0x0000 },	// $422
	{ CONSOLE_ALL, 0x0000, CONSOLE_ALL, 0x0000 },	// $424
	{ CONSOLE_ALL, 0x0000, CONSOLE_ALL, 0x0000 },	// $426
	{ CONSOLE_ALL, 0x0000, CONSOLE_ALL, 0x0000 },	// $428
	{ CONSOLE_ALL, 0x0000, CONSOLE_ALL, 0x0000 },	// $42A: MCIEB
	{ 0xF800,      0x0000, 0xF800,      0x0000 },	// $42C: MCIPD, read 07E0 both times
	{ CONSOLE_ALL, 0x0000, CONSOLE_ALL, 0x0000 },	// $42E
};

static void run_console_table()
{
	for (int i = 0; i < CONSOLE_WORDS; i++) {
		Rig r;
		SystemBus* b = r.bus.get();
		const int off = CONSOLE_FIRST + 2 * i;
		const ConsoleRow& row = CONSOLE_ROWS[i];
		const uint16_t ones = (off == REG_DTLG) ? static_cast<uint16_t>(CONSOLE_ONES & ~CONSOLE_DEXE) : CONSOLE_ONES;
		char name[64];

		write16(b, off, ones);
		std::snprintf(name, sizeof(name), "console_%03X_ones", off);
		checkBoth(name, b, off, row.careOnes, row.readOnes);
		write16(b, off, VAL_CLEAR);
		std::snprintf(name, sizeof(name), "console_%03X_zeros", off);
		checkBoth(name, b, off, row.careZeros, row.readZeros);
	}
}

// $408'S CA AROUND A KEY OFF AND A KEY ON (#203, cheviman/saturn-fullset#403): sdk/tests/sound_ca 0.1.0 on a US console (08-12-2026, SAROO
// folder "E-403 soundca 904837a", built from 904837ad). Its 68000 played slot 1 (16-bit, a normal loop of 4 units of
// CA) until CA was 2, keyed it off with RR 1FH, waited 8 ticks of timer A (1,792 to 2,048 samples) with MSLC on slot 1
// all along, and read CA 0: the release over, the slot no longer gives where its phase stood. Keyed on again, its
// first read gave CA 0 too (the case "replayed"), and CA went to 1 4,096 samples on (p. 89's unit). Read here at the
// wait's short end, the release of RR 1FH long over by then. The read while the slot plays at CA 2 is the case's own
// start, the play_to() the probe ran: a playing slot gives its phase.
static constexpr int CA_SLOT = 1;
static constexpr int CA_UNIT = 4096;				// samples a unit of CA (p. 89)
static constexpr int CA_UNITS = 4;					// the probe's sample, SCA_SAMPLE_SAMPLES
static constexpr int CA_PLAYED = 2;					// the probe's SCA_CA_PLAYED
static constexpr int CA_RELEASE_SAMPLES = 7 * 256;	// SCA_RELEASE_TICKS' shortest wait: 7 whole ticks of 256 samples
static constexpr int CA_SAMPLE_VALUE = 0x1000;
static constexpr int MSLC_SHIFT = 11;				// MSLC[4:0], bits 15-11 (p. 28)
static constexpr uint16_t MASK_CA = 0x0780;			// CA[3:0], bits 10-7 (p. 28)
static constexpr int CA_SHIFT = 7;

static int readCa(SystemBus* b)
{
	write16(b, REG_MSLC, static_cast<uint16_t>(CA_SLOT << MSLC_SHIFT));
	return (read68k(b, REG_MSLC) & MASK_CA) >> CA_SHIFT;
}

static void run_console_ca_key_off_on()
{
	Rig r;
	SystemBus* b = r.bus.get();
	ScspEngine* e = r.e;
	ram16Fill(e, WAVE_BASE, CA_UNITS * CA_UNIT, CA_SAMPLE_VALUE);
	SlotSetup c;
	c.lea = CA_UNITS * CA_UNIT - 1;
	setupSlot(e, CA_SLOT, c);
	keyOn(e, CA_SLOT);
	int played = 0;
	while (readCa(b) != CA_PLAYED && played < CA_UNITS * CA_UNIT) {
		e->advance(1);
		played++;
	}
	reportValue("console_408_ca_playing", readCa(b) == CA_PLAYED, readCa(b), CA_PLAYED);

	keyOffAll(e);
	e->advance(CA_RELEASE_SAMPLES);
	write16(b, REG_MSLC, static_cast<uint16_t>(CA_SLOT << MSLC_SHIFT));
	checkBoth("console_408_ca_after_release", b, REG_MSLC, MASK_CA, EXP_ZERO);

	keyOn(e, CA_SLOT);
	checkBoth("console_408_ca_key_on", b, REG_MSLC, MASK_CA, EXP_ZERO);
	e->advance(CA_UNIT);
	reportValue("console_408_ca_one_unit_on", readCa(b) == 1, readCa(b), 1);
}

// MSLC changed from one playing slot to another by the 68000, and CA read at once (#332). The console (sdk/tests/
// sound_ca 0.2.0, 23-12-2026, US Model 2, SAROO): 48 times of 48 the first read gave the old slot's CA and the next,
// 0.29 samples later, the new slot's; none went back. The 68000 here runs the loop the probe's mslc_reads compiles to
// (m68k-elf-gcc 14.3.0 -O2).
static constexpr int CA_OTHER_SLOT = 2;
static constexpr uint32_t MSLC_PROG_AT = 0x1000, MSLC_WORDS_AT = 0x4000, MSLC_STACK = 0x8000;
static constexpr int MSLC_READS = 64;

static void run_console_408_ca_after_mslc()
{
	Rig r;
	SystemBus* b = r.bus.get();
	ScspEngine* e = r.e;
	ram16Fill(e, WAVE_BASE, CA_UNITS * CA_UNIT, CA_SAMPLE_VALUE);
	SlotSetup c;
	c.lea = CA_UNITS * CA_UNIT - 1;
	setupSlot(e, CA_SLOT, c);
	setupSlot(e, CA_OTHER_SLOT, c);
	keyOn(e, CA_SLOT);
	e->advance(CA_PLAYED * CA_UNIT + 16);
	keyMask(e, (1u << CA_SLOT) | (1u << CA_OTHER_SLOT));   // the one plays on at CA 2, the other starts at CA 0
	e->advance(1);
	write16(b, REG_MSLC, static_cast<uint16_t>(CA_SLOT << MSLC_SHIFT));

	const uint16_t word = static_cast<uint16_t>(CA_OTHER_SLOT << MSLC_SHIFT);
	const std::vector<uint16_t> code = {
		0x303C, word,                                   // MOVE.W #word,D0
		0x33C0, 0x0010, REG_MSLC,                       // MOVE.W D0,$00100408
		0x41F9, 0x0000, MSLC_WORDS_AT,                  // LEA words,A0
		0x3039, 0x0010, REG_MSLC,                       // loop: MOVE.W $00100408,D0
		0x30C0,                                         //       MOVE.W D0,(A0)+
		0xB1FC, 0x0000, MSLC_WORDS_AT + 2 * MSLC_READS, //       CMPA.L #end,A0
		0x66F0,                                         //       BNE.S loop
		0x4E72, 0x2700,                                 // STOP #$2700
	};
	auto put = [b](uint32_t at, uint32_t v) {
		b->soundRam[at] = static_cast<uint8_t>(v >> 8);
		b->soundRam[at + 1] = static_cast<uint8_t>(v);
	};
	put(0, 0); put(2, MSLC_STACK); put(4, 0); put(6, MSLC_PROG_AT);
	for(size_t i = 0; i < code.size(); i++) put(MSLC_PROG_AT + 2 * i, code[i]);
	M68k cpu(b);
	cpu.reset();
	b->scspRun(32 * SystemBus::SCSP_M68K_CYCLES_PER_SAMPLE, [&cpu](int32_t n) { cpu.run(n); });

	auto ca = [b](int i) { return (((b->soundRam[MSLC_WORDS_AT + 2 * i] << 8) | b->soundRam[MSLC_WORDS_AT + 2 * i + 1]) & MASK_CA) >> CA_SHIFT; };
	reportValue("console_408_ca_mslc_first_read_old", ca(0) == CA_PLAYED, ca(0), CA_PLAYED);
	reportValue("console_408_ca_mslc_second_read_new", ca(1) == 0, ca(1), 0);
	int back = 0;
	for(int i = 1; i < MSLC_READS; i++) back += ca(i) != 0;
	reportValue("console_408_ca_mslc_never_back", back == 0, back, 0);
}

// The DSP's buffers from the CPUs (#337): TEMP at C00H, MEMS at E00H, MIXS at E80H, R/W (p. 107). Each entry is two
// words, the LOW bits at the lower address and bits 23-8 (MIXS 19-4) at the higher (p. 33, Figure 4.7).
static constexpr int REG_DSP_COEF = 0x700, REG_DSP_MPRO = 0x800, REG_TEMP = 0xC00, REG_MEMS = 0xE00, REG_MIXS = 0xE80, REG_EFREG = 0xEC0;
static constexpr int TEMP_WORDS = 128, MEMS_WORDS = 32;
static constexpr uint32_t DSP_X = 0x123456;                        // 24 bits, every nibble different
static constexpr uint32_t DSP_MINUS_X = (0u - DSP_X) & 0xFFFFFF;   // what COEF -1 makes of it
// Instruction fields (p. 32, Figure 4.6), by 16-bit word: w0 bits 63-48, w1 47-32, w2 31-16.
static constexpr uint16_t W0_TWT = 1 << 7;
static constexpr uint16_t W1_XSEL = 1 << 15, W1_YSEL_COEF = 1 << 13, W1_IRA_SHIFT = 6;
static constexpr uint16_t W2_ZERO = 1 << 1, W2_EWT = 1 << 12;
static constexpr uint16_t COEF_MINUS_ONE = 0x1000 << 3;            // 13 bits, left-aligned: -4096

// A 24-bit value as the long over its two words has it.
static uint32_t dspLong(uint32_t v)
{
	return ((v & 0xFF) << 16) | (v >> 8);
}

static void writeLong(SystemBus* b, bool sh2, int off, uint32_t v)
{
	if(sh2) b->writeLong(SCSP_SH2_BASE + off, v);
	else b->scspWrite(off, v, 4);
}

static uint32_t readLong(SystemBus* b, bool sh2, int off)
{
	return sh2 ? b->readLong(SCSP_SH2_BASE + off) : b->scspRead(off, 4);
}

static void expectHex(const std::string& name, uint32_t got, uint32_t expected)
{
	char g[16], x[16];
	std::snprintf(g, sizeof(g), "%06X", got);
	std::snprintf(x, sizeof(x), "%06X", expected);
	report(name.c_str(), got == expected, g, x);
}

// Every TEMP and MEMS entry, a value each, written by one CPU and read back by it.
static void run_dsp_buffers_read_back_p107(bool sh2)
{
	Rig r;
	SystemBus* b = r.bus.get();
	const std::string who = sh2 ? "_sh2" : "_68k";
	auto value = [](int i) { return (0x010203u * (i + 1)) & 0xFFFFFF; };
	for(int i = 0; i < TEMP_WORDS; i++) writeLong(b, sh2, REG_TEMP + i * 4, dspLong(value(i)));
	for(int i = 0; i < MEMS_WORDS; i++) writeLong(b, sh2, REG_MEMS + i * 4, dspLong(value(i + TEMP_WORDS)));
	int bad = 0;
	for(int i = 0; i < TEMP_WORDS; i++) bad += readLong(b, sh2, REG_TEMP + i * 4) != dspLong(value(i));
	expectHex("temp_reads_back_p107" + who, bad, 0);
	bad = 0;
	for(int i = 0; i < MEMS_WORDS; i++) bad += readLong(b, sh2, REG_MEMS + i * 4) != dspLong(value(i + TEMP_WORDS));
	expectHex("mems_reads_back_p107" + who, bad, 0);
	// A byte changes its eight bits alone: C01H is TEMP[7:0], C02H is TEMP[23:16].
	writeLong(b, sh2, REG_TEMP, dspLong(DSP_X));
	if(sh2) b->writeByte(SCSP_SH2_BASE + REG_TEMP + 1, 0xAB);
	else b->scspWrite(REG_TEMP + 1, 0xAB, 1);
	expectHex("temp_byte_low_p33" + who, readLong(b, sh2, REG_TEMP), dspLong(0x1234AB));
}

// A program that takes TEMP or MEMS, negates it (X x COEF -1, B zeroed) and leaves it in TEMP and EFREG 0.
static void run_dsp_sees_cpu_write_p107(bool sh2, bool mems)
{
	Rig r;
	SystemBus* b = r.bus.get();
	const std::string name = std::string(mems ? "mems" : "temp") + (sh2 ? "_sh2" : "_68k");
	b->scspWrite(REG_DSP_COEF, COEF_MINUS_ONE, 2);
	const int source = mems ? 5 : 0;
	// Step 0: SFT = -X (X: MEMS 5, or the TEMP word at TRA 0).
	b->scspWrite(REG_DSP_MPRO + 2, mems ? (W1_XSEL | W1_YSEL_COEF | (source << W1_IRA_SHIFT)) : W1_YSEL_COEF, 2);
	b->scspWrite(REG_DSP_MPRO + 4, W2_ZERO, 2);
	// Step 1: SFT into TEMP (TWA 0) and EFREG 0.
	b->scspWrite(REG_DSP_MPRO + 8, W0_TWT, 2);
	b->scspWrite(REG_DSP_MPRO + 12, W2_EWT, 2);
	// TEMP is a ring that moves each sample: every word holds X, so the one read at TRA 0 does.
	if(mems) writeLong(b, sh2, REG_MEMS + source * 4, dspLong(DSP_X));
	else for(int i = 0; i < TEMP_WORDS; i++) writeLong(b, sh2, REG_TEMP + i * 4, dspLong(DSP_X));
	r.e->advance(1);
	expectHex("dsp_efreg_from_" + name, b->scspRead(REG_EFREG, 2), DSP_MINUS_X >> 8);
	int found = 0;
	for(int i = 0; i < TEMP_WORDS; i++) found += readLong(b, sh2, REG_TEMP + i * 4) == dspLong(DSP_MINUS_X);
	expectHex("dsp_temp_from_" + name, found, 1);
}

// MIXS, 20 bits: bits 3-0 at the lower address, 19-4 at the higher.
static void run_mixs_word_order_p33()
{
	Rig r;
	r.e->dspMixs[0] = 0x12345;
	expectHex("mixs_low_word_p33", r.bus->scspRead(REG_MIXS, 2), 0x5);
	expectHex("mixs_high_word_p33", r.bus->scspRead(REG_MIXS + 2, 2), 0x1234);
}

static void run_readback()
{
	run_write_only_dac18b_mvol_p88();
	run_write_only_mem4mb_console();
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
	run_write_only_mcieb_console();
	run_write_only_mcire_p97();
	run_write_only_kyonex_p35();
	run_readable_kyonb_p35();
	run_readable_sa_p35();
	run_byte_read_tima_p94();
	run_console_table();
	run_console_ca_key_off_on();
	for(const bool sh2 : { true, false })
	{
		run_dsp_buffers_read_back_p107(sh2);
		run_dsp_sees_cpu_write_p107(sh2, false);
		run_dsp_sees_cpu_write_p107(sh2, true);
	}
	run_mixs_word_order_p33();
	run_console_408_ca_after_mslc();
}

} // namespace readback_cases

int main()
{
	readback_cases::run_readback();
	return finish();
}