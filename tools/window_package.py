#!/usr/bin/env python3
"""
Name:         window_package.py
Description:  The package of chevoz's window given to people, built with profile-guided optimisation (#374, #143): a
              build with CHEVOZ_PGO=GENERATE, one training run a disc, one after another (each run adds its own profile;
              runs at once all write chevoz!1.pgc and only the last is left), a build with USE, the same runs again with
              the same frame hashes, then a folder and one .zip with the program, its licences and FILES.txt (size and
              SHA-256 of each), and the unpacked copy started. Python alone: no bash or PowerShell; on Windows it takes
              Visual Studio's compiler, CMake and Ninja itself. No disc and no BIOS go into the package.
Version:      0.1.0
Created:      28-12-2026
Modified:     28-12-2026
Author:       Sebastian Toyos

    py tools/window_package.py --bios <bios> --train <disc> [--train <disc>...] [--frames <n>] [--build <folder>]
        [--out <folder>] [--jobs <n>] [--no-window-check]
"""

import argparse
import hashlib
import os
import platform
import shutil
import subprocess
import sys
import tempfile
import time
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
# Frames a training run takes: the BIOS is about 700 of them on an SDK disc, the rest is the game's. Code no run
# reached is optimised for size (CMakeLists.txt, CHEVOZ_PGO), so a disc that does what the player's does is the one
# to give.
TRAIN_FRAMES = 3000
# The game frames the unpacked copy's window plays before it quits, and the seconds that may take.
CHECK_FRAMES = 120
CHECK_TIMEOUT_S = 300
EXE = "chevoz.exe" if os.name == "nt" else "chevoz"
# The licences of what is linked into the program (CREDITS.md): the file, and its name in the package.
LICENCES = (
	("LICENSE", "LICENSE"), ("CREDITS.md", "CREDITS.md"),
	("third_party/SDL/LICENSE.txt", "licenses/SDL.txt"),
	("third_party/imgui/LICENSE.txt", "licenses/imgui.txt"),
	("third_party/libchdr/LICENSE.txt", "licenses/libchdr.txt"),
	("third_party/libchdr/deps/lzma-25.01/LICENSE", "licenses/lzma.txt"),
	("third_party/licenses/libchdr/deps/zstd-1.5.7/LICENSE", "licenses/zstd.txt"),
	("third_party/licenses/libchdr/deps/miniz-3.1.1/LICENSE", "licenses/miniz.txt"),
	("third_party/cdblock/LICENSE", "licenses/cdblock.txt"),
	("third_party/cdblock/MAME-NOTICE.txt", "licenses/cdblock-mame.txt"),
	("third_party/fonts/inter/LICENSE.txt", "licenses/font-inter.txt"),
	("third_party/fonts/jetbrains-mono/OFL.txt", "licenses/font-jetbrains-mono.txt"),
	("third_party/fonts/fontawesome/LICENSE.txt", "licenses/font-fontawesome.txt"),
	("third_party/saturn-fullset/LICENSE", "licenses/saturn-fullset.txt"),
)
SOURCE_URL = "https://github.com/cheviman/saturn-chevoz"


class PackageError(Exception):
	pass


def run(command, env=None, log=None, timeout=None, cwd=None):
	"""Runs a program; returns what it said. An error carries the end of it."""
	start = time.time()
	r = subprocess.run([str(a) for a in command], env=env, cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
		text=True, errors="replace", timeout=timeout)
	print(f"  {Path(str(command[0])).name}: {time.time() - start:.0f} s", flush=True)
	if log:
		log.write_text(r.stdout, encoding="utf-8")
	if r.returncode:
		raise PackageError(f"{command[0]} ended with {r.returncode}:\n{r.stdout[-3000:]}")
	return r.stdout


def toolchain():
	"""The environment, CMake and Ninja the build runs with."""
	env = dict(os.environ)
	if os.name != "nt":
		cmake = shutil.which("cmake")
		if not cmake:
			raise PackageError("cmake isn't on PATH")
		return env, cmake, shutil.which("ninja")
	vswhere = Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")) / "Microsoft Visual Studio" / "Installer" / "vswhere.exe"
	if not vswhere.is_file():
		raise PackageError("Visual Studio or its Build Tools aren't installed (no vswhere.exe)")
	found = run([vswhere, "-latest", "-products", "*", "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
		"-property", "installationPath"]).strip()
	if not found:
		raise PackageError("Visual Studio has no C++ compiler")
	vs = Path(found)
	# vcvars64.bat is a batch file: its variables are only there for the shell that ran it, so it prints them.
	said = subprocess.run(f'"{vs / "VC/Auxiliary/Build/vcvars64.bat"}" >nul && set', shell=True, capture_output=True,
		text=True, errors="replace", check=True).stdout
	for line in said.splitlines():
		name, sep, value = line.partition("=")
		if sep and name:
			env[name.upper()] = value
	extension = vs / "Common7/IDE/CommonExtensions/Microsoft/CMake"
	return env, extension / "CMake/bin/cmake.exe", extension / "Ninja/ninja.exe"


def compiler_id(build):
	for file in build.glob("CMakeFiles/*/CMakeCXXCompiler.cmake"):
		for line in file.read_text(encoding="utf-8").splitlines():
			if line.startswith("set(CMAKE_CXX_COMPILER_ID "):
				return line.split('"')[1]
	raise PackageError("the build folder names no C++ compiler")


def build_step(step, build, tools, jobs):
	env, cmake, ninja = tools
	print(f"build, CHEVOZ_PGO={step}", flush=True)
	configure = [cmake, "-S", ROOT, "-B", build, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", f"-DCHEVOZ_PGO={step}"]
	if ninja:
		configure.append(f"-DCMAKE_MAKE_PROGRAM={ninja}")
	build.mkdir(parents=True, exist_ok=True)
	run(configure, env, build / f"configure-{step.lower()}.log")
	# Linked again whatever changed: the profile's steps are the link's with MSVC.
	(build / EXE).unlink(missing_ok=True)
	if step == "GENERATE":
		# An earlier run's counts stay out of this one's profile.
		(build / "chevoz.pgd").unlink(missing_ok=True)
	said = run([cmake, "--build", build, "--target", "chevoz", "-j", str(jobs)], env, build / f"build-{step.lower()}.log")
	for line in said.splitlines():
		if "profile" in line.lower() and ("function" in line.lower() or "warning" in line.lower()):
			print("  " + line.strip())


def play(exe, bios, disc, frames, hashes, env, cwd=None):
	"""One run with no window: the frames composed as the window composes them."""
	run([exe, "--bios", bios, "--disc", disc, "--frames", str(frames), "--frame-hashes", hashes], env, cwd=cwd)
	said = hashes.read_bytes()
	lines = said.count(b"\n")   # apart: Python before 3.12 takes no backslash in an f-string
	if lines != frames:
		raise PackageError(f"{disc}: {lines} frames of {frames}")
	return said


def train(build, work, tools, bios, discs, frames):
	env = tools[0]
	msvc = compiler_id(build) == "MSVC"
	clang = "Clang" in compiler_id(build)
	for old in list(build.glob("**/*.pgc")) + list(build.glob("**/*.gcda")) + list(work.glob("*.profraw")):
		old.unlink()
	hashes = []
	for i, disc in enumerate(discs, 1):
		print(f"training {i} of {len(discs)}: {disc.name}, {frames} frames", flush=True)
		run_env = dict(env)
		if clang:
			run_env["LLVM_PROFILE_FILE"] = str(work / f"train-{i}-%p.profraw")
		hashes.append(play(build / EXE, bios, disc, frames, work / f"train-{i}.txt", run_env))
		if msvc and len(list(build.glob("chevoz!*.pgc"))) != i:
			raise PackageError(f"run {i} left no profile of its own beside {build / EXE}")
	if clang:
		merge = ["xcrun", "llvm-profdata"] if sys.platform == "darwin" else [shutil.which("llvm-profdata") or "llvm-profdata"]
		run(merge + ["merge", "-o", build / "default.profdata"] + sorted(work.glob("*.profraw")), env)
	return hashes


def commit():
	r = subprocess.run(["git", "-C", str(ROOT), "describe", "--always", "--dirty", "--abbrev=10"], capture_output=True, text=True)
	return r.stdout.strip() if r.returncode == 0 else "unknown"


def sha256(path):
	return hashlib.sha256(path.read_bytes()).hexdigest()


def needs(exe, tools):
	"""The libraries the program loads, as the system's own tool lists them."""
	env = tools[0]
	if os.name == "nt":
		# dumpbin is found on the compiler's PATH, not this process's.
		dumpbin = shutil.which("dumpbin", path=env.get("PATH"))
		said = run([dumpbin, "/nologo", "/dependents", exe], env)
		names = [line.strip() for line in said.splitlines() if line.strip().lower().endswith(".dll")]
		# The Visual C++ runtime isn't on a clean Windows, and the profile's library is the compiler's.
		missing = [n for n in names if n.lower().startswith(("vcruntime", "msvcp", "pgort", "concrt", "api-ms-win-crt"))]
		if missing:
			raise PackageError("the program needs libraries that aren't Windows': " + ", ".join(missing))
		return names
	said = run(["otool", "-L", exe] if sys.platform == "darwin" else ["ldd", exe], env)
	return [line.split()[0] for line in said.splitlines() if line.startswith(("\t", " "))]


def package(build, out, tools):
	name = f"chevoz-{platform.system().lower()}-{platform.machine().lower()}"
	folder = out / name
	shutil.rmtree(folder, ignore_errors=True)
	(folder / "licenses").mkdir(parents=True)
	shutil.copy2(build / EXE, folder / EXE)
	for source, target in LICENCES:
		shutil.copyfile(ROOT / source, folder / target)
	(folder / "README.txt").write_text(
		f"chevoz, a Sega Saturn emulator. GPL v2 or later (LICENSE).\nSource: {SOURCE_URL}, commit {commit()}.\n\n"
		"Copy this whole folder to the computer and open chevoz. It asks for a Saturn BIOS and your discs.\n"
		"When it doesn't start it says why in a message; the log is logs/chevoz.log in its data folder\n"
		"(Windows: %APPDATA%\\saturn-fullset\\chevoz).\n", encoding="utf-8", newline="\n")
	files = sorted(p for p in folder.rglob("*") if p.is_file())
	listing = "".join(f"{sha256(p)}  {p.stat().st_size:>10}  {p.relative_to(folder).as_posix()}\n" for p in files)
	(folder / "FILES.txt").write_text(listing, encoding="utf-8", newline="\n")
	archive = out / f"{name}.zip"
	with zipfile.ZipFile(archive, "w", zipfile.ZIP_DEFLATED) as z:
		for p in sorted(p for p in folder.rglob("*") if p.is_file()):
			z.write(p, f"{name}/{p.relative_to(folder).as_posix()}")
	print(listing, end="")
	print("loads: " + ", ".join(needs(folder / EXE, tools)))
	return name, archive


def check(name, archive, bios, disc, window):
	"""The zip unpacked somewhere else: each file as listed, and the program starts and plays there."""
	with tempfile.TemporaryDirectory() as tmp:
		tmp = Path(tmp)
		with zipfile.ZipFile(archive) as z:
			z.extractall(tmp)
		folder = tmp / name
		for line in (folder / "FILES.txt").read_text(encoding="utf-8").splitlines():
			digest, size, path = line.split(None, 2)
			if (folder / path).stat().st_size != int(size) or sha256(folder / path) != digest:
				raise PackageError(f"{path} unpacked isn't the file listed")
		exe = folder / EXE
		exe.chmod(0o755)
		env = dict(os.environ, CHEVOZ_NO_MESSAGE_BOX="1", SDL_AUDIO_DRIVER="dummy")   # a check makes no noise
		if os.name == "nt":
			# Windows alone: no compiler's libraries to hide one the package lacks.
			root = os.environ.get("SystemRoot", r"C:\Windows")
			env["PATH"] = f"{root}\\System32;{root}"
		if not window:
			play(exe, bios, disc, CHECK_FRAMES, tmp / "check.txt", env, cwd=folder)
			print("the unpacked copy ran without a window")
			return
		script = tmp / "check.pad"
		script.write_text(f"wait-game {CHECK_FRAMES}\nexpect running 1\nquit\n", encoding="utf-8")
		data = tmp / "data"
		try:
			run([exe, "--data", data, "--bios", bios, "--disc", disc, "--pad-script", script], env,
				timeout=CHECK_TIMEOUT_S, cwd=folder)
		except (PackageError, subprocess.TimeoutExpired) as e:
			log = data / "logs" / "chevoz.log"
			said = log.read_text(encoding="utf-8", errors="replace")[-3000:] if log.is_file() else "no log"
			raise PackageError(f"the unpacked copy didn't start: {e}\n{said}")
		for line in (data / "logs" / "chevoz.log").read_text(encoding="utf-8", errors="replace").splitlines():
			if "chevoz: GPU " in line or "logical processors" in line:
				print("  " + line)
		print("the unpacked copy opened its window and played")


def main(argv):
	ap = argparse.ArgumentParser(description="chevoz's window as given to people, with PGO (#374).")
	ap.add_argument("--bios", type=Path, required=True, help="a Saturn BIOS, for the training runs; never packaged")
	ap.add_argument("--train", type=Path, required=True, action="append", metavar="DISC", help="a disc to train with; repeat it")
	ap.add_argument("--frames", type=int, default=TRAIN_FRAMES, help="frames a training run takes (default: %(default)s)")
	ap.add_argument("--build", type=Path, default=ROOT / "build-package", help="the build folder (default: %(default)s)")
	ap.add_argument("--out", type=Path, help="where the folder and the zip go (default: <build>/package)")
	ap.add_argument("--jobs", type=int, default=os.cpu_count() or 4, help="compile jobs (default: %(default)s)")
	ap.add_argument("--no-window-check", action="store_true", help="check the unpacked copy without a window (no display)")
	args = ap.parse_args(argv)
	bios = args.bios.resolve()
	discs = [d.resolve() for d in args.train]
	for path in [bios] + discs:
		if not path.exists():
			ap.error(f"no such file: {path}")
	if args.frames <= 0:
		ap.error("--frames is a number of frames")
	build = args.build.resolve()
	out = (args.out or build / "package").resolve()
	work = build / "training"
	work.mkdir(parents=True, exist_ok=True)
	try:
		tools = toolchain()
		build_step("GENERATE", build, tools, args.jobs)
		hashes = train(build, work, tools, bios, discs, args.frames)
		build_step("USE", build, tools, args.jobs)
		# The profile must not change what the machine does (docs/decisions.md): each training run's frames again.
		for i, disc in enumerate(discs, 1):
			print(f"checking {i} of {len(discs)}: {disc.name}", flush=True)
			if play(build / EXE, bios, disc, args.frames, work / f"use-{i}.txt", tools[0]) != hashes[i - 1]:
				raise PackageError(f"{disc}: the build with the profile draws other frames ({work / f'use-{i}.txt'})")
		name, archive = package(build, out, tools)
		check(name, archive, bios, discs[0], not args.no_window_check)
	except PackageError as e:
		print(f"window_package: {e}", file=sys.stderr)
		return 1
	print(f"window_package: {archive} ({archive.stat().st_size} bytes, SHA-256 {sha256(archive)})")
	return 0


if __name__ == "__main__":
	sys.exit(main(sys.argv[1:]))
