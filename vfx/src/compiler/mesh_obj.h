#pragma once

#include "vfx/types.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace vfx::detail {

struct ExternalMesh {
    std::vector<float> vertexData;
    std::uint32_t vertexCount = 0;
    Bounds bounds;
};

bool loadObjMesh(const std::filesystem::path& path, ExternalMesh& mesh, std::string& error);

} // namespace vfx::detail
