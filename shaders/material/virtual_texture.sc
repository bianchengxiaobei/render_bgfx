#ifndef HBG_VIRTUAL_TEXTURE_SC
#define HBG_VIRTUAL_TEXTURE_SC

#include "common/common.sc"

// u_virtualtexture_params = virtual width, virtual height, page table width, page table height
// u_virtualtexture_layer  = table mips, layer count, lod bias, page size
// u_virtualtexture_flags  = color layer, normal layer, apron, texture index + 1
// u_virtualtexture_cache  = physical width, physical height, slot count, fallback slot

float hbgVtAutomaticLod(vec2 uv)
{
    vec2 dx = dFdx(uv);
    vec2 dy = dFdy(uv);
    float resolution = max(u_virtualtexture_params.x, u_virtualtexture_params.y);
    float lod = log2(max(length(dx), length(dy)) * resolution);
    return clamp(lod + u_virtualtexture_layer.z, 0.0, max(u_virtualtexture_layer.x - 1.0, 0.0));
}

float hbgVtPageSlotRaw(sampler2DArray pageTable, vec2 page, vec2 tableSize, float mip,
                       float layer)
{
    float tableLayer = layer * u_virtualtexture_layer.x + mip;
    vec2 tableUv = (page + vec2(0.5, 0.5)) / tableSize;
    float encoded = texture2DArrayLod(pageTable, vec3(tableUv, tableLayer), 0.0).r;
    return floor(encoded * 255.0 + 0.5);
}

// Returns true when a physical page for `mip` is resident and writes the
// sampled color. The page table value 255 means the page is not resident.
bool hbgVtSamplePage(sampler2DArray pageTable, sampler2DArray physical, vec2 uv, float layer,
                     float mip, out vec4 color)
{
    color = vec4(0.0, 0.0, 0.0, 1.0);
    vec2 tableSize = max(u_virtualtexture_params.zw, vec2(1.0, 1.0));
    vec2 pages = max(ceil(tableSize / exp2(mip)), vec2(1.0, 1.0));
    vec2 scaled = clamp(uv, vec2(0.0, 0.0), vec2(1.0, 1.0)) * pages;
    vec2 page = clamp(floor(scaled), vec2(0.0, 0.0), pages - vec2(1.0, 1.0));
    vec2 local = clamp(scaled - page, vec2(0.0, 0.0), vec2(1.0, 1.0));
    float slot = hbgVtPageSlotRaw(pageTable, page, tableSize, mip, layer);
    if (slot > 254.5)
    {
        return false;
    }
    vec2 physicalSize = max(u_virtualtexture_cache.xy, vec2(1.0, 1.0));
    vec2 physicalUv =
        (vec2(u_virtualtexture_flags.z, u_virtualtexture_flags.z) + local * u_virtualtexture_layer.w) /
        physicalSize;
    color = texture2DArrayLod(physical, vec3(physicalUv, slot), 0.0);
    return true;
}

vec4 hbgVtSampleFallback(sampler2DArray physical, vec2 uv, float mip)
{
    vec2 tableSize = max(u_virtualtexture_params.zw, vec2(1.0, 1.0));
    vec2 pages = max(ceil(tableSize / exp2(mip)), vec2(1.0, 1.0));
    vec2 scaled = clamp(uv, vec2(0.0, 0.0), vec2(1.0, 1.0)) * pages;
    vec2 page = clamp(floor(scaled), vec2(0.0, 0.0), pages - vec2(1.0, 1.0));
    vec2 local = clamp(scaled - page, vec2(0.0, 0.0), vec2(1.0, 1.0));
    vec2 physicalSize = max(u_virtualtexture_cache.xy, vec2(1.0, 1.0));
    vec2 physicalUv =
        (vec2(u_virtualtexture_flags.z, u_virtualtexture_flags.z) + local * u_virtualtexture_layer.w) /
        physicalSize;
    return texture2DArrayLod(physical, vec3(physicalUv, u_virtualtexture_cache.w), 0.0);
}

// Missing pages fall through to coarser resident mips before the neutral
// fallback page, so an under-resident VT degrades to a blurrier image or the
// flat fallback instead of a black hole.
vec4 hbgVtSampleMipResolved(sampler2DArray pageTable, sampler2DArray physical, vec2 uv,
                            float layer, float mip, out float valid)
{
    vec4 color;
    for (int step = 0; step < 8; ++step)
    {
        float candidate = mip + float(step);
        if (candidate > u_virtualtexture_layer.x - 0.5)
        {
            break;
        }
        if (hbgVtSamplePage(pageTable, physical, uv, layer, candidate, color))
        {
            valid = 1.0;
            return color;
        }
    }
    valid = 0.0;
    return hbgVtSampleFallback(physical, uv, mip);
}

vec4 hbgVtSample(sampler2DArray pageTable, sampler2DArray physical, vec2 uv, float layer,
                 out float valid)
{
    float lod = hbgVtAutomaticLod(uv);
    float mip0 = floor(lod);
    float baseValid;
    vec4 base = hbgVtSampleMipResolved(pageTable, physical, uv, layer, mip0, baseValid);
    valid = baseValid;
    float blend = lod - mip0;
    if (blend > 0.0 && mip0 < u_virtualtexture_layer.x - 1.0)
    {
        float nextValid;
        vec4 next = hbgVtSampleMipResolved(pageTable, physical, uv, layer, mip0 + 1.0, nextValid);
        if (nextValid > 0.5)
        {
            base = mix(base, next, blend);
        }
    }
    return base;
}

#endif // HBG_VIRTUAL_TEXTURE_SC
