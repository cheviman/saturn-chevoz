#!/usr/bin/env python3
"""
Name:         patches_clean.py
Description:  Configuring chevoz with its window leaves the checkout as it was (#895): the patches of
              emu/third_party/patches go on copies in the build folder (emu/cmake/patches.cmake), so `git status
              --porcelain` after each of two configures is what it was before them, and lists neither
              emu/third_party/SDL nor emu/third_party/imgui. The build compiles the copies: CMake's file API names, for
              each patched file, its copy among the sources of the target that compiled the original (SDL3-static,
              chevoz_imgui) and the original no longer, and every line a patch adds is in its copy. A file the target
              doesn't compile on this platform (SDL's Direct3D 12 backend off Windows) is said, not judged. The control
              is the tree before #895 (4f81978d's patches.cmake, which patched the submodules' checkouts): it ends with
              both submodules modified and no copies.
Version:      0.1.0
Created:      18-12-2026
Modified:     18-12-2026
Author:       Sebastian Toyos

    py emu/tests/app/patches_clean.py <build folder> [--emu <emu folder>] [--cmake <cmake>] [-- <configure args>...]

The build folder is configured twice with -DCHEVOZ_WINDOW=ON and the configure args (a generator, a toolchain); it
may be new. Exit 0 when every check holds, 1 naming each that doesn't. Run by hand: it configures SDL, about a minute.
"""

import argparse
import json
import os
import subprocess
import sys
from pathlib import Path

# The submodules chevoz patches and the targets that compile them (emu/CMakeLists.txt): the copies are in
# <build>/patched/<name>, at the path the file has in the submodule.
PATCHED = (("SDL", "SDL3-static"), ("imgui", "chevoz_imgui"))
QUERY = Path(".cmake/api/v1/query/codemodel-v2")
REPLY = Path(".cmake/api/v1/reply")


def git_status(top):
	r = subprocess.run(["git", "-C", str(top), "status", "--porcelain"], capture_output=True, text=True)
	if r.returncode:
		raise SystemExit(f"patches_clean: git status failed in {top}: {r.stderr}")
	return r.stdout.splitlines()


def configure(cmake, emu, build, extra):
	query = build / QUERY
	query.parent.mkdir(parents=True, exist_ok=True)
	query.touch()
	r = subprocess.run([cmake, "-S", str(emu), "-B", str(build), "-DCHEVOZ_WINDOW=ON", *extra],
		capture_output=True, text=True)
	if r.returncode:
		raise SystemExit(f"patches_clean: configure failed:\n{r.stdout[-3000:]}{r.stderr[-3000:]}")
	return r.stdout + r.stderr


def target_sources(build):
	"""Every target's sources, as normalized absolute paths, by target name: the file API's code model."""
	reply = build / REPLY
	index = json.loads(sorted(reply.glob("index-*.json"))[-1].read_text(encoding="utf-8"))
	model = json.loads((reply / index["reply"]["codemodel-v2"]["jsonFile"]).read_text(encoding="utf-8"))
	source_dir = Path(model["paths"]["source"])
	out = {}
	for t in model["configurations"][0]["targets"]:
		target = json.loads((reply / t["jsonFile"]).read_text(encoding="utf-8"))
		files = set()
		for s in target.get("sources", []):
			p = Path(s["path"])
			files.add(os.path.normcase(os.path.normpath(p if p.is_absolute() else source_dir / p)))
		out[t["name"]] = files
	return out


def patch_files(patch):
	"""The files a patch changes and the lines it adds to each."""
	files, current = {}, None
	for line in patch.read_text(encoding="utf-8").splitlines():
		if line.startswith("+++ b/"):
			current = files.setdefault(line[len("+++ b/"):], [])
		elif line.startswith("+") and not line.startswith("+++") and current is not None:
			current.append(line[1:])
		elif line.startswith("diff --git"):
			current = None
	return files


def check_build(emu, build):
	bad = []
	sources = target_sources(build)
	for name, target in PATCHED:
		if target not in sources:
			bad.append(f"no target {target} in the build")
			continue
		for patch in sorted((emu / "third_party" / "patches" / name).glob("*.patch")):
			for rel, added in patch_files(patch).items():
				original = os.path.normcase(os.path.normpath(emu / "third_party" / name / rel))
				copy_path = build / "patched" / name / rel
				copy = os.path.normcase(os.path.normpath(copy_path))
				if original in sources[target]:
					bad.append(f"{target} compiles {name}/{rel} from the submodule, not its patched copy")
					continue
				if copy not in sources[target]:
					print(f"patches_clean: {target} doesn't compile {name}/{rel} on this platform: not judged")
					continue
				text = copy_path.read_text(encoding="utf-8").replace("\r\n", "\n").splitlines()
				lost = [a for a in added if a not in text]
				if lost:
					bad.append(f"{copy_path} lacks {len(lost)} of the {len(added)} lines {patch.name} adds")
				else:
					print(f"patches_clean: {target} compiles {copy_path}, with the {len(added)} lines {patch.name} adds")
	return bad


def main(argv):
	extra = []
	if "--" in argv:
		extra = argv[argv.index("--") + 1:]
		argv = argv[:argv.index("--")]
	ap = argparse.ArgumentParser(description="Configuring chevoz leaves the checkout clean (#895).")
	ap.add_argument("build", type=Path)
	ap.add_argument("--emu", type=Path, default=Path(__file__).resolve().parents[2])
	ap.add_argument("--cmake", default=os.environ.get("CMAKE", "cmake"))
	args = ap.parse_args(argv)
	emu, build = args.emu.resolve(), args.build.resolve()
	top = emu.parent
	before = git_status(top)
	print(f"patches_clean: git status before: {len(before)} lines")
	bad = []
	for n in (1, 2):
		output = configure(args.cmake, emu, build, extra)
		for line in output.splitlines():
			if "Patch" in line or "Patched" in line:
				print(f"patches_clean: configure {n}: {line.strip()}")
		after = git_status(top)
		new = sorted(set(after) - set(before))
		gone = sorted(set(before) - set(after))
		for line in new:
			bad.append(f"configure {n} left in git status: {line}")
		for line in gone:
			bad.append(f"configure {n} took from git status: {line}")
		for name, _ in PATCHED:
			if any(line.endswith(f"emu/third_party/{name}") for line in after):
				bad.append(f"after configure {n}, git status lists emu/third_party/{name}")
		if not new and not gone:
			print(f"patches_clean: configure {n}: git status as before ({len(after)} lines)")
	bad += check_build(emu, build)
	for line in bad:
		print("patches_clean: FAIL: " + line)
	print("patches_clean: " + ("FAIL" if bad else "PASS"))
	return 1 if bad else 0


if __name__ == "__main__":
	sys.exit(main(sys.argv[1:]))
