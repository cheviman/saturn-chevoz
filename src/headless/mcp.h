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

#include <string>

namespace saturn
{
	// What the server is started with.
	struct McpOptions
	{
		std::string bios, cart;                 // when not "", what a load without them takes
		std::string proposals = "proposals";    // the folder propose_issue writes into
		std::string gh, ghRepo;                 // GitHub's CLI and owner/name: both, or propose_issue files nothing
		AlertsOptions alerts;                   // --alerts, --annotate (#8): the alerts tool's
		const Alerts* running = nullptr;        // runMcp sets it when they are on
	};
	// Serves MCP on stdin and stdout until stdin ends; returns the exit code. What the emulator prints goes to
	// stderr: stdout carries only the protocol.
	int runMcp(const McpOptions& options);
}
