#include "gfx/bgfx_callback.h"

#include "core/log.h"

#include <bimg/bimg.h>
#include <bx/error.h>
#include <bx/file.h>

#include <array>
#include <chrono>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <mutex>
#include <sstream>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace hbg::gfx {
namespace {

constexpr std::array<char, 8> kCacheMagic = {'H', 'B', 'N', 'P', 'S', 'O', '1', '\0'};
constexpr std::uint32_t kCacheVersion = 1;

#pragma pack(push, 1)
struct CacheFileHeader {
    std::array<char, 8> magic{};
    std::uint32_t version = 0;
    std::uint32_t reserved = 0;
    std::uint64_t pipelineHash = 0;
    std::uint64_t payloadSize = 0;
    std::uint64_t checksum = 0;
};
#pragma pack(pop)

static_assert(sizeof(CacheFileHeader) == 40, "PSO cache header must stay fixed-size");

std::uint64_t fnv1a64(const void* data, const std::size_t size) {
    const auto* bytes = static_cast<const unsigned char*>(data);
    std::uint64_t hash = 14695981039346656037ull;
    for (std::size_t index = 0; index < size; ++index) {
        hash ^= bytes[index];
        hash *= 1099511628211ull;
    }
    return hash;
}

double elapsedMs(const std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

std::string sanitizeKey(std::string_view value) {
    std::string result;
    result.reserve(value.size());
    for (const char character : value) {
        const unsigned char byte = static_cast<unsigned char>(character);
        if (std::isalnum(byte) != 0 || character == '-' || character == '_' || character == '.') {
            result.push_back(character);
        } else {
            result.push_back('_');
        }
    }
    return result.empty() ? std::string("unknown") : result;
}

std::string driverKey(const bgfx::Caps* caps) {
    if (caps == nullptr) {
        return "unknown";
    }
    std::ostringstream out;
    out << std::hex << caps->vendorId << '-' << caps->deviceId;
    return out.str();
}

bimg::TextureFormat::Enum toBimg(bgfx::TextureFormat::Enum format) {
    switch (format) {
    case bgfx::TextureFormat::RGBA8:
        return bimg::TextureFormat::RGBA8;
    case bgfx::TextureFormat::BGRA8:
        return bimg::TextureFormat::BGRA8;
    case bgfx::TextureFormat::R8:
        return bimg::TextureFormat::R8;
    default:
        return bimg::TextureFormat::Count;
    }
}

} // namespace

struct BgfxCallback::Impl {
    explicit Impl(PsoCacheConfig value) : config(std::move(value)) {}

    bool active() const { return stats.supported && stats.enabled && !config.directory.empty(); }

    std::filesystem::path directory() const {
        if (config.directory.empty()) {
            return {};
        }
        const bgfx::Caps* caps = bgfx::getCaps();
        std::string renderer = "unknown";
        if (caps != nullptr) {
            if (const char* name = bgfx::getRendererName(caps->rendererType); name != nullptr) {
                renderer = name;
            }
        }
        const std::string version = config.version.empty() ? std::string("1") : config.version;
        const std::u8string utf8Directory(reinterpret_cast<const char8_t*>(config.directory.data()),
                                          config.directory.size());
        return std::filesystem::path(utf8Directory) / sanitizeKey(renderer) / driverKey(caps) /
               sanitizeKey(version);
    }

    std::filesystem::path pathFor(const std::uint64_t id) const {
        const std::filesystem::path root = directory();
        if (root.empty()) {
            return {};
        }
        std::ostringstream name;
        name << std::hex << std::setw(16) << std::setfill('0') << id << ".bin";
        return root / name.str();
    }

    void discard(const std::filesystem::path& path, const char* message) {
        ++stats.misses;
        stats.lastError = message;
        if (!warnedCorruption) {
            warnedCorruption = true;
            HBG_LOGW("pso cache: {} ({})", message, path.string());
        }
        std::error_code removeError;
        std::filesystem::remove(path, removeError);
    }

    void disableWrites(const std::string& message) {
        writeDisabled = true;
        stats.lastError = message;
        HBG_LOGW("pso cache: {}", message);
    }

    void resetStats() {
        stats.hits = 0;
        stats.misses = 0;
        stats.bytes = 0;
        stats.readMs = 0.0;
        stats.writeMs = 0.0;
        stats.warmupMs = 0.0;
        stats.lastError.clear();
        stats.enabled = stats.supported && config.enabled && !config.directory.empty();
        warnedCorruption = false;
    }

    PsoCacheConfig config;
    PsoCacheStats stats;
    mutable std::mutex mutex;
    bool writeDisabled = false;
    bool warnedCorruption = false;
};

BgfxCallback::BgfxCallback(PsoCacheConfig config)
    : m_impl(std::make_unique<Impl>(std::move(config))) {}

BgfxCallback::~BgfxCallback() = default;

void BgfxCallback::fatal(const char* filePath, uint16_t line, bgfx::Fatal::Enum code, const char* str) {
    HBG_LOGE("bgfx fatal ({}:{}): code={} {}", filePath != nullptr ? filePath : "?", line, static_cast<int>(code),
             str != nullptr ? str : "");

    if (code != bgfx::Fatal::DebugCheck) {
        std::abort();
    }
}

void BgfxCallback::traceVargs(const char*, uint16_t, const char* format, va_list argList) {
    char buffer[2048];
    std::vsnprintf(buffer, sizeof(buffer), format != nullptr ? format : "", argList);
    HBG_LOGD("bgfx: {}", buffer);
}

uint32_t BgfxCallback::cacheReadSize(uint64_t id) {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (!m_impl->active()) {
        return 0;
    }

    const std::filesystem::path path = m_impl->pathFor(id);
    if (path.empty()) {
        return 0;
    }

    std::error_code sizeError;
    const std::uintmax_t fileSize = std::filesystem::file_size(path, sizeError);
    if (sizeError) {
        if (sizeError == std::errc::no_such_file_or_directory) {
            ++m_impl->stats.misses;
        } else {
            m_impl->stats.lastError = sizeError.message();
        }
        return 0;
    }
    if (fileSize < sizeof(CacheFileHeader)) {
        m_impl->discard(path, "invalid PSO cache entry");
        return 0;
    }

    std::ifstream input(path, std::ios::binary);
    CacheFileHeader header;
    if (!input.read(reinterpret_cast<char*>(&header), static_cast<std::streamsize>(sizeof(header)))) {
        m_impl->discard(path, "truncated PSO cache header");
        return 0;
    }

    if (header.magic != kCacheMagic || header.version != kCacheVersion ||
        header.pipelineHash != id || header.payloadSize == 0 ||
        header.payloadSize > 0xffffffffull ||
        fileSize < sizeof(CacheFileHeader) + header.payloadSize) {
        m_impl->discard(path, "invalid PSO cache header");
        return 0;
    }

    return static_cast<uint32_t>(header.payloadSize);
}

bool BgfxCallback::cacheRead(uint64_t id, void* data, uint32_t size) {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (!m_impl->active() || data == nullptr || size == 0) {
        ++m_impl->stats.misses;
        return false;
    }

    const std::filesystem::path path = m_impl->pathFor(id);
    if (path.empty()) {
        ++m_impl->stats.misses;
        return false;
    }

    std::error_code sizeError;
    const std::uintmax_t fileSize = std::filesystem::file_size(path, sizeError);
    if (sizeError) {
        if (sizeError == std::errc::no_such_file_or_directory) {
            ++m_impl->stats.misses;
        } else {
            m_impl->stats.lastError = sizeError.message();
        }
        return false;
    }
    if (fileSize < sizeof(CacheFileHeader)) {
        m_impl->discard(path, "invalid PSO cache entry");
        return false;
    }

    std::ifstream input(path, std::ios::binary);
    CacheFileHeader header;
    if (!input.read(reinterpret_cast<char*>(&header), static_cast<std::streamsize>(sizeof(header)))) {
        m_impl->discard(path, "truncated PSO cache header");
        return false;
    }

    if (header.magic != kCacheMagic || header.version != kCacheVersion ||
        header.pipelineHash != id || header.payloadSize != size ||
        fileSize < sizeof(CacheFileHeader) + header.payloadSize) {
        m_impl->discard(path, "invalid PSO cache header");
        return false;
    }

    const auto start = std::chrono::steady_clock::now();
    if (!input.read(static_cast<char*>(data), static_cast<std::streamsize>(size)) ||
        fnv1a64(data, size) != header.checksum) {
        m_impl->discard(path, "corrupt PSO cache payload");
        return false;
    }

    ++m_impl->stats.hits;
    m_impl->stats.bytes += size;
    m_impl->stats.readMs += elapsedMs(start);
    m_impl->stats.lastError.clear();
    return true;
}

void BgfxCallback::cacheWrite(uint64_t id, const void* data, uint32_t size) {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (!m_impl->active() || m_impl->writeDisabled || data == nullptr || size == 0) {
        return;
    }

    const std::filesystem::path path = m_impl->pathFor(id);
    if (path.empty()) {
        return;
    }

    std::error_code createError;
    std::filesystem::create_directories(path.parent_path(), createError);
    if (createError) {
        m_impl->disableWrites("failed to create PSO cache directory: " + createError.message());
        return;
    }

    CacheFileHeader header;
    header.magic = kCacheMagic;
    header.version = kCacheVersion;
    header.pipelineHash = id;
    header.payloadSize = size;
    header.checksum = fnv1a64(data, size);

    std::filesystem::path temporary = path;
    temporary += ".tmp";

    const auto start = std::chrono::steady_clock::now();
    std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
    if (!output) {
        m_impl->disableWrites("failed to open PSO cache temporary file");
        return;
    }
    output.write(reinterpret_cast<const char*>(&header), static_cast<std::streamsize>(sizeof(header)));
    output.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
    output.close();
    if (!output) {
        std::error_code removeError;
        std::filesystem::remove(temporary, removeError);
        m_impl->disableWrites("failed to write PSO cache entry");
        return;
    }

#if defined(_WIN32)
    if (MoveFileExW(temporary.wstring().c_str(), path.wstring().c_str(),
                    MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) == 0) {
        const std::error_code error(static_cast<int>(GetLastError()), std::system_category());
        std::error_code removeError;
        std::filesystem::remove(temporary, removeError);
        m_impl->disableWrites("failed to replace PSO cache entry: " + error.message());
        return;
    }
#else
    std::error_code renameError;
    std::filesystem::rename(temporary, path, renameError);
    if (renameError) {
        std::error_code removeError;
        std::filesystem::remove(temporary, removeError);
        m_impl->disableWrites("failed to replace PSO cache entry: " + renameError.message());
        return;
    }
#endif

    m_impl->stats.bytes += size;
    m_impl->stats.writeMs += elapsedMs(start);
    m_impl->stats.lastError.clear();
}

PsoCacheStats BgfxCallback::cacheStats() const {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->stats;
}

bool BgfxCallback::clearCache(std::string* error) {
    std::lock_guard<std::mutex> lock(m_impl->mutex);

    if (!m_impl->stats.supported) {
        if (error != nullptr) {
            *error = "PSO cache is not supported by this backend";
        }
        return false;
    }
    if (!m_impl->stats.enabled) {
        if (error != nullptr) {
            *error = "PSO cache is not enabled";
        }
        return false;
    }

    const std::filesystem::path directory = m_impl->directory();
    if (directory.empty()) {
        if (error != nullptr) {
            *error = "PSO cache directory is empty";
        }
        return false;
    }

    std::error_code existsError;
    if (!std::filesystem::exists(directory, existsError)) {
        if (existsError) {
            m_impl->stats.lastError = existsError.message();
            if (error != nullptr) {
                *error = m_impl->stats.lastError;
            }
            return false;
        }
        m_impl->resetStats();
        if (error != nullptr) {
            error->clear();
        }
        return true;
    }

    std::vector<std::filesystem::path> files;
    std::error_code iterateError;
    for (std::filesystem::recursive_directory_iterator iterator(directory, iterateError), end;
         !iterateError && iterator != end; iterator.increment(iterateError)) {
        std::error_code typeError;
        if (iterator->is_regular_file(typeError) && !typeError) {
            files.push_back(iterator->path());
        }
    }
    if (iterateError) {
        m_impl->stats.lastError = iterateError.message();
        if (error != nullptr) {
            *error = m_impl->stats.lastError;
        }
        return false;
    }

    for (const std::filesystem::path& file : files) {
        std::error_code removeError;
        std::filesystem::remove(file, removeError);
        if (removeError) {
            m_impl->stats.lastError = removeError.message();
            if (error != nullptr) {
                *error = m_impl->stats.lastError;
            }
            return false;
        }
    }

    m_impl->resetStats();
    if (error != nullptr) {
        error->clear();
    }
    return true;
}

void BgfxCallback::setCacheSupported(bool supported) noexcept {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    m_impl->stats.supported = supported;
    m_impl->stats.enabled = supported && m_impl->config.enabled && !m_impl->config.directory.empty();
    if (supported) {
        m_impl->writeDisabled = false;
    }
}

void BgfxCallback::setCacheEnabled(bool enabled) noexcept {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    m_impl->config.enabled = enabled;
    m_impl->stats.enabled = m_impl->stats.supported && enabled && !m_impl->config.directory.empty();
    if (enabled) {
        m_impl->writeDisabled = false;
    }
}

void BgfxCallback::screenShot(const char* filePath, uint32_t width, uint32_t height, uint32_t pitch,
                              bgfx::TextureFormat::Enum format, const void* data, uint32_t size, bool yflip) {
    if (filePath == nullptr || data == nullptr || width == 0 || height == 0) {
        return;
    }

    const bimg::TextureFormat::Enum sourceFormat = toBimg(format);
    if (sourceFormat == bimg::TextureFormat::Count) {
        HBG_LOGW("screenshot: unsupported bgfx format {}", static_cast<int>(format));
        return;
    }

    const uint32_t rowBytes = width * bimg::getBitsPerPixel(sourceFormat) / 8;
    if (pitch < rowBytes || size < pitch * height) {
        HBG_LOGW("screenshot: invalid source buffer ({}x{}, pitch={}, size={})", width, height, pitch, size);
        return;
    }

    bx::FileWriter writer;
    bx::Error error;
    if (!writer.open(bx::FilePath(filePath), false, &error)) {
        HBG_LOGW("screenshot: failed to open '{}'", filePath);
        return;
    }

    const int32_t written =
        bimg::imageWritePng(&writer, width, height, pitch, data, sourceFormat, yflip, &error);
    writer.close();
    if (written <= 0 || !error.isOk()) {
        HBG_LOGW("screenshot: PNG encoding failed");
        return;
    }
    HBG_LOGI("screenshot: wrote '{}' ({}x{})", filePath, width, height);
}

} // namespace hbg::gfx
