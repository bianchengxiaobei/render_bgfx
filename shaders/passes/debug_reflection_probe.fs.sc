$input v_texcoord0

#include "common/common.sc"
#include "material/normal_buffer.sc"

// Reflection probe debug view:
//   * slot tint (R/G/B/Y) = probe selection + applied hierarchy weight
//   * encoded RGB       = projection (cubemap sample) direction of the dominant probe
//   * brightness        = total applied probe weight
// A small legend of the four slot tints is drawn along the top edge.
// The box projection math mirrors shaders/lighting/environment.sc so the view
// does not require modifying the shared lighting shaders.

SAMPLER2D(s_depthDebug, 0);
SAMPLER2D(s_normalBuffer, 1);

float hbgDebugProbeFaceDistance(vec3 localPosition, vec3 extents)
{
    const vec3 remaining = extents - abs(localPosition);
    return min(remaining.x, min(remaining.y, remaining.z));
}

float hbgDebugProbeInfluence(vec3 localPosition, vec3 extents, float blendDistance)
{
    const float faceDistance = hbgDebugProbeFaceDistance(localPosition, extents);
    const float linearInfluence = hbgSaturate(faceDistance / max(blendDistance, 1.0e-4));
    return linearInfluence * linearInfluence * (3.0 - 2.0 * linearInfluence);
}

float hbgDebugProbeIntersection(vec3 localPosition, vec3 localDirection, vec3 extents)
{
    vec3 direction = localDirection;
    direction.x = abs(direction.x) < 1.0e-6 ? (direction.x < 0.0 ? -1.0e-6 : 1.0e-6) : direction.x;
    direction.y = abs(direction.y) < 1.0e-6 ? (direction.y < 0.0 ? -1.0e-6 : 1.0e-6) : direction.y;
    direction.z = abs(direction.z) < 1.0e-6 ? (direction.z < 0.0 ? -1.0e-6 : 1.0e-6) : direction.z;

    const vec3 inverseDirection = 1.0 / direction;
    const vec3 t0 = (-extents - localPosition) * inverseDirection;
    const vec3 t1 = (extents - localPosition) * inverseDirection;
    const vec3 tMax = max(t0, t1);
    return min(tMax.x, min(tMax.y, tMax.z));
}

mat4 hbgDebugWorldToProbe(int index)
{
    if (index == 0)
    {
        return u_probe_worldToProbe0;
    }
    if (index == 1)
    {
        return u_probe_worldToProbe1;
    }
    if (index == 2)
    {
        return u_probe_worldToProbe2;
    }
    return u_probe_worldToProbe3;
}

vec4 hbgDebugProbeExtents(int index)
{
    if (index == 0)
    {
        return u_probe_extents0;
    }
    if (index == 1)
    {
        return u_probe_extents1;
    }
    if (index == 2)
    {
        return u_probe_extents2;
    }
    return u_probe_extents3;
}

vec4 hbgDebugProbeParams(int index)
{
    if (index == 0)
    {
        return u_probe_params0;
    }
    if (index == 1)
    {
        return u_probe_params1;
    }
    if (index == 2)
    {
        return u_probe_params2;
    }
    return u_probe_params3;
}

float hbgDebugSlotWeight(int index)
{
    if (index == 0)
    {
        return u_probe_weights.x;
    }
    if (index == 1)
    {
        return u_probe_weights.y;
    }
    if (index == 2)
    {
        return u_probe_weights.z;
    }
    return u_probe_weights.w;
}

vec3 hbgDebugSlotColor(int index)
{
    if (index == 0)
    {
        return vec3(1.0, 0.16, 0.16);
    }
    if (index == 1)
    {
        return vec3(0.18, 1.0, 0.24);
    }
    if (index == 2)
    {
        return vec3(0.20, 0.42, 1.0);
    }
    return vec3(1.0, 0.86, 0.12);
}

float hbgDebugEvaluateProbe(int index, vec3 worldPosition, vec3 reflectionDirection, float hierarchyWeight,
                            out vec3 sampleDirection)
{
    sampleDirection = reflectionDirection;
    const vec4 params = hbgDebugProbeParams(index);
    if (params.x < 0.5)
    {
        return 0.0;
    }

    const float slotWeight = hbgDebugSlotWeight(index);
    if (slotWeight <= 0.0)
    {
        return 0.0;
    }

    const mat4 worldToProbe = hbgDebugWorldToProbe(index);
    const vec4 extents4 = hbgDebugProbeExtents(index);
    const vec3 extents = max(extents4.xyz, vec3(1.0e-4, 1.0e-4, 1.0e-4));
    const vec3 localPosition = mul(worldToProbe, vec4(worldPosition, 1.0)).xyz;
    const vec3 localDirection = normalize(mul(worldToProbe, vec4(reflectionDirection, 0.0)).xyz);
    const float influence = hbgDebugProbeInfluence(localPosition, extents, extents4.w);
    if (influence <= 0.0)
    {
        return 0.0;
    }

    const float intersectionDistance = hbgDebugProbeIntersection(localPosition, localDirection, extents);
    if (intersectionDistance <= 0.0)
    {
        return 0.0;
    }

    sampleDirection = normalize(localPosition + localDirection * intersectionDistance);
    return min(influence * slotWeight, max(1.0 - hierarchyWeight, 0.0));
}

void main()
{
    const vec4 normalBuffer = texture2D(s_normalBuffer, vec2(v_texcoord0.x, 1.0 - v_texcoord0.y));
    const float depth = texture2D(s_depthDebug, v_texcoord0).x;
    const bool hasGeometry =
        normalBuffer.r != 0.0 || normalBuffer.g != 0.0 || normalBuffer.b != 0.0 || depth < 0.999999;

    vec3 color = vec3(0.012, 0.016, 0.028);
    if (hasGeometry && depth < 0.999999 && u_probe_global.x >= 0.5)
    {
        const vec2 ndc = v_texcoord0 * 2.0 - 1.0;
        vec4 worldPosition4 = mul(u_global_invViewProj, vec4(ndc, depth, 1.0));
        worldPosition4 /= worldPosition4.w;

        const vec3 worldPosition = worldPosition4.xyz;
        const vec3 normal = hbgDecodeNormalBuffer(normalBuffer);
        const vec3 viewDirection = normalize(u_global_cameraPos.xyz - worldPosition);
        const vec3 reflectionDirection = reflect(-viewDirection, normal);

        vec3 direction0;
        vec3 direction1;
        vec3 direction2;
        vec3 direction3;
        const float weight0 = hbgDebugEvaluateProbe(0, worldPosition, reflectionDirection, 0.0, direction0);
        const float weight1 =
            hbgDebugEvaluateProbe(1, worldPosition, reflectionDirection, weight0, direction1);
        const float weight2 =
            hbgDebugEvaluateProbe(2, worldPosition, reflectionDirection, weight0 + weight1, direction2);
        const float weight3 = hbgDebugEvaluateProbe(
            3, worldPosition, reflectionDirection, weight0 + weight1 + weight2, direction3);

        const float applied = weight0 + weight1 + weight2 + weight3;
        const vec3 selection = weight0 * hbgDebugSlotColor(0) + weight1 * hbgDebugSlotColor(1) +
                               weight2 * hbgDebugSlotColor(2) + weight3 * hbgDebugSlotColor(3);

        vec3 dominantDirection = reflectionDirection;
        float dominantWeight = 0.0;
        if (weight0 > dominantWeight)
        {
            dominantWeight = weight0;
            dominantDirection = direction0;
        }
        if (weight1 > dominantWeight)
        {
            dominantWeight = weight1;
            dominantDirection = direction1;
        }
        if (weight2 > dominantWeight)
        {
            dominantWeight = weight2;
            dominantDirection = direction2;
        }
        if (weight3 > dominantWeight)
        {
            dominantWeight = weight3;
            dominantDirection = direction3;
        }

        const vec3 directionColor = dominantDirection * 0.5 + 0.5;
        if (applied > 1.0e-4)
        {
            const vec3 tint = selection / max(applied, 1.0e-4);
            color = mix(tint, directionColor, 0.35) * (0.25 + 0.75 * hbgSaturate(applied));
        }
        else
        {
            // Outside every probe volume: still show the reflection direction, dimmed.
            color = directionColor * 0.16;
        }
    }

    // Slot legend (0..3 = R/G/B/Y) along the top edge.
    if (v_texcoord0.y < 0.02)
    {
        const int slot = int(min(max(v_texcoord0.x, 0.0), 0.9999) * 4.0);
        color = hbgDebugSlotColor(slot) * 0.85;
    }

    gl_FragColor = vec4(hbgSaturate(color), 1.0);
}