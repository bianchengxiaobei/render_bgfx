$input v_texcoord0, v_color0, v_texcoord1, v_worldPos

#include "common/common.sc"

SAMPLER2D(s_baseColorMap, 0);
SAMPLER2D(s_depthSource, 1);
SAMPLER2D(s_secondary0, 2);
SAMPLER2D(s_secondary1, 3);
SAMPLER2D(s_secondary2, 4);
SAMPLER2D(s_secondary3, 5);
SAMPLER2D(s_secondary4, 6);
SAMPLER2D(s_secondary5, 7);
SAMPLER2D(s_secondary6, 8);
SAMPLER2D(s_secondary7, 9);
SAMPLER2D(s_planarStyle0, 10);
SAMPLER2D(s_planarStyle1, 11);
SAMPLER2D(s_planarStyle2, 12);
SAMPLER2D(s_planarStyle3, 13);

uniform vec4 u_planarStyle0;
uniform vec4 u_planarStyle1;
uniform vec4 u_planarStyle2;
uniform vec4 u_planarStyle3;

float planarMaskValue(vec4 mask, float channel)
{
    if (channel < 0.5)
        return 1.0;
    if (channel < 1.5)
        return mask.r;
    if (channel < 2.5)
        return mask.g;
    if (channel < 3.5)
        return mask.b;
    if (channel < 4.5)
        return mask.a;
    if (channel < 5.5)
        return 1.0 - mask.r;
    if (channel < 6.5)
        return 1.0 - mask.g;
    if (channel < 7.5)
        return 1.0 - mask.b;
    if (channel < 8.5)
        return 1.0 - mask.a;
    return 1.0;
}

void main()
{
    vec4 color = texture2D(s_baseColorMap, v_texcoord0) * v_color0;
    const float secondaryMask = mod(floor(v_texcoord1.w + 0.5), 2.0);
    if (secondaryMask > 0.5)
    {
        color.a *= texture2D(s_secondary0, v_texcoord0).r;
    }
    if (v_texcoord1.y > 0.5 && color.a < v_texcoord1.x)
    {
        discard;
    }
    if (v_texcoord1.z > 0.0)
    {
        const vec2 depthUv = gl_FragCoord.xy * u_global_screenSize.zw;
        const float rawDepth = texture2D(s_depthSource, depthUv).r;
        vec4 sceneWorld = mul(u_global_invViewProj, vec4(depthUv * 2.0 - 1.0, rawDepth, 1.0));
        sceneWorld.xyz /= max(sceneWorld.w, 1.0e-6);
        const float sceneZ = max(-mul(u_global_view, vec4(sceneWorld.xyz, 1.0)).z, 0.0);
        const float selfZ = max(-mul(u_global_view, vec4(v_worldPos, 1.0)).z, 0.0);
        float fade = hbgSaturate((sceneZ - selfZ) / max(v_texcoord1.z, 0.001));
        fade = fade * fade * (3.0 - 2.0 * fade);
        color *= fade;
    }

    vec4 mask = vec4(1.0, 1.0, 1.0, 1.0);
    if (secondaryMask > 0.5)
    {
        mask = texture2D(s_secondary0, v_texcoord0);
    }

    const vec2 lightingUv = gl_FragCoord.xy * u_global_screenSize.zw;
    vec4 style0 = texture2D(s_planarStyle0, lightingUv);
    vec4 style1 = texture2D(s_planarStyle1, lightingUv);
    vec4 style2 = texture2D(s_planarStyle2, lightingUv);
    vec4 style3 = texture2D(s_planarStyle3, lightingUv);
    style0 *= planarMaskValue(mask, u_planarStyle0.z);
    style1 *= planarMaskValue(mask, u_planarStyle1.z);
    style2 *= planarMaskValue(mask, u_planarStyle2.z);
    style3 *= planarMaskValue(mask, u_planarStyle3.z);

    const vec4 modulate = style0 * u_planarStyle0.x + style1 * u_planarStyle1.x +
                          style2 * u_planarStyle2.x + style3 * u_planarStyle3.x;
    const vec4 additive = style0 * u_planarStyle0.y + style1 * u_planarStyle1.y +
                          style2 * u_planarStyle2.y + style3 * u_planarStyle3.y;
    vec4 result = vec4(color.rgb * modulate.rgb + additive.rgb, color.a);
    result.rgb = max(result.rgb, vec3(0.0, 0.0, 0.0));
    gl_FragColor = result;
}