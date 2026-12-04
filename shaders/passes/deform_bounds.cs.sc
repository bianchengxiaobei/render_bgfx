#include "bgfx_compute.sh"

uniform vec4 u_bounds_params;

BUFFER_RAW_RO(s_deformedVertices, 0);
BUFFER_WO(s_deformBounds, uint, 1);

#define HBG_DEFORM_VERTEX_FLOATS 21u
#define HBG_BOUNDS_THREADS 64u

SHARED uint s_threadMin[HBG_BOUNDS_THREADS * 3u];
SHARED uint s_threadMax[HBG_BOUNDS_THREADS * 3u];

uint hbgOrderedFloatKey(float value)
{
    const uint bits = floatBitsToUint(value);
    const uint mask = (bits & 0x80000000u) != 0u ? 0xffffffffu : 0x80000000u;
    return bits ^ mask;
}

NUM_THREADS(64, 1, 1)

void main()
{
    const uint thread = gl_LocalInvocationIndex;
    const uint vertexCount = uint(max(u_bounds_params.x, 0.0));
    const uint boundsBase = uint(max(u_bounds_params.y, 0.0));

    uint minX = 0xffffffffu;
    uint minY = 0xffffffffu;
    uint minZ = 0xffffffffu;
    uint maxX = 0u;
    uint maxY = 0u;
    uint maxZ = 0u;

    for (uint vertex = thread; vertex < vertexCount; vertex += HBG_BOUNDS_THREADS)
    {
        const uint base = vertex * HBG_DEFORM_VERTEX_FLOATS;
        const vec3 position =
            vec3(rawLoadFloat(s_deformedVertices, base + 0u), rawLoadFloat(s_deformedVertices, base + 1u),
                 rawLoadFloat(s_deformedVertices, base + 2u));
        minX = min(minX, hbgOrderedFloatKey(position.x));
        minY = min(minY, hbgOrderedFloatKey(position.y));
        minZ = min(minZ, hbgOrderedFloatKey(position.z));
        maxX = max(maxX, hbgOrderedFloatKey(position.x));
        maxY = max(maxY, hbgOrderedFloatKey(position.y));
        maxZ = max(maxZ, hbgOrderedFloatKey(position.z));
    }

    s_threadMin[thread * 3u + 0u] = minX;
    s_threadMin[thread * 3u + 1u] = minY;
    s_threadMin[thread * 3u + 2u] = minZ;
    s_threadMax[thread * 3u + 0u] = maxX;
    s_threadMax[thread * 3u + 1u] = maxY;
    s_threadMax[thread * 3u + 2u] = maxZ;
    barrier();

    if (thread == 0u)
    {
        for (uint index = 1u; index < HBG_BOUNDS_THREADS; ++index)
        {
            minX = min(minX, s_threadMin[index * 3u + 0u]);
            minY = min(minY, s_threadMin[index * 3u + 1u]);
            minZ = min(minZ, s_threadMin[index * 3u + 2u]);
            maxX = max(maxX, s_threadMax[index * 3u + 0u]);
            maxY = max(maxY, s_threadMax[index * 3u + 1u]);
            maxZ = max(maxZ, s_threadMax[index * 3u + 2u]);
        }
        s_deformBounds[boundsBase + 0u] = minX;
        s_deformBounds[boundsBase + 1u] = minY;
        s_deformBounds[boundsBase + 2u] = minZ;
        s_deformBounds[boundsBase + 3u] = 0u;
        s_deformBounds[boundsBase + 4u] = maxX;
        s_deformBounds[boundsBase + 5u] = maxY;
        s_deformBounds[boundsBase + 6u] = maxZ;
        s_deformBounds[boundsBase + 7u] = 0u;
    }
}