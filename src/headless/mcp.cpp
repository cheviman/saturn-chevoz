/**
 *    Name:         mcp.cpp
 *    Description:  The MCP face of the debugging contract (#7): chevoz_headless --mcp speaks the Model Context
 *                  Protocol over stdio, its tools the calls of debug/debugger.h.
 *    Version:      0.3.5
 *    Created:      04-12-2026
 *    Modified:     12-12-2026 (0.2.0: #164, step what, write_register, breakpoints and watchpoints, input, save_state and
 *                  load_state; 0.3.0: #6, step_back, history and run's frame hashes; 0.3.1, 21-12-2026: #266, load_state reads its
 *                  file in one go; 0.3.2, 21-12-2026: #291, add_breakpoint by symbol or file:line, read_memory by symbol; 0.3.3,
 *                  21-12-2026: #265, run_back_to_write; 0.3.4, 21-12-2026: #303, an ELF given with a disc; 0.3.5, 21-12-2026: #295, load's cart ar)
 *    Author:       Sebastian Toyos
 */
#include "headless/mcp.h"

#include "debug/debugger.h"
#include "debug/proposal.h"
#include "debug/symbols.h"
#include "machine/json.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <climits>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <mutex>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

namespace saturn
{
namespace
{
	// JSON-RPC 2.0 error codes (specification, section 5.1).
	constexpr int kParseError = -32700;
	constexpr int kInvalidRequest = -32600;
	constexpr int kMethodNotFound = -32601;
	constexpr int kInvalidParams = -32602;

	// The protocol versions MCP has published; a client that names one we don't know gets the latest we serve.
	constexpr const char* kProtocolVersions[] = { "2024-11-05", "2025-03-26", "2025-06-18", "2025-11-25" };
	constexpr const char* kDefaultProtocolVersion = "2025-06-18";
	constexpr const char* kServerName = "saturn-emu";
	constexpr const char* kServerVersion = "0.1.0";

	// Ten minutes of NTSC frames (60 per second), so a single run call ends.
	constexpr int64_t kMaxRunFrames = 36000;
	// 64 KiB, so an answer stays a size a model can read.
	constexpr size_t kMaxReadBytes = 65536;
	// run's hashes: a minute of frames, about 60 bytes of answer each.
	constexpr int64_t kMaxHashedFrames = 3600;
	// The history a server starts with (#6): a state every second of NTSC frames, 32 of them. A step back runs at
	// most 59 frames from one (0.5 s on Sonic R), and 32 deflated states hold about 60 MB on Sonic R and Daytona USA
	// (docs/decisions.md).
	constexpr int64_t kHistoryInterval = 60;
	constexpr int64_t kHistoryKeep = 32;
	// history's most states: over an hour back at 60 frames apart, about 8 GB on those games.
	constexpr int64_t kMaxHistoryKeep = 4096;

	// The base64 alphabet, standard form with = padding.
	const std::array<char, 64> kBase64Alphabet = {
		'A','B','C','D','E','F','G','H','I','J','K','L','M','N','O','P',
		'Q','R','S','T','U','V','W','X','Y','Z','a','b','c','d','e','f',
		'g','h','i','j','k','l','m','n','o','p','q','r','s','t','u','v',
		'w','x','y','z','0','1','2','3','4','5','6','7','8','9','+','/'
	};

	std::string base64Encode(const std::vector<uint8_t>& bytes)
	{
		std::string out;
		out.reserve((bytes.size() + 2) / 3 * 4);
		for (size_t i = 0; i < bytes.size(); i += 3)
		{
			uint32_t n = bytes[i];
			n = (n << 8) | (i + 1 < bytes.size() ? bytes[i + 1] : 0);
			n = (n << 8) | (i + 2 < bytes.size() ? bytes[i + 2] : 0);
			out += kBase64Alphabet[(n >> 18) & 0x3F];
			out += kBase64Alphabet[(n >> 12) & 0x3F];
			out += (i + 1 < bytes.size()) ? kBase64Alphabet[(n >> 6) & 0x3F] : '=';
			out += (i + 2 < bytes.size()) ? kBase64Alphabet[n & 0x3F] : '=';
		}
		return out;
	}

	std::string hexAddress(uint32_t address)
	{
		char buf[9];
		std::snprintf(buf, sizeof buf, "%08X", address);
		return std::string(buf);
	}

	std::string hexRegister(uint32_t value)
	{
		char buf[9];
		std::snprintf(buf, sizeof buf, "%08X", value);
		return std::string(buf);
	}

	std::string hexLower(const std::vector<uint8_t>& bytes)
	{
		static const char* digits = "0123456789abcdef";
		std::string out;
		out.reserve(bytes.size() * 2);
		for (uint8_t b : bytes)
		{
			out += digits[b >> 4];
			out += digits[b & 0xF];
		}
		return out;
	}

	bool isHexDigit(char c)
	{
		return std::isxdigit(static_cast<unsigned char>(c)) != 0;
	}

	// The SH-2's addresses are 32 bits: 8 hex digits.
	constexpr size_t kAddressDigits = 8;
	constexpr double kAddressMax = 4294967295.0;

	// Parses an address argument: a string of hex digits with optional "0x" prefix, or a non-negative integer.
	// Returns false and sets `err` when it fails.
	bool parseAddress(const Json& arg, const std::string& name, uint32_t& out, std::string& err)
	{
		if (arg.type == Json::STRING)
		{
			std::string s = arg.s;
			if (s.size() >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
				s = s.substr(2);
			if (s.empty() || s.size() > kAddressDigits || !std::all_of(s.begin(), s.end(), isHexDigit))
			{
				err = name + ": not a hex address of up to 8 digits";
				return false;
			}
			out = static_cast<uint32_t>(std::stoul(s, nullptr, 16));
			return true;
		}
		if (arg.type == Json::NUMBER)
		{
			if (!(arg.n >= 0.0 && arg.n <= kAddressMax) || arg.n != static_cast<double>(static_cast<uint32_t>(arg.n)))
			{
				err = name + ": not a 32-bit address";
				return false;
			}
			out = static_cast<uint32_t>(arg.n);
			return true;
		}
		err = name + ": expected a hex string or integer";
		return false;
	}

	// Past any argument's range, and exact in a double (2^53).
	constexpr double kIntegerMax = 9007199254740992.0;

	// Parses a non-negative integer argument, checking it is a whole number.
	bool parseInt(const Json& arg, const std::string& name, int64_t& out, std::string& err)
	{
		if (arg.type != Json::NUMBER)
		{
			err = name + ": expected a number";
			return false;
		}
		// The range first: converting a double past int64's is undefined.
		if (!(arg.n >= 0.0 && arg.n <= kIntegerMax) || arg.n != static_cast<double>(static_cast<int64_t>(arg.n)))
		{
			err = name + ": not a whole number";
			return false;
		}
		out = static_cast<int64_t>(arg.n);
		return true;
	}

	// ---------------------------------------------------------------------------------------------------------------
	// #164: steps, breakpoints and watchpoints, every processor's registers, input and save states.
	// ---------------------------------------------------------------------------------------------------------------

	// A register's value in hex, as many digits as its bits take.
	std::string hexBits(uint64_t value, int bits)
	{
		const int digits = (bits + 3) / 4;
		char buf[17];
		std::snprintf(buf, sizeof buf, "%0*llX", digits, static_cast<unsigned long long>(value));
		return std::string(buf);
	}

	Json stopObject(const debug::Stop& stop)
	{
		Json out = saturn::jsonObject({
			{ "kind", saturn::jsonString(debug::stopKindName(stop.kind)) },
			{ "in_frame", saturn::jsonBool(stop.inFrame) }
		});
		switch (stop.kind)
		{
			case debug::StopKind::Step:
			case debug::StopKind::Breakpoint:
			case debug::StopKind::Watchpoint:
				out.members.push_back({ "processor", saturn::jsonString(debug::processorName(stop.processor)) });
				out.members.push_back({ "pc", saturn::jsonString(hexAddress(stop.pc)) });
				break;
			default:
				break;
		}
		if (stop.kind == debug::StopKind::Breakpoint || stop.kind == debug::StopKind::Watchpoint)
			out.members.push_back({ "id", saturn::jsonNumber(static_cast<double>(stop.id)) });
		if (stop.kind == debug::StopKind::Watchpoint)
		{
			out.members.push_back({ "address", saturn::jsonString(hexAddress(stop.address)) });
			out.members.push_back({ "size", saturn::jsonNumber(static_cast<double>(stop.size)) });
			out.members.push_back({ "access", saturn::jsonString(stop.write ? "write" : "read") });
			if (stop.write)
				out.members.push_back({ "value", saturn::jsonString(hexBits(stop.value, static_cast<int>(stop.size) * 8)) });
		}
		if (stop.kind == debug::StopKind::Line)
			out.members.push_back({ "line", saturn::jsonNumber(static_cast<double>(stop.line)) });
		return out;
	}

	Json statusObject(const debug::Session& session)
	{
		Json disc = saturn::jsonObject({
			{ "title", saturn::jsonString(session.disc().title) },
			{ "product", saturn::jsonString(session.disc().product) },
			{ "cartridge", saturn::jsonString(session.disc().cartridge) }
		});
		return saturn::jsonObject({
			{ "loaded", saturn::jsonBool(session.loaded()) },
			{ "paused", saturn::jsonBool(session.paused()) },
			{ "frame", saturn::jsonNumber(static_cast<double>(session.frame())) },
			{ "disc", disc },
			{ "writes", saturn::jsonNumber(static_cast<double>(debug::writesMade())) },
			{ "fault", saturn::jsonString(session.fault()) },
			{ "in_frame", saturn::jsonBool(session.inFrame()) },
			{ "stop", stopObject(session.lastStop()) }
		});
	}

	Json registersObject(const debug::Registers& reg)
	{
		Json r = saturn::jsonArray();
		for (int i = 0; i < 16; i++)
			r.items.push_back(saturn::jsonString(hexRegister(reg.r[i])));
		return saturn::jsonObject({
			{ "r", r },
			{ "pc", saturn::jsonString(hexRegister(reg.pc)) },
			{ "pr", saturn::jsonString(hexRegister(reg.pr)) },
			{ "gbr", saturn::jsonString(hexRegister(reg.gbr)) },
			{ "vbr", saturn::jsonString(hexRegister(reg.vbr)) },
			{ "sr", saturn::jsonString(hexRegister(reg.sr)) },
			{ "mach", saturn::jsonString(hexRegister(reg.mach)) },
			{ "macl", saturn::jsonString(hexRegister(reg.macl)) },
			{ "cycles", saturn::jsonNumber(static_cast<double>(reg.cycles)) },
			{ "running", saturn::jsonBool(reg.running) },
			{ "halted", saturn::jsonBool(reg.halted) },
			{ "sleeping", saturn::jsonBool(reg.sleeping) }
		});
	}

	Json toolError(const std::string& reason)
	{
		Json content = saturn::jsonObject({
			{ "type", saturn::jsonString("text") },
			{ "text", saturn::jsonString(reason) }
		});
		return saturn::jsonObject({
			{ "content", saturn::jsonArray({ content }) },
			{ "isError", saturn::jsonBool(true) }
		});
	}

	Json toolOk(const std::string& text)
	{
		Json content = saturn::jsonObject({
			{ "type", saturn::jsonString("text") },
			{ "text", saturn::jsonString(text) }
		});
		return saturn::jsonObject({
			{ "content", saturn::jsonArray({ content }) },
			{ "isError", saturn::jsonBool(false) }
		});
	}

	Json rpcError(const Json& id, int code, const std::string& message)
	{
		return saturn::jsonObject({
			{ "jsonrpc", saturn::jsonString("2.0") },
			{ "id", id },
			{ "error", saturn::jsonObject({
				{ "code", saturn::jsonNumber(static_cast<double>(code)) },
				{ "message", saturn::jsonString(message) }
			}) }
		});
	}

	Json rpcResult(const Json& id, const Json& result)
	{
		return saturn::jsonObject({
			{ "jsonrpc", saturn::jsonString("2.0") },
			{ "id", id },
			{ "result", result }
		});
	}

	Json toolLoad(debug::Session& session, const Json& args, const std::string& defaultBios, const std::string& defaultCart)
	{
		debug::LoadOptions opts;
		opts.bios = defaultBios;
		opts.cart = defaultCart;
		if (const Json* p = saturn::jsonMember(args, "bios"))
		{
			if (p->type != Json::STRING)
				return toolError("load: bios must be a string");
			opts.bios = p->s;
		}
		if (const Json* p = saturn::jsonMember(args, "disc"))
		{
			if (p->type != Json::STRING)
				return toolError("load: disc must be a string");
			opts.disc = p->s;
		}
		if (const Json* p = saturn::jsonMember(args, "cart"))
		{
			if (p->type != Json::STRING)
				return toolError("load: cart must be a string");
			opts.cart = p->s;
		}
		if (const Json* p = saturn::jsonMember(args, "ip"))
		{
			if (p->type != Json::STRING)
				return toolError("load: ip must be a string");
			opts.ip = p->s;
		}
		if (const Json* p = saturn::jsonMember(args, "address"))
		{
			std::string err;
			if (!parseAddress(*p, "address", opts.address, err))
				return toolError("load: " + err);
			opts.hasAddress = true;
		}
		try
		{
			session.load(opts);
			return toolOk(saturn::writeJson(statusObject(session)));
		}
		catch (const std::exception& e)
		{
			return toolError(std::string("load: ") + e.what());
		}
	}

	Json toolStatus(const debug::Session& session)
	{
		return toolOk(saturn::writeJson(statusObject(session)));
	}

	Json toolRun(debug::Session& session, const Json& args)
	{
		const Json* p = saturn::jsonMember(args, "frames");
		if (!p)
			return toolError("run: missing frames");
		int64_t frames;
		std::string err;
		if (!parseInt(*p, "frames", frames, err))
			return toolError("run: " + err);
		if (frames < 1 || frames > kMaxRunFrames)
			return toolError("run: frames must be between 1 and " + std::to_string(kMaxRunFrames));
		bool hashes = false;
		if (const Json* ph = saturn::jsonMember(args, "hashes"))
		{
			if (ph->type != Json::BOOL)
				return toolError("run: hashes must be true or false");
			hashes = ph->b;
		}
		if (hashes && frames > kMaxHashedFrames)
			return toolError("run: with hashes, frames must be between 1 and " + std::to_string(kMaxHashedFrames));
		try
		{
			if (!hashes)
			{
				session.run(frames);
				return toolOk(saturn::writeJson(statusObject(session)));
			}
			// #6: a frame at a time, each hashed at its end; a stop inside a frame ends the list there.
			Json list = saturn::jsonArray();
			for (int64_t i = 0; i < frames; i++)
			{
				const debug::Stop stop = session.run(1);
				if (stop.inFrame)
					break;
				const debug::FrameHash h = debug::frameHash();
				list.items.push_back(saturn::jsonObject({
					{ "frame", saturn::jsonNumber(static_cast<double>(h.frame)) },
					{ "picture", saturn::jsonString(hexBits(h.picture, 32)) },
					{ "size", saturn::jsonString(std::to_string(h.width) + "x" + std::to_string(h.height)) },
					{ "state", saturn::jsonString(hexBits(h.state, 32)) }
				}));
			}
			Json out = statusObject(session);
			out.members.push_back({ "hashes", list });
			return toolOk(saturn::writeJson(out));
		}
		catch (const std::exception& e)
		{
			return toolError(std::string("run: ") + e.what());
		}
	}

	Json toolResume(debug::Session& session)
	{
		try
		{
			session.resume();
			return toolOk(saturn::writeJson(statusObject(session)));
		}
		catch (const std::exception& e)
		{
			return toolError(std::string("resume: ") + e.what());
		}
	}

	Json toolPause(debug::Session& session)
	{
		try
		{
			session.pause();
			return toolOk(saturn::writeJson(statusObject(session)));
		}
		catch (const std::exception& e)
		{
			return toolError(std::string("pause: ") + e.what());
		}
	}

	Json toolMemoryMap()
	{
		auto regions = debug::memoryMap();
		Json arr = saturn::jsonArray();
		for (const auto& r : regions)
		{
			arr.items.push_back(saturn::jsonObject({
				{ "name", saturn::jsonString(r.name) },
				{ "start", saturn::jsonString(hexAddress(r.start)) },
				{ "size", saturn::jsonNumber(static_cast<double>(r.size)) },
				{ "writable", saturn::jsonBool(r.writable) },
				{ "registers", saturn::jsonBool(r.registers) },
				{ "perCpu", saturn::jsonBool(r.perCpu) }
			}));
		}
		return toolOk(saturn::writeJson(saturn::jsonObject({ { "regions", arr } })));
	}

	// The symbols of the ELF a call names in `elf`, or else of the program load put in (#291), checked against what load
	// put in the machine every time: an ELF rebuilt since, or another program's, is refused. The last one read is kept
	// and read again only when its file's time or size changes (a file rewritten at the same size within the file
	// system's time resolution is not seen). Throws DebugError with the reason.
	const debug::Symbols& symbolsFor(const debug::Session& session, const Json& args)
	{
		static std::unique_ptr<debug::Symbols> kept;
		static std::filesystem::file_time_type keptTime;
		static uintmax_t keptSize = 0;
		if (!session.loaded())
			throw debug::DebugError("nothing loaded");
		std::string file = session.loadedProgramFile();
		if (const Json* pe = saturn::jsonMember(args, "elf"))
		{
			if (pe->type != Json::STRING || pe->s.empty())
				throw debug::DebugError("elf must be a path");
			file = pe->s;
		}
		if (file.empty())
			throw debug::DebugError("no ELF: load's disc was not one, so `elf` names the ELF of what was loaded (with a disc, its 1st-read file's, #303)");
		const std::filesystem::path path = std::filesystem::u8path(file);
		std::error_code ec;
		const std::filesystem::file_time_type time = std::filesystem::last_write_time(path, ec);
		const uintmax_t size = ec ? 0 : std::filesystem::file_size(path, ec);
		if (ec)
			throw debug::DebugError("can't read " + file);
		if (!kept || kept->file() != path || keptTime != time || keptSize != size)
		{
			kept.reset();
			kept = std::make_unique<debug::Symbols>(path);
			keptTime = time;
			keptSize = size;
		}
		kept->checkLoaded(session.loadedBios(), session.loadedProgram());
		return *kept;
	}

	Json toolReadMemory(const Json& args, const debug::Session& session)
	{
		const Json* pa = saturn::jsonMember(args, "address");
		const Json* ps = saturn::jsonMember(args, "symbol");
		const Json* pl = saturn::jsonMember(args, "length");
		if (!pa == !ps)
			return toolError("read_memory: give address or symbol, one of them");
		if (!pl && !ps)
			return toolError("read_memory: missing length");
		uint32_t address = 0;
		int64_t length = 0;
		std::string err;
		// A symbol (#291): its address, and its size when no length is given.
		debug::Symbols::Symbol symbol;
		if (ps)
		{
			if (ps->type != Json::STRING || ps->s.empty())
				return toolError("read_memory: symbol must be a name");
			try { symbol = symbolsFor(session, args).symbol(ps->s); }
			catch (const std::exception& e) { return toolError(std::string("read_memory: ") + e.what()); }
			address = symbol.address;
			length = symbol.size;
			if (!pl && length == 0)
				return toolError("read_memory: " + symbol.name + " has no size in the ELF: give a length");
		}
		else if (!parseAddress(*pa, "address", address, err))
			return toolError("read_memory: " + err);
		if (pl && !parseInt(*pl, "length", length, err))
			return toolError("read_memory: " + err);
		if (length < 1 || length > static_cast<int64_t>(kMaxReadBytes))
			return toolError("read_memory: length must be between 1 and " + std::to_string(kMaxReadBytes));
		debug::Cpu which = debug::Cpu::Master;
		if(const Json* pc = saturn::jsonMember(args, "cpu"))
		{
			if(pc->type != Json::STRING || (pc->s != "master" && pc->s != "slave"))
				return toolError("read_memory: cpu must be \"master\" or \"slave\"");
			if(pc->s == "slave") which = debug::Cpu::Slave;
		}
		try
		{
			auto bytes = debug::readMemory(address, static_cast<size_t>(length), which);
			Json out = saturn::jsonObject({
				{ "address", saturn::jsonString(hexAddress(address)) },
				{ "length", saturn::jsonNumber(static_cast<double>(length)) },
				{ "frame", saturn::jsonNumber(static_cast<double>(session.frame())) },
				{ "hex", saturn::jsonString(hexLower(bytes)) }
			});
			if (ps)
				out.members.push_back({ "symbol", saturn::jsonString(symbol.name) });
			return toolOk(saturn::writeJson(out));
		}
		catch (const std::exception& e)
		{
			return toolError(std::string("read_memory: ") + e.what());
		}
	}

	Json toolWriteMemory(const Json& args)
	{
		const Json* pa = saturn::jsonMember(args, "address");
		const Json* ph = saturn::jsonMember(args, "hex");
		if (!pa)
			return toolError("write_memory: missing address");
		if (!ph)
			return toolError("write_memory: missing hex");
		if (ph->type != Json::STRING)
			return toolError("write_memory: hex must be a string");
		uint32_t address;
		std::string err;
		if (!parseAddress(*pa, "address", address, err))
			return toolError("write_memory: " + err);
		const std::string& hex = ph->s;
		if (hex.size() < 2 || hex.size() % 2 != 0)
			return toolError("write_memory: hex must be an even count of digits, at least 2");
		for (char c : hex)
		{
			if (!isHexDigit(c))
				return toolError("write_memory: hex contains a non-hex digit");
		}
		std::vector<uint8_t> bytes;
		bytes.reserve(hex.size() / 2);
		for (size_t i = 0; i < hex.size(); i += 2)
		{
			int hi = (hex[i] >= 'a') ? (hex[i] - 'a' + 10) : (hex[i] >= 'A') ? (hex[i] - 'A' + 10) : (hex[i] - '0');
			int lo = (hex[i + 1] >= 'a') ? (hex[i + 1] - 'a' + 10) : (hex[i + 1] >= 'A') ? (hex[i + 1] - 'A' + 10) : (hex[i + 1] - '0');
			bytes.push_back(static_cast<uint8_t>((hi << 4) | lo));
		}
		try
		{
			debug::writeMemory(address, bytes);
			return toolOk(saturn::writeJson(saturn::jsonObject({
				{ "address", saturn::jsonString(hexAddress(address)) },
				{ "length", saturn::jsonNumber(static_cast<double>(bytes.size())) },
				{ "writes", saturn::jsonNumber(static_cast<double>(debug::writesMade())) },
				{ "note", saturn::jsonString("a write breaks determinism against a run recorded without it") }
			})));
		}
		catch (const std::exception& e)
		{
			return toolError(std::string("write_memory: ") + e.what());
		}
	}

	Json toolRegisterFile(const Json& args);   // the 68000's and the DSP's (#164), below

	Json toolRegisters(const Json& args)
	{
		const Json* pc = saturn::jsonMember(args, "cpu");
		std::string which = "both";
		if (pc)
		{
			if (pc->type != Json::STRING)
				return toolError("registers: cpu must be a string");
			which = pc->s;
		}
		if (which == "m68k" || which == "scu-dsp")
			return toolRegisterFile(args);
		if (which != "master" && which != "slave" && which != "both")
			return toolError("registers: cpu must be \"master\", \"slave\", \"both\", \"m68k\" or \"scu-dsp\"");
		try
		{
			Json result = saturn::jsonObject();
			if (which == "master" || which == "both")
				result.members.push_back({ "master", registersObject(debug::readRegisters(debug::Cpu::Master)) });
			if (which == "slave" || which == "both")
				result.members.push_back({ "slave", registersObject(debug::readRegisters(debug::Cpu::Slave)) });
			return toolOk(saturn::writeJson(result));
		}
		catch (const std::exception& e)
		{
			return toolError(std::string("registers: ") + e.what());
		}
	}

	Json toolScreenshot(const Json& args, const debug::Session& session)
	{
		const Json* pf = saturn::jsonMember(args, "file");
		std::string file;
		if (pf)
		{
			if (pf->type != Json::STRING)
				return toolError("screenshot: file must be a string");
			file = pf->s;
		}
		// The path comes from a client, which may have the tool allowed without asking: only a new .png, so a shot never
		// replaces a file.
		if (!file.empty())
		{
			const std::filesystem::path path = std::filesystem::u8path(file);
			std::string extension = path.extension().u8string();
			std::transform(extension.begin(), extension.end(), extension.begin(),
				[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			std::error_code ignored;
			if (extension != ".png")
				return toolError("screenshot: file must end in .png: " + file);
			if (std::filesystem::exists(std::filesystem::symlink_status(path, ignored)))
				return toolError("screenshot: file already exists: " + file);
		}
		try
		{
			auto shot = debug::screenshot();
			if (!file.empty())
			{
				std::ofstream out(std::filesystem::u8path(file), std::ios::binary);
				if (!out)
					return toolError("screenshot: cannot open " + file + " for writing");
				out.write(reinterpret_cast<const char*>(shot.png.data()), static_cast<std::streamsize>(shot.png.size()));
				out.flush();
				if (!out)
					return toolError("screenshot: cannot write " + file);
			}
			Json info = saturn::jsonObject({
				{ "width", saturn::jsonNumber(static_cast<double>(shot.width)) },
				{ "height", saturn::jsonNumber(static_cast<double>(shot.height)) },
				{ "displayOff", saturn::jsonBool(shot.displayOff) },
				{ "frame", saturn::jsonNumber(static_cast<double>(session.frame())) },
			});
			if (!file.empty())
				info.members.push_back({ "file", saturn::jsonString(file) });
			Json image = saturn::jsonObject({
				{ "type", saturn::jsonString("image") },
				{ "data", saturn::jsonString(base64Encode(shot.png)) },
				{ "mimeType", saturn::jsonString("image/png") }
			});
			Json text = saturn::jsonObject({
				{ "type", saturn::jsonString("text") },
				{ "text", saturn::jsonString(saturn::writeJson(info)) }
			});
			return saturn::jsonObject({
				{ "content", saturn::jsonArray({ image, text }) },
				{ "isError", saturn::jsonBool(false) }
			});
		}
		catch (const std::exception& e)
		{
			return toolError(std::string("screenshot: ") + e.what());
		}
	}

	// A proposal's dumps argument: [{"address": "06004000", "length": 64}, ...].
	bool parseDumps(const Json& arg, std::vector<debug::DumpRange>& out, std::string& err)
	{
		if(arg.type != Json::ARRAY)
		{
			err = "dump: expected a list of {address, length}";
			return false;
		}
		for(const Json& item : arg.items)
		{
			const Json* pa = saturn::jsonMember(item, "address");
			const Json* pl = saturn::jsonMember(item, "length");
			if(!pa || !pl)
			{
				err = "dump: each entry takes address and length";
				return false;
			}
			uint32_t address = 0;
			int64_t length = 0;
			if(!parseAddress(*pa, "dump address", address, err) || !parseInt(*pl, "dump length", length, err))
				return false;
			out.push_back({ address, static_cast<size_t>(length) });
		}
		return true;
	}

	Json toolPropose(const Json& args, const debug::Session& session, const McpOptions& options)
	{
		debug::Proposal proposal;
		const std::pair<const char*, std::string*> texts[] = {
			{ "title", &proposal.title }, { "milestone", &proposal.milestone }, { "needed", &proposal.needed },
			{ "where", &proposal.where }, { "done_when", &proposal.doneWhen }
		};
		for(const auto& [name, into] : texts)
		{
			const Json* p = saturn::jsonMember(args, name);
			if(!p || p->type != Json::STRING)
				return toolError(std::string("propose_issue: ") + name + " must be a string");
			*into = p->s;
		}
		if(const Json* p = saturn::jsonMember(args, "dump"))
		{
			std::string err;
			if(!parseDumps(*p, proposal.dumps, err))
				return toolError("propose_issue: " + err);
		}
		if(const Json* p = saturn::jsonMember(args, "cpu"))
		{
			if(p->type != Json::STRING || (p->s != "master" && p->s != "slave"))
				return toolError("propose_issue: cpu must be \"master\" or \"slave\"");
			if(p->s == "slave") proposal.cpu = debug::Cpu::Slave;
		}
		bool file = false;
		if(const Json* p = saturn::jsonMember(args, "file"))
		{
			if(p->type != Json::BOOL)
				return toolError("propose_issue: file must be true or false");
			file = p->b;
		}
		debug::WrittenProposal written;
		try
		{
			written = debug::writeProposal(proposal, session, std::filesystem::path(options.proposals));
		}
		catch(const std::exception& e)
		{
			return toolError(std::string("propose_issue: ") + e.what());
		}
		std::vector<Json> files;
		for(const std::string& name : written.files) files.push_back(saturn::jsonString(name));
		Json result = saturn::jsonObject({
			{ "folder", saturn::jsonString(written.folder.u8string()) },
			{ "files", saturn::jsonArray(files) },
			{ "filed", saturn::jsonBool(false) }
		});
		if(file)
		{
			// An error, not a result: a client that asked for an issue must not take a folder for one.
			if(options.gh.empty() || options.ghRepo.empty())
				return toolError("propose_issue: filing is off in this server (start it with --gh <full path of gh> --gh-repo "
					"<owner/name>); the proposal is in " + written.folder.u8string());
			try
			{
				const std::string issue = debug::fileProposal(proposal, written, std::filesystem::path(options.gh),
					std::filesystem::path(options.ghRepo));
				result.members.back().second = saturn::jsonBool(true);
				result.members.push_back({ "issue", saturn::jsonString(issue) });
			}
			catch(const std::exception& e)
			{
				return toolError(std::string(e.what()) + "; the proposal is in " + written.folder.u8string());
			}
		}
		return toolOk(saturn::writeJson(result));
	}

	// A processor argument by its name: master, slave, m68k or scu-dsp.
	bool parseProcessor(const Json* arg, const std::string& name, debug::Processor& out, std::string& err)
	{
		if (!arg)
		{
			err = "missing " + name;
			return false;
		}
		if (arg->type != Json::STRING || !debug::processorFromName(arg->s, out))
		{
			err = name + " must be \"master\", \"slave\", \"m68k\" or \"scu-dsp\"";
			return false;
		}
		return true;
	}

	// The registers in debug::registerLayout's order, by name, each in hex as wide as the register.
	Json registerFileObject(debug::Processor p)
	{
		const auto& layout = debug::registerLayout(p);
		const std::vector<uint64_t> values = debug::readRegisterFile(p);
		Json out = saturn::jsonObject();
		for (size_t i = 0; i < layout.size(); i++)
			out.members.push_back({ layout[i].name, saturn::jsonString(hexBits(values[i], layout[i].bits)) });
		return out;
	}

	Json toolStepWhat(debug::Session& session, const Json& args)
	{
		std::string what = "frame";
		if (const Json* p = saturn::jsonMember(args, "what"))
		{
			if (p->type != Json::STRING)
				return toolError("step: what must be a string");
			what = p->s;
		}
		int64_t limit = 60;
		if (const Json* p = saturn::jsonMember(args, "limit"))
		{
			std::string err;
			if (!parseInt(*p, "limit", limit, err))
				return toolError("step: " + err);
			if (limit < 1 || limit > kMaxRunFrames)
				return toolError("step: limit must be between 1 and " + std::to_string(kMaxRunFrames));
		}
		debug::Processor processor = debug::Processor::Master;
		if (what != "frame" && what != "line" && !debug::processorFromName(what, processor))
			return toolError("step: what must be \"frame\", \"line\", \"master\", \"slave\", \"m68k\" or \"scu-dsp\"");
		if (!session.paused())
			return toolError("step: pause first");
		try
		{
			if (what == "frame")
				session.run(1);
			else if (what == "line")
				session.stepLine();
			else
				session.step(processor, limit);
			return toolOk(saturn::writeJson(statusObject(session)));
		}
		catch (const std::exception& e)
		{
			return toolError(std::string("step: ") + e.what());
		}
	}

	Json historyObject(const debug::Session& session)
	{
		const debug::Session::History h = session.history();
		return saturn::jsonObject({
			{ "interval", saturn::jsonNumber(static_cast<double>(h.interval)) },
			{ "keep", saturn::jsonNumber(static_cast<double>(h.keep)) },
			{ "states", saturn::jsonNumber(static_cast<double>(h.states)) },
			{ "bytes", saturn::jsonNumber(static_cast<double>(h.bytes)) },
			{ "state_bytes", saturn::jsonNumber(static_cast<double>(h.stateBytes)) },
			{ "first", saturn::jsonNumber(static_cast<double>(h.first)) },
			{ "last", saturn::jsonNumber(static_cast<double>(h.last)) }
		});
	}

	Json toolHistory(debug::Session& session, const Json& args)
	{
		const debug::Session::History now = session.history();
		int64_t interval = now.interval, keep = static_cast<int64_t>(now.keep);
		std::string err;
		if (const Json* p = saturn::jsonMember(args, "interval"))
		{
			if (!parseInt(*p, "interval", interval, err))
				return toolError("history: " + err);
			if (interval < 0 || interval > kMaxRunFrames)
				return toolError("history: interval must be between 0 (off) and " + std::to_string(kMaxRunFrames));
			if (interval > 0 && keep == 0)
				keep = kHistoryKeep;
		}
		if (const Json* p = saturn::jsonMember(args, "keep"))
		{
			if (!parseInt(*p, "keep", keep, err))
				return toolError("history: " + err);
			if (keep < 1 || keep > kMaxHistoryKeep)
				return toolError("history: keep must be between 1 and " + std::to_string(kMaxHistoryKeep));
		}
		try
		{
			session.setHistory(interval, static_cast<size_t>(keep));
			return toolOk(saturn::writeJson(historyObject(session)));
		}
		catch (const std::exception& e)
		{
			return toolError(std::string("history: ") + e.what());
		}
	}

	Json toolStepBack(debug::Session& session, const Json& args)
	{
		std::string what = "frame";
		if (const Json* p = saturn::jsonMember(args, "what"))
		{
			if (p->type != Json::STRING)
				return toolError("step_back: what must be a string");
			what = p->s;
		}
		int64_t limit = 60;
		if (const Json* p = saturn::jsonMember(args, "limit"))
		{
			std::string err;
			if (!parseInt(*p, "limit", limit, err))
				return toolError("step_back: " + err);
			if (limit < 1 || limit > kMaxRunFrames)
				return toolError("step_back: limit must be between 1 and " + std::to_string(kMaxRunFrames));
		}
		debug::Processor processor = debug::Processor::Master;
		if (what != "frame" && !debug::processorFromName(what, processor))
			return toolError("step_back: what must be \"frame\", \"master\", \"slave\", \"m68k\" or \"scu-dsp\"");
		if (!session.paused())
			return toolError("step_back: pause first");
		try
		{
			if (what == "frame")
				session.stepBackFrame();
			else
				session.stepBack(processor, limit);
			Json out = statusObject(session);
			out.members.push_back({ "history", historyObject(session) });
			return toolOk(saturn::writeJson(out));
		}
		catch (const std::exception& e)
		{
			return toolError(std::string("step_back: ") + e.what());
		}
	}

	// #265: back to the last write of a range, with the machine paused.
	Json toolRunBackToWrite(debug::Session& session, const Json& args)
	{
		std::string err;
		const Json* pa = saturn::jsonMember(args, "address");
		uint32_t address;
		if (!pa)
			return toolError("run_back_to_write: missing address");
		if (!parseAddress(*pa, "address", address, err))
			return toolError("run_back_to_write: " + err);
		int64_t length = 1;
		if (const Json* pl = saturn::jsonMember(args, "length"))
		{
			if (!parseInt(*pl, "length", length, err))
				return toolError("run_back_to_write: " + err);
			if (length < 1 || length > 0xFFFFFFFFLL)
				return toolError("run_back_to_write: length must be at least 1 and fit 32 bits");
		}
		if (!session.paused())
			return toolError("run_back_to_write: pause first");
		try
		{
			session.runBackToWrite(address, static_cast<uint32_t>(length));
			Json out = statusObject(session);
			out.members.push_back({ "history", historyObject(session) });
			return toolOk(saturn::writeJson(out));
		}
		catch (const std::exception& e)
		{
			return toolError(std::string("run_back_to_write: ") + e.what());
		}
	}

	Json toolRegisterFile(const Json& args)
	{
		debug::Processor p;
		std::string err;
		if (!parseProcessor(saturn::jsonMember(args, "cpu"), "cpu", p, err))
			return toolError("registers: " + err);
		try
		{
			return toolOk(saturn::writeJson(saturn::jsonObject({ { debug::processorName(p), registerFileObject(p) } })));
		}
		catch (const std::exception& e)
		{
			return toolError(std::string("registers: ") + e.what());
		}
	}

	Json toolWriteRegister(const Json& args)
	{
		debug::Processor p;
		std::string err;
		if (!parseProcessor(saturn::jsonMember(args, "cpu"), "cpu", p, err))
			return toolError("write_register: " + err);
		const auto& layout = debug::registerLayout(p);
		const Json* reg = saturn::jsonMember(args, "register");
		if (!reg)
			return toolError("write_register: missing register");
		size_t index = layout.size();
		if (reg->type == Json::STRING)
		{
			for (size_t i = 0; i < layout.size(); i++)
				if (reg->s == layout[i].name)
					index = i;
		}
		else
		{
			int64_t n;
			if (!parseInt(*reg, "register", n, err))
				return toolError("write_register: " + err);
			if (n < static_cast<int64_t>(layout.size()))
				index = static_cast<size_t>(n);
		}
		if (index >= layout.size())
			return toolError(std::string("write_register: ") + debug::processorName(p) + " has no such register");
		const Json* pv = saturn::jsonMember(args, "value");
		if (!pv || pv->type != Json::STRING)
			return toolError("write_register: value must be a string of hex digits");
		std::string digits = pv->s;
		if (digits.size() >= 2 && digits[0] == '0' && (digits[1] == 'x' || digits[1] == 'X'))
			digits = digits.substr(2);
		// 48 bits is the widest register (the DSP's AC and P): 12 digits.
		if (digits.empty() || digits.size() > 12 || !std::all_of(digits.begin(), digits.end(), isHexDigit))
			return toolError("write_register: value must be up to 12 hex digits");
		const uint64_t value = std::stoull(digits, nullptr, 16);
		try
		{
			debug::writeRegister(p, index, value);
			return toolOk(saturn::writeJson(saturn::jsonObject({ { debug::processorName(p), registerFileObject(p) } })));
		}
		catch (const std::exception& e)
		{
			return toolError(std::string("write_register: ") + e.what());
		}
	}

	Json pointsObject(const debug::Session& session)
	{
		Json breaks = saturn::jsonArray();
		for (const debug::Breakpoint& b : session.breakpoints())
			breaks.items.push_back(saturn::jsonObject({
				{ "id", saturn::jsonNumber(static_cast<double>(b.id)) },
				{ "cpu", saturn::jsonString(debug::processorName(b.processor)) },
				{ "address", saturn::jsonString(hexAddress(b.address)) },
				{ "hits", saturn::jsonNumber(static_cast<double>(b.hits)) }
			}));
		Json watches = saturn::jsonArray();
		for (const debug::Watchpoint& w : session.watchpoints())
		{
			Json cpus = saturn::jsonArray();
			for (debug::Processor p : { debug::Processor::Master, debug::Processor::Slave })
				if (w.processors & (1u << static_cast<int>(p)))
					cpus.items.push_back(saturn::jsonString(debug::processorName(p)));
			const char* access = w.access == debug::Access::Read ? "read" : w.access == debug::Access::Write ? "write" : "access";
			watches.items.push_back(saturn::jsonObject({
				{ "id", saturn::jsonNumber(static_cast<double>(w.id)) },
				{ "address", saturn::jsonString(hexAddress(w.address)) },
				{ "length", saturn::jsonNumber(static_cast<double>(w.length)) },
				{ "access", saturn::jsonString(access) },
				{ "cpus", cpus },
				{ "hits", saturn::jsonNumber(static_cast<double>(w.hits)) }
			}));
		}
		return saturn::jsonObject({ { "breakpoints", breaks }, { "watchpoints", watches } });
	}

	Json toolAddBreakpoint(debug::Session& session, const Json& args)
	{
		debug::Processor p;
		std::string err;
		if (!parseProcessor(saturn::jsonMember(args, "cpu"), "cpu", p, err))
			return toolError("add_breakpoint: " + err);
		const Json* pa = saturn::jsonMember(args, "address");
		const Json* ps = saturn::jsonMember(args, "symbol");
		const Json* pl = saturn::jsonMember(args, "line");
		if ((pa ? 1 : 0) + (ps ? 1 : 0) + (pl ? 1 : 0) != 1)
			return toolError("add_breakpoint: give address, symbol or line, one of them");
		uint32_t address = 0;
		Json out = saturn::jsonObject();
		if (pa)
		{
			if (!parseAddress(*pa, "address", address, err))
				return toolError("add_breakpoint: " + err);
		}
		else
		{
			// By the ELF's names (#291): an SH-2 program's, so only an SH-2's breakpoint.
			if (p != debug::Processor::Master && p != debug::Processor::Slave)
				return toolError("add_breakpoint: a symbol or a line is an SH-2 program's: cpu master or slave");
			const Json* pv = ps ? ps : pl;
			if (pv->type != Json::STRING || pv->s.empty())
				return toolError(std::string("add_breakpoint: ") + (ps ? "symbol must be a name" : "line must be \"file:line\""));
			try
			{
				const debug::Symbols& symbols = symbolsFor(session, args);
				if (ps)
				{
					const debug::Symbols::Symbol s = symbols.symbol(ps->s);
					address = s.address;
					out.members.push_back({ "symbol", saturn::jsonString(s.name) });
				}
				else
				{
					std::string file;
					uint32_t number = 0;
					if (!debug::Symbols::parseLine(pl->s, file, number))
						return toolError("add_breakpoint: line must be \"file:line\": " + pl->s);
					const debug::Symbols::Line l = symbols.line(file, number);
					address = l.address;
					Json places = saturn::jsonArray();
					for (uint32_t a : l.places)
						places.items.push_back(saturn::jsonString(hexAddress(a)));
					out.members.push_back({ "file", saturn::jsonString(l.file) });
					out.members.push_back({ "line", saturn::jsonNumber(static_cast<double>(l.line)) });
					// The line's code may be in several places (a loop's test, an inlined copy): the breakpoint is at the
					// first, where gdb's info line says the line starts; the others are listed to be set by address.
					out.members.push_back({ "places", places });
				}
			}
			catch (const std::exception& e)
			{
				return toolError(std::string("add_breakpoint: ") + e.what());
			}
		}
		const int id = session.addBreakpoint(p, address);
		out.members.insert(out.members.begin(), { "address", saturn::jsonString(hexAddress(address)) });
		out.members.insert(out.members.begin(), { "id", saturn::jsonNumber(static_cast<double>(id)) });
		return toolOk(saturn::writeJson(out));
	}

	Json toolAddWatchpoint(debug::Session& session, const Json& args)
	{
		std::string err;
		const Json* pa = saturn::jsonMember(args, "address");
		uint32_t address;
		if (!pa)
			return toolError("add_watchpoint: missing address");
		if (!parseAddress(*pa, "address", address, err))
			return toolError("add_watchpoint: " + err);
		int64_t length = 1;
		if (const Json* pl = saturn::jsonMember(args, "length"))
		{
			if (!parseInt(*pl, "length", length, err))
				return toolError("add_watchpoint: " + err);
			if (length < 1 || length > 0xFFFFFFFFll)
				return toolError("add_watchpoint: length must be at least 1 and fit 32 bits");
		}
		debug::Access access = debug::Access::Write;
		if (const Json* pk = saturn::jsonMember(args, "access"))
		{
			if (pk->type == Json::STRING && pk->s == "read") access = debug::Access::Read;
			else if (pk->type == Json::STRING && pk->s == "write") access = debug::Access::Write;
			else if (pk->type == Json::STRING && pk->s == "access") access = debug::Access::Any;
			else return toolError("add_watchpoint: access must be \"read\", \"write\" or \"access\"");
		}
		unsigned cpus = (1u << static_cast<int>(debug::Processor::Master)) | (1u << static_cast<int>(debug::Processor::Slave));
		if (const Json* pc = saturn::jsonMember(args, "cpu"))
		{
			if (pc->type == Json::STRING && pc->s == "master") cpus = 1u << static_cast<int>(debug::Processor::Master);
			else if (pc->type == Json::STRING && pc->s == "slave") cpus = 1u << static_cast<int>(debug::Processor::Slave);
			else if (!(pc->type == Json::STRING && pc->s == "both")) return toolError("add_watchpoint: cpu must be \"master\", \"slave\" or \"both\"");
		}
		try
		{
			const int id = session.addWatchpoint(address, static_cast<uint32_t>(length), access, cpus);
			return toolOk(saturn::writeJson(saturn::jsonObject({ { "id", saturn::jsonNumber(static_cast<double>(id)) } })));
		}
		catch (const std::exception& e)
		{
			return toolError(std::string("add_watchpoint: ") + e.what());
		}
	}

	Json toolRemovePoint(debug::Session& session, const Json& args)
	{
		const Json* pi = saturn::jsonMember(args, "id");
		int64_t id;
		std::string err;
		if (!pi)
			return toolError("remove_point: missing id");
		if (!parseInt(*pi, "id", id, err))
			return toolError("remove_point: " + err);
		if (id > INT32_MAX || (!session.removeBreakpoint(static_cast<int>(id)) && !session.removeWatchpoint(static_cast<int>(id))))
			return toolError("remove_point: no breakpoint or watchpoint " + std::to_string(id));
		return toolOk(saturn::writeJson(pointsObject(session)));
	}

	// The buttons of the controllers' first two data bytes, by name: the bit each takes, 0 when pressed (ST-169-R1
	// table 3.10, the SATURN pad; the bus's Controller says which kinds share the layout).
	struct ButtonBit { const char* name; bool second; int bit; };
	constexpr ButtonBit kButtons[] = {
		{ "right", false, 7 }, { "left", false, 6 }, { "down", false, 5 }, { "up", false, 4 },
		{ "start", false, 3 }, { "a", false, 2 }, { "c", false, 1 }, { "b", false, 0 },
		{ "r", true, 7 }, { "x", true, 6 }, { "y", true, 5 }, { "z", true, 4 }, { "l", true, 3 },
		{ "mode", true, 7 },   // the Mega Drive 6-button pad's MODE, in R's place
	};

	Json toolInput(debug::Session& session, const Json& args)
	{
		std::string err;
		const Json* pp = saturn::jsonMember(args, "port");
		int64_t port;
		if (!pp)
			return toolError("input: missing port");
		if (!parseInt(*pp, "port", port, err))
			return toolError("input: " + err);
		if (port != 1 && port != 2)
			return toolError("input: port must be 1 or 2");
		Controller c;
		c.kind = CONTROLLER_PAD;
		if (const Json* pk = saturn::jsonMember(args, "kind"))
		{
			if (pk->type != Json::STRING || !controllerKindFromName(pk->s, c.kind))
				return toolError("input: kind must be none, pad, pad3d, wheel, mouse, keyboard, mission, mission6, md3, md6, gun or 6p");
		}
		if (const Json* pb = saturn::jsonMember(args, "pressed"))
		{
			if (pb->type != Json::ARRAY)
				return toolError("input: pressed must be an array of button names");
			for (const Json& b : pb->items)
			{
				std::string name = b.type == Json::STRING ? b.s : "";
				std::transform(name.begin(), name.end(), name.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
				const ButtonBit* found = nullptr;
				for (const ButtonBit& k : kButtons)
					if (name == k.name)
						found = &k;
				if (!found)
					return toolError("input: pressed: not a button: " + (b.type == Json::STRING ? b.s : saturn::writeJson(b)));
				uint8_t& byte = found->second ? c.b : c.a;
				byte = static_cast<uint8_t>(byte & ~(1u << found->bit));
			}
		}
		// The axes, unsigned bytes as the report carries them.
		const std::pair<const char*, uint8_t*> axes[] = {
			{ "ax", &c.ax }, { "ay", &c.ay }, { "az", &c.az }, { "ar", &c.ar }, { "al", &c.al },
			{ "bx", &c.bx }, { "by", &c.by }, { "bz", &c.bz }, { "wheel", &c.wheel }
		};
		for (const auto& axis : axes)
			if (const Json* pa = saturn::jsonMember(args, axis.first))
			{
				int64_t v;
				if (!parseInt(*pa, axis.first, v, err) || v > 255)
					return toolError(std::string("input: ") + axis.first + " must be 0 to 255");
				*axis.second = static_cast<uint8_t>(v);
			}
		try
		{
			if (const Json* pf = saturn::jsonMember(args, "frame"))
			{
				int64_t frame;
				if (!parseInt(*pf, "frame", frame, err))
					return toolError("input: " + err);
				debug::InputChange change;
				change.frame = frame;
				change.port = static_cast<int>(port - 1);
				change.controller = c;
				session.scheduleInput(change);
			}
			else
				session.setInput(static_cast<int>(port - 1), c);
			return toolOk(saturn::writeJson(saturn::jsonObject({
				{ "port", saturn::jsonNumber(static_cast<double>(port)) },
				{ "kind", saturn::jsonString(controllerKindName(c.kind)) },
				{ "a", saturn::jsonString(hexBits(c.a, 8)) },
				{ "b", saturn::jsonString(hexBits(c.b, 8)) },
				{ "scheduled", saturn::jsonNumber(static_cast<double>(session.scheduledInputs().size())) }
			})));
		}
		catch (const std::exception& e)
		{
			return toolError(std::string("input: ") + e.what());
		}
	}

	Json toolSaveState(debug::Session& session, const Json& args)
	{
		const Json* pf = saturn::jsonMember(args, "file");
		if (!pf || pf->type != Json::STRING || pf->s.empty())
			return toolError("save_state: file must be a path");
		// As screenshot's: a path from a client that may have the tool allowed without asking is only a new .state (the
		// window's slots' extension, app/state_slots.cpp), so a state never replaces a file nor makes one of another kind.
		const std::filesystem::path path = std::filesystem::u8path(pf->s);
		std::string extension = path.extension().u8string();
		std::transform(extension.begin(), extension.end(), extension.begin(),
			[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		if (extension != ".state")
			return toolError("save_state: file must end in .state: " + pf->s);
		std::error_code ignored;
		if (std::filesystem::exists(std::filesystem::symlink_status(path, ignored)))
			return toolError("save_state: file already exists: " + pf->s);
		try
		{
			const std::vector<uint8_t> bytes = session.saveState();
			std::ofstream out(path, std::ios::binary);
			if (!out)
				return toolError("save_state: cannot open " + pf->s + " for writing");
			out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
			out.flush();
			if (!out)
				return toolError("save_state: cannot write " + pf->s);
			return toolOk(saturn::writeJson(saturn::jsonObject({
				{ "file", saturn::jsonString(pf->s) },
				{ "bytes", saturn::jsonNumber(static_cast<double>(bytes.size())) },
				{ "frame", saturn::jsonNumber(static_cast<double>(session.frame())) }
			})));
		}
		catch (const std::exception& e)
		{
			return toolError(std::string("save_state: ") + e.what());
		}
	}

	Json toolLoadState(debug::Session& session, const Json& args)
	{
		const Json* pf = saturn::jsonMember(args, "file");
		if (!pf || pf->type != Json::STRING || pf->s.empty())
			return toolError("load_state: file must be a path");
		// The file in one read of its size (#266). istreambuf_iterator took a character at a time: 140 ms of the 157
		// that a 10 MB state of Sonic R took to load. MSVC's ifstream::read, even unbuffered, still took 18 ms of a
		// 9.6 MB state that fread reads in 4 to 6 (21-12-2026). A file whose size is not what it was at the start (one
		// written meanwhile) is refused, not loaded in part.
		const std::filesystem::path path = std::filesystem::u8path(pf->s);
#ifdef _WIN32
		std::FILE* file = _wfopen(path.c_str(), L"rb");
#else
		std::FILE* file = std::fopen(path.c_str(), "rb");
#endif
		if (!file)
			return toolError("load_state: cannot open " + pf->s);
		std::error_code sizeError;
		const uintmax_t size = std::filesystem::file_size(path, sizeError);
		if (sizeError || size > SIZE_MAX)
		{
			std::fclose(file);
			return toolError("load_state: cannot read the size of " + pf->s);
		}
		std::vector<uint8_t> bytes(static_cast<size_t>(size));
		const size_t got = bytes.empty() ? 0 : std::fread(bytes.data(), 1, bytes.size(), file);
		const bool whole = got == bytes.size() && std::fgetc(file) == EOF && !std::ferror(file);
		std::fclose(file);
		if (!whole)
			return toolError("load_state: cannot read " + pf->s);
		try
		{
			session.loadState(bytes);
			return toolOk(saturn::writeJson(statusObject(session)));
		}
		catch (const std::exception& e)
		{
			return toolError(std::string("load_state: ") + e.what());
		}
	}

	Json toolsList()
	{
		Json loadSchema = saturn::jsonObject({
			{ "type", saturn::jsonString("object") },
			{ "properties", saturn::jsonObject({
				{ "bios", saturn::jsonObject({ { "type", saturn::jsonString("string") } }) },
				{ "disc", saturn::jsonObject({ { "type", saturn::jsonString("string") } }) },
				{ "cart", saturn::jsonObject({ { "type", saturn::jsonString("string") } }) },
				{ "address", saturn::jsonObject({ { "type", saturn::jsonString("string") } }) },
				{ "ip", saturn::jsonObject({ { "type", saturn::jsonString("string") } }) }
			}) }
		});
		Json runSchema = saturn::jsonObject({
			{ "type", saturn::jsonString("object") },
			{ "properties", saturn::jsonObject({
				{ "frames", saturn::jsonObject({ { "type", saturn::jsonString("integer") } }) },
				{ "hashes", saturn::jsonObject({ { "type", saturn::jsonString("boolean") } }) }
			}) },
			{ "required", saturn::jsonArray({ saturn::jsonString("frames") }) }
		});
		Json readMemSchema = saturn::jsonObject({
			{ "type", saturn::jsonString("object") },
			{ "properties", saturn::jsonObject({
				{ "address", saturn::jsonObject({ { "type", saturn::jsonString("string") } }) },
				{ "symbol", saturn::jsonObject({ { "type", saturn::jsonString("string") } }) },
				{ "length", saturn::jsonObject({ { "type", saturn::jsonString("integer") } }) },
				{ "cpu", saturn::jsonObject({ { "type", saturn::jsonString("string") } }) },
				{ "elf", saturn::jsonObject({ { "type", saturn::jsonString("string") } }) }
			}) }
		});
		Json writeMemSchema = saturn::jsonObject({
			{ "type", saturn::jsonString("object") },
			{ "properties", saturn::jsonObject({
				{ "address", saturn::jsonObject({ { "type", saturn::jsonString("string") } }) },
				{ "hex", saturn::jsonObject({ { "type", saturn::jsonString("string") } }) }
			}) },
			{ "required", saturn::jsonArray({ saturn::jsonString("address"), saturn::jsonString("hex") }) }
		});
		Json regSchema = saturn::jsonObject({
			{ "type", saturn::jsonString("object") },
			{ "properties", saturn::jsonObject({
				{ "cpu", saturn::jsonObject({ { "type", saturn::jsonString("string") } }) }
			}) }
		});
		Json shotSchema = saturn::jsonObject({
			{ "type", saturn::jsonString("object") },
			{ "properties", saturn::jsonObject({
				{ "file", saturn::jsonObject({ { "type", saturn::jsonString("string") } }) }
			}) }
		});
		auto typed = [](const char* type) { return saturn::jsonObject({ { "type", saturn::jsonString(type) } }); };
		Json dumpItem = saturn::jsonObject({
			{ "type", saturn::jsonString("object") },
			{ "properties", saturn::jsonObject({ { "address", typed("string") }, { "length", typed("integer") } }) },
			{ "required", saturn::jsonArray({ saturn::jsonString("address"), saturn::jsonString("length") }) }
		});
		Json proposeSchema = saturn::jsonObject({
			{ "type", saturn::jsonString("object") },
			{ "properties", saturn::jsonObject({
				{ "title", typed("string") },
				{ "milestone", typed("string") },
				{ "needed", typed("string") },
				{ "where", typed("string") },
				{ "done_when", typed("string") },
				{ "dump", saturn::jsonObject({ { "type", saturn::jsonString("array") }, { "items", dumpItem } }) },
				{ "cpu", typed("string") },
				{ "file", typed("boolean") }
			}) },
			{ "required", saturn::jsonArray({ saturn::jsonString("title"), saturn::jsonString("milestone"),
				saturn::jsonString("needed"), saturn::jsonString("where"), saturn::jsonString("done_when") }) }
		});
		Json emptySchema = saturn::jsonObject({
			{ "type", saturn::jsonString("object") },
			{ "properties", saturn::jsonObject() }
		});
		auto schema = [&](std::initializer_list<std::pair<const char*, const char*>> props, std::initializer_list<const char*> required)
		{
			Json properties = saturn::jsonObject();
			for (const auto& prop : props)
				properties.members.push_back({ prop.first, typed(prop.second) });
			Json req = saturn::jsonArray();
			for (const char* r : required)
				req.items.push_back(saturn::jsonString(r));
			Json out = saturn::jsonObject({ { "type", saturn::jsonString("object") }, { "properties", properties } });
			if (!req.items.empty())
				out.members.push_back({ "required", req });
			return out;
		};
		Json stepSchema = schema({ { "what", "string" }, { "limit", "integer" } }, {});
		Json writeRegSchema = schema({ { "cpu", "string" }, { "register", "string" }, { "value", "string" } }, { "cpu", "register", "value" });
		Json breakSchema = schema({ { "cpu", "string" }, { "address", "string" }, { "symbol", "string" }, { "line", "string" },
			{ "elf", "string" } }, { "cpu" });
		Json watchSchema = schema({ { "address", "string" }, { "length", "integer" }, { "access", "string" }, { "cpu", "string" } }, { "address" });
		Json removeSchema = schema({ { "id", "integer" } }, { "id" });
		Json pressedArray = saturn::jsonObject({ { "type", saturn::jsonString("array") }, { "items", typed("string") } });
		Json inputSchema = schema({ { "port", "integer" }, { "kind", "string" }, { "frame", "integer" }, { "ax", "integer" }, { "ay", "integer" },
			{ "az", "integer" }, { "ar", "integer" }, { "al", "integer" }, { "bx", "integer" }, { "by", "integer" }, { "bz", "integer" },
			{ "wheel", "integer" } }, { "port" });
		for (auto& m : inputSchema.members)
			if (m.first == "properties")
				m.second.members.push_back({ "pressed", pressedArray });
		Json fileSchema = schema({ { "file", "string" } }, { "file" });
		Json historySchema = schema({ { "interval", "integer" }, { "keep", "integer" } }, {});
		Json writeBackSchema = schema({ { "address", "string" }, { "length", "integer" } }, { "address" });

		Json tools = saturn::jsonArray();
		auto addTool = [&](const char* name, const char* desc, const Json& schema)
		{
			tools.items.push_back(saturn::jsonObject({
				{ "name", saturn::jsonString(name) },
				{ "description", saturn::jsonString(desc) },
				{ "inputSchema", schema }
			}));
		};
		addTool("load", "Power on the Saturn with a BIOS and a disc, paused before the first frame. bios: path of the 512 KB BIOS file (optional when the server was started with --bios). disc: path of a game folder, a disc folder, .cue, .chd, .iso or .bin; or of a program just built, an ELF or a bare binary, which is put on a disc and booted by the BIOS as any disc (the SDK's <name>.cd folder beside it is used, with its first file replaced; else an IP.BIN in <name>.ip/ or beside it); without it the tray is empty. address: hex, where a bare binary is loaded and starts. ip: path of the IP.BIN, when there is none beside the program. cart: none, backup-4m, backup-8m, backup-16m, backup-32m, ram-1m, ram-4m or ar; without it, what the disc asks for.", loadSchema);
		addTool("status", "Loaded, paused, the frames run since power-on, the disc, the memory writes made and the fault that stopped the machine, if any.", emptySchema);
		addTool("run", "Run a number of frames (60 a second on NTSC, up to 36000) and leave the machine paused. Answers when they have run. hashes: true answers each frame's hashes too (up to 3600 frames): picture, the FNV-1a 32 of the frame composed as --frame-hashes composes it, and state, of the whole save state; hashing changes nothing.", runSchema);
		addTool("step", "With the machine paused, run one frame (what: frame, the default), until the next line begins (line: H-Blank-IN), or until one processor runs one instruction (what: master, slave, m68k or scu-dsp; the others run meanwhile, and a breakpoint or a watchpoint may stop first; limit: the frames that may end before, 60 by default). A stop inside a frame holds it there: the other tools read the machine at that point, and the next run or step goes on from it. Answers the status, with the stop.", stepSchema);
		addTool("resume", "Let the machine run on its own, frame after frame, until pause.", emptySchema);
		addTool("pause", "Stop the running machine between two frames.", emptySchema);
		addTool("memory_map", "The memory regions read_memory serves: name, start address, size, whether write_memory may write them, and perCpu for each SH-2's own (cache arrays, on-chip modules). A region marked registers reads as a program would read it at that point.", emptySchema);
		addTool("read_memory", "Read bytes without changing the machine. address: hex, an SH-2 address (cached or cache-through), the bus's, or an SH-2's own area (cache arrays, on-chip registers from FFFFFE00), e.g. 06000000 is work RAM high. Or symbol: a name of the program's ELF (main, or _main as nm shows it), whose size is the length when none is given. elf: the ELF's path when load's disc was not it (with a disc loaded, its 1st-read file at the IP.BIN's 1st read address is what was loaded); an ELF whose loadable bytes are not what was loaded is refused. length: 1 to 65536. cpu: master (default) or slave, whose own areas are read. Registers are read as a program would read them at this point, and what such a read consumes stays. Answers hex, big-endian as the Saturn stores it.", readMemSchema);
		addTool("write_memory", "Write bytes (hex) into a writable region from an address. A write makes the run differ from one without it.", writeMemSchema);
		addTool("registers", "The SH-2s' registers: R0-R15, PC, PR, GBR, VBR, SR, MACH, MACL, cycles, and whether each runs. cpu: master, slave or both; or m68k (D0-D7, A0-A7, SR, PC) or scu-dsp (PC, TOP, LOP, CT0-CT3, RX, RY, RA0, WA0, AC, P), in hex as wide as each register.", regSchema);
		addTool("write_register", "Write one register. cpu: master, slave, m68k or scu-dsp. register: its name as registers gives it, or its index in that order (an SH-2: R0-R15, PC, PR, GBR, VBR, MACH, MACL, SR, gdb's). value: hex. A value wider than the register, SR bits the CPU has no place for and an odd PC are refused. A write makes the run differ from one without it. Answers the processor's registers.", writeRegSchema);
		addTool("add_breakpoint", "Stop a processor before it runs the instruction at an address. cpu: master, slave, m68k or scu-dsp. address: hex (an SH-2's cached and cache-through address are one; the DSP's is its program RAM index). Or, for an SH-2, symbol: a name of the program's ELF, or line: \"file:line\" (main.c:12, any tail of the path), where gdb's info line says the line starts (a line with no code is refused); elf as read_memory's. Answers its id and address, and a line's places. Set and never hit, it changes nothing in the run.", breakSchema);
		addTool("add_watchpoint", "Stop an SH-2 after an instruction whose data access touches [address, address + length). access: write (default), read or access. cpu: master, slave or both (default). Answers its id; the stop gives the access's address, size and the value written.", watchSchema);
		addTool("remove_point", "Remove a breakpoint or a watchpoint by its id. Answers the ones left.", removeSchema);
		addTool("list_points", "The breakpoints and the watchpoints, with the stops each made.", emptySchema);
		addTool("input", "Set a controller on an SMPC port, as the program reads it. port: 1 or 2. kind: pad (default), pad3d, wheel, mouse, keyboard, mission, mission6, md3, md6, gun, 6p or none. pressed: button names (up, down, left, right, start, a, b, c, x, y, z, l, r; mode for the Mega Drive pad); the others are released. ax, ay, az, ar, al, bx, by, bz, wheel: the axes, 0-255. frame: set it before that frame begins instead of now.", inputSchema);
		addTool("step_back", "With the machine paused, go back: to the start of the frame (what: frame, the default; between two frames, the frame before), or undo one processor's last instruction (what: master, slave, m68k or scu-dsp), standing where a step that ran it started from. The machine is not run backwards: it loads the history's nearest state before that point and runs forward to it, as the frames and the scheduled inputs ran (limit: the frames back to look for that processor's instruction, 60 by default). A write, an input set now (input without frame) or a state loaded begins the history again. Answers the status, with the stop and the history.", stepSchema);
		addTool("run_back_to_write", "With the machine paused, go back to the last write of [address, address + length) before this point (length 1 by default; addresses as add_watchpoint's), on whichever SH-2 made it: the machine stands right after the instruction that made it, where a watchpoint on the range stops a forward run, and the stop gives the write's address, size and value (a watchpoint stop with id 0). Strictly before: from a stop right after such a write, the one before it, so calls in a row walk back through the writes. The frames are run again from the history's states (history turns it on); the 68000's and the DMAs' writes are not seen. With no write since the history's oldest state it answers that, and the machine is where it was. Answers the status, with the stop and the history.", writeBackSchema);
		addTool("history", "The states kept for step_back (#6): one at the start of every interval frames, keep of them at most, the oldest dropped. interval: frames, 0 turns it off; keep: 1 to 4096. Without arguments it changes nothing. Answers the interval, keep, the states held, their bytes and the first and last frame they reach.", historySchema);
		addTool("save_state", "Save the whole machine into a new file, which must end in .state and not exist yet (the window's save state). Only between two frames: inside one held by a stop, step a frame first.", fileSchema);
		addTool("load_state", "Load a save state saved with this build, disc and BIOS. A frame held by a stop is run to its end first.", fileSchema);
		addTool("screenshot", "The frame as the console would output it now, as a PNG image. file: also write the PNG to this path, which must end in .png and not exist yet.", shotSchema);
		addTool("propose_issue", "Something is missing or fails (a function, a tool, an emulator feature): write it as an issue instead of working around it. title and milestone (one line each; milestones: Emulator, SDK, ...), needed: what was needed, where: where it came up (file, port, sample), done_when: how to tell it is done. The emulator's evidence goes with it: both SH-2s' registers and last PCs, a screenshot, and the memory ranges of dump. Written to a new folder (body.md and the files); file: true also files it with GitHub's CLI, when the server was started for it. cpu: whose own areas a dump reads.", proposeSchema);

		return saturn::jsonObject({ { "tools", tools } });
	}

	Json handleRequest(const std::string& line, debug::Session& session, const McpOptions& options)
	{
		Json msg;
		try
		{
			msg = saturn::parseJson("mcp", line);
		}
		catch (const std::exception&)
		{
			Json nullId; // NUL type
			return rpcError(nullId, kParseError, "Parse error");
		}

		if (msg.type != Json::OBJECT)
		{
			Json nullId;
			return rpcError(nullId, kInvalidRequest, "Invalid Request");
		}

		const Json* pMethod = saturn::jsonMember(msg, "method");
		const Json* pResult = saturn::jsonMember(msg, "result");
		const Json* pError = saturn::jsonMember(msg, "error");

		// A response from the client: ignore.
		if ((!pMethod || pMethod->type != Json::STRING) && (pResult || pError))
			return Json(); // NUL: no response

		if (!pMethod || pMethod->type != Json::STRING)
		{
			Json nullId;
			return rpcError(nullId, kInvalidRequest, "Invalid Request");
		}

		const Json* pId = saturn::jsonMember(msg, "id");
		if (!pId)
			return Json(); // a notification: never answered
		const Json id = *pId;

		const Json* pParams = saturn::jsonMember(msg, "params");
		Json args = (pParams && pParams->type == Json::OBJECT) ? *pParams : saturn::jsonObject();

		if (pMethod->s == "initialize")
		{
			std::string version = kDefaultProtocolVersion;
			const Json* pp = saturn::jsonMember(args, "protocolVersion");
			if (pp && pp->type == Json::STRING)
			{
				for (const char* v : kProtocolVersions)
				{
					if (pp->s == v)
					{
						version = v;
						break;
					}
				}
			}
			Json result = saturn::jsonObject({
				{ "protocolVersion", saturn::jsonString(version) },
				{ "capabilities", saturn::jsonObject({
					{ "tools", saturn::jsonObject() }
				}) },
				{ "serverInfo", saturn::jsonObject({
					{ "name", saturn::jsonString(kServerName) },
					{ "version", saturn::jsonString(kServerVersion) }
				}) },
				{ "instructions", saturn::jsonString("A Saturn emulator debugging interface. Load a disc and control the machine frame by frame, read and write memory and registers, and take screenshots.") }
			});
			return rpcResult(id, result);
		}

		if (pMethod->s == "ping")
			return rpcResult(id, saturn::jsonObject());

		if (pMethod->s == "tools/list")
			return rpcResult(id, toolsList());

		if (pMethod->s == "tools/call")
		{
			const Json* pName = saturn::jsonMember(args, "name");
			if (!pName || pName->type != Json::STRING)
				return rpcError(id, kInvalidParams, "tools/call: missing name");
			const Json* pArgs = saturn::jsonMember(args, "arguments");
			Json toolArgs = (pArgs && pArgs->type == Json::OBJECT) ? *pArgs : saturn::jsonObject();

			try
			{
				if (pName->s == "load")
					return rpcResult(id, toolLoad(session, toolArgs, options.bios, options.cart));
				if (pName->s == "status")
					return rpcResult(id, toolStatus(session));
				if (pName->s == "run")
					return rpcResult(id, toolRun(session, toolArgs));
				if (pName->s == "step")
					return rpcResult(id, toolStepWhat(session, toolArgs));
				if (pName->s == "resume")
					return rpcResult(id, toolResume(session));
				if (pName->s == "pause")
					return rpcResult(id, toolPause(session));
				if (pName->s == "memory_map")
					return rpcResult(id, toolMemoryMap());
				if (pName->s == "read_memory")
					return rpcResult(id, toolReadMemory(toolArgs, session));
				if (pName->s == "write_memory")
					return rpcResult(id, toolWriteMemory(toolArgs));
				if (pName->s == "registers")
					return rpcResult(id, toolRegisters(toolArgs));
				if (pName->s == "screenshot")
					return rpcResult(id, toolScreenshot(toolArgs, session));
				if (pName->s == "write_register")
					return rpcResult(id, toolWriteRegister(toolArgs));
				if (pName->s == "add_breakpoint")
					return rpcResult(id, toolAddBreakpoint(session, toolArgs));
				if (pName->s == "add_watchpoint")
					return rpcResult(id, toolAddWatchpoint(session, toolArgs));
				if (pName->s == "remove_point")
					return rpcResult(id, toolRemovePoint(session, toolArgs));
				if (pName->s == "list_points")
					return rpcResult(id, toolOk(saturn::writeJson(pointsObject(session))));
				if (pName->s == "input")
					return rpcResult(id, toolInput(session, toolArgs));
				if (pName->s == "save_state")
					return rpcResult(id, toolSaveState(session, toolArgs));
				if (pName->s == "load_state")
					return rpcResult(id, toolLoadState(session, toolArgs));
				if (pName->s == "step_back")
					return rpcResult(id, toolStepBack(session, toolArgs));
				if (pName->s == "history")
					return rpcResult(id, toolHistory(session, toolArgs));
				if (pName->s == "run_back_to_write")
					return rpcResult(id, toolRunBackToWrite(session, toolArgs));
				if (pName->s == "propose_issue")
					return rpcResult(id, toolPropose(toolArgs, session, options));
				return rpcError(id, kInvalidParams, "unknown tool: " + pName->s);
			}
			catch (const std::exception& e)
			{
				return rpcResult(id, toolError(e.what()));
			}
		}

		return rpcError(id, kMethodNotFound, "Method not found");
	}
} // namespace

int runMcp(const McpOptions& options)
{
	// Redirect fd 1 to fd 2 so std::cout and printf go to stderr; stdout carries only the protocol.
	std::fflush(stdout);
#ifdef _WIN32
	const int savedStdout = _dup(1);
	if (savedStdout < 0 || _dup2(2, 1) < 0)
		return 1;
	FILE* out = _fdopen(savedStdout, "wb");
#else
	const int savedStdout = dup(1);
	if (savedStdout < 0 || dup2(2, 1) < 0)
		return 1;
	FILE* out = fdopen(savedStdout, "wb");
#endif
	if (!out)
		return 1;

	auto writeMessage = [&](const std::string& msg)
	{
		std::string line = msg + "\n";
		std::fwrite(line.data(), 1, line.size(), out);
		std::fflush(out);
	};

	debug::Session session;
	session.setHistory(kHistoryInterval, static_cast<size_t>(kHistoryKeep));

	std::mutex mtx;
	std::condition_variable cv;
	std::deque<std::string> queue;
	bool ended = false;

	std::thread reader([&]()
	{
		std::string line;
		while (std::getline(std::cin, line))
		{
			if (!line.empty() && line.back() == '\r')
				line.pop_back();
			if (line.empty())
				continue;
			{
				std::lock_guard<std::mutex> lock(mtx);
				queue.push_back(std::move(line));
			}
			cv.notify_one();
		}
		{
			std::lock_guard<std::mutex> lock(mtx);
			ended = true;
		}
		cv.notify_one();
	});

	// One thread owns the machine: a message is served between two frames, so what a tool reads is a frame's end.
	for (;;)
	{
		std::string line;
		{
			std::unique_lock<std::mutex> lock(mtx);
			if (!(session.loaded() && !session.paused()))
				cv.wait(lock, [&]() { return !queue.empty() || ended; });
			if (!queue.empty())
			{
				line = std::move(queue.front());
				queue.pop_front();
			}
			else if (ended)
				break;
		}

		if (!line.empty())
		{
			const Json response = handleRequest(line, session, options);
			if (response.type != Json::NUL)
				writeMessage(saturn::writeJson(response));
			continue;
		}
		try
		{
			session.advance();
		}
		catch (const debug::DebugError& e)
		{
			// The session keeps the fault and stays paused; status gives it.
			std::cerr << "mcp: " << e.what() << std::endl;
		}
	}

	reader.join();
	std::fclose(out);
	return 0;
}
} // namespace saturn
