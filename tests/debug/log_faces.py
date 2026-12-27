#!/usr/bin/env python3
"""
Name:         log_faces.py
Description:  A built disc's SCI lines through every face of the run's log (#92): chevoz_headless --log's stderr, its
              MCP's log, the window's log file and the window's MCP log (the panel draws the same store as the last)
              must carry the same lines, byte for byte. For sdk/tests/log's discs (cheviman/saturn-fullset#26), which
              need the SDK, so it isn't a ctest: `py tests/debug/log_faces.py <chevoz> <chevoz_headless> <cue> <bios>
              <work folder> [frames]`. On Windows the window opens on a desktop of its own (--hidden), never the user's;
              elsewhere it runs with SDL_VIDEO_DRIVER=offscreen unless one is set (not tried).
Version:      0.1.0
Created:      27-12-2026
Modified:     27-12-2026
Author:       Sebastian Toyos
"""

import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

import mcp

LINE = re.compile(r"sci (?:master|slave) f=\d+: .*")


def lines_of(text):
	found = []
	for line in text.split("\n"):
		at = LINE.search(line.rstrip("\r"))
		if at:
			found.append(at.group(0))
	return found


def hidden(command):
	"""Runs command on a desktop of its own, with this process's standard streams, and returns its exit code. Python's
	subprocess takes no desktop, so CreateProcessW is called here."""
	import ctypes
	from ctypes import wintypes as w
	class Startup(ctypes.Structure):
		_fields_ = [("cb", w.DWORD), ("reserved", w.LPWSTR), ("desktop", w.LPWSTR), ("title", w.LPWSTR),
			("x", w.DWORD * 7), ("flags", w.DWORD), ("show", w.WORD), ("reserved2", w.WORD), ("reserved3", ctypes.c_void_p),
			("input", w.HANDLE), ("output", w.HANDLE), ("error", w.HANDLE)]
	class Process(ctypes.Structure):
		_fields_ = [("process", w.HANDLE), ("thread", w.HANDLE), ("pid", w.DWORD), ("tid", w.DWORD)]
	user, kernel = ctypes.WinDLL("user32", use_last_error=True), ctypes.WinDLL("kernel32", use_last_error=True)
	user.CreateDesktopW.restype = w.HANDLE
	kernel.GetStdHandle.restype = w.HANDLE
	desktop = user.CreateDesktopW("chevoz-test", None, None, 0, 0x10000000, None)
	if not desktop:
		raise ctypes.WinError(ctypes.get_last_error())
	startup, process = Startup(), Process()
	startup.cb, startup.desktop, startup.flags = ctypes.sizeof(startup), "chevoz-test", 0x100     # STARTF_USESTDHANDLES
	startup.input, startup.output, startup.error = [kernel.GetStdHandle(n) for n in (-10, -11, -12)]
	line = ctypes.create_unicode_buffer(subprocess.list2cmdline(command))
	if not kernel.CreateProcessW(None, line, None, None, True, 0x4000, None, None, ctypes.byref(startup), ctypes.byref(process)):
		raise ctypes.WinError(ctypes.get_last_error())
	kernel.WaitForSingleObject(w.HANDLE(process.process), 0xFFFFFFFF)
	code = w.DWORD()
	kernel.GetExitCodeProcess(w.HANDLE(process.process), ctypes.byref(code))
	return code.value


def over_mcp(program, options, work, tag, cue, bios, frames):
	"""The log's SCI lines after `frames` frames of the disc over program's MCP; bios None: given in options."""
	client = mcp.Client(program, work / f"{tag}.stderr", options)
	# The window's BIOS is its own (--bios): its load takes the disc alone.
	client.data("load", {"disc": str(cue), **({"bios": str(bios)} if bios else {})})
	client.data("run", {"frames": frames})
	entries = client.data("log", {})["lines"]
	client.close()
	return [e["text"] for e in entries if LINE.match(e["text"])]


def main():
	if sys.argv[1:2] == ["--hidden"]:
		return hidden(sys.argv[2:])
	window, headless, cue, bios, work = [Path(a).resolve() for a in sys.argv[1:6]]
	frames = int(sys.argv[6]) if len(sys.argv) > 6 else 1200
	shutil.rmtree(work, ignore_errors=True)
	(work / "data").mkdir(parents=True)
	if os.name != "nt":
		os.environ.setdefault("SDL_VIDEO_DRIVER", "offscreen")
	plain = subprocess.run([str(headless), str(cue), str(frames), str(bios), "--log"], capture_output=True, timeout=600)
	faces = {"--log's stderr": lines_of(plain.stderr.decode("utf-8", "replace"))}
	faces["the headless MCP"] = over_mcp(str(headless), [], work, "headless", cue, bios, frames)
	shown = [sys.executable, str(Path(__file__).resolve()), "--hidden", str(window)] if os.name == "nt" else str(window)
	faces["the window's MCP"] = over_mcp(shown, ["--bios", str(bios), "--data", str(work / "data")], work, "window", cue, None, frames)
	file = work / "data" / "logs" / "chevoz.log"
	faces["the window's log file"] = lines_of(file.read_bytes().decode("utf-8", "replace")) if file.exists() else []
	reference = faces["--log's stderr"]
	failures = 0
	for name, got in faces.items():
		same = bool(got) and got == reference
		failures += not same
		print("%s %s: %d SCI lines" % ("ok   " if same else "FAIL ", name, len(got)))
		if not same:
			differ = next((i for i, (a, b) in enumerate(zip(got, reference)) if a != b), min(len(got), len(reference)))
			print("      first difference at line %d: %r, expected %r" % (differ, got[differ:differ + 1], reference[differ:differ + 1]))
	print("first: %r" % reference[:1], "last: %r" % reference[-1:], sep="\n")
	return 1 if failures else 0


if __name__ == "__main__":
	sys.exit(main())
