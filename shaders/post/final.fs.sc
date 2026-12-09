$input v_texcoord0

#include "common/common.sc"
#include "postprocess/fxaa.sc"
#if HBG_HDR10
#include "common/hdr10.sc"
SAMPLER2D(s_hdrOverlay, 1);
uniform vec4 u_hdrParams; // paper white nits, max luminance nits, unused, unused
#endif

void main()
{
    vec3 color = max(texture2D(s_ldrColor, v_texcoord0).rgb, vec3(0.0, 0.0, 0.0));
#if HBG_FXAA
    const vec2 texel = 1.0 / max(u_postprocess_screenParams.zw, vec2(1.0, 1.0));
    color = hbgFxaaApply(v_texcoord0, texel, color);
#endif
#if HBG_HDR10
    // color is linear SDR after tonemapping; 1.0 maps to paper white nits.
    // The UI/video overlay is premultiplied sRGB, composited in linear nits
    // before the BT.2020 transform and PQ encode. Never alpha-blend PQ values.
    const float paperWhite = max(u_hdrParams.x, 1.0);
    const float maxNits = max(u_hdrParams.y, paperWhite);
    vec3 sceneNits = min(color * paperWhite, vec3(maxNits, maxNits, maxNits));
    vec4 overlay = texture2D(s_hdrOverlay, v_texcoord0);
    vec3 uiNits = hbgSrgbToLinear(overlay.rgb) * paperWhite;
    vec3 composed = sceneNits * (1.0 - clamp(overlay.a, 0.0, 1.0)) + uiNits;
    gl_FragColor = vec4(hbgPqEncodeNits(hbgLinearSrgbToBt2020(composed)), 1.0);
#else
    gl_FragColor = vec4(hbgLinearToSrgb(color), 1.0);
#endif
}
