#!/usr/bin/env python3
"""
Name:         lost_gpu.py
Description:  chevoz on a lost GPU device (#887): with its Direct3D 12 device removed in the first frame or after
              119, before the frame's command buffer or before it draws, the window says "the GPU device was lost"
              on stderr and ends with exit code 1, where it crashed inside SDL (0xC0000005 in
              D3D12_INTERNAL_PushUniformData, Windows Sandbox's first present). The control is the same run with no
              removal: it runs its frames and ends with 0. The device removed after chevoz's check and before SDL
              draws is the window the check leaves (libsdl-org/SDL#16260): those runs are shown, not judged. Run by
              hand on Windows: it needs a display and a Direct3D 12 adapter, which no CI runner has.
Version:      0.1.0
Created:      18-12-2026
Modified:     18-12-2026
Author:       Sebastian Toyos

    py emu/tests/app/lost_gpu.py <chevoz.exe> [--bios <file> --disc <file>] [--timeout <seconds>]

With --bios and --disc the cases run again with the disc playing, so the frame's picture is blitted (present.cpp,
SDL_BlitGPUTexture) when the device goes: the Sandbox's run was a disc's.

chevoz must be built with its development layer (CHEVOZ_DEV_LAYER, the default): --lose-gpu and --pad-script are
its. Each run gets a fresh --data folder and a pad script that waits, then quits; the device is removed (gpu_probe.cpp,
ID3D12Device5::RemoveDevice) in the interface frame the case names, before the script's quit, at the point it names
(main.cpp's --lose-gpu <n>:<when>).
"""

import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

# The pad script: the interface frames the window runs before it quits, past every removal below.
WAIT_FRAMES = 240
PAD_SCRIPT = f"wait {WAIT_FRAMES}\nquit\n"
# The cases: a name, and --lose-gpu's value (None: no removal). Frame 1 is the first present, the Sandbox's case; 120
# is after frames were presented. start: before the frame's command buffer; draw: with its swapchain texture, before
# chevoz's check that the device still works.
CASES = (("control: no removal", None), ("frame 1, start", "1:start"), ("frame 1, draw", "1:draw"),
	("frame 120, start", "120:start"), ("frame 120, draw", "120:draw"))
# After the check, before SDL draws: shown, not judged.
WINDOW_CASES = (("frame 1, late", "1:late"), ("frame 120, late", "120:late"))
# main.cpp's EXIT_GPU_FAILED.
EXIT_GPU_FAILED = 1
# Windows' access violation, the crash #887 found, as a process's exit code.
ACCESS_VIOLATION = 0xC0000005
TIMEOUT_S = 120
LOST_LINE = "chevoz: the GPU device was lost: "


def run_case(chevoz, frame, game, timeout):
	"""Runs chevoz once; returns its exit code (unsigned 32 bits) and its stderr, or None on a timeout."""
	with tempfile.TemporaryDirectory() as tmp:
		tmp = Path(tmp)
		(tmp / "data").mkdir()
		pad = tmp / "lost_gpu.pad"
		pad.write_text(PAD_SCRIPT)
		cmd = [str(chevoz), "--data", str(tmp / "data"), "--pad-script", str(pad)] + game
		if frame is not None:
			cmd += ["--lose-gpu", str(frame)]
		try:
			r = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)
		except subprocess.TimeoutExpired:
			return None, ""
		return r.returncode & 0xFFFFFFFF, r.stderr


def main(argv):
	if sys.platform != "win32":
		print("lost_gpu: Windows only (Direct3D 12's RemoveDevice): not run")
		return 0
	ap = argparse.ArgumentParser(description="chevoz says a lost GPU device and ends, instead of crashing (#887).")
	ap.add_argument("chevoz", type=Path, help="chevoz.exe, built with its development layer")
	ap.add_argument("--bios", type=Path, help="a BIOS, to run the cases again with --disc playing")
	ap.add_argument("--disc", type=Path, help="a disc (.cue or .iso) to play in the second round")
	ap.add_argument("--timeout", type=int, default=TIMEOUT_S, help="seconds a run may take (default: %(default)s)")
	args = ap.parse_args(argv)
	if (args.bios is None) != (args.disc is None):
		ap.error("--bios and --disc go together")
	rounds = [("gallery", [])]
	if args.disc is not None:
		rounds.append(("disc", ["--bios", str(args.bios), "--disc", str(args.disc)]))
	fails = []
	for (where, game), (case, frame) in [(r, c) for r in rounds for c in CASES + WINDOW_CASES]:
		name = f"{where}, {case}"
		code, err = run_case(args.chevoz, frame, game, args.timeout)
		lines = [line for line in err.splitlines() if "GPU" in line or "--lose-gpu" in line]
		print(f"{name}: exit {'timeout' if code is None else hex(code)}")
		for line in lines:
			print(f"  {line}")
		if (case, frame) in WINDOW_CASES:
			print("  (the check's window, libsdl-org/SDL#16260: not judged)")
			continue
		if code is None:
			fails.append(f"{name}: chevoz did not end in {args.timeout} s")
			continue
		if code == ACCESS_VIOLATION:
			fails.append(f"{name}: chevoz crashed (access violation)")
		if frame is None:
			if code != 0:
				fails.append(f"{name}: chevoz ended with {hex(code)}, not 0")
			if LOST_LINE in err:
				fails.append(f"{name}: chevoz said its device was lost with no removal")
			continue
		n, when = frame.split(":")
		if f"--lose-gpu: the device was removed in frame {n}, {when}" not in err:
			fails.append(f"{name}: the probe did not remove the device")
		if code != EXIT_GPU_FAILED:
			fails.append(f"{name}: chevoz ended with {hex(code)}, not {EXIT_GPU_FAILED}")
		if LOST_LINE not in err:
			fails.append(f"{name}: chevoz did not say the device was lost")
	if not fails:
		print("lost_gpu: PASS")
		return 0
	for text in fails:
		print(f"lost_gpu: FAIL {text}")
	return 1


if __name__ == "__main__":
	sys.exit(main(sys.argv[1:]))
