#include "render/scene/render_scene.h"

#include <cmath>

namespace hbg::render {
namespace {

constexpr float kDegreesToRadians = 3.14159265358979323846f / 180.0f;

float finiteOr(float value, float fallback) {
    return std::isfinite(value) ? value : fallback;
}

Mat4 eulerRotation(const Vec3& degrees) {
    const float x = degrees.x * kDegreesToRadians;
    const float y = degrees.y * kDegreesToRadians;
    const float z = degrees.z * kDegreesToRadians;
    const float cx = std::cos(x);
    const float sx = std::sin(x);
    const float cy = std::cos(y);
    const float sy = std::sin(y);
    const float cz = std::cos(z);
    const float sz = std::sin(z);

    Mat4 rotationX = Mat4::identity();
    rotationX[5] = cx;
    rotationX[6] = sx;
    rotationX[9] = -sx;
    rotationX[10] = cx;

    Mat4 rotationY = Mat4::identity();
    rotationY[0] = cy;
    rotationY[2] = -sy;
    rotationY[8] = sy;
    rotationY[10] = cy;

    Mat4 rotationZ = Mat4::identity();
    rotationZ[0] = cz;
    rotationZ[1] = sz;
    rotationZ[4] = -sz;
    rotationZ[5] = cz;

    return rotationZ * rotationY * rotationX;
}

} // namespace


void sanitizeVfxFogSettings(VfxFogSettings& settings) {
    settings.albedo = Vec3(std::clamp(finiteOr(settings.albedo.x, 1.0f), 0.0f, 4.0f),
                           std::clamp(finiteOr(settings.albedo.y, 1.0f), 0.0f, 4.0f),
                           std::clamp(finiteOr(settings.albedo.z, 1.0f), 0.0f, 4.0f));
    settings.meanFreePath = std::clamp(finiteOr(settings.meanFreePath, 10.0f), 0.05f, 1000000.0f);
    settings.edgeFade = std::clamp(finiteOr(settings.edgeFade, 0.2f), 0.0f, 1.0f);
    settings.boundsPadding = std::clamp(finiteOr(settings.boundsPadding, 0.25f), 0.0f, 1000.0f);
    settings.distanceFadeStart = std::max(finiteOr(settings.distanceFadeStart, 10000.0f), 0.0f);
    settings.distanceFadeEnd = std::max(finiteOr(settings.distanceFadeEnd, settings.distanceFadeStart),
                                        settings.distanceFadeStart);
    if (settings.distanceFadeEnd <= settings.distanceFadeStart) {
        settings.distanceFadeEnd = settings.distanceFadeStart + 0.00001526f;
    }
}

bool sameVfxFogSettings(const VfxFogSettings& left, const VfxFogSettings& right) {
    return left.enabled == right.enabled && left.albedo.x == right.albedo.x &&
           left.albedo.y == right.albedo.y && left.albedo.z == right.albedo.z &&
           left.meanFreePath == right.meanFreePath && left.edgeFade == right.edgeFade &&
           left.falloff == right.falloff && left.boundsPadding == right.boundsPadding &&
           left.distanceFadeStart == right.distanceFadeStart &&
           left.distanceFadeEnd == right.distanceFadeEnd;
}

LocalFogVolume makeVfxFogVolume(const VfxFogSettings& settings, const Bounds& bounds) {
    LocalFogVolume volume;
    volume.name = "VFX fog volume";
    volume.enabled = settings.enabled && bounds.valid();
    if (!volume.enabled) {
        return volume;
    }

    volume.center = bounds.center();
    const Vec3 extents = bounds.extents();
    const float padding = settings.boundsPadding;
    volume.size = Vec3(extents.x * 2.0f + padding * 2.0f, extents.y * 2.0f + padding * 2.0f,
                       extents.z * 2.0f + padding * 2.0f);
    volume.albedo = settings.albedo;
    volume.meanFreePath = settings.meanFreePath;
    volume.positiveFade = Vec3(settings.edgeFade, settings.edgeFade, settings.edgeFade);
    volume.negativeFade = volume.positiveFade;
    volume.falloff = settings.falloff;
    volume.distanceFadeStart = settings.distanceFadeStart;
    volume.distanceFadeEnd = settings.distanceFadeEnd;
    volume.maskImage = -1;
    volume.maskIntensity = 0.0f;
    sanitizeLocalFogVolume(volume);
    return volume;
}

Mat4 vfxInstanceWorld(const VfxInstance& instance) {
    if (instance.hasWorldTransform) {
        return instance.worldTransform;
    }

    Mat4 scale = Mat4::identity();
    scale[0] = instance.scale.x;
    scale[5] = instance.scale.y;
    scale[10] = instance.scale.z;

    Mat4 translation = Mat4::identity();
    translation[12] = instance.position.x;
    translation[13] = instance.position.y;
    translation[14] = instance.position.z;
    return translation * eulerRotation(instance.rotation) * scale;
}

bool applyCameraFrameSettingsOverrides(std::vector<Camera>& cameras,
                                       const std::vector<FrameSettingsCameraOverride>& overrides,
                                       std::string* error) {
    for (const FrameSettingsCameraOverride& override : overrides) {
        Camera* camera = nullptr;
        if (override.hasIndex) {
            if (override.index >= cameras.size()) {
                if (error != nullptr) {
                    *error = "camera frame settings index out of range: " + std::to_string(override.index);
                }
                return false;
            }
            camera = &cameras[override.index];
        } else if (!override.name.empty()) {
            for (Camera& candidate : cameras) {
                if (candidate.name == override.name) {
                    camera = &candidate;
                    break;
                }
            }
            if (camera == nullptr) {
                if (error != nullptr) {
                    *error = "camera frame settings name not found: '" + override.name + "'";
                }
                return false;
            }
        } else {
            if (error != nullptr) {
                *error = "camera frame settings require index or name";
            }
            return false;
        }

        camera->hasCustomFrameSettings = true;
        camera->frameSettings = override.settings;
        camera->frameSettingsMask = override.mask;
    }
    return true;
}

void RenderScene::recomputeBounds() {
    bounds = {};
    for (const RenderObject& object : objects) {
        bounds.expand(object.worldBounds);
    }
    for (const Sprite& sprite : sprites) {
        bounds.expand(sprite.worldBounds);
    }
}

} // namespace hbg::render
