/**
 *    Name:         scu_dsp_out.h
 *    Description:  The SCU DSP's face of the debugging contract in chevoz_headless (cheviman/saturn-fullset#49): its state as files, in
 *                  --dump and at a breakpoint (--scu-dsp-break), and every command it executes, disassembled
 *                  (--scu-dsp-trace). The disassembly is satdsp's (tools/dsp/dsp_dis.c), so what a program's
 *                  author reads here is what they wrote.
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include <cstdint>
#include <fstream>
#include <string>

namespace saturn
{

class ScuDspEngine;

// Writes the DSP's state into dir as four files named from stem, and returns their names, each after a space:
//     <stem>.json          the registers, by the SCU User's Manual's names (ST-97-R5-072694, 4.1 p. 76-79, and the
//                          program control port's bits, Figure 3.14 p. 51): frame, pc, top, lop, ct (CT0-CT3), ra0,
//                          wa0, rx, ry (8 hex digits), ac, p, alu, mul (48 bits, 12 hex digits), ppaf (the port
//                          as a read gives it, without the read's side effect) and flags (ex, es, e, v, c, z, s,
//                          t0, ep, pr, le: 0 or 1)
//     <stem>-program.bin   program RAM: 256 words, big endian, as satdsp bin writes a program and satdsp dis reads
//     <stem>-data.bin      data RAM: 4 pages of 64 words, page 0 first, big endian
//     <stem>.txt           program RAM disassembled, a command a line: its address, its word and its text as
//                          satdsp's assembler reads it, with '>' before the one at PC
// Reading the state changes nothing of it: the files of a run are the same with and without them. Throws
// std::runtime_error when a file can't be written.
std::string writeScuDspState(const ScuDspEngine& dsp, const std::string& dir, const std::string& stem, int frame);

// The most breakpoint hits whose state is written: a breakpoint inside a loop is hit thousands of times a run.
constexpr int SCU_DSP_BREAK_FILES = 16;
// --scu-dsp-trace's lines unless --scu-dsp-trace-max says otherwise: a program that runs every frame executes
// millions of commands a minute.
constexpr long SCU_DSP_TRACE_LINES = 100000;

// --scu-dsp-trace <file>: one line per command the DSP executes, in order:
//     <frame> <pc> <word> <command>
// frame: the frame being run; pc: the command's address, two hex digits; word: its 32 bits, eight hex digits;
// command: its text as satdsp's assembler reads it. After the lines' maximum the rest are counted, and the file's
// last line says how many: "# <n> more commands, not written". Text, as --sci-out: read with a grep as well as by a
// test.
// --scu-dsp-break <pc>[:<word>]: each time the DSP is about to execute the command at pc, its state is written into
// --dump's folder as scu-dsp-break-<nn> (writeScuDspState's four files), nn the hit from 00, for the first
// SCU_DSP_BREAK_FILES hits; the run goes on, and close() reports how many hits there were. With a word, only when
// the command at pc is that word: the address of one program's command is another program's too, and the BIOS
// runs a DSP program of its own while it boots (from frame 86 with 1.00a (U), still at frame 400; 29-11-2026).
// With a breakpoint, the trace starts at its first hit: the commands from there on.
// --scu-dsp-from <frame>: both start at this frame.
class ScuDspDebug
{
public:
	bool openTrace(const std::string& path, long maxLines);
	void setBreak(std::uint32_t pc, const std::string& dir);
	// The breakpoint only where the command at its address is this word.
	void setBreakWord(std::uint32_t word) { _hasBreakWord = true; _breakWord = word; }
	void setFrom(int frame) { _from = frame; }
	// Connects the engine's step hook to this object.
	void attach(ScuDspEngine& engine);
	// The frame about to run: what is written until the next call carries it.
	void setFrame(int frame) { _frame = frame; }
	// Closes the trace: false when it could not be written. The breakpoint's hits, for the caller to report.
	bool close();
	long breakHits() const { return _breakHits; }
	std::uint32_t breakPc() const { return _breakPc; }
	bool hasBreak() const { return _hasBreak; }

private:
	void _step(const ScuDspEngine& engine, std::uint32_t pc, std::uint32_t word);
	std::ofstream _trace;
	long _traceMax = 0;
	long _traceLines = 0;
	long _traceSkipped = 0;
	bool _hasBreak = false;
	std::uint32_t _breakPc = 0;
	bool _hasBreakWord = false;
	std::uint32_t _breakWord = 0;
	std::string _breakDir;
	long _breakHits = 0;
	int _frame = 0;
	int _from = 0;
};

}
