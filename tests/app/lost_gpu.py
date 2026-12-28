#!/usr/bin/env python3
"""
Name:         lost_gpu.py
Description:  chevoz on a lost GPU device (#293). With the GPU adapter on "hardware", its Direct3D 12 device removed in
              the first frame or after 119, before the frame's command buffer or before it draws, the window says "the
              GPU device was lost" on stderr and ends with exit code 1, where it crashed inside SDL (0xC0000005 in
              D3D12_INTERNAL_PushUniformData, Windows Sandbox's first present). With the adapter on "auto" (the
              default), a device lost in the first frame is replaced by one on Direct3D 12's software adapter (WARP):
              the window says so on stderr and in its notice, runs on and ends with 0; a device lost after frame 1
              ends the window as on "hardware". On "warp" the window runs on the software adapter from the start, and
              a loss there ends it. The controls are the runs with no removal: they run their frames and end with 0.
              The device removed after chevoz's check and before the frame's draw (late) is the window the check
              leaves: SDL and Dear ImGui then make nothing and write through NULL, which the patches in
              emu/third_party/patches guard, so the frame draws nothing and the next frame's check ends the window
              (or, in frame 1 on "auto", moves it to WARP). A GPU that gives no device at all (create, #374) is WARP's on "auto"
              too, and ends "hardware" with 1. Run by hand on Windows: it needs a display and a Direct3D
              12 adapter, which no CI runner has.
Version:      0.4.0
Created:      18-12-2026
Modified:     28-12-2026 (0.4.0: no device given at the start, #374), 18-12-2026 (0.3.0: the late cases judged, after the SDL and Dear ImGui patches' guards; 0.2.0: the
              adapter setting's cases, the fallback to WARP in the first frame)
Author:       Sebastian Toyos

    py emu/tests/app/lost_gpu.py <chevoz.exe> [--bios <file> --disc <file>] [--timeout <seconds>]

With --bios and --disc the cases run again with the disc playing, so the frame's picture is blitted (present.cpp,
SDL_BlitGPUTexture) when the device goes: the Sandbox's run was a disc's.

chevoz must be built with its development layer (CHEVOZ_DEV_LAYER, the default): --lose-gpu and --pad-script are
its. Each run gets a fresh --data folder and a pad script that waits, then quits; the device is removed (gpu_watch.cpp,
ID3D12Device5::RemoveDevice) in the interface frame the case names, before the script's quit, at the point it names
(main.cpp's --lose-gpu <n>:<when>), and --gpu-adapter is the case's.
"""

import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

# The pad script: the interface frames the window runs before it quits, past every removal below.
WAIT_FRAMES = 240
PAD_SCRIPT = f"wait {WAIT_FRAMES}\nquit\n"
# A fallback's pad script also asks for the window's notice (main.cpp, moveToWarp): a failed expect is exit code 3.
NOTICE_TEXT = "software renderer (WARP)"
FALLBACK_SCRIPT = f"wait {WAIT_FRAMES}\nexpect notice {NOTICE_TEXT}\nquit\n"
# What a run must end as.
ENDS_LOST = "lost"          # exit 1 and the lost line
ENDS_FALLBACK = "fallback"  # exit 0, the fallback line, the notice
ENDS_RUNS = "runs"          # exit 0, nothing lost
# The cases: a name, --gpu-adapter's value, --lose-gpu's value (None: no removal) and how the run ends. Frame 1 is the
# first present, the Sandbox's case; 120 is after frames were presented. start: before the frame's command buffer;
# draw: with its swapchain texture, before chevoz's check that the device still works.
CASES = (
	("hardware, control: no removal", "hardware", None, ENDS_RUNS),
	("hardware, frame 1, start", "hardware", "1:start", ENDS_LOST),
	("hardware, frame 1, draw", "hardware", "1:draw", ENDS_LOST),
	("hardware, frame 120, start", "hardware", "120:start", ENDS_LOST),
	("hardware, frame 120, draw", "hardware", "120:draw", ENDS_LOST),
	("auto, control: no removal", "auto", None, ENDS_RUNS),
	("auto, frame 1, start", "auto", "1:start", ENDS_FALLBACK),
	("auto, frame 1, draw", "auto", "1:draw", ENDS_FALLBACK),
	("auto, frame 120, start", "auto", "120:start", ENDS_LOST),
	("auto, frame 120, draw", "auto", "120:draw", ENDS_LOST),
	("warp, control: no removal", "warp", None, ENDS_RUNS),
	("warp, frame 1, start", "warp", "1:start", ENDS_LOST),
)
# After the check, before the frame's draw: frame 1's buffers, textures and transfer buffers are new (Dear ImGui's
# patch), frame 120's uniform buffers come from SDL's pool (SDL's patch).
LATE_CASES = (("hardware, frame 1, late", "hardware", "1:late", ENDS_LOST),
	("hardware, frame 120, late", "hardware", "120:late", ENDS_LOST),
	("auto, frame 1, late", "auto", "1:late", ENDS_FALLBACK),
	("auto, frame 120, late", "auto", "120:late", ENDS_LOST),
	("warp, frame 120, late", "warp", "120:late", ENDS_LOST))
# No device given at the start (--lose-gpu 1:create, #374): the software adapter's, or the end.
CREATE_CASES = (("auto, no device at the start", "auto", "1:create", ENDS_FALLBACK),
	("hardware, no device at the start", "hardware", "1:create", ENDS_LOST))
NO_DEVICE_LINE = "chevoz: no GPU device"
# main.cpp's EXIT_GPU_FAILED.
EXIT_GPU_FAILED = 1
# Windows' access violation, the crash #293 found, as a process's exit code.
ACCESS_VIOLATION = 0xC0000005
TIMEOUT_S = 120
LOST_LINE = "chevoz: the GPU device was lost: "
FALLBACK_LINE = "was lost before the first frame was done"
# The line chevoz logs for its device: the driver, then the adapter's name; the fallback line ends with the software
# adapter's.
GPU_LINE = "chevoz: GPU "
GOES_ON = "the window goes on with direct3d12, "


def run_case(chevoz, adapter, frame, script, game, timeout):
	"""Runs chevoz once; returns its exit code (unsigned 32 bits) and its stderr, or None on a timeout."""
	with tempfile.TemporaryDirectory() as tmp:
		tmp = Path(tmp)
		(tmp / "data").mkdir()
		pad = tmp / "lost_gpu.pad"
		pad.write_text(script)
		cmd = [str(chevoz), "--data", str(tmp / "data"), "--pad-script", str(pad), "--gpu-adapter", adapter] + game
		if frame is not None:
			cmd += ["--lose-gpu", str(frame)]
		try:
			r = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)
		except subprocess.TimeoutExpired:
			return None, ""
		return r.returncode & 0xFFFFFFFF, r.stderr


def judge(name, frame, ends, code, err, fails):
	"""Adds to fails what the run did that its case doesn't allow."""
	if code is None:
		fails.append(f"{name}: chevoz did not end")
		return
	if code == ACCESS_VIOLATION:
		fails.append(f"{name}: chevoz crashed (access violation)")
	if frame is not None and frame.endswith(":create"):
		want = 0 if ends == ENDS_FALLBACK else EXIT_GPU_FAILED
		if code != want or NO_DEVICE_LINE not in err:
			fails.append(f"{name}: chevoz ended with {hex(code)} (wanted {want}), saying it had no device: {NO_DEVICE_LINE in err}")
		return
	if not any(line.startswith(GPU_LINE) for line in err.splitlines()):
		fails.append(f"{name}: chevoz did not say its device's adapter")
	if frame is not None:
		n, when = frame.split(":")
		if f"--lose-gpu: the device was removed in frame {n}, {when}" not in err:
			fails.append(f"{name}: the probe did not remove the device")
	want = 0 if ends in (ENDS_RUNS, ENDS_FALLBACK) else EXIT_GPU_FAILED
	if code != want:
		fails.append(f"{name}: chevoz ended with {hex(code)}, not {want}")
	if (LOST_LINE in err) != (ends == ENDS_LOST):
		fails.append(f"{name}: the lost line {'missing' if ends == ENDS_LOST else 'said'}")
	if (FALLBACK_LINE in err) != (ends == ENDS_FALLBACK):
		fails.append(f"{name}: the fallback line {'missing' if ends == ENDS_FALLBACK else 'said'}")
	if ends == ENDS_FALLBACK and GOES_ON not in err:
		fails.append(f"{name}: the fallback did not say the adapter it goes on with")


def main(argv):
	if sys.platform != "win32":
		print("lost_gpu: Windows only (Direct3D 12's RemoveDevice and WARP): not run")
		return 0
	ap = argparse.ArgumentParser(description="chevoz on a lost GPU device: the message, or the software adapter (#293).")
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
	for (where, game), (case, adapter, frame, ends) in [(r, c) for r in rounds for c in CASES + LATE_CASES + CREATE_CASES]:
		name = f"{where}, {case}"
		script = FALLBACK_SCRIPT if ends == ENDS_FALLBACK else PAD_SCRIPT
		code, err = run_case(args.chevoz, adapter, frame, script, game, args.timeout)
		lines = [line for line in err.splitlines() if "GPU" in line or "--lose-gpu" in line or "software" in line]
		print(f"{name}: exit {'timeout' if code is None else hex(code)}")
		for line in lines:
			print(f"  {line}")
		judge(name, frame, ends, code, err, fails)
	if not fails:
		print("lost_gpu: PASS")
		return 0
	for text in fails:
		print(f"lost_gpu: FAIL {text}")
	return 1


if __name__ == "__main__":
	sys.exit(main(sys.argv[1:]))
