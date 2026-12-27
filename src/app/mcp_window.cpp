/**
 *    Name:         mcp_window.cpp
 *    Description:  McpWindow (mcp_window.h).
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */
#include "app/mcp_window.h"

#include "debug/debugger.h"
#include "headless/mcp_files.h"
#include "machine/json.h"

#include <chrono>
#include <utility>

namespace saturn::app
{
	// The message's id, for the answers made here.
	static Json idOf(const Json& message)
	{
		const Json* id = jsonMember(message, "id");
		return id ? *id : Json();
	}

	static Json parsed(const std::string& line)
	{
		try { return parseJson("mcp", line); }
		catch(const std::exception&) { return Json(); }
	}

	McpWindow::McpWindow(std::function<void(const std::string&)> write, std::function<void(const std::string&)> load)
		: write(std::move(write)), load(std::move(load)), idle(std::make_unique<debug::Session>()) {}

	McpWindow::~McpWindow() = default;

	void McpWindow::answerNow(const std::string& line)
	{
		const std::string response = mcpAnswer(line, *idle, options);
		if(!response.empty()) write(response);
	}

	// A tool's own failure, as the server says it: isError and the reason, the protocol's call answered.
	void McpWindow::error(const std::string& message)
	{
		write(writeJson(jsonObject({
			{ "jsonrpc", jsonString("2.0") },
			{ "id", idOf(parsed(current)) },
			{ "result", jsonObject({
				{ "content", jsonArray({ jsonObject({ { "type", jsonString("text") }, { "text", jsonString(message) } }) }) },
				{ "isError", jsonBool(true) } }) } })));
	}

	bool McpWindow::poll(CoreThread& core)
	{
		const bool running = core.started() && !core.finished();
		if(asked.valid())
		{
			if(asked.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return true;
			try
			{
				asked.get();
				if(!answer->empty()) write(*answer);
			}
			catch(const std::exception& e) { error(e.what()); }
			return !lines.empty();
		}
		if(loading)
		{
			loading = false;
			const bool none = core.startPending();
			core.cancelStartPaused();
			if(none || !running)
			{
				const std::string& why = core.startError();
				error("load: " + (why.empty() ? std::string("the disc didn't start (the window says why)") : why));
				return !lines.empty();
			}
			// Answered as status, under the load's id.
			current = writeJson(jsonObject({ { "jsonrpc", jsonString("2.0") }, { "id", idOf(parsed(current)) },
				{ "method", jsonString("tools/call") }, { "params", jsonObject({ { "name", jsonString("status") } }) } }));
		}
		else
		{
			if(lines.empty()) return false;
			current = std::move(lines.front());
			lines.pop_front();
			const Json message = parsed(current);
			const Json* method = jsonMember(message, "method");
			const Json* params = jsonMember(message, "params");
			const Json* name = params ? jsonMember(*params, "name") : nullptr;
			if(method && method->s == "tools/call" && name && name->s == "load")
			{
				const Json* args = jsonMember(*params, "arguments");
				const Json* disc = args ? jsonMember(*args, "disc") : nullptr;
				std::string why;
				if(!disc || disc->s.empty() || args->members.size() != 1)
					error("load: the window takes disc alone: its BIOS, cartridge and region are its settings'");
				else if(Json checked = *args; !mcpCheckPaths("load", checked, options.files, why))
					error("load: " + why);
				else
				{
					core.startPaused(options.files);
					load(jsonMember(checked, "disc")->s);
					loading = true;
				}
				return true;
			}
			if(!running) { answerNow(current); return !lines.empty(); }
		}
		answer = std::make_shared<std::string>();
		asked = core.call([line = current, out = answer, options = options](debug::Session& session)
		{
			*out = mcpAnswer(line, session, options);
		});
		return true;
	}
}
