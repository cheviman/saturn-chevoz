#!/usr/bin/env python3
"""
Name:         start_failures.py
Description:  chevoz says why it can't start or why it stopped, in its log, where the message box's text goes too (#374):
              no video (SDL_VIDEO_DRIVER names none), no GPU device (SDL_GPU_DRIVER names none, the video SDL's dummy),
              a BIOS that isn't one, and a crash by an exception on a thread, by abort and, on Windows, by an
              instruction the processor lacks. No window opens and no message box is shown
              (CHEVOZ_NO_MESSAGE_BOX). The control of each crash is that its program ends with 4 and says what.
Version:      0.1.0
Created:      28-12-2026
Modified:     28-12-2026
Author:       Sebastian Toyos

    py tests/app/start_failures.py <chevoz> <test_app_start_report> <work folder>
"""

import os
import shutil
import subprocess
import sys
from pathlib import Path

EXIT_FAILED = 1     # main.cpp's: SDL or the GPU (EXIT_GPU_FAILED)
EXIT_CRASHED = 4    # start_report.h's
TIMEOUT_S = 60
NOT_SHOWN = "chevoz: message box not shown"


def run(command, data, env):
	"""Runs a program on a fresh data folder; returns its exit code and its log."""
	shutil.rmtree(data, ignore_errors=True)
	data.mkdir(parents=True)
	try:
		code = subprocess.run(command, env=env, capture_output=True, timeout=TIMEOUT_S).returncode
	except subprocess.TimeoutExpired:
		return None, ""
	log = data / "logs" / "chevoz.log"
	return code, log.read_text(encoding="utf-8", errors="replace") if log.is_file() else ""


def main(argv):
	if len(argv) != 3:
		print(__doc__)
		return 2
	chevoz, crasher, work = argv[0], argv[1], Path(argv[2])
	quiet = dict(os.environ, CHEVOZ_NO_MESSAGE_BOX="1", SDL_AUDIO_DRIVER="dummy")
	data = work / "data"
	bios = work / "not_a_bios.bin"
	work.mkdir(parents=True, exist_ok=True)
	bios.write_bytes(bytes(512))
	fails = []

	def case(name, command, env, want, lines):
		code, log = run(command, data, env)
		missing = [line for line in lines if line not in log]
		ok = code == want and not missing
		print(f"{name}: exit {code}{'' if ok else ' FAIL'}")
		if not ok:
			fails.append(f"{name}: exit {code} (wanted {want}), not in the log: {missing}")
			print(log)

	window = [chevoz, "--data", str(data)]
	case("no video", window, dict(quiet, SDL_VIDEO_DRIVER="none-of-them"), EXIT_FAILED,
		["chevoz: can't start SDL", NOT_SHOWN, "logical processors"])
	case("no GPU device, a BIOS that isn't one", window + ["--bios", str(bios)],
		dict(quiet, SDL_VIDEO_DRIVER="dummy", SDL_GPU_DRIVER="none-of-them"), EXIT_FAILED,
		["chevoz: no GPU device: ", NOT_SHOWN, "chevoz: notice: Not a Saturn BIOS: "])
	crashes = [("throw", "chevoz stopped on an internal error: a thread's exception"),
		("abort", "chevoz stopped on an internal error")]
	if sys.platform == "win32":
		crashes.append(("illegal", "chevoz crashed: exception 0xC000001D (an instruction this processor doesn't have)"))
	for kind, line in crashes:
		case(f"crash: {kind}", [crasher, str(data), kind], quiet, EXIT_CRASHED, [line, NOT_SHOWN])
	print("start_failures: " + ("PASS" if not fails else "FAIL"))
	for text in fails:
		print("start_failures: " + text)
	return 1 if fails else 0


if __name__ == "__main__":
	sys.exit(main(sys.argv[1:]))
