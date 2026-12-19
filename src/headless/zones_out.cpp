/**
 *    Name:         zones_out.cpp
 *    Description:  chevoz_headless --zones <file> (cheviman/saturn-fullset#693): the program's profiling zones (Janus's <sys/profile.h>),
 *                  each one's start and end cycle on the SH-2 that ran it, written as a Perfetto (Chrome trace JSON)
 *                  file with V-blank-in and the VDP1's drawings on the same timeline.
 *    Version:      0.1.0
 *    Created:      12-12-2026
 *    Modified:     12-12-2026
 *    Author:       Sebastian Toyos
 */
#include "headless/zones_out.h"

#include <cstdio>
#include <iostream>

namespace saturn
{

namespace
{
	// Sh2::accessHook is a plain function, one for the process: the writer it reaches.
	ZonesWriter* zonesActive = nullptr;

	constexpr int ZONES_PID = 1;
	constexpr int ZONES_TID_MASTER = 1;
	constexpr int ZONES_TID_SLAVE = 2;
	constexpr int ZONES_TID_VDP1 = 3;
	constexpr double US_PER_S = 1000000.0;

	// A name as a JSON string's contents: the quote, the backslash and the control characters escaped, any other
	// byte as it is (a name is the program's own text).
	std::string jsonText(const std::string& s)
	{
		std::string out;
		for(const char ch : s)
		{
			const unsigned char u = static_cast<unsigned char>(ch);
			if(ch == '"' || ch == '\\') { out += '\\'; out += ch; }
			else if(u < 0x20)
			{
				char esc[8];
				std::snprintf(esc, sizeof(esc), "\\u%04X", u);
				out += esc;
			}
			else out += ch;
		}
		return out;
	}

	std::string number(double v)
	{
		char text[48];
		std::snprintf(text, sizeof(text), "%.4f", v);
		return text;
	}
}

bool ZonesWriter::open(const std::string& path)
{
	// Binary: no "\r\n" on Windows, so the file is the same byte for byte on every platform.
	this->_file.open(path, std::ios::binary);
	return this->_file.is_open();
}

void ZonesWriter::attach(SystemBus& bus, Sh2& master, Sh2& slave)
{
	(void)master;
	(void)slave;
	this->_bus = &bus;
	zonesActive = this;
	Sh2::accessHook = &ZonesWriter::_hook;
}

void ZonesWriter::_hook(Sh2& c, uint32_t addr, uint32_t size, bool write, uint32_t value)
{
	// Only the channel's own access: a longword write. Anything else at those addresses is not a zone.
	if(!write || size != 4 || !zonesActive) return;
	const uint32_t a = addr & ZONES_ADDR_MASK;
	if(a != ZONES_BEGIN_ADDR && a != ZONES_END_ADDR) return;
	zonesActive->_access(c, a, value);
}

double ZonesWriter::_us(int64_t cycles, uint32_t hz)
{
	return static_cast<double>(cycles) * US_PER_S / static_cast<double>(hz);
}

const std::string& ZonesWriter::_name(uint32_t id)
{
	auto found = this->_names.find(id);
	if(found != this->_names.end()) return found->second;
	// Read from the bus's pages (the work RAMs, where the program's strings are), as the bus holds them: no access is
	// made, so nothing of the machine changes. The cached and the cache-through address are one (27 bits); the
	// name is constant, so no CPU's cache holds another copy of it.
	std::string name;
	for(size_t i = 0; i < ZONES_NAME_MAX; i++)
	{
		const uint32_t at = (id + static_cast<uint32_t>(i)) & ZONES_ADDR_MASK;
		const Page& p = this->_bus->pages[at >> 16];
		if(!p.buf) { name.clear(); break; }
		const uint8_t ch = p.buf[at & p.mask];
		if(ch == 0) break;
		name += static_cast<char>(ch);
	}
	if(name.empty())
	{
		char text[24];
		std::snprintf(text, sizeof(text), "zone %08X", id);
		name = text;
	}
	return this->_names.emplace(id, name).first->second;
}

void ZonesWriter::_event(const std::string& text)
{
	this->_events.push_back(text);
}

int64_t ZonesWriter::_place(int which, const Sh2& c)
{
	// Before the first frame's end, the CPU's own sum: its cycles plus busClock.
	if(!this->_anchored[which])
	{
		this->_anchored[which] = true;
		this->_anchorClock[which] = c.cycles + c.busClock;
		this->_anchorCycles[which] = c.cycles;
	}
	int64_t at = this->_anchorClock[which] + (c.cycles - this->_anchorCycles[which]);
	if(at < this->_last[which]) at = this->_last[which];
	this->_last[which] = at;
	return at;
}

void ZonesWriter::_access(Sh2& c, uint32_t a, uint32_t value)
{
	// Sh2::slave and not the object: a SYSRES builds both CPUs anew.
	const int which = c.slave ? 1 : 0;
	const int64_t clock = this->_place(which, c);
	const uint32_t hz = this->_bus->clockHz();
	std::vector<Open>& open = this->_open[which];
	if(a == ZONES_BEGIN_ADDR)
	{
		this->_name(value);
		open.push_back(Open{ value, c.cycles, clock, hz });
		return;
	}
	// The names are compared, not the addresses: PROFILE_BEGIN and PROFILE_END may each have their own copy.
	if(open.empty() || (open.back().id != value && this->_name(open.back().id) != this->_name(value))) { this->_mismatched++; return; }
	const Open o = open.back();
	open.pop_back();
	const int64_t length = c.cycles - o.cycle;
	this->_zones++;
	//? A zone's microseconds are its cycles at the clock it began with: a clock change inside it (SMPC's
	//? CKCHG352/320) is not split.
	this->_event(std::string("{\"name\":\"") + jsonText(this->_name(o.id)) + "\",\"cat\":\"zone\",\"ph\":\"X\",\"pid\":"
		+ std::to_string(ZONES_PID) + ",\"tid\":" + std::to_string(which == 0 ? ZONES_TID_MASTER : ZONES_TID_SLAVE)
		+ ",\"ts\":" + number(_us(o.clock, o.hz)) + ",\"dur\":" + number(_us(clock - o.clock, o.hz))
		+ ",\"args\":{\"cycles\":" + std::to_string(length) + ",\"begin_cycle\":" + std::to_string(o.cycle) + "}}");
}

void ZonesWriter::endFrame(int frame, int64_t frameStart, int64_t frameEnd, const Sh2& master, const Sh2& slave, const Vdp1& vdp1)
{
	const Sh2* cpus[2] = { &master, &slave };
	for(int which = 0; which < 2; which++)
	{
		this->_anchored[which] = true;
		this->_anchorClock[which] = frameEnd;
		this->_anchorCycles[which] = cpus[which]->cycles;
	}
	const uint32_t hz = this->_bus->clockHz();
	this->_event(std::string("{\"name\":\"V-blank in\",\"cat\":\"video\",\"ph\":\"i\",\"s\":\"p\",\"pid\":")
		+ std::to_string(ZONES_PID) + ",\"tid\":" + std::to_string(ZONES_TID_MASTER) + ",\"ts\":"
		+ number(_us(frameStart, hz)) + ",\"args\":{\"frame\":" + std::to_string(frame) + "}}");
	//? The VDP1's last drawing only, as it stands at the frame's end (Vdp1::drawStarted, drawEnded): a frame with two
	//? drawings shows the second one, and a drawing cut by the change of frame buffers (drawEnded -1) none. #229's
	//? per-function samples are not here either: they go on this timeline once #229 records them.
	if(vdp1.drawEnded >= 0 && vdp1.drawStarted >= 0 && vdp1.drawEnded >= vdp1.drawStarted && vdp1.drawStarted != this->_vdp1Seen)
	{
		this->_vdp1Seen = vdp1.drawStarted;
		this->_event(std::string("{\"name\":\"VDP1 draw\",\"cat\":\"video\",\"ph\":\"X\",\"pid\":") + std::to_string(ZONES_PID)
			+ ",\"tid\":" + std::to_string(ZONES_TID_VDP1) + ",\"ts\":" + number(_us(vdp1.drawStarted, hz))
			+ ",\"dur\":" + number(_us(vdp1.drawEnded - vdp1.drawStarted, hz))
			+ ",\"args\":{\"cycles\":" + std::to_string(vdp1.drawEnded - vdp1.drawStarted) + "}}");
	}
}

bool ZonesWriter::close()
{
	if(zonesActive == this)
	{
		Sh2::accessHook = nullptr;
		zonesActive = nullptr;
	}
	// The zones still open: a begin event each, which Perfetto shows as not ended.
	for(int which = 0; which < 2; which++)
		for(const Open& o : this->_open[which])
			this->_event(std::string("{\"name\":\"") + jsonText(this->_name(o.id)) + "\",\"cat\":\"zone\",\"ph\":\"B\",\"pid\":"
				+ std::to_string(ZONES_PID) + ",\"tid\":" + std::to_string(which == 0 ? ZONES_TID_MASTER : ZONES_TID_SLAVE)
				+ ",\"ts\":" + number(_us(o.clock, o.hz)) + ",\"args\":{\"begin_cycle\":" + std::to_string(o.cycle) + "}}");
	this->_file << "{\"displayTimeUnit\":\"ns\",\"traceEvents\":[\n";
	const int tids[3] = { ZONES_TID_MASTER, ZONES_TID_SLAVE, ZONES_TID_VDP1 };
	const char* names[3] = { "master SH-2", "slave SH-2", "VDP1" };
	this->_file << "{\"name\":\"process_name\",\"ph\":\"M\",\"pid\":" << ZONES_PID << ",\"args\":{\"name\":\"Saturn\"}}";
	for(int i = 0; i < 3; i++)
		this->_file << ",\n{\"name\":\"thread_name\",\"ph\":\"M\",\"pid\":" << ZONES_PID << ",\"tid\":" << tids[i]
			<< ",\"args\":{\"name\":\"" << names[i] << "\"}}";
	for(const std::string& e : this->_events) this->_file << ",\n" << e;
	this->_file << "\n]}\n";
	this->_file.close();
	return !this->_file.fail();
}

}
