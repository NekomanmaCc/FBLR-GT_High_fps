# AGENTS.md — guide for AI coding agents

This file tells an AI agent (Claude, Codex, Copilot, …) how to work on this repository safely. Humans may find it useful too.

## What this project is

A `dinput8.dll` proxy mod for **FAST BEAT LOOP RACER GT** (Steam, 32-bit, D3D10/DXUT, MSVC 2010 + LTCG).

The DLL is loaded by the game from its own folder and forwards `DirectInput8Create` to the system `dinput8.dll`. It patches the running `Main.exe` in memory so that:

- game logic runs at a fixed 60 Hz;
- rendering runs at the display rate, with camera and object interpolation;
- renderer state that advances per render call is replayed per logic tick (this prevents flicker);
- the game's broken "Borderless Fullscreen" gets a real borderless window.

Read `docs/NOTES.md` before any non-trivial change. It explains every cause found, the fixes, the failed attempts and the address map.

## Files

- `src/fblr_high_fps.c` — the whole mod (single translation unit).
- `src/fblr_resolve.h` — portable signature scanner and `Addrs` resolver. Keep it free of Windows APIs: `tools/test_resolve.c` compiles it natively on Linux.
- `src/fblr_sigs.h` — **generated** by `tools/gen_sigs.py`. Do not edit by hand.
- `tools/` — signature generator, fake-update generator, native resolver test.
- `docs/fblr_dev20_diagnostic.c` — old diagnostic build, reference only (fixed addresses, not built by `make`).
- `dist/` — files shipped in the release zip (default ini, user readmes).

## Build and test

```sh
sudo apt install gcc-mingw-w64-i686
make                 # build/dinput8.dll (must compile with 0 warnings)
make test            # build/test_resolve (native)
./build/test_resolve /path/to/Main.exe          # expect: missing=0 relocated=0
python3 tools/sim_update.py /path/to/Main.exe /tmp/fake.exe
./build/test_resolve /tmp/fake.exe               # expect: missing=0, relocated>0, globals shifted by 0x2000
```

`Main.exe` is copyrighted and **must never be committed**; `.gitignore` excludes `*.exe`.
Without the game you can only check that the build compiles. Say so in your PR.

Runtime testing needs Windows and the game. Set `[Debug] Log=1` (the default is 0 for players), then check `FBLR-GT_High_fps.log` in the game folder:

- the first lines show the version, `RESOLVE:` results and `Installed.`;
- every 5 s, `fps=… logic=…` (logic ≈ 60/s means the speed is correct) and `replay:` counters appear.
- **check interpolation during a race, not only in menus**: `camInterp` should be about 5 × fps (≈ 1200 per 5 s at 240 fps) and `camCut` near 0. `camStepMax` / `camSpeed` show the camera movement per logic tick (≈ 15–17 at race speed). A bug once disabled all interpolation at race speed while menus looked fine. Frame-stepping a high-fps recording shows it: every frame must differ.

## Rules and invariants (breaking these caused real bugs)

1. **Preserve ECX and EDX in hooks on engine functions.** Main.exe uses LTCG: callers assume registers that the original callee never touches survive the call. Enter through the asm stubs (`hkMul_entry`, `hkCopy_entry`, `pushad/popad` stubs). A plain C detour crashed at race start.
2. **Never cache pointers to game objects across frames** unless you know their lifetime. The text-queue code of dev build 17 read a freed object after a scene change. Touch an object only while the game is using it (inside its own call).
3. **Render-state replay** must only restore values within the same logic tick and the same object (`b == base0[i]` check). Any new per-render state goes through the same save-at-first-render, restore-before-later-renders pattern.
4. **Interpolation must not write game memory.** Object interpolation substitutes the *source* pointer passed to the matrix helpers. The camera header is the only exception, and it is restored and rebuilt (`Camera::Update`) after rendering.
5. **Detours steal whole instructions only.** Stolen bytes must not contain rel32 operands (absolute addresses are fine).
   - Current stolen sizes: matrix copy and multiply 6 bytes, text drawer 10, shadow light 10, HWND store 6.
   - If you add a hook, check the instruction boundaries in a disassembler.
6. **Every game location comes from `fblr_sigs.h`.** Do not add new hard-coded addresses. To add a location:
   1. add an `ITEMS` entry in `tools/gen_sigs.py` (anchor VA in the 2020-08 build, plus the offsets of the imm32 values you read);
   2. run `python3 tools/gen_sigs.py /path/to/Main.exe src/fblr_sigs.h`;
   3. use it via `resolve_addrs()`;
   4. make the feature switch off cleanly when the location is missing (`0`), and log a `RESOLVE:` line.
7. **Fail safe.** If the core (FrameMove/FrameRender registration) is not found, the mod must install nothing and only proxy DirectInput. Optional features degrade individually.
8. **Struct offsets are literal in signatures** (e.g. `+0x3A0`, `+0x1844`). If an update changes a layout, the signature stops matching and the feature turns off. Do not wildcard offsets the code depends on.
9. Keep the default ini text in `DEFAULT_INI` (in the source) and `dist/FBLR-GT_High_fps.ini` identical.
10. User-facing text writes "fps" in lower case, and file names use `High_fps`.

## Typical tasks

- **New flicker / visual glitch:**
  1. Reproduce with `RenderScheduleFix=1`.
  2. Confirm it disappears with `Enable=0`.
  3. Find the per-render state, using the techniques in `docs/NOTES.md` §6 (frame capture, period-2 memory hashing, hardware watchpoints from `docs/fblr_dev20_diagnostic.c`).
  4. Add it to the replay.
  
  Do not guess. Hypothesis-driven fixes failed many times in this project.
- **Game update broke the mod:** run `./build/test_resolve NewMain.exe` to see which signatures are missing. Find the same code in the new build, update the anchors in `gen_sigs.py` (or the code that uses the location) and regenerate.
- **New setting:** add it to `cfg`, `load_config()`, `DEFAULT_INI`, `dist/FBLR-GT_High_fps.ini`, and both READMEs (en/ja).

## Style

- C99, mingw-w64 i686, single DLL, no external runtime dependencies (`-static-libgcc`; only kernel32/user32/msvcrt are imported).
- Log important decisions with `logf_()`. Logging is off by default; users enable `Log=1` when reporting problems.
- Keep README.md and README.ja.md in sync when behaviour or settings change.
