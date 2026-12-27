/**
 *    Name:         mcp.h
 *    Description:  The MCP face of the debugging contract (#7): chevoz_headless --mcp speaks the Model Context
 *                  Protocol over stdio, its tools the calls of debug/debugger.h.
 *    Version:      0.1.0
 *    Created:      04-12-2026
 *    Modified:     09-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "headless/alerts_run.h"

#include <cstdio>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <condition_variable>
#include <string>

namespace saturn
{
	namespace debug { class Session; }

	// What the server is started with.
	struct McpOptions
	{
		std::string bios, cart;                 // when not "", what a load without them takes
		std::string proposals = "proposals";    // the folder propose_issue writes into
		std::string gh, ghRepo;                 // GitHub's CLI and owner/name: both, or propose_issue files nothing
		std::filesystem::path files;            // the folder the client's files are in (mcp_files.h); empty: none
		AlertsOptions alerts;                   // --alerts, --annotate (#8): the alerts tool's
		Alerts* running = nullptr;              // runMcp sets it when they are on
	};
	// Serves MCP on stdin and stdout until stdin ends; returns the exit code. What the emulator prints goes to
	// stderr: stdout carries only the protocol.
	int runMcp(const McpOptions& options);

	// What both servers are made of, this one and the window's (#92, app/mcp_window.h).
	// The response to one message, as a line of JSON; "" for a notification, which is never answered.
	std::string mcpAnswer(const std::string& line, debug::Session& session, const McpOptions& options);
	// Stdout for the protocol alone: what the emulator prints goes to stderr from here on. Null when it can't be.
	FILE* mcpTakeStdout();
	// stdin's lines, read on a thread of its own. The thread lives on until stdin ends, the object or not.
	class McpLines
	{
	public:
		McpLines();
		// The next line, waiting for it if `wait`; false with none.
		bool take(std::string& line, bool wait);
		bool ended() const;     // stdin ended and every line was taken
	private:
		struct State
		{
			std::mutex lock;
			std::condition_variable wake;
			std::deque<std::string> lines;
			bool ended = false;
		};
		std::shared_ptr<State> state;
	};
}
