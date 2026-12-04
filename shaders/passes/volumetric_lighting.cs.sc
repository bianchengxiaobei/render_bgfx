#include "bgfx_compute.sh"
#include "common/common.sc"
#include "common/light_data.sc"
#include "lighting/shadows.sc"

IMAGE3D_RO(s_fogVBufferDensity, rgba16f, 0);
IMAGE3D_WO(s_fogVBufferLighting, rgba16f, 1);
IMAGE3D_WO(s_fogVBufferLightCount, rgba16f, 2);

bool hbgFogLightingMultipleScattering()
{
    return u_fog_vbuffer.z > 0.5;
}

float hbgFogVBufferSliceDistance(float normalized, float depthExtent, bool logDistribution)
{
    if (logDistribution)
    {
        return depthExtent * (exp2(4.0 * normalized) - 1.0) / 15.0;
    }
    return normalized * depthExtent;
}

float hbgFogVBufferHash(int3 voxel, float frame)
{
    uint value = uint(voxel.x) * 73856093u ^ uint(voxel.y) * 19349663u ^ uint(voxel.z) * 83492791u;
    value += uint(frame) * 1664525u + 1013904223u;
    value ^= value >> 13u;
    value *= 1274126177u;
    return float(value & 0x00ffffffu) * (1.0 / 16777215.0);
}

float hbgFogLightingPhase(float anisotropy, float cosTheta)
{
    const float g = clamp(anisotropy, -0.99, 0.99);
    const float g2 = g * g;
    const float constant = (3.0 / (8.0 * HBG_PI)) * (1.0 - g2) / (2.0 + g2);
    const float symmetric = 1.0 + cosTheta * cosTheta;
    const float x = max(1.0 + g2 - 2.0 * g * cosTheta, 1.0e-4);
    return constant * symmetric * pow(x, -1.5);
}

vec3 hbgFogLightingSH9(vec3 normal)
{
    const vec4 vA = vec4(normal, 1.0);
    vec3 result;
    result.r = dot(u_environment_shAr, vA);
    result.g = dot(u_environment_shAg, vA);
    result.b = dot(u_environment_shAb, vA);

    const vec4 vB = normal.xyzz * normal.yzzx;
    vec3 quadratic;
    quadratic.r = dot(u_environment_shBr, vB);
    quadratic.g = dot(u_environment_shBg, vB);
    quadratic.b = dot(u_environment_shBb, vB);

    const float vC = normal.x * normal.x - normal.y * normal.y;
    result += quadratic + u_environment_shCr.xyz * vC;
    return max(result, vec3(0.0, 0.0, 0.0));
}

struct HbgFogPunctualSample
{
    vec3 radiance;
    float attenuation;
};

HbgFogPunctualSample hbgFogLightingPunctualSample(HbgLightData light, vec3 samplePosition, vec3 rayDirection,
                                                   float anisotropy, float multiScatterWeight)
{
    HbgFogPunctualSample result = {vec3(0.0, 0.0, 0.0), 0.0};
    const int lightType = hbgLightType(light.shadowFlags);

    if (lightType == 3 || lightType == 4)
    {
        if (u_fog_lightingOptions.x >= 0.5)
        {
            const vec3 right = normalize(light.rightHalfWidth.xyz);
            const vec3 up = normalize(light.upHalfHeight.xyz);
            const float halfWidth = max(light.rightHalfWidth.w, 0.0);
            const float halfHeight = max(light.upHalfHeight.w, 0.0);
            if (halfWidth > 1.0e-6 && (lightType != 3 || halfHeight > 1.0e-6))
            {
                const vec3 offset = samplePosition - light.positionRange.xyz;
                vec3 closest = light.positionRange.xyz +
                               right * clamp(dot(offset, right), -halfWidth, halfWidth);
                if (lightType == 3)
                {
                    closest += up * clamp(dot(offset, up), -halfHeight, halfHeight);
                }

                const vec3 toLight = closest - samplePosition;
                const float distanceSq = max(dot(toLight, toLight), 1.0e-4);
                const vec3 lightDirection = toLight * inversesqrt(distanceSq);
                const float area = lightType == 3 ? 4.0 * halfWidth * halfHeight : 2.0 * halfWidth;
                const float areaFactor = clamp(area / max(area + distanceSq, 1.0e-6), 0.0, 1.0);
                result.attenuation =
                    hbgDistanceAttenuation(distanceSq, light.positionRange.w) * areaFactor;

                const float cosLight = dot(lightDirection, rayDirection);
                float phase = hbgFogLightingPhase(anisotropy, cosLight);
                if (multiScatterWeight > 0.0)
                {
                    phase += hbgFogLightingPhase(-anisotropy * 0.5, cosLight) * multiScatterWeight;
                }
                result.radiance = max(light.colorIntensity.rgb, vec3(0.0, 0.0, 0.0)) *
                                  light.colorIntensity.w * result.attenuation * phase;
            }
        }
    }
    else if (lightType == 1 || lightType == 2)
    {
        const vec3 toLight = light.positionRange.xyz - samplePosition;
        const float distanceSq = max(dot(toLight, toLight), 1.0e-4);
        const vec3 lightDirection = toLight * inversesqrt(distanceSq);
        float attenuation = hbgDistanceAttenuation(distanceSq, light.positionRange.w);
        if (lightType == 2)
        {
            const float cosTheta = dot(normalize(light.directionCone.xyz), -lightDirection);
            attenuation *= hbgSpotAttenuation(cosTheta, light.directionCone.w, light.shadowFlags.y);
        }
        result.attenuation = attenuation;

        float visibility = 1.0;
        if (u_fog_params3.w > 0.5 && hbgLightCastShadow(light.shadowFlags) && light.shadowFlags.x >= 0.0)
        {
            visibility = hbgSamplePunctualShadow(int(light.shadowFlags.x + 0.5), lightType,
                                                 light.positionRange.xyz, light.directionCone.xyz,
                                                 samplePosition, -rayDirection);
        }

        const float cosLight = dot(lightDirection, rayDirection);
        float phase = hbgFogLightingPhase(anisotropy, cosLight);
        if (multiScatterWeight > 0.0)
        {
            const float phaseWide = hbgFogLightingPhase(-anisotropy * 0.5, cosLight);
            phase += phaseWide * multiScatterWeight;
        }
        result.radiance = max(light.colorIntensity.rgb, vec3(0.0, 0.0, 0.0)) * light.colorIntensity.w *
                          attenuation * visibility * phase;
    }
    return result;
}

NUM_THREADS(8, 8, 4)

void main()
{
    const ivec3 voxel = ivec3(gl_GlobalInvocationID.xyz);
    const ivec3 size = imageSize(s_fogVBufferDensity);
    if (any(greaterThanEqual(voxel, size)))
    {
        return;
    }

    const vec4 density = imageLoad(s_fogVBufferDensity, voxel);
    const vec3 scattering = max(density.rgb, vec3(0.0, 0.0, 0.0));
    const float extinction = max(density.a, 0.0);
if (extinction <= 1.0e-6 || dot(scattering, vec3(1.0, 1.0, 1.0)) <= 1.0e-8)
    {
        imageStore(s_fogVBufferLighting, voxel, vec4(0.0, 0.0, 0.0, extinction));
        imageStore(s_fogVBufferLightCount, voxel, vec4(0.0, 0.0, 0.0, 1.0));
        return;
    }

    const vec2 uv = (vec2(voxel.xy) + vec2(0.5, 0.5)) / vec2(size.xy);
    const vec3 cameraPosition = u_global_cameraPos.xyz;
    const vec4 farWorld = mul(u_global_invViewProj, vec4(uv * 2.0 - 1.0, 1.0, 1.0));
    const vec3 rayDirection = normalize(farWorld.xyz / max(farWorld.w, 1.0e-6) - cameraPosition);

    const float anisotropy = clamp(u_fog_params.w, -0.99, 0.99);
    const float globalLightProbeDimmer = max(u_fog_params2.w, 0.0);
    const vec3 lightDirection = normalize(u_pass_lightDirection.xyz);
    const vec3 directionalRadiance = u_pass_lightColor.rgb * max(u_pass_lightDirection.w, 0.0);
    const vec3 ambientRadiance = hbgFogLightingSH9(rayDirection) * globalLightProbeDimmer;

    float multiScatterWeight = 0.0;
    if (hbgFogLightingMultipleScattering())
    {
        multiScatterWeight = 0.25 * dot(max(u_fog_albedo.rgb, vec3(0.0, 0.0, 0.0)), vec3(0.333333, 0.333333, 0.333333));
    }

    const float cosLight = dot(lightDirection, rayDirection);
    float phase = hbgFogLightingPhase(anisotropy, cosLight);
    if (multiScatterWeight > 0.0)
    {
        phase += hbgFogLightingPhase(-anisotropy * 0.5, cosLight) * multiScatterWeight;
    }

    const float normalized = (float(voxel.z) + 0.5) / float(size.z);
    const float depthExtent = max(u_fog_vbuffer.x, 0.1);
    const bool logDistribution = u_fog_params5.w > 0.5;
    const float sliceDistance = hbgFogVBufferSliceDistance(normalized, depthExtent, logDistribution);
    float sampleJitter = 0.0;
    const bool vBufferHistoryActive = mod(floor(u_fog_vbuffer.y * 0.25), 2.0) > 0.5;
    if (u_fog_params5.y > 0.5 && vBufferHistoryActive)
    {
        float sliceThickness = depthExtent / float(max(size.z, 1));
        if (logDistribution)
        {
            const float normalizedStep = 0.5 / float(max(size.z, 1));
            const float upperDistance =
                hbgFogVBufferSliceDistance(min(normalized + normalizedStep, 1.0), depthExtent, true);
            sliceThickness = max(upperDistance - sliceDistance, 0.0) * 2.0;
        }
        sampleJitter = (hbgFogVBufferHash(voxel, u_fog_vbuffer.w) - 0.5) * sliceThickness;
    }
    const float sampleDistance = clamp(sliceDistance + sampleJitter, 0.0, depthExtent);
    const vec3 samplePosition = cameraPosition + rayDirection * sampleDistance;

    float directionalVisibility = 1.0;
    if (u_fog_params3.x > 0.5)
    {
        directionalVisibility = hbgSampleDirectionalShadowVolumetric(samplePosition, -rayDirection);
    }

    vec3 radiance = directionalRadiance * phase * directionalVisibility + ambientRadiance;
    int activeLightCount = dot(directionalRadiance, vec3(1.0, 1.0, 1.0)) > 1.0e-6 ? 1 : 0;

    const int lightCount = min(int(u_pass_lightCounts.x + 0.5), hbgLightListCapacity());
    const int directionalCount = min(int(u_pass_lightCounts.y + 0.5), lightCount);
    const int maxLights = clamp(int(u_fog_params5.x + 0.5), 0, 16);
    const int punctualCount = u_fog_params3.y > 0.5 ? min(lightCount - directionalCount, maxLights) : 0;
    for (int offset = 0; offset < 16; ++offset)
    {
        if (offset >= punctualCount)
        {
break;
        }
        const HbgFogPunctualSample punctual =
            hbgFogLightingPunctualSample(hbgLoadLightData(directionalCount + offset), samplePosition,
                                         rayDirection, anisotropy, multiScatterWeight);
        radiance += punctual.radiance;
        if (punctual.attenuation > 1.0e-6)
        {
            activeLightCount += 1;
        }
    }

    const vec3 inScattering = scattering * radiance;
    imageStore(s_fogVBufferLighting, voxel, vec4(inScattering, extinction));
    imageStore(s_fogVBufferLightCount, voxel, vec4(float(min(activeLightCount, 24)), 0.0, 0.0, 1.0));
}