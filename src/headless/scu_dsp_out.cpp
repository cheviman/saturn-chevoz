/**
 *    Name:         scu_dsp_out.cpp
 *    Description:  The SCU DSP's face of the debugging contract in chevoz_headless (cheviman/saturn-fullset#49): see scu_dsp_out.h.
 *    Version:      0.1.2
 *    Created:      29-11-2026
 *    Modified:     27-12-2026 (0.1.2: arguments and paths as UTF-8, #356), 10-12-2026 (#251: the step reads the engine its hook is given)
 *    Author:       Sebastian Toyos
 */
#include "headless/scu_dsp_out.h"
#include "machine/host_text.h"

#include "scu/scu.h"

#include "dsp_dis.h"

#include <cstdio>
#include <filesystem>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace saturn
{

// Program RAM: 256 commands; data RAM: 4 pages of 64 words (SCU User's Manual 4.1, p. 76; scu.h).
static constexpr int PROGRAM_WORDS = 256;
static constexpr int RAM_PAGES = 4;
static constexpr int RAM_PAGE_WORDS = 64;
// The 48-bit registers are written on their low 48 bits (scu.h's SCU_MASK48).
static constexpr int HEX_DIGITS_32 = 8;
static constexpr int HEX_DIGITS_48 = 12;

static std::string hex(std::uint64_t value, int digits)
{
	char text[17];
	std::snprintf(text, sizeof(text), "%0*llX", digits, static_cast<unsigned long long>(value));
	return text;
}

// A word's four bytes, the highest first: the SH-2's order, and satdsp's.
static void putWord(std::vector<char>& bytes, std::uint32_t word)
{
	bytes.push_back(static_cast<char>(word >> 24));
	bytes.push_back(static_cast<char>(word >> 16));
	bytes.push_back(static_cast<char>(word >> 8));
	bytes.push_back(static_cast<char>(word));
}

static void writeFile(const std::string& dir, const std::string& name, const char* data, size_t size)
{
	const std::filesystem::path at = pathFromUtf8(dir) / name;
	const std::string path = utf8Of(at);
	std::ofstream file(at, std::ios::binary | std::ios::trunc);   // binary: the same bytes on every platform
	if(!file)
		throw std::runtime_error("can't write " + path);
	file.write(data, static_cast<std::streamsize>(size));
	if(file.fail())
		throw std::runtime_error("can't write " + path);
}

std::string writeScuDspState(const ScuDspEngine& dsp, const std::string& dir, const std::string& stem, int frame)
{
	std::filesystem::create_directories(pathFromUtf8(dir));

	// The program control port as a read gives it (scu.cpp's readRegister), without the read: a read clears V.
	const std::uint32_t ppaf = dsp.pcp & 0x00FD00FFu;
	auto bit = [&dsp](int b) { return (dsp.pcp >> b) & 1u; };

	std::ostringstream json;
	json << "{\n";
	json << " \"frame\": " << frame << ",\n";
	json << " \"pc\": " << dsp.pc << ",\n";
	json << " \"top\": " << dsp.top << ",\n";
	json << " \"lop\": " << dsp.lop << ",\n";
	json << " \"ct\": [" << dsp.ct[0] << ", " << dsp.ct[1] << ", " << dsp.ct[2] << ", " << dsp.ct[3] << "],\n";
	json << " \"ra0\": \"" << hex(dsp.ra0, HEX_DIGITS_32) << "\",\n";
	json << " \"wa0\": \"" << hex(dsp.wa0, HEX_DIGITS_32) << "\",\n";
	json << " \"rx\": \"" << hex(static_cast<std::uint32_t>(dsp.rx), HEX_DIGITS_32) << "\",\n";
	json << " \"ry\": \"" << hex(static_cast<std::uint32_t>(dsp.ry), HEX_DIGITS_32) << "\",\n";
	json << " \"ac\": \"" << hex(dsp.ac & SCU_MASK48, HEX_DIGITS_48) << "\",\n";
	json << " \"p\": \"" << hex(dsp.p & SCU_MASK48, HEX_DIGITS_48) << "\",\n";
	json << " \"alu\": \"" << hex(dsp.alu & SCU_MASK48, HEX_DIGITS_48) << "\",\n";
	json << " \"mul\": \"" << hex(dsp.mul & SCU_MASK48, HEX_DIGITS_48) << "\",\n";
	json << " \"ppaf\": \"" << hex(ppaf, HEX_DIGITS_32) << "\",\n";
	json << " \"flags\": {\"ex\": " << bit(PCP_EX) << ", \"es\": " << bit(PCP_ES) << ", \"e\": " << bit(PCP_E)
		<< ", \"v\": " << bit(PCP_V) << ", \"c\": " << bit(PCP_C) << ", \"z\": " << bit(PCP_Z) << ", \"s\": " << bit(PCP_S)
		<< ", \"t0\": " << bit(PCP_T0) << ", \"ep\": " << bit(PCP_EP) << ", \"pr\": " << bit(PCP_PR) << ", \"le\": "
		<< bit(PCP_LE) << "}\n";
	json << "}\n";
	const std::string jsonText = json.str();
	writeFile(dir, stem + ".json", jsonText.data(), jsonText.size());

	std::vector<char> program;
	std::ostringstream listing;
	for(int i = 0; i < PROGRAM_WORDS; i++)
	{
		char text[DSP_DISASSEMBLY_MAX];
		char line[DSP_DISASSEMBLY_MAX + 32];
		const std::uint32_t word = dsp.programRam[i];
		putWord(program, word);
		std::snprintf(line, sizeof(line), "%c%02X  %08lX  %s\n", (static_cast<std::uint32_t>(i) == dsp.pc) ? '>' : ' ', i,
			static_cast<unsigned long>(word), dsp_disassemble(word, text, sizeof(text)));
		listing << line;
	}
	writeFile(dir, stem + "-program.bin", program.data(), program.size());
	const std::string listingText = listing.str();
	writeFile(dir, stem + ".txt", listingText.data(), listingText.size());

	std::vector<char> data;
	for(int page = 0; page < RAM_PAGES; page++)
		for(int i = 0; i < RAM_PAGE_WORDS; i++)
			putWord(data, dsp.md[page][i]);
	writeFile(dir, stem + "-data.bin", data.data(), data.size());

	return " " + stem + ".json " + stem + "-program.bin " + stem + "-data.bin " + stem + ".txt";
}

bool ScuDspDebug::openTrace(const std::string& path, long maxLines)
{
	_trace.open(pathFromUtf8(path), std::ios::binary | std::ios::trunc);   // binary: "\n" on every platform
	_traceMax = maxLines;
	return _trace.is_open();
}

void ScuDspDebug::setBreak(std::uint32_t pc, const std::string& dir)
{
	_hasBreak = true;
	_breakPc = pc;
	_breakDir = dir;
}

void ScuDspDebug::attach(ScuDspEngine& engine)
{
	// The step reads the engine its hook is given, not this one: a SYSRES builds the bus's anew and carries the hook
	// over to it (#251).
	engine.stepHook = [this](const ScuDspEngine& from, std::uint32_t pc, std::uint32_t word) { _step(from, pc, word); };
}

void ScuDspDebug::_step(const ScuDspEngine& engine, std::uint32_t pc, std::uint32_t word)
{
	if(_frame < _from) return;

	if(_hasBreak && pc == _breakPc && (!_hasBreakWord || word == _breakWord))
	{
		if(_breakHits < SCU_DSP_BREAK_FILES)
		{
			char stem[32];
			std::snprintf(stem, sizeof(stem), "scu-dsp-break-%02ld", _breakHits);
			writeScuDspState(engine, _breakDir, stem, _frame);
		}
		_breakHits++;
	}

	// With a breakpoint the trace starts at its first hit (scu_dsp_out.h).
	if(_trace.is_open() && (!_hasBreak || _breakHits > 0))
	{
		if(_traceLines < _traceMax)
		{
			char text[DSP_DISASSEMBLY_MAX];
			char line[DSP_DISASSEMBLY_MAX + 48];
			std::snprintf(line, sizeof(line), "%d %02lX %08lX %s\n", _frame, static_cast<unsigned long>(pc),
				static_cast<unsigned long>(word), dsp_disassemble(word, text, sizeof(text)));
			_trace << line;
			_traceLines++;
		}
		else
			_traceSkipped++;
	}
}

bool ScuDspDebug::close()
{
	if(!_trace.is_open()) return true;
	if(_traceSkipped > 0)
		_trace << "# " << _traceSkipped << " more commands, not written\n";
	_trace.close();
	return !_trace.fail();
}

}
