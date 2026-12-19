#!/usr/bin/env python3
"""
Name:         no_audio_library.py
Description:  chevoz on a Linux where no sound library loads (cheviman/saturn-fullset#866): its window opens and runs without sound, with
              the notice it shows when no audio device answers. Run by hand: it needs a display (the window runs
              its pad script, which no CI runner has).
Version:      0.1.0
Created:      17-12-2026
Modified:     17-12-2026
Author:       Sebastian Toyos

    python3 emu/tests/app/no_audio_library.py <chevoz> [--timeout <seconds>]

The stubs are built in a temporary folder: one real ELF per sound library name, linked against an absent library
whose soname is a name nobody has, so the loader finds the stub first through LD_LIBRARY_PATH and fails on the
missing dependency, as it would on a machine without the library. The absent library is deleted afterwards, so only
the stubs are left. Chevoz runs with a fresh --data folder and a pad script that waits for the notice chevoz shows
when no audio device answers, then quits. It passes when it exits 0, says its audio could not start, does not stop
at SDL_Init, and the pad script saw the notice and no line failed.
"""

import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

# The names SDL3's Linux build loads its ALSA, PulseAudio, PipeWire, JACK and sndio drivers by (its
# SDL_AUDIO_DRIVER_*_DYNAMIC names, emu/third_party/SDL's CMake), so none of them answers.
SOUND_LIBRARIES = ("libasound.so.2", "libpulse.so.0", "libpipewire-0.3.so.0", "libjack.so.0", "libsndio.so.7")
# The library every stub needs and nobody has: its name is the stub's DT_NEEDED, so dlopen() fails there.
ABSENT = "libjanus_absent_866.so"
# chevoz's --pad-script lines, main.cpp's PadScript: the notice is the one chevoz shows when no audio device
# answers, and quit ends the run with exit code 0, or 3 when an expect failed.
PAD_SCRIPT = "wait 60\nexpect notice no audio device\nquit\n"
# How long chevoz may run before the test gives up.
TIMEOUT_S = 180
# The line the pad log shows when the notice expect succeeded.
NOTICE_OK = "expect notice no audio device ok"


def run_cc(args):
	"""Runs one cc call; raises SystemExit with the command and its stderr when it fails."""
	r = subprocess.run(args, capture_output=True, text=True)
	if r.returncode:
		raise SystemExit(f"no_audio_library: {' '.join(args)} failed:\n{r.stdout}{r.stderr}")


def main(argv):
	if sys.platform != "linux":
		print("no_audio_library: Linux only (the sound libraries are dlopen()ed there): not run")
		return 0
	ap = argparse.ArgumentParser(description="chevoz runs without sound when no sound library loads (cheviman/saturn-fullset#866).")
	ap.add_argument("chevoz", type=Path, help="the chevoz binary with a window")
	ap.add_argument("--timeout", type=int, default=TIMEOUT_S, help="seconds chevoz may run (default: %(default)s)")
	args = ap.parse_args(argv)
	with tempfile.TemporaryDirectory() as tmp:
		tmp = Path(tmp)
		(tmp / "stub.c").write_text("int janus_stub_866(void) { return 0; }\n")
		(tmp / "absent.c").write_text("int janus_absent_866(void) { return 0; }\n")
		# The soname is the bare absent name, so a stub linked against it carries that as its DT_NEEDED, not the
		# build path the linker would otherwise write.
		run_cc(["cc", "-shared", "-fPIC", "-o", str(tmp / ABSENT), str(tmp / "absent.c"),
				"-Wl,-soname," + ABSENT])
		stubs = tmp / "stubs"
		stubs.mkdir()
		for name in SOUND_LIBRARIES:
			# A real ELF of the right class whose DT_NEEDED nobody has, so dlopen() finds it first through
			# LD_LIBRARY_PATH and fails there, as on a machine without the library; an empty file could make
			# glibc keep looking.
			run_cc(["cc", "-shared", "-fPIC", "-o", str(stubs / name), str(tmp / "stub.c"),
					"-Wl,--no-as-needed", str(tmp / ABSENT)])
		# The stubs are linked, not loaded, so the absent library can go now: only the stubs are left to find.
		(tmp / ABSENT).unlink()
		(tmp / "data").mkdir()
		pad = tmp / "no_audio.pad"
		pad.write_text(PAD_SCRIPT)
		old = os.environ.get("LD_LIBRARY_PATH")
		env = dict(os.environ, LD_LIBRARY_PATH=str(stubs) + (":" + old if old else ""))
		try:
			r = subprocess.run([str(args.chevoz), "--data", str(tmp / "data"), "--pad-script", str(pad)],
							   capture_output=True, text=True, env=env, timeout=args.timeout)
		except subprocess.TimeoutExpired:
			print(f"no_audio_library: FAIL chevoz did not end in {args.timeout} s")
			return 1
		log = (tmp / "no_audio.pad.log").read_text() if (tmp / "no_audio.pad.log").is_file() else ""
		print(f"chevoz exit code: {r.returncode}")
		print("--- stderr (last 20 lines) ---")
		for line in r.stderr.splitlines()[-20:]:
			print(line)
		print("--- pad log ---")
		print(log)
		fails = []
		if r.returncode != 0:
			fails.append(f"chevoz ended with {r.returncode}")
		if "chevoz: no audio:" not in r.stderr:
			fails.append("chevoz did not say its audio could not start (were the libraries hidden?)")
		if "chevoz: SDL_Init:" in r.stderr:
			fails.append("chevoz stopped at SDL_Init: no window")
		if NOTICE_OK not in log:
			fails.append("the window did not show the no audio device notice")
		if "FAIL" in log:
			fails.append("a pad script line failed")
		if not fails:
			print("no_audio_library: PASS")
			return 0
		for text in fails:
			print(f"no_audio_library: FAIL {text}")
		return 1


if __name__ == "__main__":
	sys.exit(main(sys.argv[1:]))