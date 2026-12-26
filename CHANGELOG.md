# Changelog

## 0.3.2 (2026-12-26)

- Fixed: bounce light flickered, more so the further you are from the middle of the map. Its light amounts were worked
  out from world positions, which are not exact enough out there; now everything is relative to the camera.
- Fixed: small bright rooms (white walls, ceiling lights) turned plain white. The strength setting is a boost for dark
  places and now fades where there is plenty of bounce light already.

## 0.3.1 (2026-12-22)

- Fixed: with bounce light on, the picture could flash black for one frame every few seconds. One pixel right at the
  camera (depth 0) was enough to spoil the bounce light of the whole screen.
- Fixed: with a camera monitor on, the mod rebuilt its copy of the scene twice per frame and filled its log.

## 0.3.0 (2026-12-19)

- New, experimental, off by default: bounce light (section `[bounce]`). Light from lamps, spotlights, tube lights,
  vehicle lights and the flashlight bounces off what it hits onto the surroundings, with screen-space shadows and
  smoothing. Settings: enabled, strength, radius, sun, mode, shadows, blur, samples.
- The SWML settings window shows readable names for every setting.
- With bounce light on, the status line ends with its state (on, waiting, or off). "disabled in settings" now reads
  "glass reflections off in settings".
- Settings are kept across updates in `settings.overrides.ini` (written by the SWML settings window); don't edit
  `settings.default.ini`, an update replaces it.
- Debug colours (`[glass] debug`) are no longer in the release build; `build.bat dev` builds a development DLL with
  them and other research tools.

## 0.1.5 (2026-12-15)

- SWML Community release: MIT licence, multiplayer = local, server = off.

## 0.1.4 (2026-12-09)

- Settings schema for the SWML settings window.

## 0.1.3 (2026-12-09)

- Rebuilt for Stormworks 1.15.28.
