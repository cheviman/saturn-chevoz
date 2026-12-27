#!/usr/bin/env python3
"""
Name:         mcp_files.py
Description:  The files an MCP client names (#357): only the project's, or --files', through chevoz_headless --mcp, on a
              boot ROM of mcp.py's. What is refused is neither read nor written. The cases are saturn-fullset's
              tools/tests/console_files_test.py's (cheviman/saturn-fullset#900), on each path the server takes
Version:      0.1.1
Created:      27-12-2026
Modified:     27-12-2026 (0.1.1: a link to a file is removed as one on Windows)
Author:       Sebastian Toyos

    python3 tests/debug/mcp_files.py <chevoz_headless> <work folder>

Its control is the good case: the same calls with a path inside the folder read and write. A link to a file is only tried
where the system lets this user make one; on Windows a junction, which any user can make, stands for a linked folder.
"""

import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

import mcp

SECRET = b"not the project's"
failures = []


def check(ok, what):
	if not ok:
		failures.append(what)
		print("FAIL", what, flush=True)


class Agent:
	def __init__(self, headless, log, folder, *options):
		self.client = mcp.Client(headless, str(log), list(options), str(folder))

	def call(self, name, arguments):
		"""Whether it was an error, and what it said."""
		result = self.client.request("tools/call", {"name": name, "arguments": arguments})["result"]
		text = [c["text"] for c in result["content"] if c["type"] == "text"]
		return bool(result.get("isError")), text[0] if text else ""

	def close(self):
		self.client.close()


def tree(folder):
	return {str(p.relative_to(folder)): p.read_bytes() for p in folder.rglob("*") if p.is_file() and not p.is_symlink()}


def remove_link(path):
	"""The link alone. Windows removes one to a folder, and a junction, as a folder, and one to a file as a file."""
	if os.path.lexists(path):
		folder = os.name == "nt" and os.lstat(path).st_file_attributes & 0x10   # FILE_ATTRIBUTE_DIRECTORY, the link's own
		os.rmdir(path) if folder else os.unlink(path)


def joined(at, target, link):
	"""`target` seen at `at`: through a link, or, the control, copied there. False when this user can't make the link."""
	if not link:
		(shutil.copytree if target.is_dir() else shutil.copyfile)(target, at)
		return True
	try:
		at.symlink_to(target, target_is_directory=target.is_dir())
	except OSError:
		if os.name != "nt":
			raise
		if not target.is_dir():
			return False
		subprocess.run(["cmd", "/c", "mklink", "/J", str(at), str(target)], check=True, capture_output=True)
	return True


def check_opened(headless, logs, top):
	"""What a load opens because of the path named: a cue's FILE, a folder's image, what is beside a program. The same
	layout with copies loads (the control); through a link out of the folder it is refused, the file named. Returns how
	many cases needed a link to a file and this user couldn't make one."""
	project, outside = top / "opened" / "project", top / "opened" / "outside"
	project.mkdir(parents=True)
	outside.mkdir()
	image = (b"SEGA SEGASATURN " + bytes(2032)) * 24
	cue = 'FILE "%s" BINARY\n  TRACK 01 MODE1/2048\n    INDEX 01 00:00:00\n'
	(outside / "bios.bin").write_bytes(mcp.boot_rom())
	shutil.copyfile(outside / "bios.bin", project / "bios.bin")
	(outside / "sub").mkdir()
	(outside / "sub" / "track.iso").write_bytes(image)
	mcp.disc_folder(str(outside / "disc"))
	(outside / "ip").mkdir()
	shutil.copyfile(outside / "disc" / "IP.BIN", outside / "ip" / "IP.BIN")
	(outside / "image.iso").write_bytes(image)
	(outside / "track.iso").write_bytes(image)
	(outside / "play.cue").write_text(cue % "own.iso")
	shutil.copyfile(Path(__file__).resolve().parent.parent / "cd" / "chd_fixture.chd", outside / "disc.chd")

	def program(folder):
		(folder / "game.bin").write_bytes(b"\x00\x09\x00\x09")
		return "game.bin"

	def cue_folder(folder, at, link):
		(folder / "play.cue").write_text(cue % "sub/track.iso")
		return joined(folder / "sub", outside / "sub", link), "play.cue"

	def disc_tree(folder, at, link):
		mcp.disc_folder(str(folder / "disc"))
		return joined(folder / "disc" / "extra", outside / "sub", link), "disc"

	def disc_tree_file(folder, at, link):
		mcp.disc_folder(str(folder / "disc"))
		return joined(folder / "disc" / "Z.BIN", outside / "image.iso", link), "disc"

	def program_cd(folder, at, link):
		name = program(folder)
		return joined(folder / "game.cd", outside / "disc", link), name

	def program_ip_folder(folder, at, link):
		name = program(folder)
		return joined(folder / "game.ip", outside / "ip", link), name

	def program_ip_file(folder, at, link):
		name = program(folder)
		return joined(folder / "IP.BIN", outside / "ip" / "IP.BIN", link), name

	def folder_cue(folder, at, link):
		(folder / "own.iso").write_bytes(image)
		return joined(folder / "play.cue", outside / "play.cue", link), "."

	def folder_image(folder, at, link):
		return joined(folder / "disc.iso", outside / "image.iso", link), "."

	def folder_chd(folder, at, link):
		return joined(folder / "disc.chd", outside / "disc.chd", link), "."

	def loose_beside_cue(folder, at, link):
		(folder / "own.iso").write_bytes(image)
		return joined(folder / "play.cue", outside / "play.cue", link), "own.iso"

	def cue_file(folder, at, link):
		(folder / "play.cue").write_text(cue % "track.iso")
		return joined(folder / "track.iso", outside / "track.iso", link), "play.cue"

	agent = Agent(headless, logs / "opened.log", project, "--files", str(project))
	skipped = 0
	for make in (cue_folder, disc_tree, disc_tree_file, program_cd, program_ip_folder, program_ip_file, folder_cue,
			folder_image, folder_chd, loose_beside_cue, cue_file):
		for link in (False, True):
			at = f"{make.__name__}-{'link' if link else 'copy'}"
			folder = project / at
			folder.mkdir()
			made, name = make(folder, at, link)
			if not made:
				skipped += 1
				continue
			arguments = {"bios": "bios.bin", "disc": at if name == "." else f"{at}/{name}"}
			if name == "game.bin":
				arguments["address"] = "06004000"
			error, text = agent.call("load", arguments)
			if link:
				check(error and "a link is on the way" in text and at in text, f"{make.__name__}: opened through a link: {text[:400]}")
			else:
				check(not error, f"{make.__name__}: the control, with copies: {text[:400]}")
	agent.close()
	for path in list((top / "opened" / "project").rglob("*")):
		if path.is_symlink() or (os.name == "nt" and path.is_dir() and os.lstat(path).st_file_attributes & 0x400):
			remove_link(path)
	return skipped


def main():
	headless = os.path.abspath(sys.argv[1])
	work = Path(sys.argv[2]).resolve()
	logs, top = work / "logs", work / "top"
	remove_link(top / "a project \u00f1" / "build" / "out")   # a run cut short: never removed through
	shutil.rmtree(work, ignore_errors=True)
	logs.mkdir(parents=True)
	project, outside = top / "a project \u00f1", top / "a project \u00f12"
	build = project / "build"
	build.mkdir(parents=True)
	outside.mkdir()
	(project / "CMakeLists.txt").write_text("")
	for folder in (build, outside):
		(folder / "bios.bin").write_bytes(mcp.boot_rom())
		mcp.disc_folder(str(folder / "disc"))
		(folder / "game.bin").write_bytes((b"SEGA SEGASATURN " + bytes(2032)) * 24)
		(folder / "firmware.bin").write_bytes(bytes(0x10000))
		(folder / "game.elf").write_bytes(SECRET)
		(folder / "kept.state").write_bytes(SECRET)
	(build / "kept.png").write_bytes(SECRET)
	(build / "kept.json").write_bytes(SECRET)
	linked = []
	try:
		(build / "out").symlink_to(outside, target_is_directory=True)
		for name in ("link.bin", "link.elf", "link.state"):
			(build / name).symlink_to(outside / {"link.bin": "game.bin", "link.elf": "game.elf", "link.state": "kept.state"}[name])
		(build / "nowhere.png").symlink_to(outside / "made.png")
		linked = ["link.bin", "link.elf", "link.state", "nowhere.png"]
	except OSError:
		# Windows lets any user make a junction.
		if os.name == "nt":
			subprocess.run(["cmd", "/c", "mklink", "/J", str(build / "out"), str(outside)], check=True, capture_output=True)
		else:
			raise

	def leaving(name):
		"""Every way out of the project to a file of that name."""
		suffix = Path(name).suffix
		return [str(outside / name), str(outside / name).replace("\\", "/"), f"../a project \u00f12/{name}",
			f"build/../../a project \u00f12/{name}", f"{project}/../a project \u00f12/{name}", f"build/../build/{name}",
			f"build/out/{name}", f"//localhost/c$/{name}", f"\\\\localhost\\c$\\{name}", f"\\\\?\\{build}\\{name}", f"//./{name}",
			f"C:{name}", f"/{name}", f"build/{name}:s{suffix}", f"build/{name}.", f"build/nul{suffix}", f"build/COM1{suffix}",
			f"build/no folder/{name}", "build/..", "."]

	wrong = {}
	good_bios, good_disc = "build/bios.bin", "build/disc"
	agent = Agent(headless, logs / "project.log", project)

	def refused(name, arguments):
		error, text = agent.call(name, arguments)
		if not error or "isn't taken" not in text:
			wrong[f"{name} {arguments}"] = text[:200]

	# Reading: load's four paths, a state, the ELF of every tool that takes one.
	for path in leaving("bios.bin"):
		refused("load", {"bios": path, "disc": good_disc})
	for path in leaving("game.bin"):
		refused("load", {"bios": good_bios, "disc": path})
	for path in leaving("firmware.bin"):
		refused("load", {"bios": good_bios, "disc": good_disc, "cdblock_firmware": path})
	for path in leaving("game.bin"):
		refused("load", {"bios": good_bios, "disc": "build/game.bin", "ip": path})
	for path in [f"build/{x}" for x in linked if x.startswith("link")]:
		refused("load", {"bios": good_bios, "disc": path})
	check(not wrong, f"read from where it mustn't: {wrong}")

	# The good cases, by each way to say a path.
	for bios, disc in ((good_bios, good_disc), (str(build / "bios.bin"), str(build / "game.bin")), ("build/./bios.bin", "build//game.bin")):
		error, text = agent.call("load", {"bios": bios, "disc": disc})
		check(not error, f"load {bios} {disc}: {text}")

	wrong.clear()
	for path in leaving("game.elf"):
		for name, more in (("read_memory", {"symbol": "main"}), ("disassemble", {}), ("trace", {}),
				("add_breakpoint", {"cpu": "master", "symbol": "main"}), ("vram_map", {"memory": "vdp1"}), ("heaps", {})):
			refused(name, {**more, "elf": path})
	for path in leaving("kept.state") + ([f"build/{x}" for x in linked if x == "link.state"]):
		refused("load_state", {"file": path})
	check(not wrong, f"read from where it mustn't: {wrong}")

	before = tree(top)
	wrong.clear()
	for tool, name in (("screenshot", "made.png"), ("save_state", "made.state"), ("heaps", "made.json")):
		for path in leaving(name):
			refused(tool, {"file": path})
	for path in [f"build/{x}" for x in linked if x == "nowhere.png"]:
		refused("screenshot", {"file": path})
	check(not wrong, f"written where it mustn't: {wrong}")
	# A file that is there stays as it was.
	for tool, path in (("screenshot", "build/kept.png"), ("save_state", "build/kept.state")):
		error, text = agent.call(tool, {"file": path})
		check(error and "already exists" in text, f"{tool} over a file there: {text}")
	for tool, path in (("screenshot", "build/made.txt"), ("screenshot", "build/made.png.cmd"), ("save_state", "build/made.png")):
		error, text = agent.call(tool, {"file": path})
		check(error, f"{tool} {path}: {text}")
	now = tree(top)
	check(now == before, f"files changed: {sorted(set(now) ^ set(before))}")

	made = []
	for tool, path in (("screenshot", "build/new.png"), ("screenshot", str(build / "whole.png")), ("screenshot", "build/./UPPER.PNG"),
			("save_state", "build/new.state")):
		error, text = agent.call(tool, {"file": path})
		at = project / path
		check(not error and at.is_file() and at.stat().st_size > 0, f"{tool} {path}: {text}")
		made.append(at)
		if tool == "save_state":
			check(not error and Path(json.loads(text)["file"]) == at.resolve(), f"the file it says: {text}")
	error, text = agent.call("save_state", {"file": "build/new.state"})
	check(error, f"twice to one file: {text}")
	error, text = agent.call("load_state", {"file": "build/new.state"})
	check(not error, f"load_state build/new.state: {text}")
	now = tree(top)
	check({k: v for k, v in now.items() if k in before} == before and len(now) == len(before) + len(made),
		f"more changed than what was written: {sorted(set(now) - set(before))}")
	agent.close()

	# A folder that is no project gives no files, but the server's own --bios is the user's.
	agent = Agent(headless, logs / "outside.log", outside, "--bios", str(build / "bios.bin"))
	error, text = agent.call("load", {"disc": "disc"})
	check(error and "--files" in text, f"outside a project: {text}")
	error, text = agent.call("load", {})
	check(not error, f"and with no file it loads the server's BIOS: {text}")
	error, text = agent.call("screenshot", {"file": "made.png"})
	check(error and "--files" in text and not (outside / "made.png").exists(), f"nor writes one: {text}")
	agent.close()
	# --files names the folder, and it is the only one.
	agent = Agent(headless, logs / "files.log", project, "--files", str(outside))
	error, text = agent.call("load", {"bios": "bios.bin", "disc": str(outside / "disc")})
	check(not error, f"--files: {text}")
	error, text = agent.call("load", {"bios": "bios.bin", "disc": str(build / "disc")})
	check(error, f"--files is the only one: {text}")
	agent.close()
	done = subprocess.run([headless, "--mcp", "--files", str(work / "no such folder")], stdin=subprocess.DEVNULL,
		capture_output=True, timeout=60)
	check(done.returncode == 2 and b"no such folder" in done.stderr, f"--files without its folder: {done.returncode} {done.stderr[-300:]}")

	skipped = check_opened(headless, logs, top)
	remove_link(build / "out")
	links = "" if linked and not skipped else f" (no links to files: this user can't make one; junctions were tried, {skipped} cases skipped)"
	print("mcp_files: " + (f"{len(failures)} failures" if failures else "all checks pass") + links)
	return 1 if failures else 0


if __name__ == "__main__":
	sys.exit(main())
