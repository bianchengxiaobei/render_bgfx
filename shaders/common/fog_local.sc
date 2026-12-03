#ifndef HBG_FOG_LOCAL_SC
#define HBG_FOG_LOCAL_SC

SAMPLER2D(s_fogMask0, 10);
SAMPLER2D(s_fogMask1, 11);
SAMPLER2D(s_fogMask2, 12);
SAMPLER2D(s_fogMask3, 13);

float hbgFogSampleMask(int slot, vec2 uv)
{
    float mask = 1.0;
    if (slot == 0)
    {
        mask = texture2DLod(s_fogMask0, uv, 0.0).r;
    }
    else if (slot == 1)
    {
        mask = texture2DLod(s_fogMask1, uv, 0.0).r;
    }
    else if (slot == 2)
    {
        mask = texture2DLod(s_fogMask2, uv, 0.0).r;
    }
    else if (slot == 3)
    {
        mask = texture2DLod(s_fogMask3, uv, 0.0).r;
    }
    return mask;
}

float hbgFogLocalFade(int index, vec3 local, float distance)
{
    const vec4 right = u_fog_localObbRight[index];
    const vec4 extents = u_fog_localObbExtents[index];
    const vec4 facePos = u_fog_localFaceFadePos[index];
    const vec4 faceNeg = u_fog_localFaceFadeNeg[index];
    const vec4 distanceFade = u_fog_localDistanceFade[index];
    const bool sphere = right.w > 0.5;
    float fade = 0.0;
    if (sphere)
    {
        const float radius = length(local);
        if (radius > 1.0)
        {
            return 0.0;
        }
        const float edge = clamp(1.0 / facePos.x, 1.0e-4, 1.0);
        fade = saturate((1.0 - radius) / edge);
    }
    else
    {
        if (max(max(abs(local.x), abs(local.y)), abs(local.z)) > 1.0)
        {
            return 0.0;
        }
        const vec3 coord = local * 0.5 + vec3(0.5, 0.5, 0.5);
        const vec3 positiveFade = saturate((vec3(1.0, 1.0, 1.0) - coord) * facePos.xyz);
        const vec3 negativeFade = saturate(coord * faceNeg.xyz);
        fade = positiveFade.x * positiveFade.y * positiveFade.z * negativeFade.x * negativeFade.y *
               negativeFade.z;
    }

    if (faceNeg.w > 0.5)
    {
        fade = pow(max(fade, 0.0), 2.2);
    }
    if (facePos.w > 0.5)
    {
        fade = 1.0 - fade;
    }
    const float distanceFadeFactor = saturate(distanceFade.y - distance * distanceFade.x);
    return saturate(fade * distanceFadeFactor);
}

vec3 hbgFogLocalScattering(int index, vec3 samplePosition, float distance, out float localExtinction)
{
    const vec4 center = u_fog_localObbCenter[index];
    const vec4 right = u_fog_localObbRight[index];
    const vec4 up = u_fog_localObbUp[index];
    const vec4 extents = u_fog_localObbExtents[index];
    const vec4 scattering = u_fog_localScattering[index];
    const vec4 maskTiling = u_fog_localMaskTiling[index];
    const vec4 maskScroll = u_fog_localMaskScroll[index];

    const vec3 offset = samplePosition - center.xyz;
    const vec3 halfExtents = max(extents.xyz, vec3(1.0e-4, 1.0e-4, 1.0e-4));
    const vec3 forward = cross(right.xyz, up.xyz);
    const vec3 local = vec3(dot(offset, right.xyz) / halfExtents.x,
                            dot(offset, up.xyz) / halfExtents.y,
                            dot(offset, forward) / halfExtents.z);
    const float fade = hbgFogLocalFade(index, local, distance);
    if (fade <= 0.0)
    {
        localExtinction = 0.0;
        return vec3(0.0, 0.0, 0.0);
    }

    vec2 maskUv;
    const int maskPlane = int(maskTiling.w + 0.5);
    if (maskPlane == 0)
    {
        maskUv = local.xy;
    }
    else if (maskPlane == 1)
    {
        maskUv = local.xz;
    }
    else
    {
        maskUv = local.yz;
    }
    maskUv = fract((maskUv * 0.5 + vec2(0.5, 0.5)) * maskTiling.xy + maskScroll.xy);
    float mask = 1.0;
    if (maskTiling.z > 0.0)
    {
        const int maskSlot = int(up.w + 0.5);
        mask = hbgFogSampleMask(maskSlot, maskUv);
        mask = mix(1.0, mask, maskTiling.z);
        if (maskScroll.z > 0.5)
        {
            mask = 1.0 - mask;
        }
        mask = saturate(mask);
    }

    const float density = fade * mask;
    localExtinction = scattering.w * density;
    return scattering.rgb * density;
}

vec3 hbgFogLocalScattering(vec3 samplePosition, float distance, out float extinction)
{
    vec3 scattering = vec3(0.0, 0.0, 0.0);
    extinction = 0.0;
    const int volumeCount = min(int(u_fog_params6.x + 0.5), 8);
    float localExtinction = 0.0;

    if (volumeCount > 0)
    {
        scattering += hbgFogLocalScattering(0, samplePosition, distance, localExtinction);
        extinction += localExtinction;
    }
    if (volumeCount > 1)
    {
        scattering += hbgFogLocalScattering(1, samplePosition, distance, localExtinction);
        extinction += localExtinction;
    }
    if (volumeCount > 2)
    {
        scattering += hbgFogLocalScattering(2, samplePosition, distance, localExtinction);
        extinction += localExtinction;
    }
    if (volumeCount > 3)
    {
        scattering += hbgFogLocalScattering(3, samplePosition, distance, localExtinction);
        extinction += localExtinction;
    }
    if (volumeCount > 4)
    {
        scattering += hbgFogLocalScattering(4, samplePosition, distance, localExtinction);
        extinction += localExtinction;
    }
    if (volumeCount > 5)
    {
        scattering += hbgFogLocalScattering(5, samplePosition, distance, localExtinction);
        extinction += localExtinction;
    }
    if (volumeCount > 6)
    {
        scattering += hbgFogLocalScattering(6, samplePosition, distance, localExtinction);
        extinction += localExtinction;
    }
    if (volumeCount > 7)
    {
        scattering += hbgFogLocalScattering(7, samplePosition, distance, localExtinction);
        extinction += localExtinction;
    }
    return scattering;
}

#endif