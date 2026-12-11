/*
 * DXT to ETC2 for the GPUs without S3TC: see opr06_etc2.h.
 */
#include "opr06_etc2.h"
#include "opr06_texture_cache.h"

#include "AngleShaderCache.h"    // app/src/main/jni/AndroidGraphicsLayer: angle_enabled

#include <SDL3/SDL_system.h>

#include <dlfcn.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#define OPR06_GL_VENDOR 0x1F00
#define OPR06_GL_RENDERER 0x1F01
#define OPR06_GL_VERSION 0x1F02
#define OPR06_GL_EXTENSIONS 0x1F03
#define OPR06_GL_COMPRESSED_RGB8_ETC2 0x9274
#define OPR06_GL_COMPRESSED_RGBA8_ETC2_EAC 0x9278

// Bump when what a DXT level becomes changes (the decoding, the swap, etcpak's settings): the cached levels are
// found by a hash this is part of, the old ones are evicted unused
static const uint32_t TRANSCODE_VERSION = 1;

// the disk cache's limit; the RAM copies (a 32 bit process: the address space is for the textures on the GPU)
static const uint64_t DISK_CACHE_BYTES = 4ULL * 1024 * 1024 * 1024;
static const size_t RAM_CACHE_BYTES = sizeof(void *) >= 8 ? 192u * 1024 * 1024 : 16u * 1024 * 1024;

// the render thread's: DetectGpu, Transcode, Shutdown
static bool s_transcode = false;
static bool s_etc2 = false;
static bool s_cacheStarted = false;
static char s_description[512];
static char s_driver[512];

namespace opr06etc2 {

// a whole name in the space separated list
static bool HasExtension(const char *list, const char *name) {
    const size_t length = std::strlen(name);
    for (const char *at = std::strstr(list, name); at != nullptr; at = std::strstr(at + length, name)) {
        if ((at == list || at[-1] == ' ') && (at[length] == ' ' || at[length] == '\0')) {
            return true;
        }
    }
    return false;
}

const char *DetectGpu(void) {
    s_transcode = false;
    s_etc2 = false;
    s_driver[0] = '\0';

    // the GLES library gl4es drives (legacy gl4es and NG-GL4ES alike): its context is current on this thread
    const bool angle = angle_enabled();
    const char *libraryName = angle ? "libGLESv2_angle.so" : "libGLESv2.so";
    void *library = dlopen(libraryName, RTLD_NOW | RTLD_NOLOAD);
    if (library == nullptr) {
        library = dlopen(libraryName, RTLD_NOW);
    }
    typedef const unsigned char *(*getStringFn)(unsigned int);
    const getStringFn getString =
            library != nullptr ? reinterpret_cast<getStringFn>(dlsym(library, "glGetString")) : nullptr;
    const char *version = getString != nullptr ? reinterpret_cast<const char *>(getString(OPR06_GL_VERSION)) : nullptr;
    const char *extensions =
            getString != nullptr ? reinterpret_cast<const char *>(getString(OPR06_GL_EXTENSIONS)) : nullptr;
    if (version != nullptr) {
        const char *vendor = reinterpret_cast<const char *>(getString(OPR06_GL_VENDOR));
        const char *renderer = reinterpret_cast<const char *>(getString(OPR06_GL_RENDERER));
        std::snprintf(s_driver, sizeof(s_driver), "%s|%s|%s|%s", vendor != nullptr ? vendor : "",
                      renderer != nullptr ? renderer : "", version, libraryName);
    }
    if (version == nullptr || extensions == nullptr) {
        std::snprintf(s_description, sizeof(s_description),
                      "ETC2: %s gave no version or extensions: DXT textures go to gl4es as they are", libraryName);
        if (library != nullptr) {
            dlclose(library);
        }
        return s_description;
    }

    // DXT1 and DXT5 in hardware, under any of the names (ANGLE splits them, Tegra has its own)
    const bool dxt = HasExtension(extensions, "GL_EXT_texture_compression_s3tc") ||
                     HasExtension(extensions, "GL_NV_texture_compression_s3tc") ||
                     ((HasExtension(extensions, "GL_EXT_texture_compression_dxt1") ||
                       HasExtension(extensions, "GL_ANGLE_texture_compression_dxt1")) &&
                      HasExtension(extensions, "GL_ANGLE_texture_compression_dxt5"));

    // ETC2: core in OpenGL ES 3.0, the launcher's NG-GL4ES. gl4es (OpenGL ES 2.0): the context's own, an ES 3
    // context (what a driver often gives for ES 2) or the extensions
    int major = 0;
    std::sscanf(version, "OpenGL ES %d", &major);
    const char *gles2 = std::getenv("OPR06_ANDROID_GLES2");
    const bool ngGl4es = gles2 == nullptr || std::strcmp(gles2, "1") != 0;
    const bool etc2 = ngGl4es || major >= 3 ||
                      (HasExtension(extensions, "GL_OES_compressed_ETC2_RGB8_texture") &&
                       HasExtension(extensions, "GL_OES_compressed_ETC2_RGBA8_texture")) ||
                      HasExtension(extensions, "GL_ANGLE_compressed_texture_etc");
    s_etc2 = etc2;
    s_transcode = !dxt && etc2;

    std::snprintf(s_description, sizeof(s_description), "ETC2: %s%s (%s): DXT %s, ETC2 %s: %s",
                  ngGl4es ? "NG-GL4ES" : "gl4es", angle ? " on ANGLE" : "", version, dxt ? "yes" : "no",
                  etc2 ? "yes" : "no",
                  dxt ? (etc2 ? "DXT textures go to the GPU as they are, decoded ones are encoded as ETC2"
                              : "DXT textures go to the GPU as they are")
                      : (etc2 ? "DXT textures transcoded to ETC2 (etcpak, cached), decoded ones encoded as ETC2"
                              : "DXT textures go to gl4es, which decodes them"));
    dlclose(library);
    return s_description;
}

const char *DriverIdentity(void) {
    return s_driver;
}

bool TranscodeDxt(void) {
    return s_transcode;
}

bool GpuHasEtc2(void) {
    return s_etc2;
}

uint32_t FormatForDxt(const bool alphaUnused) {
    return alphaUnused ? OPR06_GL_COMPRESSED_RGB8_ETC2 : OPR06_GL_COMPRESSED_RGBA8_ETC2_EAC;
}

size_t LevelSize(const uint32_t etc2Format, const int width, const int height) {
    const size_t blocksWide = (static_cast<size_t>(std::max(width, 1)) + 3) / 4;
    const size_t blocksHigh = (static_cast<size_t>(std::max(height, 1)) + 3) / 4;
    return blocksWide * blocksHigh * (etc2Format == OPR06_GL_COMPRESSED_RGB8_ETC2 ? 8 : 16);
}

// ---------------------------------------------------------------------------------------------------------------
// the level's key: its DXT data, size and ETC2 format (MurmurHash3's 128 bit mixing, folded to 64 bits)
// ---------------------------------------------------------------------------------------------------------------
static inline uint64_t Rotl(const uint64_t x, const int r) {
    return (x << r) | (x >> (64 - r));
}

static inline uint64_t Fmix(uint64_t k) {
    k ^= k >> 33;
    k *= 0xff51afd7ed558ccdULL;
    k ^= k >> 33;
    k *= 0xc4ceb9fe1a85ec53ULL;
    k ^= k >> 33;
    return k;
}

static uint64_t HashLevel(const void *data, const size_t size, const int width, const int height,
                          const uint32_t format) {
    const uint64_t c1 = 0x87c37b91114253d5ULL;
    const uint64_t c2 = 0x4cf5ad432745937fULL;
    uint64_t h1 = 0x9e3779b97f4a7c15ULL ^ TRANSCODE_VERSION;
    uint64_t h2 = Fmix((static_cast<uint64_t>(static_cast<uint32_t>(width)) << 32) ^
                       static_cast<uint32_t>(height) ^ (static_cast<uint64_t>(format) << 20));
    const uint8_t *bytes = static_cast<const uint8_t *>(data);
    size_t i = 0;
    for (; i + 16 <= size; i += 16) {
        uint64_t k1;
        uint64_t k2;
        std::memcpy(&k1, bytes + i, 8);
        std::memcpy(&k2, bytes + i + 8, 8);
        k1 *= c1;
        k1 = Rotl(k1, 31);
        k1 *= c2;
        h1 ^= k1;
        h1 = Rotl(h1, 27);
        h1 += h2;
        h1 = h1 * 5 + 0x52dce729;
        k2 *= c2;
        k2 = Rotl(k2, 33);
        k2 *= c1;
        h2 ^= k2;
        h2 = Rotl(h2, 31);
        h2 += h1;
        h2 = h2 * 5 + 0x38495ab5;
    }
    if (i < size) {
        uint8_t tail[16] = {};
        std::memcpy(tail, bytes + i, size - i);
        uint64_t k1;
        uint64_t k2;
        std::memcpy(&k1, tail, 8);
        std::memcpy(&k2, tail + 8, 8);
        k1 *= c1;
        k1 = Rotl(k1, 31);
        k1 *= c2;
        h1 ^= k1;
        k2 *= c2;
        k2 = Rotl(k2, 33);
        k2 *= c1;
        h2 ^= k2;
    }
    h1 ^= size;
    h2 ^= size;
    h1 += h2;
    h2 += h1;
    h1 = Fmix(h1);
    h2 = Fmix(h2);
    h1 += h2;
    return h1;
}

// a buffer that grew for a big level is not kept for the small ones after it
static void TrimBuffer(std::vector<uint8_t> &buffer, const size_t needed) {
    if (buffer.capacity() > 8u * 1024 * 1024 && buffer.capacity() > needed * 4) {
        std::vector<uint8_t>().swap(buffer);
    }
}

static opr06BlobCache *StartedCache() {
    opr06BlobCache &cache = opr06BlobCache::Textures();
    if (!s_cacheStarted) {
        s_cacheStarted = true;    // (tried once per GL init: a folder that cannot be made is not tried per level)
        const char *cacheRoot = SDL_GetAndroidCachePath();
        if (cacheRoot != nullptr && cacheRoot[0] != '\0') {
            cache.Init(std::string(cacheRoot) + "/openpr06_etc2", DISK_CACHE_BYTES, RAM_CACHE_BYTES);
        }
    }
    return cache.IsInitialized() ? &cache : nullptr;
}

const uint8_t *Transcode(const void *dxt, const size_t dxtSize, const int width, const int height,
                         const uint32_t etc2Format, const DecodeFn decode, void *decodeContext, size_t *outSize) {
    thread_local std::vector<uint8_t> etc2;
    thread_local std::vector<uint8_t> rgba;

    const int paddedWidth = (std::max(width, 1) + 3) & ~3;
    const int paddedHeight = (std::max(height, 1) + 3) & ~3;
    const size_t pixels = static_cast<size_t>(paddedWidth) * static_cast<size_t>(paddedHeight);
    const size_t size = LevelSize(etc2Format, width, height);
    TrimBuffer(etc2, size);
    TrimBuffer(rgba, pixels * 4);
    *outSize = size;

    opr06BlobCache *cache = StartedCache();
    const uint64_t hash = cache != nullptr ? HashLevel(dxt, dxtSize, width, height, etc2Format) : 0;
    if (cache != nullptr) {
        size_t cachedSize = 0;
        if (cache->TryGetFromRam(hash, etc2, &cachedSize) && cachedSize == size) {
            return etc2.data();
        }
        if (cache->TryGetFromDisk(hash, width, height, etc2Format, etc2, &cachedSize) && cachedSize == size) {
            cache->SaveToRam(hash, etc2.data(), size);
            return etc2.data();
        }
    }

    if (rgba.size() < pixels * 4) {
        rgba.resize(pixels * 4);
    }
    decode(decodeContext, rgba.data(), paddedWidth, paddedHeight);
    // etcpak reads BGRA: the decoded RGBA's red and blue swapped in place
    SwapRedBlue(rgba.data(), pixels);
    if (etc2.size() < size) {
        etc2.resize(size);
    }
    EncodeEtc2Bgra(rgba.data(), etc2.data(), paddedWidth, paddedHeight, etc2Format);

    if (cache != nullptr) {
        cache->SaveToRam(hash, etc2.data(), size);
        cache->SaveToDiskAsync(hash, width, height, etc2Format, etc2.data(), size);
    }
    return etc2.data();
}

void Shutdown(void) {
    opr06BlobCache::Textures().Shutdown();
    s_cacheStarted = false;
}

}
