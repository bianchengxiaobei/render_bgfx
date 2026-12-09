#ifndef HBG_HDR10_SC
#define HBG_HDR10_SC

// HDR10 output helpers. All inputs are linear-light values; PQ input is
// absolute luminance in nits clamped to [0, 10000].
vec3 hbgSrgbToLinear(vec3 value)
{
    vec3 clamped = clamp(value, vec3(0.0, 0.0, 0.0), vec3(1.0, 1.0, 1.0));
    vec3 low = clamped / 12.92;
    vec3 high = pow((clamped + 0.055) / 1.055, vec3(2.4, 2.4, 2.4));
    return mix(low, high, step(vec3(0.04045, 0.04045, 0.04045), clamped));
}

float hbgPqEncodeNits(float nits)
{
    if (nits <= 0.0)
    {
        return 0.0;
    }
    const float m1 = 2610.0 / 16384.0;
    const float m2 = 2523.0 / 4096.0 * 128.0;
    const float c1 = 3424.0 / 4096.0;
    const float c2 = 2413.0 / 4096.0 * 32.0;
    const float c3 = 2392.0 / 4096.0 * 32.0;
    const float yy = pow(min(nits, 10000.0) / 10000.0, m1);
    return pow((c1 + c2 * yy) / (1.0 + c3 * yy), m2);
}

vec3 hbgPqEncodeNits(vec3 nits)
{
    return vec3(hbgPqEncodeNits(nits.x), hbgPqEncodeNits(nits.y), hbgPqEncodeNits(nits.z));
}

// Linear sRGB primaries -> linear BT.2020 primaries. The rows are written
// inline so D3D never reads an uninitialized global matrix.
vec3 hbgLinearSrgbToBt2020(vec3 color)
{
    return vec3(
        dot(color, vec3(0.6274040, 0.3292820, 0.0433136)),
        dot(color, vec3(0.0690970, 0.9195400, 0.0113612)),
        dot(color, vec3(0.0163916, 0.0880132, 0.8955950)));
}

#endif // HBG_HDR10_SC
