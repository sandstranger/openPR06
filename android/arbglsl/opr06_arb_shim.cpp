/*
 * The ARB programs on GLSL ES of their own: see opr06_arb_shim.h.
 */
#include "opr06_arb_shim.h"

#include "glad.h"
#include "opr06_arb_glsl.h"
#include "opr06_etc2.h"
#include "opr06_texture_cache.h"

#include <SDL3/SDL_system.h>
#include <android/log.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#define OPR06_ARB_LOG(...) __android_log_print(ANDROID_LOG_INFO, "openPR06", __VA_ARGS__)
#define OPR06_ARB_WARN(...) __android_log_print(ANDROID_LOG_WARN, "openPR06", __VA_ARGS__)

namespace opr06arb {
namespace {

// the shader cache's entries: the kind in its width field, the converter's version in its height
enum : int { KIND_VERTEX_GLSL = 1, KIND_FRAGMENT_GLSL = 2, KIND_BINARY = 3 };
// Bump when a program is made differently from the same GLSL (the binaries' keys)
const uint32_t SHIM_VERSION = 1;
const uint64_t DISK_CACHE_BYTES = 64ull * 1024 * 1024;
const size_t RAM_CACHE_BYTES = sizeof(void *) >= 8 ? 8u * 1024 * 1024 : 2u * 1024 * 1024;
// GL's minimum attribute stack depth
const int ATTRIB_STACK_DEPTH = 16;
// the alpha test variants of a pair: [0] none (and GL_ALWAYS), [1 + n] GL_NEVER + n up to GL_GEQUAL
const int VARIANTS = 8;
// gl4es' program in use, not known (a program of ours deleted while in use)
const GLuint UNKNOWN_PROGRAM = ~0u;

// gl4es' functions behind the replaced glad pointers
struct RealFunctions {
    PFNGLBINDPROGRAMARBPROC BindProgramARB;
    PFNGLPROGRAMSTRINGARBPROC ProgramStringARB;
    PFNGLDELETEPROGRAMSARBPROC DeleteProgramsARB;
    PFNGLPROGRAMENVPARAMETER4FARBPROC ProgramEnvParameter4fARB;
    PFNGLPROGRAMENVPARAMETER4FVARBPROC ProgramEnvParameter4fvARB;
    PFNGLPROGRAMENVPARAMETER4DARBPROC ProgramEnvParameter4dARB;
    PFNGLPROGRAMENVPARAMETER4DVARBPROC ProgramEnvParameter4dvARB;
    PFNGLPROGRAMLOCALPARAMETER4FARBPROC ProgramLocalParameter4fARB;
    PFNGLPROGRAMLOCALPARAMETER4FVARBPROC ProgramLocalParameter4fvARB;
    PFNGLPROGRAMLOCALPARAMETER4DARBPROC ProgramLocalParameter4dARB;
    PFNGLPROGRAMLOCALPARAMETER4DVARBPROC ProgramLocalParameter4dvARB;
    PFNGLENABLEPROC Enable;
    PFNGLDISABLEPROC Disable;
    PFNGLISENABLEDPROC IsEnabled;
    PFNGLALPHAFUNCPROC AlphaFunc;
    PFNGLPUSHATTRIBPROC PushAttrib;
    PFNGLPOPATTRIBPROC PopAttrib;
    PFNGLUSEPROGRAMPROC UseProgram;
    PFNGLUSEPROGRAMOBJECTARBPROC UseProgramObjectARB;
    PFNGLGETINTEGERVPROC GetIntegerv;
    PFNGLGETSTRINGPROC GetString;
    PFNGLGETHANDLEARBPROC GetHandleARB;
    PFNGLDRAWARRAYSPROC DrawArrays;
    PFNGLDRAWARRAYSEXTPROC DrawArraysEXT;
    PFNGLDRAWELEMENTSPROC DrawElements;
    PFNGLDRAWRANGEELEMENTSPROC DrawRangeElements;
    PFNGLDRAWRANGEELEMENTSEXTPROC DrawRangeElementsEXT;
    PFNGLMULTIDRAWARRAYSPROC MultiDrawArrays;
    PFNGLMULTIDRAWARRAYSEXTPROC MultiDrawArraysEXT;
    PFNGLMULTIDRAWELEMENTSPROC MultiDrawElements;
    PFNGLMULTIDRAWELEMENTSEXTPROC MultiDrawElementsEXT;
    PFNGLDRAWELEMENTSBASEVERTEXPROC DrawElementsBaseVertex;
    PFNGLDRAWRANGEELEMENTSBASEVERTEXPROC DrawRangeElementsBaseVertex;
    PFNGLDRAWELEMENTSINSTANCEDBASEVERTEXPROC DrawElementsInstancedBaseVertex;
    PFNGLMULTIDRAWELEMENTSBASEVERTEXPROC MultiDrawElementsBaseVertex;
    PFNGLDRAWARRAYSINSTANCEDARBPROC DrawArraysInstancedARB;
    PFNGLDRAWELEMENTSINSTANCEDARBPROC DrawElementsInstancedARB;
    PFNGLMULTIDRAWELEMENTSINDIRECTPROC MultiDrawElementsIndirect;
    PFNGLBEGINPROC Begin;
    PFNGLCALLLISTPROC CallList;
    PFNGLCALLLISTSPROC CallLists;
    PFNGLDRAWPIXELSPROC DrawPixels;
};

RealFunctions real;

struct Vec4 {
    float v[4];
};

// an ARB program object of the renderer's (a name bound to a target)
struct ArbProgram {
    GLenum target = 0;
    GLuint id = 0;
    std::string text;
    uint64_t textHash = 0;
    Program parsed;
    bool hasText = false;
    bool ours = false;            // translated: drawn with our GLSL when its pair is
    bool gl4esHasText = false;    // its text given to gl4es (gl4es draws with it)
    uint32_t revision = 0;        // a new text: the pairs made of an older one are made again
    // program.local, MAX_PARAMETERS of them once one is set; a serial per parameter (0: never set)
    std::vector<Vec4> local;
    std::vector<uint64_t> localSerial;
};

struct Pair;

// a program.env / program.local uniform of a linked program
struct Upload {
    GLint location;
    uint8_t stage;        // 0 the vertex program's, 1 the fragment program's
    ParamSource source;
    uint16_t first;
    uint16_t count;
    uint64_t uploaded;    // the newest serial of its parameters the uniform has
};

struct Variant {
    Pair *pair = nullptr;
    GLuint program = 0;
    bool tried = false;
    bool failed = false;
    std::vector<Upload> uploads;
    GLint alphaRefLocation = -1;
    float alphaRef = 0.0f;
    bool alphaRefSet = false;
    uint64_t uploadedAt = 0;    // the serial its uniforms were last brought up to
};

// a vertex program and a fragment program drawn together
struct Pair {
    ArbProgram *vp = nullptr;
    ArbProgram *fp = nullptr;
    uint32_t vpRevision = 0;
    uint32_t fpRevision = 0;
    Variant variants[VARIANTS];
};

struct AttribFrame {
    GLbitfield mask;
    bool enabled[2];
    bool alphaTest;
    GLenum alphaFunc;
    float alphaRef;
};

struct State {
    // Configure
    bool wanted = false;
    bool es3 = false;
    bool fastPrecision = false;
    // Install
    bool active = false;
    bool binaryEntryPoints = false;
    bool loggedInstall = false;
    bool cacheStarted = false;

    // the renderer's ARB state: the programs by target (0 vertex, 1 fragment), what is bound and enabled, program.env
    std::unordered_map<GLuint, std::unique_ptr<ArbProgram>> programs[2];
    ArbProgram *bound[2] = {nullptr, nullptr};
    bool enabled[2] = {false, false};
    Vec4 env[2][MAX_PARAMETERS];
    uint64_t envSerial[2][MAX_PARAMETERS];
    uint64_t serial = 0;    // a parameter's change: its serial; never reused

    std::unordered_map<uint64_t, std::unique_ptr<Pair>> pairs;
    ArbProgram *memoVp = nullptr;
    ArbProgram *memoFp = nullptr;
    Pair *memoPair = nullptr;

    // the renderer's GLSL program, and gl4es' in use
    GLuint engineProgram = 0;
    GLuint gl4esProgram = 0;
    bool gl4esProgramOurs = false;

    // the alpha test as the renderer set it, gl4es' own (-1: not known)
    bool alphaTest = false;
    GLenum alphaFunc = GL_ALWAYS;
    float alphaRef = 0.0f;
    int gl4esAlphaTest = 0;
    AttribFrame attribStack[ATTRIB_STACK_DEPTH];
    int attribDepth = 0;

    // the last glProgramStringARB was ours (no error to report) or gl4es'
    bool lastStringOurs = false;

    // the draws' choice: our variant, or gl4es (nullptr); made again when dirty
    bool dirty = true;
    Variant *current = nullptr;

    // for the log
    int translated = 0;
    int leftToGl4es = 0;
    int linked = 0;
    int fromBinary = 0;
    int failedPairs = 0;
};

State *g = nullptr;
char g_description[256] = "ARB programs: gl4es' own conversion";

int TargetIndex(const GLenum target) {
    return target == GL_VERTEX_PROGRAM_ARB ? 0 : target == GL_FRAGMENT_PROGRAM_ARB ? 1 : -1;
}

void ResetState(State &st) {
    st.programs[0].clear();
    st.programs[1].clear();
    st.bound[0] = st.bound[1] = nullptr;
    st.enabled[0] = st.enabled[1] = false;
    std::memset(st.env, 0, sizeof(st.env));
    std::memset(st.envSerial, 0, sizeof(st.envSerial));
    st.serial = 0;
    st.pairs.clear();
    st.memoVp = st.memoFp = nullptr;
    st.memoPair = nullptr;
    st.engineProgram = 0;
    st.gl4esProgram = 0;
    st.gl4esProgramOurs = false;
    st.alphaTest = false;
    st.alphaFunc = GL_ALWAYS;
    st.alphaRef = 0.0f;
    st.gl4esAlphaTest = 0;
    st.attribDepth = 0;
    st.lastStringOurs = false;
    st.dirty = true;
    st.current = nullptr;
    st.translated = st.leftToGl4es = st.linked = st.fromBinary = st.failedPairs = 0;
}

// --------------------------------------------------------------------------------------------------------------
// the caches
// --------------------------------------------------------------------------------------------------------------
opr06BlobCache *Cache() {
    opr06BlobCache &cache = opr06BlobCache::Shaders();
    if (!g->cacheStarted) {
        g->cacheStarted = true;    // tried once per GL init
        const char *root = SDL_GetAndroidCachePath();
        if (root != nullptr && root[0] != '\0') {
            cache.Init(std::string(root) + "/openpr06_shaders", DISK_CACHE_BYTES, RAM_CACHE_BYTES);
        }
    }
    return cache.IsInitialized() ? &cache : nullptr;
}

bool CachedBlob(opr06BlobCache &cache, const uint64_t key, const int kind, std::vector<uint8_t> &blob, size_t &size) {
    if (cache.TryGetFromRam(key, blob, &size)) {
        return true;
    }
    if (cache.TryGetFromDisk(key, kind, static_cast<int>(CONVERTER_VERSION), 0, blob, &size)) {
        cache.SaveToRam(key, blob.data(), size);
        return true;
    }
    return false;
}

void StoreBlob(opr06BlobCache &cache, const uint64_t key, const int kind, const void *data, const size_t size) {
    cache.SaveToRam(key, data, size);
    cache.SaveToDiskAsync(key, kind, static_cast<int>(CONVERTER_VERSION), 0, data, size);
}

// the GLSL of a program: from the cache, or written and kept
std::string Glsl(const ArbProgram &p, const uint32_t extraVaryings, const uint32_t alphaFunc) {
    const bool vertex = p.target == GL_VERTEX_PROGRAM_ARB;
    const int kind = vertex ? KIND_VERTEX_GLSL : KIND_FRAGMENT_GLSL;
    const bool fast = g->fastPrecision && !vertex;
    const uint32_t keyParts[] = {CONVERTER_VERSION, static_cast<uint32_t>(kind), g->es3 ? 300u : 100u, extraVaryings,
                                 fast ? 1u : 0u, alphaFunc};
    const uint64_t key = opr06Hash64(keyParts, sizeof(keyParts), p.textHash);
    opr06BlobCache *cache = Cache();
    if (cache != nullptr) {
        std::vector<uint8_t> blob;
        size_t size = 0;
        if (CachedBlob(*cache, key, kind, blob, size) && size > 0) {
            return std::string(reinterpret_cast<const char *>(blob.data()), size);
        }
    }
    std::string glsl = p.parsed.Emit(g->es3 ? Dialect::Essl300 : Dialect::Essl100, extraVaryings, fast, alphaFunc);
    if (cache != nullptr && !glsl.empty()) {
        StoreBlob(*cache, key, kind, glsl.data(), glsl.size());
    }
    return glsl;
}

// A pair's binary: by the programs' texts, how they were written, and the driver (a driver update makes them anew)
uint64_t BinaryKey(const ArbProgram &vp, const ArbProgram &fp, const uint32_t extraVaryings, const uint32_t alphaFunc) {
    const uint32_t keyParts[] = {CONVERTER_VERSION, SHIM_VERSION, g->es3 ? 300u : 100u, g->fastPrecision ? 1u : 0u,
                                 extraVaryings, alphaFunc};
    uint64_t key = opr06Hash64(keyParts, sizeof(keyParts), vp.textHash);
    key = opr06Hash64(&fp.textHash, sizeof(fp.textHash), key);
    const char *driver = opr06etc2::DriverIdentity();
    return opr06Hash64(driver, std::strlen(driver), key);
}

bool LoadBinary(opr06BlobCache &cache, const GLuint program, const uint64_t key) {
    std::vector<uint8_t> blob;
    size_t size = 0;
    if (!CachedBlob(cache, key, KIND_BINARY, blob, size)) {
        return false;
    }
    uint32_t format = 0;
    if (size > sizeof(format)) {
        std::memcpy(&format, blob.data(), sizeof(format));
        glad_glProgramBinary(program, format, blob.data() + sizeof(format), static_cast<GLsizei>(size - sizeof(format)));
        GLint linked = GL_FALSE;
        glad_glGetProgramiv(program, GL_LINK_STATUS, &linked);
        if (linked == GL_TRUE) {
            return true;
        }
        // a binary the driver no longer takes: gl4es' GL_INVALID_OPERATION is ours, not the renderer's
        (void)glad_glGetError();
    }
    cache.Remove(key);
    return false;
}

void SaveBinary(opr06BlobCache &cache, const GLuint program, const uint64_t key) {
    GLint length = 0;
    glad_glGetProgramiv(program, GL_PROGRAM_BINARY_LENGTH, &length);
    if (length <= 0) {
        return;
    }
    std::vector<uint8_t> blob(sizeof(uint32_t) + static_cast<size_t>(length));
    GLsizei written = 0;
    GLenum format = 0;
    glad_glGetProgramBinary(program, length, &written, &format, blob.data() + sizeof(uint32_t));
    if (written <= 0 || written > length) {
        return;
    }
    const uint32_t format32 = format;
    std::memcpy(blob.data(), &format32, sizeof(format32));
    StoreBlob(cache, key, KIND_BINARY, blob.data(), sizeof(uint32_t) + static_cast<size_t>(written));
}

// --------------------------------------------------------------------------------------------------------------
// the pairs
// --------------------------------------------------------------------------------------------------------------
GLuint Compile(const GLenum type, const std::string &source, const ArbProgram &from) {
    const GLuint shader = glad_glCreateShader(type);
    if (shader == 0) {
        return 0;
    }
    const GLchar *text = source.c_str();
    glad_glShaderSource(shader, 1, &text, nullptr);
    glad_glCompileShader(shader);
    GLint compiled = GL_FALSE;
    glad_glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
    if (compiled != GL_TRUE) {
        char log[1024] = {};
        glad_glGetShaderInfoLog(shader, sizeof(log) - 1, nullptr, log);
        OPR06_ARB_WARN("ARB->GLSL: %s program %u did not compile: %s\n%s", type == GL_VERTEX_SHADER ? "vertex" : "fragment",
                       from.id, log, source.c_str());
        glad_glDeleteShader(shader);
        return 0;
    }
    return shader;
}

bool CompileAndLink(const GLuint program, const Pair &pair, const std::string &vs, const std::string &fs) {
    const GLuint vertex = Compile(GL_VERTEX_SHADER, vs, *pair.vp);
    if (vertex == 0) {
        return false;
    }
    const GLuint fragment = Compile(GL_FRAGMENT_SHADER, fs, *pair.fp);
    if (fragment == 0) {
        glad_glDeleteShader(vertex);
        return false;
    }
    glad_glAttachShader(program, vertex);
    glad_glAttachShader(program, fragment);
    if (!g->es3) {
        // ESSL 1.00 has no layout(location): the attributes where gl4es puts the arrays of their ARB alias
        const uint32_t attributes = pair.vp->parsed.Attributes();
        for (int i = 0; i < MAX_ATTRIBUTES; i++) {
            if (attributes & (1u << i)) {
                glad_glBindAttribLocation(program, static_cast<GLuint>(i), Program::AttributeName(i).c_str());
            }
        }
    }
    glad_glLinkProgram(program);
    GLint linked = GL_FALSE;
    glad_glGetProgramiv(program, GL_LINK_STATUS, &linked);
    // deleted now, they go with the program (gl4es keeps them while they are attached)
    glad_glDeleteShader(vertex);
    glad_glDeleteShader(fragment);
    if (linked != GL_TRUE) {
        char log[1024] = {};
        glad_glGetProgramInfoLog(program, sizeof(log) - 1, nullptr, log);
        OPR06_ARB_WARN("ARB->GLSL: programs %u and %u did not link: %s", pair.vp->id, pair.fp->id, log);
        return false;
    }
    return true;
}

void ForgetVariant(Variant &v) {
    State &st = *g;
    if (v.program != 0) {
        glad_glDeleteProgram(v.program);
        if (st.gl4esProgram == v.program) {
            st.gl4esProgram = UNKNOWN_PROGRAM;
            st.gl4esProgramOurs = false;
        }
    }
    if (st.current == &v) {
        st.current = nullptr;
        st.dirty = true;
    }
    Pair *pair = v.pair;
    v = Variant();
    v.pair = pair;
}

void ForgetPair(Pair &pair) {
    for (Variant &v : pair.variants) {
        ForgetVariant(v);
    }
}

Pair &PairFor(ArbProgram *vp, ArbProgram *fp) {
    State &st = *g;
    Pair *pair = st.memoPair;
    if (st.memoVp != vp || st.memoFp != fp || pair == nullptr) {
        const uint64_t key = (static_cast<uint64_t>(vp->id) << 32) | fp->id;
        std::unique_ptr<Pair> &slot = st.pairs[key];
        if (!slot) {
            slot.reset(new Pair);
            for (Variant &v : slot->variants) {
                v.pair = slot.get();
            }
        }
        pair = slot.get();
        st.memoVp = vp;
        st.memoFp = fp;
        st.memoPair = pair;
    }
    if (pair->vp != vp || pair->fp != fp || pair->vpRevision != vp->revision || pair->fpRevision != fp->revision) {
        ForgetPair(*pair);
        pair->vp = vp;
        pair->fp = fp;
        pair->vpRevision = vp->revision;
        pair->fpRevision = fp->revision;
    }
    return *pair;
}

void Build(Pair &pair, Variant &v, const uint32_t alphaFunc) {
    State &st = *g;
    v.tried = true;
    v.failed = true;
    const auto start = std::chrono::steady_clock::now();
    const ArbProgram &vp = *pair.vp;
    const ArbProgram &fp = *pair.fp;
    // what the fragment program reads and the vertex program does not write: declared, (0, 0, 0, 1)
    const uint32_t extraVaryings = fp.parsed.VaryingsRead() & ~vp.parsed.VaryingsWritten();

    const GLuint program = glad_glCreateProgram();
    if (program == 0) {
        st.failedPairs++;
        return;
    }
    opr06BlobCache *cache = Cache();
    const bool binaries = st.binaryEntryPoints && cache != nullptr && opr06etc2::DriverIdentity()[0] != '\0';
    const uint64_t binaryKey = binaries ? BinaryKey(vp, fp, extraVaryings, alphaFunc) : 0;
    bool linked = binaries && LoadBinary(*cache, program, binaryKey);
    const bool fromBinary = linked;
    if (!linked) {
        const std::string vs = Glsl(vp, extraVaryings, 0);
        const std::string fs = Glsl(fp, 0, alphaFunc);
        linked = !vs.empty() && !fs.empty() && CompileAndLink(program, pair, vs, fs);
        if (linked && binaries) {
            SaveBinary(*cache, program, binaryKey);
        }
    }
    if (!linked) {
        glad_glDeleteProgram(program);
        st.failedPairs++;
        OPR06_ARB_WARN("ARB->GLSL: programs %u and %u left to gl4es", vp.id, fp.id);
        return;
    }

    // gl4es sets the uniforms of the program in use
    real.UseProgram(program);
    st.gl4esProgram = program;
    st.gl4esProgramOurs = true;
    const ArbProgram *stages[2] = {&vp, &fp};
    for (uint8_t stage = 0; stage < 2; stage++) {
        for (const ParamUniform &u : stages[stage]->parsed.Params()) {
            const GLint location = glad_glGetUniformLocation(program, u.name.c_str());
            if (location >= 0) {
                v.uploads.push_back(Upload{location, stage, u.source, u.first, u.count, 0});
            }
        }
        for (const SamplerUniform &sampler : stages[stage]->parsed.Samplers()) {
            const GLint location = glad_glGetUniformLocation(program, sampler.name.c_str());
            if (location >= 0) {
                glad_glUniform1i(location, sampler.unit);
            }
        }
    }
    v.alphaRefLocation = alphaFunc != 0 ? glad_glGetUniformLocation(program, OPR06_ARB_ALPHA_REF_UNIFORM) : -1;
    v.program = program;
    v.failed = false;
    v.uploadedAt = 0;
    st.linked++;
    if (fromBinary) {
        st.fromBinary++;
    }
    const long long ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
    OPR06_ARB_LOG("ARB->GLSL: programs %u and %u%s %s in %lld ms (%d linked, %d of them from binaries, %d left to "
                  "gl4es)", vp.id, fp.id, alphaFunc != 0 ? " with an alpha test" : "",
                  fromBinary ? "loaded" : "linked", ms, st.linked, st.fromBinary, st.failedPairs);
}

// gl4es draws with the program: it gets the text (and the local parameters) it has not had
void GiveTextToGl4es(ArbProgram *p) {
    if (p == nullptr || !p->hasText || p->gl4esHasText) {
        return;
    }
    p->gl4esHasText = true;
    // bound in gl4es too: the binds always go through
    real.ProgramStringARB(p->target, GL_PROGRAM_FORMAT_ASCII_ARB, static_cast<GLsizei>(p->text.size()), p->text.data());
    for (size_t i = 0; i < p->localSerial.size(); i++) {
        if (p->localSerial[i] != 0) {
            real.ProgramLocalParameter4fvARB(p->target, static_cast<GLuint>(i), p->local[i].v);
        }
    }
}

int VariantIndex() {
    const State &st = *g;
    if (!st.alphaTest || st.alphaFunc < GL_NEVER || st.alphaFunc >= GL_ALWAYS) {
        return 0;
    }
    return 1 + static_cast<int>(st.alphaFunc - GL_NEVER);
}

Variant *Choose() {
    State &st = *g;
    if (st.engineProgram != 0) {
        return nullptr;    // the renderer's GLSL program: ARB programs do not draw
    }
    ArbProgram *vp = st.enabled[0] ? st.bound[0] : nullptr;
    ArbProgram *fp = st.enabled[1] ? st.bound[1] : nullptr;
    if (vp != nullptr && fp != nullptr && vp->ours && fp->ours) {
        Pair &pair = PairFor(vp, fp);
        const int index = VariantIndex();
        Variant &v = pair.variants[index];
        if (!v.tried) {
            Build(pair, v, index == 0 ? 0u : static_cast<uint32_t>(GL_NEVER + index - 1));
        }
        if (!v.failed) {
            return &v;
        }
    }
    // gl4es' draw: the fixed function, or a program it converts (a lone one, one this left to it)
    GiveTextToGl4es(vp);
    GiveTextToGl4es(fp);
    return nullptr;
}

void UploadParams(Variant &v) {
    State &st = *g;
    for (Upload &u : v.uploads) {
        const Vec4 *values;
        const uint64_t *serials;
        if (u.source == ParamSource::Env) {
            values = &st.env[u.stage][u.first];
            serials = &st.envSerial[u.stage][u.first];
        } else {
            const ArbProgram &p = u.stage == 0 ? *v.pair->vp : *v.pair->fp;
            if (p.localSerial.empty()) {
                continue;
            }
            values = &p.local[u.first];
            serials = &p.localSerial[u.first];
        }
        uint64_t newest = 0;
        for (int i = 0; i < u.count; i++) {
            newest = std::max(newest, serials[i]);
        }
        if (newest > u.uploaded) {
            glad_glUniform4fv(u.location, u.count, values->v);
            u.uploaded = newest;
        }
    }
    v.uploadedAt = st.serial;
}

void SyncGl4esAlphaTest(const bool on) {
    State &st = *g;
    if (st.gl4esAlphaTest != (on ? 1 : 0)) {
        if (on) {
            real.Enable(GL_ALPHA_TEST);
        } else {
            real.Disable(GL_ALPHA_TEST);
        }
        st.gl4esAlphaTest = on ? 1 : 0;
    }
}

// Before a draw: gl4es gets our program (its parameters brought up to date) or what it draws with itself
inline void Resolve() {
    State &st = *g;
    if (st.dirty) {
        st.dirty = false;
        st.current = Choose();
    }
    if (Variant *v = st.current) {
        if (st.gl4esProgram != v->program) {
            real.UseProgram(v->program);
            st.gl4esProgram = v->program;
            st.gl4esProgramOurs = true;
        }
        // the alpha test is in the GLSL: gl4es' own would wrap the program in a copy of its own
        SyncGl4esAlphaTest(false);
        if (v->uploadedAt != st.serial) {
            UploadParams(*v);
        }
        if (v->alphaRefLocation >= 0) {
            const float ref = std::min(std::max(st.alphaRef, 0.0f), 1.0f);
            if (!v->alphaRefSet || v->alphaRef != ref) {
                glad_glUniform1f(v->alphaRefLocation, ref);
                v->alphaRef = ref;
                v->alphaRefSet = true;
            }
        }
        return;
    }
    if (st.gl4esProgram != st.engineProgram) {
        real.UseProgram(st.engineProgram);
        st.gl4esProgram = st.engineProgram;
        st.gl4esProgramOurs = false;
    }
    SyncGl4esAlphaTest(st.alphaTest);
}

// --------------------------------------------------------------------------------------------------------------
// the parameters
// --------------------------------------------------------------------------------------------------------------
// kept for the uniforms; false: not one of ours to keep (gl4es still gets it)
void KeepParam(const bool env, const GLenum target, const GLuint index, const float *value) {
    State &st = *g;
    const int t = TargetIndex(target);
    if (t < 0 || index >= static_cast<GLuint>(MAX_PARAMETERS)) {
        return;
    }
    Vec4 *slot;
    uint64_t *serial;
    if (env) {
        slot = &st.env[t][index];
        serial = &st.envSerial[t][index];
    } else {
        ArbProgram *p = st.bound[t];
        if (p == nullptr) {
            return;
        }
        if (p->local.empty()) {
            p->local.assign(MAX_PARAMETERS, Vec4{{0.0f, 0.0f, 0.0f, 0.0f}});
            p->localSerial.assign(MAX_PARAMETERS, 0);
        }
        slot = &p->local[index];
        serial = &p->localSerial[index];
    }
    if (*serial != 0 && std::memcmp(slot->v, value, sizeof(slot->v)) == 0) {
        return;
    }
    std::memcpy(slot->v, value, sizeof(slot->v));
    *serial = ++st.serial;
}

void EnvParam(const GLenum target, const GLuint index, const float *value) {
    KeepParam(true, target, index, value);
    // gl4es keeps them too, for the programs it draws with
    real.ProgramEnvParameter4fvARB(target, index, value);
}

void LocalParam(const GLenum target, const GLuint index, const float *value) {
    KeepParam(false, target, index, value);
    const int t = TargetIndex(target);
    const ArbProgram *p = t >= 0 ? g->bound[t] : nullptr;
    // gl4es gets a program's local parameters with its text (GiveTextToGl4es)
    if (p == nullptr || p->gl4esHasText) {
        real.ProgramLocalParameter4fvARB(target, index, value);
    }
}

// --------------------------------------------------------------------------------------------------------------
// the replaced entry points
// --------------------------------------------------------------------------------------------------------------
void APIENTRY Shim_BindProgramARB(GLenum target, GLuint id) {
    State &st = *g;
    const int t = TargetIndex(target);
    if (t >= 0) {
        ArbProgram *p = nullptr;
        if (id != 0) {
            std::unique_ptr<ArbProgram> &slot = st.programs[t][id];
            if (!slot) {
                slot.reset(new ArbProgram);
                slot->target = target;
                slot->id = id;
            }
            p = slot.get();
        }
        if (st.bound[t] == p) {
            return;    // gl4es has it bound already: every change goes through
        }
        st.bound[t] = p;
        st.dirty = true;
    }
    real.BindProgramARB(target, id);
}

void APIENTRY Shim_ProgramStringARB(GLenum target, GLenum format, GLsizei len, const void *string) {
    State &st = *g;
    const int t = TargetIndex(target);
    ArbProgram *p = t >= 0 ? st.bound[t] : nullptr;
    if (p == nullptr || format != GL_PROGRAM_FORMAT_ASCII_ARB || string == nullptr || len < 0) {
        st.lastStringOurs = false;
        real.ProgramStringARB(target, format, len, string);
        return;
    }
    p->text.assign(static_cast<const char *>(string), static_cast<size_t>(len));
    p->textHash = opr06Hash64(p->text.data(), p->text.size(), 0x4F50523036415242ull);
    p->hasText = true;
    p->revision++;
    p->gl4esHasText = false;
    const bool parsed = p->parsed.Parse(p->text.data(), p->text.size());
    p->ours = parsed && p->parsed.GetStage() == (t == 0 ? Stage::Vertex : Stage::Fragment);
    st.dirty = true;
    if (p->ours) {
        st.lastStringOurs = true;
        st.translated++;
        return;
    }
    // gl4es' as before: its conversion, and the error position and string the renderer reads after this
    st.leftToGl4es++;
    OPR06_ARB_LOG("ARB->GLSL: %s program %u left to gl4es (%s)", t == 0 ? "vertex" : "fragment", p->id,
                  parsed ? "a program of the other target" : p->parsed.Error().c_str());
    st.lastStringOurs = false;
    GiveTextToGl4es(p);
}

void APIENTRY Shim_DeleteProgramsARB(GLsizei n, const GLuint *ids) {
    State &st = *g;
    for (GLsizei i = 0; ids != nullptr && i < n; i++) {
        for (int t = 0; t < 2; t++) {
            const auto it = st.programs[t].find(ids[i]);
            if (ids[i] == 0 || it == st.programs[t].end()) {
                continue;
            }
            ArbProgram *p = it->second.get();
            for (auto pair = st.pairs.begin(); pair != st.pairs.end();) {
                if (pair->second->vp == p || pair->second->fp == p) {
                    ForgetPair(*pair->second);
                    pair = st.pairs.erase(pair);
                } else {
                    ++pair;
                }
            }
            if (st.bound[t] == p) {
                st.bound[t] = nullptr;
            }
            st.programs[t].erase(it);
        }
    }
    st.memoVp = st.memoFp = nullptr;
    st.memoPair = nullptr;
    st.current = nullptr;
    st.dirty = true;
    real.DeleteProgramsARB(n, ids);
}

void APIENTRY Shim_ProgramEnvParameter4fvARB(GLenum target, GLuint index, const GLfloat *params) {
    EnvParam(target, index, params);
}

void APIENTRY Shim_ProgramEnvParameter4fARB(GLenum target, GLuint index, GLfloat x, GLfloat y, GLfloat z, GLfloat w) {
    const GLfloat value[4] = {x, y, z, w};
    EnvParam(target, index, value);
}

void APIENTRY Shim_ProgramEnvParameter4dvARB(GLenum target, GLuint index, const GLdouble *params) {
    const GLfloat value[4] = {static_cast<GLfloat>(params[0]), static_cast<GLfloat>(params[1]),
                              static_cast<GLfloat>(params[2]), static_cast<GLfloat>(params[3])};
    EnvParam(target, index, value);
}

void APIENTRY Shim_ProgramEnvParameter4dARB(GLenum target, GLuint index, GLdouble x, GLdouble y, GLdouble z,
                                            GLdouble w) {
    const GLfloat value[4] = {static_cast<GLfloat>(x), static_cast<GLfloat>(y), static_cast<GLfloat>(z),
                              static_cast<GLfloat>(w)};
    EnvParam(target, index, value);
}

void APIENTRY Shim_ProgramLocalParameter4fvARB(GLenum target, GLuint index, const GLfloat *params) {
    LocalParam(target, index, params);
}

void APIENTRY Shim_ProgramLocalParameter4fARB(GLenum target, GLuint index, GLfloat x, GLfloat y, GLfloat z,
                                              GLfloat w) {
    const GLfloat value[4] = {x, y, z, w};
    LocalParam(target, index, value);
}

void APIENTRY Shim_ProgramLocalParameter4dvARB(GLenum target, GLuint index, const GLdouble *params) {
    const GLfloat value[4] = {static_cast<GLfloat>(params[0]), static_cast<GLfloat>(params[1]),
                              static_cast<GLfloat>(params[2]), static_cast<GLfloat>(params[3])};
    LocalParam(target, index, value);
}

void APIENTRY Shim_ProgramLocalParameter4dARB(GLenum target, GLuint index, GLdouble x, GLdouble y, GLdouble z,
                                              GLdouble w) {
    const GLfloat value[4] = {static_cast<GLfloat>(x), static_cast<GLfloat>(y), static_cast<GLfloat>(z),
                              static_cast<GLfloat>(w)};
    LocalParam(target, index, value);
}

// true: a capability of ours (the ARB programs' enables go to gl4es at once, the alpha test at the next draw)
bool SetCapability(const GLenum cap, const bool on) {
    State &st = *g;
    switch (cap) {
        case GL_VERTEX_PROGRAM_ARB:
        case GL_FRAGMENT_PROGRAM_ARB: {
            const int t = TargetIndex(cap);
            if (st.enabled[t] != on) {
                st.enabled[t] = on;
                st.dirty = true;
                if (on) {
                    real.Enable(cap);
                } else {
                    real.Disable(cap);
                }
            }
            return true;
        }
        case GL_ALPHA_TEST:
            if (st.alphaTest != on) {
                st.alphaTest = on;
                st.dirty = true;
            }
            return true;
        default:
            return false;
    }
}

void APIENTRY Shim_Enable(GLenum cap) {
    if (!SetCapability(cap, true)) {
        real.Enable(cap);
    }
}

void APIENTRY Shim_Disable(GLenum cap) {
    if (!SetCapability(cap, false)) {
        real.Disable(cap);
    }
}

GLboolean APIENTRY Shim_IsEnabled(GLenum cap) {
    const State &st = *g;
    switch (cap) {
        case GL_VERTEX_PROGRAM_ARB: return st.enabled[0] ? GL_TRUE : GL_FALSE;
        case GL_FRAGMENT_PROGRAM_ARB: return st.enabled[1] ? GL_TRUE : GL_FALSE;
        case GL_ALPHA_TEST: return st.alphaTest ? GL_TRUE : GL_FALSE;
        default: return real.IsEnabled(cap);
    }
}

void APIENTRY Shim_AlphaFunc(GLenum func, GLfloat ref) {
    State &st = *g;
    if (st.alphaFunc != func) {
        st.alphaFunc = func;
        if (st.alphaTest) {
            st.dirty = true;
        }
    }
    st.alphaRef = ref;
    real.AlphaFunc(func, ref);
}

void APIENTRY Shim_PushAttrib(GLbitfield mask) {
    State &st = *g;
    if (st.attribDepth < ATTRIB_STACK_DEPTH) {
        AttribFrame &frame = st.attribStack[st.attribDepth];
        frame.mask = mask;
        frame.enabled[0] = st.enabled[0];
        frame.enabled[1] = st.enabled[1];
        frame.alphaTest = st.alphaTest;
        frame.alphaFunc = st.alphaFunc;
        frame.alphaRef = st.alphaRef;
    }
    st.attribDepth++;
    real.PushAttrib(mask);
}

void APIENTRY Shim_PopAttrib(void) {
    State &st = *g;
    real.PopAttrib();
    if (st.attribDepth <= 0) {
        return;    // gl4es reports the underflow
    }
    st.attribDepth--;
    if (st.attribDepth < ATTRIB_STACK_DEPTH) {
        const AttribFrame &frame = st.attribStack[st.attribDepth];
        if (frame.mask & GL_ENABLE_BIT) {
            st.enabled[0] = frame.enabled[0];
            st.enabled[1] = frame.enabled[1];
            st.alphaTest = frame.alphaTest;
        }
        if (frame.mask & GL_COLOR_BUFFER_BIT) {
            st.alphaTest = frame.alphaTest;
            st.alphaFunc = frame.alphaFunc;
            st.alphaRef = frame.alphaRef;
        }
    }
    // gl4es restored its own: the program enables as they are here (whether its stack keeps them or not), its
    // alpha test set again at the next draw
    for (int t = 0; t < 2; t++) {
        const GLenum cap = t == 0 ? GL_VERTEX_PROGRAM_ARB : GL_FRAGMENT_PROGRAM_ARB;
        if (st.enabled[t]) {
            real.Enable(cap);
        } else {
            real.Disable(cap);
        }
    }
    st.gl4esAlphaTest = -1;
    st.dirty = true;
}

void UseEngineProgram(const GLuint program, const bool objectArb) {
    State &st = *g;
    if (st.engineProgram != program) {
        st.engineProgram = program;
        st.dirty = true;
    }
    // the renderer's program in gl4es' use at once (the renderer sets its uniforms on it); 0 waits for the next
    // draw while a program of ours is in use
    if ((program == 0 && st.gl4esProgramOurs) || st.gl4esProgram == program) {
        return;
    }
    if (objectArb) {
        real.UseProgramObjectARB(program);
    } else {
        real.UseProgram(program);
    }
    st.gl4esProgram = program;
    st.gl4esProgramOurs = false;
}

void APIENTRY Shim_UseProgram(GLuint program) {
    UseEngineProgram(program, false);
}

void APIENTRY Shim_UseProgramObjectARB(GLhandleARB program) {
    UseEngineProgram(static_cast<GLuint>(program), true);
}

GLhandleARB APIENTRY Shim_GetHandleARB(GLenum pname) {
    if (pname == GL_PROGRAM_OBJECT_ARB) {
        return static_cast<GLhandleARB>(g->engineProgram);
    }
    return real.GetHandleARB(pname);
}

void APIENTRY Shim_GetIntegerv(GLenum pname, GLint *data) {
    const State &st = *g;
    switch (pname) {
        case GL_CURRENT_PROGRAM:
            *data = static_cast<GLint>(st.engineProgram);
            return;
        case GL_ALPHA_TEST:
            *data = st.alphaTest ? 1 : 0;
            return;
        case GL_PROGRAM_ERROR_POSITION_ARB:
            if (st.lastStringOurs) {
                *data = -1;
                return;
            }
            break;
        default:
            break;
    }
    real.GetIntegerv(pname, data);
}

const GLubyte *APIENTRY Shim_GetString(GLenum name) {
    if (name == GL_PROGRAM_ERROR_STRING_ARB && g->lastStringOurs) {
        return reinterpret_cast<const GLubyte *>("");
    }
    return real.GetString(name);
}

// the draws
void APIENTRY Shim_DrawArrays(GLenum mode, GLint first, GLsizei count) {
    Resolve();
    real.DrawArrays(mode, first, count);
}

void APIENTRY Shim_DrawArraysEXT(GLenum mode, GLint first, GLsizei count) {
    Resolve();
    real.DrawArraysEXT(mode, first, count);
}

void APIENTRY Shim_DrawElements(GLenum mode, GLsizei count, GLenum type, const void *indices) {
    Resolve();
    real.DrawElements(mode, count, type, indices);
}

void APIENTRY Shim_DrawRangeElements(GLenum mode, GLuint start, GLuint end, GLsizei count, GLenum type,
                                     const void *indices) {
    Resolve();
    real.DrawRangeElements(mode, start, end, count, type, indices);
}

void APIENTRY Shim_DrawRangeElementsEXT(GLenum mode, GLuint start, GLuint end, GLsizei count, GLenum type,
                                        const void *indices) {
    Resolve();
    real.DrawRangeElementsEXT(mode, start, end, count, type, indices);
}

void APIENTRY Shim_MultiDrawArrays(GLenum mode, const GLint *first, const GLsizei *count, GLsizei drawcount) {
    Resolve();
    real.MultiDrawArrays(mode, first, count, drawcount);
}

void APIENTRY Shim_MultiDrawArraysEXT(GLenum mode, const GLint *first, const GLsizei *count, GLsizei primcount) {
    Resolve();
    real.MultiDrawArraysEXT(mode, first, count, primcount);
}

void APIENTRY Shim_MultiDrawElements(GLenum mode, const GLsizei *count, GLenum type, const void *const *indices,
                                     GLsizei drawcount) {
    Resolve();
    real.MultiDrawElements(mode, count, type, indices, drawcount);
}

void APIENTRY Shim_MultiDrawElementsEXT(GLenum mode, const GLsizei *count, GLenum type, const void *const *indices,
                                        GLsizei primcount) {
    Resolve();
    real.MultiDrawElementsEXT(mode, count, type, indices, primcount);
}

void APIENTRY Shim_DrawElementsBaseVertex(GLenum mode, GLsizei count, GLenum type, const void *indices,
                                          GLint basevertex) {
    Resolve();
    real.DrawElementsBaseVertex(mode, count, type, indices, basevertex);
}

void APIENTRY Shim_DrawRangeElementsBaseVertex(GLenum mode, GLuint start, GLuint end, GLsizei count, GLenum type,
                                               const void *indices, GLint basevertex) {
    Resolve();
    real.DrawRangeElementsBaseVertex(mode, start, end, count, type, indices, basevertex);
}

void APIENTRY Shim_DrawElementsInstancedBaseVertex(GLenum mode, GLsizei count, GLenum type, const void *indices,
                                                   GLsizei instancecount, GLint basevertex) {
    Resolve();
    real.DrawElementsInstancedBaseVertex(mode, count, type, indices, instancecount, basevertex);
}

void APIENTRY Shim_MultiDrawElementsBaseVertex(GLenum mode, const GLsizei *count, GLenum type,
                                               const void *const *indices, GLsizei drawcount,
                                               const GLint *basevertex) {
    Resolve();
    real.MultiDrawElementsBaseVertex(mode, count, type, indices, drawcount, basevertex);
}

void APIENTRY Shim_DrawArraysInstancedARB(GLenum mode, GLint first, GLsizei count, GLsizei primcount) {
    Resolve();
    real.DrawArraysInstancedARB(mode, first, count, primcount);
}

void APIENTRY Shim_DrawElementsInstancedARB(GLenum mode, GLsizei count, GLenum type, const void *indices,
                                            GLsizei primcount) {
    Resolve();
    real.DrawElementsInstancedARB(mode, count, type, indices, primcount);
}

void APIENTRY Shim_MultiDrawElementsIndirect(GLenum mode, GLenum type, const void *indirect, GLsizei drawcount,
                                             GLsizei stride) {
    Resolve();
    real.MultiDrawElementsIndirect(mode, type, indirect, drawcount, stride);
}

void APIENTRY Shim_Begin(GLenum mode) {
    Resolve();
    real.Begin(mode);
}

void APIENTRY Shim_CallList(GLuint list) {
    Resolve();
    real.CallList(list);
}

void APIENTRY Shim_CallLists(GLsizei n, GLenum type, const void *lists) {
    Resolve();
    real.CallLists(n, type, lists);
}

void APIENTRY Shim_DrawPixels(GLsizei width, GLsizei height, GLenum format, GLenum type, const void *pixels) {
    Resolve();
    real.DrawPixels(width, height, format, type, pixels);
}

}  // namespace

void Configure(const bool enabled, const bool es3, const bool fastPrecision) {
    if (g == nullptr) {
        g = new State;    // never freed: exit() must not destroy it under the render thread
    }
    // a new context: nothing of the last one's is left
    ResetState(*g);
    g->wanted = enabled;
    g->es3 = es3;
    g->fastPrecision = fastPrecision;
    g->active = false;
    g->loggedInstall = false;
    std::snprintf(g_description, sizeof(g_description), "ARB programs: %s",
                  enabled ? "own GLSL ES (not installed: no ARB program entry points)" : "gl4es' own conversion (r_arbGlsl 0)");
}

void Shutdown(void) {
    if (g == nullptr) {
        return;
    }
    ResetState(*g);
    g->active = false;
    opr06BlobCache::Shaders().Shutdown();
    g->cacheStarted = false;
}

const char *Describe(void) {
    return g_description;
}

}  // namespace opr06arb

using namespace opr06arb;

// a pointer of gl4es' replaced by ours: glad's pointers are gl4es' again after each load (never ours or a wrapper of
// ours, which would make the shim call itself)
#define OPR06_ARB_HOOK(name)                                        \
    do {                                                            \
        if (glad_gl##name != nullptr && glad_gl##name != Shim_##name) { \
            real.name = glad_gl##name;                              \
            glad_gl##name = Shim_##name;                            \
        }                                                           \
    } while (0)

extern "C" void opr06arb_Install(void) {
    if (g == nullptr || !g->wanted) {
        return;
    }
    // what the shim cannot go without
    if (glad_glBindProgramARB == nullptr || glad_glProgramStringARB == nullptr ||
        glad_glProgramEnvParameter4fvARB == nullptr || glad_glProgramLocalParameter4fvARB == nullptr ||
        glad_glDeleteProgramsARB == nullptr || glad_glCreateShader == nullptr || glad_glCreateProgram == nullptr ||
        glad_glUseProgram == nullptr || glad_glGetUniformLocation == nullptr || glad_glUniform4fv == nullptr ||
        glad_glEnable == nullptr || glad_glDisable == nullptr || glad_glIsEnabled == nullptr ||
        glad_glGetIntegerv == nullptr || glad_glGetString == nullptr || glad_glDrawElements == nullptr ||
        glad_glDrawArrays == nullptr) {
        OPR06_ARB_WARN("ARB->GLSL: the GL library lacks an entry point it needs: gl4es converts the ARB programs");
        return;
    }
    // gl4es lays the arrays out as ARB_vertex_program's aliases only past 8 attributes (buffers.h: ATT_*)
    GLint maxAttributes = 0;
    glad_glGetIntegerv(GL_MAX_VERTEX_ATTRIBS, &maxAttributes);
    if (maxAttributes <= 8) {
        OPR06_ARB_WARN("ARB->GLSL: %d vertex attributes, gl4es' compact layout: gl4es converts the ARB programs",
                       maxAttributes);
        std::snprintf(g_description, sizeof(g_description),
                      "ARB programs: gl4es' own conversion (%d vertex attributes)", maxAttributes);
        return;
    }

    OPR06_ARB_HOOK(BindProgramARB);
    OPR06_ARB_HOOK(ProgramStringARB);
    OPR06_ARB_HOOK(DeleteProgramsARB);
    OPR06_ARB_HOOK(ProgramEnvParameter4fvARB);
    OPR06_ARB_HOOK(ProgramLocalParameter4fvARB);
    // the other forms go to gl4es as the fv ones
    OPR06_ARB_HOOK(ProgramEnvParameter4fARB);
    OPR06_ARB_HOOK(ProgramEnvParameter4dARB);
    OPR06_ARB_HOOK(ProgramEnvParameter4dvARB);
    OPR06_ARB_HOOK(ProgramLocalParameter4fARB);
    OPR06_ARB_HOOK(ProgramLocalParameter4dARB);
    OPR06_ARB_HOOK(ProgramLocalParameter4dvARB);
    OPR06_ARB_HOOK(Enable);
    OPR06_ARB_HOOK(Disable);
    OPR06_ARB_HOOK(IsEnabled);
    OPR06_ARB_HOOK(AlphaFunc);
    OPR06_ARB_HOOK(PushAttrib);
    OPR06_ARB_HOOK(PopAttrib);
    OPR06_ARB_HOOK(UseProgram);
    OPR06_ARB_HOOK(UseProgramObjectARB);
    OPR06_ARB_HOOK(GetIntegerv);
    OPR06_ARB_HOOK(GetString);
    OPR06_ARB_HOOK(GetHandleARB);
    OPR06_ARB_HOOK(DrawArrays);
    OPR06_ARB_HOOK(DrawArraysEXT);
    OPR06_ARB_HOOK(DrawElements);
    OPR06_ARB_HOOK(DrawRangeElements);
    OPR06_ARB_HOOK(DrawRangeElementsEXT);
    OPR06_ARB_HOOK(MultiDrawArrays);
    OPR06_ARB_HOOK(MultiDrawArraysEXT);
    OPR06_ARB_HOOK(MultiDrawElements);
    OPR06_ARB_HOOK(MultiDrawElementsEXT);
    OPR06_ARB_HOOK(DrawElementsBaseVertex);
    OPR06_ARB_HOOK(DrawRangeElementsBaseVertex);
    OPR06_ARB_HOOK(DrawElementsInstancedBaseVertex);
    OPR06_ARB_HOOK(MultiDrawElementsBaseVertex);
    OPR06_ARB_HOOK(DrawArraysInstancedARB);
    OPR06_ARB_HOOK(DrawElementsInstancedARB);
    OPR06_ARB_HOOK(MultiDrawElementsIndirect);
    OPR06_ARB_HOOK(Begin);
    OPR06_ARB_HOOK(CallList);
    OPR06_ARB_HOOK(CallLists);
    OPR06_ARB_HOOK(DrawPixels);

    // gl4es lists GL_ARB_get_program_binary (and glad loads these) only where it takes binaries
    g->binaryEntryPoints = glad_glProgramBinary != nullptr && glad_glGetProgramBinary != nullptr;
    g->active = true;
    std::snprintf(g_description, sizeof(g_description), "ARB programs: own GLSL ES %s%s, program binaries %s",
                  g->es3 ? "3.00" : "1.00", g->fastPrecision ? " (mediump where a program asks)" : "",
                  g->binaryEntryPoints ? "cached" : "not taken by the driver");
    if (!g->loggedInstall) {
        g->loggedInstall = true;
        OPR06_ARB_LOG("%s", g_description);
    }
}
