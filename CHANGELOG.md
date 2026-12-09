# Changelog

This project follows [Semantic Versioning](https://semver.org/). Before 1.0.0, expect rough edges: only one setup (240 Hz, Windows, Steam build of 2020-08) has been tested in play.

## 0.1.0 — first public release
- Fixed 60 Hz game logic at any refresh rate (no more 2×/4× speed at 120/240 Hz).
- Rendering at the display rate with camera and object interpolation, including at race speed.
- Render-state replay: no flicker of the menu logo, road reflection or building shadows.
- Exclusive fullscreen at the desktop refresh rate (the game forces 60 Hz).
- Fix for the game's "Borderless Fullscreen" mode, which kept the title bar and frame (`BorderlessFix=1`).
- Every game location is found at startup by byte signature, so updates that only move code are still supported. Missing features switch off individually.
- Logging off by default (`[Debug] Log=1` writes `FBLR-GT_High_fps.log`).
- Settings file `FBLR-GT_High_fps.ini`, log `FBLR-GT_High_fps.log` (in the game folder).
- License: WTFPL.
