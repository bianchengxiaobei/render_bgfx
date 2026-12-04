#pragma once

#include <cstdint>
#include <string>

namespace hbg::gfx {

struct PsoCacheStats {
    bool supported = false;
    bool enabled = false;
    std::uint64_t hits = 0;
    std::uint64_t misses = 0;
    std::uint64_t bytes = 0;
    double readMs = 0.0;
    double writeMs = 0.0;
    double warmupMs = 0.0;
    std::string lastError;
};

struct PsoCacheConfig {
    std::string directory;
    std::string version = "1";
    bool enabled = true;
};

} // namespace hbg::gfx
