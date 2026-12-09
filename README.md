# FBLR-GT_High_fps — high refresh rate mod for FAST BEAT LOOP RACER GT

[![build](https://github.com/NekomanmaCc/FBLR-GT_High_fps/actions/workflows/build.yml/badge.svg)](https://github.com/NekomanmaCc/FBLR-GT_High_fps/actions/workflows/build.yml)

[日本語版 README はこちら](README.ja.md)

FAST BEAT LOOP RACER GT (Steam) was built for 60 Hz displays: the game logic advances once per rendered frame, so it runs **2× too fast at 120 Hz and 4× at 240 Hz**. Capping the frame rate to 60 fps fixes the speed but wastes a high refresh rate monitor.

This mod lets the game run at the correct speed **and** render at your monitor's refresh rate (120 / 144 / 240 / 360 Hz …) with smooth motion.

## What it does

- **Fixed 60 Hz game logic**: physics, timers and input run exactly 60 times per second, whatever the refresh rate.
- **Rendering at the display rate with interpolation**: the camera and cars are drawn between the last two logic steps, so motion is smooth at 240 fps.
  HUD, particles and smoke stay at 60 fps.
- **No flicker**: parts of the renderer step once per drawn frame (shadow cascades, road reflection, post-process ping-pong, menu text queue). These are replayed so extra frames look exactly like the 60 Hz game. Without this the menu logo, road reflection and building shadows flicker.
- **Exclusive fullscreen at the desktop refresh rate**: the game hard-codes 60 Hz there.
- **Borderless Fullscreen fix**: the game's "Borderless Fullscreen" display mode still shows a title bar and frame. The mod removes them.
- **Survives small game updates**: every code location is found at startup by byte signature, not by fixed address. If an update only moves code around, the mod keeps working. A feature whose code cannot be found is switched off on its own. If the core cannot be found, the mod turns itself off and the game runs unmodified.

Tested in play with the Steam build of 2020-08 (`Main.exe`, 6,688,768 bytes) at 240 Hz, with the community Japanese patch applied. The patch changes one byte the mod does not use; both builds were checked to resolve identically.

## Install

1. Download `FBLR-GT_High_fps_X.Y.Z.zip` from [Releases](https://github.com/NekomanmaCc/FBLR-GT_High_fps/releases/latest). You can also build it yourself, see below.
2. Copy `dinput8.dll` and `FBLR-GT_High_fps.ini` into the game folder, next to `Main.exe`.
   Steam → right-click the game → Manage → Browse local files.
3. Remove any 60 fps cap you set in your GPU driver. V-Sync on is recommended.
4. Start the game.

**Uninstall:** delete `dinput8.dll`. The mod never modifies `Main.exe` on disk; it only patches the running process.

## Hotkeys

| Key | Action |
| --- | --- |
| F10 | Toggle interpolation (for comparison; game speed stays correct) |
| F9 | Write current statistics to the log |

## Settings (`FBLR-GT_High_fps.ini`)

| Section | Key | Default | Meaning |
| --- | --- | --- | --- |
| General | `Enable` | 1 | 0 = mod off |
| General | `LogicHz` | 60 | Logic rate. Leave at 60 |
| General | `MaxCatchUp` | 4 | Max logic steps per displayed frame when the PC falls behind |
| General | `Max_fps` | 0 | Optional frame limiter (0 = off, use V-Sync) |
| General | `FullscreenRefreshRate` | 0 | Exclusive fullscreen: 0 = desktop rate, -1 = game's 60 Hz, N = N Hz |
| General | `RenderDelta` | 1 | Give render-time effects the real frame time |
| General | `RenderScheduleFix` | 1 | Render-state replay (0 brings the flicker back) |
| General | `BorderlessFix` | 1 | Remove the frame in "Borderless Fullscreen" |
| Interpolation | `Enable` / `Camera` / `Objects` | 1 / 1 / 1 | Interpolation on/off |
| Interpolation | `MinJump` / `JumpFactor` | 5.0 / 6.0 | Larger moves are treated as teleports (not interpolated) |
| Interpolation | `MaxRotationDeg` | 60 | Faster rotations (wheels) are not interpolated |
| Interpolation | `CameraCutAngleDeg` | 45 | Larger view changes are treated as camera cuts |
| Keys | `ToggleInterpolation` / `DumpStats` | 121 / 120 | Virtual-key codes (F10 / F9) |
| Debug | `Log` | 0 | 1 = write `FBLR-GT_High_fps.log` (troubleshooting) |

## Troubleshooting

First set `[Debug] Log=1` in the ini. The mod then writes `FBLR-GT_High_fps.log` next to `Main.exe`.

- **Game still runs fast:** check the log. The first lines say whether the mod installed. `RESOLVE:` lines list anything that was not found.
- **Stutter:** try `[Interpolation] Objects=0`.
- **Exclusive fullscreen fails to start:** set `FullscreenRefreshRate=-1`.
- Report problems on [Issues](https://github.com/NekomanmaCc/FBLR-GT_High_fps/issues) and attach `FBLR-GT_High_fps.log` (with `Log=1`).

## Building

You need mingw-w64 (32-bit target).

```sh
# Linux / WSL
git clone https://github.com/NekomanmaCc/FBLR-GT_High_fps.git
cd FBLR-GT_High_fps
sudo apt install gcc-mingw-w64-i686
make          # -> build/dinput8.dll
make dist     # -> build/dist/ (dll + ini + readme)
```

On Windows, use the MSYS2 *mingw32* shell: `pacman -S mingw-w64-i686-gcc make`, then `make CC=gcc`.
GitHub Actions builds every push (`.github/workflows/build.yml`).

## Repository layout

| Path | Contents |
| --- | --- |
| `src/fblr_high_fps.c` | The mod: dinput8 proxy, fixed-step loop, interpolation, render-state replay, borderless fix |
| `src/fblr_resolve.h` | Signature scanner and address resolver (portable C, also used by the native test) |
| `src/fblr_sigs.h` | Generated signature table, one entry per code location used |
| `tools/gen_sigs.py` | Generates `fblr_sigs.h` from a `Main.exe` |
| `tools/sim_update.py` | Builds a fake "updated" `Main.exe` (code and data moved) for testing the resolver |
| `tools/test_resolve.c` | Runs the resolver natively on Linux against a `Main.exe` |
| `docs/NOTES.md` | Reverse-engineering notes: causes, what worked, what did not, address map |
| `docs/fblr_dev20_diagnostic.c` | Last diagnostic build (frame capture, memory tracer, watchpoints), reference only |
| `AGENTS.md` | Instructions for AI coding agents working on this repository |
| `dist/` | Default ini and user readmes shipped in the release zip |
| `LICENSE` | WTFPL |

The game executable is **not** included. You need your own copy of the game to run, test or regenerate signatures.

## Contributing

[Issues](https://github.com/NekomanmaCc/FBLR-GT_High_fps/issues) and pull requests are welcome. Please include the log, your refresh rate, and whether you use exclusive or borderless fullscreen. Read [`docs/NOTES.md`](docs/NOTES.md) before changing the render-state replay.

## License

[WTFPL](LICENSE) (Do What The F*ck You Want To Public License, version 2). The game itself and its files are not covered and are not included.

## Disclaimer

This is an unofficial fan mod, not affiliated with the developer or publisher. It is provided "as is", without warranty of any kind. The authors take no responsibility for any damage, data loss, bans or other problems caused by using it. Use at your own risk. Online play has not been tested.
