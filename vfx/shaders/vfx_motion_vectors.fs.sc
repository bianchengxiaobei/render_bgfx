$input v_uv, v_currentClip, v_prevClip, v_uv2, v_frameBlend

#include "bgfx_shader.sh"

SAMPLER2D(s_vfxMain, 0);
SAMPLER2D(s_vfxMotionMap, 1);
uniform vec4 u_vfxMotionParams;
uniform vec4 u_vfxFlipbookParams;
uniform vec4 u_vfxMotionVectorParams;

void main()
{
    if (u_vfxMotionParams.y > 0.5)
    {
        float alpha = texture2D(s_vfxMain, v_uv).a;
        if (u_vfxFlipbookParams.w > 2.5)
        {
            const float blend = saturate(v_frameBlend);
            const vec2 mvPrev = (texture2D(s_vfxMotionMap, v_uv).rg * 2.0 - 1.0) *
                (-u_vfxMotionVectorParams.x * blend);
            const vec2 mvNext = (texture2D(s_vfxMotionMap, v_uv2).rg * 2.0 - 1.0) *
                (u_vfxMotionVectorParams.x * (1.0 - blend));
            alpha = mix(texture2D(s_vfxMain, v_uv + mvPrev).a,
                texture2D(s_vfxMain, v_uv2 + mvNext).a, blend);
        }
        if (alpha < u_vfxMotionParams.x)
        {
            discard;
        }
    }

    const vec2 currentNDC = v_currentClip.xy / max(v_currentClip.w, 1.0e-6);
    const vec2 previousNDC = v_prevClip.xy / max(v_prevClip.w, 1.0e-6);
    vec2 motionVector = currentNDC - previousNDC;
    motionVector = clamp(motionVector, vec2(-2.0 + 1.0e-4, -2.0 + 1.0e-4),
                         vec2(2.0 - 1.0e-4, 2.0 - 1.0e-4));
    gl_FragColor = vec4(motionVector * 0.5, 0.0, 1.0);
}
