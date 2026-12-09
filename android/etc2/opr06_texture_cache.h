/*
 * The ETC2 texture cache of the com.mobilerpgpack.phone build (ported from the app's Doom 3 BFG port,
 * Classic-RBDOOM-3-BFG/neo/renderer/TextureCache.cpp): the ETC2 levels transcoded from DXT, by the hash of the DXT
 * data, in RAM (an LRU of the recent ones) and on disk (<cache>/<hash>.etc2, written by a thread of its own, the
 * oldest evicted past the size limit).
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

class opr06TextureCache {
public:
    // never destroyed: exit() (the engine's quit) would run its destructor with the render thread still using it
    static opr06TextureCache &Instance();

    // The folder, the disk limit, the RAM limit; started once (the first transcode after a GL init).
    void Init(const std::string &cacheDir, uint64_t maxDiskBytes, size_t maxRamBytes);
    // The writer done with what it was given and stopped, the RAM copies freed (GLimp_Shutdown: the module may be
    // unloaded after it). Init starts it again.
    void Shutdown();
    bool IsInitialized() const { return m_initialized; }

    bool TryGetFromRam(uint64_t hash, std::vector<uint8_t> &out, size_t *outSize);
    void SaveToRam(uint64_t hash, const void *data, size_t size);

    bool TryGetFromDisk(uint64_t hash, int width, int height, uint32_t format, std::vector<uint8_t> &out,
                        size_t *outSize);
    void SaveToDiskAsync(uint64_t hash, int width, int height, uint32_t format, const void *data, size_t size);

    void ClearRam();
    // ClearRam for a low memory notice: false at once when the cache is in use
    bool TryClearRam();

private:
    opr06TextureCache() = default;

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

    bool m_initialized = false;   // the render thread's: Init and Shutdown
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

#endif
