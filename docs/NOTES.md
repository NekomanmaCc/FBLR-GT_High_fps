# Reverse-engineering notes

"Dev build N" refers to the private test builds made before the first public release (0.1.0).

These notes record what was found while building the mod: how the game works, the cause of each bug, what fixed it, and what did not.
All addresses are virtual addresses in the 2020-08 Steam build of `Main.exe` (image base `0x400000`, SHA-1 `4D98DAAB5FBAB71E8ABFFF493AFF6C52037ECA57`, 6,688,768 bytes).

The community Japanese patch changes one byte at file offset `0x493EB5` (VA `0x894AB5`, language text selection). That byte is not part of any signature. Both builds resolve identically.

## 1. How the game runs

- The game is built on DXUT (DirectX SDK sample framework) and renders with D3D10. It is a 32-bit MSVC 2010 program with whole-program optimisation (LTCG).
- The callbacks are registered in WinMain with `push imm32; call DXUTSetCallback…`:
  - FrameMove: registered at `0x41F76A`; the function is `0x41ECB0`, stdcall `(double time, float elapsed, void* ctx)`.
  - D3D10 FrameRender: registered at `0x41F7CE`; the function is `0x41E320`, stdcall `(ID3D10Device*, double, float, void*)`.
- DXUT calls FrameMove then FrameRender once per presented frame. The game logic assumes every call is 1/60 s, which is why it speeds up with the refresh rate.
- An "fps manager" (`[0xA41598]`) holds a frame delta in 1/60 s units at `+0`. Render-time effects read it.

## 2. The mod's design (plan "B")

1. **Fixed step.** The FrameMove pointer is replaced. An accumulator calls the original FrameMove once per 1/60 s (at most `MaxCatchUp` times per display frame; excess time is dropped). `alpha` is the leftover fraction.
2. **Interpolation**, during the original FrameRender only:
   - **Camera.** The current camera is `[0xA44738]` (object size `0x1E8`). Its first 13 floats are eye(3), at(3), up(3) and params(4). They are recorded after each logic tick, then interpolated before rendering. `Camera::Update` (`0x430260`, thiscall) is called right away to rebuild the matrices: the opaque pass (`0x41D40E`) runs *before* the game's own rebuild (`0x41D445`), so without this the passes disagree. The camera is restored and rebuilt again after rendering.
   - **Objects.** The matrix copy `0x42FD50` (thiscall, `ret 8`) and matrix multiply `0x463370` (cdecl, returns out) are detoured.
     - Source matrices are tracked by address. When a matrix changed between ticks, an interpolated copy is passed instead (normalised quaternion lerp for rotation, linear for scale and position).
     - Large moves (teleports), fast rotations and camera-owned matrices are skipped.
     - Game memory is never written.
     - **Important:** the callers keep live values in ECX/EDX across these calls (LTCG), so the hooks enter through asm stubs that preserve ECX/EDX. Clobbering EDX crashed at race start.
3. **Render-state replay** (`RenderScheduleFix`). Extra renders within one logic tick must start from the state the first render of that tick saw. See section 3.
4. **Exclusive fullscreen refresh.** The D3D10 ModifyDeviceSettings callback writes `mov dword [ecx+0x18], 60` at `0x41D316`. The immediate at `0x41D319` is set to the desktop rate.
5. **Borderless fix.** See section 5.

## 3. Flicker: causes and fixes

The root cause of every flicker was the same: renderer state that advances **once per render call**. At 240 Hz there are four render calls per logic tick, so frame-counter schedules and ping-pong buffers drift out of step.

The fix is also the same each time: save the value at the first render of a tick, and write it back before each further render of that tick.

| Symptom | Cause | Fix |
| --- | --- | --- |
| Road reflection / post effects flicker | DrawManager frame counter `[0xA44724]+0x3A0` (0..15) selects which shadow cascade, reflection or 2D work runs each frame (flags `+0x3A4..+0x3BC`). Reflection, glare and post-process objects flip ping-pong buffers per render. | `kReplay` entries (see the address table) |
| Menu "SAINT-FUN" logo text blinks | The text drawer (`0x44CAC0`, ECX = object) consumes a `std::deque<std::wstring>` queued by logic. Only the first render of a tick had text. | Hook the drawer entry. On the first draw of a tick, snapshot the queue; on later draws, restore it. Strings are re-allocated with msvcr100 `operator new` because the game frees them. |
| Crash after scene change (dev builds 17–18) | The text-queue object pointer was cached and read every frame after the scene freed it. | Touch the object only inside its own draw call (dev build 19). |
| Building shadows on the road partly missing on renders 1 and 3 of ticks where `counter % 8 == 5` | Shadow light objects (`0x452A60`, thiscall) advance a ring index `[obj+0x1844]` modulo `[obj+0x1840]` and rewrite slot pointers `+0x1848..+0x1854` on every call. | Hook `0x452A60` and replay those 5 dwords per tick (dev build 20) |
| Interpolation silently off during races: frames changed only every 4th render at 240 Hz (seen by frame-stepping a 240 fps recording) | Camera-cut detection compared each step with a speed estimate that was only updated by accepted steps. At race speed (15–17 units per tick, above `MinJump` = 5) every tick was judged a cut, so the estimate never grew. The object jump limit used the same estimate, so cars were rejected as teleports too. Log: `camInterp=0 camCut≈1199` per 5 s in races. | A cut is now a step much larger than the previous step, or a view-direction change above `CameraCutAngleDeg`. The step after a cut is always accepted as the new baseline. Log shows `camStepMax`, `camSpeed` and `jumpLimit`. |
| Crash at race start (dev builds before 5) | C hooks clobbered EDX, which LTCG callers expected to survive | ECX/EDX-preserving asm entry stubs (dev build 5) |

## 4. What did not work (do not repeat)

| Attempt | Result | Why |
| --- | --- | --- |
| Replaying D3D10 effect variables (hook `D3DX10CreateEffect*` IAT, restore shader constants per render) | No change | Flicker came from engine scheduling, not shader constants |
| Counting draw calls by patching the D3D10 device vtable | Unreliable | The D3D10 runtime rewrites per-device vtables |
| Blaming the 2D request queue `[0xA44730]+0x4E48/0x4E4C` for the logo | Wrong | The real cause was the text queue at `0x44CAC0`. The two entries stay in `kReplay` (tested configuration, no visible effect found). |
| Fixing only the camera interpolation | No change | The camera was not the cause |
| `FpsManagerFix` (NOP the branch at `0x466950`) | Not needed | Fixed stepping made it irrelevant |
| Guessing a fix per build from hypotheses | Repeatedly wrong | Only evidence-driven tracing (below) found the causes |

## 5. Borderless Fullscreen bug (game bug, not caused by the mod)

- The menu setting is stored at `[0xA41160]` (0 = Windowed, 1 = Borderless Fullscreen).
- When it is 1, `0x41E981` sizes the back buffer and window to the screen, capped at 1920×1080.
- The window is still created with `WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX` (CreateWindowExW at `0x4BC9E5`; the HWND is stored at `0x4BCA07` into `[0xA44704]`). The result is a screen-sized window with a title bar.
- **Fix:** right after creation, and again at renders 1, 60 and 600, the mod sets the style to `WS_POPUP`, drops the edge styles and places the window over the monitor. DXUT stays in windowed mode.
- **Not the cause:** `0x41F613` turns *exclusive* fullscreen (`FULL_SCREEN` in config.csv) back to windowed when the requested size is not in the DXGI mode list. That was the first hypothesis and was ruled out with logs.

## 6. Debugging techniques that worked

1. **A/B with `Enable=0`**: confirms the mod is the cause.
2. **Frame capture** (dev build 20 diagnostic, F6): every render copies the back buffer to a staging texture on the GPU, and PNGs are written afterwards. About 30 consecutive frames show which render index within a tick is wrong, and the period. Three frames were not enough.
3. **Call probes**: `pushad / call probe / popad / jmp trampoline` on the entries of the 2D quad, sprite, queue and font functions log callers per render. This found the text drawer.
4. **Period-2 state tracer** (F5): freeze logic on a target tick and hash the CRT heap plus Main's `.data` at the start of renders 1, 2 and 3. Memory where start1 == start3 != start2 toggles per render. Hardware write watchpoints are then set on those addresses: a VEH applies DR0–DR3 via `RaiseException(0xE0F1B001)`, and the handler logs the writing EIPs. This found the shadow ring index in one run.

All of these remain in `docs/fblr_dev20_diagnostic.c`. It uses fixed addresses.

## 7. Address map (2020-08 build)

The mod does not use these numbers directly. It finds them via `src/fblr_sigs.h`.

| Address | Meaning | Use |
| --- | --- | --- |
| `0x41F76A` / `0x41F7CE` | `push FrameMove` / `push FrameRender` | imm32 replaced |
| `0x41ECB0` / `0x41E320` | original FrameMove / FrameRender | called by the mod |
| `0x41D316` (imm `0x41D319`) | fullscreen refresh `mov [ecx+0x18], 60` | immediate replaced |
| `0x42FD50` | matrix copy (thiscall, ret 8) | 6-byte detour |
| `0x463370` | matrix multiply (cdecl) | 6-byte detour |
| `0x430260` | `Camera::Update` (thiscall) | called |
| `[0xA44738]` | current camera (size `0x1E8`) | interpolated |
| `[0xA41598]+0` | fps manager frame delta | replaced while rendering |
| `[0xA44724]+0x3A0` | DrawManager render frame counter | replay |
| `[0xA4474C]+0x28` | post-process ping-pong | replay |
| `[[0xA4475C]]+0x2EC/0x2F0/0x2F4` | road reflection ping-pong, current/previous block | replay |
| `[0xA44730]+0x4E48/0x4E4C` | 2D request queue read position / count | replay |
| `[0xA44754]+0x2C8/0x434/0x438` | glare ping-pong, warm-up counter, reset request | replay |
| `[0xA44750]+0x520` | post object ping-pong | replay |
| `0x44CAC0` | text drawer (ECX obj; `+0x140` map, `+0x144` mapsize, `+0x148` offset, `+0x14C` count) | 10-byte detour |
| `0x452A60` | shadow light update (`+0x1840` slots, `+0x1844` index, `+0x1848..0x1854` pointers) | 10-byte detour |
| `0x452C90` / `[0xA44758]` | shadow manager | reference |
| `0x4BCA07` / `[0xA44704]` | HWND store / HWND | 6-byte detour |
| `[0xA41160]` | display mode (0 windowed, 1 borderless) | read |
| `[0xA41078]+0x3C/+0x40/+0x44` | settings: render width, height, FULL_SCREEN | read |

MSVC 2010 `std::wstring` layout: buffer or pointer at `+0`, size at `+0x10`, capacity at `+0x14`. Strings with capacity 7 or less are stored inline.

## 8. Known limits / untested

- Only 240 Hz was tested by the original user. 120/144/360 Hz, windowed mode, VRR, frame rates below 60 fps and online play are untested.
- The text-queue replay handles at most 8 drawer objects, 32 strings per tick and 1024 characters per string.
- Another per-render toggle was seen but left alone: an occlusion-query "issued" flag (`+0x10`, written at `0x459292` / `0x4592C4`), probably for the lens flare. Suspect this first if the lens flare flickers.
- Borderless mode is capped at 1920×1080 by the game. On larger monitors the borderless window is centred.
- The signature resolver follows code that *moved*. Changed function bodies or struct layouts make the affected feature switch off.
