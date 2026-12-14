/*
 * The RAM and disk caches: see opr06_texture_cache.h.
 */
#include "opr06_texture_cache.h"

#include <android/log.h>
#include <dirent.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

#define OPR06_CACHE_LOG(...) __android_log_print(ANDROID_LOG_INFO, "openPR06", __VA_ARGS__)

#pragma pack(push, 1)
struct opr06CacheHeader {
    char magic[4];
    uint32_t version;
    uint64_t hash;
    uint32_t width;
    uint32_t height;
    uint32_t format;
    uint32_t dataSize;
};
#pragma pack(pop)

opr06BlobCache &opr06BlobCache::Shaders() {
    static opr06BlobCache *instance = new opr06BlobCache("OSHD", 1, ".shd", "shader cache", false, false);
    return *instance;
}

// The BFG port's texture RAM cache: 200 MB in a 64-bit process, 16 MB in a 32-bit one (its ID_LOW_MEMORY), the
// oldest evicted for a new one, emptied on a low memory notice and in the background. Its disk is the engine's.
opr06BlobCache &opr06BlobCache::Textures() {
    static opr06BlobCache *instance = [] {
        opr06BlobCache *cache = new opr06BlobCache("OTEX", 1, ".tex", "texture RAM cache", true, true);
        cache->InitRam(sizeof(void *) >= 8 ? static_cast<size_t>(200) * 1024 * 1024 : static_cast<size_t>(16) * 1024 * 1024);
        return cache;
    }();
    return *instance;
}

opr06BlobCache::opr06BlobCache(const char *magic, const uint32_t version, const char *suffix, const char *name,
                               const bool evictOldest, const bool clearInBackground)
    : m_version(version), m_suffix(suffix), m_name(name), m_evictOldest(evictOldest),
      m_clearInBackground(clearInBackground) {
    std::memcpy(m_magic, magic, sizeof(m_magic));
}

void opr06BlobCache::InitRam(const size_t maxRamBytes) {
    {
        std::lock_guard<std::mutex> lock(m_ramMutex);
        m_maxRamBytes = maxRamBytes;
    }
    WatchEvents();
}

void opr06BlobCache::WatchEvents() {
    if (!m_watching) {
        m_watching = SDL_AddEventWatch(LowMemoryWatch, this);
    }
}

// ---------------------------------------------------------------------------------------------------------------
// the key: MurmurHash3's 128 bit mixing, folded to 64 bits
// ---------------------------------------------------------------------------------------------------------------
static inline uint64_t Rotl64(const uint64_t x, const int r) {
    return (x << r) | (x >> (64 - r));
}

static inline uint64_t Fmix64(uint64_t k) {
    k ^= k >> 33;
    k *= 0xff51afd7ed558ccdULL;
    k ^= k >> 33;
    k *= 0xc4ceb9fe1a85ec53ULL;
    k ^= k >> 33;
    return k;
}

uint64_t opr06Hash64(const void *data, const size_t size, const uint64_t seed) {
    const uint64_t c1 = 0x87c37b91114253d5ULL;
    const uint64_t c2 = 0x4cf5ad432745937fULL;
    uint64_t h1 = 0x9e3779b97f4a7c15ULL ^ seed;
    uint64_t h2 = Fmix64(seed + 0x632be59bd9b4e019ULL);
    const uint8_t *bytes = static_cast<const uint8_t *>(data);
    size_t i = 0;
    for (; i + 16 <= size; i += 16) {
        uint64_t k1;
        uint64_t k2;
        std::memcpy(&k1, bytes + i, 8);
        std::memcpy(&k2, bytes + i + 8, 8);
        k1 *= c1;
        k1 = Rotl64(k1, 31);
        k1 *= c2;
        h1 ^= k1;
        h1 = Rotl64(h1, 27);
        h1 += h2;
        h1 = h1 * 5 + 0x52dce729;
        k2 *= c2;
        k2 = Rotl64(k2, 33);
        k2 *= c1;
        h2 ^= k2;
        h2 = Rotl64(h2, 31);
        h2 += h1;
        h2 = h2 * 5 + 0x38495ab5;
    }
    uint8_t tail[16] = {};
    std::memcpy(tail, bytes + i, size - i);
    uint64_t k1;
    uint64_t k2;
    std::memcpy(&k1, tail, 8);
    std::memcpy(&k2, tail + 8, 8);
    k1 *= c1;
    k1 = Rotl64(k1, 31);
    k1 *= c2;
    h1 ^= k1;
    k2 *= c2;
    k2 = Rotl64(k2, 33);
    k2 *= c1;
    h2 ^= k2;
    h1 ^= size;
    h2 ^= size;
    h1 += h2;
    h2 += h1;
    h1 = Fmix64(h1);
    h2 = Fmix64(h2);
    return h1 + h2;
}

// every folder of the path made (mkdir -p)
static bool MakeDirectories(const std::string &path) {
    for (size_t slash = path.find('/', 1); ; slash = path.find('/', slash + 1)) {
        const std::string part = path.substr(0, slash);
        if (!part.empty() && mkdir(part.c_str(), 0755) != 0 && errno != EEXIST) {
            return false;
        }
        if (slash == std::string::npos) {
            return true;
        }
    }
}

std::string opr06BlobCache::PathFor(const uint64_t hash) const {
    char name[32];
    std::snprintf(name, sizeof(name), "/%016llx", static_cast<unsigned long long>(hash));
    return m_dir + name + m_suffix;
}

void opr06BlobCache::Init(const std::string &cacheDir, const uint64_t maxDiskBytes, const size_t maxRamBytes) {
    if (m_initialized) {
        return;
    }
    m_dir = cacheDir;
    m_maxDiskBytes = maxDiskBytes;
    m_maxRamBytes = maxRamBytes;
    // the pending writes' copies: dropped past this (made again the next time), never a burst of memory
    m_maxQueuedBytes = maxRamBytes / 2;
    if (!MakeDirectories(m_dir)) {
        OPR06_CACHE_LOG("%s: could not make %s: %s", m_name.c_str(), m_dir.c_str(), std::strerror(errno));
        return;
    }

    // what is on disk: the size and the last use of every level, for the eviction
    {
        std::lock_guard<std::mutex> lock(m_diskMutex);
        m_disk.clear();
        m_diskBytes = 0;
        if (DIR *dir = opendir(m_dir.c_str())) {
            while (const dirent *entry = readdir(dir)) {
                const std::string name = entry->d_name;
                const std::string path = m_dir + "/" + name;
                if (name.size() > 4 && name.compare(name.size() - 4, 4, ".tmp") == 0) {
                    remove(path.c_str());    // a write the process did not finish
                    continue;
                }
                const size_t suffixLength = m_suffix.size();
                if (name.size() != 16 + suffixLength || name.compare(16, suffixLength, m_suffix) != 0) {
                    continue;
                }
                // the digits in a string of their own: end points into it, and a temporary substr() was freed
                // before *end was read (16 characters are past libc++'s inline buffer on 32-bit: on the heap)
                const std::string digits = name.substr(0, 16);
                char *end = nullptr;
                const uint64_t hash = std::strtoull(digits.c_str(), &end, 16);
                struct stat st;
                if (end == nullptr || *end != '\0' || stat(path.c_str(), &st) != 0) {
                    continue;
                }
                m_disk[hash] = DiskEntry{static_cast<uint64_t>(st.st_size), static_cast<int64_t>(st.st_mtime)};
                m_diskBytes += static_cast<uint64_t>(st.st_size);
            }
            closedir(dir);
        }
        EvictDiskIfNeeded();
        OPR06_CACHE_LOG("%s: %s, %zu entries, %llu MB", m_name.c_str(), m_dir.c_str(), m_disk.size(),
                        static_cast<unsigned long long>(m_diskBytes / (1024 * 1024)));
    }

    {
        std::lock_guard<std::mutex> lock(m_queueMutex);
        m_stopWriter = false;
    }
    m_writer = std::thread(&opr06BlobCache::WriterThread, this);
    WatchEvents();
    m_initialized = true;
}

void opr06BlobCache::Shutdown() {
    if (!m_initialized) {
        return;
    }
    if (m_watching) {
        SDL_RemoveEventWatch(LowMemoryWatch, this);
        m_watching = false;
    }
    {
        std::lock_guard<std::mutex> lock(m_queueMutex);
        m_stopWriter = true;    // (the writer empties the queue first)
    }
    m_queueCV.notify_one();
    if (m_writer.joinable()) {
        m_writer.join();
    }
    ClearRam();
    {
        std::lock_guard<std::mutex> lock(m_diskMutex);
        m_disk.clear();
        m_diskBytes = 0;
    }
    m_initialized = false;
}

// ---------------------------------------------------------------------------------------------------------------
// RAM
// ---------------------------------------------------------------------------------------------------------------
bool opr06BlobCache::TryGetFromRam(const uint64_t hash, std::vector<uint8_t> &out, size_t *outSize) {
    std::lock_guard<std::mutex> lock(m_ramMutex);
    const auto it = m_ramIndex.find(hash);
    if (it == m_ramIndex.end()) {
        return false;
    }
    m_ramList.splice(m_ramList.begin(), m_ramList, it->second);
    const std::vector<uint8_t> &data = it->second->data;
    if (out.size() < data.size()) {
        out.resize(data.size());
    }
    std::memcpy(out.data(), data.data(), data.size());
    *outSize = data.size();
    return true;
}

void opr06BlobCache::SaveToRam(const uint64_t hash, const void *data, const size_t size) {
    // a level bigger than a quarter of the cache would only push the others out
    if (data == nullptr || size == 0 || size > m_maxRamBytes / 4) {
        return;
    }
    const uint8_t *bytes = static_cast<const uint8_t *>(data);
    SaveToRam(hash, std::vector<uint8_t>(bytes, bytes + size));
}

void opr06BlobCache::SaveToRam(const uint64_t hash, std::vector<uint8_t> &&data) {
    const size_t size = data.size();
    if (size == 0 || size > m_maxRamBytes / 4) {
        return;
    }
    std::lock_guard<std::mutex> lock(m_ramMutex);
    const auto it = m_ramIndex.find(hash);
    if (it != m_ramIndex.end()) {
        m_ramList.splice(m_ramList.begin(), m_ramList, it->second);
        return;
    }
    // Full: this one is not kept, rather than the oldest pushed out for it (the app's Doom 3 BFG port, 9e1858d2).
    // Programs are asked for again in the order they were made (a context made again), and an LRU smaller than all
    // of them pushed out, each time, the very binary asked for next: it served none. The textures make room as the
    // BFG port's texture RAM cache does (EvictRamIfNeeded).
    if (!m_evictOldest && m_ramBytes + size > m_maxRamBytes) {
        return;
    }
    m_ramList.push_front(RamEntry{hash, std::move(data)});
    m_ramIndex[hash] = m_ramList.begin();
    m_ramBytes += size;
    EvictRamIfNeeded();
}

void opr06BlobCache::EvictRamIfNeeded() {
    // past the limit: the oldest fifth of the entries at a time (at least one), as idTextureCache::EvictRamCacheIfNeeded
    while (m_ramBytes > m_maxRamBytes && !m_ramList.empty()) {
        size_t toRemove = m_ramList.size() / 5;
        if (toRemove < 1) {
            toRemove = 1;
        }
        for (size_t i = 0; i < toRemove && !m_ramList.empty(); ++i) {
            const RamEntry &oldest = m_ramList.back();
            m_ramBytes -= oldest.data.size();
            m_ramIndex.erase(oldest.hash);
            m_ramList.pop_back();
        }
    }
}

void opr06BlobCache::RemoveFromRam(const uint64_t hash) {
    std::lock_guard<std::mutex> lock(m_ramMutex);
    const auto it = m_ramIndex.find(hash);
    if (it == m_ramIndex.end()) {
        return;
    }
    m_ramBytes -= it->second->data.size();
    m_ramList.erase(it->second);
    m_ramIndex.erase(it);
}

size_t opr06BlobCache::RamBytes() {
    std::lock_guard<std::mutex> lock(m_ramMutex);
    return m_ramBytes;
}

void opr06BlobCache::ClearRam() {
    std::lock_guard<std::mutex> lock(m_ramMutex);
    m_ramList.clear();
    m_ramIndex.clear();
    m_ramBytes = 0;
}

bool opr06BlobCache::TryClearRam() {
    std::unique_lock<std::mutex> lock(m_ramMutex, std::try_to_lock);
    if (!lock.owns_lock() || m_ramList.empty()) {
        return false;
    }
    m_ramList.clear();
    m_ramIndex.clear();
    m_ramBytes = 0;
    return true;
}

size_t opr06ClearShaderRamCache() {
    opr06BlobCache &cache = opr06BlobCache::Shaders();
    const size_t bytes = cache.RamBytes();
    cache.ClearRam();
    return bytes;
}

// Android's onTrimMemory, as SDL raises it (on the thread that pumps the events): the RAM copies go, the disk keeps
// them, as the BFG port's AndroidLifeCycleEventFilter empties its caches (ClearRamCache, clearBlobShaderCache: they
// wait for the cache's lock, a lookup or a copy at most). The texture RAM cache goes in the background too.
bool SDLCALL opr06BlobCache::LowMemoryWatch(void *userdata, SDL_Event *event) {
    opr06BlobCache *cache = static_cast<opr06BlobCache *>(userdata);
    if (event != nullptr && event->type == SDL_EVENT_LOW_MEMORY) {
        if (cache == &Shaders()) {
            opr06ClearShaderRamCache();
        } else {
            cache->ClearRam();
        }
    } else if (event != nullptr && event->type == SDL_EVENT_WILL_ENTER_BACKGROUND && cache->m_clearInBackground) {
        cache->ClearRam();
    }
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// disk
// ---------------------------------------------------------------------------------------------------------------
bool opr06BlobCache::TryGetFromDisk(const uint64_t hash, const int width, const int height, const uint32_t format,
                                       std::vector<uint8_t> &out, size_t *outSize) {
    {
        std::lock_guard<std::mutex> lock(m_diskMutex);
        if (m_disk.find(hash) == m_disk.end()) {
            return false;
        }
    }

    const std::string path = PathFor(hash);
    FILE *file = std::fopen(path.c_str(), "rb");
    if (file == nullptr) {
        return false;
    }
    opr06CacheHeader header;
    bool ok = std::fread(&header, sizeof(header), 1, file) == 1 &&
              std::memcmp(header.magic, m_magic, sizeof(m_magic)) == 0 && header.version == m_version &&
              header.hash == hash && static_cast<int>(header.width) == width &&
              static_cast<int>(header.height) == height && header.format == format && header.dataSize > 0;
    if (ok) {
        if (out.size() < header.dataSize) {
            out.resize(header.dataSize);
        }
        ok = std::fread(out.data(), 1, header.dataSize, file) == header.dataSize;
    }
    std::fclose(file);

    std::lock_guard<std::mutex> lock(m_diskMutex);
    const auto it = m_disk.find(hash);
    if (!ok) {
        // another level under the hash, a short or old file: gone, made again
        remove(path.c_str());
        if (it != m_disk.end()) {
            m_diskBytes -= it->second.size;
            m_disk.erase(it);
        }
        return false;
    }
    if (it != m_disk.end()) {
        it->second.lastAccess = static_cast<int64_t>(time(nullptr));
    }
    utimes(path.c_str(), nullptr);    // the last use, for the eviction of the next runs
    *outSize = header.dataSize;
    return true;
}

void opr06BlobCache::SaveToDiskAsync(const uint64_t hash, const int width, const int height,
                                        const uint32_t format, const void *data, const size_t size) {
    if (!m_initialized || data == nullptr || size == 0 || size > 0xffffffffu) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(m_diskMutex);
        if (m_disk.find(hash) != m_disk.end()) {
            return;
        }
    }
    const uint8_t *bytes = static_cast<const uint8_t *>(data);
    {
        std::lock_guard<std::mutex> lock(m_queueMutex);
        if (m_stopWriter || m_queuedBytes + size > m_maxQueuedBytes) {
            return;    // (made and written again the next time)
        }
        m_queue.push(WriteJob{hash, static_cast<uint32_t>(width), static_cast<uint32_t>(height), format,
                              std::vector<uint8_t>(bytes, bytes + size)});
        m_queuedBytes += size;
    }
    m_queueCV.notify_one();
}

void opr06BlobCache::Remove(const uint64_t hash) {
    {
        std::lock_guard<std::mutex> lock(m_ramMutex);
        const auto it = m_ramIndex.find(hash);
        if (it != m_ramIndex.end()) {
            m_ramBytes -= it->second->data.size();
            m_ramList.erase(it->second);
            m_ramIndex.erase(it);
        }
    }
    std::lock_guard<std::mutex> lock(m_diskMutex);
    const auto it = m_disk.find(hash);
    if (it != m_disk.end()) {
        remove(PathFor(hash).c_str());
        m_diskBytes -= it->second.size;
        m_disk.erase(it);
    }
}

void opr06BlobCache::WriterThread() {
    for (;;) {
        WriteJob job;
        {
            std::unique_lock<std::mutex> lock(m_queueMutex);
            m_queueCV.wait(lock, [this]() { return !m_queue.empty() || m_stopWriter; });
            if (m_queue.empty()) {
                return;    // stopped, everything written
            }
            job = std::move(m_queue.front());
            m_queue.pop();
            m_queuedBytes -= job.data.size();
        }
        Write(job);
    }
}

void opr06BlobCache::Write(const WriteJob &job) {
    const std::string path = PathFor(job.hash);
    const std::string tempPath = path + ".tmp";
    FILE *file = std::fopen(tempPath.c_str(), "wb");
    if (file == nullptr) {
        return;
    }
    opr06CacheHeader header;
    std::memcpy(header.magic, m_magic, sizeof(m_magic));
    header.version = m_version;
    header.hash = job.hash;
    header.width = job.width;
    header.height = job.height;
    header.format = job.format;
    header.dataSize = static_cast<uint32_t>(job.data.size());
    bool ok = std::fwrite(&header, sizeof(header), 1, file) == 1 &&
              std::fwrite(job.data.data(), 1, job.data.size(), file) == job.data.size();
    ok = std::fclose(file) == 0 && ok;
    if (!ok || rename(tempPath.c_str(), path.c_str()) != 0) {
        remove(tempPath.c_str());
        return;
    }

    std::lock_guard<std::mutex> lock(m_diskMutex);
    const uint64_t size = sizeof(header) + job.data.size();
    auto &entry = m_disk[job.hash];
    m_diskBytes = m_diskBytes - entry.size + size;
    entry.size = size;
    entry.lastAccess = static_cast<int64_t>(time(nullptr));
    EvictDiskIfNeeded();
}

void opr06BlobCache::EvictDiskIfNeeded() {
    if (m_diskBytes <= m_maxDiskBytes) {
        return;
    }
    // the least recently used, down to 90 % of the limit: not one eviction per write from then on
    std::vector<std::pair<int64_t, uint64_t>> byAge;
    byAge.reserve(m_disk.size());
    for (const auto &entry : m_disk) {
        byAge.emplace_back(entry.second.lastAccess, entry.first);
    }
    std::sort(byAge.begin(), byAge.end());
    const uint64_t target = m_maxDiskBytes / 10 * 9;
    for (const auto &old : byAge) {
        if (m_diskBytes <= target) {
            break;
        }
        const auto it = m_disk.find(old.second);
        if (remove(PathFor(old.second).c_str()) == 0 || errno == ENOENT) {
            m_diskBytes -= it->second.size;
            m_disk.erase(it);
        }
    }
}
