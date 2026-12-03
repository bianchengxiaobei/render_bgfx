$input v_texcoord0, v_color0, v_texcoord1, v_worldPos

#include "common/common.sc"

SAMPLER2D(s_baseColorMap, 0);
SAMPLER2D(s_secondary0, 2);
SAMPLER2D(s_planarNormal, 14);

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

    vec3 tangent = normalize(dFdx(v_worldPos));
    vec3 bitangent = normalize(dFdy(v_worldPos));
    vec3 normal = normalize(cross(tangent, bitangent));
    vec3 normalTS = texture2D(s_planarNormal, v_texcoord0).rgb * 2.0 - 1.0;
    normalTS.z = sqrt(max(1.0 - dot(normalTS.xy, normalTS.xy), 0.0));
    const vec3 normalWorld = normalize(tangent * normalTS.x + bitangent * normalTS.y + normal * normalTS.z);
    gl_FragColor = vec4(normalWorld * 0.5 + 0.5, 1.0);
}
