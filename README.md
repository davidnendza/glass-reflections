# Glass Reflections

Windows reflect the world around them instead of a flat two-colour sky gradient: screen-space reflections on
Stormworks glass (`glass.glslf` and `glass_anim.glslf`).

Optional, experimental and off by default: bounce light. Light from lamps, spotlights, tube lights, vehicle lights and
the flashlight bounces off what it hits onto the surroundings. See "Bounce light" under Settings.

An SWML mod (Stormworks Mod Loader) for Stormworks.

## Install

In the SWML launcher, open the **Community** tab, find Glass Reflections and install it, then start the game through
SWML.

Or download `glass_reflections-<version>.zip` from the [releases](https://github.com/davidnendza/glass-reflections/releases),
click **Add Mods...** in the SWML window and pick the zip, then start the game through SWML. The Glass Reflections line
in the SWML window should read "OK - N glass shaders reflecting" once you look at some glass.

- No addon to enable: it works in every save, new or old.
- It only changes what you see on your own screen, so in multiplayer nobody else needs it.
- Your graphics driver needs OpenGL 4.3 or `GL_ARB_explicit_uniform_location` (any recent card has it). If the glass
  shader can't be patched, the mod leaves vanilla glass in place and says so in the SWML window.

## How it works

A shader mod alone can't do this: the game binds no scene or depth texture when it draws glass. So this mod:

1. Hooks `glUseProgram` and `glDeleteProgram` in the GL driver (resolved on the render thread at the first frame).
2. The first time a program is used, reads its shader sources back. If it's vanilla glass, the fragment shader gets
   the reflection march and the program is relinked under the same id. Every original uniform is pinned to its old
   location and its value restored, so the game's cached locations stay valid. Anything that doesn't line up is
   reverted to the original shaders.
3. Remembers the view-space depth texture the ocean pass samples (`texture_depth`).
4. When glass is drawn, copies the colour buffer it's drawing into (the lit scene so far) once per frame, and binds
   that plus the depth texture on the two highest texture units.

5. With bounce light on, the same hook spots the game's sun pass and lamp passes, copies the sun-only light, and once
   the lamps are done inserts its own passes into the lit image: the lit areas are reduced to 128 small lights, every
   half-resolution pixel takes light from them with a screen-space shadow check, the result is smoothed, then added
   times the surface colour. All GL state the passes touch is restored afterwards.

It's screen-space: things off screen, or hidden behind something, reflect the sky instead. Looking straight at a
window, the reflection would show what's behind you, which isn't on screen, so head-on glass mostly shows the sky.

## Settings

Change them in the SWML window's settings for this mod (sections `[glass]` and `[bounce]`). The window saves your
values in `settings.overrides.ini`, which is kept when the mod updates; don't edit `settings.default.ini`, which holds
the shipped defaults and is replaced on every update. `settings.schema.json` gives the SWML window each setting's type,
range and description.

| key | default | |
|---|---|---|
| enabled | 1 | 0 = vanilla glass |
| f0 | 0.04 | how much glass reflects looking straight at it, 0 to 1 (real glass about 0.04, vanilla 0) |
| max_distance | 150 | metres a reflected ray travels (20 to 500) |
| steps | 28 | march steps per pixel (8 to 64) |

On, off, true, false, 1 and 0 all work for `enabled`. Restart the game after changing settings.

### Bounce light (experimental, section `[bounce]`, off by default)

Light from lamps, spotlights, tube lights, vehicle lights and the flashlight bounces off the surfaces it hits onto the
rest of the room. Light from the sun, moon and sky only bounces if `sun` is above 0. In the default mode 1, lit areas on screen are merged into
128 small lights and every pixel takes light from them, with screen-space shadows. Mode 0 is the older version: each
pixel samples lit spots within `radius` around it.

Like the reflections it only knows what's on screen: light from a spot that turns out of view goes away with it.
Bounced light passes through window glass and can leak through thin walls.

It costs about 1 to 1.5 ms of GPU time per frame on a fast card (measured on an RTX 5080 at 3440x1440), more when much
of the screen is lit. If it's too slow, lower `shadows` (or set it to 0), set `blur` to 0, or turn bounce light off.

| key | default | |
|---|---|---|
| enabled | 0 | 1 = bounce light on |
| strength | 12 | how bright the bounced light is (0 to 50) |
| radius | 12 | metres bounced light reaches (0.5 to 30) |
| sun | 0 | how much light from the sun, moon and sky bounces too (0 = only lamps and other lights, 1 = all light) |
| mode | 1 | 1 = lit areas act as small lights, so bounced light spreads across the room (up to `radius`); 0 = older per-pixel version (only near the lit spot) |
| shadows | 6 | shadow steps per light, mode 1 only (0 = off: light passes through walls; up to 16) |
| blur | 1 | smoothing passes that remove grain (0 to 3) |
| samples | 12 | samples per pixel for mode 0 (4 to 32) |

## Conflicts

Any mod that replaces `glass.glslf` / `glass_anim.glslf`: this mod then leaves that glass alone (logged).

Mods that replace the game's lighting shaders can stop bounce light from working, because it finds the light passes
by their vanilla shader code. If the sun shader is replaced, the SWML status line shows "bounce light waiting". If a
lamp shader (omni, spot or tube light) is replaced, those lamps may not bounce, and the status still says "on".

## Building from source

- `src/glass.cpp`: the mod (C++, built against the [SWML](https://github.com/kiVts/swml) SDK 4.9.1 or later).
- `build.bat`: set `SWML_SDK_DIR` to the SDK folder and `VCVARS` to your `vcvars64.bat`; needs CMake and Ninja.
  `build.bat dev` builds a development DLL into `build_dev\` with debug colours (`[glass] debug`), the bounce-only
  view (`[bounce] debug`), live tuning from `live.ini` with GPU timing in the log, and the frame trace
  (`[debug] trace`, Ctrl+Shift+F9); the release build leaves all of these out.
- `tools/package.py`: zips the release build (run `build.bat` first) into `dist/`; `--dev` zips `build_dev\` as
  `-dev.zip`, `--install` also copies it into the local SWML mods folder. `tools/install.ps1 [-Dev]` unpacks a zip
  there.

## Licence

MIT. See [LICENSE](LICENSE).
