/*
 * The caches of the com.mobilerpgpack.phone build (ported from the app's Doom 3 BFG port,
 * Classic-RBDOOM-3-BFG/neo/renderer/TextureCache.cpp): blobs by a 64 bit hash of what made them, in RAM (an LRU of
 * the recent ones) and on disk (<folder>/<hash><suffix>, written by a thread of its own, the oldest evicted past the
 * size limit). Two of them:
 *   - Shaders(): the driver's binaries of the tile renderer's programs (src/renderer/GLES3/gles3_Programs.cpp), RAM
 *     and disk;
 *   - Textures(): RAM only, the texture RAM cache of the BFG port (idTextureCache's RAM cache) in front of the
 *     engine's generated image cache, which is its disk (src/imagetools/BinaryImage.cpp): emptied between levels
 *     (idImageManager::BeginLevelLoad), on a low memory notice and when the app goes to the background, as the BFG
 *     port's is.
 *
 * Plain C++ (no idlib): its files are read and written with stdio, the writer thread could not use the engine's file
 * system.
 */
#ifndef OPR06_TEXTURE_CACHE_H
#define OPR06_TEXTURE_CACHE_H

#include <SDL3/SDL_events.h>

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <list>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

// a 64 bit hash of the bytes (MurmurHash3's 128 bit mixing, folded), on top of seed: chain it for several parts
uint64_t opr06Hash64(const void *data, size_t size, uint64_t seed);

class opr06BlobCache {
public:
    // never destroyed: exit() (the engine's quit) would run its destructor with the render thread using it
    static opr06BlobCache &Shaders();
    static opr06BlobCache &Textures();

    // The folder, the disk limit, the RAM limit; started once (the first use after a GL init).
    void Init(const std::string &cacheDir, uint64_t maxDiskBytes, size_t maxRamBytes);
    // The writer done with what it was given and stopped, the RAM copies freed (GLimp_Shutdown: the module may be
    // unloaded after it). Init starts it again.
    void Shutdown();
    bool IsInitialized() const { return m_initialized; }

    bool TryGetFromRam(uint64_t hash, std::vector<uint8_t> &out, size_t *outSize);
    void SaveToRam(uint64_t hash, const void *data, size_t size);
    // the same, the blob taken over (no second copy of a texture file)
    void SaveToRam(uint64_t hash, std::vector<uint8_t> &&data);

    // width, height and format: whatever the user tells its blobs apart by, checked against the file's
    bool TryGetFromDisk(uint64_t hash, int width, int height, uint32_t format, std::vector<uint8_t> &out,
                        size_t *outSize);
    void SaveToDiskAsync(uint64_t hash, int width, int height, uint32_t format, const void *data, size_t size);
    // a blob the user found wrong (a program binary the driver refused): off the disk and out of RAM
    void Remove(uint64_t hash);
    // out of RAM only (a file the RAM copy of which is no longer the one on disk)
    void RemoveFromRam(uint64_t hash);
    size_t RamBytes();

    void ClearRam();
    // ClearRam that gives up at once when the cache is in use: false then
    bool TryClearRam();

private:
    // evictOldest: a full RAM cache makes room by its oldest (the textures, as the BFG port's), else it keeps no new
    // blob (the shaders); clearInBackground: the RAM copies go when the app goes to the background
    opr06BlobCache(const char *magic, uint32_t version, const char *suffix, const char *name, bool evictOldest,
                   bool clearInBackground);
    // the RAM limit and the low memory / background watch of a RAM only cache (Textures)
    void InitRam(size_t maxRamBytes);
    void WatchEvents();

    struct DiskEntry {
        uint64_t size;
        int64_t lastAccess;
    };
    struct RamEntry {
        uint64_t hash;
        std::vector<uint8_t> data;
    };
    struct WriteJob {
        uint64_t hash;
        uint32_t width;
        uint32_t height;
        uint32_t format;
        std::vector<uint8_t> data;
    };

    std::string PathFor(uint64_t hash) const;
    void WriterThread();
    void Write(const WriteJob &job);
    void EvictDiskIfNeeded();     // m_diskMutex held
    void EvictRamIfNeeded();      // m_ramMutex held
    static bool SDLCALL LowMemoryWatch(void *userdata, SDL_Event *event);

    char m_magic[4];
    uint32_t m_version;
    std::string m_suffix;
    std::string m_name;
    bool m_evictOldest = false;
    bool m_clearInBackground = false;
    bool m_watching = false;      // LowMemoryWatch added

    bool m_initialized = false;   // the GL thread's: Init and Shutdown
    std::string m_dir;

    std::mutex m_diskMutex;
    std::unordered_map<uint64_t, DiskEntry> m_disk;
    uint64_t m_diskBytes = 0;
    uint64_t m_maxDiskBytes = 0;

    std::mutex m_ramMutex;
    std::list<RamEntry> m_ramList;   // most recent first
    std::unordered_map<uint64_t, std::list<RamEntry>::iterator> m_ramIndex;
    size_t m_ramBytes = 0;
    size_t m_maxRamBytes = 0;

    std::mutex m_queueMutex;
    std::condition_variable m_queueCV;
    std::queue<WriteJob> m_queue;
    size_t m_queuedBytes = 0;
    size_t m_maxQueuedBytes = 0;
    bool m_stopWriter = false;
    std::thread m_writer;
};

// The Doom 3 BFG port's clearBlobShaderCache: the RAM copies of the tile renderer's program binaries emptied (the disk
// keeps them), at every map unload (idImageManager::BeginLevelLoad) and on a low memory notice (LowMemoryWatch), as
// the BFG port empties its own. The bytes freed.
size_t opr06ClearShaderRamCache();

#endif
