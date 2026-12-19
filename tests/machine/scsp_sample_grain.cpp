/**
 *    Name:         scsp_sample_grain.cpp
 *    Description:  The SH-2s see the SCSP at sample grain (#201), through the whole machine: an SH-2 program, written
 *                  here from the SH7604 manual's code tables, stands for the BIOS and polls MCIPD; each time bit 10 is
 *                  set ("one interrupt each sample", ST-077-R2 p. 98, Table 4.38) it counts one and clears the bit
 *                  through MCIRE (p. 96). The loop is far shorter than a sample (609.39 cycles at 26.8741 MHz), so
 *                  on the console it counts every sample: sdk/tests/scsp_timers counted 1,024 in 1,024 samples
 *                  (06-12-2026, US console, SAROO). Here the count over ten fields is the chip's own count of samples.
 *                  The control: the segments cut at the scheduler's events only (scspSampleGrain false, the grain
 *                  before #201), where the chip steps the segment's 2-3 samples after the master ran it, and the
 *                  master counts one edge a segment, fewer than the samples.
 *    Version:      0.1.0
 *    Created:      07-12-2026
 *    Modified:     07-12-2026
 *    Author:       Sebastian Toyos
 */
#include "machine/machine.h"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace
{
	using namespace saturn::machine;

	// The boot ROM's size (512 KB) and where the program starts, past the vectors.
	constexpr size_t ROM_BYTES = 0x80000;
	constexpr uint32_t CODE_AT = 0x100;
	// Power-on reset: the SH-2 takes its PC from vector 0 and its SP from vector 1 (SH7604 manual, table 4.4).
	constexpr uint32_t RESET_SP = 0x06100000;

	// The SCSP's registers from the SH-2, through the cache-through area (SCU User's Manual, Figure 1.3, p. 4:
	// 05B00000H), and the common control registers' MCIPD and MCIRE (ST-077-R2 Figure 4.3; pp. 96-97).
	constexpr uint32_t SCSP_REGS = 0x25B00000;
	constexpr uint32_t MCIPD = SCSP_REGS + 0x42C;
	constexpr uint32_t MCIRE = SCSP_REGS + 0x42E;
	constexpr uint32_t BIT_EACH_SAMPLE = 0x400;   // bit 10, one interrupt each sample (p. 98, Table 4.38)
	constexpr uint32_t ALL_PENDING = 0x7FF;       // bits 10-0, every request MCIRE can reset (p. 96)

	// The fields counted, after one the program starts in.
	constexpr int WARM_FIELDS = 1;
	constexpr int COUNTED_FIELDS = 10;
	// The register the program counts the edges in.
	constexpr int COUNT_REG = 3;

	// The SH7604's instruction codes (hardware manual, tables 2.12-2.16).
	uint16_t movlPc(int n, int disp) { return static_cast<uint16_t>(0xD000 | (n << 8) | (disp & 0xFF)); }   // MOV.L @(disp,PC),Rn  1101nnnndddddddd
	uint16_t movwLoad(int n, int m) { return static_cast<uint16_t>(0x6001 | (n << 8) | (m << 4)); }         // MOV.W @Rm,Rn          0110nnnnmmmm0001
	uint16_t movwStore(int n, int m) { return static_cast<uint16_t>(0x2001 | (n << 8) | (m << 4)); }        // MOV.W Rm,@Rn          0010nnnnmmmm0001
	uint16_t movImm(int n, int imm) { return static_cast<uint16_t>(0xE000 | (n << 8) | (imm & 0xFF)); }     // MOV #imm,Rn           1110nnnniiiiiiii
	uint16_t addImm(int n, int imm) { return static_cast<uint16_t>(0x7000 | (n << 8) | (imm & 0xFF)); }     // ADD #imm,Rn           0111nnnniiiiiiii
	uint16_t tst(int n, int m) { return static_cast<uint16_t>(0x2008 | (n << 8) | (m << 4)); }              // TST Rm,Rn             0010nnnnmmmm1000
	uint16_t bt(int disp) { return static_cast<uint16_t>(0x8900 | (disp & 0xFF)); }                         // BT disp               10001001dddddddd
	uint16_t bra(int disp) { return static_cast<uint16_t>(0xA000 | (disp & 0xFFF)); }                       // BRA disp              1010dddddddddddd
	const uint16_t NOP = 0x0009;

	void putLong(std::vector<uint8_t>& rom, uint32_t at, uint32_t v)
	{
		rom[at] = static_cast<uint8_t>(v >> 24); rom[at + 1] = static_cast<uint8_t>(v >> 16);
		rom[at + 2] = static_cast<uint8_t>(v >> 8); rom[at + 3] = static_cast<uint8_t>(v);
	}

	// The program as a boot ROM:
	//         MOV.L  @(lit0,PC),R1   ; MCIPD
	//         MOV.L  @(lit1,PC),R4   ; MCIRE
	//         MOV.L  @(lit2,PC),R2   ; bit 10
	//         MOV.L  @(lit3,PC),R5   ; bits 10-0
	//         MOV.W  R5,@R4          ; every request reset
	//         MOV    #0,R3
	// poll:   MOV.W  @R1,R0
	//         TST    R2,R0           ; T = bit 10 clear
	//         BT     poll
	//         ADD    #1,R3
	//         MOV.W  R2,@R4          ; bit 10 reset
	//         BRA    poll
	//         NOP
	// MOV.L @(disp,PC) reads (PC & ~3) + 4 + disp * 4 (table 2.12's note); BT and BRA jump to PC + 4 + disp * 2
	// (tables 2.15, 2.16).
	std::vector<uint8_t> rom()
	{
		std::vector<uint8_t> image(ROM_BYTES, 0);
		putLong(image, 0, CODE_AT);
		putLong(image, 4, RESET_SP);
		const uint32_t literal[] = { MCIPD, MCIRE, BIT_EACH_SAMPLE, ALL_PENDING };
		const int literalReg[] = { 1, 4, 2, 5 };
		std::vector<uint16_t> code(4, 0);   // the four loads, filled in once the pool's place is known
		code.push_back(movwStore(4, 5));
		code.push_back(movImm(COUNT_REG, 0));
		const uint32_t pollAt = CODE_AT + 2 * static_cast<uint32_t>(code.size());
		code.push_back(movwLoad(0, 1));
		code.push_back(tst(0, 2));
		const uint32_t btAt = CODE_AT + 2 * static_cast<uint32_t>(code.size());
		code.push_back(bt((static_cast<int>(pollAt) - static_cast<int>(btAt + 4)) / 2));
		code.push_back(addImm(COUNT_REG, 1));
		code.push_back(movwStore(4, 2));
		const uint32_t braAt = CODE_AT + 2 * static_cast<uint32_t>(code.size());
		code.push_back(bra((static_cast<int>(pollAt) - static_cast<int>(braAt + 4)) / 2));
		code.push_back(NOP);
		const uint32_t poolAt = (CODE_AT + 2 * static_cast<uint32_t>(code.size()) + 3) & ~3u;
		for(int i = 0; i < 4; i++)
		{
			const uint32_t at = poolAt + 4 * static_cast<uint32_t>(i);
			putLong(image, at, literal[i]);
			const uint32_t loadAt = CODE_AT + 2 * static_cast<uint32_t>(i);
			code[i] = movlPc(literalReg[i], static_cast<int>((at - ((loadAt & ~3u) + 4)) / 4));
		}
		for(size_t i = 0; i < code.size(); i++)
		{
			image[CODE_AT + 2 * i] = static_cast<uint8_t>(code[i] >> 8);
			image[CODE_AT + 2 * i + 1] = static_cast<uint8_t>(code[i]);
		}
		return image;
	}

	int failures = 0;

	void check(bool ok, const std::string& what)
	{
		std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
		if(!ok) failures++;
	}

	struct Count { int64_t edges, samples; };

	Count run(bool sampleGrain)
	{
		scspSampleGrain = sampleGrain;
		build();
		const std::vector<uint8_t> image = rom();
		applyBios("scsp_sample_grain.bin", image.data(), image.size());
		for(int f = 0; f < WARM_FIELDS; f++) runFrame();
		const uint32_t edges0 = cpu->r[COUNT_REG];
		const uint32_t samples0 = bus.scsp.sample;
		for(int f = 0; f < COUNTED_FIELDS; f++) runFrame();
		return { static_cast<int64_t>(cpu->r[COUNT_REG] - edges0), static_cast<int64_t>(bus.scsp.sample - samples0) };
	}
}

int main()
{
	// The edges the master counted against the chip's own samples in the same fields: the bit still pending at the
	// window's start and end (set by the field's last sample, before the master polls it) is one at each end, so the
	// counts match exactly.
	const Count grain = run(true);
	check(grain.samples > 0 && grain.edges == grain.samples, "sample grain: the master counts " + std::to_string(grain.edges) +
		" bit 10 edges in " + std::to_string(grain.samples) + " samples, one a sample");
	const Count control = run(false);
	check(control.samples > 0 && control.edges < control.samples, "control, segment grain: " + std::to_string(control.edges) +
		" edges in " + std::to_string(control.samples) + " samples, fewer than the samples");
	scspSampleGrain = true;
	powerOff();
	std::printf(failures ? "FAILED: %d\n" : "all passed\n", failures);
	return failures ? 1 : 0;
}
