# Glass Reflections

Windows reflect the world around them instead of a flat two-colour sky gradient: screen-space reflections on
Stormworks glass (`glass.glslf` and `glass_anim.glslf`).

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

1. Hooks `glUseProgram` in the GL driver (resolved on the render thread at the first frame).
2. The first time a program is used, reads its shader sources back. If it's vanilla glass, the fragment shader gets
   the reflection march and the program is relinked under the same id. Every original uniform is pinned to its old
   location and its value restored, so the game's cached locations stay valid. Anything that doesn't line up is
   reverted to the original shaders.
3. Remembers the view-space depth texture the ocean pass samples (`texture_depth`).
4. When glass is drawn, copies the colour buffer it's drawing into (the lit scene so far) once per frame, and binds
   that plus the depth texture on the two highest texture units.

It's screen-space: things off screen, or hidden behind something, reflect the sky instead. Looking straight at a
window, the reflection would show what's behind you, which isn't on screen, so head-on glass mostly shows the sky.

## Settings

Change them in the SWML window's settings for this mod, or in `settings.default.ini`, section `[glass]`.
`settings.schema.json` gives the SWML window each setting's type, range and description.

| key | default | |
|---|---|---|
| enabled | 1 | 0 = vanilla glass |
| debug | 0 | 1 = GREEN reflection found the scene, BLUE missed (sky), RED depth texture missing |
| f0 | 0.04 | how much glass reflects looking straight at it, 0 to 1 (real glass about 0.04, vanilla 0) |
| max_distance | 150 | metres a reflected ray travels (20 to 500) |
| steps | 28 | march steps per pixel (8 to 64) |

On, off, true, false, 1 and 0 all work for `enabled` and `debug`. Restart the game after changing settings.

## Conflicts

Any mod that replaces `glass.glslf` / `glass_anim.glslf`: this mod then leaves that glass alone (logged).

## Building from source

- `src/glass.cpp`: the mod (C++, built against the [SWML](https://github.com/kiVts/swml) SDK 4.9.1 or later).
- `build.bat`: set `SWML_SDK_DIR` to the SDK folder and `VCVARS` to your `vcvars64.bat`; needs CMake and Ninja.
- `tools/package.py`: builds the release zip in `dist/`.

## Licence

MIT. See [LICENSE](LICENSE).
