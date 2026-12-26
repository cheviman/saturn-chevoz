#!/usr/bin/env python3
"""
Name:         cdblock_sections.py
Description:  Which sections of spec/cdblock's command files each conformance case covers (#208): lists every section
              with its cases, and fails on one with none, or on a case naming a section that isn't there. A section
              is a heading of level 2 to 4; "nocase FILE:HEADING | why" in the case file excuses one.
Usage:        py tools/cdblock_sections.py [--quiet]
Version:      0.1.0
Created:      26-12-2026
Modified:     26-12-2026
Author:       Sebastian Toyos
"""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
FILES = ("interface", "play", "buffer", "files", "auth")


def sections():
	found = []
	for name in FILES:
		fenced = False
		for line in (ROOT / "spec" / "cdblock" / (name + ".md")).read_text(encoding="utf-8").splitlines():
			if line.startswith("```"):
				fenced = not fenced
			heading = re.match(r"#{2,4} +(.+?)\s*$", line)
			if heading and not fenced:
				found.append(name + ":" + heading.group(1))
	return found


def cases():
	covered, excused, case = {}, {}, None
	for line in (ROOT / "tests" / "cd" / "conformance.cases").read_text(encoding="utf-8").splitlines():
		word, _, rest = line.strip().partition(" ")
		if word == "case":
			case = rest.strip()
		elif word == "section":
			covered.setdefault(rest.strip(), []).append(case)
		elif word == "nocase":
			section, _, why = rest.partition("|")
			excused[section.strip()] = why.strip()
	return covered, excused


def main():
	quiet = "--quiet" in sys.argv[1:]
	spec, (covered, excused) = sections(), cases()
	bad = 0
	for section in spec:
		if section in covered:
			if not quiet:
				print(f"{section}: {len(covered[section])}: {', '.join(covered[section])}")
		elif excused.get(section):
			if not quiet:
				print(f"{section}: no case, {excused[section]}")
		else:
			bad += 1
			print(f"NONE {section}")
	for section in list(covered) + list(excused):
		if section not in spec:
			bad += 1
			print(f"NOT IN THE SPEC {section}")
	print(f"cdblock sections: {len(spec)}, {sum(s in covered for s in spec)} with cases, "
		f"{sum(s not in covered and s in excused for s in spec)} excused, {bad} wrong")
	return 1 if bad else 0


if __name__ == "__main__":
	sys.exit(main())
