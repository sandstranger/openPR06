/*
 * The ETC2 texture cache: see opr06_texture_cache.h.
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

static const char CACHE_MAGIC[4] = {'O', 'E', 'T', '2'};
static const uint32_t CACHE_VERSION = 1;
static const char CACHE_SUFFIX[] = ".etc2";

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

opr06TextureCache &opr06TextureCache::Instance() {
    static opr06TextureCache *instance = new opr06TextureCache;
    return *instance;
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

std::string opr06TextureCache::PathFor(const uint64_t hash) const {
    char name[32];
    std::snprintf(name, sizeof(name), "/%016llx", static_cast<unsigned long long>(hash));
    return m_dir + name + CACHE_SUFFIX;
}

void opr06TextureCache::Init(const std::string &cacheDir, const uint64_t maxDiskBytes, const size_t maxRamBytes) {
    if (m_initialized) {
        return;
    }
    m_dir = cacheDir;
    m_maxDiskBytes = maxDiskBytes;
    m_maxRamBytes = maxRamBytes;
    // the pending writes' copies: dropped past this (made again the next time), never a burst of memory
    m_maxQueuedBytes = maxRamBytes / 2;
    if (!MakeDirectories(m_dir)) {
        OPR06_CACHE_LOG("ETC2 cache: could not make %s: %s", m_dir.c_str(), std::strerror(errno));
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
                const size_t suffixLength = sizeof(CACHE_SUFFIX) - 1;
                if (name.size() != 16 + suffixLength || name.compare(16, suffixLength, CACHE_SUFFIX) != 0) {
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
        OPR06_CACHE_LOG("ETC2 cache: %s, %zu levels, %llu MB", m_dir.c_str(), m_disk.size(),
                        static_cast<unsigned long long>(m_diskBytes / (1024 * 1024)));
    }

    {
        std::lock_guard<std::mutex> lock(m_queueMutex);
        m_stopWriter = false;
    }
    m_writer = std::thread(&opr06TextureCache::WriterThread, this);
    SDL_AddEventWatch(LowMemoryWatch, this);
    m_initialized = true;
}

void opr06TextureCache::Shutdown() {
    if (!m_initialized) {
        return;
    }
    SDL_RemoveEventWatch(LowMemoryWatch, this);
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
bool opr06TextureCache::TryGetFromRam(const uint64_t hash, std::vector<uint8_t> &out, size_t *outSize) {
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

void opr06TextureCache::SaveToRam(const uint64_t hash, const void *data, const size_t size) {
    // a level bigger than a quarter of the cache would only push the others out
    if (data == nullptr || size == 0 || size > m_maxRamBytes / 4) {
        return;
    }
    std::lock_guard<std::mutex> lock(m_ramMutex);
    const auto it = m_ramIndex.find(hash);
    if (it != m_ramIndex.end()) {
        m_ramList.splice(m_ramList.begin(), m_ramList, it->second);
        return;
    }
    const uint8_t *bytes = static_cast<const uint8_t *>(data);
    m_ramList.push_front(RamEntry{hash, std::vector<uint8_t>(bytes, bytes + size)});
    m_ramIndex[hash] = m_ramList.begin();
    m_ramBytes += size;
    EvictRamIfNeeded();
}

void opr06TextureCache::EvictRamIfNeeded() {
    while (m_ramBytes > m_maxRamBytes && !m_ramList.empty()) {
        const RamEntry &oldest = m_ramList.back();
        m_ramBytes -= oldest.data.size();
        m_ramIndex.erase(oldest.hash);
        m_ramList.pop_back();
    }
}

void opr06TextureCache::ClearRam() {
    std::lock_guard<std::mutex> lock(m_ramMutex);
    m_ramList.clear();
    m_ramIndex.clear();
    m_ramBytes = 0;
}

bool opr06TextureCache::TryClearRam() {
    std::unique_lock<std::mutex> lock(m_ramMutex, std::try_to_lock);
    if (!lock.owns_lock() || m_ramList.empty()) {
        return false;
    }
    m_ramList.clear();
    m_ramIndex.clear();
    m_ramBytes = 0;
    return true;
}

// Android's onTrimMemory, as SDL raises it (on the thread that pumps the events): the RAM copies go, the disk keeps
// them
bool SDLCALL opr06TextureCache::LowMemoryWatch(void *userdata, SDL_Event *event) {
    if (event != nullptr && event->type == SDL_EVENT_LOW_MEMORY) {
        static_cast<opr06TextureCache *>(userdata)->TryClearRam();
    }
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// disk
// ---------------------------------------------------------------------------------------------------------------
bool opr06TextureCache::TryGetFromDisk(const uint64_t hash, const int width, const int height, const uint32_t format,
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
              std::memcmp(header.magic, CACHE_MAGIC, sizeof(CACHE_MAGIC)) == 0 && header.version == CACHE_VERSION &&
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

void opr06TextureCache::SaveToDiskAsync(const uint64_t hash, const int width, const int height,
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

void opr06TextureCache::WriterThread() {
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

void opr06TextureCache::Write(const WriteJob &job) {
    const std::string path = PathFor(job.hash);
    const std::string tempPath = path + ".tmp";
    FILE *file = std::fopen(tempPath.c_str(), "wb");
    if (file == nullptr) {
        return;
    }
    opr06CacheHeader header;
    std::memcpy(header.magic, CACHE_MAGIC, sizeof(CACHE_MAGIC));
    header.version = CACHE_VERSION;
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

void opr06TextureCache::EvictDiskIfNeeded() {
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
