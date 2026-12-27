/**
 *    Name:         mcp_window.h
 *    Description:  The MCP against the playing window (#92): chevoz --mcp serves the headless's tools
 *                  (headless/mcp.h) over stdio on the window's machine. The interface's thread hands each message to
 *                  the core's (CoreThread::call) and never waits for it; load is the window's own start of a disc.
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "app/core_thread.h"
#include "headless/mcp.h"

#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <string>

namespace saturn::app
{
	class McpWindow
	{
	public:
		// `write` takes each response line; `load` starts a disc as the player does, on the thread that calls poll,
		// and the run it starts is found at the next poll.
		McpWindow(std::function<void(const std::string&)> write, std::function<void(const std::string& disc)> load);
		~McpWindow();
		// The alerts the window was started with (#8), for the alerts tool; null without them.
		void setAlerts(Alerts* alerts) { options.running = alerts; }
		// The folder the client's files are in (headless/mcp_files.h): none until it is set.
		void setFiles(const std::filesystem::path& folder) { options.files = folder; }
		// A line the client sent.
		void push(std::string line) { lines.push_back(std::move(line)); }
		// Once an interface frame: the answer that is ready is written and the next message is handed to the core.
		// True while a message is pending.
		bool poll(CoreThread& core);

	private:
		std::function<void(const std::string&)> write;
		std::function<void(const std::string&)> load;
		std::deque<std::string> lines;
		std::future<void> asked;
		std::shared_ptr<std::string> answer;        // the core's thread's until `asked` is ready
		std::string current;                        // the message being served
		bool loading = false;                       // current is a load, its disc given to the window
		std::unique_ptr<debug::Session> idle;       // answers while no game runs: nothing is loaded in it
		McpOptions options;
		void answerNow(const std::string& line);
		void error(const std::string& message);
	};
}
