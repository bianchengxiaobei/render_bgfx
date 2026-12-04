#include "bgfx_compute.sh"
#include "common/common.sc"
#include "common/fog_density_hook.sc"
#include "common/fog_local.sc"
#include "material/normal_buffer.sc"

IMAGE3D_WO(s_fogVBufferOut, rgba16f, 0);
IMAGE2D_WO(s_fogVBufferSurfaceOut, rgba16f, 1);
SAMPLER2D(s_depthSource, 5);
SAMPLER2D(s_normalBuffer, 6);

vec3 hbgFogVBufferWorldPosition(vec2 uv, float rawDepth)
{
    const vec4 clip = vec4(uv * 2.0 - 1.0, rawDepth, 1.0);
    vec4 world = mul(u_global_invViewProj, clip);
    world.xyz /= max(world.w, 1.0e-6);
    return world.xyz;
}

float hbgFogVBufferSliceDistance(float normalized, float depthExtent, float logDistribution)
{
    if (logDistribution > 0.5)
    {
        const float curve = 16.0;
        return depthExtent * (exp2(4.0 * normalized) - 1.0) / (curve - 1.0);
    }
    return normalized * depthExtent;
}

vec4 hbgFogVBufferSurface(vec2 uv, float depthExtent)
{
    const float rawDepth = texture2DLod(s_depthSource, uv, 0.0).r;
    if (rawDepth >= 0.999999)
    {
        return vec4(depthExtent, vec3(0.0, 0.0, 1.0));
    }

    const vec3 worldPosition = hbgFogVBufferWorldPosition(uv, rawDepth);
    const float distance = min(length(worldPosition - u_global_cameraPos.xyz), depthExtent);
    vec3 normal = vec3(0.0, 0.0, 1.0);
    const vec4 normalData = texture2DLod(s_normalBuffer, uv, 0.0);
    if (dot(normalData.xyz, normalData.xyz) > 1.0e-6)
    {
        normal = hbgDecodeNormalBuffer(normalData);
    }
    return vec4(distance, normal);
}

NUM_THREADS(8, 8, 4)

void main()
{
    const ivec3 voxel = ivec3(gl_GlobalInvocationID.xyz);
    const ivec3 size = imageSize(s_fogVBufferOut);
    if (any(greaterThanEqual(voxel, size)))
    {
        return;
    }

    const vec2 uv = (vec2(voxel.xy) + vec2(0.5, 0.5)) / vec2(size.xy);
    const float normalized = (float(voxel.z) + 0.5) / float(size.z);
    const float depthExtent = max(u_fog_vbuffer.x, 0.1);
    const float distance = hbgFogVBufferSliceDistance(normalized, depthExtent, u_fog_params5.w);

    const vec3 cameraPosition = u_global_cameraPos.xyz;
    const vec3 farPosition = hbgFogVBufferWorldPosition(uv, 1.0);
    const vec3 rayDirection = normalize(farPosition - cameraPosition);
    const vec3 worldPosition = cameraPosition + rayDirection * distance;

    const float height = max(worldPosition.y - u_fog_params.x, 0.0);
    const float globalExtinction = u_fog_params.z * exp(-height * max(u_fog_params.y, 1.0e-6));
    vec3 scattering = u_fog_albedo.rgb * globalExtinction;
    float extinction = globalExtinction;

    if (u_fog_params6.z > 0.5)
    {
        float localExtinction = 0.0;
        scattering += hbgFogLocalScattering(worldPosition, distance, localExtinction);
        extinction += localExtinction;
    }

    const vec4 densityHook = hbgFogDensityHook(worldPosition, distance);
    scattering += densityHook.rgb;
    extinction += densityHook.a;

    imageStore(s_fogVBufferOut, voxel, vec4(scattering, extinction));

    if (voxel.z == 0)
    {
        imageStore(s_fogVBufferSurfaceOut, ivec2(voxel.xy), hbgFogVBufferSurface(uv, depthExtent));
    }
}
