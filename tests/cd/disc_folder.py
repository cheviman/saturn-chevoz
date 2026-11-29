#!/usr/bin/env python3
"""
Name:         disc_folder.py
Description:  The emulator's disc folders against satdisc (#70): for each folder, satdisc writes its image with
              SOURCE_DATE_EPOCH set and test_cd_disc_folder checks that the image the emulator builds in memory,
              and every sector its CD reader serves, is that .iso byte for byte. Controls: a different date must
              differ (the dates are compared), and with SOURCE_DATE_EPOCH unset the emulator's image is the one
              dated DISC_FOLDER_DATE (two runs give the same hash).
Version:      0.1.0
Created:      29-11-2026
Modified:     29-11-2026
Author:       Sebastian Toyos

Usage: disc_folder.py <satdisc> <test_cd_disc_folder> [<disc folder>...]
The folders given (the SDK's hello.cd, say) are checked besides the ones made here; each must hold its IP.BIN.
"""

import os
import random
import subprocess
import sys
import tempfile
from pathlib import Path

# The date the image carries when SOURCE_DATE_EPOCH is set here: satdisc_test.py's (1996-01-01 12:00:00 UTC).
DATE = 820497600
# A day later: the control, whose dates must make the images differ.
DATE_CONTROL = DATE + 86400
# The emulator's date when SOURCE_DATE_EPOCH is unset: emu/src/headless/disc_folder.h's DISC_FOLDER_DATE.
DISC_FOLDER_DATE = 820497600
# Bytes in the system area's 16 sectors: an IP.BIN is 1 to this many (ECMA-119's system area, 16 x 2048).
SYSTEM_AREA_BYTES = 16 * 2048
# The seed of the folders' bytes: the same folders on every run and system.
SEED = 70

# A flat disc as the SDK writes one, and #195's tree (folders, names that aren't 8.3), each with its IP.BIN in the root.
FOLDERS = {
	"flat": {"A.BIN": 200000, "DATA.DAT": 2048, "ONE.BIN": 1, "ABS.TXT": 6, "BIB.TXT": 6, "CPY.TXT": 6, "IP.BIN": 4352},
	"tree": {"A.BIN": 3000, "ABS.TXT": 6, "BIB.TXT": 6, "CPY.TXT": 6, "IP.BIN": SYSTEM_AREA_BYTES,
		"inputs/test1": 700, "inputs/test1.expected": 900, "json-patch-tests/spec_tests.json": 0,
		"Ñandú.txt": 10, "deep/a/b/c/d/e/f/leaf.bin": 1},
}


def run(cmd, date):
	env = os.environ.copy()
	env.pop("SOURCE_DATE_EPOCH", None)
	if date is not None:
		env["SOURCE_DATE_EPOCH"] = str(date)
	return subprocess.run(cmd, env=env, capture_output=True, text=True)


def main():
	if len(sys.argv) < 3:
		print("usage: disc_folder.py <satdisc> <test_cd_disc_folder> [<disc folder>...]")
		return 2
	satdisc, checker = (str(Path(p).resolve()) for p in sys.argv[1:3])
	rng = random.Random(SEED)
	failures = []
	with tempfile.TemporaryDirectory() as tmpdir:
		tmp = Path(tmpdir)
		folders = []
		for name, files in FOLDERS.items():
			root = tmp / name
			for rel, size in files.items():
				(root / rel).parent.mkdir(parents=True, exist_ok=True)
				(root / rel).write_bytes(bytes(rng.getrandbits(8) for _ in range(size)))
			folders.append(root)
		folders += [Path(p).resolve() for p in sys.argv[3:]]

		for n, folder in enumerate(folders):
			out = tmp / f"out{n}"
			out.mkdir()
			images = {}
			for date in (DATE, DATE_CONTROL, DISC_FOLDER_DATE):
				res = run([satdisc, "iso", str(folder), str(folder / "IP.BIN"), str(out), f"d{date}"], date)
				if res.returncode != 0:
					failures.append(f"{folder}: satdisc iso exited {res.returncode}: {res.stderr.strip()}")
				images[date] = out / f"d{date}.iso"
			if any(not p.exists() for p in images.values()):
				continue
			checks = (
				(DATE, images[DATE], True, "the image satdisc writes with the same date"),
				(DATE, images[DATE_CONTROL], False, "control: satdisc's image of a day later"),
				(None, images[DISC_FOLDER_DATE], True, "SOURCE_DATE_EPOCH unset: satdisc's image of DISC_FOLDER_DATE"),
			)
			for date, iso, same, what in checks:
				res = run([checker, str(folder), str(iso)], date)
				if (res.returncode == 0) != same:
					failures.append(f"{folder.name}, {what}: test_cd_disc_folder exited {res.returncode}, want "
						f"{'0' if same else '1'}: {(res.stdout + res.stderr).strip()}")
				else:
					print(f"ok: {folder.name}, {what}: {'identical' if same else 'differs'}"
						+ (f" ({res.stdout.strip()[4:]})" if same else ""))
	for f in failures:
		print("FAIL:", f)
	return 1 if failures else 0


if __name__ == "__main__":
	sys.exit(main())
