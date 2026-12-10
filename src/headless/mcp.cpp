/**
 *    Name:         mcp.cpp
 *    Description:  The MCP face of the debugging contract (#11): chevoz_headless --mcp speaks the Model Context
 *                  Protocol over stdio, its tools the calls of debug/debugger.h.
 *    Version:      0.1.0
 *    Created:      04-12-2026
 *    Modified:     09-12-2026
 *    Author:       Sebastian Toyos
 */
#include "headless/mcp.h"

#include "debug/debugger.h"
#include "debug/proposal.h"
#include "machine/json.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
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
			{ "fault", saturn::jsonString(session.fault()) }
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
		try
		{
			session.run(frames);
			return toolOk(saturn::writeJson(statusObject(session)));
		}
		catch (const std::exception& e)
		{
			return toolError(std::string("run: ") + e.what());
		}
	}

	Json toolStep(debug::Session& session)
	{
		if (!session.paused())
			return toolError("step: pause first");
		try
		{
			session.run(1);
			return toolOk(saturn::writeJson(statusObject(session)));
		}
		catch (const std::exception& e)
		{
			return toolError(std::string("step: ") + e.what());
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

	Json toolReadMemory(const Json& args, const debug::Session& session)
	{
		const Json* pa = saturn::jsonMember(args, "address");
		const Json* pl = saturn::jsonMember(args, "length");
		if (!pa)
			return toolError("read_memory: missing address");
		if (!pl)
			return toolError("read_memory: missing length");
		uint32_t address;
		std::string err;
		if (!parseAddress(*pa, "address", address, err))
			return toolError("read_memory: " + err);
		int64_t length;
		if (!parseInt(*pl, "length", length, err))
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
			return toolOk(saturn::writeJson(saturn::jsonObject({
				{ "address", saturn::jsonString(hexAddress(address)) },
				{ "length", saturn::jsonNumber(static_cast<double>(length)) },
				{ "frame", saturn::jsonNumber(static_cast<double>(session.frame())) },
				{ "hex", saturn::jsonString(hexLower(bytes)) }
			})));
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
		if (which != "master" && which != "slave" && which != "both")
			return toolError("registers: cpu must be \"master\", \"slave\" or \"both\"");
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
		// Refused before anything is written: a client that asked for an issue must not take a folder for one.
		if(file && (options.gh.empty() || options.ghRepo.empty()))
			return toolError("propose_issue: filing is off in this server (start it with --gh <program> --gh-repo <owner/name>); "
				"without file the proposal is written to a folder");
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
				{ "frames", saturn::jsonObject({ { "type", saturn::jsonString("integer") } }) }
			}) },
			{ "required", saturn::jsonArray({ saturn::jsonString("frames") }) }
		});
		Json readMemSchema = saturn::jsonObject({
			{ "type", saturn::jsonString("object") },
			{ "properties", saturn::jsonObject({
				{ "address", saturn::jsonObject({ { "type", saturn::jsonString("string") } }) },
				{ "length", saturn::jsonObject({ { "type", saturn::jsonString("integer") } }) },
				{ "cpu", saturn::jsonObject({ { "type", saturn::jsonString("string") } }) }
			}) },
			{ "required", saturn::jsonArray({ saturn::jsonString("address"), saturn::jsonString("length") }) }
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

		Json tools = saturn::jsonArray();
		auto addTool = [&](const char* name, const char* desc, const Json& schema)
		{
			tools.items.push_back(saturn::jsonObject({
				{ "name", saturn::jsonString(name) },
				{ "description", saturn::jsonString(desc) },
				{ "inputSchema", schema }
			}));
		};
		addTool("load", "Power on the Saturn with a BIOS and a disc, paused before the first frame. bios: path of the 512 KB BIOS file (optional when the server was started with --bios). disc: path of a game folder, a disc folder, .cue, .chd, .iso or .bin; or of a program just built, an ELF or a bare binary, which is put on a disc and booted by the BIOS as any disc (the SDK's <name>.cd folder beside it is used, with its first file replaced; else an IP.BIN in <name>.ip/ or beside it); without it the tray is empty. address: hex, where a bare binary is loaded and starts. ip: path of the IP.BIN, when there is none beside the program. cart: none, backup-4m, backup-8m, backup-16m, backup-32m, ram-1m or ram-4m; without it, what the disc asks for.", loadSchema);
		addTool("status", "Loaded, paused, the frames run since power-on, the disc, the memory writes made and the fault that stopped the machine, if any.", emptySchema);
		addTool("run", "Run a number of frames (60 a second on NTSC, up to 36000) and leave the machine paused. Answers when they have run.", runSchema);
		addTool("step", "Run one frame, with the machine paused.", emptySchema);
		addTool("resume", "Let the machine run on its own, frame after frame, until pause.", emptySchema);
		addTool("pause", "Stop the running machine between two frames.", emptySchema);
		addTool("memory_map", "The memory regions read_memory serves: name, start address, size, whether write_memory may write them, and perCpu for each SH-2's own (cache arrays, on-chip modules). A region marked registers reads as a program would read it at that point.", emptySchema);
		addTool("read_memory", "Read bytes without changing the machine. address: hex, an SH-2 address (cached or cache-through), the bus's, or an SH-2's own area (cache arrays, on-chip registers from FFFFFE00), e.g. 06000000 is work RAM high. length: 1 to 65536. cpu: master (default) or slave, whose own areas are read. Registers are read as a program would read them at this point, and what such a read consumes stays. Answers hex, big-endian as the Saturn stores it.", readMemSchema);
		addTool("write_memory", "Write bytes (hex) into a writable region from an address. A write makes the run differ from one without it.", writeMemSchema);
		addTool("registers", "The SH-2s' registers: R0-R15, PC, PR, GBR, VBR, SR, MACH, MACL, cycles, and whether each runs. cpu: master, slave or both.", regSchema);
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
					return rpcResult(id, toolStep(session));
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
