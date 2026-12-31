#!/usr/bin/env python3
# Name:         shaders.py
# Description:  The GPU composer's compiled shaders are their source's (#383): tools/gpu_shaders.py check passes on the
#               repository's, and, the control, refuses a copy with one byte of the source changed, one with an output
#               changed and one with an output missing. No shader compiler needed.
# Version:      0.1.0
# Created:      31-12-2026
# Modified:     31-12-2026
# Author:       Sebastian Toyos
#
#     py tests/vdp2_gpu/shaders.py <a folder to write in>

import pathlib
import shutil
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
TOOL = ROOT / "tools" / "gpu_shaders.py"


def check(*folder):
	r = subprocess.run([sys.executable, str(TOOL), "check", *map(str, folder)], capture_output=True, text=True)
	return r.returncode, r.stdout + r.stderr


def change(path):
	data = bytearray(path.read_bytes())
	data[len(data) // 2] ^= 1
	path.write_bytes(data)


def main():
	out = pathlib.Path(sys.argv[1])
	failed = 0
	code, said = check()
	print(said, end="")
	failed += code != 0
	cases = [("the same", lambda f: None, 0),
		("the source changed", lambda f: change(f / "compose.hlsl"), 1),
		("the layout changed", lambda f: change(f / "compose_layout.h"), 1),
		("an output changed", lambda f: change(f / "compiled" / "compose.spv"), 1),
		("an output missing", lambda f: (f / "compiled" / "compose.dxbc").unlink(), 1)]
	for name, edit, want in cases:
		folder = out / name.replace(" ", "-")
		shutil.rmtree(folder, ignore_errors=True)
		shutil.copytree(ROOT / "src" / "vdp2_gpu", folder)
		edit(folder)
		code, _ = check(folder)
		good = (code != 0) == (want != 0)
		print("%s control, %s: %s" % ("ok" if good else "FAIL", name, "refused" if code else "passes"))
		failed += not good
	sys.exit(1 if failed else 0)


main()
