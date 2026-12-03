#include "mesh_obj.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace vfx::detail {
namespace {

constexpr std::uint32_t kMaxExternalMeshVertices = 255u;

std::string trim(std::string value) {
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return {};
    }
    const auto last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1u);
}

bool parseInt(std::string_view text, int& value) {
    try {
        std::size_t consumed = 0;
        const int parsed = std::stoi(std::string(text), &consumed);
        if (consumed != text.size()) {
            return false;
        }
        value = parsed;
        return true;
    } catch (...) {
        return false;
    }
}


struct FaceCorner {
    int position = 0;
    int uv = 0;
    int normal = 0;
};

FaceCorner parseCorner(std::string_view token) {
    FaceCorner corner;
    const auto first = token.find('/');
    if (first == std::string_view::npos) {
        parseInt(token, corner.position);
        return corner;
    }
    parseInt(token.substr(0, first), corner.position);
    const auto second = token.find('/', first + 1u);
    const std::string_view uv = second == std::string_view::npos
                                    ? token.substr(first + 1u)
                                    : token.substr(first + 1u, second - first - 1u);
    if (!uv.empty()) {
        parseInt(uv, corner.uv);
    }
    if (second != std::string_view::npos && second + 1u < token.size()) {
        parseInt(token.substr(second + 1u), corner.normal);
    }
    return corner;
}

int resolveIndex(int value, std::size_t count) {
    if (value > 0) {
        return value - 1;
    }
    if (value < 0) {
        return static_cast<int>(count) + value;
    }
    return -1;
}

Vec3 subtract(const Vec3& a, const Vec3& b) {
    return Vec3{a.x - b.x, a.y - b.y, a.z - b.z};
}

Vec3 cross(const Vec3& a, const Vec3& b) {
    return Vec3{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

Vec3 normalize(const Vec3& value) {
    const float length = std::sqrt(value.x * value.x + value.y * value.y + value.z * value.z);
    if (!(length > 1.0e-8f)) {
        return Vec3{0.0f, 0.0f, 1.0f};
    }
    return Vec3{value.x / length, value.y / length, value.z / length};
}

void appendVertex(std::vector<float>& data, const Vec3& position, const Vec3& normal,
                  const Vec2& uv) {
    data.push_back(position.x);
    data.push_back(position.y);
    data.push_back(position.z);
    data.push_back(normal.x);
    data.push_back(normal.y);
    data.push_back(normal.z);
    data.push_back(uv.x);
    data.push_back(uv.y);
}

} // namespace

bool loadObjMesh(const std::filesystem::path& path, ExternalMesh& mesh, std::string& error) {
    error.clear();
    mesh = {};
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        error = "failed to open external mesh '" + path.string() + "'";
        return false;
    }
    std::vector<Vec3> positions;
    std::vector<Vec3> normals;
    std::vector<Vec2> uvs;
    std::string line;
    std::uint32_t lineNumber = 0;
    while (std::getline(file, line)) {
        ++lineNumber;
        const auto comment = line.find('#');
        if (comment != std::string::npos) {
            line.resize(comment);
        }
        line = trim(std::move(line));
        if (line.empty()) {
            continue;
        }
        std::istringstream stream(line);
        std::string keyword;
        stream >> keyword;
        if (keyword == "v") {
            Vec3 position;
            if (!(stream >> position.x >> position.y >> position.z) ||
                !std::isfinite(position.x) || !std::isfinite(position.y) ||
                !std::isfinite(position.z)) {
                error = "invalid OBJ vertex at line " + std::to_string(lineNumber);
                return false;
            }
            positions.push_back(position);
        } else if (keyword == "vn") {
            Vec3 normal;
            if (!(stream >> normal.x >> normal.y >> normal.z)) {
                error = "invalid OBJ normal at line " + std::to_string(lineNumber);
                return false;
            }
            normals.push_back(normal);
        } else if (keyword == "vt") {
            Vec2 uv;
            if (!(stream >> uv.x >> uv.y)) {
                error = "invalid OBJ texture coordinate at line " + std::to_string(lineNumber);
                return false;
            }
            uvs.push_back(uv);
        } else if (keyword == "f") {
            std::vector<FaceCorner> face;
            std::string token;
            while (stream >> token) {
                face.push_back(parseCorner(token));
            }
            if (face.size() < 3u) {
                error = "OBJ face has fewer than three vertices at line " +
                        std::to_string(lineNumber);
                return false;
            }
            for (const FaceCorner& corner : face) {
                if (corner.position == 0 ||
                    resolveIndex(corner.position, positions.size()) < 0 ||
                    static_cast<std::size_t>(resolveIndex(corner.position, positions.size())) >=
                        positions.size() ||
                    (corner.uv != 0 &&
                     (resolveIndex(corner.uv, uvs.size()) < 0 ||
                      static_cast<std::size_t>(resolveIndex(corner.uv, uvs.size())) >= uvs.size())) ||
                    (corner.normal != 0 &&
                     (resolveIndex(corner.normal, normals.size()) < 0 ||
                      static_cast<std::size_t>(resolveIndex(corner.normal, normals.size())) >=
                          normals.size()))) {
                    error = "OBJ face references an invalid index at line " +
                            std::to_string(lineNumber);
                    return false;
                }
            }
            for (std::size_t i = 1u; i + 1u < face.size(); ++i) {
                const FaceCorner triangle[3] = {face[0], face[i], face[i + 1u]};
                Vec3 trianglePositions[3];
                for (std::size_t corner = 0; corner < 3u; ++corner) {
                    trianglePositions[corner] =
                        positions[static_cast<std::size_t>(
                            resolveIndex(triangle[corner].position, positions.size()))];
                }
                const Vec3 fallback = normalize(cross(subtract(trianglePositions[1], trianglePositions[0]),
                                                      subtract(trianglePositions[2], trianglePositions[0])));
                for (std::size_t corner = 0; corner < 3u; ++corner) {
                    const FaceCorner& source = triangle[corner];
                    const Vec3 position =
                        positions[static_cast<std::size_t>(resolveIndex(source.position, positions.size()))];
                    const Vec3 normal =
                        source.normal != 0
                            ? normalize(normals[static_cast<std::size_t>(
                                  resolveIndex(source.normal, normals.size()))])
                            : fallback;
                    const Vec2 uv =
                        source.uv != 0
                            ? uvs[static_cast<std::size_t>(resolveIndex(source.uv, uvs.size()))]
                            : Vec2{};
                    if (mesh.vertexData.size() / 8u >= kMaxExternalMeshVertices) {
                        error = "external mesh exceeds " +
                                std::to_string(kMaxExternalMeshVertices) + " vertices";
                        return false;
                    }
                    appendVertex(mesh.vertexData, position, normal, uv);
                    if (!mesh.bounds.valid) {
                        mesh.bounds.min = position;
                        mesh.bounds.max = position;
                        mesh.bounds.valid = true;
                    } else {
                        mesh.bounds.min.x = std::min(mesh.bounds.min.x, position.x);
                        mesh.bounds.min.y = std::min(mesh.bounds.min.y, position.y);
                        mesh.bounds.min.z = std::min(mesh.bounds.min.z, position.z);
                        mesh.bounds.max.x = std::max(mesh.bounds.max.x, position.x);
                        mesh.bounds.max.y = std::max(mesh.bounds.max.y, position.y);
                        mesh.bounds.max.z = std::max(mesh.bounds.max.z, position.z);
                    }
                }
            }
        }
    }
    if (!file.eof()) {
        error = "failed to read external mesh '" + path.string() + "'";
        return false;
    }
    if (mesh.vertexData.empty() || !mesh.bounds.valid) {
        error = "external mesh '" + path.string() + "' has no triangle geometry";
        return false;
    }
    mesh.vertexCount = static_cast<std::uint32_t>(mesh.vertexData.size() / 8u);
    return true;
}

} // namespace vfx::detail
