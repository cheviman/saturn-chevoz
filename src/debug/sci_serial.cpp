/**
 *    Name:         sci_serial.cpp
 *    Description:  The PC side of the console's serial port (#348; sci_serial.h).
 *    Version:      0.1.1
 *    Created:      26-12-2026
 *    Modified:     27-12-2026 (0.1.1: arguments and paths as UTF-8, #356), 26-12-2026
 *    Author:       Sebastian Toyos
 */

#include "debug/sci_serial.h"
#include "machine/host_text.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <thread>

namespace saturn
{
namespace debug
{

// The client's bytes held on a line before the socket is left unread (TCP then holds the client back).
static constexpr size_t LINE_HELD_MAX = 4096;
// TxD's bytes held for a client that doesn't read: past it the oldest go, the machine never waits.
static constexpr size_t OUT_HELD_MAX = 1 << 20;
// A character this long gone is dropped from a line: no receiver looks back further than the one it is receiving,
// and the longest character (BRR 255, /64, 12 bits) is 25,165,824 cycles.
static constexpr int64_t LINE_KEPT_CYCLES = 1 << 26;
static constexpr int CONNECT_TRIES = 100, CONNECT_WAIT_MS = 100;

static bool number(const std::string& text, long long& value, int base = 10)
{
	if(text.empty()) return false;
	char* end = nullptr;
	value = std::strtoll(text.c_str(), &end, base);
	return *end == 0 && value >= 0;
}

bool SciFileIn::load(const std::string& path, std::string& error)
{
	std::ifstream file(pathFromUtf8(path));
	if(!file.is_open()) { error = path + ": can't be read"; return false; }
	std::string text;
	for(int row = 1; std::getline(file, text); row++)
	{
		std::istringstream words(text);
		std::string frameText, cpuText, cycleText, byteText, option;
		if(!(words >> frameText) || frameText[0] == '#') continue;
		long long frame = 0, cycle = 0, value = 0;
		const std::string where = path + ":" + std::to_string(row) + ": ";
		if(!(words >> cpuText >> cycleText >> byteText) || !number(frameText, frame) || !number(cycleText, cycle)
			|| byteText.size() != 2 || !number(byteText, value, 16) || (cpuText != "master" && cpuText != "slave"))
		{
			error = where + "not \"<frame> <master|slave> <cycle> <byte>\"";
			return false;
		}
		Entry e;
		e.frame = static_cast<int>(frame);
		e.cycle = cycle;
		e.value = static_cast<uint8_t>(value);
		while(words >> option)
		{
			long long n = 0;
			const bool isFormat = option.size() == 10 && option.compare(0, 7, "format=") == 0
				&& (option[7] == '7' || option[7] == '8') && (option[8] == 'N' || option[8] == 'E' || option[8] == 'O')
				&& (option[9] == '1' || option[9] == '2');
			if(option.compare(0, 4, "bit=") == 0 && number(option.substr(4), n) && n > 0) e.bit = n;
			else if(isFormat)
			{
				e.data = static_cast<uint8_t>(option[7] - '0');
				e.parity = option[8] == 'E' ? SciFormat::EVEN : option[8] == 'O' ? SciFormat::ODD : SciFormat::NONE;
				e.stop = static_cast<uint8_t>(option[9] - '0');
			}
			else if(option == "mpb=1") e.mpb = true;
			else if(option == "stop=0") e.badStop = true;
			else { error = where + "unknown option " + option; return false; }
		}
		std::vector<Entry>& entries = lines_[cpuText == "slave" ? 1 : 0].entries;
		if(!entries.empty() && entries.back().frame > e.frame) { error = where + "a CPU's frames go back"; return false; }
		entries.push_back(e);
	}
	return true;
}

bool SciFileIn::Line::next(int64_t after, const SciFormat& own, SciChar& out)
{
	// The lines to look at: from `from` to the next frame's, their cycles ascending.
	const auto first = std::lower_bound(this->entries.begin(), this->entries.end(), this->from,
		[](const Entry& e, int f) { return e.frame < f; });
	const auto last = std::upper_bound(first, this->entries.end(), this->frame + 1,
		[](int f, const Entry& e) { return f < e.frame; });
	const auto it = std::upper_bound(first, last, after, [](int64_t cycle, const Entry& e) { return cycle < e.cycle; });
	if(it != last)
	{
		SciFormat f = own;
		if(it->bit != 0) f.bit = it->bit;
		if(it->data != 0) { f.data = it->data; f.parity = it->parity; f.stop = it->stop; f.multi = false; }
		out = f.make(it->value, it->mpb, 0);
		out.start = it->cycle - out.bit * out.count;
		if(it->badStop && !f.clocked)
			for(int k = out.count - f.stop; k < out.count; k++) out.bits &= static_cast<uint16_t>(~(1u << k));
		return true;
	}
	return false;
}

void SciFileIn::attach(Sh2& master, Sh2& slave)
{
	master.sciIn = &lines_[0];
	slave.sciIn = &lines_[1];
}

void SciFileIn::beginFrame(int frame, Sh2& master, Sh2& slave)
{
	Sh2* const cpus[2] = { &master, &slave };
	for(int i = 0; i < 2; i++)
	{
		lines_[i].frame = frame;
		if(cpus[i]->cycles < lines_[i].seen) lines_[i].from = frame - 1;
		lines_[i].seen = cpus[i]->cycles;
	}
	master.sciRxRefresh();
	slave.sciRxRefresh();
}

// The first of `chars` that ends past `after`.
static bool nextOf(const std::deque<SciChar>& chars, int64_t after, SciChar& out)
{
	for(const SciChar& c : chars)
		if(c.end() > after) { out = c; return true; }
	return false;
}

bool SciPort::listen(const std::string& spec, std::string& error)
{
	std::istringstream parts(spec);
	std::string part;
	while(std::getline(parts, part, ','))
	{
		const size_t colon = part.find(':');
		const std::string name = part.substr(0, colon);
		long long port = -1;
		if(colon == std::string::npos || (name != "master" && name != "slave") || !number(part.substr(colon + 1), port) || port > 65535)
		{
			error = spec + ": not master:<port>[,slave:<port>]";
			return false;
		}
		Line& line = lines_[name == "slave" ? 1 : 0];
		if(line.on) { error = spec + ": " + name + " twice"; return false; }
		if(!line.socket.listen("127.0.0.1", static_cast<uint16_t>(port))) { error = line.socket.error(); return false; }
		line.on = true;
	}
	if(!lines_[0].on && !lines_[1].on) { error = "not master:<port>[,slave:<port>]"; return false; }
	return true;
}

bool SciPort::Line::next(int64_t after, const SciFormat&, SciChar& found)
{
	return nextOf(this->chars, after, found);
}

void SciPort::chain(Sh2& cpu, int which)
{
	Line& line = lines_[which];
	if(!line.on) return;
	cpu.sciIn = &line;
	cpu.sciOut = [&line, before = cpu.sciOut](const Sh2& c, int64_t cycle, uint8_t byte) {
		if(before) before(c, cycle, byte);
		if(!line.socket.connected()) return;
		if(line.out.size() >= OUT_HELD_MAX) line.out.erase(0, OUT_HELD_MAX / 2);
		line.out.push_back(static_cast<char>(byte));
	};
}

void SciPort::attach(Sh2& master, Sh2& slave)
{
	this->chain(master, 0);
	this->chain(slave, 1);
}

void SciPort::beginFrame(Sh2& master, Sh2& slave)
{
	Sh2* const cpus[2] = { &master, &slave };
	for(int i = 0; i < 2; i++)
	{
		Line& line = lines_[i];
		if(!line.on) continue;
		Sh2& cpu = *cpus[i];
		if(cpu.cycles < line.seen) line.chars.clear();
		line.seen = cpu.cycles;
		while(!line.chars.empty() && line.chars.front().end() < cpu.cycles - LINE_KEPT_CYCLES) line.chars.pop_front();
		line.socket.pollAccept();
		std::string bytes;
		size_t waiting = 0;
		for(const SciChar& c : line.chars) if(c.start > cpu.cycles) waiting++;
		if(line.socket.connected() && waiting < LINE_HELD_MAX && line.socket.receive(bytes, 0) < 0) line.socket.dropClient();
		if(!bytes.empty())
		{
			const SciFormat format = cpu.sciFormat();
			int64_t at = line.chars.empty() ? cpu.cycles : std::max<int64_t>(cpu.cycles, line.chars.back().end());
			for(const char byte : bytes)
			{
				line.chars.push_back(format.make(static_cast<uint8_t>(byte), false, at));
				at = line.chars.back().end();
			}
		}
		cpu.sciRxRefresh();
	}
}

void SciPort::endFrame(Sh2& master, Sh2& slave)
{
	Sh2* const cpus[2] = { &master, &slave };
	for(int i = 0; i < 2; i++)
	{
		Line& line = lines_[i];
		if(!line.on) continue;
		cpus[i]->sciFlush();
		if(!line.socket.connected()) { line.out.clear(); continue; }
		if(line.out.empty()) continue;
		const int n = line.socket.sendSome(line.out.data(), line.out.size());
		if(n < 0) { line.socket.dropClient(); line.out.clear(); }
		else line.out.erase(0, static_cast<size_t>(n));
	}
}

bool SciLink::open(const std::string& spec, std::string& error)
{
	const size_t colon = spec.find(':');
	const std::string name = spec.substr(0, colon);
	long long port = -1;
	if(colon == std::string::npos || (name != "listen" && name != "connect") || !number(spec.substr(colon + 1), port)
		|| port > 65535 || (name == "connect" && port == 0))
	{
		error = spec + ": not listen:<port> or connect:<port>";
		return false;
	}
	listens_ = name == "listen";
	if(!listens_) { connectTo_ = static_cast<uint16_t>(port); return true; }
	if(!socket_.listen("127.0.0.1", static_cast<uint16_t>(port))) { error = socket_.error(); return false; }
	return true;
}

bool SciLink::join(std::string& error)
{
	if(listens_) joined_ = socket_.accept();
	else
		for(int i = 0; i < CONNECT_TRIES && !joined_; i++)
		{
			joined_ = socket_.connect("127.0.0.1", connectTo_, CONNECT_WAIT_MS * CONNECT_TRIES);
			if(!joined_) std::this_thread::sleep_for(std::chrono::milliseconds(CONNECT_WAIT_MS));
		}
	if(!joined_) error = socket_.error();
	return joined_;
}

bool SciLink::Line::next(int64_t after, const SciFormat&, SciChar& found)
{
	return nextOf(this->chars, after, found);
}

void SciLink::attach(Sh2& master, Sh2& slave)
{
	Sh2* const cpus[2] = { &master, &slave };
	for(int i = 0; i < 2; i++)
	{
		Line& line = lines_[i];
		cpus[i]->sciIn = &line;
		cpus[i]->sciLine = [&line](const Sh2&, const SciChar& c) { line.out.push_back(c); };
		line.mark = cpus[i]->cycles;
	}
	saturn::machine::frameHooks = this;
}

void SciLink::detach()
{
	if(saturn::machine::frameHooks == this) saturn::machine::frameHooks = nullptr;
	socket_.close();
	joined_ = false;
}

// A message: its length in bytes (4, big-endian), then a character each: the CPU (1), its start after the sender's
// last H-Blank-In (8), its bit time (8), its bits (2) and their count (1).
static constexpr size_t CHAR_BYTES = 1 + 8 + 8 + 2 + 1;

static void put(std::string& out, uint64_t v, int bytes)
{
	for(int i = bytes - 1; i >= 0; i--) out.push_back(static_cast<char>(v >> (8 * i)));
}

static uint64_t get(const std::string& in, size_t& at, int bytes)
{
	uint64_t v = 0;
	for(int i = 0; i < bytes; i++) v = (v << 8) | static_cast<uint8_t>(in[at++]);
	return v;
}

bool SciLink::exchange(const std::string& mine, std::string& theirs)
{
	std::string message;
	put(message, mine.size(), 4);
	message += mine;
	if(!socket_.send(message)) return false;
	for(;;)
	{
		if(received_bytes_.size() >= 4)
		{
			size_t at = 0;
			const size_t size = static_cast<size_t>(get(received_bytes_, at, 4));
			if(received_bytes_.size() >= 4 + size)
			{
				theirs = received_bytes_.substr(4, size);
				received_bytes_.erase(0, 4 + size);
				return true;
			}
		}
		if(socket_.receive(received_bytes_, -1) < 0) return false;
	}
}

void SciLink::lineBegun(int32_t)
{
	if(!joined_) return;
	Sh2* const cpus[2] = { saturn::machine::cpu.get(), saturn::machine::cpuSlave.get() };
	std::string mine, theirs;
	for(int i = 0; i < 2; i++)
	{
		// A counter gone back: the CPU was reset, and what was on its lines went with the count they are timed by.
		if(cpus[i]->cycles < lines_[i].mark) { lines_[i].chars.clear(); lines_[i].out.clear(); }
		for(const SciChar& c : lines_[i].out)
		{
			put(mine, static_cast<uint64_t>(i), 1);
			put(mine, static_cast<uint64_t>(std::max<int64_t>(0, c.start - lines_[i].mark)), 8);
			put(mine, static_cast<uint64_t>(c.bit), 8);
			put(mine, c.bits, 2);
			put(mine, c.count, 1);
			sent_++;
		}
		lines_[i].out.clear();
		lines_[i].mark = cpus[i]->cycles;
	}
	// The other gone, this one goes on alone, its RxD at mark once what had come is read.
	if(!this->exchange(mine, theirs)) { joined_ = false; return; }
	for(size_t at = 0; at + CHAR_BYTES <= theirs.size();)
	{
		const int which = static_cast<int>(get(theirs, at, 1)) & 1;
		const int64_t offset = static_cast<int64_t>(get(theirs, at, 8));
		SciChar c;
		c.bit = std::max<int64_t>(1, static_cast<int64_t>(get(theirs, at, 8)));
		c.bits = static_cast<uint16_t>(get(theirs, at, 2));
		c.count = static_cast<uint8_t>(get(theirs, at, 1));
		Line& line = lines_[which];
		c.start = line.mark + offset;
		// A line carries one character at a time: the last H-Blank-Ins' few cycles apart can't overlap two.
		if(!line.chars.empty()) c.start = std::max(c.start, line.chars.back().end());
		line.chars.push_back(c);
		received_++;
	}
	for(int i = 0; i < 2; i++)
	{
		while(!lines_[i].chars.empty() && lines_[i].chars.front().end() < cpus[i]->cycles - LINE_KEPT_CYCLES)
			lines_[i].chars.pop_front();
		cpus[i]->sciRxRefresh();
	}
}

}
}
