/*
 * What the GPU takes, for the tile renderer: see opr06_gpu.h.
 */
#include "opr06_gpu.h"

#include "AngleShaderCache.h"    // app/src/main/jni/AndroidGraphicsLayer: angle_enabled

#include <SDL3/SDL_system.h>

#include <dirent.h>
#include <dlfcn.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <string>

#define OPR06_GL_VENDOR 0x1F00
#define OPR06_GL_RENDERER 0x1F01
#define OPR06_GL_VERSION 0x1F02
#define OPR06_GL_EXTENSIONS 0x1F03

// the render thread's: DetectGpu
static bool s_astc = false;
static bool s_dxt = false;
static bool s_oldCacheRemoved = false;
static char s_description[512];
static char s_driver[512];

namespace opr06gpu {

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

// The DXT levels transcoded to ETC2 while the renderer ran through gl4es (up to 4 GB in <cache>/openpr06_etc2): off
// the disk. Nothing reads that folder any more.
static void RemoveOldTranscodeCache() {
    if (s_oldCacheRemoved) {
        return;
    }
    s_oldCacheRemoved = true;
    const char *cacheRoot = SDL_GetAndroidCachePath();
    if (cacheRoot == nullptr || cacheRoot[0] == '\0') {
        return;
    }
    const std::string folder = std::string(cacheRoot) + "/openpr06_etc2";
    DIR *dir = opendir(folder.c_str());
    if (dir == nullptr) {
        return;
    }
    while (const dirent *entry = readdir(dir)) {
        if (std::strcmp(entry->d_name, ".") != 0 && std::strcmp(entry->d_name, "..") != 0) {
            unlink((folder + "/" + entry->d_name).c_str());
        }
    }
    closedir(dir);
    rmdir(folder.c_str());
}

const char *DetectGpu(void) {
    RemoveOldTranscodeCache();
    s_astc = false;
    s_dxt = false;
    s_driver[0] = '\0';

    // the GLES library the context is of (ANGLE's when the launcher turned it on, the system's otherwise): the
    // renderer's context is current on this thread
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
                      "GPU textures: %s gave no version or extensions", libraryName);
        if (library != nullptr) {
            dlclose(library);
        }
        return s_description;
    }

    // DXT1 and DXT5 in hardware, under any of the names (ANGLE splits them, Tegra has its own)
    s_dxt = HasExtension(extensions, "GL_EXT_texture_compression_s3tc") ||
            HasExtension(extensions, "GL_NV_texture_compression_s3tc") ||
            ((HasExtension(extensions, "GL_EXT_texture_compression_dxt1") ||
              HasExtension(extensions, "GL_ANGLE_texture_compression_dxt1")) &&
             HasExtension(extensions, "GL_ANGLE_texture_compression_dxt5"));

    // ASTC LDR: core in OpenGL ES 3.2 (the tile renderer's context), the extension below it
    int major = 0, minor = 0;
    std::sscanf(version, "OpenGL ES %d.%d", &major, &minor);
    s_astc = major > 3 || (major == 3 && minor >= 2) || HasExtension(extensions, "GL_KHR_texture_compression_astc_ldr");

    std::snprintf(s_description, sizeof(s_description), "GPU textures: %s (%s): DXT %s, ASTC LDR %s: %s",
                  angle ? "ANGLE" : "the system's GLES", version, s_dxt ? "yes" : "no", s_astc ? "yes" : "no",
                  s_astc ? "every texture the engine compresses is ASTC, the DDS files decoded first (DXT unused)"
                         : (s_dxt ? "DXT textures go to the GPU as they are, decoded ones stay RGBA"
                                  : "neither: textures decoded to RGBA"));
    dlclose(library);
    return s_description;
}

const char *DriverIdentity(void) {
    return s_driver;
}

bool GpuHasAstc(void) {
    return s_astc;
}

bool GpuHasDxt(void) {
    return s_dxt;
}

}
