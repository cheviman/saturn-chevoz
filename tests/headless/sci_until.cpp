/**
 *    Name:         sci_until.cpp
 *    Description:  chevoz_headless --sci-until's rule (cheviman/saturn-fullset#621), SciLineWatch: a CPU's characters hold the watched line
 *                  when a line, ended by "\n" with or without a "\r" before it, is that text and nothing more. Each
 *                  case feeds bytes alone and checks the character the rule must stop on; its controls are the
 *                  texts that are not the line: a longer line holding it, a shorter one, the line with no end yet,
 *                  another "\r" inside. sdk/tests/sci_until.py checks the run's stop on a disc.
 *    Version:      0.1.0
 *    Created:      09-12-2026
 *    Modified:     09-12-2026
 *    Author:       Sebastian Toyos
 */
#include "headless/sci_out.h"

#include <cstdio>
#include <string>

namespace
{

int failures = 0;

// Feeds text one character at a time and gives the index of the first character on which feed() said the line
// came, or -1: the stop the headless makes at that character's frame.
long firstHit(saturn::SciLineWatch& watch, const std::string& text)
{
	for(size_t i = 0; i < text.size(); i++)
		if(watch.feed(static_cast<uint8_t>(text[i]))) return static_cast<long>(i);
	return -1;
}

void expect(const char* name, const std::string& line, const std::string& text, long hit)
{
	saturn::SciLineWatch watch(line);
	const long got = firstHit(watch, text);
	if(got == hit) std::printf("ok   %s\n", name);
	else
	{
		std::printf("FAIL %s: the line came at character %ld, not %ld\n", name, got, hit);
		failures++;
	}
}

}

int main()
{
	// The line, ended either way, after other lines: it comes on its "\n".
	expect("the line after others, \"\\n\"", "done", "a\nb\ndone\n", 8);
	expect("the line after others, \"\\r\\n\"", "done", "a\r\nb\r\ndone\r\n", 11);
	expect("the first line", "done", "done\n", 4);
	expect("the line twice: the first one", "ok", "ok\nok\n", 2);
	expect("an empty line", "", "x\n\n", 2);
	// What follows the line in the same frame doesn't matter to the rule: the stop is the "\n".
	expect("more after the line", "done", "done\nmore\n", 4);
	// The controls: none of these texts holds the line, and each must reach its end without a stop.
	expect("control: no end yet", "done", "done", -1);
	expect("control: a line holding it, longer", "done", "all done\nnot done yet\n", -1);
	expect("control: a line it begins with", "done", "done!\n", -1);
	expect("control: a shorter line", "done", "don\n", -1);
	expect("control: a \"\\r\" inside", "done", "do\rne\n", -1);
	expect("control: two \"\\r\" at its end", "done", "done\r\r\n", -1);
	expect("control: an empty line watched, none sent", "", "a\nb\n", -1);
	// A long line costs nothing: the watch keeps one character past the line's length.
	expect("a long line, then the line", "done", std::string(100000, 'x') + "\ndone\n", 100005);
	if(failures)
	{
		std::printf("sci_until: %d failed\n", failures);
		return 1;
	}
	std::printf("sci_until: the line is found on its end and nowhere else\n");
	return 0;
}
