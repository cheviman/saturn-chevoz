/**
 *    Name:         mcp.h
 *    Description:  The MCP face of the debugging contract (#11): saturn_headless --mcp speaks the Model Context
 *                  Protocol over stdio, its tools the calls of debug/debugger.h.
 *    Version:      0.1.0
 *    Created:      04-12-2026
 *    Modified:     04-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include <string>

namespace saturn
{
	// Serves MCP on stdin and stdout until stdin ends; returns the exit code. What the emulator prints goes to
	// stderr: stdout carries only the protocol. `bios` and `cart`, when not "", are what a load without them takes.
	int runMcp(const std::string& bios, const std::string& cart);
}
