$input v_color0, v_texcoord0, v_worldPos

#include "common/common.sc"

uniform vec4 u_planarColor;
uniform vec4 u_planarParams;
uniform vec4 u_planarPoint;
uniform vec4 u_planarPosition;
uniform vec4 u_planarNormal;
uniform vec4 u_planarCookie;
uniform vec4 u_planarCookieParams;
uniform vec4 u_planarShadow;
uniform mat4 u_planarWorldToLight;

SAMPLER2D(s_planarNormal, 14);
SAMPLER2D(s_planarCookie, 15);
SAMPLER2D(s_planarShadow, 6);

// Matches the reference falloff lookup row: base = (0.5 * intensity + 0.125).
float planarFalloffCurve(float value, float intensity)
{
    const float base = clamp(0.5 * intensity + 0.125, 0.00390625, 0.99609375);
    const float exponent = log(1.0 - base) / log(base);
    return pow(clamp(value, 0.0, 1.0), exponent);
}

float planarShadowCoverage(vec2 uv)
{
    const vec4 shadow = texture2D(s_planarShadow, uv);
    return max(shadow.r, shadow.g * (1.0 - shadow.b));
}

float planarShadowFalloff(float value)
{
    const float base = clamp(0.25 + 0.496 * clamp(u_planarShadow.w, 0.0, 1.0), 0.00390625, 0.99609375);
    const float exponent = log(1.0 - base) / log(base);
    return pow(clamp(value, 0.0, 1.0), exponent);
}

float planarShadowAt(vec2 uv)
{
    const float softness = clamp(u_planarShadow.z, 0.0, 1.0);
    float coverage = planarShadowCoverage(uv);
    if (softness > 0.001)
    {
        const vec2 texel = u_global_screenSize.zw * (2.0 + 6.0 * softness);
        float accumulated = 0.0;
        float weight = 0.0;
        for (int y = -1; y <= 1; ++y)
        {
            for (int x = -1; x <= 1; ++x)
            {
                const float tapWeight = (x == 0 && y == 0) ? 4.0 : ((x == 0 || y == 0) ? 2.0 : 1.0);
                accumulated += planarShadowCoverage(uv + vec2(float(x), float(y)) * texel) * tapWeight;
                weight += tapWeight;
            }
        }
        coverage = accumulated / max(weight, 1.0);
    }
    return coverage;
}

float planarPointAttenuation(vec3 worldPos)
{
    const vec2 local = mul(u_planarWorldToLight, vec4(worldPos, 1.0)).xy;
    const float outerRadius = max(u_planarPoint.y, 1.0e-4);
    const float distance = clamp(length(local) / outerRadius, 0.0, 1.0);
    const float innerRadius = clamp(u_planarPoint.x, 0.0, 0.9999);
    const float radial = hbgSaturate((1.0 - distance) / max(1.0 - innerRadius, 1.0e-4));

    const float innerAngle = u_planarPoint.z;
    const float outerAngle = u_planarPoint.w;
    const vec2 direction = length(local) > 1.0e-6 ? local / length(local) : vec2(0.0, -1.0);
    const float angle = acos(clamp(dot(vec2(0.0, -1.0), direction), -1.0, 1.0)) / HBG_PI;
    const float normalizedAngle = 1.0 - angle;
    const float fullSpot = innerAngle >= 0.9999 ? 1.0 : 0.0;
    const float spot = hbgSaturate((outerAngle - normalizedAngle + fullSpot) /
                                  max(outerAngle - innerAngle, 1.0e-4));
    return radial * spot;
}

void main()
{
    const float shape = u_planarParams.z;
    float falloff = 1.0;
    if (shape > 0.5 && shape < 1.5)
    {
        falloff = v_color0.a;
    }
    else if (shape > 2.5 && shape < 3.5)
    {
        falloff = planarPointAttenuation(v_worldPos);
    }

    falloff = planarFalloffCurve(falloff, u_planarParams.x);
    vec4 color = u_planarColor;
    if (u_planarParams.w < 0.5)
    {
        color.rgb *= falloff;
        color.a *= falloff;
    }
    else
    {
        color.a = falloff;
    }

    if (u_planarCookieParams.x > 0.5)
    {
        if (shape > 1.5 && shape < 2.5)
        {
            const vec4 cookie = texture2D(s_planarCookie, v_texcoord0);
            color *= u_planarParams.w < 0.5 ? cookie * cookie.a : cookie;
        }
        else if (shape > 2.5 && shape < 3.5)
        {
            const vec2 local = mul(u_planarWorldToLight, vec4(v_worldPos, 1.0)).xy;
            const float outerRadius = max(u_planarPoint.y, 1.0e-4);
            const vec2 cookieUv = u_planarCookie.xy +
                                  u_planarCookie.zw * (local / (2.0 * outerRadius) + 0.5);
            color *= texture2D(s_planarCookie, cookieUv);
        }
    }

    if (u_planarNormal.y > 0.5 && shape < 3.5)
    {
        const vec2 normalUv = gl_FragCoord.xy * u_global_screenSize.zw;
        vec3 normal = normalize(texture2D(s_planarNormal, normalUv).rgb * 2.0 - 1.0);
        const vec3 lightPos = vec3(u_planarPosition.xy, u_planarNormal.x);
        vec3 toLight = lightPos - v_worldPos;
        toLight = length(toLight) > 1.0e-6 ? normalize(toLight) : vec3(0.0, 0.0, 1.0);
        color *= hbgSaturate(dot(normal, toLight));
    }

    if (u_planarShadow.x > 0.5)
    {
        const vec2 shadowUv = gl_FragCoord.xy * u_global_screenSize.zw;
        const float coverage = planarShadowFalloff(planarShadowAt(shadowUv));
        color.rgb *= 1.0 - hbgSaturate(coverage * u_planarShadow.y);
    }
    gl_FragColor = color;
}