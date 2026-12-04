$output v_uv, v_currentClip, v_prevClip, v_uv2, v_frameBlend

#include "bgfx_shader.sh"
#include "bgfx_compute.sh"

BUFFER_RAW_RO(s_vfxAttributes, 12);
BUFFER_RAW_RO(s_vfxIndirection, 13);
BUFFER_RAW_RO(s_vfxRenderCount, 14);
BUFFER_RAW_RO(s_vfxInstances, 15);
BUFFER_RAW_RO(s_vfxMeshVertices, 11);

uniform mat4 u_global_invView;
uniform mat4 u_global_viewProj;
uniform mat4 u_global_nonJitteredViewProj;
uniform mat4 u_global_prevViewProj;
uniform vec4 u_vfxMotionParams;
uniform mat4 u_vfx_world;
uniform mat4 u_vfx_prevWorld;
uniform vec4 u_vfxInstanceParams;
uniform vec4 u_vfxGeometryParams;
uniform vec4 u_vfxRibbonUV;
uniform vec4 u_vfxFlipbookParams;
uniform vec4 u_vfxUVParams;

#define VFX_RIBBON_HISTORY_OFFSET 27u
#define VFX_RIBBON_HISTORY_1_OFFSET 30u
#define VFX_RIBBON_HISTORY_2_OFFSET 33u
#define VFX_RIBBON_HISTORY_3_OFFSET 36u
#define VFX_RIBBON_HISTORY_4_OFFSET 39u
#define VFX_RIBBON_HISTORY_5_OFFSET 42u

vec3 vfxMotionTransform(vec3 localPosition, bool previous, uint instanceIndex, bool instanceActive)
{
    const mat4 world = previous ? u_vfx_prevWorld : u_vfx_world;
    vec3 worldPosition = mul(world, vec4(localPosition, 1.0)).xyz;
    if (u_vfxInstanceParams.x > 1.5 && instanceActive)
    {
        const uint instanceBase = instanceIndex * 32u;
        const uint matrixOffset = previous ? 16u : 0u;
        const vec3 instanceX = vec3(rawLoadFloat(s_vfxInstances, instanceBase + matrixOffset + 0u),
            rawLoadFloat(s_vfxInstances, instanceBase + matrixOffset + 1u),
            rawLoadFloat(s_vfxInstances, instanceBase + matrixOffset + 2u));
        const vec3 instanceY = vec3(rawLoadFloat(s_vfxInstances, instanceBase + matrixOffset + 4u),
            rawLoadFloat(s_vfxInstances, instanceBase + matrixOffset + 5u),
            rawLoadFloat(s_vfxInstances, instanceBase + matrixOffset + 6u));
        const vec3 instanceZ = vec3(rawLoadFloat(s_vfxInstances, instanceBase + matrixOffset + 8u),
            rawLoadFloat(s_vfxInstances, instanceBase + matrixOffset + 9u),
            rawLoadFloat(s_vfxInstances, instanceBase + matrixOffset + 10u));
        const vec3 instanceT = vec3(rawLoadFloat(s_vfxInstances, instanceBase + matrixOffset + 12u),
            rawLoadFloat(s_vfxInstances, instanceBase + matrixOffset + 13u),
            rawLoadFloat(s_vfxInstances, instanceBase + matrixOffset + 14u));
        worldPosition = instanceX * localPosition.x + instanceY * localPosition.y +
            instanceZ * localPosition.z + instanceT;
    }
    return worldPosition;
}

vec3 vfxMotionRibbonPoint(uint pointIndex, uint base, vec3 position, vec3 oldPosition)
{
    if (pointIndex == 0u)
    {
        return position;
    }
    if (pointIndex == 1u)
    {
        return oldPosition;
    }
    if (pointIndex == 2u)
    {
        return vec3(rawLoadFloat(s_vfxAttributes, base + VFX_RIBBON_HISTORY_OFFSET + 0u),
            rawLoadFloat(s_vfxAttributes, base + VFX_RIBBON_HISTORY_OFFSET + 1u),
            rawLoadFloat(s_vfxAttributes, base + VFX_RIBBON_HISTORY_OFFSET + 2u));
    }
    if (pointIndex == 3u)
    {
        return vec3(rawLoadFloat(s_vfxAttributes, base + VFX_RIBBON_HISTORY_1_OFFSET + 0u),
            rawLoadFloat(s_vfxAttributes, base + VFX_RIBBON_HISTORY_1_OFFSET + 1u),
            rawLoadFloat(s_vfxAttributes, base + VFX_RIBBON_HISTORY_1_OFFSET + 2u));
    }
    if (pointIndex == 4u)
    {
        return vec3(rawLoadFloat(s_vfxAttributes, base + VFX_RIBBON_HISTORY_2_OFFSET + 0u),
            rawLoadFloat(s_vfxAttributes, base + VFX_RIBBON_HISTORY_2_OFFSET + 1u),
            rawLoadFloat(s_vfxAttributes, base + VFX_RIBBON_HISTORY_2_OFFSET + 2u));
    }
    if (pointIndex == 5u)
    {
        return vec3(rawLoadFloat(s_vfxAttributes, base + VFX_RIBBON_HISTORY_3_OFFSET + 0u),
            rawLoadFloat(s_vfxAttributes, base + VFX_RIBBON_HISTORY_3_OFFSET + 1u),
            rawLoadFloat(s_vfxAttributes, base + VFX_RIBBON_HISTORY_3_OFFSET + 2u));
    }
    if (pointIndex == 6u)
    {
        return vec3(rawLoadFloat(s_vfxAttributes, base + VFX_RIBBON_HISTORY_4_OFFSET + 0u),
            rawLoadFloat(s_vfxAttributes, base + VFX_RIBBON_HISTORY_4_OFFSET + 1u),
            rawLoadFloat(s_vfxAttributes, base + VFX_RIBBON_HISTORY_4_OFFSET + 2u));
    }
    if (pointIndex == 7u)
    {
        return vec3(rawLoadFloat(s_vfxAttributes, base + VFX_RIBBON_HISTORY_5_OFFSET + 0u),
            rawLoadFloat(s_vfxAttributes, base + VFX_RIBBON_HISTORY_5_OFFSET + 1u),
            rawLoadFloat(s_vfxAttributes, base + VFX_RIBBON_HISTORY_5_OFFSET + 2u));
    }
    return oldPosition;
}

vec3 vfxMotionRibbonSide(vec3 worldPoint, vec3 ribbonAxis)
{
    const float tangentLength = length(ribbonAxis);
    const vec3 direction = tangentLength > 1e-5 ? ribbonAxis / tangentLength : vec3(0.0, 1.0, 0.0);
    const vec3 view = normalize(u_global_invView[3].xyz - worldPoint);
    vec3 side = cross(direction, view);
    return dot(side, side) > 1e-10 ? normalize(side) : u_global_invView[0].xyz;
}

vec2 vfxFlipbookUVForIndex(vec2 baseUV, float index)
{
    const vec2 dims = max(u_vfxFlipbookParams.yz, vec2(1.0, 1.0));
    const float frames = dims.x * dims.y;
    const float frame = mod(floor(max(index, 0.0)), frames);
    const vec2 tile = vec2(mod(frame, dims.x), dims.y - 1.0 - floor(frame / dims.x));
    return (tile + baseUV) / dims;
}

vec2 vfxFlipbookUV(vec2 baseUV, uint base)
{
    return vfxFlipbookUVForIndex(baseUV,
        rawLoadFloat(s_vfxAttributes, base + uint(u_vfxFlipbookParams.x + 0.5)));
}

vec2 vfxFlipbookNextUV(vec2 baseUV, uint base)
{
    const float rawIndex = max(rawLoadFloat(s_vfxAttributes, base + uint(u_vfxFlipbookParams.x + 0.5)), 0.0);
    const float nextIndex = floor(rawIndex) +
        rawLoadFloat(s_vfxAttributes, base + uint(u_vfxFlipbookParams.x + 0.5) + 1u);
    return vfxFlipbookUVForIndex(baseUV, nextIndex);
}

vec2 vfxMotionCorner(uint localVertex, bool ribbon)
{
    const uint cornerIndex = localVertex % 6u;
    vec2 corner = vec2(0.0, 0.0);
    if (ribbon)
    {
        if (cornerIndex == 1u)
        {
            corner = vec2(0.0, 1.0);
        }
        else if (cornerIndex == 2u || cornerIndex == 4u)
        {
            corner = vec2(1.0, 1.0);
        }
        else if (cornerIndex == 5u)
        {
            corner = vec2(1.0, 0.0);
        }
    }
    else if (cornerIndex == 1u)
    {
        corner = vec2(1.0, 0.0);
    }
    else if (cornerIndex == 2u || cornerIndex == 4u)
    {
        corner = vec2(1.0, 1.0);
    }
    else if (cornerIndex == 5u)
    {
        corner = vec2(0.0, 1.0);
    }
    return corner;
}
vec3 vfxMotionMeshPosition(uint localVertex, uint mode, vec2 corner)
{
    if (mode == 2u)
    {
        if (localVertex == 0u)
        {
            return vec3(-0.5, -0.5, 0.0);
        }
        if (localVertex == 1u)
        {
            return vec3(0.5, -0.5, 0.0);
        }
        return vec3(0.0, 0.5, 0.0);
    }
    const uint face = localVertex / 6u;
    vec3 faceNormal;
    vec3 axisU;
    vec3 axisV;
    if (face == 0u)
    {
        faceNormal = vec3(1.0, 0.0, 0.0);
        axisU = vec3(0.0, 0.0, -1.0);
        axisV = vec3(0.0, 1.0, 0.0);
    }
    else if (face == 1u)
    {
        faceNormal = vec3(-1.0, 0.0, 0.0);
        axisU = vec3(0.0, 0.0, 1.0);
        axisV = vec3(0.0, 1.0, 0.0);
    }
    else if (face == 2u)
    {
        faceNormal = vec3(0.0, 1.0, 0.0);
        axisU = vec3(1.0, 0.0, 0.0);
        axisV = vec3(0.0, 0.0, -1.0);
    }
    else if (face == 3u)
    {
        faceNormal = vec3(0.0, -1.0, 0.0);
        axisU = vec3(1.0, 0.0, 0.0);
        axisV = vec3(0.0, 0.0, 1.0);
    }
    else if (face == 4u)
    {
        faceNormal = vec3(0.0, 0.0, 1.0);
        axisU = vec3(1.0, 0.0, 0.0);
        axisV = vec3(0.0, 1.0, 0.0);
    }
    else
    {
        faceNormal = vec3(0.0, 0.0, -1.0);
        axisU = vec3(-1.0, 0.0, 0.0);
        axisV = vec3(0.0, 1.0, 0.0);
    }
    return faceNormal * 0.5 + axisU * (corner.x - 0.5) + axisV * (corner.y - 0.5);
}

void main()
{
    const uint vertexID = uint(gl_VertexID);
    const uint renderCount = rawLoadUint(s_vfxRenderCount, 0u);
    const uint particleChunks = max((renderCount + 2047u) / 2048u, 1u);
    const uint instanceIndex = uint(gl_InstanceID) / particleChunks;
    const uint particleChunk = uint(gl_InstanceID) - instanceIndex * particleChunks;
    const uint vertexCount = max(uint(u_vfxGeometryParams.x + 0.5), 1u);
    const uint geometryMode = uint(u_vfxGeometryParams.y + 0.5);
    const uint localVertex = vertexID % vertexCount;
    const uint linearParticle = vertexID / vertexCount + particleChunk * 2048u;
    uint effectInstance = instanceIndex;
    bool instanceActive = true;
    if (u_vfxInstanceParams.w > 0.5)
    {
        instanceActive = instanceIndex < uint(u_vfxInstanceParams.y + 0.5);
        if (instanceActive)
        {
            effectInstance = rawLoadUint(s_vfxInstances,
                uint(u_vfxInstanceParams.z + 0.5) + instanceIndex);
        }
    }
    gl_Position = vec4(0.0, 0.0, 0.0, 0.0);
    v_uv = vec2(0.0, 0.0);
    v_uv2 = vec2(0.0, 0.0);
    v_frameBlend = 0.0;
    v_currentClip = vec4(0.0, 0.0, 0.0, 0.0);
    v_prevClip = vec4(0.0, 0.0, 0.0, 0.0);
    if (linearParticle < renderCount && instanceActive)
    {
        uint drawParticle = linearParticle;
        if (u_vfxMotionParams.z > 0.5)
        {
            drawParticle = renderCount - 1u - drawParticle;
        }
        const uint particle = rawLoadUint(s_vfxIndirection, drawParticle);
        const uint base = particle * uint(u_vfxMotionParams.w + 0.5);
        const vec3 position = vec3(rawLoadFloat(s_vfxAttributes, base + 0u),
            rawLoadFloat(s_vfxAttributes, base + 1u), rawLoadFloat(s_vfxAttributes, base + 2u));
        const vec3 oldPosition = vec3(rawLoadFloat(s_vfxAttributes, base + 24u),
            rawLoadFloat(s_vfxAttributes, base + 25u), rawLoadFloat(s_vfxAttributes, base + 26u));
        const float size = rawLoadFloat(s_vfxAttributes, base + 10u);
        const float angle = rawLoadFloat(s_vfxAttributes, base + 17u);
        const vec3 scale = vec3(rawLoadFloat(s_vfxAttributes, base + 18u),
            rawLoadFloat(s_vfxAttributes, base + 19u), rawLoadFloat(s_vfxAttributes, base + 20u));
        vec2 corner = vfxMotionCorner(localVertex, geometryMode == 3u);
        vec2 ribbonUV = corner;
        vec3 externalMeshPosition = vec3(0.0, 0.0, 0.0);
        if (geometryMode == 4u)
        {
            const uint meshBase = localVertex * 8u;
            externalMeshPosition = vec3(rawLoadFloat(s_vfxMeshVertices, meshBase + 0u),
                rawLoadFloat(s_vfxMeshVertices, meshBase + 1u),
                rawLoadFloat(s_vfxMeshVertices, meshBase + 2u));
            corner = vec2(rawLoadFloat(s_vfxMeshVertices, meshBase + 6u),
                rawLoadFloat(s_vfxMeshVertices, meshBase + 7u));
        }
        vec3 worldPosition;
        vec3 previousWorldPosition;
        if (geometryMode == 0u)
        {
            const vec3 cameraRight = u_global_invView[0].xyz;
            const vec3 cameraUp = u_global_invView[1].xyz;
            const float cosine = cos(angle);
            const float sine = sin(angle);
            const vec3 billboardRight = cameraRight * cosine + cameraUp * sine;
            const vec3 billboardUp = -cameraRight * sine + cameraUp * cosine;
            const vec2 offset = corner - 0.5;
            const vec3 billboardOffset = (billboardRight * (offset.x * scale.x) +
                billboardUp * (offset.y * scale.y)) * size;
            worldPosition = vfxMotionTransform(position + billboardOffset, false, effectInstance,
                instanceActive);
            previousWorldPosition = vfxMotionTransform(oldPosition + billboardOffset, true,
                effectInstance, instanceActive);
        }
        else if (geometryMode == 3u)
        {
            const uint ribbonSegments = max(vertexCount / 6u, 1u);
            const uint ribbonSegment = min(localVertex / 6u, ribbonSegments - 1u);
            const vec3 cA = vfxMotionTransform(
                vfxMotionRibbonPoint(ribbonSegment, base, position, oldPosition),
                false, effectInstance, instanceActive);
            const vec3 cB = vfxMotionTransform(
                vfxMotionRibbonPoint(ribbonSegment + 1u, base, position, oldPosition),
                false, effectInstance, instanceActive);
            const vec3 qA = vfxMotionTransform(
                vfxMotionRibbonPoint(ribbonSegment + 1u, base, position, oldPosition),
                true, effectInstance, instanceActive);
            vec3 qB;
            if (ribbonSegment + 1u < ribbonSegments)
            {
                qB = vfxMotionTransform(
                    vfxMotionRibbonPoint(ribbonSegment + 2u, base, position, oldPosition),
                    true, effectInstance, instanceActive);
            }
            else
            {
                const vec3 qPrev = vfxMotionTransform(
                    vfxMotionRibbonPoint(ribbonSegment, base, position, oldPosition),
                    true, effectInstance, instanceActive);
                qB = qA + (qA - qPrev);
            }
            const float width = max(abs(size) * max(abs(scale.x), 1e-4), 1e-4);
            const vec3 sideA = vfxMotionRibbonSide(cA, cB - cA);
            const vec3 sideB = vfxMotionRibbonSide(cB, cB - cA);
            const vec3 previousSideA = vfxMotionRibbonSide(qA, qB - qA);
            const vec3 previousSideB = vfxMotionRibbonSide(qB, qB - qA);
            worldPosition = mix(cA, cB, corner.x) +
                mix(sideA, sideB, corner.x) * ((corner.y - 0.5) * width);
            previousWorldPosition = mix(qA, qB, corner.x) +
                mix(previousSideA, previousSideB, corner.x) * ((corner.y - 0.5) * width);
            ribbonUV = vec2((float(ribbonSegment) + corner.x) / float(ribbonSegments), corner.y);
            if (uint(u_vfxGeometryParams.z + 0.5) == 2u)
            {
                ribbonUV = u_vfxGeometryParams.w > 0.5
                    ? vec2(1.0 - corner.y, u_vfxRibbonUV.x)
                    : vec2(u_vfxRibbonUV.x, corner.y);
            }
            else
            {
                if (uint(u_vfxGeometryParams.z + 0.5) == 1u)
                {
                    ribbonUV.x = corner.x;
                }
                if (u_vfxGeometryParams.w > 0.5)
                {
                    ribbonUV = vec2(1.0 - ribbonUV.y, ribbonUV.x);
                }
            }
        }
        else if (geometryMode == 4u)
        {
            const float cosine = cos(angle);
            const float sine = sin(angle);
            const vec3 scaled = externalMeshPosition * (size * scale);
            const vec3 rotated = vec3(cosine * scaled.x - sine * scaled.y,
                sine * scaled.x + cosine * scaled.y, scaled.z);
            worldPosition =
                vfxMotionTransform(position + rotated, false, effectInstance, instanceActive);
            previousWorldPosition =
                vfxMotionTransform(oldPosition + rotated, true, effectInstance, instanceActive);
        }
        else
        {
            const vec3 meshPosition = vfxMotionMeshPosition(localVertex, geometryMode, corner);
            const float cosine = cos(angle);
            const float sine = sin(angle);
            const vec3 scaled = meshPosition * (size * scale);
            const vec3 rotated = vec3(cosine * scaled.x - sine * scaled.y,
                sine * scaled.x + cosine * scaled.y, scaled.z);
            worldPosition =
                vfxMotionTransform(position + rotated, false, effectInstance, instanceActive);
            previousWorldPosition =
                vfxMotionTransform(oldPosition + rotated, true, effectInstance, instanceActive);
        }
        const vec2 baseUV = geometryMode == 3u ? ribbonUV : corner;
        v_uv = baseUV;
        v_uv2 = baseUV;
        if (u_vfxFlipbookParams.w > 2.5)
        {
            v_uv = vfxFlipbookUV(baseUV, base);
            v_uv2 = vfxFlipbookNextUV(baseUV, base);
            const float rawIndex = max(
                rawLoadFloat(s_vfxAttributes, base + uint(u_vfxFlipbookParams.x + 0.5)), 0.0);
            v_frameBlend = frac(rawIndex);
        }
        else if (u_vfxFlipbookParams.w > 1.5)
        {
            v_uv = baseUV * u_vfxUVParams.xy + u_vfxUVParams.zw;
            v_uv2 = v_uv;
        }
        else if (u_vfxFlipbookParams.w > 0.5)
        {
            v_uv = vfxFlipbookUV(baseUV, base);
            v_uv2 = v_uv;
        }
        v_currentClip = mul(u_global_nonJitteredViewProj, vec4(worldPosition, 1.0));
        v_prevClip = mul(u_global_prevViewProj, vec4(previousWorldPosition, 1.0));
        gl_Position = mul(u_global_viewProj, vec4(worldPosition, 1.0));
    }
}
