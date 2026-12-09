FAST BEAT LOOP RACER GT - High refresh rate mod 0.1.0
https://github.com/NekomanmaCc/FBLR-GT_High_fps
=====================================================

What it does
- Game logic (physics, timers, input) always runs 60 times per second, whatever
  your monitor's refresh rate, so the game is no longer 2x/4x fast at 120/240 Hz.
- Rendering runs at your refresh rate (e.g. 240 fps) and interpolates the camera
  and cars between the last two logic steps for smooth motion.
  (HUD, particles and smoke stay at 60 fps.)
- Prevents the flicker of the menu logo, road reflection and building shadows
  that extra frames would otherwise cause.
- Fixes the game's "Borderless Fullscreen" display mode, which keeps a title bar.

Install
Copy these files into the game folder (next to Main.exe):
  dinput8.dll              ... the mod
  FBLR-GT_High_fps.ini     ... settings

Before you play
- Remove any 60 fps cap you set in your GPU driver.
- V-Sync on is recommended.
- Try an offline mode (time attack etc.) first.

Hotkeys
  F10 ... toggle interpolation (for comparison; speed stays correct)
  F9  ... write statistics to the log

Uninstall
Delete dinput8.dll. Main.exe is never modified on disk.

Troubleshooting (FBLR-GT_High_fps.ini)
- Write a log for troubleshooting        -> [Debug] Log=1 (FBLR-GT_High_fps.log)
- Stutter                                -> [Interpolation] Objects=0
- Camera smears on camera cuts           -> lower MinJump / JumpFactor
- Cars not interpolated (look 60 fps)    -> raise MinJump / JumpFactor
- Exclusive fullscreen fails to start    -> [General] FullscreenRefreshRate=-1
- Compare with the flicker fix off       -> [General] RenderScheduleFix=0
- Borderless Fullscreen shows a frame    -> [General] BorderlessFix=1 (default)
- Turn the whole mod off                 -> [General] Enable=0
Please report problems with FBLR-GT_High_fps.log (Log=1) attached:
https://github.com/NekomanmaCc/FBLR-GT_High_fps/issues

Supported version
Steam Main.exe (2020-08 build), with or without the community Japanese patch.
The mod finds the code it needs at startup. If a game update only moves code,
it keeps working. A feature that cannot be found is switched off; if the core
cannot be found the whole mod stays off and the game runs normally. With
Log=1, see the RESOLVE lines in FBLR-GT_High_fps.log.

License
WTFPL (see LICENSE.txt).

Disclaimer
Unofficial fan mod, not affiliated with the developer or publisher. Provided
"as is", without warranty of any kind. The authors take no responsibility for
any damage, data loss, bans or other problems caused by using it. Use at your
own risk.
