# chevoz — rules

chevoz is the low-level Sega Saturn emulator the saturn-fullset SDK is tested on. It is a project of its own
(cheviman/saturn-fullset#656) and saturn-fullset carries it as its `emu/` submodule. These rules are saturn-fullset's
that apply here; when one of them changes there, it changes here with it.

## MAIN RULE: THE HARDWARE IS THE SOURCE OF TRUTH

What the real circuit does wins: not what another emulator does, not what makes a game run, not what a manual says
when the console disagrees.

- **What isn't known isn't made up.** It is marked with `//?` at the exact spot, with what is known.
- **If two descriptions disagree, one is chosen and the comment says why.**
- **The emulator is LLE.** Nothing is replaced by a high-level version that "behaves the same": the emulator is the
  judge of the SDK, and a judge with shortcuts judges against an assumption.
- **htmlsaturn is legacy:** a reference only where the native hasn't been worked on; the native is never changed to
  match it and nothing is fixed in it. Where they disagree, the manual and the console decide.

## THE CLEAN ROOM

Sega's hardware manuals (SMPC ST-169-R1, VDP1 ST-013-R3, VDP2 ST-058-R2, the SCU manual and bulletins, the peripheral
bulletins) are read for hardware facts, and every constant names its manual, page and table. Only the values, in our
own words, enter the repo. Sega's libraries (SGL, SBL) and their disassembly never do.

A commercial game's own code is Sega's material: its CD and loader routines are Sega's libraries linked into it. When
a game misbehaves it is diagnosed from what crosses the bus (CD block commands and answers, HIRQ, `--events`, A/B
between models), never with a breakpoint in or a disassembly of the game's code.

## WHAT COMES FROM SATURN-FULLSET

`third_party/saturn-fullset` holds saturn-fullset's files that chevoz builds and tests with (satdisc's image
builder, satdsp's disassembler, the sources stamp, stb_image, two SDK test files), byte for byte (#300). They are
changed in saturn-fullset and taken again with `py tools/fullset_copies.py update <saturn-fullset tree>`, never edited
here: the ctest `fullset_copies`, run when chevoz is saturn-fullset's `emu/`, fails while they differ.

## NOTHING TWICE

Before writing something, look for whether it already exists: in saturn-fullset, in htmlsaturn, in the open
projects saturn-fullset's `docs/research.md` lists. What is reused is named in the commit.

## WHEN SOMETHING IS MISSING, IT BECOMES AN ISSUE

If a function, a tool or an emulator feature is missing, it is not worked around in silence: it becomes an issue in
its milestone, with what was needed, where it came up and its **Done when**. A workaround meanwhile names that issue
in a `//?` comment. If something exists but fails, it is debugged with the emulator (breakpoints, dumps, the diag
probes) until the cause is known, and the fix goes with its issue.

## MEASUREMENT METHOD

- **No probe reports without a control**: run it also where the answer is already known.
- **Every optimization speeds up AND leaves the hash identical.** If the hash changes, it is different behavior.
- **A/B comparisons are interleaved and counterbalanced** (each branch takes every position), and what is read is
  the sign rep by rep.
- **A test written against observed behavior fossilizes the bug.** The reference is external: the hardware, the
  manual, or a console measurement.
- **Booting is not OK**: a frame or a sound is right only beside a reference (the console or Mednafen).

## THREE PLATFORMS

Windows, Linux and macOS build and pass `ctest` on every change. Nothing that only works on one: paths with `/`, no
names that differ only in case, line endings fixed by `.gitattributes`, no build step that needs bash or PowerShell.

```
cmake -B build -G Ninja
cmake --build build
ctest --test-dir build
```

On Windows, from a Visual Studio developer prompt, with Visual Studio's CMake: an MSYS2 CMake can't drive MSVC.

## THE HEAVY TESTS RUN ONCE, AT THE CLOSE OF THE WORK SESSION

As saturn-fullset's CLAUDE.md (21-12-2026, Sebas: "hagamos que la prueba sea como cierre de la sesion de trabajo"):
three round sessions each ran every SDK disc against the same reference headless, about two hours each, and held the
heavy queue's three slots.

- **A round session writes, commits and runs only short controls**: the one control each fix needs before its
  commit, minutes long and without the heavy queue. It builds no SDK. Its report says what the close must check:
  the discs or games, the frames, and the result each must give.
- **A round's join merges, builds and runs `ctest`**, and stays local.
- **The close of the work session runs the heavy tests once**, over everything the session joined: the build on the
  three platforms, every SDK disc's hashes against the reference headless (the reference run once), the games A/B,
  and each check the rounds asked for. What passes is pushed and its issues closed; what fails goes back to its
  issue.
- **What didn't change isn't tested again** (30-12-2026, Sebas: "que sean optimos y no retesteen cosas o prueben cosas
  que no se cambiaron"):
  - `ctest` at the join and at the close goes through `py tools/tests_needed.py <build> --run`: it runs the tests whose
    programs, scripts or data changed since they passed, and says why each one runs. What it can't tell, it runs.
  - Linux and macOS: GitHub's CI runs its tests on the three systems at every push. By hand they need only the ones it
    doesn't have, `--not-in-ci`.
  - The games A/B and the discs' hashes run only when `chevoz_headless` executes something else than the reference, and
    a reference already run is kept, not run again. A change of the window alone runs neither.
  - A red with a known cause is fixed or has its issue; it isn't run round after round to be written down as known.
  - Each heavy test ends with what each part cost, what it found, and what ran for nothing.

## WHERE THE STATE IS

- **The work and what is pending: this repository's issues** (milestones Emulator and Hardware link). Every commit
  names its issue (`#12`), and the commit that finishes one closes it (`Closes #12`). An issue of saturn-fullset is
  cited `cheviman/saturn-fullset#N`. Nothing pending lives in a file.
- **Decisions in force and dead hypotheses**, with their measurements: saturn-fullset's `docs/decisions.md`, so they
  aren't proposed again.

## COMMITS

Commits and pushes don't wait for Sebas's go-ahead: a change is committed and pushed once it is verified (build,
tests and the measurements its commit message states), one change at a time. A round's commits are pushed after the
close of the work session's tests. What wasn't measured is said in the commit message. When saturn-fullset needs the change, its `emu/` submodule is moved to it in a commit of its own.

## STYLE

The repository is in **English**: identifiers, comments and documentation. Conversation with Sebas is in Spanish.
Tabs. A file header with name, description, version, dates and author (Sebastian Toyos). Markers `//ok, DD-MM-YYYY`,
`//!wip, DD-MM-YYYY` and `//?` for open questions. Comments say **why**, with the hardware fact or the measurement
that backs it.

## THE LOCAL WORKER

The worker's brief is [`.cranker/brief.md`](.cranker/brief.md), taken from STYLE: when STYLE changes, the brief
changes with it. Fix rounds go with `--check` compiling and running the chunk, not by hand.
