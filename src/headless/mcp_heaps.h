/**
 *    Name:         mcp_heaps.h
 *    Description:  The MCP's heaps tool (#263): the loaded program's heaps and live blocks (debug/heaps.h).
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "debug/debugger.h"
#include "machine/json.h"

#include <string>

namespace saturn
{
	extern const char* const kHeapsToolDescription;
	// The tool's answer as JSON text. Throws with the reason.
	std::string heapsTool(debug::Session& session, const Json& args);
}
