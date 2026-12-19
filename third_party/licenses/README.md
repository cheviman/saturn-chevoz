# Licence files the vendored copies lack (cheviman/saturn-fullset#877)

Some code the emulator links comes inside a submodule that carries it without its licence file. The submodule is
upstream's tree, pinned, and is not edited here, so the licence file is kept in this folder instead, at the same path
below `emu/third_party/` the code has: `licenses/<p>/LICENSE` is the licence file of `third_party/<p>/`.
`tools/package/emu_licenses.py` reads it as that folder's, and package.py ships it in `share/janus/licenses/`.

| file | for | taken from |
| --- | --- | --- |
| `libchdr/deps/zstd-1.5.7/LICENSE` | zstd 1.5.7 (`zstddeclib.c`), which libchdr builds into chevoz and chevoz_headless | https://github.com/facebook/zstd, tag `v1.5.7`, `LICENSE`, unchanged. The copy's `zstd.h` names this file ("the LICENSE file in the root directory"); zstd is dual BSD / GPLv2 and this is the BSD text. |
| `libchdr/deps/miniz-3.1.1/LICENSE` | miniz 3.1.1 (`miniz.c`), the same | https://github.com/richgel999/miniz, tag `3.1.1`, `LICENSE`, unchanged (line endings to LF). Its text is the MIT notice at the top of the copy's `miniz.c`. |

miniz's `miniz.c` also carries an unlicense statement, but its MIT notices (RAD Game Tools and Valve Software, Rich
Geldreich and Tenacious Software LLC) ask for the notice in every copy, so the file is shipped. Its ZIP part, which
names Martin Raiber too, is not built (libchdr's `MINIZ_ARCHIVE_APIS` is off).

When libchdr moves to a version whose `deps/` holds the licence file, or a dependency's version changes, this folder
changes with it: `emu_licenses.py` asks for a licence file per `deps/<name>` folder the build compiles, so a new
dependency without one stops the package.
