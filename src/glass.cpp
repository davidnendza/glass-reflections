// Glass Reflections: screen-space reflections on Stormworks glass, plus optional screen-space bounce light.
//
// Vanilla glass.glslf / glass_anim.glslf reflect a two-colour sky gradient. A shader-only mod can't do better: the
// game doesn't bind a scene or depth texture for the glass pass (a shader-only version was tried and had nothing to
// sample). So this mod does it from the GL side:
//
// 1. glUseProgram and glDeleteProgram are hooked (driver entries, resolved on the render thread at the first present).
// 2. The first time a program is used, its shader sources are read back. If it is vanilla glass, the fragment shader
//    gets the reflection march and the program is relinked under the SAME id. The game cached its uniform locations
//    and set some values once, so every original uniform is pinned to its old location (explicit locations) and its
//    value restored; attribute and output locations are re-bound. Any mismatch reverts to the original shaders.
// 3. When the ocean program stops being used, the texture on its texture_depth unit is remembered: that is the
//    g-buffer's view-space z, which the march needs.
// 4. Each time a patched glass program is used: once per frame per target, the colour buffer it's drawing into is
//    blitted to our own texture (the lit scene so far), and that plus the view-z texture are bound on two spare units.
// 5. With [bounce] enabled, the sun and lamp light passes are recognised, and after the last of them extra passes add
//    one bounce of light (see the bounce lighting section).
//
// Everything runs on the render thread. Nothing here touches game memory.
//
// No exe addresses, offsets or byte checks: the only game-specific facts are the shader texts matched below
// (rom/graphics/shaders glass.glslf, glass_anim.glslf, ocean.glslf; for bounce light also the sun, omni/spot/tube
// light and stars shaders, plus light.glslf's log-depth constants) and the uniform/attribute names the game
// registers for those programs. The mod checks the shader texts and names at run time: if a needle is missing or a
// name doesn't line up, that program is left as vanilla glass. The game also has an editor_glass material
// (editor-style vertexPosition_in names); it is not matched here.
#include "hooks.h"
#include "log.h"
#include "present.h"
#include "sdk.h"
#include "sdk_v2.hpp"

#include <windows.h>
#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

// ---- minimal GL ---------------------------------------------------------------------------------------------
using GLenum = unsigned int;
using GLuint = unsigned int;
using GLint = int;
using GLsizei = int;
using GLboolean = unsigned char;
using GLfloat = float;
using GLchar = char;
using GLbitfield = unsigned int;

constexpr GLenum GL_TEXTURE_2D = 0x0DE1, GL_TEXTURE0 = 0x84C0, GL_ACTIVE_TEXTURE = 0x84E0,
                 GL_TEXTURE_BINDING_2D = 0x8069, GL_READ_FRAMEBUFFER = 0x8CA8, GL_DRAW_FRAMEBUFFER = 0x8CA9,
                 GL_READ_FRAMEBUFFER_BINDING = 0x8CAA, GL_DRAW_FRAMEBUFFER_BINDING = 0x8CA6,
                 GL_COLOR_ATTACHMENT0 = 0x8CE0, GL_READ_BUFFER = 0x0C02, GL_DRAW_BUFFER0 = 0x8825,
                 GL_COLOR_BUFFER_BIT = 0x4000, GL_NEAREST = 0x2600, GL_RGBA16F = 0x881A, GL_RGBA = 0x1908,
                 GL_HALF_FLOAT = 0x140B, GL_TEXTURE_MIN_FILTER = 0x2801, GL_TEXTURE_MAG_FILTER = 0x2800,
                 GL_TEXTURE_WRAP_S = 0x2802, GL_TEXTURE_WRAP_T = 0x2803, GL_CLAMP_TO_EDGE = 0x812F,
                 GL_SCISSOR_TEST = 0x0C11, GL_FRAMEBUFFER_COMPLETE = 0x8CD5, GL_VIEWPORT = 0x0BA2,
                 GL_FRAGMENT_SHADER = 0x8B30, GL_VERTEX_SHADER = 0x8B31, GL_SHADER_TYPE = 0x8B4F,
                 GL_COMPILE_STATUS = 0x8B81, GL_LINK_STATUS = 0x8B82, GL_INFO_LOG_LENGTH = 0x8B84,
                 GL_ATTACHED_SHADERS = 0x8B85, GL_ACTIVE_UNIFORMS = 0x8B86, GL_SHADER_SOURCE_LENGTH = 0x8B88,
                 GL_ACTIVE_ATTRIBUTES = 0x8B89, GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS = 0x8B4D,
                 GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE = 0x8CD0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME = 0x8CD1,
                 GL_TEXTURE = 0x1702, GL_NONE = 0;

// uniform types (T_FLOAT is also GL_FLOAT, the pixel data type for glTexImage2D / glReadPixels)
constexpr GLenum T_FLOAT = 0x1406, T_VEC2 = 0x8B50, T_VEC3 = 0x8B51, T_VEC4 = 0x8B52, T_INT = 0x1404,
                 T_IVEC2 = 0x8B53, T_IVEC3 = 0x8B54, T_IVEC4 = 0x8B55, T_BOOL = 0x8B56, T_BVEC2 = 0x8B57,
                 T_BVEC3 = 0x8B58, T_BVEC4 = 0x8B59, T_MAT2 = 0x8B5A, T_MAT3 = 0x8B5B, T_MAT4 = 0x8B5C;

#define GLFN(ret, name, args) using name##_t = ret(WINAPI*) args; name##_t p_##name = nullptr;
GLFN(void, glUseProgram, (GLuint))
GLFN(void, glDeleteProgram, (GLuint))
GLFN(void, glGetIntegerv, (GLenum, GLint*))
GLFN(GLboolean, glIsEnabled, (GLenum))
GLFN(void, glEnable, (GLenum))
GLFN(void, glDisable, (GLenum))
GLFN(void, glBindTexture, (GLenum, GLuint))
GLFN(void, glGenTextures, (GLsizei, GLuint*))
GLFN(void, glTexImage2D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*))
GLFN(void, glTexParameteri, (GLenum, GLenum, GLint))
GLFN(void, glReadBuffer, (GLenum))
GLFN(void, glActiveTexture, (GLenum))
GLFN(void, glGenFramebuffers, (GLsizei, GLuint*))
GLFN(void, glBindFramebuffer, (GLenum, GLuint))
GLFN(void, glFramebufferTexture2D, (GLenum, GLenum, GLenum, GLuint, GLint))
GLFN(GLenum, glCheckFramebufferStatus, (GLenum))
GLFN(void, glGetFramebufferAttachmentParameteriv, (GLenum, GLenum, GLenum, GLint*))
GLFN(void, glBlitFramebuffer, (GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum))
GLFN(void, glGetProgramiv, (GLuint, GLenum, GLint*))
GLFN(void, glGetProgramInfoLog, (GLuint, GLsizei, GLsizei*, GLchar*))
GLFN(void, glGetAttachedShaders, (GLuint, GLsizei, GLsizei*, GLuint*))
GLFN(void, glGetShaderiv, (GLuint, GLenum, GLint*))
GLFN(void, glGetShaderInfoLog, (GLuint, GLsizei, GLsizei*, GLchar*))
GLFN(void, glGetShaderSource, (GLuint, GLsizei, GLsizei*, GLchar*))
GLFN(GLuint, glCreateShader, (GLenum))
GLFN(void, glShaderSource, (GLuint, GLsizei, const GLchar* const*, const GLint*))
GLFN(void, glCompileShader, (GLuint))
GLFN(void, glDeleteShader, (GLuint))
GLFN(void, glAttachShader, (GLuint, GLuint))
GLFN(void, glDetachShader, (GLuint, GLuint))
GLFN(void, glLinkProgram, (GLuint))
GLFN(void, glGetActiveUniform, (GLuint, GLuint, GLsizei, GLsizei*, GLint*, GLenum*, GLchar*))
GLFN(void, glGetActiveAttrib, (GLuint, GLuint, GLsizei, GLsizei*, GLint*, GLenum*, GLchar*))
GLFN(GLint, glGetUniformLocation, (GLuint, const GLchar*))
GLFN(GLint, glGetAttribLocation, (GLuint, const GLchar*))
GLFN(void, glBindAttribLocation, (GLuint, GLuint, const GLchar*))
GLFN(GLint, glGetFragDataLocation, (GLuint, const GLchar*))
GLFN(void, glBindFragDataLocation, (GLuint, GLuint, const GLchar*))
GLFN(void, glGetUniformfv, (GLuint, GLint, GLfloat*))
GLFN(void, glGetUniformiv, (GLuint, GLint, GLint*))
GLFN(void, glUniform1fv, (GLint, GLsizei, const GLfloat*))
GLFN(void, glUniform2fv, (GLint, GLsizei, const GLfloat*))
GLFN(void, glUniform3fv, (GLint, GLsizei, const GLfloat*))
GLFN(void, glUniform4fv, (GLint, GLsizei, const GLfloat*))
GLFN(void, glUniform1iv, (GLint, GLsizei, const GLint*))
GLFN(void, glUniform2iv, (GLint, GLsizei, const GLint*))
GLFN(void, glUniform3iv, (GLint, GLsizei, const GLint*))
GLFN(void, glUniform4iv, (GLint, GLsizei, const GLint*))
GLFN(void, glUniform1i, (GLint, GLint))
GLFN(void, glUniformMatrix2fv, (GLint, GLsizei, GLboolean, const GLfloat*))
GLFN(void, glUniformMatrix3fv, (GLint, GLsizei, GLboolean, const GLfloat*))
GLFN(void, glUniformMatrix4fv, (GLint, GLsizei, GLboolean, const GLfloat*))
// frame trace only (optional: a missing one just isn't traced)
GLFN(void, glDrawArrays, (GLenum, GLint, GLsizei))
GLFN(void, glDrawElements, (GLenum, GLsizei, GLenum, const void*))
GLFN(void, glDrawArraysInstanced, (GLenum, GLint, GLsizei, GLsizei))
GLFN(void, glDrawElementsInstanced, (GLenum, GLsizei, GLenum, const void*, GLsizei))
GLFN(void, glDrawElementsBaseVertex, (GLenum, GLsizei, GLenum, const void*, GLint))
GLFN(void, glDrawRangeElements, (GLenum, GLuint, GLuint, GLsizei, GLenum, const void*))
GLFN(void, glClear, (GLbitfield))
GLFN(void, glCopyTexSubImage2D, (GLenum, GLint, GLint, GLint, GLint, GLint, GLsizei, GLsizei))
GLFN(void, glGetTextureLevelParameteriv, (GLuint, GLint, GLenum, GLint*))
// bounce lighting
GLFN(GLuint, glCreateProgram, ())
GLFN(void, glGenVertexArrays, (GLsizei, GLuint*))
GLFN(void, glBindVertexArray, (GLuint))
GLFN(void, glViewport, (GLint, GLint, GLsizei, GLsizei))
GLFN(void, glGetBooleanv, (GLenum, GLboolean*))
GLFN(void, glColorMask, (GLboolean, GLboolean, GLboolean, GLboolean))
GLFN(void, glDepthMask, (GLboolean))
GLFN(void, glBlendFuncSeparate, (GLenum, GLenum, GLenum, GLenum))
GLFN(void, glBlendEquationSeparate, (GLenum, GLenum))
GLFN(void, glBindSampler, (GLuint, GLuint))
GLFN(void, glUniform1f, (GLint, GLfloat))
GLFN(void, glUniform2f, (GLint, GLfloat, GLfloat))
#undef GLFN

void* gl_proc(const char* name)
{
    using wglGetProcAddress_t = PROC(WINAPI*)(LPCSTR);
    static HMODULE gl = GetModuleHandleW(L"opengl32.dll");
    static auto wgl_get = reinterpret_cast<wglGetProcAddress_t>(GetProcAddress(gl, "wglGetProcAddress"));
    void* p = wgl_get ? reinterpret_cast<void*>(wgl_get(name)) : nullptr;
    if (reinterpret_cast<uintptr_t>(p) <= 3 || reinterpret_cast<intptr_t>(p) == -1)
        p = reinterpret_cast<void*>(GetProcAddress(gl, name));
    return p;
}

bool load_gl()
{
#define LOAD(name)                                                                                                     \
    p_##name = reinterpret_cast<name##_t>(gl_proc(#name));                                                             \
    if (!p_##name) {                                                                                                   \
        swlog("missing GL function %s", #name);                                                                        \
        return false;                                                                                                  \
    }
    LOAD(glUseProgram) LOAD(glDeleteProgram) LOAD(glGetIntegerv) LOAD(glIsEnabled) LOAD(glEnable) LOAD(glDisable)
    LOAD(glBindTexture) LOAD(glGenTextures) LOAD(glTexImage2D) LOAD(glTexParameteri) LOAD(glReadBuffer)
    LOAD(glActiveTexture) LOAD(glGenFramebuffers) LOAD(glBindFramebuffer) LOAD(glFramebufferTexture2D)
    LOAD(glCheckFramebufferStatus) LOAD(glGetFramebufferAttachmentParameteriv) LOAD(glBlitFramebuffer)
    LOAD(glGetProgramiv) LOAD(glGetProgramInfoLog) LOAD(glGetAttachedShaders) LOAD(glGetShaderiv)
    LOAD(glGetShaderInfoLog) LOAD(glGetShaderSource) LOAD(glCreateShader) LOAD(glShaderSource) LOAD(glCompileShader)
    LOAD(glDeleteShader) LOAD(glAttachShader) LOAD(glDetachShader) LOAD(glLinkProgram) LOAD(glGetActiveUniform)
    LOAD(glGetActiveAttrib) LOAD(glGetUniformLocation) LOAD(glGetAttribLocation) LOAD(glBindAttribLocation)
    LOAD(glGetFragDataLocation) LOAD(glBindFragDataLocation) LOAD(glGetUniformfv) LOAD(glGetUniformiv)
    LOAD(glUniform1fv) LOAD(glUniform2fv) LOAD(glUniform3fv) LOAD(glUniform4fv) LOAD(glUniform1iv)
    LOAD(glUniform2iv) LOAD(glUniform3iv) LOAD(glUniform4iv) LOAD(glUniform1i) LOAD(glUniformMatrix2fv)
    LOAD(glUniformMatrix3fv) LOAD(glUniformMatrix4fv)
#undef LOAD
    return true;
}

// Development build (build.bat dev): debug colours, the bounce-only view, live.ini tuning + probe and the frame
// trace. The release build compiles none of it.
#ifndef GLASS_DEV
#define GLASS_DEV 0
#endif

// ---- settings -----------------------------------------------------------------------------------------------
struct Settings {
    bool enabled = true;
    bool debug = false;
    double f0 = 0.04;
    double max_distance = 150.0;
    int steps = 28;
    bool bounce = false;        // [bounce] enabled: light bounces off lit surfaces onto their surroundings
    bool bounce_debug = false;  // show only the bounce light
    double bounce_strength = 12.0, bounce_radius = 12.0, bounce_sun = 0.0;
    int bounce_samples = 12;
    int bounce_mode = 1;        // 1 = screen lights (whole-room reach), 0 = per-pixel disk gather
    int bounce_shadows = 6;     // shadow march steps per light (0 = bounce light passes through everything)
    int bounce_blur = 1;        // blur passes on the half-res bounce light (0 = off)
    double bounce_shadow_min = 0.05; // lights giving a pixel less than this share of its bounce light skip the march (the strongest is always marched)
    bool trace = false; // [debug] trace (dev build): Ctrl+Shift+F9 records every pass of the next frames
    int trace_frames = 2;
} g_cfg;

// ---- the reflection code spliced into vanilla glass ----------------------------------------------------------
// Inserted after sky_color(). Same logic as the earlier shader-only attempt, with the textures renamed so they can't
// collide with a game uniform.
const char* kBlock = R"GLSL(
// ---- Glass Reflections (SWML mod) ----
uniform mat4 mat_view_proj;            // same uniform the vertex stage uses
uniform sampler2D gr_scene_color;      // lit scene so far, copied by the mod
uniform sampler2D gr_view_z;           // g-buffer view-space z (negative forward), the ocean pass's texture_depth

vec2 gr_to_pixel(vec4 clip) { return (clip.xy / clip.w * 0.5 + 0.5) * screen_size; }
float gr_scene_z(vec2 px) { return texelFetch(gr_view_z, ivec2(px), 0).r; }

// rgb = scene colour at the hit, a = how much to trust it. status: 0 missed, 1 hit, 2 depth looks wrong/absent.
vec4 glass_ssr(vec3 origin, vec3 dir, float dist_to_cam, out int status)
{
    status = 0;
    float own_z = -(mat_view_proj * vec4(origin, 1.0)).w;
    float here = gr_scene_z(gl_FragCoord.xy);
    if(here > 0.001 || (here < -0.001 && here > own_z + 0.05 + 0.02 * abs(own_z)))
    {
        status = 2;
        return vec4(0.0);
    }

    float step_len = max(0.10, dist_to_cam * 0.015);
    float prev_t = 0.05;
    float t = prev_t + step_len * (0.75 + 0.25 * rand(gl_FragCoord.xy));

    for(int i = 0; i < GR_STEPS; i++)
    {
        if(t > GR_MAX_DIST) break;
        vec4 clip = mat_view_proj * vec4(origin + dir * t, 1.0);
        if(clip.w < 0.1) break;
        vec2 px = gr_to_pixel(clip);
        if(any(lessThan(px, vec2(0.0))) || any(greaterThanEqual(px, screen_size))) break;

        float d = gr_scene_z(px) + clip.w;   // > 0: scene surface is in front of the ray point
        if(d > 0.0 && d < GR_THICKNESS + step_len)
        {
            float a = prev_t;
            float b = t;
            for(int j = 0; j < 5; j++)
            {
                float m = (a + b) * 0.5;
                vec4 c = mat_view_proj * vec4(origin + dir * m, 1.0);
                if(gr_scene_z(gr_to_pixel(c)) + c.w > 0.0) b = m; else a = m;
            }
            // After refining, the ray must actually touch the surface. If the scene is still far in front of it,
            // the ray passed BEHIND an object (a depth edge): that is not a reflection of it, keep marching.
            // Accepting those is what smeared hull edges into long streaks.
            vec4 hc = mat_view_proj * vec4(origin + dir * b, 1.0);
            px = clamp(gr_to_pixel(hc), vec2(0.0), screen_size - 1.0);
            float dh = gr_scene_z(px) + hc.w;
            float thick = GR_THICKNESS + 0.01 * hc.w;
            if(dh < thick)
            {
                vec2 edge = min(px, screen_size - px) / (screen_size * 0.08);
                float fade = clamp(min(edge.x, edge.y), 0.0, 1.0)
                           * (1.0 - smoothstep(GR_MAX_DIST * 0.6, GR_MAX_DIST, b))
                           * (1.0 - smoothstep(thick * 0.5, thick, dh));
                status = 1;
                return vec4(texelFetch(gr_scene_color, ivec2(px), 0).rgb, fade);
            }
        }
        prev_t = t;
        t += step_len;
        step_len *= 1.12;
    }
    return vec4(0.0);
}
// ---- end Glass Reflections ----
)GLSL";

const char* kSkyFnEnd = "    return mix(sky_color_down, sky_color_up, angle_factor).rgb;\n}\n";
const char* kFresnelOld = "\treflection_factor = pow(1.0 - reflection_factor, 5.0);\n";
const char* kFresnelNew = "\treflection_factor = GR_F0 + (1.0 - GR_F0) * pow(1.0 - reflection_factor, 5.0);\n";
const char* kReflect = "    vec3 reflection = sky_color(reflected_dir);\n"
                       "    int gr_status;\n"
                       "    vec4 gr_hit = glass_ssr(vertex_world_position_out, reflected_dir, distance_to_fragment, gr_status);\n"
                       "    reflection = mix(reflection, gr_hit.rgb, gr_hit.a);\n";
const char* kSurfOld[] = {
    "\tvec4 surface_color = vec4((override_color.rgb * override_color.a) + (sky_color(reflected_dir) * reflection_factor), override_color.a);\n",
    "    vec4 surface_color = vec4((sky_color(reflected_dir) * reflection_factor), vertex_color_out.a);\n"};
const char* kSurfNew[] = {
    "\tvec4 surface_color = vec4((override_color.rgb * override_color.a) + (reflection * reflection_factor), override_color.a);\n",
    "    vec4 surface_color = vec4((reflection * reflection_factor), vertex_color_out.a);\n"};
const char* kDebug = "#if GR_DEBUG == 1\n"
                     // the 1e-4 keeps the normal output (and so every uniform it uses) alive in the compiled shader
                     "    color_out = vec4((gr_status == 2 ? vec3(2, 0, 0) : (gr_status == 1 ? vec3(0, 2, 0) * max(gr_hit.a, 0.2) : vec3(0, 0, 2))) + color_out.rgb * 1e-4, 0.0);\n"
                     "#endif\n";

bool replace_once(std::string& s, const std::string& from, const std::string& to)
{
    size_t at = s.find(from);
    if (at == std::string::npos || s.find(from, at + 1) != std::string::npos) return false;
    s.replace(at, from.size(), to);
    return true;
}

std::string strip_cr(std::string s)
{
    s.erase(std::remove(s.begin(), s.end(), '\r'), s.end());
    return s;
}

bool is_glass_fragment(const std::string& f)
{
    return f.find("sky_color_down") != std::string::npos && f.find(kFresnelOld) != std::string::npos &&
           f.find("out vec4 color_out;") != std::string::npos;
}

bool is_ocean_fragment(const std::string& f)
{
    return f.find("ENABLE_REFLECTION") != std::string::npos &&
           f.find("texture_wave_height_scale") != std::string::npos &&
           f.find("uniform sampler2D texture_depth;") != std::string::npos;
}

// Vanilla glass fragment -> glass with reflections. Empty string if the text isn't the vanilla shape.
std::string patch_glass(std::string f)
{
    char defs[256];
    snprintf(defs, sizeof defs, "#define GR_F0 %.4f\n#define GR_STEPS %d\n#define GR_MAX_DIST %.1f\n#define GR_THICKNESS 0.6\n#define GR_DEBUG %d\n",
             g_cfg.f0, g_cfg.steps, g_cfg.max_distance, g_cfg.debug ? 1 : 0);
    if (!replace_once(f, kSkyFnEnd, std::string(kSkyFnEnd) + defs + kBlock)) return {};
    if (!replace_once(f, kFresnelOld, kFresnelNew)) return {};
    bool surf = false;
    for (int i = 0; i < 2 && !surf; ++i)
        surf = replace_once(f, kSurfOld[i], std::string(kReflect) + kSurfNew[i]);
    if (!surf) return {};
    size_t end = f.find_last_of('}');
    if (end == std::string::npos) return {};
    f.insert(end, kDebug);
    return f;
}

// Pin uniforms to explicit locations: "uniform <type> <name>[n];" lines whose name is in `loc` get
// "layout(location = L)". Also enables the extension right after #version.
std::string pin_locations(const std::string& src, const std::unordered_map<std::string, GLint>& loc)
{
    std::string out;
    out.reserve(src.size() + 2048);
    size_t pos = 0;
    bool ext_done = false;
    while (pos < src.size()) {
        size_t nl = src.find('\n', pos);
        std::string line = src.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
        pos = nl == std::string::npos ? src.size() : nl + 1;

        size_t first = line.find_first_not_of(" \t");
        std::string t = first == std::string::npos ? std::string() : line.substr(first);
        if (t.rfind("uniform ", 0) == 0 && t.find(',') == std::string::npos && t.find('{') == std::string::npos) {
            size_t semi = t.find(';');
            if (semi != std::string::npos) {
                std::string decl = t.substr(0, semi);
                size_t br = decl.find('[');
                if (br != std::string::npos) decl = decl.substr(0, br);
                while (!decl.empty() && (decl.back() == ' ' || decl.back() == '\t')) decl.pop_back();
                size_t sp = decl.find_last_of(" \t");
                std::string name = sp == std::string::npos ? std::string() : decl.substr(sp + 1);
                auto it = loc.find(name);
                if (it != loc.end()) line = "layout(location = " + std::to_string(it->second) + ") " + t;
            }
        }
        out += line;
        out += '\n';
        if (!ext_done && t.rfind("#version", 0) == 0) {
            out += "#extension GL_ARB_explicit_uniform_location : require\n";
            ext_done = true;
        }
    }
    if (!ext_done) out = "#extension GL_ARB_explicit_uniform_location : require\n" + out;
    return out;
}

// ---- program bookkeeping ------------------------------------------------------------------------------------
enum class Kind { Other, Glass, GlassFailed, Ocean, SunLight, LocalLight, Stars };
struct Prog {
    Kind kind = Kind::Other;
    GLint loc_gnormal = -1, loc_gcolor = -1, loc_gdepth = -1, loc_inv = -1; // sun light pass (bounce lighting)
    GLint loc_ocean_depth = -1; // ocean: texture_depth sampler uniform
    GLint loc_scene = -1, loc_viewz = -1; // patched glass
};
std::unordered_map<GLuint, Prog> g_progs;

struct UniformValue {
    std::string name; // element name ("a[2]" for arrays)
    GLenum type;
    GLint location;
    float f[16];
    GLint i[4];
};

int components(GLenum t, bool& is_float, bool& is_matrix)
{
    is_float = false;
    is_matrix = false;
    switch (t) {
    case T_FLOAT: is_float = true; return 1;
    case T_VEC2: is_float = true; return 2;
    case T_VEC3: is_float = true; return 3;
    case T_VEC4: is_float = true; return 4;
    case T_MAT2: is_float = is_matrix = true; return 4;
    case T_MAT3: is_float = is_matrix = true; return 9;
    case T_MAT4: is_float = is_matrix = true; return 16;
    case T_INT: case T_BOOL: return 1;
    case T_IVEC2: case T_BVEC2: return 2;
    case T_IVEC3: case T_BVEC3: return 3;
    case T_IVEC4: case T_BVEC4: return 4;
    default:
        // Samplers of every kind (0x8B5D..0x8B64, 0x8DC0..0x8DD8, shadow/array/int variants) are one int.
        if ((t >= 0x8B5D && t <= 0x8B64) || (t >= 0x8DC0 && t <= 0x8DD8) || (t >= 0x9108 && t <= 0x910D)) return 1;
        return 0; // unsigned, non-square matrices, double...: not handled
    }
}

bool save_uniforms(GLuint p, std::vector<UniformValue>& out)
{
    GLint n = 0;
    p_glGetProgramiv(p, GL_ACTIVE_UNIFORMS, &n);
    for (GLint u = 0; u < n; ++u) {
        char name[256];
        GLsizei len = 0;
        GLint size = 0;
        GLenum type = 0;
        p_glGetActiveUniform(p, GLuint(u), sizeof name, &len, &size, &type, name);
        std::string base(name, len);
        if (base.rfind("gl_", 0) == 0) continue;
        bool is_float, is_matrix;
        if (!components(type, is_float, is_matrix)) {
            swlog("uniform %s has a type this mod can't carry over (0x%x)", base.c_str(), type);
            return false;
        }
        bool arr = base.size() > 3 && base.compare(base.size() - 3, 3, "[0]") == 0;
        if (arr) base.resize(base.size() - 3);
        for (GLint e = 0; e < size; ++e) {
            UniformValue v{};
            v.name = arr || size > 1 ? base + "[" + std::to_string(e) + "]" : base;
            v.type = type;
            v.location = p_glGetUniformLocation(p, v.name.c_str());
            if (v.location < 0) continue;
            if (is_float) p_glGetUniformfv(p, v.location, v.f);
            else p_glGetUniformiv(p, v.location, v.i);
            out.push_back(v);
        }
    }
    return true;
}

void restore_uniforms(const std::vector<UniformValue>& vals) // program must be current
{
    for (const auto& v : vals) {
        bool is_float, is_matrix;
        int c = components(v.type, is_float, is_matrix);
        if (is_matrix) {
            if (c == 4) p_glUniformMatrix2fv(v.location, 1, 0, v.f);
            else if (c == 9) p_glUniformMatrix3fv(v.location, 1, 0, v.f);
            else p_glUniformMatrix4fv(v.location, 1, 0, v.f);
        } else if (is_float) {
            if (c == 1) p_glUniform1fv(v.location, 1, v.f);
            else if (c == 2) p_glUniform2fv(v.location, 1, v.f);
            else if (c == 3) p_glUniform3fv(v.location, 1, v.f);
            else p_glUniform4fv(v.location, 1, v.f);
        } else {
            if (c == 1) p_glUniform1iv(v.location, 1, v.i);
            else if (c == 2) p_glUniform2iv(v.location, 1, v.i);
            else if (c == 3) p_glUniform3iv(v.location, 1, v.i);
            else p_glUniform4iv(v.location, 1, v.i);
        }
    }
}

std::string shader_source(GLuint s)
{
    GLint len = 0;
    p_glGetShaderiv(s, GL_SHADER_SOURCE_LENGTH, &len);
    if (len <= 1) return {};
    std::string src(size_t(len), '\0');
    GLsizei got = 0;
    p_glGetShaderSource(s, len, &got, src.data());
    src.resize(size_t(got));
    return strip_cr(src);
}

GLuint compile(GLenum type, const std::string& src)
{
    GLuint s = p_glCreateShader(type);
    const char* text = src.c_str();
    p_glShaderSource(s, 1, &text, nullptr);
    p_glCompileShader(s);
    GLint ok = 0;
    p_glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2048] = {};
        p_glGetShaderInfoLog(s, sizeof log - 1, nullptr, log);
        swlog("%s shader didn't compile: %s", type == GL_FRAGMENT_SHADER ? "fragment" : "vertex", log);
        p_glDeleteShader(s);
        return 0;
    }
    return s;
}

int g_units = 0;          // GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS
int g_patched = 0, g_failed = 0;

// Called with p current (right after the real glUseProgram). Decides what p is, patching it if it's glass.
Prog classify(GLuint p)
{
    Prog info;
    GLint count = 0;
    p_glGetProgramiv(p, GL_ATTACHED_SHADERS, &count);
    if (count < 2 || count > 4) return info;
    GLuint shaders[4] = {};
    p_glGetAttachedShaders(p, 4, &count, shaders);
    GLuint vs = 0, fs = 0;
    for (GLint k = 0; k < count; ++k) {
        GLint type = 0;
        p_glGetShaderiv(shaders[k], GL_SHADER_TYPE, &type);
        if (type == GLint(GL_VERTEX_SHADER)) vs = shaders[k];
        else if (type == GLint(GL_FRAGMENT_SHADER)) fs = shaders[k];
        else return info; // geometry/tess: not ours
    }
    if (!vs || !fs) return info;
    std::string fsrc = shader_source(fs);
    if (fsrc.empty()) return info;

    // Light passes, for the bounce lighting (see the bounce section). Checked before glass; never patched.
    if (fsrc.find("texture_shadow_main_light0") != std::string::npos && fsrc.find("sun_light_direction") != std::string::npos &&
        fsrc.find("uniform sampler2D gnormal;") != std::string::npos) {
        info.kind = Kind::SunLight;
        info.loc_gnormal = p_glGetUniformLocation(p, "gnormal");
        info.loc_gcolor = p_glGetUniformLocation(p, "gcolor");
        info.loc_gdepth = p_glGetUniformLocation(p, "gdepth");
        info.loc_inv = p_glGetUniformLocation(p, "mat_view_proj_inverse");
        swlog("sun light program %u found (gnormal %d, gcolor %d, gdepth %d, inverse %d)", p, info.loc_gnormal,
              info.loc_gcolor, info.loc_gdepth, info.loc_inv);
        return info;
    }
    if (fsrc.find("uniform sampler2D gnormal;") != std::string::npos && fsrc.find("light_") != std::string::npos &&
        fsrc.find("out vec4 color_out;") != std::string::npos && fsrc.find("sky_color_down") == std::string::npos &&
        fsrc.find("atmosphere_radius_inner_outer") == std::string::npos) { // atmosphere.glslf also reads gnormal + light_dir
        info.kind = Kind::LocalLight; // omni, tube, spot, heatmap lights: all read the g-buffer normals
        return info;
    }
    if (fsrc.find("vertex_height_above_camera") != std::string::npos && fsrc.find("blink_factor") != std::string::npos) {
        info.kind = Kind::Stars;
        return info;
    }
    if (is_ocean_fragment(fsrc)) {
        info.kind = Kind::Ocean;
        info.loc_ocean_depth = p_glGetUniformLocation(p, "texture_depth");
        swlog("ocean program %u found (texture_depth at location %d)", p, info.loc_ocean_depth);
        return info;
    }
    if (!g_cfg.enabled || !is_glass_fragment(fsrc)) return info;

    info.kind = Kind::GlassFailed;
    ++g_failed;
    std::string patched = patch_glass(fsrc);
    if (patched.empty()) {
        swlog("glass program %u: the fragment shader isn't vanilla glass (another mod?), left alone", p);
        return info;
    }

    // What the game relies on: uniform locations + values, attribute locations, the output location.
    std::vector<UniformValue> vals;
    if (!save_uniforms(p, vals)) return info;
    std::unordered_map<std::string, GLint> loc;
    for (const auto& v : vals) {
        size_t br = v.name.find('[');
        std::string base = br == std::string::npos ? v.name : v.name.substr(0, br);
        bool first_elem = br == std::string::npos || v.name.compare(br, 3, "[0]") == 0;
        if (first_elem) loc[base] = v.location;
    }
    // Our two samplers get fixed slots above every location the game knows, so a game write can never land on them.
    GLint max_loc = -1;
    for (const auto& v : vals) max_loc = std::max(max_loc, v.location);
    loc["gr_scene_color"] = max_loc + 1;
    loc["gr_view_z"] = max_loc + 2;
    struct Attr { std::string name; GLint location; };
    std::vector<Attr> attrs;
    GLint na = 0;
    p_glGetProgramiv(p, GL_ACTIVE_ATTRIBUTES, &na);
    for (GLint a = 0; a < na; ++a) {
        char name[256];
        GLsizei len = 0;
        GLint size = 0;
        GLenum type = 0;
        p_glGetActiveAttrib(p, GLuint(a), sizeof name, &len, &size, &type, name);
        std::string s(name, len);
        if (s.rfind("gl_", 0) == 0) continue;
        attrs.push_back({s, p_glGetAttribLocation(p, s.c_str())});
    }
    GLint out_loc = p_glGetFragDataLocation(p, "color_out");

    GLuint nvs = compile(GL_VERTEX_SHADER, pin_locations(shader_source(vs), loc));
    GLuint nfs = nvs ? compile(GL_FRAGMENT_SHADER, pin_locations(patched, loc)) : 0;
    if (!nfs) {
        if (nvs) p_glDeleteShader(nvs);
        return info;
    }

    auto relink = [&](GLuint a, GLuint b, GLuint old_a, GLuint old_b) {
        p_glDetachShader(p, old_a);
        p_glDetachShader(p, old_b);
        p_glAttachShader(p, a);
        p_glAttachShader(p, b);
        for (const auto& at : attrs)
            if (at.location >= 0) p_glBindAttribLocation(p, GLuint(at.location), at.name.c_str());
        if (out_loc >= 0) p_glBindFragDataLocation(p, GLuint(out_loc), "color_out");
        p_glLinkProgram(p);
        GLint ok = 0;
        p_glGetProgramiv(p, GL_LINK_STATUS, &ok);
        return ok != 0;
    };

    bool good = relink(nvs, nfs, vs, fs);
    std::vector<UniformValue> still; // uniforms the new program still has
    if (!good) {
        char log[2048] = {};
        p_glGetProgramInfoLog(p, sizeof log - 1, nullptr, log);
        swlog("glass program %u: relink failed: %s", p, log);
    } else {
        for (const auto& v : vals) {
            GLint now = p_glGetUniformLocation(p, v.name.c_str());
            if (now == -1) {
                // Optimised out of the new program (nothing uses it any more). The game's writes to its old slot
                // are ignored, and nothing else can sit there: everything else is pinned, ours are above max_loc.
                swlog("glass program %u: uniform %s no longer used (was %d)", p, v.name.c_str(), v.location);
                continue;
            }
            still.push_back(v);
            if (now != v.location) {
                swlog("glass program %u: uniform %s moved %d -> %d, reverting", p, v.name.c_str(), v.location, now);
                good = false;
                break;
            }
        }
        for (const auto& at : attrs)
            if (good && p_glGetAttribLocation(p, at.name.c_str()) != at.location) {
                swlog("glass program %u: attribute %s moved, reverting", p, at.name.c_str());
                good = false;
            }
    }
    if (!good) {
        if (!relink(vs, fs, nvs, nfs)) swlog("glass program %u: relinking the ORIGINAL shaders failed too", p);
        restore_uniforms(vals);
        p_glDeleteShader(nvs);
        p_glDeleteShader(nfs);
        return info;
    }
    restore_uniforms(still);
    // The new shader objects are owned by the program now; flag them for deletion with it. The originals stay
    // alive (other programs may share them).
    p_glDeleteShader(nvs);
    p_glDeleteShader(nfs);

    info.kind = Kind::Glass;
    info.loc_scene = p_glGetUniformLocation(p, "gr_scene_color");
    info.loc_viewz = p_glGetUniformLocation(p, "gr_view_z");
    if (info.loc_scene >= 0) p_glUniform1i(info.loc_scene, g_units - 2);
    if (info.loc_viewz >= 0) p_glUniform1i(info.loc_viewz, g_units - 1);
    --g_failed;
    ++g_patched;
    swlog("glass program %u patched (%zu uniforms carried over, scene loc %d, view-z loc %d)", p, vals.size(),
          info.loc_scene, info.loc_viewz);
    return info;
}

// ---- per-frame state ----------------------------------------------------------------------------------------
DWORD g_render_thread = 0;
uint64_t g_frame = 0;
GLuint g_prev_program = 0;
GLuint g_view_z_tex = 0;          // captured from the ocean pass
GLuint g_scene_tex = 0, g_scene_fbo = 0; // the scene copy in use: one of g_scene_slots
// One scene copy per view size: a camera monitor draws glass at its own size in the same frame as the main view, and
// a single target would be reallocated twice every frame.
struct SceneSlot {
    GLuint tex = 0, fbo = 0;
    int w = 0, h = 0;
    uint64_t last_use = 0;
} g_scene_slots[4];
uint64_t g_scene_use = 0;
uint64_t g_copied_frame = ~0ull;
GLint g_copied_fbo = -1;
bool g_feedback_logged = false;
uint64_t g_glass_uses = 0, g_calls = 0;

bool ensure_scene_target(int w, int h)
{
    SceneSlot* slot = &g_scene_slots[0];
    for (auto& c : g_scene_slots) {
        if (c.tex && c.w == w && c.h == h) {
            c.last_use = ++g_scene_use;
            g_scene_tex = c.tex;
            g_scene_fbo = c.fbo;
            return true;
        }
        if (c.last_use < slot->last_use) slot = &c; // free, or the one unused the longest
    }
    GLint active = 0, bound = 0, draw = 0;
    p_glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
    p_glActiveTexture(GL_TEXTURE0 + GLenum(g_units - 2));
    p_glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
    if (!slot->tex) p_glGenTextures(1, &slot->tex);
    p_glBindTexture(GL_TEXTURE_2D, slot->tex);
    p_glTexImage2D(GL_TEXTURE_2D, 0, GLint(GL_RGBA16F), w, h, 0, GL_RGBA, GL_HALF_FLOAT, nullptr);
    p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    p_glBindTexture(GL_TEXTURE_2D, GLuint(bound));
    p_glActiveTexture(GLenum(active));

    p_glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
    if (!slot->fbo) p_glGenFramebuffers(1, &slot->fbo);
    p_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, slot->fbo);
    p_glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, slot->tex, 0);
    GLenum st = p_glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER);
    p_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, GLuint(draw));
    slot->w = slot->h = 0;
    if (st != GL_FRAMEBUFFER_COMPLETE) {
        swlog("scene copy target incomplete (0x%x)", st);
        return false;
    }
    slot->w = w;
    slot->h = h;
    slot->last_use = ++g_scene_use;
    g_scene_tex = slot->tex;
    g_scene_fbo = slot->fbo;
    swlog("scene copy target %dx%d", w, h);
    return true;
}

// True if `tex` is attached as a colour target of the current draw framebuffer (sampling it would be a feedback loop).
bool attached_to_draw_fbo(GLint draw_fbo, GLuint tex)
{
    if (draw_fbo == 0 || tex == 0) return false;
    for (int k = 0; k < 8; ++k) {
        GLint type = 0, name = 0;
        p_glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + GLenum(k),
                                                GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &type);
        if (type != GLint(GL_TEXTURE)) continue;
        p_glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + GLenum(k),
                                                GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &name);
        if (GLuint(name) == tex) return true;
    }
    return false;
}

void prepare_glass_draw()
{
    ++g_glass_uses;
    GLint draw = 0;
    p_glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);

    GLuint view_z = g_view_z_tex;
    if (attached_to_draw_fbo(draw, view_z)) {
        if (!g_feedback_logged) swlog("view-z texture is a target of the glass pass; reflections off for that pass");
        g_feedback_logged = true;
        view_z = 0;
    }

    if (g_copied_frame != g_frame || g_copied_fbo != draw) {
        GLint vp[4] = {};
        p_glGetIntegerv(GL_VIEWPORT, vp);
        int w = vp[0] + vp[2], h = vp[1] + vp[3];
        if (w > 0 && h > 0 && ensure_scene_target(w, h)) {
            GLint read = 0, read_buf_of_read = 0, read_buf_of_draw = 0, draw_buf0 = 0;
            p_glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
            p_glGetIntegerv(GL_READ_BUFFER, &read_buf_of_read);
            p_glGetIntegerv(GL_DRAW_BUFFER0, &draw_buf0);
            GLboolean scissor = p_glIsEnabled(GL_SCISSOR_TEST);
            if (scissor) p_glDisable(GL_SCISSOR_TEST);

            p_glBindFramebuffer(GL_READ_FRAMEBUFFER, GLuint(draw));
            p_glGetIntegerv(GL_READ_BUFFER, &read_buf_of_draw);
            if (draw_buf0 != GLint(GL_NONE)) p_glReadBuffer(GLenum(draw_buf0));
            p_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g_scene_fbo);
            p_glBlitFramebuffer(0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);

            p_glReadBuffer(GLenum(read_buf_of_draw));
            p_glBindFramebuffer(GL_READ_FRAMEBUFFER, GLuint(read));
            if (read != draw) p_glReadBuffer(GLenum(read_buf_of_read));
            p_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, GLuint(draw));
            if (scissor) p_glEnable(GL_SCISSOR_TEST);
        }
        g_copied_frame = g_frame;
        g_copied_fbo = draw;
    }

    GLint active = 0;
    p_glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
    p_glActiveTexture(GL_TEXTURE0 + GLenum(g_units - 2));
    p_glBindTexture(GL_TEXTURE_2D, g_scene_tex);
    p_glActiveTexture(GL_TEXTURE0 + GLenum(g_units - 1));
    p_glBindTexture(GL_TEXTURE_2D, view_z);
    p_glActiveTexture(GLenum(active));
}

// The ocean program's textures are bound after glUseProgram, so read them when the game moves on to another program.
void capture_from_ocean(const Prog& ocean, GLuint ocean_id)
{
    if (ocean.loc_ocean_depth < 0) return;
    GLint unit = -1;
    p_glGetUniformiv(ocean_id, ocean.loc_ocean_depth, &unit);
    if (unit < 0 || unit >= g_units) return;
    GLint active = 0, tex = 0;
    p_glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
    p_glActiveTexture(GL_TEXTURE0 + GLenum(unit));
    p_glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex);
    p_glActiveTexture(GLenum(active));
    if (GLuint(tex) != g_view_z_tex) {
        // every view has its own, so with a camera monitor on this changes twice a frame: log only the first few
        static int logged = 0;
        if (logged < 8) {
            ++logged;
            swlog("view-z texture %u (ocean unit %d)", GLuint(tex), unit);
        }
        g_view_z_tex = GLuint(tex);
    }
}

void use_original(GLuint p); // the real glUseProgram (defined after the hook)
// ---- bounce lighting ----------------------------------------------------------------------------------------
// One bounce of light, screen-space. Frame order (measured with the development build's frame trace): the sun
// pass (light.glslf, full screen) lights the g-buffer into the lit HDR target, then stars, then the omni/tube/spot
// light volumes add into the same target, then forward passes (additive, ocean, glass...) follow. So the moment the
// game switches to a program that is none of those, the lit target holds all direct light on opaque surfaces.
// There, the mod inserts its passes:
//   mode 1 (default): blocks (1/8 res: flux, flux-weighted position and normal per 8x8 pixels) -> tiles (16x8 = 128
//     lights) -> lights (half res: every pixel takes light from every tile within `radius`, with a screen-space
//     shadow march for the strong ones).
//   mode 0: gather (half res): for each pixel, sample lit pixels in a disk of `radius` metres around it, treat each as
//     a small light patch (cosines at both ends, 1/d^2, a short screen-space occlusion march), sum the irradiance.
//   both: blur (depth-aware, `blur` passes), then apply (full res, additive): depth-aware 4x4 upsample, times the
//     pixel's albedo (gcolor), times strength.
// The sun pass's own lit result is copied when it ends, so `sun` decides how much sun, moon and sky light also
// bounces (0 = only lamps and other lights). Everything is screen-space: light from off-screen surfaces is missing
// and thin walls can leak.
const char* kBounceCommon = R"GLSL(#version 330 core
const float GB_NEAR = 0.025, GB_FAR = 20100.0, GB_C = 0.01;
const float GB_BOOST_LIMIT = 0.25;   // most light the boost (strength above 1) may add, in the lit target's units
const float GB_FC = log2(GB_FAR * GB_C + 1.0);
float gb_lin(float d) { return (exp2(d * GB_FC) - 1.0) / GB_C; }  // log depth -> view depth (m), as light.glslf
// A depth that can be turned into a position. A surface touching the near plane has depth 0: gb_delin would divide by
// zero, and one NaN position in a tile light reaches every pixel on screen. Written so that NaN gives false.
bool gb_depth_ok(float d) { return d < 0.9999 && gb_lin(d) > 0.5 * GB_NEAR; }
float gb_delin(float z) { return ((GB_FAR + GB_NEAR - 2.0 * GB_NEAR * GB_FAR / z) / (GB_FAR - GB_NEAR)) * 0.5 + 0.5; }
)GLSL";

const char* kBounceGather = R"GLSL(
out vec4 o;
uniform sampler2D gb_normal;
uniform sampler2D gb_depth;
uniform sampler2D gb_lit;
uniform sampler2D gb_lit_sun;
uniform mat4 gb_inv;
uniform vec2 gb_screen;
uniform float gb_radius;
uniform float gb_sun;
uniform int gb_have_sun;

vec3 gb_wpos(vec2 uv, float z)
{
    vec4 p = gb_inv * (vec4(uv, gb_delin(z), 1.0) * 2.0 - 1.0);
    return p.xyz / p.w;
}

void main()
{
    ivec2 hp = ivec2(gl_FragCoord.xy);
    ivec2 fp = min(hp * 2, ivec2(gb_screen) - 1);
    float d = texelFetch(gb_depth, fp, 0).r;
    if(!gb_depth_ok(d)) { o = vec4(0.0, 0.0, 0.0, -1.0); return; }
    float z = gb_lin(d);
    vec3 N = texelFetch(gb_normal, fp, 0).xyz;
    float nn = dot(N, N);
    if(!(nn > 1e-6 && nn < 1e6)) { o = vec4(0.0, 0.0, 0.0, z); return; }
    N *= inversesqrt(nn);
    vec2 uv = (vec2(fp) + 0.5) / gb_screen;
    vec3 P = gb_wpos(uv, z);
    float ppm = 1.0 / max(length(gb_wpos(uv + vec2(0.0, 1.0 / gb_screen.y), z) - P), 1e-5); // pixels per metre here
    float rpx = clamp(gb_radius * ppm, 3.0, gb_screen.y * 0.2);
    float rw = rpx / ppm;
    float area = 3.14159265 * rw * rw / float(GB_SAMPLES);

    float rot = float((hp.x & 3) + 4 * (hp.y & 3)) * (6.2831853 / 16.0);
    vec3 E = vec3(0.0);
    for(int i = 0; i < GB_SAMPLES; i++)
    {
        float a = rot + float(i) * 2.39996323;
        vec2 sp = vec2(fp) + 0.5 + vec2(cos(a), sin(a)) * rpx * sqrt((float(i) + 0.5) / float(GB_SAMPLES));
        if(any(lessThan(sp, vec2(0.0))) || any(greaterThanEqual(sp, gb_screen))) continue;
        ivec2 si = ivec2(sp);
        float sd = texelFetch(gb_depth, si, 0).r;
        if(!gb_depth_ok(sd)) continue;
        float sz = gb_lin(sd);
        vec3 Ns = texelFetch(gb_normal, si, 0).xyz;
        float ns = dot(Ns, Ns);
        if(!(ns > 1e-6 && ns < 1e6)) continue;
        Ns *= inversesqrt(ns);
        vec3 dv = gb_wpos((vec2(si) + 0.5) / gb_screen, sz) - P;
        float d2 = dot(dv, dv);
        if(d2 < 1e-4) continue;
        vec3 dir = dv * inversesqrt(d2);
        float cr = dot(N, dir);
        float cs = -dot(Ns, dir);
        if(cr <= 0.0 || cs <= 0.0) continue;
        vec3 L = texelFetch(gb_lit, si, 0).rgb;
        if(gb_have_sun == 1) L -= (1.0 - gb_sun) * texelFetch(gb_lit_sun, si, 0).rgb;
        L = clamp(L, vec3(0.0), vec3(GB_MAX_RADIANCE));
        if(!(dot(L, vec3(1.0)) >= 1e-4)) continue;
        float vis = 1.0;
        for(int k = 1; k <= GB_OCC_STEPS; k++)
        {
            float f = float(k) / float(GB_OCC_STEPS + 1);
            float ez = 1.0 / mix(1.0 / z, 1.0 / sz, f);   // view depth of the segment at this screen point
            float qz = gb_lin(texelFetch(gb_depth, ivec2(mix(vec2(fp) + 0.5, sp, f)), 0).r);
            if(qz < ez - (0.15 + 0.02 * ez)) { vis = 0.0; break; }
        }
        E += L * (vis * cr * cs * area / max(d2, area * 0.3));
    }
    o = vec4(E / 3.14159265, z);
}
)GLSL";

const char* kBounceApply = R"GLSL(
out vec4 o;
uniform sampler2D gb_gi;
uniform sampler2D gb_color;
uniform sampler2D gb_depth;
uniform float gb_strength;
uniform int gb_debug;

void main()
{
    ivec2 fp = ivec2(gl_FragCoord.xy);
    float d = texelFetch(gb_depth, fp, 0).r;
    if(!gb_depth_ok(d)) { o = vec4(0.0); return; }
    float z = gb_lin(d);
    vec2 h = vec2(fp) * 0.5; // half-res texel hp holds full-res pixel 2*hp
    ivec2 h0 = ivec2(floor(h));
    ivec2 hs = textureSize(gb_gi, 0);
    vec3 sum = vec3(0.0);
    float wsum = 0.0;
    for(int y = -1; y <= 2; y++)
    for(int x = -1; x <= 2; x++)
    {
        ivec2 q = clamp(h0 + ivec2(x, y), ivec2(0), hs - 1);
        vec4 g = texelFetch(gb_gi, q, 0);
        if(g.a <= 0.0) continue;
        vec2 dd = vec2(q) - h;
        if(max(abs(dd.x), abs(dd.y)) > 1.5) continue; // keep the window centred: 3 taps on even pixels, 4 on odd
        float w = exp(-dot(dd, dd) * 0.35) * exp(-abs(g.a - z) / (0.03 * z + 0.05));
        sum += g.rgb * w;
        wsum += w;
    }
    vec3 E = wsum > 1e-4 ? sum / wsum : vec3(0.0);
    if(!(dot(E, vec3(1.0)) < 1e6)) E = vec3(0.0);   // never add NaN or Inf to the game's picture
    // Strength above 1 is a boost for dark places. It fades where there is plenty of bounce light already (a small
    // white room), or the walls there turn plain white.
    float lum = dot(E, vec3(0.2126, 0.7152, 0.0722));
    float extra = max(gb_strength - 1.0, 0.0);
    E *= min(gb_strength, 1.0) + extra / (1.0 + lum * extra / GB_BOOST_LIMIT);
    if(gb_debug == 1) o = vec4(E, 1.0);   // only the bounce light, no albedo (blend off)
    else o = vec4(E * texelFetch(gb_color, fp, 0).rgb, 0.0);
}
)GLSL";

// blur, half res, one direction per pass: 9-tap gaussian that only mixes texels at a similar view depth (a channel),
// so shadow edges stay on the geometry and the dither of the shadow march averages out.
const char* kBounceBlur = R"GLSL(
out vec4 o;
uniform sampler2D gb_src;
uniform ivec2 gb_dir;

void main()
{
    ivec2 p = ivec2(gl_FragCoord.xy);
    ivec2 hs = textureSize(gb_src, 0);
    vec4 c = texelFetch(gb_src, p, 0);
    if(c.a <= 0.0) { o = c; return; }
    float tol = 0.02 * c.a + 0.05;
    vec3 sum = c.rgb;
    float wsum = 1.0;
    for(int k = 1; k <= 4; k++)
    for(int sgn = -1; sgn <= 1; sgn += 2)
    {
        ivec2 q = p + gb_dir * (k * sgn);
        if(any(lessThan(q, ivec2(0))) || any(greaterThanEqual(q, hs))) continue;
        vec4 g = texelFetch(gb_src, q, 0);
        if(g.a <= 0.0) continue;
        float w = exp(-float(k * k) * 0.125) * exp(-abs(g.a - c.a) / tol);
        sum += g.rgb * w;
        wsum += w;
    }
    o = vec4(sum / wsum, c.a);
}
)GLSL";

// ---- screen lights (mode 1) ----
// blocks: one texel per 8x8 pixels: o0 = flux-weighted position + weight, o1 = flux (radiance x area) + lit area,
// o2 = flux-weighted normal. Light = lit minus (1 - gb_sun) x the sun pass, so at sun = 0 only lamps and other lights.
const char* kBounceBlocks = R"GLSL(
out vec4 o0;
out vec4 o1;
out vec4 o2;
uniform sampler2D gb_normal;
uniform sampler2D gb_depth;
uniform sampler2D gb_lit;
uniform sampler2D gb_lit_sun;
uniform mat4 gb_inv;
uniform vec2 gb_screen;
uniform float gb_sun;
uniform int gb_have_sun;

vec3 gb_wpos(vec2 uv, float z)
{
    vec4 p = gb_inv * (vec4(uv, gb_delin(z), 1.0) * 2.0 - 1.0);
    return p.xyz / p.w;
}

void main()
{
    ivec2 b = ivec2(gl_FragCoord.xy);
    vec4 cp = gb_inv * vec4(0.0, 0.0, -1.0, 1.0);
    vec3 cam = cp.xyz / cp.w;
    vec3 ps = vec3(0.0), ns = vec3(0.0), fl = vec3(0.0);
    float wsum = 0.0, asum = 0.0, bad = 0.0;
    for(int y = 0; y < 4; y++)
    for(int x = 0; x < 4; x++)
    {
        ivec2 fp = b * 8 + ivec2(x, y) * 2 + 1;
        if(fp.x >= int(gb_screen.x) || fp.y >= int(gb_screen.y)) continue;
        float d = texelFetch(gb_depth, fp, 0).r;
        if(d >= 0.9999) continue;
        if(!gb_depth_ok(d)) { bad += 1.0; continue; }
        vec3 L = texelFetch(gb_lit, fp, 0).rgb;
        if(gb_have_sun == 1) L -= (1.0 - gb_sun) * texelFetch(gb_lit_sun, fp, 0).rgb;
        L = clamp(L, vec3(0.0), vec3(GB_MAX_RADIANCE));
        float lum = dot(L, vec3(0.2126, 0.7152, 0.0722));
        if(!(lum >= 1e-4)) continue;
        vec3 N = texelFetch(gb_normal, fp, 0).xyz;
        float nn = dot(N, N);
        if(!(nn > 1e-6 && nn < 1e6)) continue;
        N *= inversesqrt(nn);
        float z = gb_lin(d);
        vec2 uv = (vec2(fp) + 0.5) / gb_screen;
        vec3 P = gb_wpos(uv, z);
        float px = length(gb_wpos(uv + vec2(1.0 / gb_screen.x, 0.0), z) - P);  // pixel width in metres here
        float cosv = max(dot(N, normalize(cam - P)), 0.2);
        float A = px * px * 4.0 / cosv;   // each sample stands for 2x2 pixels of surface
        float w = lum * A;
        if(!(w > 0.0 && w < 1e12 && dot(P - cam, P - cam) < 4.0 * GB_FAR * GB_FAR)) { bad += 1.0; continue; }
        ps += P * w;
        ns += N * w;
        fl += L * A;
        wsum += w;
        asum += A;
    }
    if(!(wsum > 0.0)) { o0 = vec4(0.0); o1 = vec4(0.0); o2 = vec4(0.0, 0.0, 0.0, bad); return; }
    o0 = vec4(ps / wsum, wsum);
    o1 = vec4(fl, asum);
    o2 = vec4(ns / wsum, bad);
}
)GLSL";

// tiles: GB_TILES_X x GB_TILES_Y lights, each merging the blocks of its screen area.
const char* kBounceTiles = R"GLSL(
out vec4 o0;
out vec4 o1;
out vec4 o2;
uniform sampler2D gb_b0;
uniform sampler2D gb_b1;
uniform sampler2D gb_b2;

void main()
{
    ivec2 t = ivec2(gl_FragCoord.xy);
    ivec2 tiles = ivec2(GB_TILES_X, GB_TILES_Y);
    ivec2 bs = textureSize(gb_b0, 0);
    ivec2 lo = t * bs / tiles, hi = (t + 1) * bs / tiles;
    vec3 ps = vec3(0.0), ns = vec3(0.0), fl = vec3(0.0);
    float wsum = 0.0, asum = 0.0, bad = 0.0;
    for(int y = lo.y; y < hi.y; y++)
    for(int x = lo.x; x < hi.x; x++)
    {
        vec4 a = texelFetch(gb_b0, ivec2(x, y), 0);
#ifdef GB_COUNT_BAD
        bad += texelFetch(gb_b2, ivec2(x, y), 0).w;
#endif
        if(!(a.w > 0.0)) continue;
        vec4 f = texelFetch(gb_b1, ivec2(x, y), 0);
        ps += a.xyz * a.w;
        ns += texelFetch(gb_b2, ivec2(x, y), 0).xyz * a.w;
        fl += f.rgb;
        asum += f.a;
        wsum += a.w;
    }
    if(!(wsum > 0.0)) { o0 = vec4(0.0); o1 = vec4(0.0); o2 = vec4(0.0, 0.0, 0.0, bad); return; }
    o0 = vec4(ps / wsum, wsum);
    o1 = vec4(fl, asum);
    o2 = vec4(ns / wsum, bad);
}
)GLSL";

// light gather, half res: every pixel takes light from every tile light within gb_radius. Lights bringing at least
// gb_shadow_min of its total (and always the strongest) get a screen-space shadow march; the weak rest are scaled by the marched lights' average
// visibility. rgb = irradiance / pi, a = view depth.
const char* kBounceLights = R"GLSL(
out vec4 o;
uniform sampler2D gb_normal;
uniform sampler2D gb_depth;
uniform sampler2D gb_t0;
uniform sampler2D gb_t1;
uniform sampler2D gb_t2;
uniform mat4 gb_inv;
uniform mat4 gb_vp;        // forward view-projection (inverse of gb_inv), for the shadow march
uniform vec2 gb_screen;
uniform float gb_radius;
uniform int gb_shadow_steps;   // 0 = no shadows
uniform float gb_shadow_min;   // share of a pixel's bounce light below which a light gets no shadow march of its own (except the strongest)

// 1 if nothing on screen blocks the segment from the receiver P to the light L. A scene surface closer to the camera
// than a point on the segment, by less than a thickness limit, blocks it (a much closer surface is a foreground object
// passing in front, not between them).
float gb_visible(vec3 P, vec3 L, float jitter)
{
    for(int k = 0; k < gb_shadow_steps; k++)
    {
        float f = 0.06 + 0.84 * (float(k) + jitter) / float(gb_shadow_steps);  // skip both ends (no self-shadow)
        vec4 c = gb_vp * vec4(mix(P, L, f), 1.0);
        if(c.w < 0.05) continue;
        vec2 px = (c.xy / c.w * 0.5 + 0.5) * gb_screen;
        if(any(lessThan(px, vec2(0.0))) || any(greaterThanEqual(px, gb_screen))) continue;
        float sd = texelFetch(gb_depth, ivec2(px), 0).r;
        if(!gb_depth_ok(sd)) continue;
        float in_front = c.w - gb_lin(sd);
        if(in_front > 0.08 + 0.01 * c.w && in_front < 1.5 + 0.1 * c.w) return 0.0;
    }
    return 1.0;
}

vec3 gb_wpos(vec2 uv, float z)
{
    vec4 p = gb_inv * (vec4(uv, gb_delin(z), 1.0) * 2.0 - 1.0);
    return p.xyz / p.w;
}

// Unshadowed irradiance tile light t gives the receiver P (normal N) in c, its position in L; false if none.
bool gb_contrib(ivec2 t, vec3 P, vec3 N, out vec3 c, out vec3 L)
{
    c = vec3(0.0); L = vec3(0.0);
    vec4 a = texelFetch(gb_t0, t, 0);
    if(!(a.w > 0.0)) return false;
    vec3 dv = a.xyz - P;
    float d2 = dot(dv, dv);
    float dist = sqrt(d2);
    if(!(dist <= gb_radius)) return false;
    vec3 dir = dv / max(dist, 1e-4);
    float cr = dot(N, dir);
    if(cr <= 0.0) return false;
    vec3 n = texelFetch(gb_t2, t, 0).xyz;
    float nl = length(n);
    float cs = nl > 0.05 ? max(-dot(n / nl, dir), 0.0) : 0.5;   // averaged normals: a corner tile is half lit
    if(cs <= 0.0) return false;
    vec4 f = texelFetch(gb_t1, t, 0);
    float fade = 1.0 - smoothstep(gb_radius * 0.6, gb_radius, dist);
    c = f.rgb * (cr * cs * fade / (d2 + f.a * 0.5 + 0.05));
    L = a.xyz;
    return true;
}

void main()
{
    ivec2 hp = ivec2(gl_FragCoord.xy);
    ivec2 fp = min(hp * 2, ivec2(gb_screen) - 1);
    float d = texelFetch(gb_depth, fp, 0).r;
    if(!gb_depth_ok(d)) { o = vec4(0.0, 0.0, 0.0, -1.0); return; }
    float z = gb_lin(d);
    vec3 N = texelFetch(gb_normal, fp, 0).xyz;
    float nn = dot(N, N);
    if(!(nn > 1e-6 && nn < 1e6)) { o = vec4(0.0, 0.0, 0.0, z); return; }
    N *= inversesqrt(nn);
    vec3 P = gb_wpos((vec2(fp) + 0.5) / gb_screen, z);
    vec3 Po = P + N * (0.03 + 0.003 * z);   // march start lifted off the surface
    float jitter = float((hp.x & 3) + 4 * (hp.y & 3)) / 16.0;
    // Pass 1: the unshadowed light of every tile, to find which lights matter here. Pass 2: shadow-march only the
    // lights that bring at least gb_shadow_min of that total; the weak rest are dimmed by the average visibility of
    // the marched ones (a pixel in shadow from its main lights is mostly in shadow from the small ones too).
    float total = 0.0, maxlum = 0.0;
    for(int j = 0; j < GB_TILES_Y; j++)
    for(int i = 0; i < GB_TILES_X; i++)
    {
        vec3 c; vec3 L;
        if(!gb_contrib(ivec2(i, j), P, N, c, L)) continue;
        float lum = dot(c, vec3(0.2126, 0.7152, 0.0722));
        total += lum;
        maxlum = max(maxlum, lum);
    }
    if(!(total > 0.0)) { o = vec4(0.0, 0.0, 0.0, z); return; }
    // the strongest light is always marched, so the weak ones always have a visibility to borrow
    float cut = min(total * gb_shadow_min, maxlum);
    vec3 E = vec3(0.0), weak = vec3(0.0);
    float vis_w = 0.0, vis_sum = 0.0;
    for(int j = 0; j < GB_TILES_Y; j++)
    for(int i = 0; i < GB_TILES_X; i++)
    {
        vec3 c; vec3 L;
        if(!gb_contrib(ivec2(i, j), P, N, c, L)) continue;
        float lum = dot(c, vec3(0.2126, 0.7152, 0.0722));
        if(gb_shadow_steps == 0) { E += c; continue; }
        if(lum < cut) { weak += c; continue; }
        float v = gb_visible(Po, L, fract(jitter + float(i + j * 7) * 0.618));
        E += c * v;
        vis_sum += v * lum;
        vis_w += lum;
    }
    E += weak * (vis_w > 0.0 ? vis_sum / vis_w : 1.0);
    o = vec4(E / 3.14159265, z);
}
)GLSL";

constexpr GLenum GL_BLEND = 0x0BE2, GL_DEPTH_TEST = 0x0B71, GL_STENCIL_TEST = 0x0B90, GL_CULL_FACE = 0x0B44,
                 GL_FRAMEBUFFER_SRGB = 0x8DB9, GL_BLEND_SRC_RGB = 0x80C9, GL_BLEND_DST_RGB = 0x80C8,
                 GL_BLEND_SRC_ALPHA = 0x80CB, GL_BLEND_DST_ALPHA = 0x80CA, GL_BLEND_EQUATION_RGB = 0x8009,
                 GL_BLEND_EQUATION_ALPHA = 0x883D, GL_COLOR_WRITEMASK = 0x0C23, GL_DEPTH_WRITEMASK = 0x0B72,
                 GL_VERTEX_ARRAY_BINDING = 0x85B5, GL_SAMPLER_BINDING = 0x8919, GL_ONE = 1, GL_ZERO = 0,
                 GL_FUNC_ADD = 0x8006, GL_TRIANGLES = 0x0004;

struct BounceProg {
    GLuint id = 0;
    GLint normal = -1, depth = -1, lit = -1, lit_sun = -1, inv = -1, screen = -1, radius = -1, sun = -1, have_sun = -1;
    GLint gi = -1, color = -1, strength = -1, debug = -1;
    std::unordered_map<std::string, GLint> cache;
    GLint u(const char* name) // uniform location, looked up once
    {
        auto it = cache.find(name);
        if (it == cache.end()) it = cache.emplace(name, p_glGetUniformLocation(id, name)).first;
        return it->second;
    }
};
constexpr int kTilesX = 16, kTilesY = 8;

struct Bounce {
    bool broken = false, gl_ready = false;
    BounceProg gather, apply, blocks, tiles, lights, blur;
    GLuint fbo_gi2 = 0, tex_gi2 = 0;
    GLuint fbo_blocks = 0, fbo_tiles = 0, tex_blocks[3] = {}, tex_tiles[3] = {};
    GLuint vao = 0;
    GLuint fbo_lit = 0, fbo_all = 0, fbo_sun = 0, fbo_gi = 0;
    GLuint tex_all = 0, tex_sun = 0, tex_gi = 0;
    GLuint lit_attached = 0, lit_failed = 0; // lit_failed: the game's lit texture that couldn't be attached
    int w = 0, h = 0;
    int prev_max = 0, cur_max = 0; // largest sun-pass view of the last frame / of this frame
    // this frame
    int stage = 0;          // 0 idle, 1 sun pass current, 2 local lights running, 3 done
    uint64_t frame = ~0ull;
    GLuint sun_prog = 0, lit_tex = 0, gnormal = 0, gcolor = 0, gdepth = 0;
    GLint vp_w = 0, vp_h = 0;
    float inv[16] = {};
    bool have_sun = false;
    uint64_t runs = 0;
#if GLASS_DEV
    bool probe_pending = false;
#endif
} g_b;

#if GLASS_DEV
extern glDrawArrays_t g_orig_draw_arrays; // frame trace section
#endif

bool load_bounce_gl()
{
#define LOAD(name)                                                                                                     \
    p_##name = reinterpret_cast<name##_t>(gl_proc(#name));                                                             \
    if (!p_##name) {                                                                                                   \
        swlog("bounce: missing GL function %s", #name);                                                                \
        return false;                                                                                                  \
    }
    LOAD(glCreateProgram) LOAD(glGenVertexArrays) LOAD(glBindVertexArray) LOAD(glViewport) LOAD(glGetBooleanv)
    LOAD(glColorMask) LOAD(glDepthMask) LOAD(glBlendFuncSeparate) LOAD(glBlendEquationSeparate) LOAD(glBindSampler)
    LOAD(glUniform1f) LOAD(glUniform2f) LOAD(glDrawArrays)
#undef LOAD
#if GLASS_DEV
    // the frame trace hooks opengl32's glDrawArrays: draw through its trampoline so our passes stay out of the trace
    if (g_orig_draw_arrays) p_glDrawArrays = g_orig_draw_arrays;
#endif
    return true;
}

GLuint build_program(const char* body, const char* name)
{
    char defs[256];
    snprintf(defs, sizeof defs, "#define GB_SAMPLES %d\n#define GB_OCC_STEPS 3\n#define GB_MAX_RADIANCE 16.0\n#define GB_TILES_X %d\n#define GB_TILES_Y %d\n",
             g_cfg.bounce_samples, kTilesX, kTilesY);
#if GLASS_DEV
    strcat_s(defs, "#define GB_COUNT_BAD\n");
#endif
    std::string common = kBounceCommon;
    size_t nl = common.find('\n');
    std::string fsrc = common.substr(0, nl + 1) + defs + common.substr(nl + 1) + body;
    const char* vsrc = "#version 330 core\nvoid main() { vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);"
                       " gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0); }\n";
    GLuint vs = compile(GL_VERTEX_SHADER, vsrc);
    GLuint fs = vs ? compile(GL_FRAGMENT_SHADER, fsrc) : 0;
    if (!fs) {
        if (vs) p_glDeleteShader(vs);
        swlog("bounce: %s shader didn't compile", name);
        return 0;
    }
    GLuint p = p_glCreateProgram();
    p_glAttachShader(p, vs);
    p_glAttachShader(p, fs);
    p_glBindFragDataLocation(p, 0, "o");
    p_glBindFragDataLocation(p, 0, "o0");
    p_glBindFragDataLocation(p, 1, "o1");
    p_glBindFragDataLocation(p, 2, "o2");
    p_glLinkProgram(p);
    p_glDeleteShader(vs);
    p_glDeleteShader(fs);
    GLint ok = 0;
    p_glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[2048] = {};
        p_glGetProgramInfoLog(p, sizeof log - 1, nullptr, log);
        swlog("bounce: %s program didn't link: %s", name, log);
        p_glDeleteProgram(p);
        return 0;
    }
    return p;
}

void make_target(GLuint& tex, GLuint& fbo, int w, int h)
{
    if (!tex) p_glGenTextures(1, &tex);
    p_glBindTexture(GL_TEXTURE_2D, tex);
    p_glTexImage2D(GL_TEXTURE_2D, 0, GLint(GL_RGBA16F), w, h, 0, GL_RGBA, GL_HALF_FLOAT, nullptr);
    p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    if (!fbo) p_glGenFramebuffers(1, &fbo);
    p_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
    p_glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
}

// Column-major 4x4 inverse (the game gives the inverse view-projection; the shadow march needs the forward one).
bool invert4(const float* m, float* out)
{
    double inv[16];
    inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    double det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
    if (det == 0.0) return false;
    for (int i = 0; i < 16; ++i) out[i] = float(inv[i] / det);
    return true;
}

// The same inverse view-projection with the camera at the origin. The game's holds world coordinates: a few hundred
// metres from the world origin, positions rebuilt with it are a millimetre off, a different one after every tiny camera
// movement. That is as much as a pixel is wide up close, so the light a block gives off changed every frame.
// Columns 0 and 1 are the camera's right and up axes (scaled by the field of view) and hold no position; the view
// direction is their cross product; row 3 gives 1 / view depth.
void camera_relative(float* m)
{
    const double r[3] = {m[0], m[1], m[2]}, u[3] = {m[4], m[5], m[6]};
    double f[3] = {u[1] * r[2] - u[2] * r[1], u[2] * r[0] - u[0] * r[2], u[0] * r[1] - u[1] * r[0]};
    const double len = std::sqrt(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
    if (!(len > 0.0)) return;
    // towards the far plane: a point half way in depth minus the one on the near plane
    double side = 0.0;
    const double wn = double(m[15]) - m[11], wm = m[15];
    for (int i = 0; i < 3; ++i) side += f[i] * (m[12 + i] / wm - (double(m[12 + i]) - m[8 + i]) / wn);
    const double k = (side < 0.0 ? -1.0 : 1.0) / len;
    for (int i = 0; i < 3; ++i) {
        m[8 + i] = 0.0f;
        m[12 + i] = float(f[i] * k);
    }
}

using glDrawBuffers_t = void(WINAPI*)(GLsizei, const GLenum*);
glDrawBuffers_t p_glDrawBuffers = nullptr;
constexpr GLenum GL_RGBA32F = 0x8814;

// Three RGBA32F targets on one framebuffer (screen-light blocks/tiles).
void make_mrt(GLuint* tex, GLuint& fbo, int w, int h)
{
    if (!fbo) p_glGenFramebuffers(1, &fbo);
    p_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
    for (int k = 0; k < 3; ++k) {
        if (!tex[k]) p_glGenTextures(1, &tex[k]);
        p_glBindTexture(GL_TEXTURE_2D, tex[k]);
        p_glTexImage2D(GL_TEXTURE_2D, 0, GLint(GL_RGBA32F), w, h, 0, GL_RGBA, T_FLOAT, nullptr);
        p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        p_glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + GLenum(k), GL_TEXTURE_2D, tex[k], 0);
    }
    const GLenum bufs[3] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT0 + 1, GL_COLOR_ATTACHMENT0 + 2};
    p_glDrawBuffers(3, bufs); // framebuffer state of our own FBO
}

// Saves and restores every piece of GL state the bounce passes change. Texture units: g_units-3 .. g_units-8.
struct SavedState {
    GLint draw = 0, read = 0, vp[4] = {}, vao = 0, active = 0, tex[6] = {}, smp[6] = {};
    GLint bsrc = 0, bdst = 0, bsrca = 0, bdsta = 0, beq = 0, beqa = 0;
    GLboolean blend = 0, depth = 0, stencil = 0, scissor = 0, cull = 0, srgb = 0, cmask[4] = {}, dmask = 0;
    void save()
    {
        p_glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
        p_glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
        p_glGetIntegerv(GL_VIEWPORT, vp);
        p_glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
        p_glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
        for (int k = 0; k < 6; ++k) {
            p_glActiveTexture(GL_TEXTURE0 + GLenum(g_units - 3 - k));
            p_glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex[k]);
            p_glGetIntegerv(GL_SAMPLER_BINDING, &smp[k]);
        }
        p_glGetIntegerv(GL_BLEND_SRC_RGB, &bsrc);
        p_glGetIntegerv(GL_BLEND_DST_RGB, &bdst);
        p_glGetIntegerv(GL_BLEND_SRC_ALPHA, &bsrca);
        p_glGetIntegerv(GL_BLEND_DST_ALPHA, &bdsta);
        p_glGetIntegerv(GL_BLEND_EQUATION_RGB, &beq);
        p_glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &beqa);
        blend = p_glIsEnabled(GL_BLEND);
        depth = p_glIsEnabled(GL_DEPTH_TEST);
        stencil = p_glIsEnabled(GL_STENCIL_TEST);
        scissor = p_glIsEnabled(GL_SCISSOR_TEST);
        cull = p_glIsEnabled(GL_CULL_FACE);
        srgb = p_glIsEnabled(GL_FRAMEBUFFER_SRGB);
        p_glGetBooleanv(GL_COLOR_WRITEMASK, cmask);
        p_glGetBooleanv(GL_DEPTH_WRITEMASK, &dmask);
    }
    static void set(GLenum cap, GLboolean on) { on ? p_glEnable(cap) : p_glDisable(cap); }
    void restore()
    {
        for (int k = 0; k < 6; ++k) {
            p_glActiveTexture(GL_TEXTURE0 + GLenum(g_units - 3 - k));
            p_glBindTexture(GL_TEXTURE_2D, GLuint(tex[k]));
            p_glBindSampler(GLuint(g_units - 3 - k), GLuint(smp[k]));
        }
        p_glActiveTexture(GLenum(active));
        p_glBindVertexArray(GLuint(vao));
        p_glBindFramebuffer(GL_READ_FRAMEBUFFER, GLuint(read));
        p_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, GLuint(draw));
        p_glViewport(vp[0], vp[1], vp[2], vp[3]);
        p_glBlendFuncSeparate(GLenum(bsrc), GLenum(bdst), GLenum(bsrca), GLenum(bdsta));
        p_glBlendEquationSeparate(GLenum(beq), GLenum(beqa));
        set(GL_BLEND, blend);
        set(GL_DEPTH_TEST, depth);
        set(GL_STENCIL_TEST, stencil);
        set(GL_SCISSOR_TEST, scissor);
        set(GL_CULL_FACE, cull);
        set(GL_FRAMEBUFFER_SRGB, srgb);
        p_glColorMask(cmask[0], cmask[1], cmask[2], cmask[3]);
        p_glDepthMask(dmask);
    }
};

bool bounce_init_gl()
{
    if (g_b.gl_ready) return true;
    if (g_b.broken) return false;
    g_b.broken = true; // until everything below worked
    if (!load_bounce_gl()) return false;
    g_b.gather.id = build_program(kBounceGather, "gather");
    g_b.apply.id = g_b.gather.id ? build_program(kBounceApply, "apply") : 0;
    g_b.blocks.id = g_b.apply.id ? build_program(kBounceBlocks, "blocks") : 0;
    g_b.tiles.id = g_b.blocks.id ? build_program(kBounceTiles, "tiles") : 0;
    g_b.lights.id = g_b.tiles.id ? build_program(kBounceLights, "lights") : 0;
    g_b.blur.id = g_b.lights.id ? build_program(kBounceBlur, "blur") : 0;
    if (!g_b.blur.id) return false;
    p_glDrawBuffers = reinterpret_cast<glDrawBuffers_t>(gl_proc("glDrawBuffers"));
    if (!p_glDrawBuffers) {
        swlog("bounce: missing GL function glDrawBuffers");
        return false;
    }
    auto& G = g_b.gather;
    G.normal = p_glGetUniformLocation(G.id, "gb_normal");
    G.depth = p_glGetUniformLocation(G.id, "gb_depth");
    G.lit = p_glGetUniformLocation(G.id, "gb_lit");
    G.lit_sun = p_glGetUniformLocation(G.id, "gb_lit_sun");
    G.inv = p_glGetUniformLocation(G.id, "gb_inv");
    G.screen = p_glGetUniformLocation(G.id, "gb_screen");
    G.radius = p_glGetUniformLocation(G.id, "gb_radius");
    G.sun = p_glGetUniformLocation(G.id, "gb_sun");
    G.have_sun = p_glGetUniformLocation(G.id, "gb_have_sun");
    auto& A = g_b.apply;
    A.gi = p_glGetUniformLocation(A.id, "gb_gi");
    A.color = p_glGetUniformLocation(A.id, "gb_color");
    A.depth = p_glGetUniformLocation(A.id, "gb_depth");
    A.strength = p_glGetUniformLocation(A.id, "gb_strength");
    A.debug = p_glGetUniformLocation(A.id, "gb_debug");
    p_glGenVertexArrays(1, &g_b.vao);
    g_b.broken = false;
    g_b.gl_ready = true;
    swlog("bounce: shaders ready");
    return true;
}

// Our own framebuffers (lit target attached, copies, half-res result), (re)made when the size or lit texture changes.
// Caller has saved the state.
bool bounce_targets(int w, int h, GLuint lit_tex)
{
    if (w != g_b.w || h != g_b.h) {
        p_glActiveTexture(GL_TEXTURE0 + GLenum(g_units - 3));
        make_target(g_b.tex_all, g_b.fbo_all, w, h);
        make_target(g_b.tex_sun, g_b.fbo_sun, w, h);
        make_target(g_b.tex_gi, g_b.fbo_gi, (w + 1) / 2, (h + 1) / 2);
        make_target(g_b.tex_gi2, g_b.fbo_gi2, (w + 1) / 2, (h + 1) / 2);
        make_mrt(g_b.tex_blocks, g_b.fbo_blocks, (w + 7) / 8, (h + 7) / 8);
        make_mrt(g_b.tex_tiles, g_b.fbo_tiles, kTilesX, kTilesY);
        g_b.w = w;
        g_b.h = h;
        g_b.lit_attached = 0;
        g_b.lit_failed = 0;
        swlog("bounce: targets %dx%d (half res %dx%d)", w, h, (w + 1) / 2, (h + 1) / 2);
    }
    if (lit_tex == g_b.lit_failed) return false; // already logged; try again when the game's target changes
    // Attach every frame: if the game deletes its lit texture and makes a new one with the same name, an attachment
    // kept from before would still point at the deleted one. The completeness check only runs for a new name.
    if (!g_b.fbo_lit) p_glGenFramebuffers(1, &g_b.fbo_lit);
    p_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g_b.fbo_lit);
    p_glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, lit_tex, 0);
    if (lit_tex != g_b.lit_attached) {
        GLenum st = p_glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER);
        if (st != GL_FRAMEBUFFER_COMPLETE) {
            swlog("bounce: lit target %u can't be attached (0x%x)", lit_tex, st);
            g_b.lit_failed = lit_tex;
            g_b.lit_attached = 0;
            return false;
        }
        g_b.lit_attached = lit_tex;
        g_b.lit_failed = 0;
    }
    return true;
}

void copy_lit(GLuint dst_fbo)
{
    p_glBindFramebuffer(GL_READ_FRAMEBUFFER, g_b.fbo_lit);
    p_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, dst_fbo);
    p_glBlitFramebuffer(0, 0, g_b.vp_w, g_b.vp_h, 0, 0, g_b.vp_w, g_b.vp_h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
}

GLuint bound_texture_of(GLuint prog, GLint loc)
{
    if (loc < 0) return 0;
    GLint unit = -1, tex = 0;
    p_glGetUniformiv(prog, loc, &unit);
    if (unit < 0 || unit >= g_units) return 0;
    p_glActiveTexture(GL_TEXTURE0 + GLenum(unit));
    p_glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex);
    return GLuint(tex);
}

// The sun program was just made current: remember where it draws.
void bounce_sun_begins(GLuint p)
{
    if (g_b.broken) return;
    GLint fbo = 0, vp[4] = {};
    p_glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &fbo);
    p_glGetIntegerv(GL_VIEWPORT, vp);
    int area = vp[2] * vp[3];
    g_b.cur_max = std::max(g_b.cur_max, area);
    // A view smaller than last frame's largest (camera monitor...): skip. Comparing with last frame, not with the
    // largest ever, lets the bounce follow the game to a lower resolution or a smaller window.
    if (fbo == 0 || area <= 0 || area < g_b.prev_max * 9 / 10) {
        g_b.stage = 0;
        return;
    }
    GLint type = 0, name = 0;
    p_glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &type);
    p_glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &name);
    if (type != GLint(GL_TEXTURE) || name == 0) {
        g_b.stage = 0;
        return;
    }
    g_b.stage = 1;
    g_b.sun_prog = p;
    g_b.lit_tex = GLuint(name);
    g_b.vp_w = vp[0] + vp[2];
    g_b.vp_h = vp[1] + vp[3];
}

// The game moved on from the sun program: its textures are bound now. Read them, copy the sun-only light.
void bounce_sun_ends(const Prog& sun)
{
    g_b.stage = 0;
    if (!bounce_init_gl()) return;
    SavedState st;
    st.save();
    g_b.gnormal = bound_texture_of(g_b.sun_prog, sun.loc_gnormal);
    g_b.gcolor = bound_texture_of(g_b.sun_prog, sun.loc_gcolor);
    g_b.gdepth = bound_texture_of(g_b.sun_prog, sun.loc_gdepth);
    if (sun.loc_inv >= 0) {
        p_glGetUniformfv(g_b.sun_prog, sun.loc_inv, g_b.inv);
        camera_relative(g_b.inv);
    }
    bool ok = g_b.gnormal && g_b.gcolor && g_b.gdepth && sun.loc_inv >= 0;
    if (ok) {
        p_glDisable(GL_SCISSOR_TEST);
        ok = bounce_targets(g_b.vp_w, g_b.vp_h, g_b.lit_tex);
        g_b.have_sun = ok && g_cfg.bounce_sun < 0.999;
        if (g_b.have_sun) copy_lit(g_b.fbo_sun);
    }
    st.restore();
    if (ok) g_b.stage = 2;
}

void bind_unit(int k, GLuint tex)
{
    p_glActiveTexture(GL_TEXTURE0 + GLenum(g_units - 3 - k));
    p_glBindTexture(GL_TEXTURE_2D, tex);
    p_glBindSampler(GLuint(g_units - 3 - k), 0);
}


#if GLASS_DEV
// ---- live tuning + probe (development) -----------------------------------------------------------------------
// <mod dir>/live.ini (written by tools/set_live.ps1), read at start and whenever it changes: [bounce] enabled, debug,
// strength, radius, sun, mode, shadows, blur, shadow_min override the settings; delete the file to go back to them.
// probe=<n> (any new value) logs what the passes computed on the next frame.
constexpr GLenum GL_PIXEL_PACK_BUFFER = 0x88EB, GL_PIXEL_PACK_BUFFER_BINDING = 0x88ED;
using glReadPixels_t = void(WINAPI*)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void*);
using glBindBuffer_t = void(WINAPI*)(GLenum, GLuint);
glReadPixels_t p_glReadPixels = nullptr;
glBindBuffer_t p_glBindBuffer = nullptr;

struct Stats { double mean[3] = {}; double max_lum = 0; int valid = 0, lit = 0, n = 0; };
Stats read_stats(GLuint fbo, int w, int h, bool alpha_is_valid, int attachment = 0)
{
    Stats r;
    std::vector<float> px(size_t(w) * h * 4);
    p_glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
    p_glReadBuffer(GL_COLOR_ATTACHMENT0 + GLenum(attachment));
    p_glReadPixels(0, 0, w, h, GL_RGBA, T_FLOAT, px.data());
    for (int i = 0; i < w * h; ++i) {
        const float* c = &px[size_t(i) * 4];
        ++r.n;
        if (alpha_is_valid && c[3] <= 0.0f) continue;
        ++r.valid;
        double lum = 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2];
        if (lum > 1e-3) ++r.lit;
        r.max_lum = std::max(r.max_lum, lum);
        for (int k = 0; k < 3; ++k) r.mean[k] += c[k];
    }
    if (r.valid)
        for (double& m : r.mean) m /= r.valid;
    return r;
}

void bounce_probe()
{
    if (!p_glReadPixels) p_glReadPixels = reinterpret_cast<glReadPixels_t>(gl_proc("glReadPixels"));
    if (!p_glBindBuffer) p_glBindBuffer = reinterpret_cast<glBindBuffer_t>(gl_proc("glBindBuffer"));
    if (!p_glReadPixels || !p_glBindBuffer) return;
    GLint pack = 0;
    p_glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pack);
    p_glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    int hw = (g_b.vp_w + 1) / 2, hh = (g_b.vp_h + 1) / 2;
    Stats gi = read_stats(g_b.fbo_gi, hw, hh, true);
    Stats all = read_stats(g_b.fbo_all, g_b.vp_w, g_b.vp_h, false);
    Stats sun = g_b.have_sun ? read_stats(g_b.fbo_sun, g_b.vp_w, g_b.vp_h, false) : Stats{};
    if (g_cfg.bounce_mode == 1) {
        Stats tw = read_stats(g_b.fbo_tiles, kTilesX, kTilesY, true, 0);  // a = weight: lit tiles
        Stats tf = read_stats(g_b.fbo_tiles, kTilesX, kTilesY, false, 1); // rgb = flux
        swlog("probe: screen lights: %d of %d tiles hold light, mean flux %.4f %.4f %.4f (over all tiles), max %.4f",
              tw.valid, tw.n, tf.mean[0], tf.mean[1], tf.mean[2], tf.max_lum);
    }
    p_glBindBuffer(GL_PIXEL_PACK_BUFFER, GLuint(pack));
    swlog("probe: gather %dx%d: %d/%d pixels have geometry, %d get bounce light, mean E %.4f %.4f %.4f, max %.4f",
          hw, hh, gi.valid, gi.n, gi.lit, gi.mean[0], gi.mean[1], gi.mean[2], gi.max_lum);
    swlog("probe: lit (all light) mean %.4f %.4f %.4f max %.3f, %d px > 0.001", all.mean[0], all.mean[1], all.mean[2],
          all.max_lum, all.lit);
    if (g_b.have_sun)
        swlog("probe: sun+ambient only mean %.4f %.4f %.4f max %.3f", sun.mean[0], sun.mean[1], sun.mean[2], sun.max_lum);
    swlog("probe: inputs gnormal %u gcolor %u gdepth %u lit %u; inv row0 %.3f %.3f %.3f %.3f; settings strength %.2f "
          "radius %.1f sun %.2f debug %d", g_b.gnormal, g_b.gcolor, g_b.gdepth, g_b.lit_tex, g_b.inv[0], g_b.inv[4],
          g_b.inv[8], g_b.inv[12], g_cfg.bounce_strength, g_cfg.bounce_radius, g_cfg.bounce_sun, g_cfg.bounce_debug);
}

FILETIME g_live_time{};
std::wstring g_live_probe;
// The blocks and tiles passes count the input pixels they had to reject (depth 0 at the near plane...); log them.
void bounce_count_bad()
{
    if (g_cfg.bounce_mode != 1) return;
    if (!p_glReadPixels) p_glReadPixels = reinterpret_cast<glReadPixels_t>(gl_proc("glReadPixels"));
    if (!p_glBindBuffer) p_glBindBuffer = reinterpret_cast<glBindBuffer_t>(gl_proc("glBindBuffer"));
    if (!p_glReadPixels || !p_glBindBuffer) return;
    static float px[kTilesX * kTilesY * 4];
    GLint pack = 0;
    p_glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pack);
    p_glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    p_glBindFramebuffer(GL_READ_FRAMEBUFFER, g_b.fbo_tiles);
    p_glReadBuffer(GL_COLOR_ATTACHMENT0 + 2);
    p_glReadPixels(0, 0, kTilesX, kTilesY, GL_RGBA, T_FLOAT, px);
    p_glReadBuffer(GL_COLOR_ATTACHMENT0);
    p_glBindBuffer(GL_PIXEL_PACK_BUFFER, GLuint(pack));
    float bad = 0;
    int tile = -1;
    for (int k = 0; k < kTilesX * kTilesY; ++k)
        if (px[k * 4 + 3] > 0) {
            bad += px[k * 4 + 3];
            tile = k;
        }
    static uint64_t frames = 0, last_log = 0;
    if (bad <= 0) return;
    ++frames;
    if (last_log && g_frame - last_log < 30) return;
    last_log = g_frame;
    swlog("bounce: %.0f bad input pixels rejected (last in tile %d,%d); %llu such frames so far", bad, tile % kTilesX,
          tile / kTilesX, static_cast<unsigned long long>(frames));
}

void live_tick()
{
    std::wstring path = std::wstring(mod_dir()) + L"\\live.ini";
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa)) return;
    if (CompareFileTime(&fa.ftLastWriteTime, &g_live_time) == 0) return;
    g_live_time = fa.ftLastWriteTime;
    auto num = [&](const wchar_t* key, double cur) {
        wchar_t buf[64] = {};
        GetPrivateProfileStringW(L"bounce", key, L"", buf, 64, path.c_str());
        return buf[0] ? _wtof(buf) : cur;
    };
    g_cfg.bounce = num(L"enabled", g_cfg.bounce ? 1 : 0) != 0;
    g_cfg.bounce_debug = num(L"debug", g_cfg.bounce_debug ? 1 : 0) != 0;
    g_cfg.bounce_strength = std::clamp(num(L"strength", g_cfg.bounce_strength), 0.0, 100.0);
    g_cfg.bounce_radius = std::clamp(num(L"radius", g_cfg.bounce_radius), 0.2, 30.0);
    g_cfg.bounce_sun = std::clamp(num(L"sun", g_cfg.bounce_sun), 0.0, 1.0);
    g_cfg.bounce_mode = num(L"mode", g_cfg.bounce_mode) != 0 ? 1 : 0;
    g_cfg.bounce_shadows = int(std::clamp(num(L"shadows", g_cfg.bounce_shadows), 0.0, 16.0));
    g_cfg.bounce_blur = int(std::clamp(num(L"blur", g_cfg.bounce_blur), 0.0, 3.0));
    g_cfg.bounce_shadow_min = std::clamp(num(L"shadow_min", g_cfg.bounce_shadow_min), 0.0, 1.0);
    wchar_t pr[64] = {};
    GetPrivateProfileStringW(L"bounce", L"probe", L"", pr, 64, path.c_str());
    if (pr[0] && g_live_probe != pr) {
        g_live_probe = pr;
        g_b.probe_pending = true;
    }
    swlog("live.ini: shadows=%d blur=%d shadow_min=%.3f", g_cfg.bounce_shadows, g_cfg.bounce_blur, g_cfg.bounce_shadow_min);
    swlog("live.ini: enabled=%d mode=%d debug=%d strength=%.2f radius=%.1f sun=%.2f%s", g_cfg.bounce, g_cfg.bounce_mode,
          g_cfg.bounce_debug, g_cfg.bounce_strength, g_cfg.bounce_radius, g_cfg.bounce_sun,
          g_b.probe_pending ? " (probe next frame)" : "");
}

// GPU time of the bounce passes: a ring of GL_TIME_ELAPSED queries read a few frames later (no stall), averaged and
// logged every 600 frames together with how many frames the bounce ran in.
using glGenQueries_t = void(WINAPI*)(GLsizei, GLuint*);
using glBeginQuery_t = void(WINAPI*)(GLenum, GLuint);
using glEndQuery_t = void(WINAPI*)(GLenum);
using glGetQueryObjectiv_t = void(WINAPI*)(GLuint, GLenum, GLint*);
using glGetQueryObjectui64v_t = void(WINAPI*)(GLuint, GLenum, uint64_t*);
constexpr GLenum GL_TIME_ELAPSED = 0x88BF, GL_QUERY_RESULT = 0x8866, GL_QUERY_RESULT_AVAILABLE = 0x8867;
struct GpuTimer {
    bool ready = false, failed = false;
    glGenQueries_t gen = nullptr; glBeginQuery_t begin = nullptr; glEndQuery_t end = nullptr;
    glGetQueryObjectiv_t geti = nullptr; glGetQueryObjectui64v_t get64 = nullptr;
    GLuint q[4] = {}; bool pending[4] = {}; int next = 0;
    double sum_ms = 0, max_ms = 0; int samples = 0;
    uint64_t window_start = 0; int runs_in_window = 0;
} g_gt;

void gpu_timer_begin()
{
    if (g_gt.failed) return;
    if (!g_gt.ready) {
        g_gt.gen = reinterpret_cast<glGenQueries_t>(gl_proc("glGenQueries"));
        g_gt.begin = reinterpret_cast<glBeginQuery_t>(gl_proc("glBeginQuery"));
        g_gt.end = reinterpret_cast<glEndQuery_t>(gl_proc("glEndQuery"));
        g_gt.geti = reinterpret_cast<glGetQueryObjectiv_t>(gl_proc("glGetQueryObjectiv"));
        g_gt.get64 = reinterpret_cast<glGetQueryObjectui64v_t>(gl_proc("glGetQueryObjectui64v"));
        if (!g_gt.gen || !g_gt.begin || !g_gt.end || !g_gt.geti || !g_gt.get64) { g_gt.failed = true; return; }
        g_gt.gen(4, g_gt.q);
        g_gt.ready = true;
    }
    int k = g_gt.next;
    if (g_gt.pending[k]) { // result of 4 frames ago
        GLint avail = 0;
        g_gt.geti(g_gt.q[k], GL_QUERY_RESULT_AVAILABLE, &avail);
        if (avail) {
            uint64_t ns = 0;
            g_gt.get64(g_gt.q[k], GL_QUERY_RESULT, &ns);
            double ms = double(ns) / 1e6;
            g_gt.sum_ms += ms;
            g_gt.max_ms = std::max(g_gt.max_ms, ms);
            ++g_gt.samples;
        }
        g_gt.pending[k] = false;
    }
    g_gt.begin(GL_TIME_ELAPSED, g_gt.q[k]);
}

void gpu_timer_end()
{
    if (!g_gt.ready) return;
    g_gt.end(GL_TIME_ELAPSED);
    g_gt.pending[g_gt.next] = true;
    g_gt.next = (g_gt.next + 1) % 4;
    ++g_gt.runs_in_window;
}

void gpu_timer_report() // every frame from present
{
    if (!g_gt.window_start) g_gt.window_start = g_frame;
    if (g_frame - g_gt.window_start < 600) return;
    if (g_cfg.bounce)
        swlog("bounce timing: ran in %d of %llu frames, GPU %.3f ms average, %.3f ms max (%d samples)",
              g_gt.runs_in_window, static_cast<unsigned long long>(g_frame - g_gt.window_start),
              g_gt.samples ? g_gt.sum_ms / g_gt.samples : 0.0, g_gt.max_ms, g_gt.samples);
    g_gt.window_start = g_frame;
    g_gt.runs_in_window = g_gt.samples = 0;
    g_gt.sum_ms = g_gt.max_ms = 0;
}
#endif // GLASS_DEV

// All direct light is in the lit target: add the bounce. `current` is the program the game just made current.
void bounce_run(GLuint current)
{
    g_b.stage = 3;
    SavedState st;
    st.save();
    p_glDisable(GL_SCISSOR_TEST);
    p_glDisable(GL_DEPTH_TEST);
    p_glDisable(GL_STENCIL_TEST);
    p_glDisable(GL_CULL_FACE);
    p_glDisable(GL_FRAMEBUFFER_SRGB);
    p_glDepthMask(0);
    p_glColorMask(1, 1, 1, 1);
#if GLASS_DEV
    gpu_timer_begin();
#endif
    p_glBindVertexArray(g_b.vao);

    copy_lit(g_b.fbo_all);

    p_glDisable(GL_BLEND);
    if (g_cfg.bounce_mode == 1) {
        // screen lights: blocks (1/8 res) -> tiles (16x8 lights) -> every half-res pixel lit by every tile
        auto& B = g_b.blocks;
        p_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g_b.fbo_blocks);
        p_glViewport(0, 0, (g_b.vp_w + 7) / 8, (g_b.vp_h + 7) / 8);
        use_original(B.id);
        bind_unit(0, g_b.gnormal);
        bind_unit(1, g_b.gdepth);
        bind_unit(2, g_b.tex_all);
        bind_unit(3, g_b.tex_sun);
        p_glUniform1i(B.u("gb_normal"), g_units - 3);
        p_glUniform1i(B.u("gb_depth"), g_units - 4);
        p_glUniform1i(B.u("gb_lit"), g_units - 5);
        p_glUniform1i(B.u("gb_lit_sun"), g_units - 6);
        p_glUniformMatrix4fv(B.u("gb_inv"), 1, 0, g_b.inv);
        p_glUniform2f(B.u("gb_screen"), GLfloat(g_b.vp_w), GLfloat(g_b.vp_h));
        p_glUniform1f(B.u("gb_sun"), GLfloat(g_cfg.bounce_sun));
        p_glUniform1i(B.u("gb_have_sun"), g_b.have_sun ? 1 : 0);
        p_glDrawArrays(GL_TRIANGLES, 0, 3);

        auto& T = g_b.tiles;
        p_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g_b.fbo_tiles);
        p_glViewport(0, 0, kTilesX, kTilesY);
        use_original(T.id);
        for (int k = 0; k < 3; ++k) bind_unit(k, g_b.tex_blocks[k]);
        p_glUniform1i(T.u("gb_b0"), g_units - 3);
        p_glUniform1i(T.u("gb_b1"), g_units - 4);
        p_glUniform1i(T.u("gb_b2"), g_units - 5);
        p_glDrawArrays(GL_TRIANGLES, 0, 3);

        auto& Lg = g_b.lights;
        p_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g_b.fbo_gi);
        p_glViewport(0, 0, (g_b.vp_w + 1) / 2, (g_b.vp_h + 1) / 2);
        use_original(Lg.id);
        bind_unit(0, g_b.gnormal);
        bind_unit(1, g_b.gdepth);
        for (int k = 0; k < 3; ++k) bind_unit(2 + k, g_b.tex_tiles[k]);
        p_glUniform1i(Lg.u("gb_normal"), g_units - 3);
        p_glUniform1i(Lg.u("gb_depth"), g_units - 4);
        p_glUniform1i(Lg.u("gb_t0"), g_units - 5);
        p_glUniform1i(Lg.u("gb_t1"), g_units - 6);
        p_glUniform1i(Lg.u("gb_t2"), g_units - 7);
        p_glUniformMatrix4fv(Lg.u("gb_inv"), 1, 0, g_b.inv);
        p_glUniform2f(Lg.u("gb_screen"), GLfloat(g_b.vp_w), GLfloat(g_b.vp_h));
        p_glUniform1f(Lg.u("gb_radius"), GLfloat(g_cfg.bounce_radius));
        float vp[16];
        if (!invert4(g_b.inv, vp)) memset(vp, 0, sizeof vp);
        p_glUniformMatrix4fv(Lg.u("gb_vp"), 1, 0, vp);
        p_glUniform1i(Lg.u("gb_shadow_steps"), g_cfg.bounce_shadows);
        p_glUniform1f(Lg.u("gb_shadow_min"), GLfloat(g_cfg.bounce_shadow_min));
        p_glDrawArrays(GL_TRIANGLES, 0, 3);
    } else {
    // gather, half res
    p_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g_b.fbo_gi);
    p_glViewport(0, 0, (g_b.vp_w + 1) / 2, (g_b.vp_h + 1) / 2);
    auto& G = g_b.gather;
    use_original(G.id);
    bind_unit(0, g_b.gnormal);
    bind_unit(1, g_b.gdepth);
    bind_unit(2, g_b.tex_all);
    bind_unit(3, g_b.tex_sun);
    p_glUniform1i(G.normal, g_units - 3);
    p_glUniform1i(G.depth, g_units - 4);
    p_glUniform1i(G.lit, g_units - 5);
    p_glUniform1i(G.lit_sun, g_units - 6);
    p_glUniformMatrix4fv(G.inv, 1, 0, g_b.inv);
    p_glUniform2f(G.screen, GLfloat(g_b.vp_w), GLfloat(g_b.vp_h));
    p_glUniform1f(G.radius, GLfloat(g_cfg.bounce_radius));
    p_glUniform1f(G.sun, GLfloat(g_cfg.bounce_sun));
    p_glUniform1i(G.have_sun, g_b.have_sun ? 1 : 0);
    p_glDrawArrays(GL_TRIANGLES, 0, 3);
    }

    // blur, half res: gi -> gi2 (horizontal) -> gi (vertical), repeated
    if (g_cfg.bounce_blur > 0) {
        auto& Bl = g_b.blur;
        use_original(Bl.id);
        p_glUniform1i(Bl.u("gb_src"), g_units - 3);
        for (int it = 0; it < g_cfg.bounce_blur; ++it) {
            p_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g_b.fbo_gi2);
            bind_unit(0, g_b.tex_gi);
            { const GLint d[2] = {1, 0}; p_glUniform2iv(Bl.u("gb_dir"), 1, d); }
            p_glDrawArrays(GL_TRIANGLES, 0, 3);
            p_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g_b.fbo_gi);
            bind_unit(0, g_b.tex_gi2);
            { const GLint d[2] = {0, 1}; p_glUniform2iv(Bl.u("gb_dir"), 1, d); }
            p_glDrawArrays(GL_TRIANGLES, 0, 3);
        }
    }

    // apply, full res, added into the lit target
    p_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g_b.fbo_lit);
    p_glViewport(0, 0, g_b.vp_w, g_b.vp_h);
    if (!g_cfg.bounce_debug) {
        p_glEnable(GL_BLEND);
        p_glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
        p_glBlendFuncSeparate(GL_ONE, GL_ONE, GL_ZERO, GL_ONE);
    }
    auto& A = g_b.apply;
    use_original(A.id);
    bind_unit(0, g_b.tex_gi);
    bind_unit(1, g_b.gdepth);
    bind_unit(2, g_b.gcolor);
    p_glUniform1i(A.gi, g_units - 3);
    p_glUniform1i(A.depth, g_units - 4);
    p_glUniform1i(A.color, g_units - 5);
    p_glUniform1f(A.strength, GLfloat(g_cfg.bounce_strength));
    p_glUniform1i(A.debug, g_cfg.bounce_debug ? 1 : 0);
    p_glDrawArrays(GL_TRIANGLES, 0, 3);

#if GLASS_DEV
    gpu_timer_end();
    bounce_count_bad();
    if (g_b.probe_pending) {
        g_b.probe_pending = false;
        bounce_probe();
    }
#endif
    st.restore();
    use_original(current);
    if (g_b.runs++ == 0)
        swlog("bounce: first frame done (lit target %u, %dx%d, ran before program %u)", g_b.lit_tex, g_b.vp_w, g_b.vp_h, current);
}

// Called from the glUseProgram hook after the real call, with the program's kind.
void bounce_on_use(GLuint p, Kind kind)
{
    if (g_b.frame != g_frame) { // new frame
        g_b.frame = g_frame;
        g_b.stage = 0;
        g_b.prev_max = g_b.cur_max;
        g_b.cur_max = 0;
    }
    if (g_b.stage == 1 && p != g_b.sun_prog) {
        auto sun = g_progs.find(g_b.sun_prog);
        if (sun != g_progs.end()) bounce_sun_ends(sun->second);
        else g_b.stage = 0;
    }
    if (kind == Kind::SunLight) {
        bounce_sun_begins(p);
        return;
    }
    // Program 0 is the game unbinding between passes (it does that after the sun pass): not the end of the lights.
    if (g_b.stage == 2 && p != 0 && kind != Kind::LocalLight && kind != Kind::Stars && !g_b.broken) bounce_run(p);
}

#if GLASS_DEV
// ---- frame trace (development build: maps the game's render passes) ----------------------------------------
// With [debug] trace=1, Ctrl+Shift+F9 records trace_frames frames: every glUseProgram with the draws made under it,
// the framebuffer they draw into (its texture attachments), the textures bound to each sampler at the first draw,
// plus the game's clears, blits and copies. Written to <mod folder>/glass_trace/frames.txt, with every traced
// program's shader sources next to it (prog_<id>.vert/.frag) so tools/name_trace.py can name them after rom files.
// Read-only: it only queries GL state, and restores the active texture unit it touches.
constexpr GLenum GL_TEXTURE_BINDING_CUBE_MAP = 0x8514, GL_TEXTURE_BINDING_3D = 0x806A,
                 GL_TEXTURE_BINDING_2D_ARRAY = 0x8C1D, GL_TEXTURE_BINDING_2D_MULTISAMPLE = 0x9104,
                 GL_DEPTH_ATTACHMENT = 0x8D00, GL_RENDERBUFFER = 0x8D41, GL_TEXTURE_WIDTH = 0x1000,
                 GL_TEXTURE_HEIGHT = 0x1001, GL_TEXTURE_INTERNAL_FORMAT = 0x1003;

struct TraceSampler { std::string name; GLint location; GLenum binding; };
struct TraceProg { std::vector<TraceSampler> samplers; };

struct Trace {
    bool armed = false, active = false, key_down = false;
    int frames_left = 0;
    uint64_t seq = 0;
    std::string out;                                  // whole trace, written at the end
    std::unordered_map<GLuint, TraceProg> progs;      // programs seen in this trace
    std::vector<GLuint> textures;                     // every texture id mentioned (sizes listed at the end)
    // the open program use
    GLuint prog = 0;
    bool use_open = false, state_logged = false;
    uint64_t draws = 0, verts = 0;
    std::string state;                                // fbo/viewport/targets/samplers at its first draw
} g_tr;

std::wstring trace_dir() { return std::wstring(mod_dir()) + L"\\glass_trace"; }

void trace_note_tex(GLuint t)
{
    if (t && std::find(g_tr.textures.begin(), g_tr.textures.end(), t) == g_tr.textures.end()) g_tr.textures.push_back(t);
}

GLenum sampler_binding(GLenum type)
{
    switch (type) {
    case 0x8B5E: case 0x8B62: case 0x8DCA: case 0x8DD2: return GL_TEXTURE_BINDING_2D;   // 2D, 2DShadow, i/u 2D
    case 0x8B60: case 0x8DC5: return GL_TEXTURE_BINDING_CUBE_MAP;                     // cube, cube shadow
    case 0x8B5F: return GL_TEXTURE_BINDING_3D;
    case 0x8DC1: case 0x8DC4: return GL_TEXTURE_BINDING_2D_ARRAY;                     // 2D array (+shadow)
    case 0x9108: return GL_TEXTURE_BINDING_2D_MULTISAMPLE;
    default: return 0;
    }
}

void write_text(const std::wstring& path, const std::string& text)
{
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"wb") != 0 || !f) return;
    fwrite(text.data(), 1, text.size(), f);
    fclose(f);
}

// First time a program shows up in this trace: list its samplers and dump its sources.
TraceProg& trace_prog(GLuint p)
{
    auto it = g_tr.progs.find(p);
    if (it != g_tr.progs.end()) return it->second;
    TraceProg tp;
    GLint n = 0;
    p_glGetProgramiv(p, GL_ACTIVE_UNIFORMS, &n);
    for (GLint u = 0; u < n; ++u) {
        char name[256];
        GLsizei len = 0;
        GLint size = 0;
        GLenum type = 0;
        p_glGetActiveUniform(p, GLuint(u), sizeof name, &len, &size, &type, name);
        GLenum b = sampler_binding(type);
        if (!b) continue;
        std::string s(name, len);
        tp.samplers.push_back({s, p_glGetUniformLocation(p, s.c_str()), b});
    }
    GLint count = 0;
    GLuint shaders[4] = {};
    p_glGetAttachedShaders(p, 4, &count, shaders);
    for (GLint k = 0; k < count; ++k) {
        GLint type = 0;
        p_glGetShaderiv(shaders[k], GL_SHADER_TYPE, &type);
        const wchar_t* ext = type == GLint(GL_FRAGMENT_SHADER) ? L"frag" : type == GLint(GL_VERTEX_SHADER) ? L"vert" : L"other";
        write_text(trace_dir() + L"\\prog_" + std::to_wstring(p) + L"." + ext, shader_source(shaders[k]));
    }
    return g_tr.progs.emplace(p, std::move(tp)).first->second;
}

std::string fbo_targets(GLint fbo)
{
    if (fbo == 0) return "default";
    std::string s;
    auto one = [&](GLenum att, const char* label) {
        GLint type = 0, name = 0;
        p_glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, att, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &type);
        if (type == GLint(GL_NONE)) return;
        p_glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, att, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &name);
        if (type == GLint(GL_TEXTURE)) trace_note_tex(GLuint(name));
        char buf[64];
        snprintf(buf, sizeof buf, "%s%s=%s%d", s.empty() ? "" : ",", label, type == GLint(GL_RENDERBUFFER) ? "rb" : "t", name);
        s += buf;
    };
    for (int k = 0; k < 8; ++k) {
        char label[8];
        snprintf(label, sizeof label, "c%d", k);
        one(GL_COLOR_ATTACHMENT0 + GLenum(k), label);
    }
    one(GL_DEPTH_ATTACHMENT, "d");
    return s;
}

// State at the first draw of a program use (the game binds textures after glUseProgram).
void trace_capture_state()
{
    GLint fbo = 0, vp[4] = {};
    p_glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &fbo);
    p_glGetIntegerv(GL_VIEWPORT, vp);
    char head[96];
    snprintf(head, sizeof head, "fbo=%d vp=%dx%d out=[", fbo, vp[2], vp[3]);
    std::string s = head + fbo_targets(fbo) + "] in=[";
    if (g_tr.prog) {
        TraceProg& tp = trace_prog(g_tr.prog);
        GLint active = 0;
        p_glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
        bool first = true;
        for (const auto& sm : tp.samplers) {
            GLint unit = -1, tex = 0;
            p_glGetUniformiv(g_tr.prog, sm.location, &unit);
            if (unit < 0 || unit >= g_units) continue;
            p_glActiveTexture(GL_TEXTURE0 + GLenum(unit));
            p_glGetIntegerv(sm.binding, &tex);
            if (sm.binding == GL_TEXTURE_BINDING_2D) trace_note_tex(GLuint(tex));
            s += (first ? "" : ",") + sm.name + "=t" + std::to_string(tex);
            first = false;
        }
        p_glActiveTexture(GLenum(active));
    }
    g_tr.state = s + "]";
}

void trace_close_use()
{
    if (!g_tr.use_open) return;
    char buf[96];
    snprintf(buf, sizeof buf, "U %llu prog=%u draws=%llu verts=%llu ", static_cast<unsigned long long>(g_tr.seq++), g_tr.prog,
             static_cast<unsigned long long>(g_tr.draws), static_cast<unsigned long long>(g_tr.verts));
    g_tr.out += buf + g_tr.state + "\n";
    g_tr.use_open = false;
}

void trace_on_use(GLuint p)
{
    trace_close_use();
    g_tr.prog = p;
    g_tr.use_open = true;
    g_tr.state_logged = false;
    g_tr.draws = g_tr.verts = 0;
    g_tr.state = "no draws";
    if (p) trace_prog(p);
}

void trace_on_draw(uint64_t verts)
{
    if (!g_tr.active || GetCurrentThreadId() != g_render_thread) return;
    if (!g_tr.use_open) trace_on_use(g_prev_program);
    if (!g_tr.state_logged) {
        trace_capture_state();
        g_tr.state_logged = true;
    }
    ++g_tr.draws;
    g_tr.verts += verts;
}

void trace_event(const char* fmt, ...)
{
    if (!g_tr.active || GetCurrentThreadId() != g_render_thread) return;
    trace_close_use(); // keep the order: the event comes after the draws before it
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    g_tr.out += buf;
    g_tr.out += '\n';
    if (g_prev_program) { // draws after the event still belong to the current program
        g_tr.use_open = true;
        g_tr.prog = g_prev_program;
        g_tr.state_logged = false;
        g_tr.draws = g_tr.verts = 0;
        g_tr.state = "no draws";
    }
}

void trace_finish()
{
    trace_close_use();
    g_tr.out += "\n# textures: id width height internal_format\n";
    for (GLuint t : g_tr.textures) {
        GLint w = 0, h = 0, fmt = 0;
        if (p_glGetTextureLevelParameteriv) {
            p_glGetTextureLevelParameteriv(t, 0, GL_TEXTURE_WIDTH, &w);
            p_glGetTextureLevelParameteriv(t, 0, GL_TEXTURE_HEIGHT, &h);
            p_glGetTextureLevelParameteriv(t, 0, GL_TEXTURE_INTERNAL_FORMAT, &fmt);
        }
        char buf[96];
        snprintf(buf, sizeof buf, "T t%u %d %d 0x%x\n", t, w, h, GLuint(fmt));
        g_tr.out += buf;
    }
    write_text(trace_dir() + L"\\frames.txt", g_tr.out);
    swlog("frame trace written: %zu programs, %zu textures, %zu bytes", g_tr.progs.size(), g_tr.textures.size(),
          g_tr.out.size());
    g_tr = Trace{};
}

// Called at each present.
void trace_tick()
{
    bool mine = false;
    if (HWND fg = GetForegroundWindow()) {
        DWORD pid = 0;
        GetWindowThreadProcessId(fg, &pid);
        mine = pid == GetCurrentProcessId();
    }
    bool down = mine && (GetAsyncKeyState(VK_CONTROL) & 0x8000) && (GetAsyncKeyState(VK_SHIFT) & 0x8000) &&
                (GetAsyncKeyState(VK_F9) & 0x8000);
    if (down && !g_tr.key_down && !g_tr.active) g_tr.armed = true;
    g_tr.key_down = down;

    if (g_tr.active) {
        trace_close_use();
        if (--g_tr.frames_left <= 0) {
            trace_finish();
            mod_status("Frame trace saved to the mod folder's glass_trace");
            return;
        }
    } else if (g_tr.armed) {
        g_tr.armed = false;
        g_tr.active = true;
        g_tr.frames_left = g_cfg.trace_frames;
        CreateDirectoryW(trace_dir().c_str(), nullptr);
        swlog("frame trace started (%d frames)", g_cfg.trace_frames);
    }
    if (g_tr.active) {
        char buf[64];
        snprintf(buf, sizeof buf, "F %llu", static_cast<unsigned long long>(g_frame));
        g_tr.out += buf;
        g_tr.out += '\n';
        if (g_prev_program) trace_on_use(g_prev_program); // a program stays current across the frame edge
    }
}

glDrawArrays_t g_orig_draw_arrays = nullptr;
glDrawElements_t g_orig_draw_elements = nullptr;
glDrawArraysInstanced_t g_orig_draw_arrays_inst = nullptr;
glDrawElementsInstanced_t g_orig_draw_elements_inst = nullptr;
glDrawElementsBaseVertex_t g_orig_draw_elements_bv = nullptr;
glDrawRangeElements_t g_orig_draw_range = nullptr;
glClear_t g_orig_clear = nullptr;
glBlitFramebuffer_t g_orig_blit = nullptr;
glCopyTexSubImage2D_t g_orig_copy_tex = nullptr;

void WINAPI draw_arrays_detour(GLenum m, GLint f, GLsizei c) { trace_on_draw(uint64_t(c)); g_orig_draw_arrays(m, f, c); }
void WINAPI draw_elements_detour(GLenum m, GLsizei c, GLenum t, const void* i) { trace_on_draw(uint64_t(c)); g_orig_draw_elements(m, c, t, i); }
void WINAPI draw_arrays_inst_detour(GLenum m, GLint f, GLsizei c, GLsizei n) { trace_on_draw(uint64_t(c) * uint64_t(n)); g_orig_draw_arrays_inst(m, f, c, n); }
void WINAPI draw_elements_inst_detour(GLenum m, GLsizei c, GLenum t, const void* i, GLsizei n) { trace_on_draw(uint64_t(c) * uint64_t(n)); g_orig_draw_elements_inst(m, c, t, i, n); }
void WINAPI draw_elements_bv_detour(GLenum m, GLsizei c, GLenum t, const void* i, GLint b) { trace_on_draw(uint64_t(c)); g_orig_draw_elements_bv(m, c, t, i, b); }
void WINAPI draw_range_detour(GLenum m, GLuint s, GLuint e, GLsizei c, GLenum t, const void* i) { trace_on_draw(uint64_t(c)); g_orig_draw_range(m, s, e, c, t, i); }

void WINAPI clear_detour(GLbitfield mask)
{
    if (g_tr.active && GetCurrentThreadId() == g_render_thread) {
        GLint fbo = 0;
        p_glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &fbo);
        std::string t = fbo_targets(fbo);
        trace_event("C fbo=%d mask=0x%x out=[%s]", fbo, mask, t.c_str());
    }
    g_orig_clear(mask);
}

void WINAPI blit_detour(GLint sx0, GLint sy0, GLint sx1, GLint sy1, GLint dx0, GLint dy0, GLint dx1, GLint dy1, GLbitfield mask,
                        GLenum filter)
{
    if (g_tr.active && GetCurrentThreadId() == g_render_thread) {
        GLint rf = 0, df = 0;
        p_glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &rf);
        p_glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &df);
        std::string dt = fbo_targets(df);
        trace_event("B read_fbo=%d draw_fbo=%d %dx%d->%dx%d mask=0x%x out=[%s]", rf, df, sx1 - sx0, sy1 - sy0, dx1 - dx0,
                    dy1 - dy0, mask, dt.c_str());
    }
    g_orig_blit(sx0, sy0, sx1, sy1, dx0, dy0, dx1, dy1, mask, filter);
}

void WINAPI copy_tex_detour(GLenum target, GLint level, GLint xo, GLint yo, GLint x, GLint y, GLsizei w, GLsizei h)
{
    if (g_tr.active && GetCurrentThreadId() == g_render_thread) {
        GLint rf = 0, tex = 0;
        p_glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &rf);
        p_glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex);
        trace_note_tex(GLuint(tex));
        trace_event("K copy read_fbo=%d -> t%d %dx%d", rf, tex, w, h);
    }
    g_orig_copy_tex(target, level, xo, yo, x, y, w, h);
}

// Hooks the draw/clear/blit/copy entry points the game may use. GL 1.1 ones come from opengl32's exports (the game
// imports them), the rest from the driver. A function that can't be hooked is just not traced.
void install_trace_hooks()
{
    HMODULE gl = GetModuleHandleW(L"opengl32.dll");
    int ok = 0, tried = 0;
    auto hook = [&](void* target, void* detour, void** orig, const char* name) {
        ++tried;
        if (target && hook_address(reinterpret_cast<uintptr_t>(target), detour, orig)) {
            ++ok;
            return true;
        }
        swlog("trace: couldn't hook %s", name);
        return false;
    };
    hook(reinterpret_cast<void*>(GetProcAddress(gl, "glDrawArrays")), reinterpret_cast<void*>(&draw_arrays_detour), reinterpret_cast<void**>(&g_orig_draw_arrays), "glDrawArrays");
    hook(reinterpret_cast<void*>(GetProcAddress(gl, "glDrawElements")), reinterpret_cast<void*>(&draw_elements_detour), reinterpret_cast<void**>(&g_orig_draw_elements), "glDrawElements");
    hook(reinterpret_cast<void*>(GetProcAddress(gl, "glClear")), reinterpret_cast<void*>(&clear_detour), reinterpret_cast<void**>(&g_orig_clear), "glClear");
    hook(reinterpret_cast<void*>(GetProcAddress(gl, "glCopyTexSubImage2D")), reinterpret_cast<void*>(&copy_tex_detour), reinterpret_cast<void**>(&g_orig_copy_tex), "glCopyTexSubImage2D");
    hook(gl_proc("glDrawArraysInstanced"), reinterpret_cast<void*>(&draw_arrays_inst_detour), reinterpret_cast<void**>(&g_orig_draw_arrays_inst), "glDrawArraysInstanced");
    hook(gl_proc("glDrawElementsInstanced"), reinterpret_cast<void*>(&draw_elements_inst_detour), reinterpret_cast<void**>(&g_orig_draw_elements_inst), "glDrawElementsInstanced");
    hook(gl_proc("glDrawElementsBaseVertex"), reinterpret_cast<void*>(&draw_elements_bv_detour), reinterpret_cast<void**>(&g_orig_draw_elements_bv), "glDrawElementsBaseVertex");
    hook(gl_proc("glDrawRangeElements"), reinterpret_cast<void*>(&draw_range_detour), reinterpret_cast<void**>(&g_orig_draw_range), "glDrawRangeElements");
    if (hook(reinterpret_cast<void*>(p_glBlitFramebuffer), reinterpret_cast<void*>(&blit_detour), reinterpret_cast<void**>(&g_orig_blit), "glBlitFramebuffer"))
        p_glBlitFramebuffer = g_orig_blit; // the mod's own scene copy must not show up in the trace
    p_glGetTextureLevelParameteriv = reinterpret_cast<glGetTextureLevelParameteriv_t>(gl_proc("glGetTextureLevelParameteriv"));
    swlog("trace hooks: %d of %d installed; Ctrl+Shift+F9 records %d frames", ok, tried, g_cfg.trace_frames);
}

#endif // GLASS_DEV

// ---- hooks --------------------------------------------------------------------------------------------------
glUseProgram_t g_orig_use = nullptr;
glDeleteProgram_t g_orig_delete = nullptr;

void WINAPI use_program_detour(GLuint p)
{
    g_orig_use(p);
    if (GetCurrentThreadId() != g_render_thread) return;
    ++g_calls;
#if GLASS_DEV
    if (g_tr.active) trace_on_use(p);
#endif

    if (g_prev_program && g_prev_program != p) {
        auto prev = g_progs.find(g_prev_program);
        if (prev != g_progs.end() && prev->second.kind == Kind::Ocean) capture_from_ocean(prev->second, g_prev_program);
    }
    g_prev_program = p;
    if (!p) {
        if (g_cfg.bounce) bounce_on_use(0, Kind::Other);
        return;
    }

    auto it = g_progs.find(p);
    if (it == g_progs.end()) it = g_progs.emplace(p, classify(p)).first;
    Kind kind = it->second.kind;
    if (g_cfg.bounce) bounce_on_use(p, kind);
    if (kind == Kind::Glass) prepare_glass_draw();
}

void use_original(GLuint p) { g_orig_use(p); }

void WINAPI delete_program_detour(GLuint p)
{
    if (GetCurrentThreadId() == g_render_thread) {
        g_progs.erase(p);
        if (g_prev_program == p) g_prev_program = 0;
    }
    g_orig_delete(p);
}

bool g_hooked = false, g_hook_failed = false;
uint64_t g_status_frame = 0;

void report_status()
{
    if (g_hook_failed) return;
    if (!g_calls) {
        mod_status("Waiting: no glUseProgram calls seen yet");
        return;
    }
    const char* bounce = !g_cfg.bounce                     ? ""
                         : g_b.broken || g_b.lit_failed ? ", bounce light off (error, see log)"
                         : g_b.runs                     ? ", bounce light on"
                                                        : ", bounce light waiting";
    if (g_patched == 0 && g_failed > 0) {
        mod_status("Glass reflections off: glass shader couldn't be patched (see log)%s", bounce);
        return;
    }
    if (g_patched == 0) {
        mod_status(g_cfg.enabled ? "OK - waiting for glass to be drawn%s" : "OK - glass reflections off in settings%s", bounce);
        return;
    }
    mod_status("OK - %d glass shader%s reflecting%s%s%s", g_patched, g_patched == 1 ? "" : "s",
               g_view_z_tex ? "" : " (no depth yet: sky only)", g_cfg.debug ? ", debug colours on" : "", bounce);
}

void present(HDC)
{
    ++g_frame;
    if (!g_hooked && !g_hook_failed) {
        g_render_thread = GetCurrentThreadId();
        p_glGetIntegerv = reinterpret_cast<glGetIntegerv_t>(gl_proc("glGetIntegerv"));
        if (!load_gl()) {
            g_hook_failed = true;
            mod_status("Off: GL functions missing");
            return;
        }
        p_glGetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, &g_units);
        if (g_units < 16) {
            g_hook_failed = true;
            mod_status("Off: too few texture units (%d)", g_units);
            return;
        }
        bool ok = hook_address(reinterpret_cast<uintptr_t>(p_glUseProgram), reinterpret_cast<void*>(&use_program_detour),
                               reinterpret_cast<void**>(&g_orig_use)) &&
                  hook_address(reinterpret_cast<uintptr_t>(p_glDeleteProgram),
                               reinterpret_cast<void*>(&delete_program_detour), reinterpret_cast<void**>(&g_orig_delete));
        if (!ok) {
            g_hook_failed = true;
            swlog("couldn't hook glUseProgram/glDeleteProgram at %p/%p", reinterpret_cast<void*>(p_glUseProgram),
                  reinterpret_cast<void*>(p_glDeleteProgram));
            mod_status("Off: couldn't hook the GL driver");
            return;
        }
        g_hooked = true;
#if GLASS_DEV
        if (g_cfg.trace) install_trace_hooks();
#endif
        swlog("hooked glUseProgram %p, glDeleteProgram %p; %d texture units, glass uses %d and %d, bounce light %d to %d",
              reinterpret_cast<void*>(p_glUseProgram), reinterpret_cast<void*>(p_glDeleteProgram), g_units,
              g_units - 2, g_units - 1, g_units - 7, g_units - 3);
        report_status();
        return;
    }
#if GLASS_DEV
    if (g_cfg.trace) trace_tick();
    if (g_frame % 15 == 0) live_tick();
    gpu_timer_report();
    const bool tracing = g_tr.active;
#else
    const bool tracing = false;
#endif
    if (g_frame - g_status_frame >= 120 && !tracing) {
        g_status_frame = g_frame;
        report_status();
        static uint64_t last_logged = 0;
        if (g_frame - last_logged >= 3600) {
            last_logged = g_frame;
            swlog("frame %llu: %llu glUseProgram calls, %llu glass uses, %d patched, view-z %u",
                  static_cast<unsigned long long>(g_frame), static_cast<unsigned long long>(g_calls),
                  static_cast<unsigned long long>(g_glass_uses), g_patched, g_view_z_tex);
        }
    }
}

bool setup()
{
    g_cfg.enabled = swml2::boolean(L"glass", L"enabled", true);
#if GLASS_DEV
    g_cfg.debug = swml2::boolean(L"glass", L"debug", false);
#endif
    g_cfg.f0 = swml2::number(L"glass", L"f0", 0.04, 0.0, 1.0);
    g_cfg.max_distance = swml2::number(L"glass", L"max_distance", 150.0, 20.0, 500.0);
    g_cfg.steps = int(swml2::integer(L"glass", L"steps", 28, 8, 64));
    g_cfg.bounce = swml2::boolean(L"bounce", L"enabled", false);
#if GLASS_DEV
    g_cfg.bounce_debug = swml2::boolean(L"bounce", L"debug", false);
#endif
    g_cfg.bounce_strength = swml2::number(L"bounce", L"strength", 12.0, 0.0, 50.0);
    g_cfg.bounce_radius = swml2::number(L"bounce", L"radius", 12.0, 0.5, 30.0);
    g_cfg.bounce_sun = swml2::number(L"bounce", L"sun", 0.0, 0.0, 1.0);
    g_cfg.bounce_samples = int(swml2::integer(L"bounce", L"samples", 12, 4, 32));
    g_cfg.bounce_mode = int(swml2::integer(L"bounce", L"mode", 1, 0, 1));
    g_cfg.bounce_shadows = int(swml2::integer(L"bounce", L"shadows", 6, 0, 16));
    g_cfg.bounce_blur = int(swml2::integer(L"bounce", L"blur", 1, 0, 3));
    swlog("bounce: enabled=%d mode=%d strength=%.2f radius=%.1f sun=%.2f shadows=%d blur=%d samples=%d", g_cfg.bounce,
          g_cfg.bounce_mode, g_cfg.bounce_strength, g_cfg.bounce_radius, g_cfg.bounce_sun, g_cfg.bounce_shadows,
          g_cfg.bounce_blur, g_cfg.bounce_samples);
#if GLASS_DEV
    g_cfg.trace = swml2::boolean(L"debug", L"trace", false);
    g_cfg.trace_frames = int(swml2::integer(L"debug", L"trace_frames", 2, 1, 10));
    swlog("development build: debug views, live.ini tuning and frame trace compiled in (glass debug=%d, bounce debug=%d, "
          "trace=%d, trace_frames=%d)", g_cfg.debug, g_cfg.bounce_debug, g_cfg.trace, g_cfg.trace_frames);
#endif
    swlog("settings: enabled=%d f0=%.3f max_distance=%.0f steps=%d", g_cfg.enabled, g_cfg.f0, g_cfg.max_distance,
          g_cfg.steps);
    present_add_callback(&present);
    mod_status("Waiting for the first frame");
    return true;
}
ModSetup registration{setup};

} // namespace
