#!/usr/bin/env python3
"""chevoz_libretro against chevoz_headless (#93): test_libretro_host drives the core as a frontend and writes its frame
hashes, its sound and the input it gave; chevoz_headless runs the same BIOS, disc and input, and must give the same
lines and the same sound. The control moves one press a frame later: other frames from it on.
  libretro.py <test_libretro_host> <chevoz_libretro> <chevoz_headless> <work folder> <chd> [<bios> <disc>]"""
import array
import json
import pathlib
import struct
import subprocess
import sys

FRAMES = 1200
WAV_HEADER = 44


def headless(program, disc, bios, work, name, inputs):
	out = work / f"{name}.hashes"
	audio = work / f"{name}.wav"
	run = subprocess.run([program, str(disc), str(FRAMES), str(bios), "--input", str(inputs), "--frame-hashes", str(out),
		"--audio", str(audio)], capture_output=True, text=True)
	if run.returncode != 0:
		print(run.stdout + run.stderr)
		raise SystemExit(f"FAIL chevoz_headless exit {run.returncode}")
	return out.read_text().splitlines(), audio.read_bytes()


def to_int16(wav):
	"""--audio's 32-bit float samples as the core gives them: 16 bits, full scale 32768."""
	start = wav.index(b"data") + 8
	floats = array.array("f", wav[start:])
	return array.array("h", (max(-32768, min(32767, round(v * 32768))) for v in floats))


def main():
	host, core, program, work = sys.argv[1], sys.argv[2], sys.argv[3], pathlib.Path(sys.argv[4]).resolve()
	chd = str(pathlib.Path(sys.argv[5]).resolve())
	given = [str(pathlib.Path(p).resolve()) for p in sys.argv[6:8]]
	if subprocess.run([host, core, str(work), chd] + given).returncode != 0:
		return 1
	bios = work / "system" / (pathlib.Path(given[0]).name if given else "bios.bin")
	disc = pathlib.Path(given[1]) if given else work / "disc.iso"
	mine = (work / "core.hashes").read_text().splitlines()
	lines, wav = headless(program, disc, bios, work, "headless", work / "input.json")
	if len(mine) != FRAMES or mine != lines:
		differs = next((a for a, b in zip(mine, lines) if a != b), None)
		print(f"FAIL the core gives {len(mine)} frames, the headless {len(lines)}; the first of the core's that differs: {differs}")
		return 1
	pictures = len({line.split()[1] for line in lines})
	print(f"{FRAMES} frames ({pictures} pictures), the same hashes in the core and in the headless")
	sound = array.array("h", (work / "core.audio").read_bytes())
	expected = to_int16(wav)
	if sound != expected or not any(sound):
		print(f"FAIL the core's sound is {len(sound)} values, the headless's {len(expected)}; silent: {not any(sound)}")
		return 1
	print(f"{len(sound) // 2} samples of sound, the same as the headless's")

	if given:
		return 0
	steps = json.loads((work / "input.json").read_text())
	moved = next(s for s in steps if s["frame"] == 30)
	moved["frame"] += 1
	(work / "moved.json").write_text(json.dumps(steps))
	other, _ = headless(program, disc, bios, work, "moved", work / "moved.json")
	differs = [i for i, (a, b) in enumerate(zip(mine, other)) if a != b]
	if not differs or differs[0] < 30:
		print(f"FAIL control: the press moved from frame 30: frames that differ {differs[:5]}")
		return 1
	print(f"control: the press of frame 30 moved a frame: the first different frame line is {differs[0] + 1}")
	return 0


if __name__ == "__main__":
	sys.exit(main())
