$input v_texcoord0

#include "common/common.sc"

SAMPLER2D(s_hdrColor, 0);
SAMPLER3D(s_fogVBufferLighting, 14);
SAMPLER3D(s_fogVBufferDensity, 13);
SAMPLER3D(s_fogVBufferLightCount, 12);

vec3 hbgFogDebugLightCountColor(float count, float maxCount)
{
    if (count < 0.5)
    {
        return vec3(0.0, 0.0, 0.0);
    }
    if (count > maxCount + 0.1)
    {
        return vec3(1.0, 0.0, 0.0);
    }

    const float t = clamp((count - 1.0) / max(maxCount - 1.0, 1.0), 0.0, 1.0);
    const vec3 c0 = vec3(10.0, 0.0, 178.0) / 255.0;
    const vec3 c1 = vec3(131.0, 48.0, 90.0) / 255.0;
    const vec3 c2 = vec3(254.0, 113.0, 1.0) / 255.0;
    const vec3 c3 = vec3(255.0, 231.0, 0.0) / 255.0;
    const vec3 c4 = vec3(255.0, 255.0, 254.0) / 255.0;
    if (t < 0.25)
    {
        return mix(c0, c1, t * 4.0);
    }
    if (t < 0.5)
    {
        return mix(c1, c2, (t - 0.25) * 4.0);
    }
    if (t < 0.75)
    {
        return mix(c2, c3, (t - 0.5) * 4.0);
    }
    return mix(c3, c4, (t - 0.75) * 4.0);
}

void main()
{
    vec4 color = texture2D(s_hdrColor, v_texcoord0);
    if (u_debug_depthParams.w > 0.5)
    {
        const vec3 uvw = vec3(v_texcoord0.x, v_texcoord0.y, clamp(u_debug_depthParams.x, 0.0, 1.0));
        const float channel = u_debug_depthParams.y;
        const float exposure = max(u_debug_depthParams.z, 1.0);
        if (channel < 0.5)
        {
            const vec4 vbuffer = texture3DLod(s_fogVBufferLighting, uvw, 0.0);
            color = vec4(max(vbuffer.rgb, vec3(0.0, 0.0, 0.0)) * exposure, 1.0);
        }
        else if (channel < 1.5)
        {
            const vec4 vbuffer = texture3DLod(s_fogVBufferDensity, uvw, 0.0);
            color = vec4(max(vbuffer.rgb, vec3(0.0, 0.0, 0.0)) * max(exposure * 0.1, 1.0), 1.0);
        }
        else if (channel < 2.5)
        {
const vec4 vbuffer = texture3DLod(s_fogVBufferDensity, uvw, 0.0);
            const float extinction = max(vbuffer.a, 0.0) * max(exposure * 0.1, 1.0);
            color = vec4(vec3(extinction, extinction, extinction), 1.0);
        }
        else
        {
            const vec4 vbuffer = texture3DLod(s_fogVBufferLightCount, uvw, 0.0);
            const vec3 countColor = hbgFogDebugLightCountColor(vbuffer.r, max(u_debug_clusterParams.z, 1.0));
            color = vec4(countColor, 1.0);
        }
    }
    gl_FragColor = color;
}
