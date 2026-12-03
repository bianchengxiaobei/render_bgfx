#ifndef HBG_DISTORTION_SC
#define HBG_DISTORTION_SC

#include "common/common.sc"

vec4 hbgEncodeDistortion(vec2 uv)
{
    const vec3 vectorSample = texture2D(s_contactShadow, uv).rgb;
    const vec2 offset = (vectorSample.rg * u_material_advanced3.y + u_material_advanced3.z) *
                        u_material_advanced3.x;
    const float blur = hbgSaturate(vectorSample.b * u_material_advanced3.w) *
                       (u_material_advanced4.y - u_material_advanced4.x) + u_material_advanced4.x;
    return vec4(offset, 1.0, blur);
}

#endif // HBG_DISTORTION_SC
