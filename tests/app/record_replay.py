#!/usr/bin/env python3
"""The window's recording replayed by chevoz_headless (#261): test_app_record_replay records through the window's core
thread and writes the window's frame hashes; the headless replays each recording and must give the same lines. The
control moves one press of the recording a frame later: the same lines before it, others from it on.
  record_replay.py <test_app_record_replay> <chevoz_headless> <work folder>"""
import json
import pathlib
import subprocess
import sys

FRAMES = 90


def replay(headless, work, recording, out, state=None):
	args = [headless, str(work / "disc.iso"), str(FRAMES), str(work / "bios.bin"), "--replay", str(recording),
		"--frame-hashes", str(out)]
	if state:
		args += ["--load-state", str(state)]
	run = subprocess.run(args, capture_output=True, text=True)
	return run.returncode, run.stdout + run.stderr, out.read_text().splitlines() if out.exists() else []


def main():
	recorder, headless, work = sys.argv[1], sys.argv[2], pathlib.Path(sys.argv[3]).resolve()
	if subprocess.run([recorder, str(work)]).returncode != 0:
		return 1
	for name, state in (("power", None), ("state", work / "state.rec.state")):
		window = (work / f"{name}.hashes").read_text().splitlines()
		code, log, lines = replay(headless, work, work / f"{name}.rec", work / f"{name}-headless.hashes", state)
		if code != 0 or lines != window or not window:
			print(f"FAIL {name}: the headless's replay gives {len(lines)} lines, the window's run {len(window)}; exit {code}\n{log}")
			return 1
		print(f"{name}: {len(window)} frames, the same hashes in the window and in the headless")

	# Control: the first press (Right, at play()'s frame 30) a frame later, with the SMPC bytes it gives moved with it.
	lines = (work / "power.rec").read_text().splitlines()
	for i, text in enumerate(lines[1:], 1):
		entry = json.loads(text)
		if "set" in entry and entry["frame"] >= 30:
			moved = entry["frame"]
			entry["frame"] = moved + 1
			lines[i] = json.dumps(entry)
			break
	else:
		print("FAIL control: the recording has no press to move")
		return 1
	(work / "moved.rec").write_text("\n".join(lines) + "\n")
	code, log, got = replay(headless, work, work / "moved.rec", work / "moved.hashes")
	window = (work / "power.hashes").read_text().splitlines()
	differs = [int(a.split()[0]) for a, b in zip(window, got) if a != b]
	if code != 0 or len(got) != len(window) or not differs or differs[0] < moved:
		print(f"FAIL control: the press moved from frame {moved}: exit {code}, frames that differ {differs[:5]}\n{log}")
		return 1
	print(f"control: the press of frame {moved} moved a frame: the first different frame is {differs[0]}")
	return 0


if __name__ == "__main__":
	sys.exit(main())
