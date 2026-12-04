#ifndef HBG_FOG_DENSITY_HOOK_SC
#define HBG_FOG_DENSITY_HOOK_SC

uint hbgCloudHash(uint value)
{
    value ^= value >> 16u;
    value *= 0x7feb352du;
    value ^= value >> 15u;
    value *= 0x846ca68bu;
    value ^= value >> 16u;
    return value;
}

float hbgCloudHash(vec3 position)
{
    const uvec3 cell = uvec3(ivec3(floor(position)));
    const uint value = hbgCloudHash(cell.x * 73856093u ^ cell.y * 19349663u ^ cell.z * 83492791u);
    return float(value & 0x00ffffffu) * (1.0 / 16777215.0);
}

float hbgCloudNoise(vec3 position)
{
    const vec3 cell = floor(position);
    vec3 fraction = fract(position);
    fraction = fraction * fraction * (3.0 - 2.0 * fraction);
    const float n000 = hbgCloudHash(cell + vec3(0.0, 0.0, 0.0));
    const float n100 = hbgCloudHash(cell + vec3(1.0, 0.0, 0.0));
    const float n010 = hbgCloudHash(cell + vec3(0.0, 1.0, 0.0));
    const float n110 = hbgCloudHash(cell + vec3(1.0, 1.0, 0.0));
    const float n001 = hbgCloudHash(cell + vec3(0.0, 0.0, 1.0));
    const float n101 = hbgCloudHash(cell + vec3(1.0, 0.0, 1.0));
    const float n011 = hbgCloudHash(cell + vec3(0.0, 1.0, 1.0));
    const float n111 = hbgCloudHash(cell + vec3(1.0, 1.0, 1.0));
    const float low = mix(mix(n000, n100, fraction.x), mix(n010, n110, fraction.x), fraction.y);
    const float high = mix(mix(n001, n101, fraction.x), mix(n011, n111, fraction.x), fraction.y);
    return mix(low, high, fraction.z);
}

float hbgCloudFbm(vec3 position)
{
    float value = 0.0;
    float amplitude = 0.5;
    for (int octave = 0; octave < 3; ++octave)
    {
        value += amplitude * hbgCloudNoise(position);
        position = position * 2.03 + vec3(17.0, 9.0, 23.0);
        amplitude *= 0.5;
    }
    return value / 0.875;
}

vec4 hbgFogDensityHook(vec3 worldPosition, float cameraDistance)
{
    if (u_fog_clouds2.z < 0.5 || u_fog_clouds.y <= 0.0)
    {
        return vec4(0.0, 0.0, 0.0, 0.0);
    }

    const float base = u_fog_clouds.z;
    const float top = max(u_fog_clouds.w, base + 0.01);
    if (worldPosition.y < base || worldPosition.y > top)
    {
        return vec4(0.0, 0.0, 0.0, 0.0);
    }

    const float height01 = (worldPosition.y - base) / (top - base);
    const float profile = smoothstep(0.0, 0.12, height01) * (1.0 - smoothstep(0.72, 1.0, height01));
    const float speed = u_fog_clouds2.y;
    const float time = u_global_time.z * 0.016666667;
    const vec3 wind = vec3(time * speed, 0.0, time * speed * 0.35);
    const float noise = hbgCloudFbm(worldPosition * max(u_fog_clouds2.x, 1.0e-4) + wind);
    const float coverage = saturate(u_fog_clouds.x);
    const float threshold = 1.0 - coverage;
    const float softness = max(1.0 - coverage, 0.1) * 0.6;
    const float shape = smoothstep(threshold, threshold + softness, noise);
    const float extinction = shape * profile * max(u_fog_clouds.y, 0.0);
    return vec4(u_fog_cloudColor.rgb * extinction, extinction);
}

#endif