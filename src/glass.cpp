// Glass Reflections: screen-space reflections on Stormworks glass.
//
// Vanilla glass.glslf / glass_anim.glslf reflect a two-colour sky gradient. A shader-only mod can't do better: the
// game doesn't bind a scene or depth texture for the glass pass (tested 2026-12-04, vault note
// reference-stormworks-reflections-feasibility). So this mod does it from the GL side:
//
// 1. glUseProgram is hooked (driver entry, resolved on the render thread at the first present).
// 2. The first time a program is used, its shader sources are read back. If it is vanilla glass, the fragment shader
//    gets the reflection march and the program is relinked under the SAME id. The game cached its uniform locations
//    and set some values once, so every original uniform is pinned to its old location (explicit locations) and its
//    value restored; attribute and output locations are re-bound. Any mismatch reverts to the original shaders.
// 3. When the ocean program stops being used, the texture on its texture_depth unit is remembered: that is the
//    g-buffer's view-space z, which the march needs.
// 4. Each time a patched glass program is used: once per frame per target, the colour buffer it's drawing into is
//    blitted to our own texture (the lit scene so far), and that plus the view-z texture are bound on two spare units.
//
// Everything runs on the render thread. Nothing here touches game memory.
//
// No exe addresses, offsets or byte checks: the only game-specific facts are the shader texts matched below
// (rom/graphics/shaders glass.glslf, glass_anim.glslf, ocean.glslf) and the uniform/attribute names the game
// registers for those programs. Rechecked for build 0x6b17ced0 (v1.15.28): shader files unchanged since 2025-10-04,
// every needle still present once, and the exe registers the same names for glass, glass_anim and ocean as on
// 0x6b0b0b98. That build adds an editor_glass material (editor-style vertexPosition_in names, not matched here).
#include "hooks.h"
#include "log.h"
#include "present.h"
#include "sdk.h"
#include "sdk_v2.hpp"

#include <windows.h>
#include <algorithm>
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

// uniform types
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

// ---- settings -----------------------------------------------------------------------------------------------
struct Settings {
    bool enabled = true;
    bool debug = false;
    double f0 = 0.04;
    double max_distance = 150.0;
    int steps = 28;
} g_cfg;

// ---- the reflection code spliced into vanilla glass ----------------------------------------------------------
// Inserted after sky_color(). Same logic as the shader-only test (random_idk/realistic_surfaces_backups/
// glass_ssr_tools/glass_ssr_block.glsl), with the textures renamed so they can't collide with a game uniform.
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
enum class Kind { Other, Glass, GlassFailed, Ocean };
struct Prog {
    Kind kind = Kind::Other;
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
GLuint g_scene_tex = 0, g_scene_fbo = 0;
int g_scene_w = 0, g_scene_h = 0;
uint64_t g_copied_frame = ~0ull;
GLint g_copied_fbo = -1;
bool g_feedback_logged = false;
uint64_t g_glass_uses = 0, g_calls = 0;

bool ensure_scene_target(int w, int h)
{
    if (g_scene_tex && w == g_scene_w && h == g_scene_h) return true;
    GLint active = 0, bound = 0, draw = 0;
    p_glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
    p_glActiveTexture(GL_TEXTURE0 + GLenum(g_units - 2));
    p_glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
    if (!g_scene_tex) p_glGenTextures(1, &g_scene_tex);
    p_glBindTexture(GL_TEXTURE_2D, g_scene_tex);
    p_glTexImage2D(GL_TEXTURE_2D, 0, GLint(GL_RGBA16F), w, h, 0, GL_RGBA, GL_HALF_FLOAT, nullptr);
    p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    p_glBindTexture(GL_TEXTURE_2D, GLuint(bound));
    p_glActiveTexture(GLenum(active));

    p_glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
    if (!g_scene_fbo) p_glGenFramebuffers(1, &g_scene_fbo);
    p_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g_scene_fbo);
    p_glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_scene_tex, 0);
    GLenum st = p_glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER);
    p_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, GLuint(draw));
    if (st != GL_FRAMEBUFFER_COMPLETE) {
        swlog("scene copy target incomplete (0x%x)", st);
        return false;
    }
    g_scene_w = w;
    g_scene_h = h;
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
        swlog("view-z texture %u (ocean unit %d)", GLuint(tex), unit);
        g_view_z_tex = GLuint(tex);
    }
}

// ---- hooks --------------------------------------------------------------------------------------------------
glUseProgram_t g_orig_use = nullptr;
glDeleteProgram_t g_orig_delete = nullptr;

void WINAPI use_program_detour(GLuint p)
{
    g_orig_use(p);
    if (GetCurrentThreadId() != g_render_thread) return;
    ++g_calls;

    if (g_prev_program && g_prev_program != p) {
        auto prev = g_progs.find(g_prev_program);
        if (prev != g_progs.end() && prev->second.kind == Kind::Ocean) capture_from_ocean(prev->second, g_prev_program);
    }
    g_prev_program = p;
    if (!p) return;

    auto it = g_progs.find(p);
    if (it == g_progs.end()) it = g_progs.emplace(p, classify(p)).first;
    if (it->second.kind == Kind::Glass) prepare_glass_draw();
}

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
    if (g_patched == 0 && g_failed > 0) {
        mod_status("Off: glass shader couldn't be patched (see log)");
        return;
    }
    if (g_patched == 0) {
        mod_status(g_cfg.enabled ? "OK - waiting for glass to be drawn" : "OK - disabled in settings");
        return;
    }
    mod_status("OK - %d glass shader%s reflecting%s%s", g_patched, g_patched == 1 ? "" : "s",
               g_view_z_tex ? "" : " (no depth yet: sky only)", g_cfg.debug ? ", debug colours on" : "");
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
        swlog("hooked glUseProgram %p, glDeleteProgram %p; %d texture units, using %d and %d",
              reinterpret_cast<void*>(p_glUseProgram), reinterpret_cast<void*>(p_glDeleteProgram), g_units,
              g_units - 2, g_units - 1);
        report_status();
        return;
    }
    if (g_frame - g_status_frame >= 120) {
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
    g_cfg.debug = swml2::boolean(L"glass", L"debug", false);
    g_cfg.f0 = swml2::number(L"glass", L"f0", 0.04, 0.0, 1.0);
    g_cfg.max_distance = swml2::number(L"glass", L"max_distance", 150.0, 20.0, 500.0);
    g_cfg.steps = int(swml2::integer(L"glass", L"steps", 28, 8, 64));
    swlog("settings: enabled=%d debug=%d f0=%.3f max_distance=%.0f steps=%d", g_cfg.enabled, g_cfg.debug, g_cfg.f0,
          g_cfg.max_distance, g_cfg.steps);
    present_add_callback(&present);
    mod_status("Waiting for the first frame");
    return true;
}
ModSetup registration{setup};

} // namespace
