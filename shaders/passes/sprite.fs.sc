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
    gl_FragColor = color;
}
