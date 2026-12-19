/**
 *    Name:         gdb_stub.h
 *    Description:  The gdb remote face of the debugging contract (cheviman/saturn-fullset#688, docs/debug-contract.md section 10): gdb's remote
 *                  serial protocol on top of a debug::Session, the two SH-2s as two threads of one program, so any gdb
 *                  client (sh2eb-elf-gdb, VS Code through it, cheviman/saturn-fullset#45) debugs a program's C source. The protocol is apart
 *                  from the socket (gdb_socket.h) so the window's development layer (#92) can serve it too.
 *    Version:      0.1.0
 *    Created:      12-12-2026
 *    Modified:     12-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "debug/debugger.h"

#include <cstdint>
#include <functional>
#include <map>
#include <ostream>
#include <string>
#include <tuple>
#include <utility>

namespace saturn
{
namespace debug
{
	// The threads gdb sees: the master SH-2 is 1 and the slave 2 (thread ids are positive in the protocol; 0 and -1
	// mean "any" and "all").
	constexpr int GDB_THREAD_MASTER = 1;
	constexpr int GDB_THREAD_SLAVE = 2;

	// One gdb client's protocol state over a loaded Session. handle() takes a packet's payload (between '$' and '#',
	// still escaped) and gives the reply's payload; serveGdb() puts it on a socket.
	class GdbStub
	{
	public:
		explicit GdbStub(Session& session);

		// The reply to one packet; "" is the empty reply (a packet the stub doesn't serve). A continue or a step runs
		// the machine before it answers: `interrupted` is asked between frames and true stops the run (gdb's Ctrl-C).
		std::string handle(const std::string& payload, const std::function<bool()>& interrupted);
		// The client detached ('D') or killed ('k'): the session is over.
		bool finished() const { return finished_; }
		// The reply to '?' before any run, and after one the stop it made.
		std::string stopReply() const { return lastReply_; }
		// QStartNoAckMode was agreed: no '+' after a packet from then on.
		bool noAck() const { return noAck_; }
		// Where a long monitor command sends its console output ('O' packets) while it runs: gdb waits for a qRcmd's
		// reply only `remotetimeout` seconds (2 by default), and each packet it gets starts that wait again.
		std::function<void(const std::string& payload)> output;

	private:
		Processor threadProcessor(int thread) const;
		std::string resume(bool step, int thread, const std::function<bool()>& interrupted);
		std::string replyFor(const Stop& stop);
		std::string monitor(const std::string& command);
		std::string point(bool insert, const std::string& args);

		Session& session_;
		int registerThread_ = GDB_THREAD_MASTER;    // Hg: whose registers and memory 'g', 'p' and 'm' read
		int resumeThread_ = GDB_THREAD_MASTER;      // Hc: whose instruction 's' steps
		bool finished_ = false;
		bool noAck_ = false;
		std::string lastReply_;
		// What a Z packet made, so its z removes it: a breakpoint on each SH-2 (gdb's Z0 and Z1 name no thread), a
		// watchpoint over both. Keyed by the packet's type, address and kind or length.
		std::map<std::tuple<int, uint32_t, uint32_t>, std::pair<int, int>> breakpoints_;
		std::map<std::tuple<int, uint32_t, uint32_t>, int> watchpoints_;
	};

	// Listens on host:port (port 0: the system picks one), says on `log` where ("GDB: listening on <host>:<port>"),
	// serves one client until it detaches, kills the session or goes, and returns the exit code: 0, or 2 when the
	// socket can't be opened.
	int serveGdb(Session& session, const std::string& host, uint16_t port, std::ostream& log);
}
}
