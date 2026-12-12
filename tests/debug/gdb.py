"""
 *    Name:         gdb.py
 *    Description:  chevoz_headless --gdb driven by the SDK toolchain's gdb in batch mode (#688): tests/debug/gdb/target.c
 *                  built as a boot ROM with -g; gdb attaches, stops at a breakpoint in main, steps a C line, prints a
 *                  local and a global, sets a watchpoint on the write the program makes and stops on it, stops the slave
 *                  SH-2 in its job and switches threads. The control, built with -DCONTROL, makes its write elsewhere at
 *                  the same place: the watchpoint must not fire. The machine's state at frame RUN_TO with all those
 *                  stops made and resumed must equal the state of a run with none, and a frame more must differ. A
 *                  client of its own sends the protocol's Ctrl-C during a continue, which gdb in batch mode can't.
 *    Version:      0.1.0
 *    Created:      12-12-2026
 *    Modified:     12-12-2026
 *    Author:       Sebastian Toyos
"""

import argparse
import os
import re
import socket
import subprocess
import sys
import threading
import time

# The frame both runs end at to be compared: past every stop the session makes (they are all in the first frames).
RUN_TO = 120
# The values target.c gives: `local` at its first two lines, `magic_global`'s initialiser, what the write puts.
LOCAL_FIRST, LOCAL_SECOND = 0x1234, 0x1235
MAGIC_GLOBAL = 0x5A7E2026
WRITTEN = 0x00C0FFEE
# The raw client's Ctrl-C: how long the continue runs before it, and how long the stop reply may take.
INTERRUPT_AFTER = 1.0
REPLY_SECONDS = 30
HASH_RE = re.compile(r"frame (\d+) png ([0-9a-f]{8}) state ([0-9a-f]{8})")

ROM_BYTES = 0x80000          # the BIOS ROM the emulator takes: 512 KB
LISTEN_RE = re.compile(r"GDB: listening on 127\.0\.0\.1:(\d+)")
START_SECONDS = 60           # how long the stub may take to say where it listens
RUN_SECONDS = 300            # how long one gdb session may take


def build_rom(gcc, objcopy, source_dir, out_dir, name, defines):
	elf = os.path.join(out_dir, name + ".elf")
	rom = os.path.join(out_dir, name + ".rom")
	cmd = [gcc, "-m2", "-mb", "-g", "-O0", "-ffreestanding", "-nostdlib", "-nostartfiles",
			"-Wl,--no-warn-rwx-segments", "-T", os.path.join(source_dir, "target.ld")]
	cmd += ["-D" + d for d in defines]
	cmd += ["-o", elf, os.path.join(source_dir, "target.c")]
	r = subprocess.run(cmd, capture_output=True, text=True)
	if r.returncode != 0:
		raise RuntimeError(" ".join(cmd) + "\n" + r.stdout + r.stderr)
	cmd = [objcopy, "-O", "binary", elf, rom]
	r = subprocess.run(cmd, capture_output=True, text=True)
	if r.returncode != 0:
		raise RuntimeError(" ".join(cmd) + "\n" + r.stdout + r.stderr)
	# the emulator maps the whole 512 KB, so a short ROM has to be padded with zeros
	data = open(rom, "rb").read()
	if len(data) > ROM_BYTES:
		raise RuntimeError("%s: %d bytes, more than the 512 KB ROM" % (rom, len(data)))
	if len(data) < ROM_BYTES:
		data = data + b"\0" * (ROM_BYTES - len(data))
	with open(rom, "wb") as f:
		f.write(data)
	return (elf, rom)


class Stub:
	def __init__(self, headless, rom, log_path, extra=()):
		self.proc = subprocess.Popen([headless, "--gdb", "0", "--bios", rom] + list(extra),
				stdout=subprocess.DEVNULL, stderr=subprocess.PIPE,
				text=True, encoding="utf-8", errors="replace")
		self.lines = []
		self.lock = threading.Lock()
		self.port = None
		self.ready = threading.Event()
		self.log_path = log_path
		# the stub prints the gdb port on stderr; a thread collects it so the test can wait for it
		t = threading.Thread(target=self._reader, daemon=True)
		self.thread = t
		t.start()

	def _reader(self):
		# the log file is opened once here and flushed after each line, so it can be read while the stub runs
		with open(self.log_path, "a", encoding="utf-8") as log:
			for line in self.proc.stderr:
				with self.lock:
					self.lines.append(line)
				log.write(line)
				log.flush()
				m = LISTEN_RE.search(line)
				if m:
					self.port = int(m.group(1))
					self.ready.set()

	def wait_port(self):
		# the stub has to print the port before gdb can connect
		if not self.ready.wait(START_SECONDS):
			self._kill()
			raise RuntimeError("the stub didn't say where it listens:\n" + self.text())
		if self.proc.poll() is not None:
			self._kill()
			raise RuntimeError("the stub didn't say where it listens:\n" + self.text())
		return self.port

	def _kill(self):
		if self.proc.poll() is None:
			self.proc.kill()
			self.proc.wait()

	def finish(self, seconds=30):
		try:
			return self.proc.wait(timeout=seconds)
		except subprocess.TimeoutExpired:
			self.proc.kill()
			self.proc.wait()
			return None
		finally:
			# the reader thread ends when the pipe is closed, i.e. once the process is gone
			self.thread.join(timeout=5)

	def text(self):
		with self.lock:
			return "".join(self.lines)


def run_gdb(gdb, elf, port, commands, log_path):
	cmd = [gdb, "-nx", "-batch", "-ex", "set pagination off", "-ex", "set confirm off",
			"-ex", "set width 0", "-ex", "target remote 127.0.0.1:%d" % port]
	for c in commands:
		cmd += ["-ex", c]
	cmd.append(elf)   # gdb reads the symbols from it
	try:
		r = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace",
				timeout=RUN_SECONDS)
	except subprocess.TimeoutExpired:
		return (None, "gdb timed out after %d s" % RUN_SECONDS)
	with open(log_path, "w", encoding="utf-8") as log:
		log.write(" ".join(cmd) + "\n")
		log.write(r.stdout)
		log.write(r.stderr)
	return (r.returncode, r.stdout + r.stderr)


def check(condition, what, failures):
	print(("PASS " if condition else "FAIL ") + what)
	if not condition:
		failures.append(what)
	return condition

def marker_line(source, marker):
	"""The line of target.c that carries a LINE_ marker: where gdb must say it stopped."""
	with open(source, encoding="utf-8") as f:
		for number, line in enumerate(f, 1):
			if marker in line:
				return number
	raise RuntimeError("%s: no %s" % (source, marker))


# What the session does, the same for the program and its control: break in main, a C line stepped twice with the
# local printed after each, the global, a write watchpoint and a breakpoint past the write, then the slave's job and
# back to the master; with every point deleted, the run to RUN_TO and the machine's hashes.
SESSION = [
	"show architecture",
	"break main", "continue",
	"next", "print local", "next", "print local",
	"print/x magic_global",
	"watch watched", "break reached", "continue",
	"print/x watched",
	"delete",
	"break slave_job", "continue",
	"info threads",
	"thread 1", "frame",
	"delete",
	"monitor run-to %d" % RUN_TO, "monitor hash",
	"kill",
]
# The run with nothing stopped, and a frame more, which must end in another state. Then a run-to longer than gdb's
# remotetimeout, set to its least: the stub's progress packets keep gdb waiting (without them gdb took the reply as
# lost and every later reply went to the wrong packet, measured with the BIOS's 900 frames), and the threads read after
# it are the two SH-2s.
LONG_RUN_TO = 600
PLAIN = ["monitor run-to %d" % RUN_TO, "monitor hash", "monitor run-to %d" % (RUN_TO + 1), "monitor hash",
	"set remotetimeout 1", "monitor run-to %d" % LONG_RUN_TO, "maint flush register-cache", "info threads", "kill"]


def packet(payload):
	return ("$%s#%02x" % (payload, sum(payload.encode("ascii")) & 0xFF)).encode("ascii")


def raw_interrupt(port):
	"""Continue, then the protocol's Ctrl-C (a lone 0x03): the stop reply that comes back."""
	s = socket.create_connection(("127.0.0.1", port), timeout=REPLY_SECONDS)
	got = b""

	def reply():
		nonlocal got
		deadline = time.time() + REPLY_SECONDS
		while time.time() < deadline:
			m = re.search(rb"\$([^#]*)#[0-9a-f]{2}", got)
			if m:
				got = got[m.end():]
				return m.group(1).decode("ascii")
			got += s.recv(4096)
		raise RuntimeError("no reply in %d s" % REPLY_SECONDS)

	s.sendall(packet("QStartNoAckMode"))
	if reply() != "OK":
		raise RuntimeError("QStartNoAckMode refused")
	got = got.replace(b"+", b"")
	s.sendall(packet("c"))
	time.sleep(INTERRUPT_AFTER)
	s.sendall(b"\x03")
	stop = reply()
	s.sendall(packet("k"))
	s.close()
	return stop


def main():
	parser = argparse.ArgumentParser(description=__doc__)
	parser.add_argument("headless")
	parser.add_argument("gcc")
	parser.add_argument("objcopy")
	parser.add_argument("gdb")
	parser.add_argument("work")
	options = parser.parse_args()
	# Absolute: Windows starts a program by a relative path only from the current folder, not this one.
	options.headless = os.path.abspath(options.headless)
	work = os.path.abspath(options.work)
	os.makedirs(work, exist_ok=True)
	source_dir = os.path.join(os.path.dirname(os.path.abspath(__file__)), "gdb")
	source = os.path.join(source_dir, "target.c")
	failures = []

	elf, rom = build_rom(options.gcc, options.objcopy, source_dir, work, "target", [])
	control_elf, control_rom = build_rom(options.gcc, options.objcopy, source_dir, work, "control", ["CONTROL"])

	def session(name, program_elf, program_rom, commands):
		log = os.path.join(work, name + "-stub.log")
		if os.path.exists(log):
			os.remove(log)
		stub = Stub(options.headless, program_rom, log)
		port = stub.wait_port()
		code, out = run_gdb(options.gdb, program_elf, port, commands, os.path.join(work, name + "-gdb.log"))
		ended = stub.finish()
		check(code == 0, "%s: gdb ends with 0 (%s)" % (name, code), failures)
		check(ended == 0, "%s: the stub ends with 0 once gdb kills the session (%s)" % (name, ended), failures)
		return out

	line_set, line_add = marker_line(source, "LINE_LOCAL_SET"), marker_line(source, "LINE_LOCAL_ADD")
	line_job = marker_line(source, "LINE_SLAVE_JOB")

	out = session("program", elf, rom, SESSION)
	check("currently \"sh2\"" in out or "set to \"sh2\"" in out, "the target description makes the architecture sh2", failures)
	check(re.search(r"Thread 1 hit Breakpoint 1, main \(\) at .*target\.c:%d\b" % line_set, out) is not None,
		"stops at the breakpoint in main, line %d, on the master (thread 1)" % line_set, failures)
	check(re.search(r"^%d\s.*LINE_LOCAL_ADD" % line_add, out, re.M) is not None, "next steps to line %d" % line_add, failures)
	check(re.search(r"^\$1 = %d$" % LOCAL_FIRST, out, re.M) is not None and re.search(r"^\$2 = %d$" % LOCAL_SECOND, out, re.M) is not None,
		"the local reads %d, then %d after the next line" % (LOCAL_FIRST, LOCAL_SECOND), failures)
	check(re.search(r"^\$3 = 0x%x$" % MAGIC_GLOBAL, out, re.M) is not None, "the global reads 0x%x" % MAGIC_GLOBAL, failures)
	check(re.search(r"Thread 1 hit Hardware watchpoint 2: watched\s+Old value = 0\s+New value = %d" % WRITTEN, out) is not None,
		"the write watchpoint stops the master on the write, 0 -> 0x%x" % WRITTEN, failures)
	check("Breakpoint 3, reached" not in out, "the program stops at the watchpoint before reached()", failures)
	check(re.search(r"Thread 2 hit Breakpoint 4, slave_job \(n=\d+\) at .*target\.c:%d\b" % line_job, out) is not None,
		"the slave stops in its job, line %d, as thread 2" % line_job, failures)
	check(re.search(r"^\*\s+2\s+Thread 2 \(slave SH-2\)", out, re.M) is not None, "info threads: thread 2, the slave, is current", failures)
	check("[Switching to thread 1 (Thread 1)]" in out, "thread 1 switches back to the master", failures)
	stopped = HASH_RE.search(out)

	out = session("control", control_elf, control_rom, SESSION)
	check(re.search(r"Thread 1 hit Breakpoint 3, reached \(\)", out) is not None and "Hardware watchpoint 2: watched\n\nOld" not in out
		and re.search(r"^\$4 = 0x0$", out, re.M) is not None,
		"control: no write to `watched`, the watchpoint doesn't fire, the stop is reached()", failures)
	check(re.search(r"Thread 2 hit Breakpoint 4, slave_job", out) is not None, "control: the slave stops in its job", failures)

	out = session("plain", elf, rom, PLAIN)
	plain = HASH_RE.findall(out)
	check(stopped is not None and len(plain) == 2, "the hashes are there: %s %s" % (stopped and stopped.group(0), plain), failures)
	if stopped is not None and len(plain) == 2:
		check(stopped.group(1) == plain[0][0] == str(RUN_TO), "both runs end at frame %d" % RUN_TO, failures)
		check(stopped.group(2) == plain[0][1] and stopped.group(3) == plain[0][2],
			"frame %d with every stop hit and resumed is the run's without them: png %s state %s" % (RUN_TO, plain[0][1], plain[0][2]), failures)
		check(plain[1][2] != plain[0][2], "control: frame %d's state differs (%s)" % (RUN_TO + 1, plain[1][2]), failures)
	check("frame %d, frames" % LONG_RUN_TO in out and "packet error" not in out.lower()
		and re.search(r"^\*?\s+1\s+Thread 1 \(master SH-2\) .*main \(\)", out, re.M) is not None
		and re.search(r"^\s+2\s+Thread 2 \(slave SH-2\) .*slave_", out, re.M) is not None,
		"a run-to of %d frames with remotetimeout 1: no packet lost, the threads read after it" % LONG_RUN_TO, failures)

	log = os.path.join(work, "interrupt-stub.log")
	if os.path.exists(log):
		os.remove(log)
	stub = Stub(options.headless, rom, log)
	try:
		stop = raw_interrupt(stub.wait_port())
	except (OSError, RuntimeError) as e:
		stop = "no stop: %s" % e
	ended = stub.finish()
	check(stop.startswith("T02thread:1;"), "Ctrl-C during a continue stops it with SIGINT on thread 1 (%s)" % stop, failures)
	check(ended == 0, "the stub ends with 0 after k (%s)" % ended, failures)

	if failures:
		print("FAIL: %d of the checks" % len(failures))
		return 1
	print("PASS")
	return 0


if __name__ == "__main__":
	sys.exit(main())
