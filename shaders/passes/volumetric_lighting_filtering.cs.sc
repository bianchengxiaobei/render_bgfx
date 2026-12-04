#include "bgfx_compute.sh"
#include "common/common.sc"

IMAGE3D_RO(s_fogVBufferLightingIn, rgba16f, 0);
IMAGE3D_WO(s_fogVBufferLightingOut, rgba16f, 1);
SAMPLER3D(s_fogVBufferHistory, 2);
SAMPLER2D(s_fogVBufferSurface, 3);
SAMPLER2D(s_fogVBufferSurfaceHistory, 4);

float hbgFogVBufferSliceDistance(float normalized, float depthExtent, float logDistribution)
{
    if (logDistribution > 0.5)
    {
        const float curve = 16.0;
        return depthExtent * (exp2(4.0 * normalized) - 1.0) / (curve - 1.0);
    }
    return normalized * depthExtent;
}

float hbgFogVBufferNormalizedDistance(float distance, float depthExtent, float logDistribution)
{
    if (logDistribution > 0.5)
    {
        const float curve = 16.0;
        return clamp(0.25 * log2(1.0 + max(distance, 0.0) * (curve - 1.0) / depthExtent), 0.0, 1.0);
    }
    return clamp(distance / depthExtent, 0.0, 1.0);
}

vec3 hbgFogVBufferWorldPosition(vec2 uv, float normalized, float depthExtent, float logDistribution)
{
    const float distance = hbgFogVBufferSliceDistance(normalized, depthExtent, logDistribution);
    const vec3 cameraPosition = u_global_cameraPos.xyz;
    vec4 farClip = vec4(uv * 2.0 - 1.0, 1.0, 1.0);
    vec4 farWorld = mul(u_global_invViewProj, farClip);
    farWorld.xyz /= max(farWorld.w, 1.0e-6);
    return cameraPosition + normalize(farWorld.xyz - cameraPosition) * distance;
}

NUM_THREADS(8, 8, 4)

void main()
{
    const ivec3 voxel = ivec3(gl_GlobalInvocationID.xyz);
    const ivec3 size = imageSize(s_fogVBufferLightingIn);
    if (any(greaterThanEqual(voxel, size)))
    {
        return;
    }

    const vec2 uv = (vec2(voxel.xy) + vec2(0.5, 0.5)) / vec2(size.xy);
    const vec4 center = imageLoad(s_fogVBufferLightingIn, voxel);
    if (center.a <= 1.0e-6)
    {
        imageStore(s_fogVBufferLightingOut, voxel, vec4(0.0, 0.0, 0.0, center.a));
        return;
    }

    vec3 radiance = center.rgb * 2.0;
    vec3 radianceMin = center.rgb;
    vec3 radianceMax = center.rgb;
    float densityMin = center.a;
    float densityMax = center.a;
    float weightSum = 2.0;
    const ivec3 maxVoxel = size - ivec3(1, 1, 1);
    for (int z = -1; z <= 1; ++z)
    {
        for (int y = -1; y <= 1; ++y)
        {
            for (int x = -1; x <= 1; ++x)
            {
                if (x == 0 && y == 0 && z == 0)
                {
                    continue;
                }
                const ivec3 neighborVoxel = clamp(voxel + ivec3(x, y, z), ivec3(0, 0, 0), maxVoxel);
                const vec4 neighbor = imageLoad(s_fogVBufferLightingIn, neighborVoxel);
                radianceMin = min(radianceMin, neighbor.rgb);
                radianceMax = max(radianceMax, neighbor.rgb);
                densityMin = min(densityMin, neighbor.a);
                densityMax = max(densityMax, neighbor.a);
                const float weight = 1.0 / (0.02 + abs(neighbor.a - center.a));
                radiance += neighbor.rgb * weight;
                weightSum += weight;
            }
        }
    }

    vec3 filteredRadiance = radiance / weightSum;
    const float historyWeight = clamp(u_fog_params4.z, 0.0, 1.0);
    if (mod(floor(u_fog_vbuffer.y * 0.25), 2.0) > 0.5 && historyWeight > 0.0)
    {
        const float depthExtent = max(u_fog_vbuffer.x, 0.1);
        const float logDistribution = u_fog_params5.w;
        const float normalized = (float(voxel.z) + 0.5) / float(size.z);
        const vec4 currentSurface = texture2DLod(s_fogVBufferSurface, uv, 0.0);
        const vec3 worldPosition =
            hbgFogVBufferWorldPosition(uv, normalized, depthExtent, logDistribution);
        vec4 previousClip = mul(u_global_prevViewProj, vec4(worldPosition, 1.0));
        if (previousClip.w > 1.0e-4)
        {
            const vec2 previousUv = previousClip.xy / previousClip.w * 0.5 + 0.5;
            const float previousDistance = length(worldPosition - u_global_prevCameraPos.xyz);
            if (all(greaterThanEqual(previousUv, vec2(0.0, 0.0))) &&
                all(lessThanEqual(previousUv, vec2(1.0, 1.0))) && previousDistance <= depthExtent)
            {
                const float previousNormalized =
                    hbgFogVBufferNormalizedDistance(previousDistance, depthExtent, logDistribution);
                const vec4 history =
                    texture3DLod(s_fogVBufferHistory, vec3(previousUv, previousNormalized), 0.0);
                const vec4 previousSurface =
                    texture2DLod(s_fogVBufferSurfaceHistory, previousUv, 0.0);
                const float surfaceTolerance = max(0.05, 0.02 * max(currentSurface.x, 1.0));
                const bool surfaceMatches =
                    dot(previousSurface.yzw, previousSurface.yzw) > 1.0e-6 &&
                    abs(currentSurface.x - previousSurface.x) <= surfaceTolerance &&
                    dot(normalize(currentSurface.yzw), normalize(previousSurface.yzw)) >= 0.9;
                const float densityDelta = abs(history.a - center.a) / max(center.a, 1.0e-4);
                const float densityTolerance = 0.05 * max(densityMax, 1.0e-4);
                const bool densityInRange = history.a >= densityMin - densityTolerance &&
                                            history.a <= densityMax + densityTolerance;
                if (surfaceMatches && densityDelta < 1.0 && densityInRange)
                {
                    const vec3 clampedHistory = clamp(history.rgb, radianceMin, radianceMax);
                    filteredRadiance = mix(filteredRadiance, clampedHistory, historyWeight);
                }
            }
        }
    }
    imageStore(s_fogVBufferLightingOut, voxel, vec4(filteredRadiance, center.a));
}