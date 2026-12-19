/**
 *    Name:         gdb_stub.cpp
 *    Description:  The gdb remote face of the debugging contract (cheviman/saturn-fullset#688): gdb's remote serial protocol (the GDB manual,
 *                  appendix E, "Remote Serial Protocol") on top of a debug::Session, the two SH-2s as threads 1 and 2.
 *    Version:      0.1.0
 *    Created:      12-12-2026
 *    Modified:     12-12-2026
 *    Author:       Sebastian Toyos
 */
#include "debug/gdb_stub.h"

#include "debug/gdb_socket.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <sstream>
#include <vector>

namespace saturn
{
namespace debug
{
	namespace
	{
		// The largest packet the stub takes and gdb may send (qSupported's PacketSize, hex): a memory read of
		// (PACKET_SIZE - 4) / 2 bytes still fits in one reply.
		constexpr size_t PACKET_SIZE = 0x4000;
		constexpr size_t MAX_MEMORY = (PACKET_SIZE - 4) / 2;
		// gdb's signal numbers in stop replies (its gdb/signals.def, the numbers the protocol carries).
		constexpr int SIGNAL_INT = 2;       // the client's Ctrl-C
		constexpr int SIGNAL_ABRT = 6;      // a chip threw: the machine can't run on (Session::fault)
		constexpr int SIGNAL_TRAP = 5;      // a step, a breakpoint, a watchpoint
		// The SH-2's registers in a 'g' packet: registerLayout's 23, which are sh-tdep's first 23 (R0-R15, PC, PR, GBR,
		// VBR, MACH, MACL, SR). Checked against sh2eb-elf-gdb 16.3: `maint print remote-registers` with the
		// architecture sh2 numbers them 0-22 at g offsets 0-88, 4 bytes each; its registers from 23 on have no name
		// and a 'g' reply that ends before them leaves them unavailable.
		constexpr size_t SH2_GDB_REGISTERS = 23;
		// The target description: the architecture alone. sh-tdep defines the SH's registers itself (gdb 16 has no
		// SH feature in its features/), so the description fixes the gdbarch (sh2, not the ELF's generic sh or a guess)
		// and with it the 'g' layout above.
		const char* TARGET_XML =
			"<?xml version=\"1.0\"?>\n"
			"<!DOCTYPE target SYSTEM \"gdb-target.dtd\">\n"
			"<target version=\"1.0\"><architecture>sh2</architecture></target>\n";
		// Watchpoint types of the Z packet: 2 write, 3 read, 4 access.
		constexpr int Z_WRITE = 2, Z_READ = 3, Z_ACCESS = 4;
		// How often a long monitor command says where it is: well inside gdb's default remotetimeout of 2 s.
		constexpr auto PROGRESS_EVERY = std::chrono::milliseconds(500);
		// FNV-1a 32 (the --frame-hashes hash): the monitor's hash of a frame and of a state.
		constexpr uint32_t FNV_OFFSET = 2166136261u, FNV_PRIME = 16777619u;

		const char* HEX = "0123456789abcdef";

		std::string hexBytes(const uint8_t* bytes, size_t n)
		{
			std::string s;
			s.reserve(n * 2);
			for(size_t i = 0; i < n; i++) { s += HEX[bytes[i] >> 4]; s += HEX[bytes[i] & 15]; }
			return s;
		}
		std::string hexText(const std::string& text) { return hexBytes(reinterpret_cast<const uint8_t*>(text.data()), text.size()); }
		// A register in a 'g' or 'p' reply: the target's byte order, big-endian on the SH-2.
		std::string hex32(uint32_t v)
		{
			std::string s(8, '0');
			for(int i = 7; i >= 0; i--) { s[i] = HEX[v & 15]; v >>= 4; }
			return s;
		}
		std::string hexNumber(uint64_t v)
		{
			char b[24];
			std::snprintf(b, sizeof b, "%llx", static_cast<unsigned long long>(v));
			return b;
		}
		int nibble(char c)
		{
			if(c >= '0' && c <= '9') return c - '0';
			if(c >= 'a' && c <= 'f') return c - 'a' + 10;
			if(c >= 'A' && c <= 'F') return c - 'A' + 10;
			return -1;
		}
		// A hex number at `at`, up to a character that isn't one; false when there is none.
		bool parseHex(const std::string& s, size_t& at, uint64_t& v)
		{
			size_t start = at;
			v = 0;
			while(at < s.size() && nibble(s[at]) >= 0) { v = (v << 4) | static_cast<uint64_t>(nibble(s[at])); at++; }
			return at > start && at - start <= 16;
		}
		bool parseHexBytes(const std::string& s, size_t at, size_t count, std::vector<uint8_t>& out)
		{
			if(s.size() - at < count * 2) return false;
			out.resize(count);
			for(size_t i = 0; i < count; i++)
			{
				int hi = nibble(s[at + 2 * i]), lo = nibble(s[at + 2 * i + 1]);
				if(hi < 0 || lo < 0) return false;
				out[i] = static_cast<uint8_t>(hi << 4 | lo);
			}
			return true;
		}
		// A thread id: hex, or -1 ("all").
		bool parseThread(const std::string& s, size_t at, int& thread)
		{
			if(s.compare(at, 2, "-1") == 0) { thread = -1; return true; }
			uint64_t v;
			if(!parseHex(s, at, v) || v > 0x7FFFFFFF) return false;
			thread = static_cast<int>(v);
			return true;
		}
		uint32_t fnv1a(const std::vector<uint8_t>& bytes)
		{
			uint32_t h = FNV_OFFSET;
			for(uint8_t b : bytes) { h ^= b; h *= FNV_PRIME; }
			return h;
		}
		std::string error(int code)
		{
			char b[4];
			std::snprintf(b, sizeof b, "E%02x", code & 0xFF);
			return b;
		}
		// Error codes the stub answers with: gdb shows only that a request failed.
		constexpr int E_ARGS = 1, E_REGISTERS = 2, E_MEMORY = 3, E_POINT = 4, E_THREAD = 5;

		int threadOf(Processor p) { return p == Processor::Slave ? GDB_THREAD_SLAVE : GDB_THREAD_MASTER; }
	}

	GdbStub::GdbStub(Session& session) : session_(session)
	{
		// Before any run gdb asks why the target stopped: it is held before its first instruction, as at a trap.
		lastReply_ = "T05thread:" + hexNumber(GDB_THREAD_MASTER) + ";";
	}

	Processor GdbStub::threadProcessor(int thread) const
	{
		return thread == GDB_THREAD_SLAVE ? Processor::Slave : Processor::Master;
	}

	std::string GdbStub::replyFor(const Stop& stop)
	{
		const int thread = threadOf(stop.processor);
		std::string r;
		switch(stop.kind)
		{
		case StopKind::Watchpoint:
		{
			// gdb's watch, rwatch and awatch name the address it watches: the watchpoint's own (the access's may be its
			// cache-through mirror, an address gdb didn't set).
			const char* kind = "awatch";
			uint32_t address = stop.address;
			for(const auto& w : watchpoints_)
				if(w.second == stop.id)
				{
					const int type = std::get<0>(w.first);
					kind = type == Z_WRITE ? "watch" : type == Z_READ ? "rwatch" : "awatch";
					address = std::get<1>(w.first);
				}
			r = "T" + std::string(1, HEX[SIGNAL_TRAP >> 4]) + HEX[SIGNAL_TRAP & 15] + kind + ":" + hexNumber(address) + ";";
			break;
		}
		case StopKind::Fault:
			r = "T0" + std::string(1, HEX[SIGNAL_ABRT]);
			break;
		case StopKind::Frames:
			// Only an interrupted continue ends between frames.
			r = "T0" + std::string(1, HEX[SIGNAL_INT]);
			break;
		default:
			// Step, Breakpoint, Line; Limit too: the step didn't happen (the CPU asleep, off or halted for `limit`
			// frames), and gdb sees the PC where it was.
			r = "T0" + std::string(1, HEX[SIGNAL_TRAP]);
			break;
		}
		r += "thread:" + hexNumber(thread) + ";";
		// The stopped thread is gdb's current one: its next 'g' reads it unless it says otherwise.
		registerThread_ = resumeThread_ = thread;
		lastReply_ = r;
		return r;
	}

	std::string GdbStub::resume(bool step, int thread, const std::function<bool()>& interrupted)
	{
		try
		{
			if(step)
			{
				// One instruction of that SH-2; the other runs meanwhile, as the machine's one clock runs both, and may
				// stop first at its own breakpoint or watchpoint: the reply names whichever stopped.
				//? gdb's scheduler-locking (the other thread held while one steps) has no meaning here: both SH-2s are
				//? one machine's and neither can wait for the other.
				const int t = thread > 0 ? thread : resumeThread_;
				return replyFor(session_.step(threadProcessor(t)));
			}
			// A frame at a time, so a Ctrl-C between two frames stops the run: Session::run can't be interrupted from
			// another thread, and a frame is 1/60 s of the machine.
			for(;;)
			{
				Stop stop = session_.run(1);
				if(stop.kind != StopKind::Frames) return replyFor(stop);
				if(interrupted && interrupted()) return replyFor(stop);
			}
		}
		catch(const DebugError&)
		{
			// A fault (the session refuses to run on) or nothing loaded: the target can't go on.
			Stop stop;
			stop.kind = StopKind::Fault;
			return replyFor(stop);
		}
	}

	std::string GdbStub::point(bool insert, const std::string& args)
	{
		// Z<type>,<address>,<kind or length>[;conditions]: the conditions (the bytecode agent's) aren't offered.
		size_t at = 0;
		uint64_t type, address, length;
		if(!parseHex(args, at, type) || at >= args.size() || args[at++] != ',' || !parseHex(args, at, address) ||
			at >= args.size() || args[at++] != ',' || !parseHex(args, at, length) || address > 0xFFFFFFFFu || length > 0xFFFFFFFFu)
			return error(E_ARGS);
		const auto key = std::make_tuple(static_cast<int>(type), static_cast<uint32_t>(address), static_cast<uint32_t>(length));
		try
		{
			if(type == 0 || type == 1)
			{
				// Software and hardware breakpoints are one here: the core compares the PC, it writes nothing into
				// memory, so a breakpoint in ROM stops as one in RAM.
				auto it = breakpoints_.find(key);
				if(insert)
				{
					if(it != breakpoints_.end()) return "OK";
					const int master = session_.addBreakpoint(Processor::Master, static_cast<uint32_t>(address));
					const int slave = session_.addBreakpoint(Processor::Slave, static_cast<uint32_t>(address));
					breakpoints_[key] = {master, slave};
					return "OK";
				}
				if(it == breakpoints_.end()) return "OK";
				session_.removeBreakpoint(it->second.first);
				session_.removeBreakpoint(it->second.second);
				breakpoints_.erase(it);
				return "OK";
			}
			if(type == Z_WRITE || type == Z_READ || type == Z_ACCESS)
			{
				auto it = watchpoints_.find(key);
				if(insert)
				{
					if(it != watchpoints_.end()) return "OK";
					const Access access = type == Z_WRITE ? Access::Write : type == Z_READ ? Access::Read : Access::Any;
					const unsigned both = (1u << static_cast<int>(Processor::Master)) | (1u << static_cast<int>(Processor::Slave));
					watchpoints_[key] = session_.addWatchpoint(static_cast<uint32_t>(address), static_cast<uint32_t>(length), access, both);
					return "OK";
				}
				if(it == watchpoints_.end()) return "OK";
				session_.removeWatchpoint(it->second);
				watchpoints_.erase(it);
				return "OK";
			}
		}
		catch(const DebugError&) { return error(E_POINT); }
		return "";
	}

	std::string GdbStub::monitor(const std::string& command)
	{
		// gdb's `monitor <command>`: what a test or a launch configuration needs that the protocol has no packet for.
		std::istringstream in(command);
		std::string verb;
		in >> verb;
		std::ostringstream out;
		try
		{
			if(verb == "frame")
				out << "frame " << session_.frame() << (session_.inFrame() ? ", held inside it" : ", between frames") << "\n";
			else if(verb == "run-to")
			{
				// Runs until `frame` frames have run since the power-on, between two frames, as long as nothing stops
				// it. gdb isn't told of a stop here: delete the breakpoints first, or read the answer. Nor that the
				// machine ran: the protocol tells gdb of a run only by a stop reply, so it keeps the registers it read
				// before until `maint flush register-cache`.
				long long target = -1;
				in >> target;
				if(target < 0) { out << "run-to <frame>: the frame to end between\n"; return hexText(out.str()); }
				// A frame at a time, so the progress goes out while it runs (Session::run returns only at its end).
				Stop stop;
				auto said = std::chrono::steady_clock::now();
				while(session_.frame() < target || session_.inFrame())
				{
					stop = session_.run(1);
					if(stop.kind != StopKind::Frames) break;
					const auto now = std::chrono::steady_clock::now();
					if(output && now - said >= PROGRESS_EVERY)
					{
						said = now;
						output("O" + hexText("frame " + std::to_string(session_.frame()) + "\n"));
					}
				}
				out << "frame " << session_.frame() << ", " << stopKindName(stop.kind) << "\n";
			}
			else if(verb == "hash")
			{
				// The frame composed as --png composes it and the whole machine's state, each FNV-1a 32: two runs that
				// end in the same machine give the same two numbers. Between frames only.
				const Screenshot shot = screenshot();
				const std::vector<uint8_t> state = session_.saveState();
				char line[96];
				std::snprintf(line, sizeof line, "frame %lld png %08x state %08x\n", static_cast<long long>(session_.frame()),
					fnv1a(shot.png), fnv1a(state));
				out << line;
			}
			else
				out << "monitor commands: frame; run-to <frame> (between frames, unstopped by gdb; then maint flush register-cache); "
					"hash (png and state FNV-1a)\n";
		}
		catch(const DebugError& e) { out << "error: " << e.what() << "\n"; }
		return hexText(out.str());
	}

	std::string GdbStub::handle(const std::string& payload, const std::function<bool()>& interrupted)
	{
		if(payload.empty()) return "";
		const char kind = payload[0];
		const std::string args = payload.substr(1);
		switch(kind)
		{
		case '?':
			return lastReply_;
		case 'g':
		{
			try
			{
				const std::vector<uint64_t> values = readRegisterFile(threadProcessor(registerThread_));
				std::string r;
				for(size_t i = 0; i < SH2_GDB_REGISTERS && i < values.size(); i++) r += hex32(static_cast<uint32_t>(values[i]));
				return r;
			}
			catch(const DebugError&) { return error(E_REGISTERS); }
		}
		case 'G':
		{
			// Writes only the registers that change: a write breaks determinism against a run without it (writesMade),
			// and gdb's G sends back the ones it didn't touch too.
			std::vector<uint8_t> bytes;
			if(!parseHexBytes(args, 0, SH2_GDB_REGISTERS * 4, bytes)) return error(E_ARGS);
			try
			{
				const Processor p = threadProcessor(registerThread_);
				const std::vector<uint64_t> values = readRegisterFile(p);
				for(size_t i = 0; i < SH2_GDB_REGISTERS; i++)
				{
					const uint32_t v = static_cast<uint32_t>(bytes[i * 4]) << 24 | static_cast<uint32_t>(bytes[i * 4 + 1]) << 16 |
						static_cast<uint32_t>(bytes[i * 4 + 2]) << 8 | bytes[i * 4 + 3];
					if(v != values[i]) writeRegister(p, i, v);
				}
				return "OK";
			}
			catch(const DebugError&) { return error(E_REGISTERS); }
		}
		case 'p':
		{
			size_t at = 0;
			uint64_t n;
			if(!parseHex(args, at, n)) return error(E_ARGS);
			if(n >= SH2_GDB_REGISTERS) return error(E_REGISTERS);
			try { return hex32(static_cast<uint32_t>(readRegisterFile(threadProcessor(registerThread_))[n])); }
			catch(const DebugError&) { return error(E_REGISTERS); }
		}
		case 'P':
		{
			size_t at = 0;
			uint64_t n;
			std::vector<uint8_t> bytes;
			if(!parseHex(args, at, n) || at >= args.size() || args[at++] != '=' || !parseHexBytes(args, at, 4, bytes)) return error(E_ARGS);
			if(n >= SH2_GDB_REGISTERS) return error(E_REGISTERS);
			const uint32_t v = static_cast<uint32_t>(bytes[0]) << 24 | static_cast<uint32_t>(bytes[1]) << 16 | static_cast<uint32_t>(bytes[2]) << 8 | bytes[3];
			try
			{
				const Processor p = threadProcessor(registerThread_);
				if(readRegisterFile(p)[n] != v) writeRegister(p, static_cast<size_t>(n), v);
				return "OK";
			}
			catch(const DebugError&) { return error(E_REGISTERS); }
		}
		case 'm':
		{
			size_t at = 0;
			uint64_t address, length;
			if(!parseHex(args, at, address) || at >= args.size() || args[at++] != ',' || !parseHex(args, at, length) || address > 0xFFFFFFFFu)
				return error(E_ARGS);
			if(length > MAX_MEMORY) length = MAX_MEMORY;
			// The core's read changes nothing (#166), and the thread's SH-2 is the one whose own areas it reads.
			try
			{
				const Cpu cpu = registerThread_ == GDB_THREAD_SLAVE ? Cpu::Slave : Cpu::Master;
				const std::vector<uint8_t> bytes = readMemory(static_cast<uint32_t>(address), static_cast<size_t>(length), cpu);
				return hexBytes(bytes.data(), bytes.size());
			}
			catch(const DebugError&) { return error(E_MEMORY); }
		}
		case 'M':
		case 'X':
		{
			size_t at = 0;
			uint64_t address, length;
			if(!parseHex(args, at, address) || at >= args.size() || args[at++] != ',' || !parseHex(args, at, length) ||
				at >= args.size() || args[at++] != ':' || address > 0xFFFFFFFFu || length > PACKET_SIZE)
				return error(E_ARGS);
			std::vector<uint8_t> bytes;
			if(kind == 'M')
			{
				if(!parseHexBytes(args, at, static_cast<size_t>(length), bytes)) return error(E_ARGS);
			}
			else
			{
				// X's data is binary, '}' escaping the next byte xor 0x20.
				for(; at < args.size(); at++)
				{
					if(args[at] == '}' && at + 1 < args.size()) bytes.push_back(static_cast<uint8_t>(args[++at] ^ 0x20));
					else bytes.push_back(static_cast<uint8_t>(args[at]));
				}
				if(bytes.size() != length) return error(E_ARGS);
			}
			if(bytes.empty()) return "OK";      // gdb's probe of X support
			try { writeMemory(static_cast<uint32_t>(address), bytes); return "OK"; }
			catch(const DebugError&) { return error(E_MEMORY); }
		}
		case 'c':
		case 's':
		{
			// c [address] / s [address]: resume at that address, which is the PC written first.
			if(!args.empty())
			{
				size_t at = 0;
				uint64_t address;
				if(!parseHex(args, at, address) || address > 0xFFFFFFFFu) return error(E_ARGS);
				try { writeRegister(threadProcessor(resumeThread_), 16, address); }
				catch(const DebugError&) { return error(E_REGISTERS); }
			}
			return resume(kind == 's', 0, interrupted);
		}
		case 'H':
		{
			// Hg<thread> / Hc<thread>: 0 and -1 keep the thread as it is (either serves "any").
			if(args.size() < 2) return error(E_ARGS);
			int thread;
			if(!parseThread(args, 1, thread)) return error(E_ARGS);
			if(thread > GDB_THREAD_SLAVE) return error(E_THREAD);
			if(thread > 0) (args[0] == 'g' ? registerThread_ : resumeThread_) = thread;
			return "OK";
		}
		case 'T':
		{
			int thread;
			if(!parseThread(args, 0, thread)) return error(E_ARGS);
			return thread == GDB_THREAD_MASTER || thread == GDB_THREAD_SLAVE ? "OK" : error(E_THREAD);
		}
		case 'Z':
		case 'z':
			return point(kind == 'Z', args);
		case 'D':
			finished_ = true;
			return "OK";
		case 'k':
			finished_ = true;
			return "";
		case 'v':
		{
			if(payload == "vCont?") return "vCont;c;C;s;S";
			if(payload.compare(0, 6, "vCont;") == 0)
			{
				// vCont;<action>[:<thread>]...: the first step action names the SH-2 that steps; with none, both
				// continue. A signal to deliver (C and S) is dropped: the SH-2 has none to take.
				size_t at = 6;
				while(at <= payload.size())
				{
					size_t end = payload.find(';', at);
					if(end == std::string::npos) end = payload.size();
					const std::string action = payload.substr(at, end - at);
					if(!action.empty() && (action[0] == 's' || action[0] == 'S'))
					{
						int thread = 0;
						const size_t colon = action.find(':');
						if(colon != std::string::npos && !parseThread(action, colon + 1, thread)) return error(E_ARGS);
						return resume(true, thread, interrupted);
					}
					at = end + 1;
				}
				return resume(false, 0, interrupted);
			}
			if(payload == "vMustReplyEmpty") return "";
			return "";
		}
		case 'q':
		{
			if(payload.compare(0, 10, "qSupported") == 0)
				return "PacketSize=" + hexNumber(PACKET_SIZE) + ";qXfer:features:read+;QStartNoAckMode+;vContSupported+";
			if(payload == "qAttached") return "1";      // the machine runs on when gdb goes: detach, not kill
			if(payload == "qC") return "QC" + hexNumber(registerThread_);
			if(payload == "qfThreadInfo") return "m" + hexNumber(GDB_THREAD_MASTER) + "," + hexNumber(GDB_THREAD_SLAVE);
			if(payload == "qsThreadInfo") return "l";
			if(payload.compare(0, 17, "qThreadExtraInfo,") == 0)
			{
				int thread;
				if(!parseThread(payload, 17, thread)) return error(E_ARGS);
				std::string text = thread == GDB_THREAD_SLAVE ? "slave SH-2" : "master SH-2";
				try
				{
					// The slave runs only once SMPC's SSHON started it (ST-169-R1, Table 2.1).
					if(thread == GDB_THREAD_SLAVE && !readRegisters(Cpu::Slave).running) text += ", off";
				}
				catch(const DebugError&) {}
				return hexText(text);
			}
			if(payload.compare(0, 31, "qXfer:features:read:target.xml:") == 0)
			{
				size_t at = 31;
				uint64_t offset, length;
				if(!parseHex(payload, at, offset) || at >= payload.size() || payload[at++] != ',' || !parseHex(payload, at, length))
					return error(E_ARGS);
				const std::string xml = TARGET_XML;
				if(offset >= xml.size()) return "l";
				const std::string part = xml.substr(static_cast<size_t>(offset), static_cast<size_t>(length));
				return (offset + part.size() >= xml.size() ? "l" : "m") + part;
			}
			if(payload.compare(0, 6, "qRcmd,") == 0)
			{
				std::vector<uint8_t> bytes;
				if((payload.size() - 6) % 2 || !parseHexBytes(payload, 6, (payload.size() - 6) / 2, bytes)) return error(E_ARGS);
				return monitor(std::string(bytes.begin(), bytes.end()));
			}
			if(payload.compare(0, 8, "qSymbol:") == 0) return "OK";
			return "";
		}
		case 'Q':
			if(payload == "QStartNoAckMode") { noAck_ = true; return "OK"; }
			return "";
		default:
			return "";
		}
	}

	namespace
	{
		// A reply on the wire: $<payload>#<checksum>, with '#', '$', '}' and '*' escaped ('}' then the byte xor 0x20)
		// so a binary or text reply can't end the packet early or read as run-length encoding.
		std::string frame(const std::string& payload)
		{
			std::string body;
			for(char c : payload)
			{
				if(c == '#' || c == '$' || c == '}' || c == '*') { body += '}'; body += static_cast<char>(c ^ 0x20); }
				else body += c;
			}
			uint8_t sum = 0;
			for(char c : body) sum = static_cast<uint8_t>(sum + static_cast<uint8_t>(c));
			std::string out = "$" + body + "#";
			out += HEX[sum >> 4];
			out += HEX[sum & 15];
			return out;
		}
	}

	int serveGdb(Session& session, const std::string& host, uint16_t port, std::ostream& log)
	{
		GdbSocket socket;
		if(!socket.listen(host, port)) { log << "GDB: can't listen on " << host << ":" << port << ": " << socket.error() << std::endl; return 2; }
		log << "GDB: listening on " << host << ":" << socket.port() << std::endl;
		if(!socket.accept()) { log << "GDB: " << socket.error() << std::endl; return 2; }
		log << "GDB: client connected" << std::endl;

		GdbStub stub(session);
		stub.output = [&](const std::string& payload) { socket.send(frame(payload)); };
		std::string in;             // bytes received and not yet taken
		std::string lastSent;       // what a '-' asks to be sent again
		bool interruptSeen = false;
		// Asked between frames of a continue: takes a Ctrl-C (0x03) out of what came, leaving any packet for later.
		auto interrupted = [&]() -> bool {
			if(interruptSeen) { interruptSeen = false; return true; }
			if(socket.receive(in, 0) < 0) return true;      // the client went: stop, the loop below sees it
			const size_t at = in.find('\x03');
			if(at == std::string::npos) return false;
			in.erase(at, 1);
			return true;
		};
		for(;;)
		{
			// Take what is whole in the buffer: acks, Ctrl-Cs, packets.
			size_t start = 0;
			bool progressed = true;
			while(progressed && !stub.finished())
			{
				progressed = false;
				while(start < in.size() && in[start] != '$')
				{
					if(in[start] == '-' && !lastSent.empty()) socket.send(lastSent);
					// A Ctrl-C while the machine is stopped: gdb waits for a stop reply, which is where it is.
					else if(in[start] == '\x03') { lastSent = frame(stub.stopReply()); socket.send(lastSent); }
					start++;
				}
				if(start >= in.size()) break;
				const size_t hash = in.find('#', start);
				if(hash == std::string::npos || hash + 2 >= in.size()) break;
				const std::string payload = in.substr(start + 1, hash - start - 1);
				uint8_t sum = 0;
				for(char c : payload) sum = static_cast<uint8_t>(sum + static_cast<uint8_t>(c));
				const int hi = nibble(in[hash + 1]), lo = nibble(in[hash + 2]);
				start = hash + 3;
				progressed = true;
				if(!stub.noAck())
				{
					if(hi < 0 || lo < 0 || sum != static_cast<uint8_t>(hi << 4 | lo)) { socket.send("-"); continue; }
					socket.send("+");
				}
				in.erase(0, start);
				start = 0;
				const std::string reply = stub.handle(payload, interrupted);
				if(payload == "k") break;
				lastSent = frame(reply);
				if(!socket.send(lastSent)) { log << "GDB: client gone: " << socket.error() << std::endl; return 0; }
			}
			in.erase(0, start);
			if(stub.finished()) { log << "GDB: client ended the session" << std::endl; return 0; }
			if(socket.receive(in, -1) < 0) { log << "GDB: client gone: " << socket.error() << std::endl; return 0; }
		}
	}
}
}
