#!/usr/bin/env python3
# Name:         gpu_shaders.py
# Description:  The GPU composer's shader (#383) compiled for SDL's GPU API: src/vdp2_gpu/compose_layout.h and
#               compose.hlsl, one text, as DXBC (Direct3D 12), SPIR-V (Vulkan) and MSL (Metal, which takes the text and
#               compiles it on the Mac). The outputs are in the repository, so building chevoz needs no shader compiler.
# Version:      0.1.0
# Created:      31-12-2026
# Modified:     31-12-2026
# Author:       Sebastian Toyos
#
#     py tools/gpu_shaders.py check             the outputs are the sources' (the ctest vdp2_gpu_shaders); no compiler
#     py tools/gpu_shaders.py build             makes them again
#     py tools/gpu_shaders.py check <folder>    the same check of another copy of src/vdp2_gpu (the test's control)
#
# build needs, on Windows, fxc (the Windows SDK's) and glslangValidator, spirv-dis, spirv-as, spirv-opt and spirv-val
# (MSYS2's mingw-w64-x86_64-glslang and -spirv-tools). GLSLANG and SPIRV_TOOLS, FXC name them when they aren't on the
# PATH or in those folders. SDL_shadercross would do the same from HLSL, with DXC and SPIRV-Cross to download: this way
# needs neither. fxc's DXBC (shader model 5.1) runs on every Direct3D 12 GPU SDL takes.
#
# check compares SHA-256: compiled/sources.txt has the hash of the text the outputs were made from and of each output,
# so an edited source, or an output changed or left behind, fails. The control shader (tests/vdp2_gpu/control) is the same
# text with BROKEN_RULE, one color calculation ratio a step off, which the bench must tell from the processor's picture.

import concurrent.futures
import glob
import hashlib
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
SOURCES = ["compose_layout.h", "compose.hlsl"]
ENTRY = "compose"
STAMP = "sources.txt"
OUTPUTS = ["compose.dxbc", "compose.spv", "compose.metal"]


def source_text(folder):
	return "".join((folder / n).read_text(encoding="utf-8").replace("\r\n", "\n") for n in SOURCES)


def sha(data):
	return hashlib.sha256(data).hexdigest()


# The bytes a file is stamped by: the text one with LF, whatever the checkout gave it
def stamped(path):
	data = path.read_bytes()
	return data.replace(b"\r\n", b"\n") if path.suffix == ".metal" else data


def stamp(folder, out):
	lines = ["source " + sha(source_text(folder).encode("utf-8"))]
	lines += [n + " " + sha(stamped(out / n)) for n in OUTPUTS]
	return "\n".join(lines) + "\n"


def check(folder, out):
	if not (out / STAMP).exists() or any(not (out / n).exists() for n in OUTPUTS):
		print("FAIL %s: an output is missing" % out)
		return False
	want = (out / STAMP).read_text(encoding="utf-8").replace("\r\n", "\n").splitlines()
	good = True
	for now, was in zip(stamp(folder, out).splitlines(), want + [""] * 8):
		if now != was:
			print("FAIL %s: %s is not the one of %s: py tools/gpu_shaders.py build" % (out, now.split()[0], STAMP))
			good = False
	if good:
		print("ok %s" % out)
	return good


def tool(name, folders):
	named = os.environ.get({"fxc": "FXC", "glslangValidator": "GLSLANG"}.get(name, ""), "")
	if named:
		return named
	if name.startswith("spirv-") and os.environ.get("SPIRV_TOOLS"):
		folders = [os.environ["SPIRV_TOOLS"]] + folders
	found = shutil.which(name)
	for f in folders:
		for p in sorted(glob.glob(f + "/" + name + "*"), reverse=True):
			if found is None and pathlib.Path(p).stem == name:
				found = p
	if found is None:
		sys.exit("gpu_shaders.py: no %s (the header says where it comes from)" % name)
	return found


def run(command):
	r = subprocess.run(command, capture_output=True, text=True)
	if r.returncode:
		raise SystemExit(" ".join(command) + "\n" + r.stdout + r.stderr)
	return r.stdout + r.stderr


def make_dxbc(hlsl, out):
	kit = ["C:/Program Files (x86)/Windows Kits/10/bin/10.*/x64"]
	said = run([tool("fxc", kit), "/nologo", "/T", "cs_5_1", "/E", ENTRY, "/O3", "/Qstrip_debug", "/Qstrip_reflect",
		"/Fo", str(out), str(hlsl)])
	# X4000 comes from every function with more than one return, whatever it returns: fxc's own noise. Any other
	# warning stops the build.
	other = sorted({l for l in said.splitlines() if "warning" in l and "X4000" not in l})
	if other:
		raise SystemExit("\n".join(other))


def make_spirv(hlsl, out, t):
	msys = ["C:/msys64/mingw64/bin", "D:/msys64/mingw64/bin"]
	run([tool("glslangValidator", msys), "-D", "-V", "--target-env", "vulkan1.0", "-S", "comp", "-e", ENTRY,
		"-o", str(t / "a.spv"), str(hlsl)])
	# glslang's HLSL has no way to say the picture's format and declares Rgba32f for a float4: the texture
	# gpu_composer.cpp makes is R8G8B8A8_UNORM, and Vulkan asks that both be the same.
	run([tool("spirv-dis", msys), "--raw-id", "-o", str(t / "a.txt"), str(t / "a.spv")])
	lines = (t / "a.txt").read_text(encoding="utf-8").splitlines()
	images = [i for i, l in enumerate(lines) if " OpTypeImage " in l]
	if len(images) != 1 or not lines[images[0]].endswith(" 2D 0 0 0 2 Rgba32f"):
		raise SystemExit("gpu_shaders.py: the picture's type isn't where it was in glslang's output")
	lines[images[0]] = lines[images[0]][:-len("Rgba32f")] + "Rgba8"
	(t / "b.txt").write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")
	run([tool("spirv-as", msys), "--target-env", "vulkan1.0", "--preserve-numeric-ids", "-o", str(t / "b.spv"), str(t / "b.txt")])
	run([tool("spirv-opt", msys), "--target-env=vulkan1.0", "-O", "--strip-debug", "-o", str(out), str(t / "b.spv")])
	run([tool("spirv-val", msys), "--target-env", "vulkan1.0", str(out)])


# Every output of every variant at the same time: fxc alone takes some 40 s each. The stamps are written once all of
# them are made, so that a build that stops halfway leaves outputs check refuses.
def build(folder, variants):
	with tempfile.TemporaryDirectory() as temp, concurrent.futures.ThreadPoolExecutor(2) as pool:
		jobs = []
		for n, (out, defines) in enumerate(variants):
			t = pathlib.Path(temp) / str(n)
			t.mkdir()
			out.mkdir(parents=True, exist_ok=True)
			(out / STAMP).unlink(missing_ok=True)
			text = "".join("#define %s 1\n" % d for d in defines) + source_text(folder)
			(out / "compose.metal").write_text(text, encoding="utf-8", newline="\n")
			(t / "compose.hlsl").write_text(text, encoding="utf-8", newline="\n")
			# glslang takes two seconds: what it refuses is known before fxc starts
			make_spirv(t / "compose.hlsl", out / "compose.spv", t)
			jobs.append(pool.submit(make_dxbc, t / "compose.hlsl", out / "compose.dxbc"))
		for j in jobs:
			j.result()
	for out, _ in variants:
		(out / STAMP).write_text(stamp(folder, out), encoding="utf-8", newline="\n")
		print("made " + ", ".join("%s (%d bytes)" % (n, (out / n).stat().st_size) for n in OUTPUTS) + " in %s" % out)


def main():
	if len(sys.argv) not in (2, 3) or sys.argv[1] not in ("check", "build"):
		sys.exit("usage: gpu_shaders.py check|build [folder]")
	folder = pathlib.Path(sys.argv[2]) if len(sys.argv) == 3 else ROOT / "src" / "vdp2_gpu"
	if sys.argv[1] == "check":
		good = check(folder, folder / "compiled")
		if len(sys.argv) == 2:
			control = ROOT / "tests" / "vdp2_gpu" / "control"
			good = check(folder, control) and good
		sys.exit(0 if good else 1)
	variants = [(folder / "compiled", [])]
	if len(sys.argv) == 2:
		variants.append((ROOT / "tests" / "vdp2_gpu" / "control", ["BROKEN_RULE"]))
	build(folder, variants)


main()
