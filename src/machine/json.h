/**
 *    Name:         json.h
 *    Description:  A small JSON reader and writer (RFC 8259): the parser --input had in headless/frame_io.cpp (#154),
 *                  moved here so the MCP server (#11) reads its messages with the same one, and a writer for its answers.
 *    Version:      0.1.0
 *    Created:      04-12-2026
 *    Modified:     04-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include <string>
#include <utility>
#include <vector>

namespace saturn
{
	struct Json
	{
		enum Type { NUL, BOOL, NUMBER, STRING, ARRAY, OBJECT } type = NUL;
		bool b = false;
		double n = 0;
		std::string s;
		std::vector<Json> items;
		std::vector<std::pair<std::string, Json>> members;
	};

	// The value `text` holds, nothing but spaces around it. Throws std::runtime_error
	// "<name>: not valid JSON at byte <n>" when it holds anything else.
	Json parseJson(const std::string& name, const std::string& text);

	// `value` on one line, as MCP's stdio transport takes a message. Members in the order they were added; a number
	// with no fraction is written as an integer.
	std::string writeJson(const Json& value);

	Json jsonBool(bool b);
	Json jsonNumber(double n);
	Json jsonString(const std::string& s);
	Json jsonArray(std::vector<Json> items = {});
	Json jsonObject(std::vector<std::pair<std::string, Json>> members = {});
	// The member `key` of an object; null when `value` isn't an object or has none.
	const Json* jsonMember(const Json& value, const std::string& key);
}
