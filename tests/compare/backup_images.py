#!/usr/bin/env python3
# Name:         backup_images.py
# Description:  (#150) Checks that chevoz_headless keeps both backup memories between runs: run 1 of a disc that
#               saves by itself writes the image, run 2 loads it and sees the same bytes, and the controls (no
#               image, --unformatted, the four cartridge sizes, the usage errors) give what is computed here.
#               The expected images are computed, never read from a run: the formats are the ones the US BIOS
#               1.01a's own format leaves in each memory, which sdk/tests/save.py compares with the emulator's byte
#               for byte (#340). //? Not compared with what a console leaves.
#               Prints "ok <name>" or "FAIL <name>: <detail>" per check.
# Version:      0.1.1
# Created:      22-11-2026
# Modified:     29-11-2026
# Author:       Sebastian Toyos
#
#     py emu/tests/compare/backup_images.py <chevoz_headless> <bios file> <roms dir> <work dir> [--frames N]
#
# Exit: 0 all checks passed, 1 one failed, 2 usage error.

import os
import shutil
import subprocess
import sys

# Disc paths relative to the roms dir. Measured with BIOS 1.00a (U), 3000 frames: Daytona USA saves DAYTONA__00 to the
# internal memory and Daytona USA C.C.E. saves DAYTONA97_0 to a 4 Mbit cartridge, both by themselves.
DISC_INTERNAL = "Daytona USA (USA)/Daytona USA (USA).cue"
DISC_CART = "Daytona USA C.C.E. Net Link Edition (USA)/Daytona USA C.C.E. Net Link Edition (USA).cue"
DISC_NO_CART = "Sonic 3D Blast (USA)/Sonic 3D Blast (USA).cue"

# Cart image sizes in bytes: emu/src/cart/cart.cpp's CART_SPECS, the whole buffer (odd and even bytes).
#? Not in the manuals Sebas allows: Yabause's and Mednafen's sizes (docs/decisions.md, #150).
CART_SIZES = {
	"backup-4m": 0x100000,
	"backup-8m": 0x200000,
	"backup-16m": 0x400000,
	"backup-32m": 0x800000,
}

# Internal backup image size: the 64 Kbyte region at 0x00180000 (SCU User's Manual, third version, Figure 1.3, p. 4).
INTERNAL_SIZE = 0x10000

# The format signature, repeated over a memory's first block.
SIGNATURE = b"BackUpRam Format"

# That block's bytes of memory in each cartridge, as the BIOS's format fills it (measured 29-11-2026, #340); the
# internal memory's is 64.
CART_SIGNATURE_BYTES = {0x100000: 512, 0x200000: 512, 0x400000: 512, 0x800000: 1024}

# Default frames if --frames is not given
DEFAULT_FRAMES = 3000


def formatted_internal():
	"""The internal memory as the emulator formats it at power-on (bus.js formatBackup): the signature four times in
	the odd bytes of the first 128, zeros elsewhere."""
	buf = bytearray(INTERNAL_SIZE)
	for i in range(64):
		buf[2 * i + 1] = SIGNATURE[i % 16]
	return bytes(buf)


def blank_internal():
	"""The internal memory with --unformatted (SystemBus::blankBackup): zeros. //? not what a console leaves."""
	return bytes(INTERNAL_SIZE)


def formatted_cart(size):
	"""The cartridge as the BIOS formats it and the emulator gives it: even bytes 0xFF, the signature over the first
	block in the odd bytes, odd bytes 0x00 elsewhere."""
	buf = bytearray(size)
	for i in range(0, size, 2):
		buf[i] = 0xFF
		buf[i + 1] = 0x00
	for i in range(CART_SIGNATURE_BYTES[size]):
		buf[2 * i + 1] = SIGNATURE[i % 16]
	return bytes(buf)


def blank_cart(size):
	"""The cartridge with --unformatted (Cartridge::blankBackup): even 0xFF, odd 0x00. //? not what a console leaves."""
	buf = bytearray(size)
	for i in range(0, size, 2):
		buf[i] = 0xFF
		buf[i + 1] = 0x00
	return bytes(buf)


def read_bytes(path):
	"""A file's bytes, or b"" when a run did not write it (its own check says so)."""
	if not os.path.isfile(path):
		return b""
	with open(path, "rb") as f:
		return f.read()


def copy_image(src, dst):
	"""Copies run 1's image for run 2; with no image, run 2 starts with none and its check fails on the bytes."""
	if os.path.isfile(src):
		shutil.copy2(src, dst)


def diff_detail(a, b):
	"""Return '' if equal, else a human-readable difference string."""
	if len(a) != len(b):
		return "sizes %d and %d" % (len(a), len(b))
	for i in range(len(a)):
		if a[i] != b[i]:
			diffs = sum(1 for x, y in zip(a, b) if x != y)
			return "%d bytes differ, first at 0x%x" % (diffs, i)
	return ""


def run_emulator(headless, cue, frames, bios, options, work_dir):
	"""Run the emulator, return (exit_code, stderr_lines)."""
	cmd = [headless, cue, str(frames), bios] + options
	result = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, cwd=work_dir)
	return result.returncode, result.stderr.decode(errors="replace").splitlines()


def check_run(name, headless, roms_dir, cue, frames, bios, options, work_dir):
	"""Run the emulator and check exit 0. Returns (ok, detail)."""
	cue_path = os.path.join(roms_dir, cue)
	code, err_lines = run_emulator(headless, cue_path, frames, bios, options, work_dir)
	if code != 0:
		last3 = "\n".join(err_lines[-3:]) if err_lines else "(no stderr)"
		return False, "exit %d: %s" % (code, last3)
	return True, ""


def main(argv):
	if len(argv) < 5:
		sys.stderr.write("usage: py backup_images.py <chevoz_headless> <bios file> <roms dir> <work dir> [--frames N]\n")
		return 2

	# Absolute: every run's working folder is the work dir, so a relative path would not reach the files.
	headless = os.path.abspath(argv[1])
	bios = os.path.abspath(argv[2])
	roms_dir = os.path.abspath(argv[3])
	work_dir = os.path.abspath(argv[4])

	frames = DEFAULT_FRAMES
	if len(argv) >= 7 and argv[5] == "--frames":
		try:
			frames = int(argv[6])
		except ValueError:
			sys.stderr.write("backup_images: invalid --frames value\n")
			return 2

	if not os.path.isfile(headless):
		sys.stderr.write("backup_images: emulator not found: %s\n" % headless)
		return 2
	if not os.path.isfile(bios):
		sys.stderr.write("backup_images: BIOS not found: %s\n" % bios)
		return 2
	if not os.path.isdir(roms_dir):
		sys.stderr.write("backup_images: roms dir not found: %s\n" % roms_dir)
		return 2
	for cue in (DISC_INTERNAL, DISC_CART, DISC_NO_CART):
		if not os.path.isfile(os.path.join(roms_dir, cue)):
			sys.stderr.write("backup_images: disc not found: %s\n" % cue)
			return 2

	os.makedirs(work_dir, exist_ok=True)

	# Pre-compute expected images
	exp_fmt_int = formatted_internal()
	exp_blank_int = blank_internal()
	exp_fmt_cart4 = formatted_cart(CART_SIZES["backup-4m"])
	exp_blank_cart4 = blank_cart(CART_SIZES["backup-4m"])

	checks = []

	# 1. internal run 1 writes
	w1 = os.path.join(work_dir, "int")
	os.makedirs(w1, exist_ok=True)
	run1_path = os.path.join(w1, "run1.bin")
	if os.path.exists(run1_path):
		os.remove(run1_path)
	ok, detail = check_run("internal run 1 writes", headless, roms_dir, DISC_INTERNAL, frames, bios,
		["--backup", run1_path], work_dir)
	if ok:
		if not os.path.isfile(run1_path):
			ok, detail = False, "run1.bin does not exist"
		elif os.path.getsize(run1_path) != INTERNAL_SIZE:
			ok, detail = False, "run1.bin is %d bytes, expected %d" % (os.path.getsize(run1_path), INTERNAL_SIZE)
		else:
			with open(run1_path, "rb") as f:
				data = f.read()
			if data == exp_fmt_int:
				ok, detail = False, "run1.bin equals formatted_internal() (no save happened)"
	checks.append(("internal run 1 writes", ok, detail))

	# 2. internal run 2 loads
	run2_path = os.path.join(w1, "run2.bin")
	dump2 = os.path.join(w1, "run2_dump")
	if os.path.exists(run2_path):
		os.remove(run2_path)
	copy_image(run1_path, run2_path)
	ok, detail = check_run("internal run 2 loads", headless, roms_dir, DISC_INTERNAL, 1, bios,
		["--backup", run2_path, "--dump", dump2], work_dir)
	if ok:
		dumped = os.path.join(dump2, "backup.bin")
		r1 = read_bytes(run1_path)
		r2 = read_bytes(run2_path)
		if not os.path.isfile(dumped):
			ok, detail = False, "run2_dump/backup.bin does not exist"
		else:
			with open(dumped, "rb") as f:
				d = f.read()
			d1 = diff_detail(d, r1)
			d2 = diff_detail(r2, r1)
			if d1:
				ok, detail = False, "dumped: " + d1
			elif d2:
				ok, detail = False, "run2.bin: " + d2
	checks.append(("internal run 2 loads", ok, detail))

	# 3. internal control without --backup
	ctl = os.path.join(w1, "ctl_dump")
	ok, detail = check_run("internal control without --backup", headless, roms_dir, DISC_INTERNAL, 1, bios,
		["--dump", ctl], work_dir)
	if ok:
		dumped = os.path.join(ctl, "backup.bin")
		r1 = read_bytes(run1_path)
		if not os.path.isfile(dumped):
			ok, detail = False, "ctl_dump/backup.bin does not exist"
		else:
			with open(dumped, "rb") as f:
				d = f.read()
			if d != exp_fmt_int:
				ok, detail = False, "backup.bin != formatted_internal(): " + diff_detail(d, exp_fmt_int)
			elif d == r1:
				ok, detail = False, "backup.bin equals run1.bin (should differ)"
	checks.append(("internal control without --backup", ok, detail))

	# 4. internal control --unformatted
	unf = os.path.join(w1, "unf_dump")
	ok, detail = check_run("internal control --unformatted", headless, roms_dir, DISC_INTERNAL, 1, bios,
		["--unformatted", "--dump", unf], work_dir)
	if ok:
		dumped = os.path.join(unf, "backup.bin")
		if not os.path.isfile(dumped):
			ok, detail = False, "unf_dump/backup.bin does not exist"
		else:
			with open(dumped, "rb") as f:
				d = f.read()
			if d != exp_blank_int:
				ok, detail = False, "backup.bin != blank_internal(): " + diff_detail(d, exp_blank_int)
	checks.append(("internal control --unformatted", ok, detail))

	# 5. cart run 1 writes
	wc = os.path.join(work_dir, "cart")
	os.makedirs(wc, exist_ok=True)
	crun1 = os.path.join(wc, "run1.bin")
	if os.path.exists(crun1):
		os.remove(crun1)
	ok, detail = check_run("cart run 1 writes", headless, roms_dir, DISC_CART, frames, bios,
		["--cart", "backup-4m", "--cart-backup", crun1], work_dir)
	if ok:
		if not os.path.isfile(crun1):
			ok, detail = False, "run1.bin does not exist"
		elif os.path.getsize(crun1) != CART_SIZES["backup-4m"]:
			ok, detail = False, "run1.bin is %d bytes, expected %d" % (os.path.getsize(crun1), CART_SIZES["backup-4m"])
		else:
			with open(crun1, "rb") as f:
				data = f.read()
			if data == exp_fmt_cart4:
				ok, detail = False, "run1.bin equals formatted_cart() (no save happened)"
	checks.append(("cart run 1 writes", ok, detail))

	# 6. cart run 2 loads
	crun2 = os.path.join(wc, "run2.bin")
	cd2 = os.path.join(wc, "run2_dump")
	if os.path.exists(crun2):
		os.remove(crun2)
	copy_image(crun1, crun2)
	ok, detail = check_run("cart run 2 loads", headless, roms_dir, DISC_CART, 1, bios,
		["--cart", "backup-4m", "--cart-backup", crun2, "--dump", cd2], work_dir)
	if ok:
		dumped = os.path.join(cd2, "cart-backup.bin")
		r1 = read_bytes(crun1)
		r2 = read_bytes(crun2)
		if not os.path.isfile(dumped):
			ok, detail = False, "run2_dump/cart-backup.bin does not exist"
		else:
			with open(dumped, "rb") as f:
				d = f.read()
			d1 = diff_detail(d, r1)
			d2 = diff_detail(r2, r1)
			if d1:
				ok, detail = False, "dumped: " + d1
			elif d2:
				ok, detail = False, "run2.bin: " + d2
	checks.append(("cart run 2 loads", ok, detail))

	# 7. cart control without --cart-backup
	ctlc = os.path.join(wc, "ctl_dump")
	ok, detail = check_run("cart control without --cart-backup", headless, roms_dir, DISC_CART, 1, bios,
		["--cart", "backup-4m", "--dump", ctlc], work_dir)
	if ok:
		dumped = os.path.join(ctlc, "cart-backup.bin")
		r1 = read_bytes(crun1)
		if not os.path.isfile(dumped):
			ok, detail = False, "ctl_dump/cart-backup.bin does not exist"
		else:
			with open(dumped, "rb") as f:
				d = f.read()
			if d != exp_fmt_cart4:
				ok, detail = False, "cart-backup.bin != formatted_cart(): " + diff_detail(d, exp_fmt_cart4)
			elif d == r1:
				ok, detail = False, "cart-backup.bin equals run1.bin (should differ)"
	checks.append(("cart control without --cart-backup", ok, detail))

	# 8. cart control --unformatted
	unfc = os.path.join(wc, "unf_dump")
	ok, detail = check_run("cart control --unformatted", headless, roms_dir, DISC_CART, 1, bios,
		["--cart", "backup-4m", "--unformatted", "--dump", unfc], work_dir)
	if ok:
		dumped = os.path.join(unfc, "cart-backup.bin")
		if not os.path.isfile(dumped):
			ok, detail = False, "unf_dump/cart-backup.bin does not exist"
		else:
			with open(dumped, "rb") as f:
				d = f.read()
			if d != exp_blank_cart4:
				ok, detail = False, "cart-backup.bin != blank_cart(): " + diff_detail(d, exp_blank_cart4)
	checks.append(("cart control --unformatted", ok, detail))

	# 9. cart sizes
	for name, size in CART_SIZES.items():
		ws = os.path.join(work_dir, "sizes", name)
		os.makedirs(ws, exist_ok=True)
		ok, detail = check_run("cart %s size" % name, headless, roms_dir, DISC_NO_CART, 1, bios,
			["--cart", name, "--dump", ws], work_dir)
		if ok:
			dumped = os.path.join(ws, "cart-backup.bin")
			if not os.path.isfile(dumped):
				ok, detail = False, "cart-backup.bin does not exist"
			else:
				with open(dumped, "rb") as f:
					d = f.read()
				exp = formatted_cart(size)
				if len(d) != size:
					ok, detail = False, "size %d, expected %d" % (len(d), size)
				elif d != exp:
					ok, detail = False, "cart-backup.bin != formatted_cart(%d): %s" % (size, diff_detail(d, exp))
		checks.append(("cart %s size" % name, ok, detail))

	# 10. no cart, no cart-backup.bin
	wn = os.path.join(work_dir, "nocart")
	os.makedirs(wn, exist_ok=True)
	ok, detail = check_run("no cart, no cart-backup.bin", headless, roms_dir, DISC_NO_CART, 1, bios,
		["--dump", wn], work_dir)
	if ok:
		if not os.path.isfile(os.path.join(wn, "backup.bin")):
			ok, detail = False, "backup.bin does not exist"
		elif os.path.isfile(os.path.join(wn, "cart-backup.bin")):
			ok, detail = False, "cart-backup.bin exists (should not)"
	checks.append(("no cart, no cart-backup.bin", ok, detail))

	# 11. usage errors
	we = os.path.join(work_dir, "err")
	os.makedirs(we, exist_ok=True)

	# 11a: unknown cart refused
	code, _ = run_emulator(headless, os.path.join(roms_dir, DISC_NO_CART), 1, bios,
		["--cart", "backup-64m", "--dump", we], work_dir)
	ok = code == 2
	detail = "" if ok else "exit %d, expected 2" % code
	checks.append(("unknown cart refused", ok, detail))

	# 11b: cart-backup without a cart refused
	cpath = os.path.join(we, "c.bin")
	if os.path.exists(cpath):
		os.remove(cpath)
	code, _ = run_emulator(headless, os.path.join(roms_dir, DISC_NO_CART), 1, bios,
		["--cart-backup", cpath, "--dump", we], work_dir)
	ok = code == 2 and not os.path.isfile(cpath)
	detail = "" if ok else ("exit %d" % code) if code != 2 else "c.bin was created"
	checks.append(("cart-backup without a cart refused", ok, detail))

	# 11c: short image refused
	short_path = os.path.join(we, "short.bin")
	with open(short_path, "wb") as f:
		f.write(bytes(INTERNAL_SIZE - 1))
	code, _ = run_emulator(headless, os.path.join(roms_dir, DISC_INTERNAL), 1, bios,
		["--backup", short_path, "--dump", we], work_dir)
	ok = code == 2 and os.path.getsize(short_path) == INTERNAL_SIZE - 1
	if not ok:
		if code != 2:
			detail = "exit %d, expected 2" % code
		else:
			detail = "short.bin is %d bytes, expected %d" % (os.path.getsize(short_path), INTERNAL_SIZE - 1)
	else:
		detail = ""
	checks.append(("short image refused", ok, detail))

	# Print results
	passed = 0
	for name, ok, detail in checks:
		if ok:
			print("ok %s" % name)
			passed += 1
		else:
			print("FAIL %s: %s" % (name, detail))

	print("%d of %d checks passed" % (passed, len(checks)))
	return 0 if passed == len(checks) else 1


if __name__ == "__main__":
	sys.exit(main(sys.argv))
