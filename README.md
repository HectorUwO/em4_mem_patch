## EM4 Memory Patcher (open source rewrite)

[![License](https://img.shields.io/badge/License-BSD%203--Clause-orange.svg)](LICENSE) ![Platform](https://img.shields.io/badge/Platform-Windows-brightgreen.svg)

A small, fully open source tool that makes **EMERGENCY 4** and **911: First Responders**
*large address aware*: the game may then use up to 4 GB of memory on 64-bit Windows instead
of 2 GB. That is what helps with the "out of memory" crashes heavy mods cause.

This is an independent fork of [annabelsandford/em4_mem_patch](https://github.com/annabelsandford/em4_mem_patch).
Everything the program does is in `src/`, and the release binaries are built from exactly that code.

### What it does, exactly

It flips one bit in the executable's header: `IMAGE_FILE_LARGE_ADDRESS_AWARE` (`0x0020` in the
COFF `Characteristics`). On the Steam executable that is **one byte** of the file. Nothing else in the
game is modified. If the header carries a checksum (retail builds do), it is recomputed.

On the Steam build wrapped by the DRM stub (`.bind` section) that bit cannot be applied reliably, so
the tool instead writes the bundled DRM-free executable (`em4s.st`, embedded in the program) and
enables the same flag on it. Everything else is identical to the normal patch.

Before writing, it checks the file is a 32-bit x86 Windows executable and a known build (see below;
`--force` skips the second check). Then it renames your original to `<exe>.bak` without touching it,
and writes the patched copy under the original name. Restoring renames `.bak` back. If a `.bak`
already exists it is left alone, because it is the oldest original.

It also repairs executables damaged by the old `mempatch.c` from earlier versions of this
repository, which wrote 3 GB into the wrong header field (`Win32VersionValue`). That can stop Windows
from loading the game.

### What it does not do

- It does not fix crashes that have nothing to do with memory (script bugs, broken mods, drivers).
- It does not help on 32-bit Windows.
- Apart from the DRM-free executable embedded for the Steam DRM build, it ships no game files.
  Earlier releases restored the game by copying in full game executables; this tool edits *your*
  file and restores *your* backup.

### Supported builds

| Build | PE timestamp | Size |
|---|---|---|
| EMERGENCY 4 Deluxe (Steam, 2010-02-19) | `0x4B7E5215` | 7 080 080 |
| EMERGENCY 4 Deluxe (Steam, no DRM stub, 2010-02-19) | `0x4B7E5215` | 6 938 624 |
| EMERGENCY 4 (retail, 2007-10-11) | `0x470E1F7D` | 6 930 432 |
| 911: First Responders (retail, 2006-12-04) | `0x457425FD` | 6 930 432 |

Builds are identified by header timestamp and file size, which the patch does not change. If yours is
missing, run `em4p check <exe>` on an **untouched** copy and open an issue with the output and where
the game came from.

The Steam executable is wrapped by Steam's DRM stub (`.bind` section). The patch only touches
the outer header, which is what Windows reads. If Steam updates the game or you run *Verify integrity of
game files*, the original executable comes back and you need to patch again.

### Usage

**Graphical:** run `em4p-gui.exe`, pick `em4.exe` / `Em4Deluxe.exe` (not the ModInstaller), read the
summary and confirm. Run it again on a patched exe to undo.

**Command line:**

```
em4p check   "C:\...\EMERGENCY 4 Deluxe\Em4.exe"    show build, state, backup
em4p patch   "...\Em4.exe"                          Em4.exe -> Em4.exe.bak, write patched Em4.exe
em4p restore "...\Em4.exe"                          Em4.exe.bak -> Em4.exe
em4p builds                                         list known builds
```

If you get *access denied*, close the game. If the game is under `Program Files`, run the tool as administrator.

### Building

You need MinGW-w64 (e.g. [WinLibs](https://winlibs.com/) or MSYS2):

```
mingw32-make          # -> build/em4p.exe, build/em4p-gui.exe
```

Plain C11 plus Win32. No other dependencies.

### Files kept from upstream

`EM4P.exe` (the old .NET patcher, v2.1.0), `mempatch.c` and the `*.st` files are still in the
repository from the upstream project. `em4s.st` is embedded as a resource and used to replace the
Steam DRM build; the other `*.st` files are not used. They are complete game executables, they are not
open source, and they are pending removal.

### License

BSD 3-Clause, see [LICENSE](LICENSE). Original project © Sabrina Annabel Sandford.
