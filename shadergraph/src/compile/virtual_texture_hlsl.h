#pragma once

inline constexpr const char* kVirtualTextureHelpers = R"VT_HELPERS(
float hbgSGVirtualTextureMipLod(vec4 pageTableSize, vec2 dx, vec2 dy,
                                float globalBias)
{
#if BGFX_SHADER_TYPE_FRAGMENT
    float resolution = max(pageTableSize.x, pageTableSize.y) * 128.0;
    float lod = log2(max(length(dx), length(dy)) * resolution);
    return clamp(lod + globalBias, 0.0, max(pageTableSize.w, 0.0));
#else
    return 0.0;
#endif
}
float hbgSGVirtualTextureAutomaticLod(vec2 uv, float globalBias,
                                      vec4 pageTableSize)
{
#if BGFX_SHADER_TYPE_FRAGMENT
    return hbgSGVirtualTextureMipLod(pageTableSize, ddx(uv), ddy(uv), globalBias);
#else
    return 0.0;
#endif
}
float hbgSGVirtualTextureBiasLod(vec2 uv, float bias, float globalBias,
                                 vec4 pageTableSize)
{
#if BGFX_SHADER_TYPE_FRAGMENT
    float lod = hbgSGVirtualTextureMipLod(pageTableSize, ddx(uv), ddy(uv), 0.0);
    return clamp(lod + bias + globalBias, 0.0, max(pageTableSize.w, 0.0));
#else
    return clamp(bias + globalBias, 0.0, max(pageTableSize.w, 0.0));
#endif
}
float hbgSGVirtualTextureDerivativeLod(vec2 dx, vec2 dy, float globalBias,
                                      vec4 pageTableSize)
{
#if BGFX_SHADER_TYPE_FRAGMENT
    return hbgSGVirtualTextureMipLod(pageTableSize, dx, dy, globalBias);
#else
    return 0.0;
#endif
}
float hbgSGVirtualTextureAnisotropyTaps(vec2 dx, vec2 dy)
{
#if BGFX_SHADER_TYPE_FRAGMENT
    float major = max(length(dx), length(dy));
    float minor = min(length(dx), length(dy));
    if (minor <= 1e-8)
    {
        return 1.0;
    }
    return clamp(floor(major / minor + 0.5), 1.0, 4.0);
#else
    return 1.0;
#endif
}
float hbgSGVirtualTextureAnisotropyLod(vec2 dx, vec2 dy, float lod,
                                       vec4 pageTableSize)
{
#if BGFX_SHADER_TYPE_FRAGMENT
    float resolution = max(pageTableSize.x, pageTableSize.y) * 128.0;
    float major = max(length(dx), length(dy));
    float minor = min(length(dx), length(dy));
    if (major <= 1e-8 || minor <= 1e-8)
    {
        return lod;
    }
    float majorLod = log2(max(major * resolution, 1.0));
    float minorLod = log2(max(minor * resolution, 1.0));
    return clamp(lod + minorLod - majorLod, 0.0, max(pageTableSize.w, 0.0));
#else
    return lod;
#endif
}
float hbgSGVirtualTexturePageSlot(sampler2DArray pageTable, vec3 uvw)
{
    return floor(texture2DArrayLod(pageTable, uvw, 0.0).r * 255.0 + 0.5);
}
vec4 hbgSGVirtualTextureSamplePage(sampler2DArray physical, float layer,
                                   vec2 local, float slot, vec4 cacheSize)
{
    if (slot > 254.5)
    {
        return vec4(1.0, 1.0, 1.0, 1.0);
    }
    local = clamp(local, vec2(0.0, 0.0), vec2(1.0, 1.0));
    vec2 slotPage = vec2(mod(slot, cacheSize.x), floor(slot / cacheSize.x));
    vec2 physicalUv =
        (slotPage * 130.0 + vec2(1.0, 1.0) + local * 128.0) / cacheSize.zw;
    return texture2DArrayLod(physical, vec3(physicalUv, layer), 0.0);
}
vec2 hbgSGVirtualTextureAddressUv(vec2 uv, float addressMode)
{
    if (addressMode < 0.5)
    {
        return fract(uv);
    }
    if (addressMode < 1.5)
    {
        return clamp(uv, vec2(0.0, 0.0), vec2(1.0, 1.0));
    }
    return abs(fract(uv * 0.5) * 2.0 - vec2(1.0, 1.0));
}
float hbgSGVirtualTextureFeedbackTap(float taps, vec2 screenPos)
{
    float pixel = floor(screenPos.x * 4096.0) + floor(screenPos.y * 4096.0);
    return mod(pixel, max(taps, 1.0));
}
float hbgSGVirtualTextureFeedbackSelected(vec2 screenPos, float slot, float count)
{
#if BGFX_SHADER_TYPE_FRAGMENT
    if (count < 1.5)
    {
        return 1.0;
    }
    float pixelColumn = floor(screenPos.x * u_global_screenSize.x);
    float selected = mod(pixelColumn + floor(u_global_time.z), count);
    return abs(selected - slot) < 0.5 ? 1.0 : 0.0;
#else
    return 1.0;
#endif
}
vec4 hbgSGVirtualTextureMipSample(sampler2DArray pageTable,
                                  sampler2DArray physical, vec2 uv, float layer,
                                  float physicalLayer, vec4 pageTableSize,
                                  vec4 cacheSize, float lod, float trilinear,
                                  out float valid)
{
    valid = 1.0;
    vec2 basePages = max(pageTableSize.xy, vec2(1.0, 1.0));
    float maxMip = max(pageTableSize.w, 0.0);
    float clampedLod = clamp(lod, 0.0, maxMip);
    float mip = floor(clampedLod);
    float blend = clampedLod - mip;
    vec2 pages = max(ceil(basePages / exp2(mip)), vec2(1.0, 1.0));
    vec2 scaledUv = uv * pages;
    vec2 page = clamp(floor(scaledUv), vec2(0.0, 0.0),
                      pages - vec2(1.0, 1.0));
    vec2 local = clamp(scaledUv - page, vec2(0.0, 0.0), vec2(1.0, 1.0));
    float tableLayer = mip * pageTableSize.z + layer;
    float slot = hbgSGVirtualTexturePageSlot(pageTable,
        vec3((page + vec2(0.5, 0.5)) / basePages, tableLayer));
    if (slot > 254.5)
    {
        valid = 0.0;
        return vec4(1.0, 1.0, 1.0, 1.0);
    }
    vec4 result = hbgSGVirtualTextureSamplePage(physical, physicalLayer, local, slot, cacheSize);
    if (trilinear > 0.5 && blend > 0.0 && mip < maxMip)
    {
        float nextMip = mip + 1.0;
        vec2 nextPages = max(ceil(basePages / exp2(nextMip)), vec2(1.0, 1.0));
        vec2 nextScaledUv = uv * nextPages;
        vec2 nextPage = clamp(floor(nextScaledUv), vec2(0.0, 0.0),
                              nextPages - vec2(1.0, 1.0));
        float nextSlot = hbgSGVirtualTexturePageSlot(pageTable,
            vec3((nextPage + vec2(0.5, 0.5)) / basePages,
                 nextMip * pageTableSize.z + layer));
        if (nextSlot <= 254.5)
        {
            vec2 nextLocal = clamp(nextScaledUv - nextPage, vec2(0.0, 0.0),
                                   vec2(1.0, 1.0));
            vec4 nextSample = hbgSGVirtualTextureSamplePage(
                physical, physicalLayer, nextLocal, nextSlot, cacheSize);
            result = mix(result, nextSample, blend);
        }
    }
    return result;
}
vec4 hbgSGVirtualTextureSample(sampler2DArray pageTable, sampler2DArray physical,
                               vec2 uv, float layer, float physicalLayer,
                               vec4 pageTableSize, vec4 cacheSize,
                               float feedbackEnabled, float lod, float quality,
                               vec2 dx, vec2 dy, vec2 addressUv, float addressMode,
                               float feedbackStack, vec2 feedbackScreen,
                               float feedbackSlot, float feedbackCount)
{
    vec2 basePages = max(pageTableSize.xy, vec2(1.0, 1.0));
    float maxMip = max(pageTableSize.w, 0.0);
    float taps = quality > 0.5
        ? hbgSGVirtualTextureAnisotropyTaps(dx, dy)
        : 1.0;
    float anisoLod = hbgSGVirtualTextureAnisotropyLod(dx, dy, lod, pageTableSize);
    float effectiveLod = taps > 1.5 ? anisoLod : lod;
    if (feedbackEnabled > 0.5 &&
        hbgSGVirtualTextureFeedbackSelected(feedbackScreen, feedbackSlot,
                                            feedbackCount) > 0.5)
    {
        float feedbackMip = floor(clamp(effectiveLod, 0.0, maxMip));
        float feedbackMipByte =
            feedbackMip + clamp(feedbackStack, 0.0, 15.0) * 16.0;
        vec2 pages = max(ceil(basePages / exp2(feedbackMip)), vec2(1.0, 1.0));
        vec2 centerPage = clamp(floor(uv * pages), vec2(0.0, 0.0),
                                pages - vec2(1.0, 1.0));
        float feedbackId = clamp(u_sg_vtFeedbackId.x, 0.0, 255.0) / 255.0;
        g_sg_vtFeedback = vec4(centerPage / 255.0, feedbackMipByte / 255.0,
            feedbackId);
        if (taps > 1.5)
        {
            float feedbackMajorLength = max(length(dx), length(dy));
            vec2 feedbackMajorAxis = length(dx) >= length(dy) ? dx : dy;
            vec2 feedbackAxis =
                feedbackMajorAxis / max(feedbackMajorLength, 1e-8);
            float feedbackSlot = hbgSGVirtualTextureFeedbackTap(
                taps, feedbackScreen);
            float feedbackOffset =
                ((feedbackSlot + 0.5) / taps - 0.5) * feedbackMajorLength;
            vec2 feedbackUv = hbgSGVirtualTextureAddressUv(
                addressUv + feedbackAxis * feedbackOffset, addressMode);
            vec2 tapPage = clamp(floor(feedbackUv * pages), vec2(0.0, 0.0),
                                 pages - vec2(1.0, 1.0));
            g_sg_vtFeedbackSecondary = vec4(tapPage / 255.0,
                feedbackMipByte / 255.0, feedbackId);
            float nextFeedbackSlot = mod(feedbackSlot + 1.0, taps);
            float nextFeedbackOffset =
                ((nextFeedbackSlot + 0.5) / taps - 0.5) * feedbackMajorLength;
            vec2 nextFeedbackUv = hbgSGVirtualTextureAddressUv(
                addressUv + feedbackAxis * nextFeedbackOffset, addressMode);
            vec2 nextTapPage = clamp(floor(nextFeedbackUv * pages),
                vec2(0.0, 0.0), pages - vec2(1.0, 1.0));
            g_sg_vtFeedbackTertiary = vec4(nextTapPage / 255.0,
                feedbackMipByte / 255.0, feedbackId);
        }
    }
    float baseValid;
    vec4 baseResult = hbgSGVirtualTextureMipSample(pageTable, physical, uv, layer,
        physicalLayer, pageTableSize, cacheSize, lod, quality, baseValid);
    if (taps <= 1.5)
    {
        return baseResult;
    }
    float majorLength = max(length(dx), length(dy));
    vec2 majorAxis = length(dx) >= length(dy) ? dx : dy;
    vec2 axis = majorAxis / max(majorLength, 1e-8);
    vec4 result = vec4(0.0, 0.0, 0.0, 0.0);
    for (int sampleIndex = 0; sampleIndex < 4; ++sampleIndex)
    {
        if (float(sampleIndex) >= taps)
        {
            break;
        }
        float offset = ((float(sampleIndex) + 0.5) / taps - 0.5) * majorLength;
        vec2 tapUv = hbgSGVirtualTextureAddressUv(
            addressUv + axis * offset, addressMode);
        float tapValid;
        vec4 tapSample = hbgSGVirtualTextureMipSample(pageTable, physical,
            tapUv, layer, physicalLayer, pageTableSize, cacheSize, anisoLod, 1.0,
            tapValid);
        if (tapValid < 0.5)
        {
            tapSample = baseResult;
        }
        result += tapSample;
    }
    return result / taps;
}
vec4 hbgSGVirtualTexturePackFeedback()
{
    float id0 = floor(clamp(g_sg_vtFeedback.w, 0.0, 1.0) * 255.0 + 0.5);
    float id1 = floor(clamp(g_sg_vtFeedbackSecondary.w, 0.0, 1.0) * 255.0 + 0.5);
    float id2 = floor(clamp(g_sg_vtFeedbackTertiary.w, 0.0, 1.0) * 255.0 + 0.5);
    float p0 = floor(clamp(g_sg_vtFeedback.x, 0.0, 1.0) * 255.0 + 0.5) +
               floor(clamp(g_sg_vtFeedback.y, 0.0, 1.0) * 255.0 + 0.5) * 256.0 +
               floor(clamp(g_sg_vtFeedback.z, 0.0, 1.0) * 255.0 + 0.5) * 65536.0;
    float p1 = floor(clamp(g_sg_vtFeedbackSecondary.x, 0.0, 1.0) * 255.0 + 0.5) +
               floor(clamp(g_sg_vtFeedbackSecondary.y, 0.0, 1.0) * 255.0 + 0.5) * 256.0 +
               floor(clamp(g_sg_vtFeedbackSecondary.z, 0.0, 1.0) * 255.0 + 0.5) * 65536.0;
    float p2 = floor(clamp(g_sg_vtFeedbackTertiary.x, 0.0, 1.0) * 255.0 + 0.5) +
               floor(clamp(g_sg_vtFeedbackTertiary.y, 0.0, 1.0) * 255.0 + 0.5) * 256.0 +
               floor(clamp(g_sg_vtFeedbackTertiary.z, 0.0, 1.0) * 255.0 + 0.5) * 65536.0;
    float flags = (id0 > 0.5 ? 1.0 : 0.0) + (id1 > 0.5 ? 2.0 : 0.0) +
                  (id2 > 0.5 ? 4.0 : 0.0);
    return vec4(p0, p1, p2, id0 + flags * 256.0);
}
)VT_HELPERS";
