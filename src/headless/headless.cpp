/**
 *    Name:         headless.cpp
 *    Description:  Runs the native emulator without a window, frame by frame; a line-for-line port of htmlsaturn's headless.mjs.
 *    Version:      0.27.0
 *    Created:      17-11-2026
 *    Modified:     31-12-2026 (0.27.0: --modem-call, a call that comes in, #364), 27-12-2026 (0.26.0: --backup-keep, and a changed backup image said on stderr, #358), 27-12-2026 (0.25.1: arguments and paths as UTF-8, #356), 27-12-2026 (0.25.0: --modem-line, --modem-rate and --modem-lag, #355), 26-12-2026 (0.24.0: --sci-in, --sci-port and --sci-link, #348; 0.23.0: --comms-link, #317; 0.22.0: --cart-flash, #316), 22-12-2026 (0.21.0: --dsp-ring-notices, #328), 21-12-2026 (0.20.0: --se-live, Saturn Explorer's live protocol, #34; 0.19.0: --record and --replay, and machine.h's fnv1a in place of this file's copy, #261; 0.18.1: --cart ar, #295; 0.18.0: --drive-disc, #299; 0.17.0: --sci-until-prefix and --sci-until-then, and --sci-until given more than
 *                  once, #257; 0.16.0: --counts, #292, and --profile, #229);
 *                  16-12-2026 (0.15.1: #280, scuHeld in the SCU line; 0.15.0: --drive console|ode, and CHEVOZ_DRIVE for
 *                  the run that doesn't give it, the MCP's too, #235);
 *                  12-12-2026 (0.14.0: --zones, cheviman/saturn-fullset#693; 0.13.0: --gdb, cheviman/saturn-fullset#688; 0.12.1: #251, the SCSP's hooks go over a SYSRES, and all three are let go at the end; after
 *                  0.12.0's --sci-until, cheviman/saturn-fullset#621)
 *    Author:       Sebastian Toyos
 */

#include "sh2/sh2.h"
#include "scheduler/scheduler.h"
#include "system_bus/system_bus.h"
#include "vdp1/vdp1.h"
#include "vdp2/vdp2.h"
#include "m68k/m68k.h"
#include "cd/cd.h"
#include "cart/cart.h"
#include "scsp/ring_watch.h"
#include "scsp/scsp.h"
#include "machine/machine.h"
#include "machine/png.h"
#include "headless/alerts_run.h"
#include "headless/comms_link.h"
#include "headless/frame_io.h"
#include "headless/replay.h"
#include "headless/audio_out.h"
#include "headless/scsp_keys.h"
#include "headless/scu_dsp_out.h"
#include "scu/scu.h"
#include "headless/smem_io.h"
#include "headless/sci_out.h"
#include "debug/sci_log.h"
#include "debug/sci_serial.h"
#include "headless/mednafen_debug.h"
#include "headless/zones_out.h"
#include "headless/heaps_out.h"
#include "headless/cpu_counts.h"
#include "headless/vdp2_reads.h"
#include "headless/disc_folder.h"
#include "headless/mcp.h"
#include "headless/mcp_files.h"
#include "machine/host_text.h"
#include "debug/gdb_stub.h"
#include "debug/log_stream.h"
#include "debug/log_taps.h"
#include "debug/se_live.h"

#include <cstdlib>
#include <iostream>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#include <map>
#include <memory>
#include <filesystem>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iomanip>
#include <chrono>
#include <thread>
#include <algorithm>
#include <cctype>

namespace fs = std::filesystem;
using namespace saturn;
using namespace saturn::machine;

namespace
{

	// ============================================================================
	//   MAIN PROGRAM
	// ============================================================================
	static std::string hexStr(uint32_t v, int width)
	{
		std::stringstream ss;
		ss << "0x" << std::hex << std::setfill('0') << std::setw(width) << v;
		return ss.str();
	}

	// fnv1a, the per-frame state hash of --trace (as emu/tests/compare/trace.mjs) and --frame-hashes', is machine.h's
	// since #261: the same FNV-1a 32 the save state names the BIOS by, one copy.

	static uint32_t tvmd(){ return vdp2->_r(0x00); }
	static uint32_t bgon(){ return vdp2->_r(0x20); }

	// The frame as frame.mjs composes it (machine::composeFrame, #88). Returns 0 written, 1 a compose
	// error, with frame.mjs's FAIL line on stdout (sdk/tests/framecheck.py reads it, #36), 2 the file could not
	// be written. With the display off (TVMD DISP 0) the frame is the one the VDP2 outputs then, the blanking's
	// colour at the resolution TVMD gives, and is written like any other (#86; frame.mjs still says "no video").
	static int writeFramePng(const std::string& path)
	{
		bool displayOff = false;
		std::string error;
		if(!composeFrame(displayOff, error)) { std::cout << "FAIL VDP1 compose: " << error << std::endl; return 1; }
		const std::vector<uint8_t>& fb = vdp2->fb;
		if(!writePng(path, vdp2->width, vdp2->height, fb)) { std::cerr << "HEADLESS: --png: can't write " << path << std::endl; return 2; }
		std::clog << "HEADLESS: frame " << vdp2->width << "x" << vdp2->height << (displayOff ? " (display off)" : "") << " -> " << path << std::endl;
		return 0;
	}
}

// The environment variable that gives the drive when no --drive does (#235, #283).
#define CHEVOZ_DRIVE_ENV "CHEVOZ_DRIVE"

// --log-chip and --log-frames (#92): what of the log's lines stderr gets.
static debug::LogFilter stderrLines;
static void printLogLine(const std::string& line)
{
	if(stderrLines.passes(debug::logLineOf(debug::LogLevel::INFO, line))) std::cerr << line << std::endl;
}

int main(int argc, char** argv)
{
	// Every argument as UTF-8 from here on (#356): each path below goes through pathFromUtf8.
	std::vector<std::string> arguments = hostArgs(argc, argv);
	std::vector<char*> argumentPointers;
	for(std::string& argument : arguments) argumentPointers.push_back(argument.data());
	argumentPointers.push_back(nullptr);
	argc = static_cast<int>(arguments.size());
	argv = argumentPointers.data();
	// --log-source <mmio|cdblock|loader> (#92), with any mode, taken out before the mode reads its options: its lines
	// go to stderr and to the run's log, which --se-live's log block reads; under --mcp to that log alone.
	{
		bool mcp = false;
		for(int i = 1; i < argc; i++)
			if(std::string(argv[i]) == "--mcp") mcp = true;
		int kept = 1;
		for(int i = 1; i < argc; i++)
		{
			if(std::string(argv[i]) == "--log-chip")
			{
				stderrLines.chip = i + 1 < argc ? argv[++i] : "";
				bool known = false;
				for(const char* chip : debug::LOG_CHIPS) known = known || stderrLines.chip == chip;
				if(!known) { std::cerr << "HEADLESS: --log-chip is master, slave, 68000, SCU, VDP1, VDP2, SCSP, SMPC or \"CD block\"" << std::endl; return 2; }
				continue;
			}
			if(std::string(argv[i]) == "--log-frames")
			{
				long long from = -1, to = -1;
				const char* range = i + 1 < argc ? argv[++i] : "";
				if(std::sscanf(range, "%lld-%lld", &from, &to) < 1 || from < 0) { std::cerr << "HEADLESS: --log-frames is <first>[-<last>]" << std::endl; return 2; }
				stderrLines.from = from;
				stderrLines.to = to;
				continue;
			}
			if(std::string(argv[i]) != "--log-source") { argv[kept++] = argv[i]; continue; }
			try
			{
				debug::setLogTap(i + 1 < argc ? argv[++i] : "", true);
			}
			catch(const std::invalid_argument& e) { std::cerr << "HEADLESS: --log-source: " << e.what() << std::endl; return 2; }
			if(!mcp) debug::setLogTapWriter([](const std::string& line)
			{
				printLogLine(line);
				debug::runLog().add(debug::LogLevel::INFO, line);
			});
		}
		argc = kept;
		argv[argc] = nullptr;
	}
	// CHEVOZ_DRIVE=console|ode|saroo (#235, #333): the drive of a run that gives no --drive, and of the MCP's machines, which take
	// no run options. The repository's tests set it to ode through sdk/tests/framecheck.py until their counts of
	// frames take the console drive's later boot (#283); without it, the console's own drive.
	if(const char *driveEnv = std::getenv(CHEVOZ_DRIVE_ENV))
	{
		if(std::string(driveEnv) != "console" && std::string(driveEnv) != "ode" && std::string(driveEnv) != "saroo")
		{
			std::cerr << "HEADLESS: " << CHEVOZ_DRIVE_ENV << "=" << driveEnv << " is not console, ode or saroo" << std::endl;
			return 2;
		}
		cdDriveOde = std::string(driveEnv) != "console";
		cdDriveSaroo = std::string(driveEnv) == "saroo";
	}
	{
		// --mcp (#7): no run of its own; the MCP client loads and runs the machine through its tools (mcp.h).
		if(argc >= 2 && std::string(argv[1]) == "--mcp")
		{
			McpOptions mcp;
			fs::path files;
			std::string alertError;
			for(int i = 2; i < argc; i += 2)
			{
				const std::string option = argv[i];
				if(i + 1 < argc && option == "--bios") mcp.bios = argv[i + 1];
				else if(i + 1 < argc && option == "--cart") mcp.cart = argv[i + 1];
				else if(i + 1 < argc && option == "--proposals") mcp.proposals = argv[i + 1];
				else if(i + 1 < argc && option == "--gh") mcp.gh = argv[i + 1];
				else if(i + 1 < argc && option == "--gh-repo") mcp.ghRepo = argv[i + 1];
				else if(i + 1 < argc && option == "--files") files = pathFromUtf8(argv[i + 1]);
				else if(int at = i; takeAlertOption(argc, argv, at, mcp.alerts, alertError))
				{
					if(!alertError.empty()) { std::cerr << "HEADLESS: " << alertError << std::endl; return 2; }
					if(at == i) i--;    // a flag with no value: the next option is one on, not two
				}
				else { std::cerr << "HEADLESS: --mcp takes --bios <file>, --cart <name>, --proposals <dir>, --gh <program>, --gh-repo <owner/name>, --files <folder> and the alerts' options (--alerts, --annotate), not " << option << std::endl; return 2; }
			}
			if(!mcpFilesFolder(files, mcp.files)) { std::cerr << "HEADLESS: --files " << utf8Of(files) << ": no such folder" << std::endl; return 2; }
			return runMcp(mcp);
		}
		// --gdb <port> (cheviman/saturn-fullset#688): gdb's remote serial protocol on a TCP port, the SH-2s as threads 1 and 2
		// (debug/gdb_stub.h). The program is loaded and held before its first frame until gdb says continue.
		if(argc >= 2 && std::string(argv[1]) == "--gdb")
		{
			if(argc < 3) { std::cerr << "HEADLESS: --gdb takes a port (0: the system picks one)" << std::endl; return 2; }
			const long port = std::strtol(argv[2], nullptr, 10);
			if(port < 0 || port > 65535) { std::cerr << "HEADLESS: --gdb " << argv[2] << ": not a TCP port" << std::endl; return 2; }
			// Only this machine by default: the stub reads and writes the emulated machine for whoever connects.
			std::string host = "127.0.0.1";
			debug::LoadOptions load;
			for(int i = 3; i < argc; i += 2)
			{
				const std::string option = argv[i];
				if(i + 1 >= argc) { std::cerr << "HEADLESS: --gdb's " << option << " takes a value" << std::endl; return 2; }
				const std::string value = argv[i + 1];
				if(option == "--host") host = value;
				else if(option == "--bios") load.bios = value;
				else if(option == "--disc") load.disc = value;
				else if(option == "--ip") load.ip = value;
				else if(option == "--cart") load.cart = value;
				else if(option == "--address") { load.hasAddress = true; load.address = static_cast<uint32_t>(std::strtoul(value.c_str(), nullptr, 16)); }
				else { std::cerr << "HEADLESS: --gdb takes --host <IPv4>, --bios <file>, --disc <disc, folder or ELF>, --ip <IP.BIN>, --address <hex> and --cart <name>, not " << option << std::endl; return 2; }
			}
			debug::Session session;
			try
			{
				const debug::DiscInfo info = session.load(load);
				std::cerr << "GDB: loaded " << (info.title.empty() ? std::string("(no disc)") : info.title) << std::endl;
			}
			catch(const debug::DebugError& e) { std::cerr << "HEADLESS: " << e.what() << std::endl; return 2; }
			return debug::serveGdb(session, host, static_cast<uint16_t>(port), std::cerr);
		}
		// --se-live [endpoint] (#34): Saturn Explorer's live protocol on a named pipe (Windows) or a Unix socket, so its
		// released client attaches unchanged (debug/se_live.h). "default" is the endpoint the client opens by itself.
		if(argc >= 2 && std::string(argv[1]) == "--se-live")
		{
			debug::SeLiveOptions live;
			debug::LoadOptions load;
			AlertsOptions alertsOptions;    // --alerts, --annotate (#8): their lines are Saturn Explorer's log too
			bool logLines = false;
			int i = 2;
			if(i < argc && std::string(argv[i]).rfind("--", 0) != 0)
			{
				if(std::string(argv[i]) != "default") live.endpoint = argv[i];
				i++;
			}
			for(; i < argc; i++)
			{
				const std::string option = argv[i];
				if(option == "--paused") { live.paused = true; continue; }
				if(option == "--max-speed") { live.realtime = false; continue; }
				if(option == "--log") { logLines = true; continue; }
				if(std::string error; takeAlertOption(argc, argv, i, alertsOptions, error))
				{
					if(!error.empty()) { std::cerr << "HEADLESS: " << error << std::endl; return 2; }
					continue;
				}
				if(i + 1 >= argc) { std::cerr << "HEADLESS: --se-live's " << option << " takes a value" << std::endl; return 2; }
				const std::string value = argv[++i];
				if(option == "--bios") load.bios = value;
				else if(option == "--disc") load.disc = value;
				else if(option == "--ip") load.ip = value;
				else if(option == "--cart") load.cart = value;
				else if(option == "--address") { load.hasAddress = true; load.address = static_cast<uint32_t>(std::strtoul(value.c_str(), nullptr, 16)); }
				else if(option == "--frames") live.frames = std::strtoll(value.c_str(), nullptr, 10);
				else if(option == "--frame-hashes") live.frameHashes = value;
				else { std::cerr << "HEADLESS: --se-live takes --bios <file>, --disc <disc, folder or ELF>, --ip <IP.BIN>, --address <hex>, --cart <name>, --frames <n>, --frame-hashes <file>, --paused, --max-speed, --log and the alerts' options, not " << option << std::endl; return 2; }
			}
			// The alerts outlive the session, which feeds them.
			std::unique_ptr<Alerts> alerts;
			if(alertsOptions.on)
				alerts = std::make_unique<Alerts>(alertsOptions, false, [logLines](const std::string& line) {
					debug::runLog().add(debug::LogLevel::INFO, line);
					if(logLines) printLogLine(line);
				});
			debug::Session session;
			if(alerts) session.setEventWatch(&alerts->watch());
			try
			{
				const debug::DiscInfo info = session.load(load);
				std::cerr << "SE-LIVE: loaded " << (info.title.empty() ? std::string("(no disc)") : info.title) << std::endl;
			}
			catch(const debug::DebugError& e) { std::cerr << "HEADLESS: " << e.what() << std::endl; return 2; }
			// The session is paused after a load; the tap runs it unless --paused holds it for a client.
			session.resume();
			return debug::serveSeLive(session, live, std::cerr);
		}
		if(argc < 4)
		{
			std::cerr << "Usage: " << argv[0] << " <game folder, .cue or .chd> <frames> <bios file> [--trace [dumpFrame]] [--events=F0-F1] [--events-sound[=FIRST-LAST]] [--png <file>] [--input <file.json>] [--dump <dir>] [--audio <file.wav>] [--smem <8 hex digits>] [--smem-file <file>] [--cart none|backup-4m|backup-8m|backup-16m|backup-32m|ram-1m|ram-4m|ram-4m-saroo|ar|netlink] [--backup <file>] [--cart-backup <file>] [--cart-flash <file>] [--backup-keep] [--comms-link <port>] [--modem-line <port>] [--modem-call <port>] [--modem-rate <bit/s>] [--modem-lag <ms>] [--unformatted] [--full-names] [--sci-in <file> | --sci-port master:<port>[,slave:<port>] | --sci-link listen:<port>|connect:<port>] [--sci-out <file> [--sci-until <line> | --sci-until-prefix <start> [--sci-until-then <line>]...]...] [--mednafen-debug <file>] [--zones <file>] [--heaps <file> --heaps-elf <elf> [--heaps-video on]] [--counts <file>] [--profile <frame>:<file>] [--vdp2-reads <file>] [--scsp-keys <file>] [--dsp-ring-notices] [--frame-hashes <file> [--compose-inline]] [--scu-dsp-trace <file>] [--scu-dsp-trace-max <lines>] [--scu-dsp-break <pc, hex>[:<word, hex>]] [--scu-dsp-from <frame>] [--save-state <frame>:<file>] [--load-state <file>] [--power-on-first <disc>:<frames>] [--cdblock-firmware <file>] [--drive console|ode|saroo] [--drive-disc <disc>] [--record <file>] [--replay <file>] [--log]" << std::endl;
			std::cerr << "       " << argv[0] << " --mcp [--bios <file>] [--cart <name>] [--files <folder>] [--proposals <dir>] [--gh <full path of gh> --gh-repo <owner/name>] [--alerts] [--annotate <url> ...]: speak the Model Context Protocol over stdio, the debugging contract's calls as its tools; propose_issue writes into --proposals and files with --gh only when both are given (#7); the files a client names are inside --files, or the current folder when it holds a CMakeLists.txt (#357)" << std::endl;
			std::cerr << "       " << argv[0] << " --gdb <port> --bios <file> [--disc <disc, folder or ELF>] [--ip <IP.BIN>] [--address <hex>] [--cart <name>] [--host <IPv4>]: serve gdb's remote protocol on that TCP port (0: the system picks one, said on stderr), on 127.0.0.1 unless --host says otherwise; the SH-2s are threads 1 (master) and 2 (slave); monitor frame, run-to <frame> and hash (cheviman/saturn-fullset#688)" << std::endl;
			std::cerr << "       " << argv[0] << " --se-live [<pipe name or socket path> | default] --bios <file> [--disc <disc, folder or ELF>] [--ip <IP.BIN>] [--address <hex>] [--cart <name>] [--frames <n>] [--frame-hashes <file>] [--paused] [--max-speed] [--log] [--alerts] [--annotate <url> ...]: serve Saturn Explorer's live protocol (v25, its release v1.4) for its client to attach to, on \\\\.\\pipe\\SaturnExplorer (Windows) or /tmp/saturn_explorer.sock by default; frames at the machine's rate unless --max-speed; --frames ends after that many and says the hashes; --frame-hashes writes --frame-hashes' line with the state's hash after it (#34)" << std::endl;
			std::cerr << "  --events-sound[=FIRST-LAST]: inside --events' frames, one \"ev s<r|w><bytes> a= v= by= pc= c= mc=\" line too for each read and write of sound RAM (05A00000H-05A7FFFFH) by an SH-2 or the SCU, and each write of the 68000's there; by= master, slave, scu-dma, scu-dsp or 68k, c= its own cycles, mc= the master's; FIRST-LAST, offsets in hex, keeps those bytes only; the program sees the same machine with or without it (#353)" << std::endl;
			std::cerr << "  --audio: the SCSP's output as a 32-bit float stereo WAV at 44,100 Hz, float so the samples keep the engine's bits (diag/audio-hash.mjs's hash, #21)" << std::endl;
			std::cerr << "  --smem: the SMPC's 4 bytes of battery-backed memory at power-on, SMEM1 first as INTBACK returns them in OREG12-15 (ST-169-R1 p.41); without it they are 0, a console with no battery (p.44) (#33)" << std::endl;
			std::cerr << "  --smem-file: the battery: SMEM at power-on comes from the file (4 bytes; a missing file is 0, a battery just put in), and after the last frame the file gets SMEM as the run left it, so what the BIOS or the program wrote with SETSMEM is there for the next run; --smem, if given too, replaces the file's bytes at power-on (#33)" << std::endl;
			std::cerr << "  --cart: that backup cartridge in the slot instead of the one the disc's serial asks for (#32); none: the slot empty (#38); ram-1m, ram-4m: a RAM cartridge, its DRAM in --dump's cart-dram.bin (cheviman/saturn-fullset#388); ram-4m-saroo: ram-4m as a SAROO serves it, late for some reads with CS0's external wait off (#228); ar: the Action Replay, its two AT29C010A flash chips (erased), its Comms Link and its 4 MB of DRAM in cart-dram.bin (#295); netlink: the NetLink modem, its 16550 UART at 0x25895001 once the SMPC's command 0x0A powers it (#355)" << std::endl;
			std::cerr << "  --backup, --cart-backup: the internal and the cartridge's backup memory, loaded from the image at power-on when the file exists and written to it at the end (#32); an image that changed is said on stderr (#358)" << std::endl;
			std::cerr << "  --backup-keep: the images of --backup, --cart-backup and --cart-flash are loaded and never written, so the next run starts from the same memories (#358)" << std::endl;
			std::cerr << "  --cart-flash: with --cart ar, the Action Replay's 256 KB of flash (the even byte chip 0), loaded from the image at power-on when the file exists and written to it at the end when a program cycle changed it (#316)" << std::endl;
			std::cerr << "  --comms-link: with --cart ar, the PC side of the Comms Link on TCP 127.0.0.1:<port> (0: the system picks one, said on stderr), which the run waits for before it starts: each byte the PC program sends is one the PC writes to the card, the next one after the Saturn answers, and each byte the Saturn writes to OUTPUT is sent to it; when its bytes arrive is the host's time, so two runs needn't be equal (#317)" << std::endl;
			std::cerr << "  --modem-line: with --cart netlink, the modem's phone line: a number dialled is answered by the PC program listening on TCP 127.0.0.1:<port> (nothing listening: NO CARRIER), and the call's bytes are that connection's; --modem-rate: the line's rate in bit/s (28800), a byte taking 10 bit times; --modem-lag: its delay in each direction, in ms (0). The bytes go at these times in the machine's time, but when the PC's arrive is the host's, so two runs needn't be equal. Without --modem-line and --modem-call there is no line: NO DIALTONE (#355)" << std::endl;
			std::cerr << "  --modem-call: with --cart netlink, a call that comes in: the PC program that connects to TCP 127.0.0.1:<port> (0: the system picks one, said on stderr) is the caller, which the run waits for before it starts; the modem says RING until it answers (ATA, or S0's count) or the program closes the connection, what it sent before the answer waiting for it; when it closes is the host's time (#364)" << std::endl;
			std::cerr << "  --unformatted: both backup memories start as nothing has formatted them, so formatting them is the BIOS's own work (#32)" << std::endl;
			std::cerr << "  --full-names: a disc folder's image takes full ISO 9660 names in its primary volume, as satdisc iso --full-names writes it (saturn_add_disc's ISO9660_FULL_NAMES); without it, Level 1 (cheviman/saturn-fullset#248)" << std::endl;
			std::cerr << "  --sci-out: each character the SH-2s' SCI shifts out, one text line \"<frame> <master|slave> <cycle> <byte>\": the cycle its last stop bit ended on that CPU's counter (--trace's mc=/sc=), the byte in hex; text, so a diff or a grep reads it and one file keeps both CPUs apart (#31)" << std::endl;
			std::cerr << "  --sci-in: the characters on the SH-2s' RxD, in --sci-out's lines \"<frame> <master|slave> <cycle> <byte> [bit=<cycles>] [format=<7|8><N|E|O><1|2>] [mpb=1] [stop=0]\" (#348)" << std::endl;
			std::cerr << "  --sci-port: each SH-2's SCI on a TCP port of 127.0.0.1, raw bytes both ways (0: the system picks one, said on stderr); the run never waits for the client (#348)" << std::endl;
			std::cerr << "  --sci-link: two chevoz_headless joined, TxD to RxD, a scanline behind: one gives listen:<port>, the other connect:<port> (#348)" << std::endl;
			std::cerr << "  --sci-until: with --sci-out, the run stops at the end of the frame in which either SH-2's SCI first sends that line, ended by \"\\n\" (a \"\\r\" before it ends it too): the same run cut sooner, every character of that frame in the file; <frames> stays the cap, and a line on stderr says which stopped it (cheviman/saturn-fullset#621)" << std::endl;
			std::cerr << "  --sci-until-prefix: as --sci-until, for a line that begins with that text (one that ends on the values it measured); --sci-until-then: the line the CPU must send right after the last --sci-until or --sci-until-prefix's (Unity's summary, then OK); each --sci-until or --sci-until-prefix is a wait of its own, and the run stops at the end of the frame in which the last of them came (each CPU's own last line); a line ends one wait at most, so a wait given twice needs its line twice (#257)" << std::endl;
			std::cerr << "  --mednafen-debug: every byte the SH-2s write to CS0's 0x02100001 (0x22100001), where libjanus's DBGIO_DEV_MEDNAFEN_DEBUG device puts its text, raw and in order; the program sees the same bus with or without it (#62)" << std::endl;
			std::cerr << "  --zones: the program's profiling zones (Janus's <sys/profile.h>, built with PROFILE), each one's length in cycles of the SH-2 that ran it, as a Perfetto (Chrome trace JSON) file with V-blank in and the VDP1's drawings on the same timeline; the program sees the same bus with or without it (cheviman/saturn-fullset#693)" << std::endl;
			std::cerr << "  --heaps with --heaps-elf: the heaps of the program whose ELF is given (Janus's, mm/mm_layout.h), after every frame their used and free bytes, largest free block and block counts, and at the end each block in use with the function that asked for it, as JSON; the run is the same with or without it; --heaps-video on adds each frame's bytes of VDP1 VRAM, VDP2 VRAM and colour RAM that the chips read, as vram_map counts them, and the bytes of sound RAM written since the run began, which is much slower (#263)" << std::endl;
			std::cerr << "  --counts: every frame, each SH-2's instructions, cycles, instruction cache misses, fetches the cache wasn't asked for, idle cycles and exception handling's cycles, two text lines \"<frame> <master|slave> ...\" (cpu_counts.h has the format); the frame is --frame-hashes's number; the program sees the same bus with or without it (#292)" << std::endl;
			std::cerr << "  --profile <frame>:<file>: the cycles each SH-2 spent at each PC in that frame (--frame-hashes's number), the fetch, the cache misses and the bus's waits counted at the instruction they hold, one line \"<master|slave> <pc> <instructions> <cycles> <fetch-misses> <idle> <exceptions>\" each; tools/profile_symbols.py sums them by symbol from the ELF; the program sees the same bus with or without it (#229)" << std::endl;
			std::cerr << "  --vdp2-reads: after every frame, each screen the VDP2's cycle patterns or ZMCTL leave without the VRAM reads it needs, one text line \"<frame> <screen> <read> <drawn|left-out> <detail>\" (ST-058-R2 Tables 3.2-3.4, 5.2 and p. 61; vdp2_reads.h has the format) (#25, #55)" << std::endl;
			std::cerr << "  --frame-hashes: every frame composed as --png composes it, one text line \"<frame> <FNV-1a 32 of the RGBA, 8 hex digits> <width>x<height>\", the line chevoz --frame-hashes writes from its window (#88)" << std::endl;
			std::cerr << "  --compose-inline: --frame-hashes composes each frame on the core's own thread instead of the composing thread: the same lines, for measuring the thread (#162)" << std::endl;
			std::cerr << "  --save-state <frame>:<file>: the whole machine written to <file> once <frame> frames have run (#91)" << std::endl;
			std::cerr << "  --power-on-first <disc>:<frames>: the same process first powers on with that disc and runs it that many frames, then powers on again for this run, which must print what a fresh process prints (#130)" << std::endl;
			std::cerr << "  --load-state <file>: the run goes on from a state --save-state or chevoz wrote, with the same BIOS and disc (and --drive-disc); <frames> is then the frame it stops at" << std::endl;
			std::cerr << "  --drive console|ode|saroo: the high-level CD block's drive: the console's own with its measured times (the default), an ODE in its place (seeks and authentication at once), or a SAROO (the ODE's, and nine commands answered with CMOK only and command answers and data sectors 7 times as fast) (#235, #254, #333)" << std::endl;
			std::cerr << "  --drive-disc <disc>: a second disc (a folder, .cue, .chd, .iso, .bin or .img) the console's own drive holds from the program's first CDOFF on, as an audio CD in the drive of a console whose program booted from a SAROO: the CD block CDON releases finds it as it finds the disc at power on; once, a later CDOFF keeps it; a state saved with it loads only with the same second disc (#299, #312)" << std::endl;
			std::cerr << "  --log: each line a program prints over an SH-2's SCI on stderr as it ends, \"sci master f=N: text\" (#92), and the alerts' lines (#8)" << std::endl;
			std::cerr << "  --record <file>: the run's input written as it goes, one JSON line per frame whose input changed: the fields --input set and what the SMPC hands the program for each port, its peripheral IDs and data (ST-169-R1 figure 3.10), after a header with the disc, the BIOS, the emulator and the state the run started from (headless/replay.h has the format) (#261)" << std::endl;
			std::cerr << "  --replay <file>: the input of a --record file fed back in its frames, through --input's fields, instead of --input's; every frame, the bytes the SMPC hands are checked against the recording's, and a difference is a FAIL; a recording made from a state needs the same --load-state, and one made with other backup memories the same images (--backup, --cart-backup, --cart-flash); its cartridge and region are taken from it when --cart says nothing (#261)" << std::endl;
			std::cerr << "  --log-source mmio|cdblock|loader (once each, any mode): that source's lines on stderr as they happen (off without it): the radar's first access to each address the emulator doesn't consume, the CD block's commands, and what the loader puts in the machine (#92)" << std::endl;
			std::cerr << "  --log-chip <chip>, --log-frames <first>[-<last>]: of the log's lines on stderr, those that name the chip (master, slave, 68000, SCU, VDP1, VDP2, SCSP, SMPC, \"CD block\") and those of those frames (#92)" << std::endl;
			std::cerr << "  --alerts: a line of the run's log (--log, the MCP's log, Saturn Explorer's) for each SH-2 that waits on an address nothing changes for --alert-wait-frames frames (300 by default), with its chip and register, for each undefined instruction and for each write no device takes, one for each PC and address, 32 at most; the program sees the same machine with or without it (#8)" << std::endl;
			std::cerr << "  --alert <kind>=off|log|stop: what is done with a kind of alert (stuck-wait, illegal-opcode, unknown-write, address-error, watchdog-reset, vdp1-bad-command, vdp1-overload, dma-vdp1-list, vram-out-of-range, scu-dsp-undefined, dma-bad-transfer, rom-write, sound-ram-overrun, cd-command-overlap, cd-buffer-full, unknown-command, cpu-halted-or-asleep, 68k-dead, pulse; log by default, pulse off), and --alerts on; stop ends the run at that frame's end (a debugging session pauses) and writes a dump of the machine into --alert-dump's folder, alert-dumps by default (#92)" << std::endl;
			std::cerr << "  --annotate <url>: with --alerts, each event's context sent to an OpenAI-style server on this machine (http://127.0.0.1:<port>[/v1/chat/completions]; no other host is taken) and its answer written to the log, never run; --annotate-timeout seconds for each (120), --annotate-model its \"model\", --annotate-no-image without the screenshot. --annotate-code adds the instructions around the PC: with a commercial game loaded that is the game's own code (#8)" << std::endl;
			std::cerr << "  --scsp-keys: every key on and off a slot takes, and every write of a sounding slot's pitch, level or place (cheviman/saturn-fullset#203), keyed on or in its release, and every release's end (cheviman/saturn-fullset#208), one text line \"<frame> <sample> <on|off|set|end> <slot> <the slot's 16 register words>\", sample being the index in --audio's WAV of the first sample after it (scsp_keys.h has the format) (#61)" << std::endl;
			std::cerr << "  --dsp-ring-notices: a line on stderr when the SCSP's DSP writes its ring buffer over sound RAM that a CPU or the SCU's DMA wrote since the DSP's program (MPRO) or its RBP and RBL were set, once for each program and ring: the frame, the byte, who had written it and the ring; the run's end says how many there were (#328)" << std::endl;
			return 2;
		}

		const std::string gamePath = argv[1];
		const int maxFrames = std::atoi(argv[2]);
		const std::string biosPath = argv[3];
		// --trace: one state line per frame (emu/tests/compare/trace.mjs prints the same from the JS), nothing else
		const bool traceMode = argc > 4 && std::string(argv[4]) == "--trace";
		// --events=F0-F1 (#29): inside those frames, one "ev" line per chip register access and per
		// interrupt the master takes, with its PC and cycles (trace.mjs prints the same from the JS)
		int eventFrom = -1, eventTo = -1;
		for(int i = 4; i < argc; i++)
			if(std::sscanf(argv[i], "--events=%d-%d", &eventFrom, &eventTo) == 2) break;
			else eventFrom = eventTo = -1;
		// --events-sound (#353): sound RAM's accesses among those lines; FIRST-LAST, in hex, only those offsets
		bool eventSound = false;
		uint32_t soundFirst = 0, soundLast = 0x7FFFF;
		for(int i = 4; i < argc; i++)
		{
			const std::string a = argv[i];
			if(a.rfind("--events-sound", 0) != 0) continue;
			eventSound = true;
			if(a.size() > 14 && std::sscanf(argv[i], "--events-sound=%x-%x", &soundFirst, &soundLast) != 2)
			{
				std::cerr << "HEADLESS: " << a << " is not --events-sound=FIRST-LAST, two offsets of sound RAM in hex" << std::endl;
				return 2;
			}
		}
		const int dumpFrame = argc > 5 && argv[5][0] != '-' ? std::atoi(argv[5]) : -1;
		// --png <file> (#35): after the last frame, the frame as sdk/tests/frame.mjs writes it
		std::string pngPath;
		for(int i = 4; i + 1 < argc; i++)
			if(std::string(argv[i]) == "--png") { pngPath = argv[i + 1]; break; }
		// --input <file.json> and --dump <dir> (#36): sdk/tests/frame.mjs's, so sdk/tests/framecheck.py runs
		// the SDK's frame checks on either emulator with the same arguments: the input steps set bus fields
		// before their frame, the dump is the chips' memories after the last one.
		// --audio <file.wav> (#21): the SCSP's output of every frame run, as a 32-bit float stereo WAV at 44,100 Hz.
		// Float and not 16-bit: the samples keep the bits the engine produced, so the file reproduces
		// diag/audio-hash.mjs's hash and a difference between emulators is not rounded away (docs/decisions.md).
		// --smem <8 hex digits> and --smem-file <file> (#33): the SMPC's SMEM at power-on, and the file that keeps it
		// between runs. The file is written at the end of the run, not at each SETSMEM: SETSMEM already keeps the
		// bytes for the rest of the run (system_bus.cpp), and the battery only matters at the next power-on, so one
		// write after the last frame keeps the run itself untouched (docs/decisions.md).
		// --cart, --backup, --cart-backup and --unformatted (#32): the backup memories a program saves to (cheviman/saturn-fullset#35 checks
		// its output with them). Native only: htmlsaturn and sdk/tests/frame.mjs stay as they are (22-11-2026).
		// --sci-out <file> (#31): every character the SCI of either SH-2 shifts out (sci_out.h has the format).
		// --sci-until <line> (cheviman/saturn-fullset#621): with --sci-out, the run stops at the end of the frame in which either SH-2 first
		// sends that line (sci_out.h's SciLineWatch): most of an SDK check's frames came after its program's last line.
		// --sci-until-prefix <start> and --sci-until-then <line> (#257): a wait for a line that begins with the text, for a
		// program's last line that holds what it measured, and the line that must come right after the last wait's,
		// on the same CPU, for a last line the program also sends before its end (Unity's "OK"). Each --sci-until or
		// --sci-until-prefix is a wait, and the run stops at the end of the frame in which every wait has come: a
		// program whose CPUs race to their ends gives each CPU's last line.
		// Nothing of the machine changes, the same run is cut sooner; <frames> is the cap. A run that reaches the cap
		// without the line says so on the log, and exits as a run without the option does: the test that reads the
		// file judges a line that never came, as it did before.
		// --mednafen-debug <file> (#62): the bytes written to the Mednafen debug port, 0x02100001 (mednafen_debug.h).
		// --zones <file> (cheviman/saturn-fullset#693): the profiling zones' starts and ends, per SH-2, as a Perfetto file (zones_out.h).
		// --vdp2-reads <file> (#25): the screens the cycle patterns or ZMCTL leave without their reads, every frame
		// (vdp2_reads.h has the format). Native only: htmlsaturn stays fixed since 22-11-2026.
		// --scu-dsp-trace <file>, --scu-dsp-trace-max <lines>, --scu-dsp-break <pc> and --scu-dsp-from <frame> (cheviman/saturn-fullset#49):
		// the SCU DSP's commands as it executes them, and its state each time it reaches an address, into --dump's
		// folder, both from a frame on (scu_dsp_out.h has the formats). --dump itself has the DSP's state after the
		// last frame.
		// --record <file> and --replay <file> (#261): the run's input written frame by frame, and played back
		// (headless/replay.h). They are read and written around --input's steps, so --record records a scripted
		// --input run as well as a replay, and a replay feeds the bus through the same fields --input sets.
		std::string recordPath, replayPath;
		std::string inputPath, dumpDir, audioPath, smemArg, smemPath, cartName, backupPath, cartBackupPath, cartFlashPath, commsLinkArg, modemLineArg, modemCallArg, modemRateArg, modemLagArg, sciOutPath, sciInPath, sciPortArg, sciLinkArg, mednafenDebugPath, zonesPath, vdp2ReadsPath, scspKeysPath, frameHashesPath, saveStateArg, loadStatePath, heapsPath, heapsElfPath, heapsVideoArg;
		// --power-on-first <disc>:<frames> (#130): before this run, the same process powers the machine on with another
		// disc and the same BIOS and runs it that many frames, quietly; then this run powers on (machine::build takes
		// that machine apart) and runs as it does in a fresh process. What it prints must be a fresh process's, byte for
		// byte: the power-on again that chevoz's window and a libretro frontend (#93) change the disc with.
		std::string powerOnFirstArg;
		// The waits in the order given: then's line joins the wait before it (sci_out.h's SciOutWriter).
		struct SciUntilArg
		{
			bool then;
			SciLine line;
		};
		std::vector<SciUntilArg> sciUntil;
		// --cdblock-firmware <file> (#179): the CD block run low level on its SH-1 board, with this 64 KB firmware
		// image; without it, or with a file that can't be read, the high-level CD block, and the log says which.
		std::string cdblockFirmwarePath;
		// --counts <file> (#292) and --profile <frame>:<file> (#229): the SH-2s' counters (cpu_counts.h).
		std::string countsPath, profileArg;
		// --drive-disc <disc> (#299): the disc the console's own drive holds from the program's first CDOFF on.
		std::string driveDiscPath;
		// --drive console|ode (#235, #254): the high-level CD block's drive, the console's own with its measured times
		// (the default) or an ODE in its place, the drive the native had before 15-12-2026.
		std::string driveArg = cdDriveSaroo ? "saroo" : cdDriveOde ? "ode" : "console";
		std::string scuDspTracePath, scuDspTraceMaxArg, scuDspBreakArg, scuDspFromArg;
		for(int i = 4; i + 1 < argc; i++)
		{
			if(std::string(argv[i]) == "--input") inputPath = argv[i + 1];
			else if(std::string(argv[i]) == "--dump") dumpDir = argv[i + 1];
			else if(std::string(argv[i]) == "--audio") audioPath = argv[i + 1];
			else if(std::string(argv[i]) == "--cart") cartName = argv[i + 1];
			else if(std::string(argv[i]) == "--backup") backupPath = argv[i + 1];
			else if(std::string(argv[i]) == "--cart-backup") cartBackupPath = argv[i + 1];
			else if(std::string(argv[i]) == "--cart-flash") cartFlashPath = argv[i + 1];
			else if(std::string(argv[i]) == "--comms-link") commsLinkArg = argv[i + 1];
			else if(std::string(argv[i]) == "--modem-line") modemLineArg = argv[i + 1];
			else if(std::string(argv[i]) == "--modem-call") modemCallArg = argv[i + 1];
			else if(std::string(argv[i]) == "--modem-rate") modemRateArg = argv[i + 1];
			else if(std::string(argv[i]) == "--modem-lag") modemLagArg = argv[i + 1];
			else if(std::string(argv[i]) == "--smem") smemArg = argv[i + 1];
			else if(std::string(argv[i]) == "--smem-file") smemPath = argv[i + 1];
			else if(std::string(argv[i]) == "--sci-out") sciOutPath = argv[i + 1];
			else if(std::string(argv[i]) == "--sci-in") sciInPath = argv[i + 1];
			else if(std::string(argv[i]) == "--sci-port") sciPortArg = argv[i + 1];
			else if(std::string(argv[i]) == "--sci-link") sciLinkArg = argv[i + 1];
			else if(std::string(argv[i]) == "--sci-until") sciUntil.push_back({false, {argv[i + 1], false}});
			else if(std::string(argv[i]) == "--sci-until-prefix") sciUntil.push_back({false, {argv[i + 1], true}});
			else if(std::string(argv[i]) == "--sci-until-then") sciUntil.push_back({true, {argv[i + 1], false}});
			else if(std::string(argv[i]) == "--mednafen-debug") mednafenDebugPath = argv[i + 1];
			else if(std::string(argv[i]) == "--zones") zonesPath = argv[i + 1];
			else if(std::string(argv[i]) == "--heaps") heapsPath = argv[i + 1];
			else if(std::string(argv[i]) == "--heaps-elf") heapsElfPath = argv[i + 1];
			else if(std::string(argv[i]) == "--heaps-video") heapsVideoArg = argv[i + 1];
			else if(std::string(argv[i]) == "--vdp2-reads") vdp2ReadsPath = argv[i + 1];
			else if(std::string(argv[i]) == "--scsp-keys") scspKeysPath = argv[i + 1];
			else if(std::string(argv[i]) == "--frame-hashes") frameHashesPath = argv[i + 1];
			else if(std::string(argv[i]) == "--scu-dsp-trace") scuDspTracePath = argv[i + 1];
			else if(std::string(argv[i]) == "--scu-dsp-trace-max") scuDspTraceMaxArg = argv[i + 1];
			else if(std::string(argv[i]) == "--scu-dsp-break") scuDspBreakArg = argv[i + 1];
			else if(std::string(argv[i]) == "--scu-dsp-from") scuDspFromArg = argv[i + 1];
			else if(std::string(argv[i]) == "--save-state") saveStateArg = argv[i + 1];
			else if(std::string(argv[i]) == "--load-state") loadStatePath = argv[i + 1];
			else if(std::string(argv[i]) == "--power-on-first") powerOnFirstArg = argv[i + 1];
			else if(std::string(argv[i]) == "--cdblock-firmware") cdblockFirmwarePath = argv[i + 1];
			else if(std::string(argv[i]) == "--drive") driveArg = argv[i + 1];
			else if(std::string(argv[i]) == "--counts") countsPath = argv[i + 1];
			else if(std::string(argv[i]) == "--profile") profileArg = argv[i + 1];
			else if(std::string(argv[i]) == "--drive-disc") driveDiscPath = argv[i + 1];
			else if(std::string(argv[i]) == "--record") recordPath = argv[i + 1];
			else if(std::string(argv[i]) == "--replay") replayPath = argv[i + 1];
		}
		if(driveArg != "console" && driveArg != "ode" && driveArg != "saroo")
		{
			std::cerr << "HEADLESS: --drive: " << driveArg << " is not console, ode or saroo" << std::endl;
			return 2;
		}
		cdDriveOde = driveArg != "console";
		cdDriveSaroo = driveArg == "saroo";
		long scuDspFrom = 0;
		if(!scuDspFromArg.empty())
		{
			try { scuDspFrom = std::stol(scuDspFromArg); } catch(const std::exception&) { scuDspFrom = -1; }
			if(scuDspFrom < 0) { std::cerr << "HEADLESS: --scu-dsp-from: " << scuDspFromArg << " is not a frame" << std::endl; return 2; }
		}
		long scuDspTraceMax = SCU_DSP_TRACE_LINES;
		if(!scuDspTraceMaxArg.empty())
		{
			try { scuDspTraceMax = std::stol(scuDspTraceMaxArg); } catch(const std::exception&) { scuDspTraceMax = -1; }
			if(scuDspTraceMax < 0) { std::cerr << "HEADLESS: --scu-dsp-trace-max: " << scuDspTraceMaxArg << " is not a count of lines" << std::endl; return 2; }
		}
		// The DSP's program counter is 8 bits (SCU User's Manual 4.1, p. 76).
		long scuDspBreakPc = -1;
		long long scuDspBreakWord = -1;
		if(!scuDspBreakArg.empty())
		{
			// <pc>, or <pc>:<word>: the command the address must hold (scu_dsp_out.h).
			const size_t colon = scuDspBreakArg.find(':');
			const std::string pcText = scuDspBreakArg.substr(0, colon);
			size_t used = 0;
			try { scuDspBreakPc = std::stol(pcText, &used, 16); } catch(const std::exception&) { scuDspBreakPc = -1; }
			if(scuDspBreakPc < 0 || scuDspBreakPc > 0xFF || used != pcText.size())
			{
				std::cerr << "HEADLESS: --scu-dsp-break: " << pcText << " is not an address, 0 to FF" << std::endl;
				return 2;
			}
			if(colon != std::string::npos)
			{
				const std::string wordText = scuDspBreakArg.substr(colon + 1);
				try { scuDspBreakWord = std::stoll(wordText, &used, 16); } catch(const std::exception&) { scuDspBreakWord = -1; }
				if(scuDspBreakWord < 0 || scuDspBreakWord > 0xFFFFFFFFLL || used != wordText.size())
				{
					std::cerr << "HEADLESS: --scu-dsp-break: " << wordText << " is not a command's word, 8 hex digits" << std::endl;
					return 2;
				}
			}
			if(dumpDir.empty()) { std::cerr << "HEADLESS: --scu-dsp-break writes into --dump's folder: give --dump too" << std::endl; return 2; }
		}
		// An option with no value after it is a usage error, not an option left out: a run that silently started
		// with a cold SMEM would be taken for one that started with the bytes asked for.
		if(std::string(argv[argc - 1]) == "--smem" || std::string(argv[argc - 1]) == "--smem-file"
			|| std::string(argv[argc - 1]) == "--sci-until" || std::string(argv[argc - 1]) == "--sci-until-prefix"
			|| std::string(argv[argc - 1]) == "--sci-until-then"
			|| std::string(argv[argc - 1]) == "--sci-in" || std::string(argv[argc - 1]) == "--sci-port" || std::string(argv[argc - 1]) == "--sci-link")
		{
			std::cerr << "HEADLESS: " << argv[argc - 1] << " needs a value" << std::endl;
			return 2;
		}
		Smem smemPowerOn{};
		bool smemFileExisted = false;
		if(!smemPath.empty())
		{
			try { smemPowerOn = readSmemFile(smemPath, &smemFileExisted); }
			catch(const std::exception& e) { std::cerr << "HEADLESS: --smem-file: " << e.what() << std::endl; return 2; }
		}
		if(!smemArg.empty() && !parseSmem(smemArg, smemPowerOn))
		{
			std::cerr << "HEADLESS: --smem: " << smemArg << " is not 8 hex digits (SMEM1 to SMEM4)" << std::endl;
			return 2;
		}
		// The SCI's text is watched by --sci-out's writer: without the file there is nothing that reads the characters.
		if(!sciUntil.empty() && sciOutPath.empty())
		{
			std::cerr << "HEADLESS: --sci-until watches the SCI's characters --sci-out writes: give --sci-out too" << std::endl;
			return 2;
		}
		if(!sciUntil.empty() && sciUntil.front().then)
		{
			std::cerr << "HEADLESS: --sci-until-then is the line after a --sci-until's or --sci-until-prefix's: give one before it" << std::endl;
			return 2;
		}
		// --dsp-ring-notices (#328): the DSP's ring written over what the program put in sound RAM (scsp/ring_watch.h).
		bool dspRingNotices = false;
		AlertsOptions alertsOptions;    // --alerts, --annotate (#8)
		bool composeInline = false;
		// --backup-keep (#358): the backup images are a run's starting point and stay as they are.
		bool backupKeep = false;
		for(int i = 4; i < argc; i++)
			if(std::string(argv[i]) == "--unformatted") unformattedBackup = true;
			else if(std::string(argv[i]) == "--backup-keep") backupKeep = true;
			else if(std::string(argv[i]) == "--compose-inline") composeInline = true;
			else if(std::string(argv[i]) == "--full-names") fullNamesDisc = true;
			else if(std::string(argv[i]) == "--dsp-ring-notices") dspRingNotices = true;
			else if(std::string error; takeAlertOption(argc, argv, i, alertsOptions, error))
			{
				if(!error.empty()) { std::cerr << "HEADLESS: " << error << std::endl; return 2; }
			}
		if(!cartName.empty())
		{
			for(const CartOption& c : CART_OPTIONS)
				if(cartName == c.name) cartOverride = c.type;
			if(cartOverride == CART_BY_SERIAL)
			{
				std::cerr << "HEADLESS: --cart " << cartName << ": not a cartridge (none, backup-4m, backup-8m, backup-16m, backup-32m, ram-1m, ram-4m, ram-4m-saroo, ar or netlink)" << std::endl;
				return 2;
			}
		}
		// A run that writes the frame, the dump, a backup image, the SCI's output, the profiling zones (cheviman/saturn-fullset#693), the VDP2's reads or the SCSP's keys wants the state at exactly frame N, as frame.mjs
		// runs it: no hang detection, no wall clock, and stdout keeps only frame.mjs's lines (input, dump, FAIL).
		const bool frameMode = !pngPath.empty() || !inputPath.empty() || !dumpDir.empty() || !audioPath.empty()
			|| !backupPath.empty() || !cartBackupPath.empty() || !cartFlashPath.empty() || !commsLinkArg.empty() || !modemCallArg.empty() || !sciOutPath.empty() || !sciInPath.empty() || !sciPortArg.empty() || !sciLinkArg.empty() || !zonesPath.empty() || !vdp2ReadsPath.empty() || !scspKeysPath.empty() || !frameHashesPath.empty() || !scuDspTracePath.empty()
			|| !saveStateArg.empty() || !loadStatePath.empty() || !countsPath.empty() || !profileArg.empty()
			|| !recordPath.empty() || !replayPath.empty() || !heapsPath.empty();
		if(frameMode && maxFrames < 1) { std::cerr << "HEADLESS: <frames> must be a positive integer" << std::endl; return 2; }
		std::vector<InputStep> inputSteps;
		if(!inputPath.empty())
		{
			try { inputSteps = readInputSteps(inputPath, maxFrames); }
			catch(const std::exception& e) { std::cerr << "HEADLESS: " << e.what() << std::endl; return 2; }
		}
		// A replay ignores any other input: the recording is the whole of it, so --input beside it is refused rather
		// than one of them dropped in silence.
		InputReplay replay;
		if(!replayPath.empty())
		{
			if(!inputPath.empty()) { std::cerr << "HEADLESS: --replay feeds the input; --input can't join it" << std::endl; return 2; }
			try { replay.load(replayPath); }
			catch(const std::exception& e) { std::cerr << "HEADLESS: --replay " << e.what() << std::endl; return 2; }
			inputSteps = replay.steps();
			// The recording's cartridge, when --cart says none (replay.h's "machine").
			if(cartName.empty())
				for(const CartOption& c : CART_OPTIONS)
					if(replay.header().cart == c.name) cartOverride = c.type;
		}
		std::ostream& out = (traceMode || frameMode) ? std::clog : std::cout;

		out << "HEADLESS: BIOS = " << utf8Of(pathFromUtf8(biosPath).filename()) << std::endl;
		out << "HEADLESS: game = " << gamePath << std::endl;
		out << "HEADLESS: frame cap = " << maxFrames << std::endl;
		out << "HEADLESS: drive = " << driveArg << std::endl;
		if(cdblockFirmwarePath.empty()) out << "HEADLESS: CD block = high level (no --cdblock-firmware)" << std::endl;
		else
		{
			std::ifstream firmwareFile(pathFromUtf8(cdblockFirmwarePath), std::ios::binary);
			if(firmwareFile.is_open()) cdblockFirmware.assign(std::istreambuf_iterator<char>(firmwareFile), std::istreambuf_iterator<char>());
			if(cdblockFirmware.empty()) out << "HEADLESS: CD block = high level: --cdblock-firmware " << cdblockFirmwarePath << " can't be read" << std::endl;
			else out << "HEADLESS: CD block = SH-1 board, firmware " << utf8Of(pathFromUtf8(cdblockFirmwarePath).filename()) << std::endl;
		}

		if(!powerOnFirstArg.empty())
		{
			const size_t colon = powerOnFirstArg.rfind(':');
			char* end = nullptr;
			const long long n = colon == std::string::npos ? -1 : std::strtoll(powerOnFirstArg.c_str() + colon + 1, &end, 10);
			if(colon == std::string::npos || colon == 0 || n < 1 || *end != 0)
			{
				std::cerr << "HEADLESS: --power-on-first " << powerOnFirstArg << ": not <disc>:<frames>" << std::endl;
				return 2;
			}
			const std::string firstDisc = powerOnFirstArg.substr(0, colon);
			std::ifstream firstBios(pathFromUtf8(biosPath), std::ios::binary);
			if(!firstBios.is_open()) { std::cerr << "HEADLESS: failed to open BIOS file: " << biosPath << std::endl; return 2; }
			std::vector<uint8_t> firstBiosBytes((std::istreambuf_iterator<char>(firstBios)), std::istreambuf_iterator<char>());
			// The order below, as a run's: wired, the BIOS, SMEM, the disc and its cartridge, the CPUs' tracing; the
			// audio drained every frame, as --trace drains it.
			build();
			applyBios(utf8Of(pathFromUtf8(biosPath).filename()), firstBiosBytes.data(), firstBiosBytes.size());
			bus.smpcSmem = smemPowerOn;
			try { reader = loadDiscFromCue(pathFromUtf8(firstDisc)); }
			catch(const DiscError& e) { std::cerr << "HEADLESS: --power-on-first: " << e.what() << std::endl; return 2; }
			cpuSlave->tracing = true;
			cpu->tracing = true;
			AudioFrame firstAudio;
			for(long long f = 0; f < n; f++)
			{
				runFrame();
				drainAudio(bus.scspEngine, firstAudio);
			}
			out << "HEADLESS: powered on first with " << firstDisc << " for " << n << " frames" << std::endl;
		}

		build();   // the regions and the chips wired as a console (machine::build, #88); a second one powers off first (#130)

		// --- Boot: BIOS, disc, reset (same order as the browser) ---
		std::ifstream biosFile(pathFromUtf8(biosPath), std::ios::binary);
		if(!biosFile.is_open())
		{
			std::cerr << "HEADLESS: failed to open BIOS file: " << biosPath << std::endl;
			return 2;   // a load error, as frame.mjs's (#36)
		}
		std::vector<uint8_t> biosBytes((std::istreambuf_iterator<char>(biosFile)), std::istreambuf_iterator<char>());
		applyBios(utf8Of(pathFromUtf8(biosPath).filename()), biosBytes.data(), biosBytes.size());
		// SMEM at power-on (#33): the bus's constructor left it at 0, a console with no battery; nothing before the
		// first frame writes it, so this is what the BIOS's first INTBACK reads.
		bus.smpcSmem = smemPowerOn;
		if(!smemArg.empty() || !smemPath.empty())
			out << "HEADLESS: SMEM at power-on = " << smemText(smemPowerOn)
				<< (smemArg.empty() ? (smemFileExisted ? " (from --smem-file)" : " (--smem-file not there yet: 0)") : " (--smem)") << std::endl;

		out << "HEADLESS: detected region = " << currentRegion().name << " (esPal=" << (bus.isPal() ? "true" : "false") << ")" << std::endl;

		try { reader = loadDiscFromCue(pathFromUtf8(gamePath)); }
		catch(const DiscError& e) { std::cerr << "HEADLESS: " << e.what() << std::endl; exit(1); }
		const auto* info = reader->info();
		std::string regions;
		if(info) for(const auto& r : info->regions) regions += (regions.empty() ? "" : ",") + r;
		out << "HEADLESS: disc mounted -> " << ((info && !info->title.empty()) ? info->title : "(no header)")
			<< " | " << ((info && !info->productNumber.empty()) ? info->productNumber : "-")
			<< " | tracks: " << reader->tracks.size() << " | disc region: " << (regions.empty() ? "-" : regions) << std::endl;
		// The region the recording's run had, where the window's settings can choose one (applyRegion's three codes).
		if(!replayPath.empty() && !replay.header().region.empty())
		{
			const long code = std::strtol(replay.header().region.c_str(), nullptr, 16);
			const std::string mode = code == SystemBus::SMPC_AREA_JAPAN ? "japan" : code == SystemBus::SMPC_AREA_NA ? "north-america"
				: code == SystemBus::SMPC_AREA_EU_PAL ? "europe" : "";
			if(code != bus.areaCode && !mode.empty()) out << "HEADLESS: --replay: the recording's region, " << applyRegion(mode) << std::endl;
		}
		if(!driveDiscPath.empty())
		{
			try { putDriveDisc(pathFromUtf8(driveDiscPath)); }
			catch(const DiscError& e) { std::cerr << "HEADLESS: --drive-disc: " << e.what() << std::endl; exit(1); }
			out << "HEADLESS: drive disc from the first CDOFF -> " << driveDiscPath << " | tracks: " << driveDisc->tracks.size() << std::endl;
		}

		// The backup memories at power-on (#32): as the console leaves them unformatted with --unformatted (the
		// cartridge's was left so by loadDiscFromCue), then the images that exist over them.
		if(unformattedBackup) bus.blankBackup();
		if(!cartBackupPath.empty() && !(cart && cart->bupram))
		{
			std::cerr << "HEADLESS: --cart-backup: the slot has no backup cartridge (--cart backup-4m, backup-8m, backup-16m or backup-32m)" << std::endl;
			delete vdp2; delete vdp1;
			return 2;
		}
		if(!cartFlashPath.empty() && !(cart && !cart->flash.empty()))
		{
			std::cerr << "HEADLESS: --cart-flash: the slot has no cartridge with flash (--cart ar)" << std::endl;
			delete vdp2; delete vdp1;
			return 2;
		}
		// The flash as this run found it: the image is written only when a program cycle left it different (#316).
		std::vector<uint8_t> flashAtStart;
		// What a run without an image to load says, and what one that loads it says after its name.
		const std::string atTheEnd = backupKeep ? "kept: not written" : "written at the end";
		const std::string keptNote = backupKeep ? " (kept: not written)" : "";
		{
			std::string error;
			bool loaded = false;
			if(!cartFlashPath.empty())
			{
				flashAtStart = cart->flashImage();
				if(!readBackupImage(pathFromUtf8(cartFlashPath), flashAtStart.data(), flashAtStart.size(), loaded, error))
				{
					std::cerr << "HEADLESS: --cart-flash: " << error << std::endl;
					delete vdp2; delete vdp1;
					return 2;
				}
				cart->setFlashImage(flashAtStart);
				out << "HEADLESS: cartridge flash = " << (loaded ? cartFlashPath + keptNote : "(no image yet: erased, " + atTheEnd + (backupKeep ? ")" : " if programmed)")) << std::endl;
			}
			if(!backupPath.empty())
			{
				if(!readBackupImage(pathFromUtf8(backupPath), bus.backupRam.data(), bus.backupRam.size(), loaded, error))
				{
					std::cerr << "HEADLESS: --backup: " << error << std::endl;
					delete vdp2; delete vdp1;
					return 2;
				}
				out << "HEADLESS: internal backup memory = " << (loaded ? backupPath + keptNote : "(no image yet: the console's, " + atTheEnd + ")") << std::endl;
			}
			if(!cartBackupPath.empty())
			{
				if(!readBackupImage(pathFromUtf8(cartBackupPath), cart->buf.data(), cart->buf.size(), loaded, error))
				{
					std::cerr << "HEADLESS: --cart-backup: " << error << std::endl;
					delete vdp2; delete vdp1;
					return 2;
				}
				out << "HEADLESS: cartridge backup memory = " << (loaded ? cartBackupPath + keptNote : "(no image yet: the cartridge's, " + atTheEnd + ")") << std::endl;
			}
		}
		if(cart) out << "HEADLESS: cartridge = " << cart->name << " (id " << hexStr(cart->id, 2) << ")" << (unformattedBackup ? ", unformatted" : "") << std::endl;

		// --comms-link (#317): the PC program connects before the first frame, so what it sends at once is there from it.
		CommsLink commsLink;
		if(!commsLinkArg.empty())
		{
			char* end = nullptr;
			const long port = std::strtol(commsLinkArg.c_str(), &end, 10);
			if(*end != 0 || port < 0 || port > 0xFFFF)
			{
				std::cerr << "HEADLESS: --comms-link " << commsLinkArg << ": not a port" << std::endl;
				delete vdp2; delete vdp1;
				return 2;
			}
			if(!(cart && cart->type == Cartridge::ACTION_REPLAY))
			{
				std::cerr << "HEADLESS: --comms-link: the slot has no Comms Link (--cart ar)" << std::endl;
				delete vdp2; delete vdp1;
				return 2;
			}
			const bool listening = commsLink.listen(static_cast<uint16_t>(port));
			if(listening) std::cerr << "HEADLESS: comms link: listening on 127.0.0.1:" << commsLink.port() << std::endl;
			if(!listening || !commsLink.accept())
			{
				std::cerr << "HEADLESS: --comms-link: " << commsLink.error() << std::endl;
				delete vdp2; delete vdp1;
				return 2;
			}
			cart->linkFromPc = [&commsLink](uint8_t& byte) { return commsLink.fromPc(byte); };
			cart->linkToPc = [&commsLink](uint8_t byte) { commsLink.toPc(byte); };
		}

		// --modem-line (#355): the NetLink's phone line, a connection to 127.0.0.1:<port> for each call it dials.
		debug::GdbSocket modemLine;
		// --modem-call (#364): the callers, one at a time, each its connection. What one sends while its call rings is
		// held for the answer, which also lets its hang up be seen behind those bytes.
		debug::GdbSocket modemCalls;
		std::string modemHeld;
		bool modemCallTaken = false;      // the call that is up is one that came in
		constexpr size_t MODEM_HELD_MAX = 65536;
		if(!modemLineArg.empty() || !modemCallArg.empty() || !modemRateArg.empty() || !modemLagArg.empty())
		{
			const auto number = [](const std::string& text, long least, long most, long& value)
			{
				char* end = nullptr;
				value = std::strtol(text.c_str(), &end, 10);
				return !text.empty() && *end == 0 && value >= least && value <= most;
			};
			long port = 0, callPort = 0, rate = NetLink::MAX_LINE_RATE, lag = 0;
			std::string wrong;
			if(!(cart && cart->netlink)) wrong = "the slot has no modem (--cart netlink)";
			else if((modemCallArg.empty() || !modemLineArg.empty()) && !number(modemLineArg, 1, 0xFFFF, port)) wrong = "--modem-line takes the port of the PC program that answers";
			else if(!modemCallArg.empty() && !number(modemCallArg, 0, 0xFFFF, callPort)) wrong = "--modem-call takes the port to listen on";
			else if(!modemRateArg.empty() && !number(modemRateArg, NetLink::MIN_LINE_RATE, NetLink::MAX_LINE_RATE, rate)) wrong = "--modem-rate takes 300 to 28800 bit/s";
			else if(!modemLagArg.empty() && !number(modemLagArg, 0, NetLink::MAX_LAG_MS, lag)) wrong = "--modem-lag takes 0 to 10000 ms";
			if(!wrong.empty())
			{
				std::cerr << "HEADLESS: " << (modemLineArg.empty() && !modemCallArg.empty() ? "--modem-call" : "--modem-line") << ": " << wrong << std::endl;
				delete vdp2; delete vdp1;
				return 2;
			}
			NetLink& modem = *cart->netlink;
			modem.lineRate = static_cast<uint32_t>(rate);
			modem.lagMs = static_cast<uint32_t>(lag);
			// With --modem-call alone the line has a dial tone and nobody to answer.
			modem.lineDial = [&modemLine, port]() { return port && modemLine.connect("127.0.0.1", static_cast<uint16_t>(port), 1000); };
			modem.lineSend = [&](uint8_t byte) { (modemCallTaken ? modemCalls : modemLine).send(std::string(1, static_cast<char>(byte))); };
			modem.lineReceive = [&](std::string& bytes)
			{
				if(!modemCallTaken) return modemLine.receive(bytes, 0) >= 0;
				if(modemHeld.empty()) return modemCalls.receive(bytes, 0) >= 0;
				const size_t n = std::min(modemHeld.size(), NetLink::LINE_RECEIVE_MAX);
				bytes.append(modemHeld, 0, n);
				modemHeld.erase(0, n);
				return true;
			};
			modem.lineHangUp = [&]()
			{
				if(!modemCallTaken) { modemLine.close(); return; }
				modemCalls.dropClient();
				modemHeld.clear();
				modemCallTaken = false;
			};
			if(!modemCallArg.empty())
			{
				if(!modemCalls.listen("127.0.0.1", static_cast<uint16_t>(callPort)))
				{
					std::cerr << "HEADLESS: --modem-call: " << modemCalls.error() << std::endl;
					delete vdp2; delete vdp1;
					return 2;
				}
				const auto ringing = [&]()
				{
					if(modemCallTaken) return false;
					modemCalls.pollAccept();
					if(!modemCalls.connected()) return false;
					if(modemHeld.size() < MODEM_HELD_MAX && modemCalls.receive(modemHeld, 0) < 0)
					{
						modemCalls.dropClient();
						modemHeld.clear();
						return false;
					}
					return true;
				};
				modem.lineRinging = ringing;
				modem.lineAnswer = [&modemCallTaken, ringing]()
				{
					if(!ringing()) return false;
					modemCallTaken = true;
					return true;
				};
				std::cerr << "HEADLESS: modem: listening on 127.0.0.1:" << modemCalls.port() << std::endl;
				// The first caller is waited for, so that the call is there from the first frame (--comms-link's way).
				while(!modemCalls.pollAccept()) std::this_thread::sleep_for(std::chrono::milliseconds(10));
			}
		}

		// Slave tracing from now on: when X-Men stops the slave (halted), its histPc
		// keeps the last 16 PCs BEFORE dying (where it jumped into nowhere from).
		cpuSlave->tracing = true;
		cpu->tracing = true;

		// The audio of each frame (#21): drained after every frame when --trace hashes it or --audio writes it.
		WavFloatWriter audioFile;
		if(!audioPath.empty() && !audioFile.open(audioPath))
		{
			std::cerr << "HEADLESS: --audio: can't write " << audioPath << std::endl;
			delete vdp2; delete vdp1;
			return 2;
		}
		AudioFrame audio;

		// The SCI's characters (#31). Connected after applyBios: its reset() builds both CPUs anew.
		SciOutWriter sciOut;
		if(!sciOutPath.empty())
		{
			if(!sciOut.open(sciOutPath))
			{
				std::cerr << "HEADLESS: --sci-out: can't write " << sciOutPath << std::endl;
				delete vdp2; delete vdp1;
				return 2;
			}
			for(const SciUntilArg& arg : sciUntil)
				if(arg.then) sciOut.waits().addThen(arg.line);
				else sciOut.waits().add(arg.line);
			sciOut.attach(*cpu, *cpuSlave);
		}
		// --sci-in, --sci-port, --sci-link (#348): what drives the SH-2s' RxD (debug/sci_serial.h). One of the three.
		debug::SciFileIn sciFile;
		debug::SciPort sciPort;
		debug::SciLink sciLink;
		{
			std::string error;
			if(!sciInPath.empty() + !sciPortArg.empty() + !sciLinkArg.empty() > 1) error = "--sci-in, --sci-port and --sci-link each drive RxD: give one";
			else if(!sciInPath.empty())
			{
				if(sciFile.load(sciInPath, error)) sciFile.attach(*cpu, *cpuSlave);
				else error = "--sci-in " + error;
			}
			else if(!sciPortArg.empty())
			{
				if(sciPort.listen(sciPortArg, error))
				{
					sciPort.attach(*cpu, *cpuSlave);
					for(int i = 0; i < 2; i++)
						if(sciPort.listening(i)) std::cerr << "SCI: " << (i ? "slave" : "master") << " listening on 127.0.0.1:" << sciPort.port(i) << std::endl;
				}
				else error = "--sci-port " + error;
			}
			else if(!sciLinkArg.empty())
			{
				if(sciLink.open(sciLinkArg, error))
				{
					if(sciLink.listens()) std::cerr << "SCI: link listening on 127.0.0.1:" << sciLink.port() << std::endl;
					if(sciLink.join(error)) sciLink.attach(*cpu, *cpuSlave);
					else error = "--sci-link " + error;
				}
				else error = "--sci-link " + error;
			}
			if(!error.empty())
			{
				std::cerr << "HEADLESS: " << error << std::endl;
				delete vdp2; delete vdp1;
				return 2;
			}
		}
		// --log (#92): each SH-2's SCI lines on stderr as they end, the same text every face's log has.
		bool logLines = false;
		for(int i = 4; i < argc; i++)
			if(std::string(argv[i]) == "--log") logLines = true;
		debug::SciLog sciLog;
		if(logLines) sciLog.attach(*cpu, *cpuSlave, [](const std::string& line) { printLogLine(line); });
		// The Mednafen debug port (#62): the bus's own hook, which reset() doesn't touch.
		MednafenDebugWriter mednafenDebug;
		if(!mednafenDebugPath.empty())
		{
			if(!mednafenDebug.open(mednafenDebugPath))
			{
				std::cerr << "HEADLESS: --mednafen-debug: can't write " << mednafenDebugPath << std::endl;
				delete vdp2; delete vdp1;
				return 2;
			}
			mednafenDebug.attach(bus);
		}
		// The profiling zones (cheviman/saturn-fullset#693): Sh2::accessHook, one for both CPUs, which reset() doesn't touch.
		ZonesWriter zones;
		if(!zonesPath.empty())
		{
			if(!zones.open(zonesPath))
			{
				std::cerr << "HEADLESS: --zones: can't write " << zonesPath << std::endl;
				delete vdp2; delete vdp1;
				return 2;
			}
			zones.attach(bus, *cpu, *cpuSlave);
		}
		// The program's heaps (#263): machine::frameObserver, a pointer of its own, which reset() doesn't touch.
		HeapsWriter heaps;
		if(!heapsPath.empty() || !heapsElfPath.empty())
		{
			std::string error;
			if(heapsPath.empty() || heapsElfPath.empty()) error = "--heaps and --heaps-elf go together";
			else if(!heapsVideoArg.empty() && heapsVideoArg != "on" && heapsVideoArg != "off") error = "--heaps-video is on or off";
			else heaps.open(heapsPath, heapsElfPath, heapsVideoArg == "on", error);
			if(!error.empty())
			{
				std::cerr << "HEADLESS: --heaps: " << error << std::endl;
				delete vdp2; delete vdp1;
				return 2;
			}
		}
		// The VDP2's missing reads (#25).
		Vdp2ReadsWriter vdp2Reads;
		if(!vdp2ReadsPath.empty() && !vdp2Reads.open(vdp2ReadsPath))
		{
			std::cerr << "HEADLESS: --vdp2-reads: can't write " << vdp2ReadsPath << std::endl;
			delete vdp2; delete vdp1;
			return 2;
		}
		// The SCSP's key on and off, with the slot's registers (#61). Connected after applyBios, as the SCI: the
		// engine is the bus's own and reset() keeps its hooks; a SYSRES builds a new one and carries them over (#251).
		ScspKeysWriter scspKeys;
		if(!scspKeysPath.empty())
		{
			if(!bus.scspEngine || !scspKeys.open(scspKeysPath))
			{
				std::cerr << "HEADLESS: --scsp-keys: can't write " << scspKeysPath << std::endl;
				delete vdp2; delete vdp1;
				return 2;
			}
			scspKeys.attach(*bus.scspEngine);
		}
		// The SCU DSP's trace and breakpoint (cheviman/saturn-fullset#49). The engine is the bus's own, and its hook goes over a SYSRES as the
		// SCSP's (#251).
		ScuDspDebug scuDspDebug;
		const bool scuDspDebugOn = !scuDspTracePath.empty() || scuDspBreakPc >= 0;
		if(scuDspDebugOn)
		{
			if(!bus.scuDsp || (!scuDspTracePath.empty() && !scuDspDebug.openTrace(scuDspTracePath, scuDspTraceMax)))
			{
				std::cerr << "HEADLESS: --scu-dsp-trace: can't write " << scuDspTracePath << std::endl;
				delete vdp2; delete vdp1;
				return 2;
			}
			if(scuDspBreakPc >= 0) scuDspDebug.setBreak(static_cast<uint32_t>(scuDspBreakPc), dumpDir);
			if(scuDspBreakWord >= 0) scuDspDebug.setBreakWord(static_cast<uint32_t>(scuDspBreakWord));
			scuDspDebug.setFrom(static_cast<int>(scuDspFrom));
			scuDspDebug.attach(*bus.scuDsp);
		}
		// The DSP's ring over the program's sound RAM (#328). A SYSRES hands the watch to the bus it builds.
		std::unique_ptr<RingWatch> ringWatch;
		if(dspRingNotices)
		{
			ringWatch = std::make_unique<RingWatch>();
			ringWatch->onNotice = [](const RingWatch::Notice& n) { std::cerr << "HEADLESS: " << n.text() << std::endl; };
			bus.watchRing(ringWatch.get());
		}

		std::ofstream frameHashes;
		if(!frameHashesPath.empty())
		{
			frameHashes.open(pathFromUtf8(frameHashesPath), std::ios::binary);
			if(!frameHashes.is_open())
			{
				std::cerr << "HEADLESS: --frame-hashes: can't write " << frameHashesPath << std::endl;
				delete vdp2; delete vdp1;
				return 2;
			}
		}

		// The composing thread writes into frameHashes (#162): however this block is left, its frame ends first.
		struct AbandonFrames { ~AbandonFrames() { abandonFrames(); } } abandonOnExit;
		const auto writeFrameHash = [&frameHashes](int64_t number, const Vdp2& frame)
		{
			frameHashes << number << ' ' << hexStr(fnv1a(frame.fb.data(), frame.fb.size()), 8).substr(2) << ' '
				<< frame.width << 'x' << frame.height << '\n';
		};

		// --save-state / --load-state (#91): the run that stops at frame N and the run that goes on from its state must
		// give the same frames from N on (the issue's measure, with --frame-hashes on both).
		int64_t saveStateFrame = -1;
		std::string saveStatePath;
		if(!saveStateArg.empty())
		{
			const size_t colon = saveStateArg.find(':');
			char* end = nullptr;
			const long long n = colon == std::string::npos ? -1 : std::strtoll(saveStateArg.c_str(), &end, 10);
			if(colon == std::string::npos || end != saveStateArg.c_str() + colon || n < 1 || colon + 1 >= saveStateArg.size())
			{
				std::cerr << "HEADLESS: --save-state " << saveStateArg << ": not <frame>:<file>" << std::endl;
				delete vdp2; delete vdp1;
				return 2;
			}
			saveStateFrame = n;
			saveStatePath = saveStateArg.substr(colon + 1);
		}
		std::vector<uint8_t> stateBytes;
		if(!loadStatePath.empty())
		{
			std::ifstream stateFile(pathFromUtf8(loadStatePath), std::ios::binary);
			stateBytes.assign(std::istreambuf_iterator<char>(stateFile), std::istreambuf_iterator<char>());
			try
			{
				if(!stateFile.is_open()) throw StateError("can't read the file");
				loadState(stateBytes);
			}
			catch(const StateError& e)
			{
				std::cerr << "HEADLESS: --load-state " << loadStatePath << ": " << e.what() << std::endl;
				delete vdp2; delete vdp1;
				return 2;
			}
			if(ringWatch) ringWatch->restart();   // nobody saw who wrote the state's bytes
			out << "HEADLESS: state loaded at frame " << framesEmulated << std::endl;
		}

		// --replay and --record (#261), with the machine as the run's first frame finds it: its disc, its BIOS and the
		// frame it starts at, after --load-state. A replay must start where its recording did, from the same state:
		// the input of frame N means nothing to another machine. The emulator and the BIOS that made it are only
		// said: a recording replayed on another build is what a project's test does, and its hashes judge it.
		const std::string sourcesStamp = utf8Of(pathFromUtf8(argv[0]).parent_path() / "chevoz_headless.sources");
		if(!replayPath.empty())
		{
			const RecordingHeader& made = replay.header();
			const RecordingHeader now = currentRecordingHeader(framesEmulated, loadStatePath, stateBytes, sourcesStamp);
			const std::string refused = recordingRefusal(made, now);
			if(!refused.empty())
			{
				std::cerr << "HEADLESS: --replay " << replayPath << ": " << refused << std::endl;
				delete vdp2; delete vdp1;
				return 2;
			}
			out << "HEADLESS: replay = " << replayPath << ", from frame " << made.startFrame << ", "
				<< replay.steps().size() << " input steps" << (replay.endFrame() >= 0 ? ", recorded to frame " + std::to_string(replay.endFrame()) : std::string(", with no end")) << std::endl;
			if(made.bios != now.bios) out << "HEADLESS: --replay: recorded with the BIOS " << made.bios << ", this one is " << now.bios << std::endl;
			if(made.stateVersion != now.stateVersion || made.sources != now.sources)
				out << "HEADLESS: --replay: recorded by another build (state version " << made.stateVersion << ", sources "
					<< (made.sources.empty() ? std::string("-") : made.sources) << "; this one " << now.stateVersion << ", "
					<< (now.sources.empty() ? std::string("-") : now.sources) << ")" << std::endl;
		}
		InputRecorder recorder;
		if(!recordPath.empty())
		{
			std::string error;
			if(!recorder.open(recordPath, currentRecordingHeader(framesEmulated, loadStatePath, stateBytes, sourcesStamp), error))
			{
				std::cerr << "HEADLESS: --record: " << error << std::endl;
				delete vdp2; delete vdp1;
				return 2;
			}
		}

		// The SH-2s' counters (#292, #229). After --load-state, so the profiled frame is checked against the frame the
		// run starts at; the counters outlive the CPUs a SYSRES builds anew (Sh2::counters).
		CpuCountsWriter cpuCounts;
		if(!countsPath.empty() && !cpuCounts.openCounts(countsPath))
		{
			std::cerr << "HEADLESS: --counts: can't write " << countsPath << std::endl;
			delete vdp2; delete vdp1;
			return 2;
		}
		if(!profileArg.empty())
		{
			std::string error;
			if(!cpuCounts.setProfile(profileArg, error))
			{
				std::cerr << "HEADLESS: --profile " << error << std::endl;
				delete vdp2; delete vdp1;
				return 2;
			}
			if(cpuCounts.profileFrame() <= framesEmulated || cpuCounts.profileFrame() > maxFrames)
			{
				std::cerr << "HEADLESS: --profile: frame " << cpuCounts.profileFrame() << " is not one this run runs (" << (framesEmulated + 1) << " to " << maxFrames << ")" << std::endl;
				delete vdp2; delete vdp1;
				return 2;
			}
		}
		if(cpuCounts.counting()) cpuCounts.attach();

		// The events worth a look (#8), and a model's notes on them when --annotate names one: they observe.
		std::unique_ptr<Alerts> alerts;
		if(alertsOptions.on)
		{
			// Lines of the run's log, on stderr with --log as the programs' are.
			alerts = std::make_unique<Alerts>(alertsOptions, true, [logLines](const std::string& line) {
				debug::runLog().add(debug::LogLevel::INFO, line);
				if(logLines) printLogLine(line);
			});
			if(!logLines) std::cerr << "HEADLESS: the alerts are lines of the run's log: --log prints them" << std::endl;
		}

		// --- Run frames, instrumenting the boot and detecting the hang ---
		bool tvmdSawDisp = false;
		int64_t cyclesPeak = 0;
		bool hangDetected = false;
		std::string reasonHang;
		bool candidateLogged = false;

		// Window of end-of-frame PCs to detect the tight loop by its MODE (not by
		// range): that way it tolerates the frame occasionally cutting inside the VBlank handler,
		// which brings in a distant PC and used to break the range-based detector.
		const int WINDOW_PC = 96;
		std::vector<int32_t> ringPc(WINDOW_PC, -1);
		int ringIdx = 0, ringFull = 0;
		bool tightLoop = false;
		uint32_t pcMode = 0;
		int cntMode = 0;

		auto startTime = std::chrono::steady_clock::now();
		const auto CAP_MS = std::chrono::milliseconds(8 * 60 * 1000);

		// A loaded state starts at its frame (#91). --sci-until (cheviman/saturn-fullset#621): the frame the line came in is run to its end,
		// all of it as any other frame, and the next one isn't.
		bool alertStop = false;
		for(int f = static_cast<int>(framesEmulated); f < maxFrames && sciOut.lineFrame() < 0 && !alertStop; f++)
		{
			bus.traceEvents = cpu->traceEvents = f >= eventFrom && f <= eventTo;
			bus.traceSoundFirst = soundFirst;
			bus.traceSoundLast = soundLast;
			bus.traceSoundRam(eventSound && bus.traceEvents);
			recorder.before(bus);
			for(const InputStep& step : inputSteps)
				if(step.frame == f)
				{
					applyInputStep(bus, step);
					std::cout << describeInputStep(step, f) << std::endl;
				}
			recorder.after(f, bus);
			if(!replayPath.empty())
			{
				const std::string differs = replay.check(f, bus);
				// A recording made of this replay ends where the run stopped, as any run's does.
				if(!differs.empty()) { std::cout << "FAIL replay: " << differs << std::endl; recorder.end(framesEmulated); return 1; }
			}
			sciOut.setFrame(f);
			if(!sciInPath.empty()) sciFile.beginFrame(f, *cpu, *cpuSlave);
			if(!sciPortArg.empty()) sciPort.beginFrame(*cpu, *cpuSlave);
			scspKeys.setFrame(f);
			scuDspDebug.setFrame(f);
			if(cpuCounts.counting()) cpuCounts.beginFrame(framesEmulated + 1);
			try { runFrame(); }
			catch(const M68kCore::FatalError& e) { std::cerr << "DIAG frame " << f << ": FatalError " << e.error << " " << e.message << std::endl; throw; }
			catch(const M68kCore::Exception23& e) { std::cerr << "DIAG frame " << f << ": Exception23 " << e.num << std::endl; throw; }
			catch(const std::exception& e) { std::cerr << "DIAG frame " << f << ": " << e.what() << std::endl; throw; }
			catch(...) { std::cerr << "DIAG frame " << f << ": unknown exception" << std::endl; throw; }
			if(alerts)
			{
				alerts->watch().frameEnd(framesEmulated);
				if(alerts->watch().takeStop())
				{
					std::cerr << "HEADLESS: an alert set to stop ended the run at frame " << framesEmulated << std::endl;
					alertStop = true;       // once this frame's lines and files are written
				}
			}
			if(!sciOutPath.empty()) sciOut.endFrame(*cpu, *cpuSlave);
			if(logLines) debug::SciLog::flush();
			if(!sciPortArg.empty()) sciPort.endFrame(*cpu, *cpuSlave);
			if(cpuCounts.counting()) cpuCounts.endFrame(framesEmulated);
			if(!zonesPath.empty()) zones.endFrame(f, plan.frameStart, *vdp1);
			if(!heapsPath.empty()) heaps.endFrame(framesEmulated);
			if(!vdp2ReadsPath.empty()) vdp2Reads.endFrame(f, *vdp2);
			if(traceMode || !audioPath.empty() || !frameHashesPath.empty())
			{
				drainAudio(bus.scspEngine, audio);
				audioFile.write(audio);
			}
			// --frame-hashes (#88): the frame composed after every frame, as the window composes it, on the composing
			// thread (#162) unless --compose-inline; the audio is drained too, as the window drains it, so the two runs do
			// the same work on the machine.
			if(!frameHashesPath.empty())
			{
				bool displayOff = false;
				std::string error;
				bool composed;
				if(composeInline)
				{
					composed = composeFrame(displayOff, error);
					if(composed) writeFrameHash(framesEmulated, *vdp2);
				}
				else
					composed = composeFrameApart([&writeFrameHash](const Vdp2& frame, int64_t number, bool) { writeFrameHash(number, frame); }, error);
				if(!composed) { std::cout << "FAIL VDP1 compose: " << error << std::endl; return 1; }
			}

			if(framesEmulated == saveStateFrame)
			{
				std::string composeError;
				if(!finishFrames(composeError)) { std::cout << "FAIL VDP1 compose: " << composeError << std::endl; return 1; }
				const std::vector<uint8_t> state = saveState();
				std::ofstream stateFile(pathFromUtf8(saveStatePath), std::ios::binary);
				stateFile.write(reinterpret_cast<const char*>(state.data()), static_cast<std::streamsize>(state.size()));
				if(!stateFile) { std::cerr << "HEADLESS: --save-state: can't write " << saveStatePath << std::endl; return 2; }
			}

			if(traceMode)
			{
				std::cout << "f=" << f
					<< " m=" << hexStr(cpu->pc, 8)
					<< " mc=" << cpu->cycles
					<< " s=" << hexStr(cpuSlave->pc, 8)
					<< " sc=" << cpuSlave->cycles   // the slave's own counter, as mc= is the master's (#24: cheviman/saturn-fullset#115's split of the frame)
					<< " sh=" << (bus.smpcSlaveOn ? 1 : 0)
					<< " wl=" << hexStr(fnv1a(bus.wramLow.data(), bus.wramLow.size()), 8)
					<< " wh=" << hexStr(fnv1a(bus.wramHigh.data(), bus.wramHigh.size()), 8)
					<< " vr=" << hexStr(fnv1a(bus.vdp2Vram.data(), bus.vdp2Vram.size()), 8)
					<< " v1=" << hexStr(fnv1a(bus.vdp1Vram.data(), bus.vdp1Vram.size()), 8)   // VDP1 VRAM: command and Gouraud tables (#24)
					<< " sr=" << hexStr(fnv1a(bus.soundRam.data(), bus.soundRam.size()), 8)
					<< " rt=" << bus.rtcMs // clock for frame-by-frame comparison (#13)
					<< " an=" << audio.left.size() << " au=" << hexStr(audioHash(audio), 8)   // the frame's samples and their hash, diag/audio-hash.mjs's mix (#21)
					// Color RAM and VDP2's register bank, the bytes --dump writes (#95). They go last so the fields
					// before keep their places; trace.mjs's line ends at au=.
					<< " cr=" << hexStr(fnv1a(bus.cram.data(), bus.cram.size()), 8)
					<< " r2=" << hexStr(fnv1a(bus.vdp2Regs.data(), bus.vdp2Regs.size()), 8)
					<< "\n";
				if(f == dumpFrame)   // optional: write the seven hashed blocks at that frame (trace.mjs writes the first five)
				{
					const auto dumpBlock = [f](const char* n, const uint8_t* d, size_t len) {
						std::ofstream out(std::string(n) + "_cpp_" + std::to_string(f) + ".bin", std::ios::binary);
						out.write(reinterpret_cast<const char*>(d), static_cast<std::streamsize>(len));
					};
					dumpBlock("wl", bus.wramLow.data(), bus.wramLow.size());
					dumpBlock("wh", bus.wramHigh.data(), bus.wramHigh.size());
					dumpBlock("vr", bus.vdp2Vram.data(), bus.vdp2Vram.size());
					dumpBlock("v1", bus.vdp1Vram.data(), bus.vdp1Vram.size());
					dumpBlock("sr", bus.soundRam.data(), bus.soundRam.size());
					dumpBlock("cr", bus.cram.data(), bus.cram.size());
					dumpBlock("r2", bus.vdp2Regs.data(), bus.vdp2Regs.size());
				}
				continue;   // trace.mjs runs plain frames: no progress lines, no hang detection
			}
			if(frameMode) continue;   // frame.mjs runs plain frames too

			const uint32_t tvmdVal = tvmd();

			if(tvmdVal & 0x8000) tvmdSawDisp = true;
			if(cpu->cycles > cyclesPeak) cyclesPeak = cpu->cycles;

			// Periodic log of the boot.
			if(f < 20 || f % 200 == 0)
			{
				std::cout << "f=" << f
					<< " pc=" << hexStr(cpu->pc, 8)
					<< " cycles=" << cpu->cycles
					<< " TVMD=" << hexStr(tvmdVal, 4) << (tvmdVal & 0x8000 ? " DISP" : " ----")
					<< " BGON=" << hexStr(bgon(), 4)
					<< " slaveOn=" << (bus.smpcSlaveOn ? "true" : "false")
					<< " sndOn=" << (bus.smpcSoundOn ? "true" : "false")
					<< " auth=" << (bus.cd ? std::to_string(bus.cd->authType) : "-")
					<< " cdSt=" << (bus.cd ? hexStr(bus.cd->pos.status & 0xFF, 2) : "-")
					<< std::endl;
			}

			// Hang detection by the MODE of the end-of-frame PCs.
			ringPc[ringIdx] = static_cast<int32_t>(cpu->pc); ringIdx = (ringIdx + 1) % WINDOW_PC;
			if(ringFull < WINDOW_PC) ringFull++;
			if(ringFull == WINDOW_PC && (f & 15) == 0)
			{
				// Most populated cluster: for each PC, how many land in [pc, pc+0x40).
				cntMode = 0; pcMode = 0;
				for(int i = 0; i < WINDOW_PC; i++)
				{
					const int64_t base = static_cast<uint32_t>(ringPc[i]);
					int c = 0;
					for(int j = 0; j < WINDOW_PC; j++){ const int64_t d = static_cast<int64_t>(static_cast<uint32_t>(ringPc[j])) - base; if(d >= 0 && d < 0x40) c++; }   // JS numbers: no wrap
					if(c > cntMode){ cntMode = c; pcMode = static_cast<uint32_t>(base); }
				}
				tightLoop = cntMode >= static_cast<int>(std::floor(WINDOW_PC * 0.78));   // >= ~75 out of 96 in a loop of <0x40
			}

			// REAL hang: a tight master loop + a DEAD CPU that corroborates that something
			// broke (the slave jumping into nowhere, or the sound 68k). A CD loading
			// wait is also a tight loop, but there no CPU dies: that is NOT a hang.
			if(tightLoop && tvmdSawDisp && (cpuSlave->halted || m68kDied))
			{
				hangDetected = true;
				reasonHang = "master in loop " + hexStr(pcMode, 8) + " (" + std::to_string(cntMode) + "/" + std::to_string(WINDOW_PC) + " frames)";
				if(cpuSlave->halted) reasonHang += " + slave HALTED at " + hexStr(cpuSlave->pc, 8);
				if(m68kDied) reasonHang += " + sound 68k DEAD";
				std::cout << "HEADLESS: hang detected at frame " << f << " -> " << reasonHang << std::endl;
				break;
			}
			// Tight loop without a dead CPU: probably a loading wait. Warn once and carry on.
			if(tightLoop && tvmdSawDisp && !candidateLogged)
			{
				std::cout << "HEADLESS: master confined to " << hexStr(pcMode, 8)
					<< " but no CPU died (probably a CD loading wait, not a hang); still running" << std::endl;
				candidateLogged = true;
			}

			auto now = std::chrono::steady_clock::now();
			if(std::chrono::duration_cast<std::chrono::milliseconds>(now - startTime) > CAP_MS)
			{
				std::cout << "HEADLESS: cut by wall clock (" << (CAP_MS.count() / 1000) << "s) at frame " << f << std::endl;
				break;
			}
		}
		recorder.end(framesEmulated);

		if(sciOut.waits().size() == 1 && sciOut.waits().lines(0).size() == 1 && !sciOut.waits().lines(0)[0].prefix)
		{
			// One line, as cheviman/saturn-fullset#621 gave it: its log line as it was, which sdk/tests/sci_until.py reads.
			if(sciOut.lineFrame() >= 0)
				out << "HEADLESS: --sci-until: the line came in frame " << sciOut.lineFrame() << "; the run stopped at its end" << std::endl;
			else
				out << "HEADLESS: --sci-until: the line never came; the run went to the frame cap, " << maxFrames << " frames" << std::endl;
		}
		else if(sciOut.waits().size() > 0)
		{
			// Each wait's frame, then which stopped the run (#257).
			for(size_t w = 0; w < sciOut.waits().size(); w++)
			{
				out << "HEADLESS: --sci-until: wait " << (w + 1) << ",";
				for(const SciLine& line : sciOut.waits().lines(w))
					out << " \"" << line.text << (line.prefix ? "...\"" : "\"");
				if(sciOut.waits().frame(w) >= 0) out << ", came in frame " << sciOut.waits().frame(w) << std::endl;
				else out << ", never came" << std::endl;
			}
			if(sciOut.lineFrame() >= 0)
				out << "HEADLESS: --sci-until: every wait came, the last in frame " << sciOut.lineFrame() << "; the run stopped at its end" << std::endl;
			else
				out << "HEADLESS: --sci-until: a wait never came; the run went to the frame cap, " << maxFrames << " frames" << std::endl;
		}

		// The composing thread's last frame, and the VDPs as it left them (#162).
		{
			std::string composeError;
			if(!finishFrames(composeError)) { std::cout << "FAIL VDP1 compose: " << composeError << std::endl; return 1; }
		}

		// The counts of the warnings each CPU folded (#59), at the end of the run they were counted in.
		cpu->warnFlush();
		cpuSlave->warnFlush();

		// The dump goes out before the frame and whatever it gives, as frame.mjs's: a run with no video is
		// exactly when a test wants the chips' state.
		if(!dumpDir.empty())
		{
			// The SCU DSP's state after the last frame goes at the line's end (cheviman/saturn-fullset#49), past frame.mjs's files.
			try { std::cout << writeDump(bus, dumpDir) << (bus.scuDsp ? writeScuDspState(*bus.scuDsp, dumpDir, "scu-dsp", maxFrames) : "") << std::endl; }
			catch(const std::exception& e) { std::cerr << "HEADLESS: --dump: " << e.what() << std::endl; delete vdp2; delete vdp1; return 2; }
		}
		if(scuDspDebugOn)
		{
			bus.scuDsp->stepHook = nullptr;   // the writer goes out of scope with this block
			if(!scuDspDebug.close()) { std::cerr << "HEADLESS: --scu-dsp-trace: can't write " << scuDspTracePath << std::endl; delete vdp2; delete vdp1; return 2; }
			if(scuDspDebug.hasBreak())
			{
				char pcText[8];
				std::snprintf(pcText, sizeof(pcText), "%02lX", static_cast<unsigned long>(scuDspDebug.breakPc()));
				std::cout << "scu-dsp-break " << pcText << ": " << scuDspDebug.breakHits() << " hits, the first "
					<< std::min<long>(scuDspDebug.breakHits(), SCU_DSP_BREAK_FILES) << " written" << std::endl;
			}
		}
		if(cpuCounts.counting())
		{
			std::string error;
			if(!cpuCounts.close(error)) { std::cerr << "HEADLESS: " << error << std::endl; delete vdp2; delete vdp1; return 2; }
		}
		if(ringWatch)
		{
			bus.watchRing(nullptr);   // the watch goes out of scope with this block
			std::cerr << "HEADLESS: --dsp-ring-notices: " << ringWatch->notices().size() << " given" << std::endl;
		}
		if(!vdp2ReadsPath.empty() && !vdp2Reads.close()) { std::cerr << "HEADLESS: --vdp2-reads: can't write " << vdp2ReadsPath << std::endl; delete vdp2; delete vdp1; return 2; }
		if(!scspKeysPath.empty())
		{
			// the writer goes out of scope with this block, and its three hooks with it
			bus.scspEngine->keyHook = nullptr;
			bus.scspEngine->setHook = nullptr;
			bus.scspEngine->endHook = nullptr;
			if(!scspKeys.close()) { std::cerr << "HEADLESS: --scsp-keys: can't write " << scspKeysPath << std::endl; delete vdp2; delete vdp1; return 2; }
		}
		if(!zonesPath.empty())
		{
			if(!zones.close()) { std::cerr << "HEADLESS: --zones: can't write " << zonesPath << std::endl; delete vdp2; delete vdp1; return 2; }
			out << "HEADLESS: --zones: " << zones.zones() << " zones" << (zones.mismatched() ? ", " + std::to_string(zones.mismatched()) + " ends that closed no open zone left out" : std::string()) << " -> " << zonesPath << std::endl;
		}
		if(!heapsPath.empty())
		{
			std::string error;
			if(!heaps.close(error)) { std::cerr << "HEADLESS: --heaps: " << error << std::endl; delete vdp2; delete vdp1; return 2; }
			out << "HEADLESS: --heaps: " << heaps.summary() << std::endl;
		}
		if(!mednafenDebugPath.empty() && !mednafenDebug.close(bus)) { std::cerr << "HEADLESS: --mednafen-debug: can't write " << mednafenDebugPath << std::endl; delete vdp2; delete vdp1; return 2; }
		if(!sciOutPath.empty() && !sciOut.close()) { std::cerr << "HEADLESS: --sci-out: can't write " << sciOutPath << std::endl; delete vdp2; delete vdp1; return 2; }
		if(!audioPath.empty() && !audioFile.close()) { std::cerr << "HEADLESS: --audio: can't write " << audioPath << std::endl; delete vdp2; delete vdp1; return 2; }
		// The battery keeps SMEM as the run left it (#33): what the BIOS or the program set with SETSMEM.
		if(!smemPath.empty())
		{
			try { writeSmemFile(smemPath, bus.smpcSmem); }
			catch(const std::exception& e) { std::cerr << "HEADLESS: --smem-file: " << e.what() << std::endl; delete vdp2; delete vdp1; return 2; }
			out << "HEADLESS: SMEM at the end = " << smemText(bus.smpcSmem) << " -> " << smemPath << std::endl;
		}
		// The backup memories back to their images (#32), after the last frame as the dump takes them, unless
		// --backup-keep. An image whose bytes this changes is said on stderr (#358): a second run from it isn't the first.
		const auto writeImage = [](const char* option, const std::string& file, const uint8_t* data, size_t size)
		{
			const fs::path path = pathFromUtf8(file);
			std::ifstream before(path, std::ios::binary);
			const bool existed = before.is_open();
			const std::vector<uint8_t> held((std::istreambuf_iterator<char>(before)), std::istreambuf_iterator<char>());
			before.close();
			if(!writeBackupImage(path, data, size))
			{
				std::cerr << "HEADLESS: " << option << ": can't write " << file << std::endl;
				return false;
			}
			if(existed && (held.size() != size || !std::equal(held.begin(), held.end(), data)))
				std::cerr << "HEADLESS: " << option << ": the image was written and changed: " << file << " (--backup-keep leaves it)" << std::endl;
			return true;
		};
		if(!backupKeep)
		{
			if((!backupPath.empty() && !writeImage("--backup", backupPath, bus.backupRam.data(), bus.backupRam.size()))
				|| (!cartBackupPath.empty() && !writeImage("--cart-backup", cartBackupPath, cart->bufferRaw(), cart->buf.size())))
				{ delete vdp2; delete vdp1; return 2; }
			if(!cartFlashPath.empty())
			{
				cart->settleFlash();
				const std::vector<uint8_t> flashNow = cart->flashImage();
				if(flashNow != flashAtStart)
				{
					if(!writeImage("--cart-flash", cartFlashPath, flashNow.data(), flashNow.size())) { delete vdp2; delete vdp1; return 2; }
					out << "HEADLESS: cartridge flash written -> " << cartFlashPath << std::endl;
				}
			}
		}
		// The link goes with this block: the cartridge, which outlives it, lets go of it.
		if(cart) { cart->linkFromPc = nullptr; cart->linkToPc = nullptr; }
		const int pngResult = pngPath.empty() ? 0 : writeFramePng(pngPath);
		if(traceMode || frameMode) { delete vdp2; delete vdp1; return pngResult; }

		std::string reason = hangDetected ? "hang-detected" : (tvmdSawDisp ? "frame-cap" : "video-never-started");

		// (the JSON state dump of headless.mjs is not ported yet)

		std::cout << std::endl << "===================== SUMMARY =====================" << std::endl;
		std::cout << "reason: " << reason << std::endl;
		std::cout << "frames run: " << framesEmulated << std::endl;
		std::cout << "TVMD ever saw DISP: " << (tvmdSawDisp ? "true" : "false") << " | TVMD now: " << hexStr(tvmd(), 4) << std::endl;
		std::cout << "master cycles (peak): " << cyclesPeak << std::endl;
		std::cout << "master pc: " << hexStr(cpu->pc, 8) << " sr: " << hexStr(cpu->sr, 8) << " imask: " << ((cpu->sr >> 4) & 0xF) << " halted: " << (cpu->halted ? "true" : "false") << std::endl;
		std::cout << "slave on: " << (bus.smpcSlaveOn ? "true" : "false") << " pc: " << hexStr(cpuSlave->pc, 8) << " halted: " << (cpuSlave->halted ? "true" : "false") << std::endl;

		uint32_t imr = bus._readRegBE(bus.scuRegs.data(), 0xA0, 4);
		uint32_t ist = bus._readRegBE(bus.scuRegs.data(), 0xA4, 4);
		std::cout << "scuHeld: " << hexStr(bus.scuHeld, 8) << " | IMR: " << hexStr(imr, 8) << " | IST: " << hexStr(ist, 8) << std::endl;

		// (headless.mjs then prints the master loop and its PC-relative literals, from the dump: not ported yet)
		delete vdp2;
		delete vdp1;
		return pngResult;
	}
}